#pragma once

#include <cstdio>
#include <cstdint>
#include "SokuAddresses.hpp"

namespace startup_audit {
using LoadTexture = int *(__thiscall *)(void *, int *, const char *, void *, void *);
using LoadDesign = void (__thiscall *)(void *, const char *);

inline LoadTexture load_texture;
inline LoadDesign load_design;
inline FILE *trace;
inline volatile LONG asset_reads;
inline volatile LONG fault_written;

inline bool begins_with(const char *path, const char *prefix) noexcept {
    for (; *prefix; ++path, ++prefix) {
        auto c = *path;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == '\\') c = '/';
        if (c != *prefix) return false;
    }
    return true;
}

inline void asset(const char *type, const char *path) noexcept {
    if (path && (begins_with(path, "data/menu/") || begins_with(path, "data/scene/")) &&
        InterlockedIncrement(&asset_reads) <= 128) {
        std::fprintf(trace, "startup_asset,%s,%.240s\n", type, path);
        std::fflush(trace);
    }
}

inline int *__fastcall trace_texture(void *manager, void *, int *result, const char *path,
    void *parameter1, void *parameter2) {
    asset("texture", path);
    return load_texture(manager, result, path, parameter1, parameter2);
}

inline void __fastcall trace_design(void *design, void *, const char *path) {
    asset("design", path);
    load_design(design, path);
}

inline LONG CALLBACK trace_fault(EXCEPTION_POINTERS *information) noexcept {
    const auto &record = *information->ExceptionRecord;
    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && !InterlockedExchange(&fault_written, 1)) {
        const auto address = reinterpret_cast<std::uintptr_t>(record.ExceptionAddress);
        const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto attempted = record.NumberParameters > 1 ? record.ExceptionInformation[1] : ULONG_PTR(0);
        std::fprintf(trace, "startup_fault,ip=0x%08lx,game_base=0x%08lx,address=0x%08lx\n",
            static_cast<unsigned long>(address), static_cast<unsigned long>(base), static_cast<unsigned long>(attempted));
        std::fflush(trace);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

inline bool install(FILE *output) noexcept {
    trace = output;
    auto *texture = reinterpret_cast<void *>(SokuLib::ADDR_TEXTURE_MANAGER_LOAD_TEXTURE);
    // SokuLib's CDesign::loadResource delegates to slot 4 of this table.
    auto *design = reinterpret_cast<void *const *>(SokuLib::ADDR_VTBL_CDESIGN)[4];

    void *texture_trampoline{};
    void *design_trampoline{};
    if (MH_CreateHook(texture, reinterpret_cast<void *>(&trace_texture), &texture_trampoline) != MH_OK)
        return false;
    if (MH_CreateHook(design, reinterpret_cast<void *>(&trace_design), &design_trampoline) != MH_OK) {
        MH_RemoveHook(texture);
        return false;
    }
    load_texture = reinterpret_cast<LoadTexture>(texture_trampoline);
    load_design = reinterpret_cast<LoadDesign>(design_trampoline);
    const auto handler = AddVectoredExceptionHandler(1, trace_fault);
    const bool enabled = handler && MH_QueueEnableHook(texture) == MH_OK &&
        MH_QueueEnableHook(design) == MH_OK && MH_ApplyQueued() == MH_OK;
    if (!enabled) {
        if (handler) RemoveVectoredExceptionHandler(handler);
        MH_RemoveHook(design);
        MH_RemoveHook(texture);
    }
    return enabled;
}
}
