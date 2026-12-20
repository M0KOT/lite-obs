#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <dxgi.h>
#include <GL/gl.h>

#ifdef LITEOBS_HAS_VULKAN
#include <vulkan/vulkan.h>
#endif

#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstdarg>

static void hook_log(const char* fmt, ...) {
    FILE* f = std::fopen("C:\\LiteOBS_hook.log", "a");
    if (!f) return;
    std::fprintf(f, "[pid=%lu] ", (unsigned long)GetCurrentProcessId());
    va_list args;
    va_start(args, fmt);
    std::vfprintf(f, fmt, args);
    va_end(args);
    std::fprintf(f, "\n");
    std::fclose(f);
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
static HANDLE g_hMapFile = nullptr;
static uint8_t* g_pSharedBuf = nullptr;
static HANDLE g_hMutex = nullptr;
static uint64_t g_frameCounter = 0;
static HMODULE g_hSelfModule = nullptr;
static HANDLE g_hUnloadEvent = nullptr;

static void** g_dx11Vtable = nullptr;
static void** g_d3d9Vtable = nullptr;

static thread_local std::vector<uint8_t> g_local_buf;

static void init_shared_mem() {
    if (g_pSharedBuf) return;
    g_hMutex = CreateMutexA(nullptr, FALSE, "Local\\LiteOBS_GameMutex");
    g_hMapFile = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)MAX_SHARED_SIZE, "Local\\LiteOBS_GameFrame");
    if (g_hMapFile) {
        g_pSharedBuf = (uint8_t*)MapViewOfFile(g_hMapFile, FILE_MAP_ALL_ACCESS, 0, 0, MAX_SHARED_SIZE);
    }
}

static void publish_bgra_frame(const uint8_t* src, int w, int h, int src_pitch, bool flip_y, bool swap_rb = false) {
    init_shared_mem();
    if (!g_pSharedBuf || w <= 0 || h <= 0 || w > 3840 || h > 2160) return;

    size_t frame_size = (size_t)w * h * 4;
    if (g_local_buf.size() < frame_size) g_local_buf.resize(frame_size);

    for (int y = 0; y < h; y++) {
        int src_y = flip_y ? (h - 1 - y) : y;
        const uint8_t* srow = src + src_y * src_pitch;
        uint8_t* drow = g_local_buf.data() + y * (w * 4);
        if (!swap_rb) {
            std::memcpy(drow, srow, w * 4);
        } else {
            for (int x = 0; x < w; x++) {
                drow[x * 4 + 0] = srow[x * 4 + 2];
                drow[x * 4 + 1] = srow[x * 4 + 1];
                drow[x * 4 + 2] = srow[x * 4 + 0];
                drow[x * 4 + 3] = 255;
            }
        }
    }

    DWORD mtx_res = g_hMutex ? WaitForSingleObject(g_hMutex, 16) : WAIT_OBJECT_0;
    if (mtx_res != WAIT_OBJECT_0 && mtx_res != WAIT_ABANDONED) return;

    auto* hdr = reinterpret_cast<SharedFrameHeader*>(g_pSharedBuf);
    hdr->magic = 0x4C4F4253;
    hdr->width = (uint32_t)w;
    hdr->height = (uint32_t)h;
    hdr->pitch = (uint32_t)(w * 4);
    hdr->pid = GetCurrentProcessId();
    hdr->active = 1;

    uint8_t* dst = g_pSharedBuf + sizeof(SharedFrameHeader);
    std::memcpy(dst, g_local_buf.data(), frame_size);
    hdr->frame_id = ++g_frameCounter;

    if (g_hMutex) ReleaseMutex(g_hMutex);
}

#ifdef _WIN64
static const size_t JMP_SIZE = 14;
#else
static const size_t JMP_SIZE = 5;
#endif

static uint8_t orig_gl_bytes[14] = {0};
#ifdef LITEOBS_HAS_VULKAN
static uint8_t orig_vk_bytes[14] = {0};
#endif

