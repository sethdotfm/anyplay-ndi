#include "shm.h"

#include <atomic>
#include <windows.h>

std::unique_ptr<SharedMemory> SharedMemory::create(uint64_t size, std::string& error) {
    static std::atomic<unsigned> count{0};
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const std::string name = "Local\\anyplay-ndi-" + std::to_string(GetCurrentProcessId()) + "-" +
                             std::to_string(now.QuadPart) + "-" + std::to_string(++count);
    HANDLE handle = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                       static_cast<DWORD>(size >> 32), static_cast<DWORD>(size), name.c_str());
    DWORD code = GetLastError();
    if (handle && code == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        handle = nullptr;
    }
    void* data = nullptr;
    if (handle) {
        data = MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(size));
        code = GetLastError();
    }
    if (!data) {
        error = "Windows error " + std::to_string(code);
        if (handle) CloseHandle(handle);
        return nullptr;
    }
    return std::unique_ptr<SharedMemory>(new SharedMemory(name, static_cast<uint8_t*>(data), size, handle));
}

SharedMemory::~SharedMemory() {
    UnmapViewOfFile(data_);
    CloseHandle(handle_);
}

void SharedMemory::remove_all() {}
void SharedMemory::sweep_stale() {}
