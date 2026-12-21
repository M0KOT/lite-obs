#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>
#include <windows.h>
#include <shlobj.h>
#include <iostream>
#include <chrono>
#include <atomic>
#include <algorithm>
#include <vector>
#include <cstdio>
#include <fstream>
#include <cstring>
#include "capture.h"
#include "audio.h"
#include "streamer.h"
#include "chat_client.h"
#include "youtube_api.h"
#include "youtube_oauth.h"

Streamer streamer;
AudioCapture audio_capture;
ScreenCapture screen_capture;
ChatClient chat_client;
YouTubeAPI youtube_api;

std::atomic<bool> is_streaming{false};
std::atomic<bool> is_recording{false};
std::atomic<bool> preview_enabled_flag{true};
std::atomic<int64_t> stream_start_time{0};

StreamConfig config;
int capture_mode = 0;
bool disable_aero_monitor = true;

std::vector<WindowInfo> window_list;
int selected_window_idx = 0;

struct PlatformConfig {
    std::string rtmp_url;
    char stream_key[256];
    PlatformConfig() : rtmp_url(""), stream_key() { memset(stream_key, 0, sizeof(stream_key)); }
    PlatformConfig(const std::string& url, const std::string& key) : rtmp_url(url) {
        memset(stream_key, 0, sizeof(stream_key));
        if (!key.empty()) strncpy(stream_key, key.c_str(), sizeof(stream_key) - 1);
    }
};

std::vector<PlatformConfig> platforms = {
    PlatformConfig("rtmp://live.twitch.tv/app", ""),
    PlatformConfig("rtmp://a.rtmp.youtube.com/live2", ""),
    PlatformConfig("rtmp://ingest.kick.com/live", ""),
    PlatformConfig("", "")
};

static const char* platform_names[] = { "Twitch", "YouTube", "Kick", "Custom RTMP" };

int current_platform = 0;
bool show_stream_key = false;

// YouTube OAuth
char yt_client_id[256] = "";
char yt_client_secret[256] = "";
char yt_refresh_token[512] = "";
char yt_broadcast_title[256] = "Live Stream";
char yt_thumbnail_path[512] = "";
bool yt_auto_start = true;
bool yt_auto_stop = true;
static bool yt_broadcast_created = false;
static std::string yt_last_stream_key;
static std::string yt_last_broadcast_id;
static std::string yt_last_watch_url;

// Chat
char chat_channel[64] = "";
int current_chat_platform = 0;

static bool show_stream_setup_modal = false;
static bool show_chat_overlay = false;
static char chat_input[256] = "";
static std::vector<std::string> mock_chat_log = { "System: Welcome to Lite OBS Chat!" };

std::vector<AudioDevice> mic_devices;
std::vector<AudioDevice> sys_devices;
int selected_mic_idx = 0;
int selected_sys_idx = 0;
bool enable_mic_track = true;
bool enable_sys_track = true;

char custom_mic_label[64] = "Microphone";
char custom_sys_label[64] = "Desktop Audio";
char custom_filename[128] = "output.mp4";
std::string save_directory = "";

CRITICAL_SECTION preview_cs;
std::vector<unsigned char> preview_buffer;
int preview_w = 0;
int preview_h = 0;
bool preview_dirty = false;

HANDLE worker_thread_handle = nullptr;

void join_worker_thread() {
    if (worker_thread_handle) {
        WaitForSingleObject(worker_thread_handle, 5000);
        CloseHandle(worker_thread_handle);
        worker_thread_handle = nullptr;
    }
}

DWORD WINAPI streaming_thread_proc(LPVOID lpParam);

void start_worker_thread() {
    join_worker_thread();
    worker_thread_handle = CreateThread(nullptr, 0, streaming_thread_proc, nullptr, 0, nullptr);
}