static void patch_jmp(void* target, void* detour, uint8_t* backup) {
    DWORD old_prot;
    VirtualProtect(target, JMP_SIZE, PAGE_EXECUTE_READWRITE, &old_prot);
    if (backup) std::memcpy(backup, target, JMP_SIZE);
    uint8_t* p = (uint8_t*)target;
#ifdef _WIN64
    p[0] = 0xFF; p[1] = 0x25;
    *(uint32_t*)(p + 2) = 0;
    *(uint64_t*)(p + 6) = (uint64_t)detour;
#else
    p[0] = 0xE9;
    *(int32_t*)(p + 1) = (int32_t)((uintptr_t)detour - (uintptr_t)target - 5);
#endif
    VirtualProtect(target, JMP_SIZE, old_prot, &old_prot);
}

static void restore_jmp(void* target, const uint8_t* backup) {
    DWORD old_prot;
    VirtualProtect(target, JMP_SIZE, PAGE_EXECUTE_READWRITE, &old_prot);
    std::memcpy(target, backup, JMP_SIZE);
    VirtualProtect(target, JMP_SIZE, old_prot, &old_prot);
}

// ============================================================
// OPENGL
// ============================================================
typedef BOOL(WINAPI* PFN_wglSwapBuffers)(HDC);
static PFN_wglSwapBuffers orig_wglSwapBuffers = nullptr;

static BOOL WINAPI hooked_wglSwapBuffers(HDC hdc) {
    HWND hwnd = WindowFromDC(hdc);
    RECT rc;
    if (hwnd && GetClientRect(hwnd, &rc)) {
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        if (w > 0 && h > 0 && w <= 3840 && h <= 2160) {
            static std::vector<uint8_t> gl_buf;
            gl_buf.resize((size_t)w * h * 4);
            glReadBuffer(GL_BACK);
            glReadPixels(0, 0, w, h, 0x80E1, GL_UNSIGNED_BYTE, gl_buf.data());
            publish_bgra_frame(gl_buf.data(), w, h, w * 4, true);
        }
    }
    restore_jmp((void*)orig_wglSwapBuffers, orig_gl_bytes);
    BOOL res = orig_wglSwapBuffers(hdc);
    patch_jmp((void*)orig_wglSwapBuffers, (void*)hooked_wglSwapBuffers, nullptr);
    return res;
}

// ============================================================
// DX11
// ============================================================
typedef HRESULT(STDMETHODCALLTYPE* PFN_DXGI_Present)(IDXGISwapChain*, UINT, UINT);
static PFN_DXGI_Present orig_dxgiPresent = nullptr;
static ID3D11Texture2D* g_stagingTex = nullptr;
static int g_stagW = 0, g_stagH = 0;

static HRESULT STDMETHODCALLTYPE hooked_dxgiPresent(IDXGISwapChain* swap, UINT sync, UINT flags) {
    ID3D11Device* dev = nullptr;
    if (SUCCEEDED(swap->GetDevice(__uuidof(ID3D11Device), (void**)&dev)) && dev) {
        ID3D11DeviceContext* ctx = nullptr;
        dev->GetImmediateContext(&ctx);
        ID3D11Texture2D* backBuf = nullptr;
        if (ctx && SUCCEEDED(swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backBuf)) && backBuf) {
            D3D11_TEXTURE2D_DESC desc;
            backBuf->GetDesc(&desc);
            if (!g_stagingTex || g_stagW != (int)desc.Width || g_stagH != (int)desc.Height) {
                if (g_stagingTex) g_stagingTex->Release();
                D3D11_TEXTURE2D_DESC sdesc = desc;
                sdesc.Usage = D3D11_USAGE_STAGING;
                sdesc.BindFlags = 0;
                sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                sdesc.MiscFlags = 0;
                sdesc.SampleDesc.Count = 1;
                sdesc.SampleDesc.Quality = 0;
                if (SUCCEEDED(dev->CreateTexture2D(&sdesc, nullptr, &g_stagingTex))) {
                    g_stagW = desc.Width;
                    g_stagH = desc.Height;
                }
            }
            if (g_stagingTex) {
                ctx->CopyResource(g_stagingTex, backBuf);
                D3D11_MAPPED_SUBRESOURCE mapped;
                bool is_rgba = (desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                                desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                                desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS);
                if (SUCCEEDED(ctx->Map(g_stagingTex, 0, D3D11_MAP_READ, 0, &mapped))) {
                    publish_bgra_frame((const uint8_t*)mapped.pData, g_stagW, g_stagH, mapped.RowPitch, false, is_rgba);
                    ctx->Unmap(g_stagingTex, 0);
                }
            }
            backBuf->Release();
        }
        if (ctx) ctx->Release();
        dev->Release();
    }
    return orig_dxgiPresent(swap, sync, flags);
}

