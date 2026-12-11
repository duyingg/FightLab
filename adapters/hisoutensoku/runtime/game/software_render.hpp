#pragma once
#include <d3d9.h>

namespace calibration_render {
using Factory = IDirect3D9 *(WINAPI *)(UINT);
using CreateDevice = HRESULT(WINAPI *)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD,
                                       D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
Factory factory{};
CreateDevice create_device{};

HRESULT WINAPI discard_present(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *) noexcept {
    ++headless_arena::presents;
    return D3D_OK;
}

template<typename... Args>
HRESULT WINAPI discard_raster(IDirect3DDevice9 *, Args...) noexcept { return D3D_OK; }

bool block_rasterization(IDirect3DDevice9 *device) {
    // These slots and stdcall signatures are from the SDK IDirect3DDevice9 declaration.
    struct Entry { unsigned slot, arguments; void *replace; };
    const Entry functions[]{
        {17, 5, reinterpret_cast<void *>(&discard_present)},
        {43, 7, reinterpret_cast<void *>(&discard_raster<DWORD, const D3DRECT *, DWORD, D3DCOLOR, float, DWORD>)},
        {81, 4, reinterpret_cast<void *>(&discard_raster<D3DPRIMITIVETYPE, UINT, UINT>)},
        {82, 7, reinterpret_cast<void *>(&discard_raster<D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT>)},
        {83, 5, reinterpret_cast<void *>(&discard_raster<D3DPRIMITIVETYPE, UINT, const void *, UINT>)},
        {84, 9, reinterpret_cast<void *>(&discard_raster<D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *,
            D3DFORMAT, const void *, UINT>)},
        {115, 4, reinterpret_cast<void *>(&discard_raster<UINT, const float *, const D3DRECTPATCH_INFO *>)},
        {116, 4, reinterpret_cast<void *>(&discard_raster<UINT, const float *, const D3DTRIPATCH_INFO *>)}
    };
    const auto *dispatch = *reinterpret_cast<void ***>(device);
    struct Hook { void *target; unsigned arguments; };
    Hook installed[sizeof(functions) / sizeof(functions[0])]{};
    unsigned count = 0;
    const auto rollback = [&] {
        while (count) MH_RemoveHook(installed[--count].target);
        return false;
    };
    for (const auto &function : functions) {
        void *const target = dispatch[function.slot];
        unsigned known = 0;
        while (known < count && installed[known].target != target) ++known;
        if (known < count) {
            if (installed[known].arguments != function.arguments) return rollback();
            continue;
        }
        if (MH_CreateHook(target, function.replace, nullptr) != MH_OK) return rollback();
        installed[count++] = {target, function.arguments};
        if (MH_QueueEnableHook(target) != MH_OK) return rollback();
    }
    return MH_ApplyQueued() == MH_OK || rollback();
}

struct Startup {
    HANDLE ready;
    D3DPRESENT_PARAMETERS parameters;
    HRESULT result{E_FAIL};
    IDirect3DDevice9 *device{};
    const char *stage{"open_desktop"};
    unsigned device_type{};
};

DWORD WINAPI device_thread(void *context) {
    auto &startup = *static_cast<Startup *>(context);
    const auto desktop = OpenInputDesktop(0, FALSE, 0xff);
    HWND window = nullptr;
    IDirect3D9 *runtime = nullptr;
    if (desktop && SetThreadDesktop(desktop)) {
        startup.stage = "create_window";
        auto &pp = startup.parameters;
        window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0,
            static_cast<int>(pp.BackBufferWidth ? pp.BackBufferWidth : 640),
            static_cast<int>(pp.BackBufferHeight ? pp.BackBufferHeight : 480),
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (window) runtime = factory(D3D_SDK_VERSION);
        if (window) startup.stage = "identify_display_mode";
        D3DDISPLAYMODE mode{};
        if (runtime && SUCCEEDED(runtime->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &mode))) {
            pp.hDeviceWindow = window;
            pp.Windowed = TRUE;
            pp.FullScreen_RefreshRateInHz = 0;
            pp.BackBufferFormat = mode.Format;
            pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
            pp.BackBufferCount = pp.BackBufferCount ? pp.BackBufferCount : 1;
            const auto flags = D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED |
                D3DCREATE_NOWINDOWCHANGES | D3DCREATE_FPU_PRESERVE;
            startup.stage = "create_reference_device";
            startup.result = create_device(runtime, D3DADAPTER_DEFAULT, D3DDEVTYPE_REF,
                                            window, flags, &pp, &startup.device);
            if (SUCCEEDED(startup.result) && startup.device) {
                D3DDEVICE_CREATION_PARAMETERS actual{};
                startup.stage = "check_reference_device";
                const auto actual_result = startup.device->GetCreationParameters(&actual);
                startup.device_type = unsigned(actual.DeviceType);
                const bool software = SUCCEEDED(actual_result) && actual.DeviceType == D3DDEVTYPE_REF &&
                    (actual.BehaviorFlags & D3DCREATE_SOFTWARE_VERTEXPROCESSING) != 0 && !IsWindowVisible(window);
                if (software) startup.stage = "disable_rasterization";
                if (!software || !block_rasterization(startup.device)) {
                    startup.device->Release();
                    startup.device = nullptr;
                    startup.result = E_FAIL;
                } else {
                    startup.stage = "render_calls_disabled";
                }
            }
        }
    }
    const bool running = SUCCEEDED(startup.result) && startup.device;
    SetEvent(startup.ready);
    if (running) {
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    }
    if (runtime) runtime->Release();
    if (window) DestroyWindow(window);
    if (desktop) CloseDesktop(desktop);
    return 0;
}