std::string get_config_path() {
    char exe_path[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
    std::string dir(exe_path);
    size_t pos = dir.find_last_of("\\/");
    if (pos != std::string::npos) dir = dir.substr(0, pos);
    return dir + "\\config.ini";
}

void save_config() {
    std::ofstream out(get_config_path());
    if (!out.is_open()) return;
    out << "width=" << config.width << "\n";
    out << "height=" << config.height << "\n";
    out << "fps=" << config.fps << "\n";
    out << "capture_mode=" << capture_mode << "\n";
    out << "disable_aero_monitor=" << (disable_aero_monitor ? 1 : 0) << "\n";
    out << "video_bitrate=" << config.video_bitrate << "\n";
    out << "audio_bitrate=" << config.audio_bitrate << "\n";
    out << "video_encoder=" << config.video_encoder << "\n";
    out << "x264_preset=" << config.x264_preset << "\n";
    out << "x264_threads=" << config.x264_threads << "\n";
    out << "x264_profile=" << config.x264_profile << "\n";
    out << "keyint_sec=" << config.keyint_sec << "\n";
    out << "brightness=" << streamer.brightness.load() << "\n";
    out << "contrast=" << streamer.contrast.load() << "\n";
    out << "saturation=" << streamer.saturation.load() << "\n";
    out << "record_local=" << (config.record_local ? 1 : 0) << "\n";
    out << "save_directory=" << save_directory << "\n";
    out << "custom_filename=" << custom_filename << "\n";
    out << "save_path=" << config.save_path << "\n";
    out << "current_platform=" << current_platform << "\n";
    for (size_t i = 0; i < platforms.size(); ++i) {
        out << "platform_" << i << "_url=" << platforms[i].rtmp_url << "\n";
        out << "platform_" << i << "_key=" << platforms[i].stream_key << "\n";
    }
    out << "yt_client_id=" << yt_client_id << "\n";
    out << "yt_client_secret=" << yt_client_secret << "\n";
    out << "yt_refresh_token=" << yt_refresh_token << "\n";
    out << "yt_broadcast_title=" << yt_broadcast_title << "\n";
    out << "yt_thumbnail_path=" << yt_thumbnail_path << "\n";
    out << "yt_auto_start=" << (yt_auto_start ? 1 : 0) << "\n";
    out << "yt_auto_stop=" << (yt_auto_stop ? 1 : 0) << "\n";
    out << "chat_channel=" << chat_channel << "\n";
    out << "chat_platform_idx=" << current_chat_platform << "\n";
    out << "enable_mic_track=" << (enable_mic_track ? 1 : 0) << "\n";
    out << "enable_sys_track=" << (enable_sys_track ? 1 : 0) << "\n";
    out << "selected_mic_idx=" << selected_mic_idx << "\n";
    out << "selected_sys_idx=" << selected_sys_idx << "\n";
    out << "custom_mic_label=" << custom_mic_label << "\n";
    out << "custom_sys_label=" << custom_sys_label << "\n";
    out << "mic_volume=" << audio_capture.mic.volume.load() << "\n";
    out << "sys_volume=" << audio_capture.sys.volume.load() << "\n";
    out << "mic_width=" << audio_capture.mic.stereo_width.load() << "\n";
    out << "sys_width=" << audio_capture.sys.stereo_width.load() << "\n";
    out << "mic_bass=" << audio_capture.mic.eq_bass_db.load() << "\n";
    out << "mic_mid=" << audio_capture.mic.eq_mid_db.load() << "\n";
    out << "mic_treb=" << audio_capture.mic.eq_treble_db.load() << "\n";
    out << "sys_bass=" << audio_capture.sys.eq_bass_db.load() << "\n";
    out << "sys_mid=" << audio_capture.sys.eq_mid_db.load() << "\n";
    out << "sys_treb=" << audio_capture.sys.eq_treble_db.load() << "\n";
    out << "mic_gate_db=" << audio_capture.mic.noise_gate_db.load() << "\n";
    out << "mic_comp=" << (audio_capture.mic.compressor_on.load() ? 1 : 0) << "\n";
    out << "sys_comp=" << (audio_capture.sys.compressor_on.load() ? 1 : 0) << "\n";
    out << "limiter_enabled=" << (audio_capture.limiter_enabled.load() ? 1 : 0) << "\n";
}

void load_config() {
    std::ifstream in(get_config_path());
    if (!in.is_open()) return;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "width") config.width = std::max(160, std::stoi(v));
        else if (k == "height") config.height = std::max(120, std::stoi(v));
        else if (k == "fps") config.fps = std::max(10, std::min(240, std::stoi(v)));
        else if (k == "capture_mode") capture_mode = std::stoi(v);
        else if (k == "disable_aero_monitor") disable_aero_monitor = (std::stoi(v) != 0);
        else if (k == "video_bitrate") config.video_bitrate = std::stoi(v);
        else if (k == "audio_bitrate") config.audio_bitrate = std::stoi(v);
        else if (k == "video_encoder" && !v.empty()) config.video_encoder = v;
        else if (k == "x264_preset" && !v.empty()) config.x264_preset = v;
        else if (k == "x264_threads") config.x264_threads = std::max(0, std::min(16, std::stoi(v)));
        else if (k == "x264_profile" && !v.empty()) config.x264_profile = v;
        else if (k == "keyint_sec") config.keyint_sec = std::max(1, std::min(10, std::stoi(v)));
        else if (k == "brightness") streamer.brightness = std::stof(v);
        else if (k == "contrast") streamer.contrast = std::stof(v);
        else if (k == "saturation") streamer.saturation = std::stof(v);
        else if (k == "record_local") config.record_local = (std::stoi(v) != 0);
        else if (k == "save_directory") save_directory = v;
        else if (k == "custom_filename") { strncpy(custom_filename, v.c_str(), 127); custom_filename[127] = 0; }
        else if (k == "save_path" && !v.empty()) config.save_path = v;
        else if (k == "current_platform") current_platform = std::stoi(v);
        else if (k.find("platform_") == 0 && k.find("_url") != std::string::npos) {
            int idx = std::stoi(k.substr(9, k.find("_url") - 9));
            if (idx >= 0 && idx < (int)platforms.size()) platforms[idx].rtmp_url = v;
        }
        else if (k.find("platform_") == 0 && k.find("_key") != std::string::npos) {
            int idx = std::stoi(k.substr(9, k.find("_key") - 9));
            if (idx >= 0 && idx < (int)platforms.size()) {
                strncpy(platforms[idx].stream_key, v.c_str(), 255);
                platforms[idx].stream_key[255] = 0;
            }
        }
        else if (k == "yt_client_id") { strncpy(yt_client_id, v.c_str(), 255); yt_client_id[255] = 0; }
        else if (k == "yt_client_secret") { strncpy(yt_client_secret, v.c_str(), 255); yt_client_secret[255] = 0; }
        else if (k == "yt_refresh_token") { strncpy(yt_refresh_token, v.c_str(), 511); yt_refresh_token[511] = 0; }
        else if (k == "yt_broadcast_title") { strncpy(yt_broadcast_title, v.c_str(), 255); yt_broadcast_title[255] = 0; }
        else if (k == "yt_thumbnail_path") { strncpy(yt_thumbnail_path, v.c_str(), 511); yt_thumbnail_path[511] = 0; }
        else if (k == "yt_auto_start") yt_auto_start = (std::stoi(v) != 0);
        else if (k == "yt_auto_stop") yt_auto_stop = (std::stoi(v) != 0);
        else if (k == "chat_channel") { strncpy(chat_channel, v.c_str(), 63); chat_channel[63] = 0; }
        else if (k == "chat_platform_idx") current_chat_platform = std::stoi(v);
        else if (k == "enable_mic_track") enable_mic_track = (std::stoi(v) != 0);
        else if (k == "enable_sys_track") enable_sys_track = (std::stoi(v) != 0);
        else if (k == "selected_mic_idx") selected_mic_idx = std::stoi(v);
        else if (k == "selected_sys_idx") selected_sys_idx = std::stoi(v);
        else if (k == "custom_mic_label") { strncpy(custom_mic_label, v.c_str(), 63); custom_mic_label[63] = 0; }
        else if (k == "custom_sys_label") { strncpy(custom_sys_label, v.c_str(), 63); custom_sys_label[63] = 0; }
        else if (k == "mic_volume") audio_capture.mic.volume = std::stof(v);
        else if (k == "sys_volume") audio_capture.sys.volume = std::stof(v);
        else if (k == "mic_width") audio_capture.mic.stereo_width = std::stof(v);
        else if (k == "sys_width") audio_capture.sys.stereo_width = std::stof(v);
        else if (k == "mic_bass") audio_capture.mic.eq_bass_db = std::stof(v);
        else if (k == "mic_mid") audio_capture.mic.eq_mid_db = std::stof(v);
        else if (k == "mic_treb") audio_capture.mic.eq_treble_db = std::stof(v);
        else if (k == "sys_bass") audio_capture.sys.eq_bass_db = std::stof(v);
        else if (k == "sys_mid") audio_capture.sys.eq_mid_db = std::stof(v);
        else if (k == "sys_treb") audio_capture.sys.eq_treble_db = std::stof(v);
        else if (k == "mic_gate_db") audio_capture.mic.noise_gate_db = std::stof(v);
        else if (k == "mic_comp") audio_capture.mic.compressor_on = (std::stoi(v) != 0);
        else if (k == "sys_comp") audio_capture.sys.compressor_on = (std::stoi(v) != 0);
        else if (k == "limiter_enabled") audio_capture.limiter_enabled = (std::stoi(v) != 0);
    }
    if (selected_mic_idx < 0 || selected_mic_idx >= (int)mic_devices.size()) selected_mic_idx = 0;
    if (selected_sys_idx < 0 || selected_sys_idx >= (int)sys_devices.size()) selected_sys_idx = 0;
}

void ApplyModernDarkTheme() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.PopupRounding = 4.0f;
    style.ScrollbarRounding = 6.0f;
    style.TabRounding = 4.0f;
    style.WindowPadding = ImVec2(10, 10);
    style.FramePadding = ImVec2(6, 4);
    style.ItemSpacing = ImVec2(6, 5);
    style.ChildBorderSize = 1.0f;
    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg]           = ImVec4(0.11f, 0.12f, 0.14f, 1.00f);
    colors[ImGuiCol_ChildBg]            = ImVec4(0.15f, 0.16f, 0.19f, 1.00f);
    colors[ImGuiCol_Border]             = ImVec4(0.24f, 0.26f, 0.30f, 1.00f);
    colors[ImGuiCol_FrameBg]            = ImVec4(0.20f, 0.22f, 0.26f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]     = ImVec4(0.26f, 0.29f, 0.34f, 1.00f);
    colors[ImGuiCol_FrameBgActive]      = ImVec4(0.30f, 0.34f, 0.40f, 1.00f);
    colors[ImGuiCol_Button]             = ImVec4(0.23f, 0.26f, 0.32f, 1.00f);
    colors[ImGuiCol_ButtonHovered]      = ImVec4(0.30f, 0.35f, 0.43f, 1.00f);
    colors[ImGuiCol_ButtonActive]       = ImVec4(0.18f, 0.45f, 0.78f, 1.00f);
    colors[ImGuiCol_Tab]                = ImVec4(0.18f, 0.20f, 0.24f, 1.00f);
    colors[ImGuiCol_TabHovered]         = ImVec4(0.26f, 0.52f, 0.88f, 0.80f);
    colors[ImGuiCol_TabSelected]        = ImVec4(0.22f, 0.48f, 0.82f, 1.00f);
    colors[ImGuiCol_SliderGrab]         = ImVec4(0.24f, 0.56f, 0.94f, 1.00f);
    colors[ImGuiCol_SliderGrabActive]   = ImVec4(0.35f, 0.65f, 1.00f, 1.00f);
    colors[ImGuiCol_CheckMark]          = ImVec4(0.24f, 0.56f, 0.94f, 1.00f);
    colors[ImGuiCol_Header]             = ImVec4(0.22f, 0.48f, 0.82f, 0.65f);
    colors[ImGuiCol_HeaderHovered]      = ImVec4(0.24f, 0.56f, 0.94f, 0.80f);
    colors[ImGuiCol_HeaderActive]       = ImVec4(0.24f, 0.56f, 0.94f, 1.00f);
    colors[ImGuiCol_Separator]          = ImVec4(0.25f, 0.27f, 0.32f, 1.00f);
    colors[ImGuiCol_Text]               = ImVec4(0.93f, 0.94f, 0.96f, 1.00f);
    colors[ImGuiCol_TextDisabled]       = ImVec4(0.50f, 0.53f, 0.58f, 1.00f);
}