// ============================================================
// DX9
// ============================================================
typedef HRESULT(STDMETHODCALLTYPE* PFN_D3D9_Present)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
static PFN_D3D9_Present orig_d3d9Present = nullptr;
static IDirect3DSurface9* g_d3d9SysSurf = nullptr;
static int g_d3d9W = 0, g_d3d9H = 0;

static HRESULT STDMETHODCALLTYPE hooked_d3d9Present(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    IDirect3DSurface9* rt = nullptr;
    if (SUCCEEDED(dev->GetRenderTarget(0, &rt)) && rt) {
        D3DSURFACE_DESC desc;
        rt->GetDesc(&desc);
        if (!g_d3d9SysSurf || g_d3d9W != (int)desc.Width || g_d3d9H != (int)desc.Height) {
            if (g_d3d9SysSurf) g_d3d9SysSurf->Release();
            D3DFORMAT fmt = (desc.Format == D3DFMT_X8R8G8B8 || desc.Format == D3DFMT_A8R8G8B8) ? desc.Format : D3DFMT_A8R8G8B8;
            if (SUCCEEDED(dev->CreateOffscreenPlainSurface(desc.Width, desc.Height, fmt, D3DPOOL_SYSTEMMEM, &g_d3d9SysSurf, nullptr))) {
                g_d3d9W = desc.Width;
                g_d3d9H = desc.Height;
            }
        }
        if (g_d3d9SysSurf && (SUCCEEDED(dev->GetRenderTargetData(rt, g_d3d9SysSurf)) || SUCCEEDED(dev->GetFrontBufferData(0, g_d3d9SysSurf)))) {
            D3DLOCKED_RECT locked;
            if (SUCCEEDED(g_d3d9SysSurf->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
                publish_bgra_frame((const uint8_t*)locked.pBits, g_d3d9W, g_d3d9H, locked.Pitch, false);
                g_d3d9SysSurf->UnlockRect();
            }
        }
        rt->Release();
    }
    return orig_d3d9Present(dev, src, dst, wnd, dirty);
}

#ifdef LITEOBS_HAS_VULKAN
// ============================================================
// VULKAN (динамическая загрузка)
// ============================================================
typedef VkResult(VKAPI_PTR* PFN_vkQueuePresentKHR_t)(VkQueue, const VkPresentInfoKHR*);
static PFN_vkQueuePresentKHR_t orig_vkQueuePresentKHR = nullptr;
static HMODULE g_hVulkanLib = nullptr;

static VkResult VKAPI_PTR hooked_vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    if (orig_vkQueuePresentKHR) {
        return orig_vkQueuePresentKHR(queue, pPresentInfo);
    }
    return VK_SUCCESS;
}
#endif

// ============================================================
// ИНИЦИАЛИЗАЦИЯ
// ============================================================
static volatile LONG g_hook_installed = 0;

