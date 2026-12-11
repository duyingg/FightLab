// Private 1.10a imports for the offline VS COM host. No socket or multimedia
// subsystem is used. The original imports the socket functions by ordinal.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <intrin.h>
#include <cstring>
#include "offline_wait_counts.hpp"

#pragma comment(linker, "/EXPORT:OfflineBind=_OfflineBind@12,@2,NONAME")
#pragma comment(linker, "/EXPORT:OfflineCloseSocket=_OfflineCloseSocket@4,@3,NONAME")
#pragma comment(linker, "/EXPORT:OfflineHtonl=_OfflineHtonl@4,@8,NONAME")
#pragma comment(linker, "/EXPORT:OfflineHtons=_OfflineHtons@4,@9,NONAME")
#pragma comment(linker, "/EXPORT:OfflineInetAddr=_OfflineInetAddr@4,@11,NONAME")
#pragma comment(linker, "/EXPORT:OfflineNtohs=_OfflineHtons@4,@15,NONAME")
#pragma comment(linker, "/EXPORT:OfflineRecvFrom=_OfflineRecvFrom@24,@17,NONAME")
#pragma comment(linker, "/EXPORT:OfflineSendTo=_OfflineSendTo@24,@20,NONAME")
#pragma comment(linker, "/EXPORT:OfflineShutdown=_OfflineShutdown@8,@22,NONAME")
#pragma comment(linker, "/EXPORT:OfflineSocket=_OfflineSocket@12,@23,NONAME")
#pragma comment(linker, "/EXPORT:OfflineGetHostByName=_OfflineGetHostByName@4,@52,NONAME")
#pragma comment(linker, "/EXPORT:OfflineGetLastError=_OfflineGetLastError@0,@111,NONAME")
#pragma comment(linker, "/EXPORT:OfflineStartup=_OfflineStartup@8,@115,NONAME")
#pragma comment(linker, "/EXPORT:OfflineCleanup=_OfflineCleanup@0,@116,NONAME")
#pragma comment(linker, "/EXPORT:timeBeginPeriod=_OfflineTimeBeginPeriod@4")
#pragma comment(linker, "/EXPORT:timeGetTime=_OfflineTimeGetTime@0")
#ifdef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
#pragma comment(linker, "/EXPORT:Sleep=_OfflineSleep@4")
#pragma comment(linker, "/EXPORT:WaitForSingleObject=_OfflineWaitForSingleObject@8")
#endif

namespace {
thread_local int socket_error;
volatile LONG short_sleep_calls, short_sleep_ms, short_object_wait_calls, short_object_wait_ms;

int disabled_socket_operation() noexcept {
    socket_error = WSAENETDOWN;
    return SOCKET_ERROR;
}

struct PerformanceClock {
    const ULONGLONG start_ms = GetTickCount64();
    LARGE_INTEGER start{}, frequency{};

    PerformanceClock() noexcept {
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
    }

    DWORD milliseconds() const noexcept {
        if (frequency.QuadPart <= 0) return GetTickCount();
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const auto elapsed = now.QuadPart - start.QuadPart;
        const auto seconds = elapsed / frequency.QuadPart;
        const auto remainder = elapsed % frequency.QuadPart;
        return DWORD(start_ms + seconds * 1000 + remainder * 1000 / frequency.QuadPart);
    }
};

struct ShortWaitTimer {
    const HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                TIMER_MODIFY_STATE | SYNCHRONIZE);

    ~ShortWaitTimer() { if (handle) CloseHandle(handle); }
};

HANDLE arm_short_wait(DWORD milliseconds) noexcept {
    // Longer waits already tolerate the system scheduling quantum. Zero and
    // INFINITE must retain their normal polling and blocking semantics.
    if (milliseconds == 0 || milliseconds > 16) return nullptr;
    thread_local const ShortWaitTimer timer;
    if (!timer.handle) return nullptr;
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(milliseconds) * 10000;
    return SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE) ? timer.handle : nullptr;
}
}

extern "C" int WINAPI OfflineStartup(WORD requested, WSADATA *data) noexcept {
    const auto major = LOBYTE(requested), minor = HIBYTE(requested);
    if (major != 1 && major != 2) return WSAVERNOTSUPPORTED;
    if (!data) return WSAEFAULT;
    const auto highest_minor = major == 1 ? 1 : 2;
    std::memset(data, 0, sizeof(*data));
    data->wVersion = MAKEWORD(major, minor < highest_minor ? minor : highest_minor);
    data->wHighVersion = MAKEWORD(2, 2);
    socket_error = 0;
    return 0;
}

