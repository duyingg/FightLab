#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <cstdio>
#include <initializer_list>
#include <chrono>

template<class Type>
static Type load(HMODULE module, unsigned ordinal) {
    return reinterpret_cast<Type>(GetProcAddress(module, MAKEINTRESOURCEA(ordinal)));
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 2) return 1;
    const auto module = LoadLibraryW(argv[1]);
    if (!module) return 2;
    for (const unsigned ordinal : {2u, 3u, 8u, 9u, 11u, 15u, 17u, 20u, 22u, 23u, 52u, 111u, 115u, 116u})
        if (!GetProcAddress(module, MAKEINTRESOURCEA(ordinal))) return 3;
    using Start = int (WINAPI *)(WORD, WSADATA *);
    using Socket = SOCKET (WINAPI *)(int, int, int);
    using Error = int (WINAPI *)();
    using Swap = u_short (WINAPI *)(u_short);
    const auto start = load<Start>(module, 115);
    const auto make_socket = load<Socket>(module, 23);
    const auto last_error = load<Error>(module, 111);
    const auto cleanup = load<Error>(module, 116);
    WSADATA data{};
    if (start(MAKEWORD(2, 2), &data) || data.wVersion != MAKEWORD(2, 2) ||
        make_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) != INVALID_SOCKET || last_error() != WSAENETDOWN || cleanup())
        return 4;
    if (load<Swap>(module, 9)(0x1234) != 0x3412 || load<Swap>(module, 15)(0x3412) != 0x1234) return 5;

    using SetPeriod = UINT (WINAPI *)(UINT);
    using Milliseconds = DWORD (WINAPI *)();
    const auto period = reinterpret_cast<SetPeriod>(GetProcAddress(module, "timeBeginPeriod"));
    const auto counter = reinterpret_cast<Milliseconds>(GetProcAddress(module, "timeGetTime"));
    if (!period || !counter || period(1)) return 6;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
    auto last = counter();
    unsigned ticks = 0;
    DWORD smallest = MAXDWORD;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto next = counter();
        const DWORD advance = next - last;
        if (advance == 0) continue;
        if (advance > 1000) return 7;
        if (advance < smallest) smallest = advance;
        ++ticks;
        last = next;
    }
    if (ticks < 20 || smallest != 1 || GetModuleHandleW(L"ws2_32.dll") || GetModuleHandleW(L"winmm.dll")) return 8;
    std::printf("winsock_ordinals=14 socket_creation=disabled timer_ticks=%u min_ms=%lu winsock_and_winmm_mappings=none\n",
                ticks, static_cast<unsigned long>(smallest));
    return 0;
}
