#pragma once
#include <windows.h>
#include <string>
#include <cstdint>
#include <atomic>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

struct StreamConfig {
    int width = 1280;
    int height = 720;
    int fps = 30;
    int video_bitrate = 2500000;
    int audio_bitrate = 160000;
    std::string video_encoder = "auto";
    std::string x264_preset = "ultrafast";
    int x264_threads = 2;
    int frame_skip = 1;
    int static_skip_thresh = 0;
    std::string x264_profile = "high";
    int keyint_sec = 2;
    std::string save_path = "output.mp4";
    bool record_local = true;
};

// ============================================================
// LOCK-FREE SPSC Ring Buffer для AVPacket*
// Писатель: send_video_frame / send_audio_frame (рабочий поток)
// Читатель: io_thread_proc (IO поток)
// ============================================================
struct PacketQueue {
    static const size_t CAPACITY = 4096;
    AVPacket* buffer[CAPACITY];
    volatile LONG head;
    volatile LONG tail;

    PacketQueue() : head(0), tail(0) {
        for (size_t i = 0; i < CAPACITY; ++i) buffer[i] = nullptr;
    }

    bool push(AVPacket* pkt) {
        LONG t = tail;
        LONG next = (t + 1) % (LONG)CAPACITY;
        if (next == head) return false; // full
        buffer[t] = pkt;
        InterlockedExchange(&tail, next);
        return true;
    }

    AVPacket* pop() {
        LONG h = head;
        if (h == tail) return nullptr; // empty
        AVPacket* pkt = buffer[h];
        buffer[h] = nullptr;
        InterlockedExchange(&head, (h + 1) % (LONG)CAPACITY);
        return pkt;
    }

    void drain() {
        LONG h = head;
        LONG t = tail;
        while (h != t) {
            if (buffer[h]) {
                av_packet_free(&buffer[h]);
                buffer[h] = nullptr;
            }
            h = (h + 1) % (LONG)CAPACITY;
        }
        head = tail = 0;
    }
};

class Streamer {
public:
    Streamer();
    bool init(const StreamConfig& config, const std::string& rtmp_url, const std::string& stream_key);
    void send_video_frame(unsigned char* bgra_data);
    void send_audio_frame(short* pcm_data, int samples);
    void close();
    ~Streamer();

    std::string get_active_encoder() const { return active_encoder_name; }

    std::atomic<bool>     video_muted{false};
    std::atomic<uint64_t> frames_sent{0};
    std::atomic<uint64_t> bytes_sent{0};
    std::atomic<float>    brightness{0.0f};
    std::atomic<float>    contrast{1.0f};
    std::atomic<float>    saturation{1.0f};
    std::atomic<bool>     is_running{false};

private:
    static DWORD WINAPI io_thread_proc(LPVOID param);
    void push_packet(AVPacket* pkt, int stream_index);

    struct AVFormatContext* fmt_ctx = nullptr;
    struct AVCodecContext*  video_codec = nullptr;
    struct AVCodecContext*  audio_codec = nullptr;
    struct SwsContext*      sws_ctx = nullptr;
    struct SwrContext*      swr_ctx = nullptr;
    struct AVFrame*         reusable_vframe = nullptr;
    struct AVFrame*         reusable_aframe = nullptr;

    std::string active_encoder_name = "libx264";

    // SRW Lock — легковесная замена CriticalSection
    SRWLOCK encode_srw;

    // Lock-free очередь пакетов (SPSC)
    PacketQueue packet_queue;

    HANDLE h_io_thread = nullptr;
    HANDLE h_queue_event = nullptr;
    std::atomic<bool> io_thread_running{false};

    int video_stream_idx = -1;
    int audio_stream_idx = -1;
    int width = 0, height = 0, fps = 0;

    int64_t video_pts_counter = 0;
    int64_t audio_pts_counter = 0;
    LARGE_INTEGER qpc_freq;
    LARGE_INTEGER qpc_start;
};