void refresh_audio_lists() {
    mic_devices.clear();
    sys_devices.clear();
    auto all = audio_capture.get_devices();
    for (const auto& d : all) {
        if (d.is_loopback) sys_devices.push_back(d);
        else mic_devices.push_back(d);
    }
    selected_mic_idx = 0;
    selected_sys_idx = 0;
}

void select_save_folder() {
    BROWSEINFO bi = { 0 };
    bi.lpszTitle = "Select Folder for Recordings";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolder(&bi);
    if (pidl != 0) {
        TCHAR path[MAX_PATH];
        if (SHGetPathFromIDList(pidl, path)) {
            save_directory = std::string(path);
            config.save_path = save_directory + "\\" + std::string(custom_filename);
        }
        IMalloc* imalloc = 0;
        if (SUCCEEDED(CoGetMalloc(1, &imalloc))) {
            imalloc->Free(pidl);
            imalloc->Release();
        }
    }
}

void select_thumbnail_file() {
    OPENFILENAMEA ofn = {};
    char file_path[MAX_PATH] = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nullptr;
    ofn.lpstrFilter = "Images (*.jpg;*.jpeg;*.png)\0*.jpg;*.jpeg;*.png\0All Files\0*.*\0";
    ofn.lpstrFile = file_path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = "Select Thumbnail Image";
    if (GetOpenFileNameA(&ofn)) {
        strncpy(yt_thumbnail_path, file_path, 511);
        yt_thumbnail_path[511] = 0;
    }
}

void update_preview_frame(const unsigned char* bgr_data, int w, int h) {
    if (!bgr_data || w <= 0 || h <= 0) return;
    EnterCriticalSection(&preview_cs);
    size_t sz = (size_t)w * h * 4;
    if (preview_buffer.size() != sz) preview_buffer.resize(sz);
    memcpy(preview_buffer.data(), bgr_data, sz);
    preview_w = w;
    preview_h = h;
    preview_dirty = true;
    LeaveCriticalSection(&preview_cs);
}

struct DoubleFrameBuffer {
    unsigned char* buffers[2];
    volatile LONG write_idx;
    volatile LONG read_idx;
    volatile LONG ready;
    size_t size;
    DoubleFrameBuffer() : write_idx(0), read_idx(0), ready(0), size(0) {
        buffers[0] = buffers[1] = nullptr;
    }
    void alloc(size_t sz) {
        size = sz;
        buffers[0] = new unsigned char[sz];
        buffers[1] = new unsigned char[sz];
        memset(buffers[0], 0, sz);
        memset(buffers[1], 0, sz);
    }
    ~DoubleFrameBuffer() {
        delete[] buffers[0];
        delete[] buffers[1];
    }
};

DWORD WINAPI streaming_thread_proc(LPVOID lpParam) {
    StreamConfig local_config = config;
    local_config.width = std::max(160, (local_config.width / 2) * 2);
    local_config.height = std::max(120, (local_config.height / 2) * 2);
    HWND target_win = nullptr;
    if ((capture_mode == 1 || capture_mode == 2) && selected_window_idx >= 0 && selected_window_idx < (int)window_list.size()) {
        target_win = window_list[selected_window_idx].hwnd;
    }
    if (!screen_capture.init(local_config.width, local_config.height, capture_mode, target_win, disable_aero_monitor)) {
        is_streaming = false;
        is_recording = false;
        return 0;
    }
    std::wstring mic_id = L"";
    if (enable_mic_track && selected_mic_idx >= 0 && selected_mic_idx < (int)mic_devices.size()) {
        mic_id = mic_devices[selected_mic_idx].id;
    }
    std::wstring sys_id = L"";
    if (enable_sys_track && selected_sys_idx >= 0 && selected_sys_idx < (int)sys_devices.size()) {
        sys_id = sys_devices[selected_sys_idx].id;
    }
    audio_capture.init(mic_id, enable_mic_track && !mic_devices.empty(),
                       sys_id, enable_sys_track && !sys_devices.empty());
    std::string rtmp_url = is_streaming ? platforms[current_platform].rtmp_url : "";
    std::string key = is_streaming ? platforms[current_platform].stream_key : "";
    if (is_streaming && (rtmp_url.empty() || key.empty())) {
        MessageBoxA(nullptr,
            "RTMP URL or Stream Key is empty. Fill them in the STREAM & OUTPUT panel.",
            "Stream Error", MB_OK | MB_ICONERROR);
        is_streaming = false;
        screen_capture.close();
        audio_capture.close();
        return 0;
    }
    if (!streamer.init(local_config, rtmp_url, key)) {
        MessageBoxA(nullptr,
            "Streamer init failed.\n"
            "Possible reasons:\n"
            "  - Wrong RTMP URL or Stream Key\n"
            "  - Port 1935 is blocked by ISP (try VPN / WARP)\n"
            "  - No internet connection\n"
            "See DebugView for FFmpeg error details.",
            "Stream Error", MB_OK | MB_ICONERROR);
        is_streaming = false;
        is_recording = false;
        screen_capture.close();
        audio_capture.close();
        return 0;
    }
    timeBeginPeriod(1);
    LARGE_INTEGER v_freq, v_start;
    QueryPerformanceFrequency(&v_freq);
    QueryPerformanceCounter(&v_start);
    int64_t last_captured_frame_idx = -1;
    stream_start_time = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::vector<short> audio_fifo;
    audio_fifo.reserve(32768);
    size_t frame_bytes = (size_t)local_config.width * local_config.height * 4;
    std::vector<unsigned char> encode_frame(frame_bytes, 0);
    DoubleFrameBuffer frame_buffer;
    frame_buffer.alloc(frame_bytes);
    std::atomic<bool> cap_run{true};
    struct CapCtx {
        DoubleFrameBuffer* buf;
        size_t bytes;
        std::atomic<bool>* run;
        int target_fps;
    } cap_ctx = { &frame_buffer, frame_bytes, &cap_run, local_config.fps };
    HANDLE hCapThread = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        auto* c = (CapCtx*)p;
        LARGE_INTEGER fq, t0, t1;
        QueryPerformanceFrequency(&fq);
        QueryPerformanceCounter(&t0);
        int64_t cap_idx = -1;
        while (c->run->load()) {
            QueryPerformanceCounter(&t1);
            double el = (double)(t1.QuadPart - t0.QuadPart) / (double)fq.QuadPart;
            int64_t want = (int64_t)(el * c->target_fps);
            if (want > cap_idx) {
                unsigned char* src = screen_capture.get_frame();
                if (src) {
                    LONG w_idx = c->buf->write_idx;
                    memcpy(c->buf->buffers[w_idx], src, c->bytes);
                    InterlockedExchange(&c->buf->write_idx, 1 - w_idx);
                    InterlockedExchange(&c->buf->ready, 1);
                }
                cap_idx = want;
            } else {
                Sleep(1);
            }
        }
        return 0;
    }, &cap_ctx, 0, nullptr);
    if (hCapThread) SetThreadPriority(hCapThread, THREAD_PRIORITY_ABOVE_NORMAL);
    int64_t last_preview_ms = 0;
    while (is_streaming || is_recording) {
        LARGE_INTEGER v_now;
        QueryPerformanceCounter(&v_now);
        double elapsed = (double)(v_now.QuadPart - v_start.QuadPart) / (double)v_freq.QuadPart;
        int64_t current_frame_idx = (int64_t)(elapsed * local_config.fps);
        int step = std::max(1, local_config.frame_skip);
        if ((current_frame_idx - last_captured_frame_idx) >= step &&
            InterlockedCompareExchange(&frame_buffer.ready, 0, 1) == 1) {
            LONG r_idx = frame_buffer.read_idx;
            memcpy(encode_frame.data(), frame_buffer.buffers[r_idx], frame_bytes);
            InterlockedExchange(&frame_buffer.read_idx, 1 - r_idx);
            bool skip_static = false;
            int thresh = local_config.static_skip_thresh;
            if (thresh > 0 && last_captured_frame_idx >= 0) {
                size_t total_px = frame_bytes / 4;
                size_t stride_px = std::max((size_t)1, total_px / 256);
                long diff_sum = 0;
                int checked = 0;
                for (size_t p = 0; p < total_px; p += stride_px) {
                    size_t off = p * 4;
                    diff_sum += std::abs((int)encode_frame[off + 1] - (int)encode_frame[off + 1]);
                    checked++;
                }
                if (checked > 0 && (diff_sum / checked) < thresh) {
                    skip_static = true;
                }
            }
            if (!skip_static) {
                streamer.send_video_frame(encode_frame.data());
            }
            int64_t now_ms = (int64_t)(elapsed * 1000.0);
            if (preview_enabled_flag.load() && (now_ms - last_preview_ms >= 66)) {
                update_preview_frame(encode_frame.data(), local_config.width, local_config.height);
                last_preview_ms = now_ms;
            }
            last_captured_frame_idx = current_frame_idx;
        }
        short temp_audio[16384];
        int samples = audio_capture.get_samples(temp_audio, 16384);
        if (samples > 0) {
            audio_fifo.insert(audio_fifo.end(), temp_audio, temp_audio + samples);
        }
        const int AAC_FRAME_SAMPLES = 2048;
        size_t offset = 0;
        while (audio_fifo.size() - offset >= AAC_FRAME_SAMPLES) {
            streamer.send_audio_frame(audio_fifo.data() + offset, AAC_FRAME_SAMPLES);
            offset += AAC_FRAME_SAMPLES;
        }
        if (offset > 0) {
            audio_fifo.erase(audio_fifo.begin(), audio_fifo.begin() + offset);
        }
        Sleep(1);
    }
    cap_run = false;
    if (hCapThread) {
        WaitForSingleObject(hCapThread, 1000);
        CloseHandle(hCapThread);
    }
    timeEndPeriod(1);
    streamer.close();
    screen_capture.close();
    audio_capture.close();
    return 0;
}

