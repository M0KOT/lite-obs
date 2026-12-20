#include <initguid.h>
DEFINE_GUID(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 0x00000003, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
#include "audio.h"
#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" {
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
}

static const PROPERTYKEY PKDFN = {
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } },
    14
};

static std::string wide_to_utf8(const std::wstring& wstr) {
    if (wstr.empty()) return "";
    int size_needed = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), nullptr, 0, nullptr, nullptr);
    std::string strTo(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), &strTo[0], size_needed, nullptr, nullptr);
    return strTo;
}

static void enumerate_flow(IMMDeviceEnumerator* pEnumerator, EDataFlow flow, bool is_loopback, std::vector<AudioDevice>& out_devices) {
    IMMDeviceCollection* pCollection = nullptr;
    if (FAILED(pEnumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &pCollection))) return;
    UINT count = 0;
    pCollection->GetCount(&count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice* pDevice = nullptr;
        if (SUCCEEDED(pCollection->Item(i, &pDevice))) {
            LPWSTR wstrID = nullptr;
            if (SUCCEEDED(pDevice->GetId(&wstrID))) {
                IPropertyStore* pProps = nullptr;
                if (SUCCEEDED(pDevice->OpenPropertyStore(STGM_READ, &pProps))) {
                    PROPVARIANT varName;
                    PropVariantInit(&varName);
                    if (SUCCEEDED(pProps->GetValue(PKDFN, &varName))) {
                        AudioDevice dev;
                        std::wstring raw_name = varName.pwszVal ? varName.pwszVal : L"Unknown Device";
                        std::string prefix = is_loopback ? "[System] " : "[Mic] ";
                        dev.name = prefix + wide_to_utf8(raw_name);
                        dev.id = wstrID;
                        dev.is_loopback = is_loopback;
                        out_devices.push_back(dev);
                        PropVariantClear(&varName);
                    }
                    pProps->Release();
                }
                CoTaskMemFree(wstrID);
            }
            pDevice->Release();
        }
    }
    pCollection->Release();
}

bool AudioChannel::init(const std::wstring& device_id, bool is_loopback) {
    close();
    is_loopback_mode = is_loopback;
    dc_prev_in_l = dc_prev_out_l = dc_prev_in_r = dc_prev_out_r = 0.0f;
    lp_l = lp_r = hp_l = hp_r = 0.0f;
    gate_envelope = 1.0f;
    comp_envelope = 0.0f;
    delay_idx = 0;
    std::memset(delay_line_r, 0, sizeof(delay_line_r));

    // COM больше НЕ инициализируем здесь — это делает capture_thread_proc
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&enumerator);
    if (FAILED(hr)) return false;

    EDataFlow flow = is_loopback ? eRender : eCapture;
    if (device_id.empty()) {
        hr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, &device);
    } else {
        hr = enumerator->GetDevice(device_id.c_str(), &device);
    }
    if (FAILED(hr)) { close(); return false; }

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
    if (FAILED(hr)) { close(); return false; }

    hr = client->GetMixFormat(&mix_format);
    if (FAILED(hr)) { close(); return false; }

    DWORD stream_flags = is_loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, stream_flags, 1000000, 0, mix_format, nullptr);
    if (FAILED(hr)) { close(); return false; }

    hr = client->GetService(__uuidof(IAudioCaptureClient), (void**)&capture_client);
    if (FAILED(hr)) { close(); return false; }

    AVChannelLayout stereo_layout = AV_CHANNEL_LAYOUT_STEREO;
    swr_alloc_set_opts2(&swr,
                        &stereo_layout, AV_SAMPLE_FMT_FLT, 44100,
                        &stereo_layout, AV_SAMPLE_FMT_FLT, mix_format->nSamplesPerSec,
                        0, nullptr);
    if (!swr || swr_init(swr) < 0) { close(); return false; }

    client->Start();
    active = true;
    return true;
}

