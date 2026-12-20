#include "streamer.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
}
#include <vector>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

// ============================================================
// Логирование: OutputDebugString + файл C:\LiteOBS_debug.log
// ============================================================
static void log_to_file(const std::string& msg) {
    FILE* f = std::fopen("C:\\LiteOBS_debug.log", "a");
    if (f) {
        std::fputs(msg.c_str(), f);
        std::fclose(f);
    }
}

static void ffmpeg_log(const char* prefix, int err_code) {
    char errbuf[256] = {0};
    av_strerror(err_code, errbuf, sizeof(errbuf));
    std::string msg = std::string("[LiteOBS] ") + prefix + " FAILED: " + errbuf + "\n";
    OutputDebugStringA(msg.c_str());
    log_to_file(msg);
}

static void ffmpeg_log_str(const char* prefix, const std::string& s) {
    std::string msg = std::string("[LiteOBS] ") + prefix + ": " + s + "\n";
    OutputDebugStringA(msg.c_str());
    log_to_file(msg);
}

// Собирает корректный RTMP URL: rtmp_url + stream_key без двойного слеша
static std::string build_rtmp_url(const std::string& rtmp_url, const std::string& stream_key) {
    if (rtmp_url.empty() || stream_key.empty()) return "";
    std::string base = rtmp_url;
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    std::string key = stream_key;
    while (!key.empty() && (key.front() == '/' || key.front() == '\\')) {
        key.erase(key.begin());
    }
    return base + "/" + key;
}