HRESULT WINAPI create_software_device(IDirect3D9 *, UINT, D3DDEVTYPE, HWND focus,
    DWORD, D3DPRESENT_PARAMETERS *parameters, IDirect3DDevice9 **device) {
    if (!parameters || !device) return D3DERR_INVALIDCALL;
    *device = nullptr;
    DWORD owner = 0;
    GetWindowThreadProcessId(focus ? focus : parameters->hDeviceWindow, &owner);
    if (calibration::trace) {
        std::fprintf(calibration::trace, "renderer_request,owner=%lu,windowed=%d,format=%d,depth=%d\n",
            static_cast<unsigned long>(owner), int(parameters->Windowed), int(parameters->BackBufferFormat),
            int(parameters->AutoDepthStencilFormat));
        std::fflush(calibration::trace);
    }
    if (owner && owner != GetCurrentProcessId()) return D3DERR_INVALIDCALL;
    Startup startup{CreateEventW(nullptr, FALSE, FALSE, nullptr), *parameters};
    if (!startup.ready) return E_FAIL;
    const auto thread = CreateThread(nullptr, 0, device_thread, &startup, 0, nullptr);
    if (thread) {
        WaitForSingleObject(startup.ready, INFINITE);
        CloseHandle(thread);
    }
    CloseHandle(startup.ready);
    if (calibration::trace) {
        std::fprintf(calibration::trace, "renderer_reference,%s,0x%08lx,type=%u\n", startup.stage,
            static_cast<unsigned long>(startup.result), startup.device_type);
        std::fflush(calibration::trace);
    }
    if (SUCCEEDED(startup.result) && startup.device) *device = startup.device;
    return *device ? startup.result : E_FAIL;
}

bool install(HMODULE module) {
    // The bootstrap supplies the system DLL loaded by its absolute path.
    // A basename lookup here can return our already loaded proxy d3d9.dll.
    factory = module ? reinterpret_cast<Factory>(GetProcAddress(module, "Direct3DCreate9")) : nullptr;
    auto *runtime = factory ? factory(D3D_SDK_VERSION) : nullptr;
    if (!runtime) return false;
    const auto target = (*reinterpret_cast<void ***>(runtime))[16];
    runtime->Release();
    void *prior = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void *>(&create_software_device), &prior) != MH_OK) return false;
    create_device = reinterpret_cast<CreateDevice>(prior);
    if (MH_EnableHook(target) == MH_OK) return true;
    MH_RemoveHook(target);
    create_device = nullptr;
    return false;
}
}