static DWORD WINAPI hook_init_thread(LPVOID) {
    if (InterlockedCompareExchange(&g_hook_installed, 1, 0) != 0) return 0;
    init_shared_mem();

    hook_log("hook_init_thread started");

    for (int retry = 0; retry < 20; retry++) {
        if (GetModuleHandleA("d3d11.dll") || GetModuleHandleA("d3d9.dll") ||
            GetModuleHandleA("opengl32.dll")) break;
        Sleep(250);
    }

    // --- OpenGL ---
    HMODULE hGL = GetModuleHandleA("opengl32.dll");
    if (hGL) {
        void* pSwap = (void*)GetProcAddress(hGL, "wglSwapBuffers");
        if (pSwap) {
            orig_wglSwapBuffers = (PFN_wglSwapBuffers)pSwap;
            patch_jmp(pSwap, (void*)hooked_wglSwapBuffers, orig_gl_bytes);
            hook_log("OpenGL wglSwapBuffers hooked");
        }
    }

    // --- DX11 ---
    HMODULE hD3D11 = GetModuleHandleA("d3d11.dll");
    if (hD3D11) {
        typedef HRESULT(WINAPI* PFN_CreateDevAndSwap)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
        auto fnCreate = (PFN_CreateDevAndSwap)GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain");
        if (fnCreate) {
            WNDCLASSA wc = { 0, DefWindowProcA, 0, 0, GetModuleHandleA(nullptr), nullptr, nullptr, nullptr, nullptr, "LiteOBSDummyDX11" };
            RegisterClassA(&wc);
            HWND dummy = CreateWindowA("LiteOBSDummyDX11", "", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
            DXGI_SWAP_CHAIN_DESC scd = {};
            scd.BufferCount = 1;
            scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.OutputWindow = dummy;
            scd.SampleDesc.Count = 1;
            scd.Windowed = TRUE;
            IDXGISwapChain* pSwap = nullptr;
            ID3D11Device* pDev = nullptr;
            ID3D11DeviceContext* pCtx = nullptr;
            if (SUCCEEDED(fnCreate(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &scd, &pSwap, &pDev, nullptr, &pCtx))) {
                void** vtable = *(void***)pSwap;
                DWORD old_prot;
                VirtualProtect(&vtable[8], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_prot);
                g_dx11Vtable = vtable;
                orig_dxgiPresent = (PFN_DXGI_Present)vtable[8];
                vtable[8] = (void*)hooked_dxgiPresent;
                VirtualProtect(&vtable[8], sizeof(void*), old_prot, &old_prot);
                hook_log("DX11 Present hooked");
                pCtx->Release(); pDev->Release(); pSwap->Release();
            }
            DestroyWindow(dummy);
            UnregisterClassA("LiteOBSDummyDX11", wc.hInstance);
        }
    }

    // --- DX9 ---
    HMODULE hD3D9 = GetModuleHandleA("d3d9.dll");
    if (hD3D9) {
        typedef IDirect3D9*(WINAPI* PFN_Direct3DCreate9)(UINT);
        auto fnD3D9 = (PFN_Direct3DCreate9)GetProcAddress(hD3D9, "Direct3DCreate9");
        if (fnD3D9) {
            IDirect3D9* d3d = fnD3D9(D3D_SDK_VERSION);
            if (d3d) {
                WNDCLASSA wc = { 0, DefWindowProcA, 0, 0, GetModuleHandleA(nullptr), nullptr, nullptr, nullptr, nullptr, "LiteOBSDummyDX9" };
                RegisterClassA(&wc);
                HWND dummy = CreateWindowA("LiteOBSDummyDX9", "", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
                D3DPRESENT_PARAMETERS pp = {};
                pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = dummy;
                IDirect3DDevice9* dev = nullptr;
                if (SUCCEEDED(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, dummy, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev))) {
                    void** vtable = *(void***)dev;
                    DWORD old_prot;
                    VirtualProtect(&vtable[17], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_prot);
                    g_d3d9Vtable = vtable;
                    orig_d3d9Present = (PFN_D3D9_Present)vtable[17];
                    vtable[17] = (void*)hooked_d3d9Present;
                    VirtualProtect(&vtable[17], sizeof(void*), old_prot, &old_prot);
                    hook_log("DX9 Present hooked");
                    dev->Release();
                }
                d3d->Release(); DestroyWindow(dummy); UnregisterClassA("LiteOBSDummyDX9", wc.hInstance);
            }
        }
    }

#ifdef LITEOBS_HAS_VULKAN
    // --- Vulkan (динамическая загрузка) ---
    g_hVulkanLib = LoadLibraryA("vulkan-1.dll");
    if (g_hVulkanLib) {
        void* pPresent = (void*)GetProcAddress(g_hVulkanLib, "vkQueuePresentKHR");
        if (pPresent) {
            orig_vkQueuePresentKHR = (PFN_vkQueuePresentKHR_t)pPresent;
            patch_jmp(pPresent, (void*)hooked_vkQueuePresentKHR, orig_vk_bytes);
            hook_log("Vulkan vkQueuePresentKHR hooked (dynamic)");
        } else {
            FreeLibrary(g_hVulkanLib);
            g_hVulkanLib = nullptr;
        }
    } else {
        hook_log("Vulkan: vulkan-1.dll not found, skipping");
    }
#endif

    g_hUnloadEvent = CreateEventA(nullptr, TRUE, FALSE, "Local\\LiteOBS_Unload");
    if (g_hUnloadEvent) WaitForSingleObject(g_hUnloadEvent, INFINITE);

    // --- ОЧИСТКА ---
    if (orig_wglSwapBuffers) restore_jmp((void*)orig_wglSwapBuffers, orig_gl_bytes);
    if (g_dx11Vtable && orig_dxgiPresent) {
        DWORD old_prot;
        if (VirtualProtect(&g_dx11Vtable[8], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_prot)) {
            g_dx11Vtable[8] = (void*)orig_dxgiPresent;
            VirtualProtect(&g_dx11Vtable[8], sizeof(void*), old_prot, &old_prot);
        }
    }
    if (g_d3d9Vtable && orig_d3d9Present) {
        DWORD old_prot;
        if (VirtualProtect(&g_d3d9Vtable[17], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_prot)) {
            g_d3d9Vtable[17] = (void*)orig_d3d9Present;
            VirtualProtect(&g_d3d9Vtable[17], sizeof(void*), old_prot, &old_prot);
        }
    }
#ifdef LITEOBS_HAS_VULKAN
    if (orig_vkQueuePresentKHR) restore_jmp((void*)orig_vkQueuePresentKHR, orig_vk_bytes);
    if (g_hVulkanLib) { FreeLibrary(g_hVulkanLib); g_hVulkanLib = nullptr; }
#endif

    Sleep(80);

    if (g_stagingTex) { g_stagingTex->Release(); g_stagingTex = nullptr; }
    if (g_d3d9SysSurf) { g_d3d9SysSurf->Release(); g_d3d9SysSurf = nullptr; }

    if (g_pSharedBuf) {
        auto* hdr = reinterpret_cast<SharedFrameHeader*>(g_pSharedBuf);
        hdr->active = 0;
        UnmapViewOfFile(g_pSharedBuf);
        g_pSharedBuf = nullptr;
    }
    if (g_hMapFile) { CloseHandle(g_hMapFile); g_hMapFile = nullptr; }
    if (g_hMutex) {
        DWORD w = WaitForSingleObject(g_hMutex, 100);
        if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) ReleaseMutex(g_hMutex);
        CloseHandle(g_hMutex);
        g_hMutex = nullptr;
    }
    if (g_hUnloadEvent) { CloseHandle(g_hUnloadEvent); g_hUnloadEvent = nullptr; }

    hook_log("unloading DLL cleanly");
    FreeLibraryAndExitThread(g_hSelfModule, 0);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hSelfModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, hook_init_thread, nullptr, 0, nullptr);
        if (hThread) CloseHandle(hThread);
    }
    return TRUE;
}