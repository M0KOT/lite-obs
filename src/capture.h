#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <atomic>

struct WindowInfo {
    std::string title;
    HWND hwnd = nullptr;
    DWORD pid = 0;
};

class ScreenCapture {
public:
    static std::vector<WindowInfo> get_windows();
    static void unload_game_hooks();

    // mode: 0 = Monitor (авто-Aero), 1 = Window (60 FPS + Aero), 2 = Game Capture (DX9/DX11/OpenGL)
    // Возвращает буфер BGRA (4 байта на пиксель, шаг width * 4)
    bool init(int width, int height, int mode = 0, HWND target_window = nullptr, bool disable_aero = true);
    unsigned char* get_frame();
    void close();
    ~ScreenCapture();

    int get_width() const { return width; }
    int get_height() const { return height; }
    bool is_game_hooked() const { return game_hook_connected.load(); }

private:
    bool inject_hook_dll(DWORD pid);

    int capture_mode = 0;
    HWND target_hwnd = nullptr;
    DWORD target_pid = 0;
    bool aero_disabled_by_us = false;
    std::atomic<bool> game_hook_connected{false};

    HDC hScreen = nullptr;
    HDC hDC = nullptr;
    HBITMAP hBitmap = nullptr;
    unsigned char* dib_bits = nullptr;

    HANDLE hMapFile = nullptr;
    unsigned char* pSharedBuf = nullptr;
    HANDLE hMutex = nullptr;
    struct SwsContext* game_sws = nullptr;
    int last_sws_w = 0, last_sws_h = 0;

    int width = 0;
    int height = 0;
    unsigned char* buffer = nullptr;
};
