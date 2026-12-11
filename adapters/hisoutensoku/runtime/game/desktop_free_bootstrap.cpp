// Instance isolation and audio initialization checks adapted from Soku Replay Lab (MIT).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string_view>
#include "graphics_dependencies.hpp"

#pragma comment(linker, "/EXPORT:Direct3DCreate9=_StartPrivateBattleHost@4")
#ifdef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
#pragma comment(linker, "/EXPORT:CreateMutexA=_StartPrivateMutex@12")
#endif

struct IDirect3D9;
IDirect3D9 *make_cpu_graphics_contract(UINT version) noexcept;
using Report = void (__cdecl *)(const char *);
void set_graphics_reports(Report report) noexcept;
#ifdef FIGHTLAB_OFFLINE_IMPORTS
extern "C" void WINAPI OfflineSleep(DWORD milliseconds) noexcept;
extern "C" DWORD WINAPI OfflineWaitForSingleObject(HANDLE object, DWORD milliseconds) noexcept;
#endif

namespace {
using Initialize = bool (__cdecl *)(HMODULE, HMODULE);
HMODULE bootstrap;

using CreateMutexEntry = HANDLE (WINAPI*)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
CreateMutexEntry stock_create_mutex = nullptr;
char instance_name[56] = "Local\\SokuHeadless-";

HANDLE WINAPI create_arena_mutex(LPSECURITY_ATTRIBUTES attributes, BOOL owner, LPCSTR name) noexcept {
    // Leave any other named object or API caller with its stock behavior.
    if (name == reinterpret_cast<LPCSTR>(0x00861ba4)) name = instance_name;
    return stock_create_mutex(attributes, owner, name);
}

bool namespace_instance() noexcept {
    constexpr auto prefix = sizeof("Local\\SokuHeadless-") - 1;
    if (GetEnvironmentVariableA("SOKU_ENGINE_TOKEN", instance_name + prefix,
        static_cast<DWORD>(sizeof(instance_name) - prefix)) != 32) return false;
#ifdef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
    stock_create_mutex = &CreateMutexA;
    return std::strspn(instance_name + prefix, "0123456789abcdef") == 32;
#else
    if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x00400000 ||
        std::memcmp(reinterpret_cast<const void*>(0x007fb5ad),
            "\x68\xa4\x1b\x86\x00\x6a\x01\x33\xdb\x53\xff\x15\x3c\x70\x85\x00", 16)) return false;
    // Keep a stock mutex for each arena, scoped to the authenticated launch token.
    auto* const entry = reinterpret_cast<CreateMutexEntry*>(0x0085703c);
    DWORD previous = 0;
    if (!VirtualProtect(entry, sizeof(*entry), PAGE_READWRITE, &previous)) return false;
    stock_create_mutex = *entry;
    *entry = &create_arena_mutex;
    DWORD ignored = 0;
    return VirtualProtect(entry, sizeof(*entry), previous, &ignored) != FALSE;
#endif
}

bool disable_audio() noexcept {
    using namespace std::string_view_literals;
    struct Patch {
        uintptr_t address;
        std::string_view original;
        std::string_view replacement;
    };
    constexpr Patch patches[] = {
        // Take the stock branch around DirectSound device initialization.
        {0x00407a86, "\x74\x13\x8b\x43\x18\x8b\x0b\x50\xe8\x7d\x0d\x01\x00"sv,
            "\xeb\x13"sv},
        // Skip the music worker threads and the 64 preallocated effect buffers.
        {0x0041e1f0, "\xb9\x50\xfe\x89\x00\xe8\x46\x55\xfe\xff"
                     "\xb9\xf8\xf9\x89\x00\xe8\x8c\x37\xfe\xff"sv,
            "\xeb\x12"sv},
        // Return the output pointer with the stock no-sound handle (zero).
        {0x00401af0, "\x55\x8b\xec\x83\xe4\xf8\x83\xec\x0c\x53\x56\x57\x8b\xd9"sv,
            "\x8b\x44\x24\x04\xc7\x00\x00\x00\x00\x00\xc2\x08\x00"sv},
        // Allocate no music handle and acknowledge playback without queuing work.
        {0x004039a0, "\x56\x8b\x74\x24\x08\x57\x56\x8d\x79\x38\xc7\x06\x00"sv,
            "\x8b\x44\x24\x04\xc7\x00\x00\x00\x00\x00\xc2\x04\x00"sv},
        {0x004039c0, "\x55\x8b\xec\x83\xe4\xf8\x83\xec\x0c"sv,
            "\xb0\x01\xc2\x10\x00"sv},
    };
    for (const auto& patch : patches) {
        const auto* entry = reinterpret_cast<const char*>(patch.address);
#ifndef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
        if (std::memcmp(entry, patch.original.data(), patch.original.size()) == 0) continue;
#endif
        const auto prefix = patch.replacement.size();
        if (std::memcmp(entry, patch.replacement.data(), prefix) != 0 ||
            std::memcmp(entry + prefix, patch.original.data() + prefix, patch.original.size() - prefix) != 0)
            return false;
    }
#ifndef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
    for (const auto& patch : patches) {
        auto* const entry = reinterpret_cast<void*>(patch.address);
        if (std::memcmp(entry, patch.replacement.data(), patch.replacement.size()) == 0) continue;
        DWORD previous = 0;
        if (!VirtualProtect(entry, patch.replacement.size(), PAGE_EXECUTE_READWRITE, &previous)) return false;
        std::memcpy(entry, patch.replacement.data(), patch.replacement.size());
        DWORD ignored = 0;
        if (!VirtualProtect(entry, patch.replacement.size(), previous, &ignored) ||
            !FlushInstructionCache(GetCurrentProcess(), entry, patch.replacement.size())) return false;
    }
#endif
    return true;
}

