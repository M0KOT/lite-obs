#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <string>
#include <vector>
#include <atomic>

struct AudioDevice {
    std::string name;
    std::wstring id;
    bool is_loopback = false;
};

class AudioChannel {
public:
    bool init(const std::wstring& device_id, bool is_loopback);
    int pull_float_44100(std::vector<float>& out_stereo);
    void close();
    ~AudioChannel();

    std::atomic<bool> active{false};
    std::atomic<bool> muted{false};
    std::atomic<float> volume{1.0f};
    std::atomic<float> current_peak{0.0f};
    std::atomic<float> noise_gate_db{-60.0f};
    std::atomic<float> stereo_width{1.0f};
    std::atomic<float> eq_bass_db{0.0f};
    std::atomic<float> eq_mid_db{0.0f};
    std::atomic<float> eq_treble_db{0.0f};
    std::atomic<bool> compressor_on{false};

private:
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture_client = nullptr;
    WAVEFORMATEX* mix_format = nullptr;
    struct SwrContext* swr = nullptr;
    bool is_loopback_mode = false;
    // COM теперь инициализируется в capture_thread_proc, а не в init

    float dc_prev_in_l = 0.0f, dc_prev_out_l = 0.0f;
    float dc_prev_in_r = 0.0f, dc_prev_out_r = 0.0f;
    float gate_envelope = 1.0f;
    float comp_envelope = 0.0f;
    float lp_l = 0.0f, lp_r = 0.0f;
    float hp_l = 0.0f, hp_r = 0.0f;
    static const int DELAY_BUF_SIZE = 512;
    float delay_line_r[DELAY_BUF_SIZE] = {0.0f};
    int delay_idx = 0;
};

class AudioCapture {
public:
    AudioCapture();
    std::vector<AudioDevice> get_devices();
    bool init(const std::wstring& mic_id, bool enable_mic,
              const std::wstring& sys_id, bool enable_sys);
    int get_samples(short* buffer, int max_samples);
    void close();
    ~AudioCapture();

    AudioChannel mic;
    AudioChannel sys;
    std::atomic<bool> limiter_enabled{true};
    std::atomic<bool> running{false};

private:
    static DWORD WINAPI capture_thread_proc(LPVOID param);
    HANDLE h_thread = nullptr;
    HANDLE h_audio_event = nullptr; // Event вместо Sleep(5)
    CRITICAL_SECTION fifo_cs;
    std::vector<short> output_fifo;
};