int AudioChannel::pull_float_44100(std::vector<float>& out_stereo) {
    out_stereo.clear();
    if (!active || !mix_format || !swr) return 0;

    UINT32 packet_size = 0;
    if (FAILED(capture_client->GetNextPacketSize(&packet_size)) || packet_size == 0) {
        current_peak = current_peak * 0.90f;
        return 0;
    }

    bool is_float = (mix_format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    int bits_per_sample = mix_format->wBitsPerSample;
    int valid_bits = bits_per_sample;
    if (mix_format->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        WAVEFORMATEXTENSIBLE* ext = (WAVEFORMATEXTENSIBLE*)mix_format;
        is_float = (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        if (ext->Samples.wValidBitsPerSample > 0) {
            valid_bits = ext->Samples.wValidBitsPerSample;
        }
    }

    int src_channels = mix_format->nChannels;
    int src_rate = mix_format->nSamplesPerSec;
    int bytes_per_sample = bits_per_sample / 8;

    float vol = muted ? 0.0f : volume.load();
    float gate_db = noise_gate_db.load();
    float gate_thresh = (gate_db <= -59.0f) ? 0.0f : std::pow(10.0f, gate_db / 20.0f);
    float bass_gain = std::pow(10.0f, eq_bass_db.load() / 20.0f);
    float mid_gain  = std::pow(10.0f, eq_mid_db.load() / 20.0f);
    float treb_gain = std::pow(10.0f, eq_treble_db.load() / 20.0f);
    float width = stereo_width.load();
    bool use_comp = compressor_on.load();
    float max_peak = 0.0f;

    while (packet_size > 0) {
        BYTE* data = nullptr;
        UINT32 num_frames = 0;
        DWORD flags = 0;
        if (FAILED(capture_client->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr))) break;

        if (num_frames > 0) {
            std::vector<float> in_stereo(num_frames * 2, 0.0f);
            for (UINT32 i = 0; i < num_frames; i++) {
                float l = 0.0f, r = 0.0f;
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data && bytes_per_sample > 0) {
                    auto read_ch = [&](int ch) -> float {
                        const BYTE* ptr = data + (i * src_channels + ch) * bytes_per_sample;
                        if (is_float && bytes_per_sample == 4) return *(const float*)ptr;
                        if (!is_float && bytes_per_sample == 2) return (*(const int16_t*)ptr) / 32768.0f;
                        if (!is_float && bytes_per_sample == 3) {
                            int32_t val = (ptr[0] << 8) | (ptr[1] << 16) | (ptr[2] << 24);
                            return (val >> 8) / 8388608.0f;
                        }
                        if (!is_float && bytes_per_sample == 4) {
                            int32_t val = *(const int32_t*)ptr;
                            if (valid_bits == 24) return (val >> 8) / 8388608.0f;
                            return val / 2147483648.0f;
                        }
                        return 0.0f;
                    };
                    l = read_ch(0);
                    r = (src_channels > 1) ? read_ch(1) : l;
                }

                float out_l = l - dc_prev_in_l + 0.995f * dc_prev_out_l;
                dc_prev_in_l = l;
                dc_prev_out_l = out_l;
                float out_r = r - dc_prev_in_r + 0.995f * dc_prev_out_r;
                dc_prev_in_r = r;
                dc_prev_out_r = out_r;
                in_stereo[i * 2] = out_l;
                in_stereo[i * 2 + 1] = out_r;
            }

            int max_out_frames = (int)av_rescale_rnd(swr_get_delay(swr, src_rate) + num_frames, 44100, src_rate, AV_ROUND_UP);
            std::vector<float> resampled(max_out_frames * 2);
            const uint8_t* in_ptr[1] = { (const uint8_t*)in_stereo.data() };
            uint8_t* out_ptr[1] = { (uint8_t*)resampled.data() };
            int converted_frames = swr_convert(swr, out_ptr, max_out_frames, in_ptr, num_frames);

            for (int f = 0; f < converted_frames; f++) {
                float fl = resampled[f * 2];
                float fr = resampled[f * 2 + 1];

                if (!is_loopback_mode && gate_thresh > 0.0f) {
                    float level = std::max(std::abs(fl), std::abs(fr));
                    float target_env = (level >= gate_thresh) ? 1.0f : 0.0f;
                    float coeff = (target_env > gate_envelope) ? 0.01f : 0.0005f;
                    gate_envelope += coeff * (target_env - gate_envelope);
                    fl *= gate_envelope;
                    fr *= gate_envelope;
                }

                lp_l += 0.025f * (fl - lp_l);
                lp_r += 0.025f * (fr - lp_r);
                hp_l += 0.45f * (fl - hp_l);
                hp_r += 0.45f * (fr - hp_r);
                float high_l = fl - hp_l;
                float high_r = fr - hp_r;
                float mid_l  = hp_l - lp_l;
                float mid_r  = hp_r - lp_r;
                fl = lp_l * bass_gain + mid_l * mid_gain + high_l * treb_gain;
                fr = lp_r * bass_gain + mid_r * mid_gain + high_r * treb_gain;

                if (use_comp) {
                    float peak_in = std::max(std::abs(fl), std::abs(fr));
                    float env_coeff = (peak_in > comp_envelope) ? 0.005f : 0.0002f;
                    comp_envelope += env_coeff * (peak_in - comp_envelope);
                    const float comp_thresh = 0.125f;
                    float comp_gain = 1.35f;
                    if (comp_envelope > comp_thresh) {
                        float over = comp_envelope / comp_thresh;
                        comp_gain *= std::pow(over, -0.66f);
                    }
                    fl *= comp_gain;
                    fr *= comp_gain;
                }

                float delayed_r = delay_line_r[delay_idx];
                delay_line_r[delay_idx] = fr;
                delay_idx = (delay_idx + 1) % DELAY_BUF_SIZE;
                if (width > 1.01f) {
                    float spatial = (width - 1.0f) * 0.35f;
                    fr = fr * (1.0f - spatial * 0.5f) + delayed_r * spatial;
                }
                float mid = (fl + fr) * 0.5f;
                float side = (fl - fr) * 0.5f * std::min(1.8f, width);
                fl = mid + side;
                fr = mid - side;

                fl *= vol;
                fr *= vol;
                max_peak = std::max(max_peak, std::max(std::abs(fl), std::abs(fr)));
                out_stereo.push_back(fl);
                out_stereo.push_back(fr);
            }
        }
        capture_client->ReleaseBuffer(num_frames);
        if (FAILED(capture_client->GetNextPacketSize(&packet_size))) break;
    }

    current_peak = std::max(max_peak, current_peak.load() * 0.88f);
    return (int)(out_stereo.size() / 2);
}