static void convert_bgra_to_yuv420p_fast(
    const uint8_t* bgra, int width, int height,
    uint8_t* y_plane, int y_stride,
    uint8_t* u_plane, int u_stride,
    uint8_t* v_plane, int v_stride) {
    int bgra_stride = width * 4;
    for (int y = 0; y < height; y += 2) {
        const uint8_t* row0 = bgra + (size_t)y * bgra_stride;
        const uint8_t* row1 = row0 + bgra_stride;
        uint8_t* y0 = y_plane + (size_t)y * y_stride;
        uint8_t* y1 = y0 + y_stride;
        uint8_t* u_row = u_plane + (size_t)(y >> 1) * u_stride;
        uint8_t* v_row = v_plane + (size_t)(y >> 1) * v_stride;
        for (int x = 0; x < width; x += 2) {
            const uint8_t* p00 = row0 + x * 4;
            const uint8_t* p01 = p00 + 4;
            const uint8_t* p10 = row1 + x * 4;
            const uint8_t* p11 = p10 + 4;
            int b00 = p00[0], g00 = p00[1], r00 = p00[2];
            int b01 = p01[0], g01 = p01[1], r01 = p01[2];
            int b10 = p10[0], g10 = p10[1], r10 = p10[2];
            int b11 = p11[0], g11 = p11[1], r11 = p11[2];
            y0[x]     = (uint8_t)(((66 * r00 + 129 * g00 + 25 * b00 + 128) >> 8) + 16);
            y0[x + 1] = (uint8_t)(((66 * r01 + 129 * g01 + 25 * b01 + 128) >> 8) + 16);
            y1[x]     = (uint8_t)(((66 * r10 + 129 * g10 + 25 * b10 + 128) >> 8) + 16);
            y1[x + 1] = (uint8_t)(((66 * r11 + 129 * g11 + 25 * b11 + 128) >> 8) + 16);
            int r = (r00 + r01 + r10 + r11) >> 2;
            int g = (g00 + g01 + g10 + g11) >> 2;
            int b = (b00 + b01 + b10 + b11) >> 2;
            u_row[x >> 1] = (uint8_t)(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
            v_row[x >> 1] = (uint8_t)(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
        }
    }
}

Streamer::Streamer() {
    InitializeSRWLock(&encode_srw);
    h_queue_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
}

DWORD WINAPI Streamer::io_thread_proc(LPVOID param) {
    Streamer* self = (Streamer*)param;
    while (self->io_thread_running.load()) {
        WaitForSingleObject(self->h_queue_event, 50);

        AVPacket* pkt = self->packet_queue.pop();
        while (pkt) {
            int ret = av_interleaved_write_frame(self->fmt_ctx, pkt);
            if (ret < 0) {
                ffmpeg_log("av_interleaved_write_frame", ret);
                self->is_running = false;
            }
            av_packet_free(&pkt);
            pkt = self->packet_queue.pop();
        }
    }
    AVPacket* pkt = self->packet_queue.pop();
    while (pkt) {
        av_packet_free(&pkt);
        pkt = self->packet_queue.pop();
    }
    return 0;
}

void Streamer::push_packet(AVPacket* pkt, int stream_index) {
    if (!pkt) return;
    pkt->stream_index = stream_index;
    if (packet_queue.push(pkt)) {
        SetEvent(h_queue_event);
    } else {
        av_packet_free(&pkt);
    }
}

bool Streamer::init(const StreamConfig& config, const std::string& rtmp_url, const std::string& stream_key) {
    ffmpeg_log_str("Streamer::init", "called");

    AcquireSRWLockExclusive(&encode_srw);
    video_pts_counter = 0;
    audio_pts_counter = 0;
    frames_sent = 0;
    bytes_sent = 0;
    active_encoder_name = "none";
    QueryPerformanceFrequency(&qpc_freq);
    QueryPerformanceCounter(&qpc_start);
    width = (config.width / 2) * 2;
    height = (config.height / 2) * 2;
    fps = config.fps;

    std::string output_url;
    std::string format_name;
    bool is_rtmp = false;

    if (!rtmp_url.empty() && !stream_key.empty()) {
        output_url = build_rtmp_url(rtmp_url, stream_key);
        format_name = "flv";
        is_rtmp = true;
        ffmpeg_log_str("RTMP URL (без ключа)", rtmp_url);
    } else if (config.record_local) {
        output_url = config.save_path;
        format_name = "mp4";
        ffmpeg_log_str("Local recording", output_url);
    } else {
        ffmpeg_log_str("Output", "no RTMP and no local recording enabled");
        ReleaseSRWLockExclusive(&encode_srw);
        return false;
    }

    if (output_url.empty()) {
        ffmpeg_log_str("output_url", "empty (check RTMP URL / stream key)");
        ReleaseSRWLockExclusive(&encode_srw);
        return false;
    }

    avformat_alloc_output_context2(&fmt_ctx, nullptr, format_name.c_str(), output_url.c_str());
    if (!fmt_ctx) {
        ffmpeg_log_str("avformat_alloc_output_context2", "failed");
        ReleaseSRWLockExclusive(&encode_srw);
        return false;
    }

    // ============================================================
    // Настройка видео кодека
    // ============================================================
    std::vector<const char*> candidates;
    if (config.video_encoder == "nvenc") candidates = { "h264_nvenc", "libx264" };
    else if (config.video_encoder == "amf") candidates = { "h264_amf", "libx264" };
    else if (config.video_encoder == "qsv") candidates = { "h264_qsv", "libx264" };
    else if (config.video_encoder == "x264") candidates = { "libx264" };
    else candidates = { "h264_nvenc", "h264_amf", "h264_qsv", "libx264" };

    const AVCodec* v_codec = nullptr;
    for (const char* name : candidates) {
        const AVCodec* c = avcodec_find_encoder_by_name(name);
        if (!c && std::strcmp(name, "libx264") == 0) c = avcodec_find_encoder(AV_CODEC_ID_H264);
        if (!c) continue;

        AVCodecContext* ctx = avcodec_alloc_context3(c);
        if (!ctx) continue;

        ctx->bit_rate = config.video_bitrate;
        ctx->rc_max_rate = config.video_bitrate;
        ctx->rc_buffer_size = config.video_bitrate;
        ctx->width = width;
        ctx->height = height;
        ctx->time_base = {1, fps};
        ctx->framerate = {fps, 1};
        ctx->max_b_frames = 0;

        int effective_keyint = config.keyint_sec;
        if (is_rtmp && effective_keyint > 2) effective_keyint = 2;
        ctx->gop_size = fps * effective_keyint;

        if (std::strcmp(name, "h264_nvenc") == 0) {
            ctx->pix_fmt = AV_PIX_FMT_NV12;
            av_opt_set(ctx->priv_data, "preset", "p1", 0);
            av_opt_set(ctx->priv_data, "tune", "ll", 0);
            av_opt_set(ctx->priv_data, "zerolatency", "1", 0);
            av_opt_set(ctx->priv_data, "forced-idr", "1", 0);
        } else if (std::strcmp(name, "h264_amf") == 0) {
            ctx->pix_fmt = AV_PIX_FMT_NV12;
            av_opt_set(ctx->priv_data, "quality", "speed", 0);
            av_opt_set(ctx->priv_data, "usage", "ultralowlatency", 0);
            av_opt_set(ctx->priv_data, "forced-idr", "1", 0);
        } else if (std::strcmp(name, "h264_qsv") == 0) {
            ctx->pix_fmt = AV_PIX_FMT_NV12;
            av_opt_set(ctx->priv_data, "preset", "veryfast", 0);
            av_opt_set(ctx->priv_data, "forced-idr", "1", 0);
        } else {
            ctx->pix_fmt = AV_PIX_FMT_YUV420P;
            int requested_threads = std::max(0, std::min(16, config.x264_threads));
            SYSTEM_INFO sys_info = {};
            GetSystemInfo(&sys_info);
            int effective_threads = (requested_threads == 0) ? std::max(1, (int)sys_info.dwNumberOfProcessors) : requested_threads;
            ctx->thread_count = effective_threads;
            av_opt_set(ctx->priv_data, "preset", config.x264_preset.c_str(), 0);
            av_opt_set(ctx->priv_data, "profile", config.x264_profile.c_str(), 0);
            av_opt_set(ctx->priv_data, "tune", "zerolatency", 0);
            av_opt_set(ctx->priv_data, "forced-idr", "1", 0);
        }

        int open_ret = avcodec_open2(ctx, c, nullptr);
        if (open_ret == 0) {
            v_codec = c;
            video_codec = ctx;
            active_encoder_name = name;
            ffmpeg_log_str("Video encoder", name);
            break;
        } else {
            ffmpeg_log(name, open_ret);
        }
        avcodec_free_context(&ctx);
    }
    if (!v_codec || !video_codec) {
        ffmpeg_log_str("avcodec_open2(video)", "all candidates failed");
        ReleaseSRWLockExclusive(&encode_srw);
        return false;
    }

    AVStream* v_stream = avformat_new_stream(fmt_ctx, v_codec);
    video_stream_idx = v_stream->index;
    v_stream->time_base = video_codec->time_base;
    avcodec_parameters_from_context(v_stream->codecpar, video_codec);

    // ============================================================
    // Настройка аудио кодека
    // ============================================================
    const AVCodec* a_codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    audio_codec = avcodec_alloc_context3(a_codec);
    audio_codec->sample_rate = 44100;
    audio_codec->ch_layout = AV_CHANNEL_LAYOUT_STEREO;
    audio_codec->sample_fmt = AV_SAMPLE_FMT_FLTP;
    audio_codec->bit_rate = config.audio_bitrate;
    int aopen_ret = avcodec_open2(audio_codec, a_codec, nullptr);
    if (aopen_ret < 0) {
        ffmpeg_log("avcodec_open2(audio)", aopen_ret);
        ReleaseSRWLockExclusive(&encode_srw);
        return false;
    }

    AVStream* a_stream = avformat_new_stream(fmt_ctx, a_codec);
    audio_stream_idx = a_stream->index;
    a_stream->time_base = {1, 44100};
    audio_codec->time_base = {1, 44100};
    avcodec_parameters_from_context(a_stream->codecpar, audio_codec);

    // ============================================================
    // avio_open2 с увеличенными таймаутами для RTMP
    // ============================================================
    if (!(fmt_ctx->oformat->flags & AVFMT_NOFILE)) {
        AVDictionary* io_opts = nullptr;
        if (is_rtmp) {
            av_dict_set(&io_opts, "timeout", "15000000", 0);
            av_dict_set(&io_opts, "rw_timeout", "15000000", 0);
            av_dict_set(&io_opts, "listen_timeout", "15", 0);
        }
        int io_ret = avio_open2(&fmt_ctx->pb, output_url.c_str(), AVIO_FLAG_WRITE, nullptr, &io_opts);
        av_dict_free(&io_opts);
        if (io_ret < 0) {
            ffmpeg_log("avio_open2", io_ret);
            ReleaseSRWLockExclusive(&encode_srw);
            return false;
        }
        ffmpeg_log_str("avio_open2", "OK");
    }

    // ============================================================
    // avformat_write_header: БЕЗ tcurl — FFmpeg сам разберёт output_url
    // ============================================================
    AVDictionary* fmt_opts = nullptr;
    if (is_rtmp) {
        av_dict_set(&fmt_opts, "live", "1", 0);
        av_dict_set(&fmt_opts, "rtmp_live", "1", 0);
        av_dict_set(&fmt_opts, "flashver", "FMLE/3.0 (compatible; FMSc/1.0)", 0);
        av_dict_set(&fmt_opts, "rtmp_buffer", "0", 0);
        av_dict_set(&fmt_opts, "timeout", "15000000", 0);
        av_dict_set(&fmt_opts, "rw_timeout", "15000000", 0);
    }

    int hdr_ret = avformat_write_header(fmt_ctx, &fmt_opts);
    av_dict_free(&fmt_opts);

    if (hdr_ret < 0) {
        ffmpeg_log("avformat_write_header", hdr_ret);
        ReleaseSRWLockExclusive(&encode_srw);
        return false;
    }
    ffmpeg_log_str("avformat_write_header", "OK");

    sws_ctx = sws_getContext(width, height, AV_PIX_FMT_BGRA, width, height, video_codec->pix_fmt, SWS_POINT, nullptr, nullptr, nullptr);
    reusable_vframe = av_frame_alloc();
    reusable_vframe->format = video_codec->pix_fmt;
    reusable_vframe->width = width;
    reusable_vframe->height = height;
    av_frame_get_buffer(reusable_vframe, 32);

    reusable_aframe = av_frame_alloc();
    reusable_aframe->format = AV_SAMPLE_FMT_FLTP;
    reusable_aframe->ch_layout = AV_CHANNEL_LAYOUT_STEREO;
    reusable_aframe->sample_rate = 44100;
    reusable_aframe->nb_samples = 2048;
    av_frame_get_buffer(reusable_aframe, 0);

    AVChannelLayout stereo_layout = AV_CHANNEL_LAYOUT_STEREO;
    swr_alloc_set_opts2(&swr_ctx, &stereo_layout, AV_SAMPLE_FMT_FLTP, 44100,
                        &stereo_layout, AV_SAMPLE_FMT_S16, 44100, 0, nullptr);
    swr_init(swr_ctx);

    is_running = true;
    io_thread_running = true;
    h_io_thread = CreateThread(nullptr, 0, io_thread_proc, this, 0, nullptr);
    ReleaseSRWLockExclusive(&encode_srw);
    ffmpeg_log_str("Streamer::init", "completed successfully");
    return true;
}

void Streamer::send_video_frame(unsigned char* bgra_data) {
    if (!is_running) return;

    AcquireSRWLockExclusive(&encode_srw);
    if (!video_codec || !fmt_ctx || !reusable_vframe) {
        ReleaseSRWLockExclusive(&encode_srw);
        return;
    }

    AVFrame* frame = reusable_vframe;
    if (av_frame_make_writable(frame) < 0) {
        ReleaseSRWLockExclusive(&encode_srw);
        return;
    }

    if (video_muted) {
        memset(frame->data[0], 0, (size_t)frame->linesize[0] * height);
        memset(frame->data[1], 128, (size_t)frame->linesize[1] * (height / 2));
        if (frame->format == AV_PIX_FMT_YUV420P && frame->data[2]) {
            memset(frame->data[2], 128, (size_t)frame->linesize[2] * (height / 2));
        }
    } else {
        if (frame->format == AV_PIX_FMT_YUV420P) {
            convert_bgra_to_yuv420p_fast(bgra_data, width, height,
                                         frame->data[0], frame->linesize[0],
                                         frame->data[1], frame->linesize[1],
                                         frame->data[2], frame->linesize[2]);
        } else {
            const uint8_t* src_data[1] = { bgra_data };
            int src_linesize[1] = { width * 4 };
            sws_scale(sws_ctx, src_data, src_linesize, 0, height, frame->data, frame->linesize);
        }

        float br = brightness.load();
        float ct = contrast.load();
        float sat = saturation.load();
        if (std::abs(br) > 0.005f || std::abs(ct - 1.0f) > 0.005f) {
            int br_offset = (int)(br * 255.0f);
            for (int y = 0; y < height; y++) {
                uint8_t* row = frame->data[0] + y * frame->linesize[0];
                for (int x = 0; x < width; x++) {
                    int val = (int)((row[x] - 128) * ct + 128) + br_offset;
                    row[x] = (uint8_t)std::max(0, std::min(255, val));
                }
            }
        }
        if (std::abs(sat - 1.0f) > 0.005f) {
            int uv_h = height / 2;
            if (frame->format == AV_PIX_FMT_YUV420P) {
                int uv_w = width / 2;
                for (int y = 0; y < uv_h; y++) {
                    uint8_t* u_row = frame->data[1] + y * frame->linesize[1];
                    uint8_t* v_row = frame->data[2] + y * frame->linesize[2];
                    for (int x = 0; x < uv_w; x++) {
                        int u = (int)((u_row[x] - 128) * sat + 128);
                        int v = (int)((v_row[x] - 128) * sat + 128);
                        u_row[x] = (uint8_t)std::max(0, std::min(255, u));
                        v_row[x] = (uint8_t)std::max(0, std::min(255, v));
                    }
                }
            } else if (frame->format == AV_PIX_FMT_NV12) {
                for (int y = 0; y < uv_h; y++) {
                    uint8_t* uv_row = frame->data[1] + y * frame->linesize[1];
                    for (int x = 0; x < width; x++) {
                        int c = (int)((uv_row[x] - 128) * sat + 128);
                        uv_row[x] = (uint8_t)std::max(0, std::min(255, c));
                    }
                }
            }
        }
    }

    frame->pts = video_pts_counter++;
    avcodec_send_frame(video_codec, frame);
    frames_sent++;

    ReleaseSRWLockExclusive(&encode_srw);

    AVPacket* pkt = av_packet_alloc();
    while (avcodec_receive_packet(video_codec, pkt) == 0) {
        av_packet_rescale_ts(pkt, video_codec->time_base, fmt_ctx->streams[video_stream_idx]->time_base);
        bytes_sent += pkt->size;
        push_packet(pkt, video_stream_idx);
        pkt = av_packet_alloc();
    }
    av_packet_free(&pkt);
}

void Streamer::send_audio_frame(short* pcm_data, int samples) {
    if (!is_running) return;

    AcquireSRWLockExclusive(&encode_srw);
    if (!audio_codec || !fmt_ctx || !reusable_aframe || samples <= 0) {
        ReleaseSRWLockExclusive(&encode_srw);
        return;
    }

    AVFrame* frame = reusable_aframe;
    if (av_frame_make_writable(frame) < 0) {
        ReleaseSRWLockExclusive(&encode_srw);
        return;
    }

    const uint8_t* in_data[1] = { (const uint8_t*)pcm_data };
    int nb_samples = samples / 2;
    if (nb_samples > frame->nb_samples) nb_samples = frame->nb_samples;
    int converted = swr_convert(swr_ctx, frame->data, nb_samples, in_data, nb_samples);

    if (converted > 0) {
        frame->nb_samples = converted;
        frame->pts = audio_pts_counter;
        audio_pts_counter += converted;
        avcodec_send_frame(audio_codec, frame);
    }
    ReleaseSRWLockExclusive(&encode_srw);

    if (converted > 0) {
        AVPacket* pkt = av_packet_alloc();
        while (avcodec_receive_packet(audio_codec, pkt) == 0) {
            av_packet_rescale_ts(pkt, audio_codec->time_base, fmt_ctx->streams[audio_stream_idx]->time_base);
            bytes_sent += pkt->size;
            push_packet(pkt, audio_stream_idx);
            pkt = av_packet_alloc();
        }
        av_packet_free(&pkt);
    }
}

void Streamer::close() {
    if (!is_running.exchange(false)) return;

    ffmpeg_log_str("Streamer::close", "closing");

    AcquireSRWLockExclusive(&encode_srw);
    if (video_codec) {
        avcodec_send_frame(video_codec, nullptr);
        AVPacket* pkt = av_packet_alloc();
        while (avcodec_receive_packet(video_codec, pkt) == 0) {
            av_packet_rescale_ts(pkt, video_codec->time_base, fmt_ctx->streams[video_stream_idx]->time_base);
            push_packet(pkt, video_stream_idx);
            pkt = av_packet_alloc();
        }
        av_packet_free(&pkt);
    }
    if (audio_codec) {
        avcodec_send_frame(audio_codec, nullptr);
        AVPacket* pkt = av_packet_alloc();
        while (avcodec_receive_packet(audio_codec, pkt) == 0) {
            av_packet_rescale_ts(pkt, audio_codec->time_base, fmt_ctx->streams[audio_stream_idx]->time_base);
            push_packet(pkt, audio_stream_idx);
            pkt = av_packet_alloc();
        }
        av_packet_free(&pkt);
    }
    ReleaseSRWLockExclusive(&encode_srw);

    io_thread_running = false;
    SetEvent(h_queue_event);
    if (h_io_thread) {
        WaitForSingleObject(h_io_thread, INFINITE);
        CloseHandle(h_io_thread);
        h_io_thread = nullptr;
    }

    packet_queue.drain();

    AcquireSRWLockExclusive(&encode_srw);
    if (fmt_ctx) {
        av_write_trailer(fmt_ctx);
        if (!(fmt_ctx->oformat->flags & AVFMT_NOFILE))
            avio_closep(&fmt_ctx->pb);
        avformat_free_context(fmt_ctx);
        fmt_ctx = nullptr;
    }
    if (reusable_vframe) { av_frame_free(&reusable_vframe); reusable_vframe = nullptr; }
    if (reusable_aframe) { av_frame_free(&reusable_aframe); reusable_aframe = nullptr; }
    if (sws_ctx) { sws_freeContext(sws_ctx); sws_ctx = nullptr; }
    if (swr_ctx) { swr_free(&swr_ctx); swr_ctx = nullptr; }
    if (video_codec) { avcodec_free_context(&video_codec); video_codec = nullptr; }
    if (audio_codec) { avcodec_free_context(&audio_codec); audio_codec = nullptr; }
    ReleaseSRWLockExclusive(&encode_srw);

    ffmpeg_log_str("Streamer::close", "closed");
}

Streamer::~Streamer() {
    close();
    if (h_queue_event) CloseHandle(h_queue_event);
}