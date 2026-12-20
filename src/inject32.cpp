#include <windows.h>
#include <cstdlib>
#include <cstring>

int main(int argc, char* argv[]) {
    if (argc < 3) return 1;
    DWORD pid = (DWORD)std::strtoul(argv[1], nullptr, 10);
    const char* dll_path = argv[2];
    if (pid == 0 || !dll_path || dll_path[0] == '\0') return 2;

    if (GetFileAttributesA(dll_path) == INVALID_FILE_ATTRIBUTES) return 3;

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
        PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE, pid);
    if (!hProc) return 4;

    size_t alloc_sz = std::strlen(dll_path) + 1;
    void* remote_mem = VirtualAllocEx(hProc, nullptr, alloc_sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_mem) {
        CloseHandle(hProc);
        return 5;
    }

    WriteProcessMemory(hProc, remote_mem, dll_path, alloc_sz, nullptr);
    HMODULE hKernel = GetModuleHandleA("kernel32.dll");
    LPTHREAD_START_ROUTINE pLoadLib = (LPTHREAD_START_ROUTINE)GetProcAddress(hKernel, "LoadLibraryA");

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, pLoadLib, remote_mem, 0, nullptr);
    if (hThread) {
        WaitForSingleObject(hThread, 2000);
        CloseHandle(hThread);
    }

    VirtualFreeEx(hProc, remote_mem, 0, MEM_RELEASE);
    CloseHandle(hProc);
    return hThread ? 0 : 6;
}