#if defined(FIGHTLAB_OFFLINE_IMPORTS) && !defined(FIGHTLAB_PACKED_STOCK_BOOTSTRAP)
bool install_private_waits() noexcept {
    // These are the two named KERNEL32 thunks in the pinned stock image.
    constexpr uintptr_t wait_slot = 0x008570a0, sleep_slot = 0x008571c8;
    auto *const wait = reinterpret_cast<decltype(&WaitForSingleObject) *>(wait_slot);
    auto *const sleep = reinterpret_cast<decltype(&Sleep) *>(sleep_slot);
    const auto kernel = GetModuleHandleW(L"kernel32.dll");
    const auto original_wait = reinterpret_cast<decltype(&WaitForSingleObject)>(
        GetProcAddress(kernel, "WaitForSingleObject"));
    const auto original_sleep = reinterpret_cast<decltype(&Sleep)>(GetProcAddress(kernel, "Sleep"));
    if (!original_wait || !original_sleep || *wait != original_wait || *sleep != original_sleep) return false;

    constexpr auto bytes = sleep_slot - wait_slot + sizeof(*sleep);
    DWORD previous = 0;
    if (!VirtualProtect(wait, bytes, PAGE_READWRITE, &previous)) return false;
    *wait = OfflineWaitForSingleObject;
    *sleep = OfflineSleep;
    DWORD ignored = 0;
    return VirtualProtect(wait, bytes, previous, &ignored) != FALSE;
}
#endif

bool load_battle_bridge() noexcept {
    char token[33]{};
    if (GetEnvironmentVariableA("SOKU_ENGINE_TOKEN", token, sizeof(token)) != 32 ||
        std::strspn(token, "0123456789abcdef") != 32 || !graphics_libraries_absent()) return false;
#ifdef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
    if (reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) != 0x00400000 || !disable_audio()) return false;
#endif

    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;
    auto filename = std::wcsrchr(path, L'\\');
    constexpr wchar_t module[] = L"modules\\HeadlessPracticeAi\\PracticeAi.dll";
    if (!filename || wcscpy_s(filename + 1, MAX_PATH - (filename + 1 - path), module)) return false;

    const auto bridge = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!bridge) return false;
    const auto initialize = reinterpret_cast<Initialize>(GetProcAddress(bridge, "Initialize"));
    const auto report = reinterpret_cast<Report>(GetProcAddress(bridge, "NoteGraphicsContractCall"));
    if (!initialize || !report || !initialize(bridge, bootstrap)) return false;
    set_graphics_reports(report);
    return true;
}
}

#ifdef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
extern "C" HANDLE WINAPI StartPrivateMutex(LPSECURITY_ATTRIBUTES attributes, BOOL owner, LPCSTR name) noexcept {
    return create_arena_mutex(attributes, owner, name);
}
#endif

extern "C" IDirect3D9 *WINAPI StartPrivateBattleHost(UINT version) noexcept {
    static const bool ready = load_battle_bridge();
    return ready ? make_cpu_graphics_contract(version) : nullptr;
}

BOOL WINAPI DllMain(HMODULE self, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    bootstrap = self;
#ifdef FIGHTLAB_PACKED_STOCK_BOOTSTRAP
    return namespace_instance();
#else
    if (!namespace_instance() || !disable_audio()) return FALSE;
#ifdef FIGHTLAB_OFFLINE_IMPORTS
    return install_private_waits();
#else
    return TRUE;
#endif
#endif
}
