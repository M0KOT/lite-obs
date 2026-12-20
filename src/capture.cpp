#include "capture.h"
#include <cstring>
#include <cstdint>

extern "C" {
    #include <libswscale/swscale.h>
}

#pragma pack(push, 1)
struct SharedFrameHeader {
    uint32_t magic;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint64_t frame_id;
    uint32_t pid;
    uint32_t active;
};
#pragma pack(pop)

static const size_t MAX_SHARED_SIZE = sizeof(SharedFrameHeader) + 3840 * 2160 * 4;
typedef HRESULT (WINAPI *PFN_DwmEnableComposition)(UINT uCompositionAction);
typedef HRESULT (WINAPI *PFN_DwmIsCompositionEnabled)(BOOL* pfEnabled);

static bool is_aero_enabled() {
    BOOL enabled = FALSE;
    HMODULE hDwm = LoadLibraryA("dwmapi.dll");
    if (hDwm) {
        auto fn = (PFN_DwmIsCompositionEnabled)GetProcAddress(hDwm, "DwmIsCompositionEnabled");
        if (fn) fn(&enabled);
        FreeLibrary(hDwm);
    }
    return enabled != FALSE;
}

static void set_aero_composition(bool enable) {
    HMODULE hDwm = LoadLibraryA("dwmapi.dll");
    if (hDwm) {
        auto fn = (PFN_DwmEnableComposition)GetProcAddress(hDwm, "DwmEnableComposition");
        if (fn) fn(enable ? 1 : 0);
        FreeLibrary(hDwm);
    }
}

static std::string wide_to_utf8_win(const std::wstring& wstr) {
    if (wstr.empty()) return "";
    int sz = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), nullptr, 0, nullptr, nullptr);
    std::string out(sz, 0);
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), (int)wstr.size(), &out[0], sz, nullptr, nullptr);
    return out;
}

static BOOL CALLBACK enum_windows_cb(HWND hwnd, LPARAM lParam) {
    if (!IsWindowVisible(hwnd)) return TRUE;

    LONG ex_style = GetWindowLong(hwnd, GWL_EXSTYLE);
    if (ex_style & WS_EX_TOOLWINDOW) return TRUE;

    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return TRUE;

    std::wstring wtitle(len + 1, L'\0');
    GetWindowTextW(hwnd, &wtitle[0], len + 1);
    wtitle.resize(len);

    if (wtitle == L"Program Manager" || wtitle == L"Start" || wtitle == L"Lite OBS Studio Pro") return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;

    auto* list = reinterpret_cast<std::vector<WindowInfo>*>(lParam);
    WindowInfo info;
    info.title = wide_to_utf8_win(wtitle);
    info.hwnd = hwnd;
    info.pid = pid;
    list->push_back(info);
    return TRUE;
}

std::vector<WindowInfo> ScreenCapture::get_windows() {
    std::vector<WindowInfo> windows;
    EnumWindows(enum_windows_cb, reinterpret_cast<LPARAM>(&windows));
    return windows;
}

void ScreenCapture::unload_game_hooks() {
    HANDLE hEvt = OpenEventA(EVENT_MODIFY_STATE, FALSE, "Local\\LiteOBS_Unload");
    if (hEvt) {
        SetEvent(hEvt);
        CloseHandle(hEvt);
        Sleep(150);
    }
}

