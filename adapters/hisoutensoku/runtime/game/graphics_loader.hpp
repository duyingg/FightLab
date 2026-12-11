#pragma once
#include "graphics_dependencies.hpp"
#include <winternl.h>
#include <MinHook.h>
#include <intrin.h>
#include <cstdio>
#include <iterator>

namespace graphics_audit {
struct LoadInfo {
    ULONG reserved;
    const UNICODE_STRING *full_name, *base_name;
    void *address;
    ULONG bytes;
};

enum class LoadEvent { mapped, explicit_refusal, file_refusal, section_refusal };

struct Event {
    wchar_t name[MAX_PATH];
    wchar_t requested[MAX_PATH];
    void *callers[8];
    USHORT caller_count;
    LoadEvent kind;
    volatile LONG available;
};

using Loader = NTSTATUS(NTAPI *)(PWSTR, PULONG, PUNICODE_STRING, PHANDLE);
using OpenFile = NTSTATUS(NTAPI *)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
using CreateFile = NTSTATUS(NTAPI *)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, PLARGE_INTEGER,
    ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
using OpenSection = NTSTATUS(NTAPI *)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
inline Loader load_original;
inline OpenFile open_file_original;
inline CreateFile create_file_original;
inline OpenSection open_section_original;
inline thread_local const UNICODE_STRING *request;
inline Event events[24]{};
inline volatile LONG next_event;
inline volatile LONG saw_mapping;
#ifdef FIGHTLAB_FUSION_BRIDGE
inline volatile LONG lost_mapping_record;
#endif

inline bool excluded(const UNICODE_STRING *path, bool allow_short_name) noexcept {
    if (!path || !path->Buffer) return false;
    const auto count = path->Length / sizeof(wchar_t);
    size_t begin = 0;
    for (size_t i = 0; i < count; ++i)
        if (path->Buffer[i] == L'\\' || path->Buffer[i] == L'/') begin = i + 1;

    const auto length = count - begin;
    if (!length) return false;
    for (const auto library : graphics_libraries) {
        size_t found = 0;
        for (; found < length && library[found]; ++found) {
            auto c = path->Buffer[begin + found];
            if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
            if (c != library[found]) break;
        }
        if (found == length && (!library[found] || (allow_short_name && library[found] == L'.'))) return true;
    }
    return false;
}

inline void copy_name(wchar_t (&destination)[MAX_PATH], const UNICODE_STRING *name) noexcept {
    if (!name || !name->Buffer) return;
    const auto count = name->Length / sizeof(wchar_t);
    for (size_t i = 0; i < count && i < MAX_PATH - 1; ++i) destination[i] = name->Buffer[i];
}

inline Event *create_event(const UNICODE_STRING *name, LoadEvent kind) noexcept {
    const auto index = InterlockedIncrement(&next_event) - 1;
    if (index >= LONG(std::size(events))) return nullptr;
    auto &event = events[index];
    copy_name(event.name, name);
    copy_name(event.requested, request);
    event.kind = kind;
    return &event;
}

inline void CALLBACK observe_mapping(ULONG kind, const LoadInfo *info, void *) noexcept {
    // The Windows loader notifies under its lock. Only retain fixed-size data.
    if (kind != 1 || !info || !excluded(info->base_name, false)) return;
    InterlockedExchange(&saw_mapping, 1);
    if (const auto event = create_event(info->full_name, LoadEvent::mapped)) InterlockedExchange(&event->available, 1);
#ifdef FIGHTLAB_FUSION_BRIDGE
    else InterlockedExchange(&lost_mapping_record,1);
#endif
}

inline void record_refusal(const UNICODE_STRING *name, LoadEvent kind) noexcept {
    if (const auto event = create_event(name, kind)) {
        event->caller_count = CaptureStackBackTrace(1, ULONG(std::size(event->callers)), event->callers, nullptr);
        InterlockedExchange(&event->available, 1);
    }
}

inline NTSTATUS NTAPI filter_load(PWSTR directories, PULONG flags, PUNICODE_STRING name, PHANDLE module) noexcept {
    if (excluded(name, true)) {
        record_refusal(name, LoadEvent::explicit_refusal);
        return static_cast<NTSTATUS>(0xc0000135u); // STATUS_DLL_NOT_FOUND
    }

    const auto previous = request;
    request = name;
    NTSTATUS status;
    __try {
        status = load_original(directories, flags, name, module);
    } __finally {
        request = previous;
    }
    return status;
}

inline constexpr auto object_not_found = static_cast<NTSTATUS>(0xc0000034u);

inline bool executable_file_refused(ACCESS_MASK access, const OBJECT_ATTRIBUTES *attributes) noexcept {
    if (!(access & (FILE_EXECUTE | GENERIC_EXECUTE)) || !attributes || !excluded(attributes->ObjectName, false))
        return false;
    record_refusal(attributes->ObjectName, LoadEvent::file_refusal);
    return true;
}

inline NTSTATUS NTAPI filter_open_file(PHANDLE file, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
    PIO_STATUS_BLOCK io, ULONG share, ULONG options) noexcept {
    if (executable_file_refused(access, attributes)) return object_not_found;
    return open_file_original(file, access, attributes, io, share, options);
}

inline NTSTATUS NTAPI filter_create_file(PHANDLE file, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
    PIO_STATUS_BLOCK io, PLARGE_INTEGER size, ULONG file_attributes, ULONG share, ULONG disposition, ULONG options,
    PVOID extra, ULONG extra_bytes) noexcept {
    if (executable_file_refused(access, attributes)) return object_not_found;
    return create_file_original(file, access, attributes, io, size, file_attributes, share, disposition, options,
                                extra, extra_bytes);
}

inline NTSTATUS NTAPI filter_open_section(PHANDLE section, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes) noexcept {
    if ((access & (SECTION_MAP_EXECUTE | GENERIC_EXECUTE)) && attributes && excluded(attributes->ObjectName, false)) {
        record_refusal(attributes->ObjectName, LoadEvent::section_refusal);
        return object_not_found;
    }
    return open_section_original(section, access, attributes);
}

inline bool install() noexcept {
    using Register = NTSTATUS (NTAPI *)(ULONG, decltype(&observe_mapping), void *, void **);
    using Unregister = NTSTATUS (NTAPI *)(void *);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto reg = reinterpret_cast<Register>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    const auto unreg = reinterpret_cast<Unregister>(GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
    if (!reg || !unreg) return false;
    struct Hook {
        const char *name;
        void *filter;
        void *target{};
        void *original{};
    };
    Hook hooks[]{
        {"LdrLoadDll", reinterpret_cast<void *>(&filter_load)},
        {"NtOpenFile", reinterpret_cast<void *>(&filter_open_file)},
        {"NtCreateFile", reinterpret_cast<void *>(&filter_create_file)},
        {"NtOpenSection", reinterpret_cast<void *>(&filter_open_section)}
    };
    size_t created = 0;
    while (created < std::size(hooks)) {
        auto &hook = hooks[created];
        hook.target = reinterpret_cast<void *>(GetProcAddress(ntdll, hook.name));
        if (!hook.target || MH_CreateHook(hook.target, hook.filter, &hook.original) != MH_OK) break;
        ++created;
    }
    if (created != std::size(hooks)) {
        while (created) MH_RemoveHook(hooks[--created].target);
        return false;
    }
    load_original = reinterpret_cast<Loader>(hooks[0].original);
    open_file_original = reinterpret_cast<OpenFile>(hooks[1].original);
    create_file_original = reinterpret_cast<CreateFile>(hooks[2].original);
    open_section_original = reinterpret_cast<OpenSection>(hooks[3].original);
    void *cookie{};
    const bool registered = reg(0, observe_mapping, nullptr, &cookie) >= 0;
    bool queued = registered;
    for (auto &hook : hooks)
        if (queued && MH_QueueEnableHook(hook.target) != MH_OK) queued = false;
    if (queued && MH_ApplyQueued() == MH_OK) return true;
    if (registered) unreg(cookie);
    while (created) MH_RemoveHook(hooks[--created].target);
    return false;
}

using AuditSink = void (*)(const char *);

inline void print_path(FILE *trace, const char *kind, const wchar_t *path, AuditSink sink = nullptr) noexcept {
    char utf8[MAX_PATH * 4]{};
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
    if (trace) std::fprintf(trace, "graphics_audit,%s,%s\n", kind, utf8);
    else if (sink) {
        char line[sizeof(utf8) + 64]{};
        std::snprintf(line, sizeof(line), "graphics_audit,%s,%s", kind, utf8);
        sink(line);
    }
}

inline void print_module(FILE *trace, const char *kind, HMODULE module, const wchar_t *fallback, AuditSink sink = nullptr) noexcept {
    wchar_t path[MAX_PATH]{};
    const auto length = GetModuleFileNameW(module, path, MAX_PATH);
    print_path(trace, kind, length && length < MAX_PATH ? path : fallback, sink);
}

inline bool verify(FILE *trace, AuditSink sink = nullptr) noexcept {
#ifdef FIGHTLAB_FUSION_BRIDGE
    bool clean=!ReadAcquire(&lost_mapping_record);
#else
    bool clean = !InterlockedCompareExchange(&saw_mapping, 1, 1);
#endif
    for (const auto library : graphics_libraries) {
        if (const auto module = GetModuleHandleW(library)) {
            if (trace || sink) print_module(trace, "mapped", module, library, sink);
#ifdef FIGHTLAB_FUSION_BRIDGE
            if (system_graphics_component(module)) continue;
#endif
            clean = false;
        }
    }
    for (auto &event : events) {
        if (!InterlockedCompareExchange(&event.available, 1, 1)) continue;
#ifdef FIGHTLAB_FUSION_BRIDGE
        if (event.kind==LoadEvent::mapped && !system_graphics_component(event.name)) clean=false;
#endif
        if (!trace && !sink) continue;
        constexpr const char *labels[]{"loaded", "load_refused", "image_file_refused", "image_section_refused"};
        print_path(trace, labels[static_cast<unsigned>(event.kind)], event.name, sink);
        if (event.requested[0]) print_path(trace, "parent_request", event.requested, sink);
        HMODULE last{};
        for (USHORT frame = 0; frame < event.caller_count; ++frame) {
            HMODULE caller{};
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(event.callers[frame]), &caller) && caller != last) {
                print_module(trace, "request_stack", caller, L"unknown", sink);
                last = caller;
            }
        }
    }
    if (trace) std::fflush(trace);
    return clean;
}
}