void AudioChannel::close() {
    active = false;
    if (client) { client->Stop(); client->Release(); client = nullptr; }
    if (capture_client) { capture_client->Release(); capture_client = nullptr; }
    if (device) { device->Release(); device = nullptr; }
    if (enumerator) { enumerator->Release(); enumerator = nullptr; }
    if (mix_format) { CoTaskMemFree(mix_format); mix_format = nullptr; }
    if (swr) { swr_free(&swr); swr = nullptr; }
    current_peak = 0.0f;
    // CoUninitialize больше НЕ зовём здесь — это делает capture_thread_proc
}

AudioChannel::~AudioChannel() {
    close();
}

AudioCapture::AudioCapture() {
    InitializeCriticalSection(&fifo_cs);
    h_audio_event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
}

std::vector<AudioDevice> AudioCapture::get_devices() {
    std::vector<AudioDevice> devices;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool need_uninit = SUCCEEDED(hr);
    IMMDeviceEnumerator* pEnumerator = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
    if (SUCCEEDED(hr)) {
        enumerate_flow(pEnumerator, eCapture, false, devices);
        enumerate_flow(pEnumerator, eRender, true, devices);
        pEnumerator->Release();
    }
    if (need_uninit) CoUninitialize();
    return devices;
}

static inline float soft_limit(float x) {
    if (x > 0.85f) return 0.85f + 0.15f * std::tanh((x - 0.85f) / 0.15f);
    if (x < -0.85f) return -0.85f + 0.15f * std::tanh((x + 0.85f) / 0.15f);
    return x;
}