void DrawAudioVUMeter(float peak, bool muted) {
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float width = ImGui::GetContentRegionAvail().x;
    float height = 10.0f;
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    draw_list->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), IM_COL32(30, 32, 38, 255), 3.0f);
    if (!muted && peak > 0.001f) {
        float clamped = std::min(1.0f, peak);
        float fill_w = width * clamped;
        ImU32 col = IM_COL32(46, 204, 113, 255);
        if (clamped > 0.85f) col = IM_COL32(231, 76, 60, 255);
        else if (clamped > 0.65f) col = IM_COL32(241, 196, 15, 255);
        draw_list->AddRectFilled(pos, ImVec2(pos.x + fill_w, pos.y + height), col, 3.0f);
    }
    for (int i = 1; i < 10; i++) {
        float x = pos.x + (width * i / 10.0f);
        draw_list->AddLine(ImVec2(x, pos.y), ImVec2(x, pos.y + height), IM_COL32(20, 22, 26, 180), 1.0f);
    }
    ImGui::Dummy(ImVec2(width, height));
}

void connect_chat() {
    chat_client.disconnect();
    if (strlen(chat_channel) > 0) {
        if (current_chat_platform == 0) {
            chat_client.set_twitch(chat_channel);
            chat_client.connect();
        }
    }
}