bool ScreenCapture::inject_hook_dll(DWORD pid) {
    if (pid == 0) return false;
    HANDLE hOldEvt = OpenEventA(EVENT_MODIFY_STATE, FALSE, "Local\\LiteOBS_Unload");
    if (hOldEvt) {
        ResetEvent(hOldEvt);
        CloseHandle(hOldEvt);
    }

    char exe_path[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
    std::string base_dir(exe_path);
    size_t pos = base_dir.find_last_of("\\/");
    if (pos != std::string::npos) base_dir = base_dir.substr(0, pos);

    HANDLE hCheck = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    BOOL is_wow64 = FALSE;
    if (hCheck) {
        IsWow64Process(hCheck, &is_wow64);
        CloseHandle(hCheck);
    }

    if (is_wow64) {
        std::string helper_path = base_dir + "\\inject32.exe";
        std::string dll32_path = base_dir + "\\game_hook32.dll";
        if (GetFileAttributesA(helper_path.c_str()) == INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesA(dll32_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return false;
        }

        std::string cmd = "\"" + helper_path + "\" " + std::to_string(pid) + " \"" + dll32_path + "\"";
        STARTUPINFOA si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        if (!CreateProcessA(nullptr, &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return false;
        }
        WaitForSingleObject(pi.hProcess, 3000);
        DWORD exit_code = 1;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return (exit_code == 0);
    }

    std::string path_str = base_dir + "\\game_hook.dll";
    if (GetFileAttributesA(path_str.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
        PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE, pid);
    if (!hProc) return false;

    size_t alloc_sz = path_str.size() + 1;
    void* remote_mem = VirtualAllocEx(hProc, nullptr, alloc_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_mem) {
        CloseHandle(hProc);
        return false;
    }

    WriteProcessMemory(hProc, remote_mem, path_str.c_str(), alloc_sz, nullptr);
    HMODULE hKernel = GetModuleHandleA("kernel32.dll");
    LPTHREAD_START_ROUTINE pLoadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(hKernel, "LoadLibraryA");

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, pLoadLib, remote_mem, 0, nullptr);
    if (hThread) {
        WaitForSingleObject(hThread, 1500);
        CloseHandle(hThread);
    }

    VirtualFreeEx(hProc, remote_mem, 0, MEM_RELEASE);
    CloseHandle(hProc);
    return (hThread != nullptr);
}

bool ScreenCapture::init(int w, int h, int mode, HWND target_window, bool disable_aero) {
    close();
    width = w;
    height = h;
    capture_mode = mode;
    target_hwnd = target_window;
    game_hook_connected = false;

    size_t bgra_size = (size_t)width * height * 4;

    if (capture_mode == 2) {
        buffer = new unsigned char[bgra_size];
        std::memset(buffer, 0, bgra_size);

        hMutex = CreateMutexA(nullptr, FALSE, "Local\\LiteOBS_GameMutex");
        hMapFile = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)MAX_SHARED_SIZE, "Local\\LiteOBS_GameFrame");
        if (hMapFile) {
            pSharedBuf = (unsigned char*)MapViewOfFile(hMapFile, FILE_MAP_ALL_ACCESS, 0, 0, MAX_SHARED_SIZE);
            if (pSharedBuf) {
                auto* hdr = reinterpret_cast<SharedFrameHeader*>(pSharedBuf);
                if (hdr->magic != 0x4C4F4253) hdr->active = 0;
            }
        }
        if (target_hwnd && IsWindow(target_hwnd)) {
            GetWindowThreadProcessId(target_hwnd, &target_pid);
            inject_hook_dll(target_pid);
        }
        return true;
    }

    if (capture_mode == 0 && disable_aero && is_aero_enabled()) {
        set_aero_composition(false);
        aero_disabled_by_us = true;
    }

    hScreen = GetDC(NULL);
    if (!hScreen) return false;

    hDC = CreateCompatibleDC(hScreen);
    if (!hDC) return false;

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    hBitmap = CreateDIBSection(hDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBitmap || !bits) return false;

    dib_bits = static_cast<unsigned char*>(bits);
    std::memset(dib_bits, 0, bgra_size);
    SelectObject(hDC, hBitmap);
    SetStretchBltMode(hDC, COLORONCOLOR);
    return true;
}

unsigned char* ScreenCapture::get_frame() {
    if (capture_mode == 2) {
        if (!buffer || !pSharedBuf) return buffer;

        static ULONGLONG last_auto_probe = 0;
        ULONGLONG now_ms = GetTickCount64();
        if (!game_hook_connected.load() && (now_ms - last_auto_probe) >= 1000) {
            last_auto_probe = now_ms;
            HWND fg = GetForegroundWindow();
            if (fg && fg != target_hwnd) {
                DWORD fg_pid = 0;
                GetWindowThreadProcessId(fg, &fg_pid);
                if (fg_pid != 0 && fg_pid != GetCurrentProcessId()) {
                    RECT rc = {};
                    GetWindowRect(fg, &rc);
                    if ((rc.right - rc.left) >= GetSystemMetrics(SM_CXSCREEN) &&
                        (rc.bottom - rc.top) >= GetSystemMetrics(SM_CYSCREEN)) {
                        target_hwnd = fg;
                        target_pid = fg_pid;
                        inject_hook_dll(target_pid);
                    }
                }
            }
        }

        DWORD mtx_res = hMutex ? WaitForSingleObject(hMutex, 16) : WAIT_OBJECT_0;
        if (mtx_res != WAIT_OBJECT_0 && mtx_res != WAIT_ABANDONED) return buffer;
        if (mtx_res == WAIT_ABANDONED) {
            ReleaseMutex(hMutex);
            game_hook_connected = false;
            return buffer;
        }
        auto* hdr = reinterpret_cast<SharedFrameHeader*>(pSharedBuf);

        if (hdr->magic == 0x4C4F4253 && hdr->active == 1 &&
            hdr->width > 0 && hdr->height > 0 && hdr->width <= 3840 && hdr->height <= 2160) {
            game_hook_connected = true;
            int src_w = (int)hdr->width;
            int src_h = (int)hdr->height;
            int src_pitch = (int)hdr->pitch;
            const uint8_t* src_base = pSharedBuf + sizeof(SharedFrameHeader);

            if (src_w == width && src_h == height) {
                int dst_pitch = width * 4;
                for (int y = 0; y < height; y++) {
                    std::memcpy(buffer + (size_t)y * dst_pitch, src_base + (size_t)y * src_pitch, dst_pitch);
                }
            } else {
                if (!game_sws || last_sws_w != src_w || last_sws_h != src_h) {
                    if (game_sws) sws_freeContext(game_sws);
                    game_sws = sws_getContext(src_w, src_h, AV_PIX_FMT_BGRA, width, height, AV_PIX_FMT_BGRA, SWS_POINT, nullptr, nullptr, nullptr);
                    last_sws_w = src_w;
                    last_sws_h = src_h;
                }
                if (game_sws) {
                    const uint8_t* src_slices[1] = { src_base };
                    int src_strides[1] = { src_pitch };
                    uint8_t* dst_slices[1] = { buffer };
                    int dst_strides[1] = { width * 4 };
                    sws_scale(game_sws, src_slices, src_strides, 0, src_h, dst_slices, dst_strides);
                }
            }
        } else {
            game_hook_connected = false;
        }

        if (hMutex) ReleaseMutex(hMutex);
        return buffer;
    }

    if (!hDC || !hBitmap || !hScreen || !dib_bits) return nullptr;

    if (capture_mode == 1 && target_hwnd != nullptr) {
        if (!IsWindow(target_hwnd)) {
            RECT full_rc = { 0, 0, width, height };
            FillRect(hDC, &full_rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        } else {
            RECT rc;
            GetWindowRect(target_hwnd, &rc);
            int win_w = rc.right - rc.left;
            int win_h = rc.bottom - rc.top;

            if (win_w > 0 && win_h > 0 && !IsIconic(target_hwnd)) {
                HDC hWndDC = GetWindowDC(target_hwnd);
                if (hWndDC) {
                    float scale_x = (float)width / (float)win_w;
                    float scale_y = (float)height / (float)win_h;
                    float scale = (scale_x < scale_y) ? scale_x : scale_y;

                    int dst_w = (int)(win_w * scale);
                    int dst_h = (int)(win_h * scale);
                    int dst_x = (width - dst_w) / 2;
                    int dst_y = (height - dst_h) / 2;

                    if (dst_x > 0 || dst_y > 0) {
                        RECT full_rc = { 0, 0, width, height };
                        FillRect(hDC, &full_rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
                    }

                    if (dst_w == win_w && dst_h == win_h) {
                        BitBlt(hDC, dst_x, dst_y, dst_w, dst_h, hWndDC, 0, 0, SRCCOPY);
                    } else {
                        StretchBlt(hDC, dst_x, dst_y, dst_w, dst_h, hWndDC, 0, 0, win_w, win_h, SRCCOPY);
                    }
                    ReleaseDC(target_hwnd, hWndDC);
                }
            }
        }
    } else {
        int scr_w = GetSystemMetrics(SM_CXSCREEN);
        int scr_h = GetSystemMetrics(SM_CYSCREEN);

        if (scr_w == width && scr_h == height) {
            BitBlt(hDC, 0, 0, width, height, hScreen, 0, 0, SRCCOPY);
        } else {
            StretchBlt(hDC, 0, 0, width, height, hScreen, 0, 0, scr_w, scr_h, SRCCOPY);
        }
    }

    GdiFlush();
    return dib_bits;
}

void ScreenCapture::close() {
    if (hBitmap) { DeleteObject(hBitmap); hBitmap = nullptr; }
    dib_bits = nullptr;
    if (hDC) { DeleteDC(hDC); hDC = nullptr; }
    if (hScreen) { ReleaseDC(NULL, hScreen); hScreen = nullptr; }
    if (buffer) { delete[] buffer; buffer = nullptr; }

    if (pSharedBuf) { UnmapViewOfFile(pSharedBuf); pSharedBuf = nullptr; }
    if (hMapFile) { CloseHandle(hMapFile); hMapFile = nullptr; }
    if (hMutex) { CloseHandle(hMutex); hMutex = nullptr; }
    if (game_sws) { sws_freeContext(game_sws); game_sws = nullptr; }
    last_sws_w = last_sws_h = 0;
    game_hook_connected = false;

    if (aero_disabled_by_us) {
        set_aero_composition(true);
        aero_disabled_by_us = false;
    }
    target_hwnd = nullptr;
    target_pid = 0;
}

ScreenCapture::~ScreenCapture() {
    close();
}