extern "C" int WINAPI OfflineCleanup() noexcept { return 0; }
extern "C" int WINAPI OfflineGetLastError() noexcept { return socket_error; }
extern "C" u_long WINAPI OfflineHtonl(u_long value) noexcept { return _byteswap_ulong(value); }
extern "C" u_short WINAPI OfflineHtons(u_short value) noexcept { return _byteswap_ushort(value); }

extern "C" int WINAPI OfflineBind(SOCKET, const sockaddr *, int) noexcept { return disabled_socket_operation(); }
extern "C" int WINAPI OfflineCloseSocket(SOCKET) noexcept { return disabled_socket_operation(); }
extern "C" int WINAPI OfflineRecvFrom(SOCKET, char *, int, int, sockaddr *, int *) noexcept {
    return disabled_socket_operation();
}
extern "C" int WINAPI OfflineSendTo(SOCKET, const char *, int, int, const sockaddr *, int) noexcept {
    return disabled_socket_operation();
}
extern "C" int WINAPI OfflineShutdown(SOCKET, int) noexcept { return disabled_socket_operation(); }
extern "C" SOCKET WINAPI OfflineSocket(int, int, int) noexcept {
    disabled_socket_operation();
    return INVALID_SOCKET;
}
extern "C" hostent *WINAPI OfflineGetHostByName(const char *) noexcept {
    disabled_socket_operation();
    return nullptr;
}
extern "C" u_long WINAPI OfflineInetAddr(const char *) noexcept {
    disabled_socket_operation();
    return INADDR_NONE;
}

// Preserve the original 32-bit milliseconds-since-boot contract without
// inheriting the coarse tick interval when WinMM is absent.
extern "C" DWORD WINAPI OfflineTimeGetTime() noexcept {
    using PreciseInterruptClock = void (WINAPI *)(PULONGLONG);
    static const auto precise_clock = reinterpret_cast<PreciseInterruptClock>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "QueryInterruptTimePrecise"));
    if (precise_clock) {
        ULONGLONG ticks{};
        precise_clock(&ticks);
        return DWORD(ticks / 10000);
    }
    static const PerformanceClock fallback;
    return fallback.milliseconds();
}
extern "C" UINT WINAPI OfflineTimeBeginPeriod(UINT) noexcept { return 0; }

extern "C" void WINAPI OfflineSleep(DWORD milliseconds) noexcept {
    const auto previous_error = GetLastError();
    if (const auto timer = arm_short_wait(milliseconds)) {
        if (WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0) {
            InterlockedIncrement(&short_sleep_calls);
            InterlockedExchangeAdd(&short_sleep_ms, LONG(milliseconds));
            SetLastError(previous_error);
            return;
        }
        CancelWaitableTimer(timer);
    }
    SetLastError(previous_error);
    Sleep(milliseconds);
}

extern "C" DWORD WINAPI OfflineWaitForSingleObject(HANDLE object, DWORD milliseconds) noexcept {
    const auto previous_error = GetLastError();
    if (const auto timer = arm_short_wait(milliseconds)) {
        // The original object wins a simultaneous signal. Its return codes,
        // including WAIT_ABANDONED, have the same value at index zero.
        const HANDLE objects[]{object, timer};
        const auto result = WaitForMultipleObjects(2, objects, FALSE, INFINITE);
        const auto error = result == WAIT_FAILED ? GetLastError() : previous_error;
        if (result != WAIT_OBJECT_0 + 1) CancelWaitableTimer(timer);
        InterlockedIncrement(&short_object_wait_calls);
        InterlockedExchangeAdd(&short_object_wait_ms, LONG(milliseconds));
        SetLastError(error);
        return result == WAIT_OBJECT_0 + 1 ? WAIT_TIMEOUT : result;
    }
    SetLastError(previous_error);
    return WaitForSingleObject(object, milliseconds);
}

extern "C" __declspec(dllexport) void OfflineReadWaitCounts(OfflineWaitCounts *out) noexcept {
    out->sleep_calls = ULONG(InterlockedCompareExchange(&short_sleep_calls, 0, 0));
    out->sleep_requested_ms = ULONG(InterlockedCompareExchange(&short_sleep_ms, 0, 0));
    out->object_wait_calls = ULONG(InterlockedCompareExchange(&short_object_wait_calls, 0, 0));
    out->object_wait_requested_ms = ULONG(InterlockedCompareExchange(&short_object_wait_ms, 0, 0));
}