int main(int argc, char* argv[]) {
    InitializeCriticalSection(&preview_cs);
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    SDL_Window* window = SDL_CreateWindow("Lite OBS Studio Pro", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1180, 840, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f, nullptr, ImGui::GetIO().Fonts->GetGlyphRangesCyrillic());
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);
    ApplyModernDarkTheme();
    refresh_audio_lists();
    window_list = ScreenCapture::get_windows();
    load_config();

    if (strlen(yt_client_id) > 0 && strlen(yt_client_secret) > 0 && strlen(yt_refresh_token) > 0) {
        youtube_api.set_credentials(yt_client_id, yt_client_secret, yt_refresh_token);
        youtube_api.refresh_access_token();
    }

    connect_chat();
    SDL_Texture* preview_texture = nullptr;
    int tex_w = 0, tex_h = 0;
    ScreenCapture idle_capture;
    bool idle_preview_enabled = preview_enabled_flag.load();
    int idle_w = 640, idle_h = 360;
    HWND last_idle_hwnd = nullptr;
    idle_capture.init(idle_w, idle_h, 0, nullptr, false);
    auto last_idle_grab = std::chrono::steady_clock::now();
    bool running = true;
    SDL_Event event;
    while (running) {
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) running = false;
        }
        bool active = (is_streaming || is_recording);
        if (show_chat_overlay && is_streaming && strlen(chat_channel) == 0) {
            static auto last_msg_time = std::chrono::steady_clock::now();
            if (std::chrono::steady_clock::now() - last_msg_time > std::chrono::seconds(3)) {
                mock_chat_log.push_back("Viewer_" + std::to_string(rand() % 100) + ": Hello!");
                if (mock_chat_log.size() > 100) mock_chat_log.erase(mock_chat_log.begin());
                last_msg_time = std::chrono::steady_clock::now();
            }
        }
        if (show_chat_overlay) {
            auto new_msgs = chat_client.poll_messages();
            for (const auto& msg : new_msgs) {
                mock_chat_log.push_back("[" + msg.platform + "] " + msg.username + ": " + msg.message);
                if (mock_chat_log.size() > 200) mock_chat_log.erase(mock_chat_log.begin());
            }
        }
        if (!active && idle_preview_enabled) {
            static int last_idle_mode = 0;
            HWND desired_hwnd = ((capture_mode == 1 || capture_mode == 2) && selected_window_idx >= 0 && selected_window_idx < (int)window_list.size())
                                ? window_list[selected_window_idx].hwnd : nullptr;
            if (desired_hwnd != last_idle_hwnd || capture_mode != last_idle_mode) {
                idle_capture.init(idle_w, idle_h, capture_mode, desired_hwnd, false);
                last_idle_hwnd = desired_hwnd;
                last_idle_mode = capture_mode;
            }
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_idle_grab).count() >= 50) {
                unsigned char* frame = idle_capture.get_frame();
                if (frame) update_preview_frame(frame, idle_w, idle_h);
                last_idle_grab = now;
            }
        }
        {
            EnterCriticalSection(&preview_cs);
            if (preview_dirty && preview_w > 0 && preview_h > 0) {
                if (!preview_texture || tex_w != preview_w || tex_h != preview_h) {
                    if (preview_texture) SDL_DestroyTexture(preview_texture);
                    preview_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, preview_w, preview_h);
                    tex_w = preview_w;
                    tex_h = preview_h;
                }
                SDL_UpdateTexture(preview_texture, nullptr, preview_buffer.data(), preview_w * 4);
                preview_dirty = false;
            }
            LeaveCriticalSection(&preview_cs);
        }
        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        if (show_stream_setup_modal) {
            ImGui::OpenPopup("Stream Configuration");
            show_stream_setup_modal = false;
        }
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->Pos);
        ImGui::SetNextWindowSize(viewport->Size);
        ImGui::Begin("MainWorkspace", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);

        ImVec2 center = ImGui::GetMainViewport()->GetCenter();
        ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("Stream Configuration", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.2f, 1.0f), "Stream & Chat Settings");
            ImGui::Separator();
            ImGui::Text("Current Platform: %s", platform_names[current_platform]);
            ImGui::InputTextWithHint("##ChatChannel", "Twitch Channel Name", chat_channel, sizeof(chat_channel));
            const char* chat_plats[] = { "Twitch", "YouTube", "Kick" };
            ImGui::Combo("Chat Platform", &current_chat_platform, chat_plats, IM_ARRAYSIZE(chat_plats));
            if (ImGui::Button("Reconnect Chat")) {
                connect_chat();
            }
            ImGui::Spacing();
            ImGui::TextDisabled("Note: YouTube/Kick chat requires API integration.");
            ImGui::Spacing();
            if (ImGui::Button("Save & Close", ImVec2(120, 0))) {
                save_config();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120, 0))) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (show_chat_overlay) {
            ImGui::SetNextWindowSize(ImVec2(320, 400), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowPos(ImVec2(viewport->WorkSize.x - 330, 50), ImGuiCond_FirstUseEver);
            ImGui::Begin("Live Chat", &show_chat_overlay, ImGuiWindowFlags_NoCollapse);
            ImGui::BeginChild("ChatLog", ImVec2(0, -60), true);
            for (const auto& msg : mock_chat_log) {
                ImGui::TextWrapped("%s", msg.c_str());
            }
            if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
                ImGui::SetScrollHereY(1.0f);
            }
            ImGui::EndChild();
            if (ImGui::InputTextWithHint("##ChatMsg", "Send message...", chat_input, sizeof(chat_input), ImGuiInputTextFlags_EnterReturnsTrue)) {
                if (strlen(chat_input) > 0) {
                    mock_chat_log.push_back(std::string("Me: ") + chat_input);
                    chat_input[0] = 0;
                }
            }
            ImGui::End();
        }

        // 1. TOP STATUS BAR
        ImGui::BeginChild("TopStatusBar", ImVec2(0, 42), true);
        {
            if (is_streaming) ImGui::TextColored(ImVec4(0.18f, 0.85f, 0.45f, 1.0f), "[●] LIVE ON AIR");
            else if (is_recording) ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.15f, 1.0f), "[●] RECORDING");
            else ImGui::TextColored(ImVec4(0.60f, 0.63f, 0.68f, 1.0f), "[○] STANDBY / OFFLINE");
            ImGui::SameLine(180);
            if (active) {
                int64_t now_sec = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                int64_t elapsed = std::max((int64_t)0, now_sec - stream_start_time.load());
                int hrs = (int)(elapsed / 3600);
                int mins = (int)((elapsed % 3600) / 60);
                int secs = (int)(elapsed % 60);
                double mb_sent = streamer.bytes_sent.load() / (1024.0 * 1024.0);
                double avg_kbps = (elapsed > 0) ? ((streamer.bytes_sent.load() * 8.0) / 1000.0 / elapsed) : 0.0;
                double real_fps = (elapsed > 0) ? ((double)streamer.frames_sent.load() / (double)elapsed) : (double)config.fps;
                ImGui::Text("Time: %02d:%02d:%02d  |  %dx%d @ %.1f/%d FPS (%s)  |  Frames: %llu  |  %.2f MB (%.0f kbps)",
                            hrs, mins, secs, (config.width / 2) * 2, (config.height / 2) * 2, real_fps, config.fps,
                            streamer.get_active_encoder().c_str(), (unsigned long long)streamer.frames_sent.load(), mb_sent, avg_kbps);
            } else {
                ImGui::TextDisabled("Target: %dx%d @ %d FPS  |  x264: %s (%s)  |  Video: %d kbps  |  Audio: %d kbps",
                                    (config.width / 2) * 2, (config.height / 2) * 2, config.fps,
                                    config.x264_preset.c_str(), config.x264_profile.c_str(),
                                    config.video_bitrate / 1000, config.audio_bitrate / 1000);
            }
        }
        ImGui::EndChild();

        // 2. PREVIEW
        float bottom_panel_height = 345.0f;
        float preview_area_height = ImGui::GetContentRegionAvail().y - bottom_panel_height - 8.0f;
        if (preview_area_height < 140.0f) preview_area_height = 140.0f;
        ImGui::BeginChild("PreviewCanvas", ImVec2(0, preview_area_height), true, ImGuiWindowFlags_NoScrollbar);
        {
            ImGui::TextDisabled("PREVIEW MONITOR");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 135);
            if (ImGui::Checkbox("Enable Preview", &idle_preview_enabled)) preview_enabled_flag = idle_preview_enabled;
            ImVec2 avail = ImGui::GetContentRegionAvail();
            bool v_muted = streamer.video_muted.load();
            if (v_muted) {
                ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + avail.x, p.y + avail.y), IM_COL32(10, 10, 12, 255), 4.0f);
                const char* msg = "VIDEO STREAM MUTED (BLACK SCREEN SENT)";
                ImVec2 txt_sz = ImGui::CalcTextSize(msg);
                ImGui::SetCursorPos(ImVec2((avail.x - txt_sz.x) * 0.5f, (avail.y - txt_sz.y) * 0.5f + 20.0f));
                ImGui::TextColored(ImVec4(0.95f, 0.3f, 0.3f, 1.0f), "%s", msg);
            } else if (preview_texture && idle_preview_enabled && tex_w > 0 && tex_h > 0) {
                float aspect = (float)tex_w / (float)tex_h;
                float draw_w = avail.x;
                float draw_h = draw_w / aspect;
                if (draw_h > avail.y) { draw_h = avail.y; draw_w = draw_h * aspect; }
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail.x - draw_w) * 0.5f);
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (avail.y - draw_h) * 0.5f);
                ImGui::Image((ImTextureID)preview_texture, ImVec2(draw_w, draw_h));
            } else {
                ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + avail.x, p.y + avail.y), IM_COL32(15, 16, 20, 255), 4.0f);
                const char* msg = "PREVIEW DISABLED";
                ImVec2 txt_sz = ImGui::CalcTextSize(msg);
                ImGui::SetCursorPos(ImVec2((avail.x - txt_sz.x) * 0.5f, (avail.y - txt_sz.y) * 0.5f + 20.0f));
                ImGui::TextDisabled("%s", msg);
            }
        }
        ImGui::EndChild();

        // 3. BOTTOM PANEL
        float total_w = ImGui::GetContentRegionAvail().x;
        float col_w = (total_w - 16.0f) / 3.0f;

        // COLUMN 1
        ImGui::BeginChild("ColVideo", ImVec2(col_w, bottom_panel_height), true);
        {
            ImGui::TextColored(ImVec4(0.35f, 0.68f, 1.0f, 1.0f), "VIDEO & ENCODER");
            if (ImGui::BeginTabBar("VideoTabs")) {
                if (ImGui::BeginTabItem("Source & Resolution")) {
                    ImGui::BeginDisabled(active);
                    const char* cap_modes[] = {
                        "Full Screen (Monitor)",
                        "Window Capture (60 FPS + Aero)",
                        "Game Capture (DirectX 9/11 + OpenGL + Vulkan)"
                    };
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##CapMode", &capture_mode, cap_modes, IM_ARRAYSIZE(cap_modes))) {
                        if (capture_mode == 1 || capture_mode == 2) window_list = ScreenCapture::get_windows();
                    }
                    if (capture_mode == 1 || capture_mode == 2) {
                        std::vector<const char*> win_titles;
                        for (const auto& w : window_list) win_titles.push_back(w.title.c_str());
                        if (win_titles.empty()) win_titles.push_back("No Games / Windows Found");
                        ImGui::SetNextItemWidth(col_w - 82);
                        ImGui::Combo("##WinSelect", &selected_window_idx, win_titles.data(), (int)win_titles.size());
                        ImGui::SameLine();
                        if (ImGui::Button("Refresh##W", ImVec2(62, 0))) {
                            window_list = ScreenCapture::get_windows();
                            selected_window_idx = 0;
                        }
                        if (capture_mode == 2) {
                            bool hooked = active ? screen_capture.is_game_hooked() : idle_capture.is_game_hooked();
                            if (hooked) ImGui::TextColored(ImVec4(0.20f, 0.85f, 0.45f, 1.0f), "[Hooked] DirectX/OpenGL Active");
                            else ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.20f, 1.0f), "[Waiting] Select game window & launch");
                        }
                    } else {
                        ImGui::Checkbox("Disable Aero on Capture (60 FPS Win7)", &disable_aero_monitor);
                    }
                    const char* presets[] = { "1280x720 (HD)", "1920x1080 (FHD)", "1366x768", "854x480 (SD)", "640x360", "Custom" };
                    static int res_idx = 0;
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##ResPreset", &res_idx, presets, IM_ARRAYSIZE(presets))) {
                        if (res_idx == 0) { config.width = 1280; config.height = 720; }
                        else if (res_idx == 1) { config.width = 1920; config.height = 1080; }
                        else if (res_idx == 2) { config.width = 1366; config.height = 768; }
                        else if (res_idx == 3) { config.width = 854; config.height = 480; }
                        else if (res_idx == 4) { config.width = 640; config.height = 360; }
                    }
                    int custom_res[2] = { config.width, config.height };
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::InputInt2("##CustomRes", custom_res)) {
                        res_idx = 5;
                        config.width = std::max(160, std::min(7680, custom_res[0]));
                        config.height = std::max(120, std::min(4320, custom_res[1]));
                    }
                    if (ImGui::Button("16:9", ImVec2(55, 0))) { res_idx = 5; config.height = (int)(config.width * 9.0f / 16.0f); }
                    ImGui::SameLine();
                    if (ImGui::Button("4:3", ImVec2(55, 0))) { res_idx = 5; config.height = (int)(config.width * 3.0f / 4.0f); }
                    ImGui::SameLine();
                    ImGui::TextDisabled("Out: %dx%d", (config.width / 2) * 2, (config.height / 2) * 2);
                    ImGui::SetNextItemWidth(col_w - 115);
                    if (ImGui::SliderInt("##FPS", &config.fps, 10, 240, "FPS: %d")) config.fps = std::max(10, std::min(240, config.fps));
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::InputInt("##FPSInput", &config.fps, 0, 0)) config.fps = std::max(10, std::min(240, config.fps));
                    if (ImGui::Button("30##F", ImVec2(36, 0))) config.fps = 30;
                    ImGui::SameLine();
                    if (ImGui::Button("60##F", ImVec2(36, 0))) config.fps = 60;
                    ImGui::SameLine();
                    if (ImGui::Button("120##F", ImVec2(42, 0))) config.fps = 120;
                    ImGui::SameLine();
                    if (ImGui::Button("144##F", ImVec2(42, 0))) config.fps = 144;
                    ImGui::SameLine();
                    if (ImGui::Button("240##F", ImVec2(42, 0))) config.fps = 240;
                    static int vb_kbps = config.video_bitrate / 1000;
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderInt("##VBitrate", &vb_kbps, 500, 15000, "Bitrate: %d kbps")) config.video_bitrate = vb_kbps * 1000;
                    ImGui::EndDisabled();
                    ImGui::Spacing();
                    bool v_mute = streamer.video_muted.load();
                    if (v_mute) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.80f, 0.20f, 0.20f, 1.0f));
                    if (ImGui::Button(v_mute ? "UNMUTE VIDEO (SHOW SCREEN)" : "MUTE VIDEO (BLACK SCREEN)", ImVec2(-1, 32))) {
                        streamer.video_muted = !v_mute;
                    }
                    if (v_mute) ImGui::PopStyleColor();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("x264 Presets & Color")) {
                    ImGui::BeginDisabled(active);
                    const char* enc_keys[] = { "auto", "nvenc", "amf", "qsv", "x264" };
                    const char* enc_labels[] = {
                        "Encoder: Auto (GPU -> x264)",
                        "Encoder: NVIDIA NVENC (H.264)",
                        "Encoder: AMD AMF (H.264)",
                        "Encoder: Intel QSV (H.264)",
                        "Encoder: CPU libx264"
                    };
                    static int enc_idx = 0;
                    for (int i = 0; i < 5; i++) if (config.video_encoder == enc_keys[i]) enc_idx = i;
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##VideoEncoder", &enc_idx, enc_labels, IM_ARRAYSIZE(enc_labels))) config.video_encoder = enc_keys[enc_idx];
                    const char* x264_presets[] = { "ultrafast", "superfast", "veryfast", "faster", "fast", "medium" };
                    static int preset_idx = 2;
                    for (int i = 0; i < 6; i++) if (config.x264_preset == x264_presets[i]) preset_idx = i;
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##x264Preset", &preset_idx, x264_presets, IM_ARRAYSIZE(x264_presets))) config.x264_preset = x264_presets[preset_idx];
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("ultrafast = min CPU | medium = best quality");
                    const char* x264_profiles[] = { "baseline", "main", "high" };
                    static int prof_idx = 2;
                    for (int i = 0; i < 3; i++) if (config.x264_profile == x264_profiles[i]) prof_idx = i;
                    ImGui::SetNextItemWidth(col_w * 0.55f);
                    if (ImGui::Combo("##x264Prof", &prof_idx, x264_profiles, IM_ARRAYSIZE(x264_profiles))) config.x264_profile = x264_profiles[prof_idx];
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1);
                    ImGui::SliderInt("##KeyInt", &config.keyint_sec, 1, 5, "Key: %ds");
                    ImGui::SetNextItemWidth(-1);
                    ImGui::SliderInt("##CPUThreads", &config.x264_threads, 0, 8, config.x264_threads == 0 ? "CPU Threads: Auto (All)" : "CPU Threads: %d");
                    ImGui::EndDisabled();
                    ImGui::Separator();
                    ImGui::TextDisabled("Live Color Grading (Real-time):");
                    float br = streamer.brightness.load();
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderFloat("##Bright", &br, -0.4f, 0.4f, "Brightness: %+.2f")) streamer.brightness = br;
                    float ct = streamer.contrast.load();
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderFloat("##Contrast", &ct, 0.5f, 1.8f, "Contrast: %.2fx")) streamer.contrast = ct;
                    float sat = streamer.saturation.load() * 100.0f;
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderFloat("##Sat", &sat, 0.0f, 200.0f, "Saturation: %.0f%%")) streamer.saturation = sat / 100.0f;
                    if (ImGui::SmallButton("Reset Color")) {
                        streamer.brightness = 0.0f;
                        streamer.contrast = 1.0f;
                        streamer.saturation = 1.0f;
                    }
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();

        // COLUMN 2
        ImGui::BeginChild("ColAudio", ImVec2(col_w, bottom_panel_height), true);
        {
            ImGui::TextColored(ImVec4(0.25f, 0.85f, 0.55f, 1.0f), "AUDIO MIXER & DSP");
            ImGui::SameLine(col_w - 72);
            ImGui::BeginDisabled(active);
            if (ImGui::SmallButton("Refresh")) refresh_audio_lists();
            ImGui::EndDisabled();
            if (ImGui::BeginTabBar("AudioTabs")) {
                if (ImGui::BeginTabItem("Mixer & Volume")) {
                    ImGui::BeginDisabled(active);
                    ImGui::Checkbox("##EnMic", &enable_mic_track);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(95);
                    ImGui::InputText("##MicLabel", custom_mic_label, 64);
                    ImGui::SameLine();
                    std::vector<const char*> mic_names;
                    for (const auto& d : mic_devices) mic_names.push_back(d.name.c_str());
                    if (mic_names.empty()) mic_names.push_back("No Mic");
                    ImGui::SetNextItemWidth(-1);
                    ImGui::Combo("##MicDev", &selected_mic_idx, mic_names.data(), (int)mic_names.size());
                    ImGui::EndDisabled();
                    bool mic_mute = audio_capture.mic.muted.load();
                    DrawAudioVUMeter(audio_capture.mic.current_peak.load(), mic_mute || !enable_mic_track);
                    float mic_vol = audio_capture.mic.volume.load() * 100.0f;
                    ImGui::SetNextItemWidth(col_w - 85);
                    if (ImGui::SliderFloat("##MicVol", &mic_vol, 0.0f, 300.0f, "Mic Gain: %.0f%%")) audio_capture.mic.volume = mic_vol / 100.0f;
                    ImGui::SameLine();
                    if (mic_mute) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.80f, 0.20f, 0.20f, 1.0f));
                    if (ImGui::Button(mic_mute ? "UNMUTE##M" : "MUTE##M", ImVec2(65, 0))) audio_capture.mic.muted = !mic_mute;
                    if (mic_mute) ImGui::PopStyleColor();
                    ImGui::Separator();
                    ImGui::BeginDisabled(active);
                    ImGui::Checkbox("##EnSys", &enable_sys_track);
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(95);
                    ImGui::InputText("##SysLabel", custom_sys_label, 64);
                    ImGui::SameLine();
                    std::vector<const char*> sys_names;
                    for (const auto& d : sys_devices) sys_names.push_back(d.name.c_str());
                    if (sys_names.empty()) sys_names.push_back("No Output");
                    ImGui::SetNextItemWidth(-1);
                    ImGui::Combo("##SysDev", &selected_sys_idx, sys_names.data(), (int)sys_names.size());
                    ImGui::EndDisabled();
                    bool sys_mute = audio_capture.sys.muted.load();
                    DrawAudioVUMeter(audio_capture.sys.current_peak.load(), sys_mute || !enable_sys_track);
                    float sys_vol = audio_capture.sys.volume.load() * 100.0f;
                    ImGui::SetNextItemWidth(col_w - 85);
                    if (ImGui::SliderFloat("##SysVol", &sys_vol, 0.0f, 300.0f, "Sys Gain: %.0f%%")) audio_capture.sys.volume = sys_vol / 100.0f;
                    ImGui::SameLine();
                    if (sys_mute) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.80f, 0.20f, 0.20f, 1.0f));
                    if (ImGui::Button(sys_mute ? "UNMUTE##S" : "MUTE##S", ImVec2(65, 0))) audio_capture.sys.muted = !sys_mute;
                    if (sys_mute) ImGui::PopStyleColor();
                    ImGui::Separator();
                    bool lim = audio_capture.limiter_enabled.load();
                    if (ImGui::Checkbox("Master Limiter", &lim)) audio_capture.limiter_enabled = lim;
                    ImGui::SameLine();
                    ImGui::BeginDisabled(active);
                    static int ab_kbps = config.audio_bitrate / 1000;
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderInt("##ABitrate", &ab_kbps, 64, 320, "AAC: %d kbps")) config.audio_bitrate = ab_kbps * 1000;
                    ImGui::EndDisabled();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("DSP: Space & EQ")) {
                    static int dsp_target = 0;
                    ImGui::RadioButton(custom_mic_label, &dsp_target, 0);
                    ImGui::SameLine();
                    ImGui::RadioButton(custom_sys_label, &dsp_target, 1);
                    AudioChannel& ch = (dsp_target == 0) ? audio_capture.mic : audio_capture.sys;
                    float w = ch.stereo_width.load() * 100.0f;
                    ImGui::SetNextItemWidth(-1);
                    const char* w_fmt = (w < 5.0f) ? "Stereo Space: MONO (0%%)" : (w > 105.0f ? "Stereo Space: WIDE 3D (%.0f%%)" : "Stereo Space: NORMAL (%.0f%%)");
                    if (ImGui::SliderFloat("##StereoW", &w, 0.0f, 200.0f, w_fmt)) ch.stereo_width = w / 100.0f;
                    float bass = ch.eq_bass_db.load();
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderFloat("##EQBass", &bass, -12.0f, 12.0f, "EQ Bass (Low): %+.1f dB")) ch.eq_bass_db = bass;
                    float mid = ch.eq_mid_db.load();
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderFloat("##EQMid", &mid, -12.0f, 12.0f, "EQ Mid (Voice): %+.1f dB")) ch.eq_mid_db = mid;
                    float treb = ch.eq_treble_db.load();
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::SliderFloat("##EQTreb", &treb, -12.0f, 12.0f, "EQ Treble (High): %+.1f dB")) ch.eq_treble_db = treb;
                    bool comp = ch.compressor_on.load();
                    if (ImGui::Checkbox("Compressor (3:1)", &comp)) ch.compressor_on = comp;
                    if (dsp_target == 0) {
                        ImGui::SameLine();
                        float gate_db = ch.noise_gate_db.load();
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::SliderFloat("##Gate", &gate_db, -60.0f, -15.0f, gate_db <= -59.0f ? "Gate: OFF" : "Gate: %.0fdB")) {
                            ch.noise_gate_db = gate_db;
                        }
                    }
                    if (ImGui::SmallButton("Reset Track DSP")) {
                        ch.stereo_width = 1.0f;
                        ch.eq_bass_db = 0.0f;
                        ch.eq_mid_db = 0.0f;
                        ch.eq_treble_db = 0.0f;
                        ch.compressor_on = false;
                        if (dsp_target == 0) ch.noise_gate_db = -60.0f;
                    }
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();

        // COLUMN 3
        ImGui::BeginChild("ColControls", ImVec2(0, bottom_panel_height), true);
        {
            ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.20f, 1.0f), "STREAM & OUTPUT");
            ImGui::Separator();
            ImGui::BeginDisabled(active);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##Platform", &current_platform, platform_names, IM_ARRAYSIZE(platform_names))) {}
            char rtmp_url_buf[256];
            strncpy(rtmp_url_buf, platforms[current_platform].rtmp_url.c_str(), 255);
            rtmp_url_buf[255] = 0;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputTextWithHint("##RTMP_URL", "RTMP Server URL", rtmp_url_buf, 256)) {
                platforms[current_platform].rtmp_url = rtmp_url_buf;
            }
            ImGuiInputTextFlags key_flags = show_stream_key ? 0 : ImGuiInputTextFlags_Password;
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##StreamKey", "Stream Key...", platforms[current_platform].stream_key, 256, key_flags);
            ImGui::SameLine();
            if (ImGui::Button(show_stream_key ? "Hide" : "Show", ImVec2(45, 0))) show_stream_key = !show_stream_key;

            if (current_platform == 1) {
                ImGui::Separator();
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "YouTube Live Setup");
                ImGui::InputTextWithHint("##YTClientId", "Client ID", yt_client_id, 256);
                ImGui::InputTextWithHint("##YTClientSecret", "Client Secret", yt_client_secret, 256, ImGuiInputTextFlags_Password);
                bool has_creds = (strlen(yt_client_id) > 0 && strlen(yt_client_secret) > 0);
                bool is_authorized = (strlen(yt_refresh_token) > 0);

                ImGui::BeginDisabled(active || !has_creds);
                if (ImGui::Button(is_authorized ? "Re-login YouTube" : "Login to YouTube", ImVec2(-1, 32))) {
                    YouTubeOAuth::set_credentials(yt_client_id, yt_client_secret);
                    std::string new_refresh_token = YouTubeOAuth::authorize();
                    if (!new_refresh_token.empty()) {
                        strncpy(yt_refresh_token, new_refresh_token.c_str(), 511);
                        yt_refresh_token[511] = 0;
                        save_config();
                        MessageBoxA(nullptr, "Login successful!", "YouTube", MB_OK | MB_ICONINFORMATION);
                    } else {
                        MessageBoxA(nullptr, "Login failed or timed out.", "YouTube", MB_OK | MB_ICONERROR);
                    }
                }
                ImGui::EndDisabled();
                if (!has_creds) {
                    ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Enter Client ID and Client Secret");
                }
                if (is_authorized) {
                    ImGui::TextColored(ImVec4(0.2f, 0.9f, 0.3f, 1.0f), "✓ Logged in");
                }

                ImGui::InputTextWithHint("##YTTitle", "Broadcast title", yt_broadcast_title, 256);
                ImGui::TextDisabled("Thumbnail (JPEG/PNG, 1280x720, <=2MB):");
                ImGui::SetNextItemWidth(col_w - 95);
                ImGui::InputText("##YTThumb", yt_thumbnail_path, 512);
                ImGui::SameLine();
                if (ImGui::Button("...##YTThumbBtn", ImVec2(40, 0))) select_thumbnail_file();

                ImGui::Checkbox("Auto-start", &yt_auto_start);
                ImGui::SameLine();
                ImGui::Checkbox("Auto-stop", &yt_auto_stop);

                ImGui::BeginDisabled(active || !is_authorized);
                if (ImGui::Button("Create YouTube Broadcast", ImVec2(-1, 32))) {
                    youtube_api.set_credentials(yt_client_id, yt_client_secret, yt_refresh_token);
                    auto info = youtube_api.create_broadcast(
                        yt_broadcast_title, "", yt_auto_start, yt_auto_stop, yt_thumbnail_path);
                    if (info.success) {
                        strncpy(platforms[1].stream_key, info.stream_key.c_str(), 255);
                        platforms[1].stream_key[255] = 0;
                        if (platforms[1].rtmp_url.empty()) platforms[1].rtmp_url = info.rtmp_url;
                        yt_last_stream_key = info.stream_key;
                        yt_last_broadcast_id = info.broadcast_id;
                        yt_last_watch_url = info.watch_url;
                        yt_broadcast_created = true;

                        std::string msg = "Broadcast created!\n\n"
                                          "Watch URL: " + info.watch_url + "\n"
                                          "Stream Key: " + info.stream_key + "\n";
                        if (!info.error_message.empty()) {
                            msg += "\nWarning: " + info.error_message;
                        }
                        MessageBoxA(nullptr, msg.c_str(), "YouTube", MB_OK | MB_ICONINFORMATION);
                    } else {
                        MessageBoxA(nullptr, ("Failed: " + info.error_message).c_str(),
                                    "YouTube", MB_OK | MB_ICONERROR);
                    }
                }
                ImGui::EndDisabled();

                if (yt_broadcast_created) {
                    ImGui::Separator();
                    ImGui::TextColored(ImVec4(0.2f, 0.9f, 0.3f, 1.0f), "✓ Broadcast ready");
                    ImGui::TextDisabled("Watch: %s", yt_last_watch_url.c_str());

                    if (!yt_last_broadcast_id.empty()) {
                        std::string st = youtube_api.get_broadcast_status(yt_last_broadcast_id);
                        if (!st.empty()) {
                            ImGui::Text("Status: %s", st.c_str());
                        }
                    }

                    ImGui::BeginDisabled(active);
                    if (ImGui::Button("Start Broadcasting", ImVec2(-1, 38))) {
                        std::string err;
                        youtube_api.transition_broadcast(yt_last_broadcast_id, "testing", err);

                        save_config();
                        is_streaming = true;
                        start_worker_thread();

                        CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
                            for (int i = 0; i < 10; i++) {
                                Sleep(1500);
                                std::string e;
                                if (youtube_api.transition_broadcast(yt_last_broadcast_id, "live", e)) {
                                    break;
                                }
                            }
                            return 0;
                        }, nullptr, 0, nullptr);
                    }
                    ImGui::EndDisabled();
                }
                ImGui::Separator();
            }

            ImGui::Checkbox("Save Local MP4", &config.record_local);
            if (config.record_local) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Folder...")) select_save_folder();
                ImGui::SetNextItemWidth(-1);
                if (ImGui::InputTextWithHint("##CustomFile", "File name (e.g. video.mp4)", custom_filename, 128)) {
                    std::string fname = (strlen(custom_filename) > 0) ? custom_filename : "output.mp4";
                    if (fname.find('.') == std::string::npos) fname += ".mp4";
                    config.save_path = save_directory.empty() ? fname : (save_directory + "\\" + fname);
                }
                ImGui::TextDisabled("Path: %s", config.save_path.c_str());
            }
            ImGui::Separator();
            ImGui::BeginGroup();
            if (ImGui::Button("Stream Setup", ImVec2(-1, 0))) show_stream_setup_modal = true;
            if (ImGui::Button("Toggle Chat", ImVec2(-1, 0))) show_chat_overlay = !show_chat_overlay;
            ImGui::EndGroup();
            ImGui::Separator();
            ImGui::EndDisabled();
            ImGui::Spacing();
            if (!active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.55f, 0.32f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.68f, 0.40f, 1.0f));
                if (ImGui::Button("START STREAMING", ImVec2(-1, 38))) {
                    save_config();
                    is_streaming = true;
                    start_worker_thread();
                }
                ImGui::PopStyleColor(2);
                if (ImGui::Button("START RECORDING ONLY", ImVec2(-1, 34))) {
                    save_config();
                    is_recording = true;
                    start_worker_thread();
                }
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.82f, 0.18f, 0.18f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.25f, 0.25f, 1.0f));
                if (ImGui::Button("STOP BROADCAST / RECORDING", ImVec2(-1, 76))) {
                    is_streaming = false;
                    is_recording = false;
                    if (current_platform == 1 && yt_broadcast_created && !yt_last_broadcast_id.empty()) {
                        std::string err;
                        youtube_api.transition_broadcast(yt_last_broadcast_id, "complete", err);
                        yt_broadcast_created = false;
                    }
                }
                ImGui::PopStyleColor(2);
            }
        }
        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        SDL_SetRenderDrawColor(renderer, 18, 20, 24, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }
    save_config();
    is_streaming = false;
    is_recording = false;
    chat_client.disconnect();
    join_worker_thread();
    idle_capture.close();
    screen_capture.close();
    ScreenCapture::unload_game_hooks();
    if (preview_texture) SDL_DestroyTexture(preview_texture);
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    DeleteCriticalSection(&preview_cs);
    return 0;
}