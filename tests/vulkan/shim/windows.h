// Linux test build of the ICD only. The test supplies the escape transport.
#pragma once
#include <mutex>
#include <thread>
#include <chrono>
#include <cstdint>
#define WINAPI
#define SRWLOCK_INIT {}
using UINT = uint32_t;
using LONG = int32_t;
using ULONGLONG = uint64_t;
using HMODULE = void*;
using SRWLOCK = std::mutex;
inline void AcquireSRWLockExclusive(SRWLOCK* l) { l->lock(); }
inline void ReleaseSRWLockExclusive(SRWLOCK* l) { l->unlock(); }
inline HMODULE GetModuleHandleW(const wchar_t*) { return nullptr; }
inline HMODULE LoadLibraryW(const wchar_t*) { return nullptr; }
inline void* GetProcAddress(HMODULE, const char*) { return nullptr; }
inline void Sleep(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline uint64_t GetTickCount64() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