DWORD WINAPI AudioCapture::capture_thread_proc(LPVOID param) {
    AudioCapture* self = (AudioCapture*)param;

    // Инициализируем COM именно в этом потоке — WASAPI объекты потоко-зависимы
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool com_ok = SUCCEEDED(hr);

    std::vector<float> mic_fifo;
    std::vector<float> sys_fifo;
    std::vector<float> mic_buf;
    std::vector<float> sys_buf;
    LARGE_INTEGER freq, last_qpc;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&last_qpc);
    double silent_acc = 0.0;

    while (self->running.load()) {
        if (self->mic.active) {
            self->mic.pull_float_44100(mic_buf);
            if (!mic_buf.empty()) mic_fifo.insert(mic_fifo.end(), mic_buf.begin(), mic_buf.end());
        }
        if (self->sys.active) {
            self->sys.pull_float_44100(sys_buf);
            if (!sys_buf.empty()) sys_fifo.insert(sys_fifo.end(), sys_buf.begin(), sys_buf.end());
        }

        LARGE_INTEGER now_qpc;
        QueryPerformanceCounter(&now_qpc);
        double elapsed_sec = (double)(now_qpc.QuadPart - last_qpc.QuadPart) / (double)freq.QuadPart;
        last_qpc = now_qpc;

        int mic_frames = (int)(mic_fifo.size() / 2);
        int sys_frames = (int)(sys_fifo.size() / 2);
        int frames_to_mix = 0;

        if (self->mic.active && !self->sys.active) {
            frames_to_mix = mic_frames;
        } else if (!self->mic.active && self->sys.active) {
            if (sys_frames > 0) {
                frames_to_mix = sys_frames;
                silent_acc = 0.0;
            } else {
                silent_acc += elapsed_sec * 44100.0;
                frames_to_mix = (int)silent_acc;
                silent_acc -= frames_to_mix;
            }
        } else if (self->mic.active && self->sys.active) {
            frames_to_mix = mic_frames;
        }

        if (frames_to_mix > 0) {
            bool use_lim = self->limiter_enabled.load();
            std::vector<short> mixed(frames_to_mix * 2);
            for (int i = 0; i < frames_to_mix; i++) {
                float l = 0.0f, r = 0.0f;
                if (i < mic_frames) {
                    l += mic_fifo[i * 2];
                    r += mic_fifo[i * 2 + 1];
                }
                if (i < sys_frames) {
                    l += sys_fifo[i * 2];
                    r += sys_fifo[i * 2 + 1];
                }
                if (use_lim) {
                    l = soft_limit(l);
                    r = soft_limit(r);
                } else {
                    l = std::max(-1.0f, std::min(1.0f, l));
                    r = std::max(-1.0f, std::min(1.0f, r));
                }
                mixed[i * 2] = (short)(l * 32767.0f);
                mixed[i * 2 + 1] = (short)(r * 32767.0f);
            }

            if (mic_frames > 0) {
                int erase_m = std::min(frames_to_mix, mic_frames) * 2;
                mic_fifo.erase(mic_fifo.begin(), mic_fifo.begin() + erase_m);
            }
            if (sys_frames > 0) {
                int erase_s = std::min(frames_to_mix, sys_frames) * 2;
                sys_fifo.erase(sys_fifo.begin(), sys_fifo.begin() + erase_s);
            }

            EnterCriticalSection(&self->fifo_cs);
            self->output_fifo.insert(self->output_fifo.end(), mixed.begin(), mixed.end());
            if (self->output_fifo.size() > 88200) {
                self->output_fifo.erase(self->output_fifo.begin(), self->output_fifo.end() - 88200);
            }
            LeaveCriticalSection(&self->fifo_cs);
        }

        // Вместо Sleep(5) — ждём событие с коротким таймаутом
        WaitForSingleObject(self->h_audio_event, 5);
    }

    if (com_ok) CoUninitialize();
    return 0;
}

bool AudioCapture::init(const std::wstring& mic_id, bool enable_mic,
                        const std::wstring& sys_id, bool enable_sys) {
    close();
    bool ok_mic = enable_mic ? mic.init(mic_id, false) : false;
    bool ok_sys = enable_sys ? sys.init(sys_id, true) : false;
    if (ok_mic || ok_sys) {
        running = true;
        h_thread = CreateThread(nullptr, 0, capture_thread_proc, this, 0, nullptr);
        if (h_thread) SetThreadPriority(h_thread, THREAD_PRIORITY_ABOVE_NORMAL);
        return true;
    }
    return false;
}

int AudioCapture::get_samples(short* buffer, int max_samples) {
    EnterCriticalSection(&fifo_cs);
    int avail = (int)output_fifo.size();
    if (avail == 0) {
        LeaveCriticalSection(&fifo_cs);
        return 0;
    }
    int to_copy = std::min(avail, max_samples);
    memcpy(buffer, output_fifo.data(), to_copy * sizeof(short));
    output_fifo.erase(output_fifo.begin(), output_fifo.begin() + to_copy);
    LeaveCriticalSection(&fifo_cs);
    return to_copy;
}

void AudioCapture::close() {
    running = false;
    if (h_audio_event) SetEvent(h_audio_event); // разбудить поток
    if (h_thread) {
        WaitForSingleObject(h_thread, 2000);
        CloseHandle(h_thread);
        h_thread = nullptr;
    }
    mic.close();
    sys.close();
    EnterCriticalSection(&fifo_cs);
    output_fifo.clear();
    LeaveCriticalSection(&fifo_cs);
}

AudioCapture::~AudioCapture() {
    close();
    DeleteCriticalSection(&fifo_cs);
    if (h_audio_event) { CloseHandle(h_audio_event); h_audio_event = nullptr; }
}