#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <cstdio>

int main() {
    const auto desktop = OpenInputDesktop(0, FALSE, 0xff);
    if (!desktop || !SetThreadDesktop(desktop)) { std::printf("Desktop error=%lu\n", GetLastError()); return 3; }
    const auto module = LoadLibraryExW(L"d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Factory = IDirect3D9 *(WINAPI *)(UINT);
    const auto factory = module ? reinterpret_cast<Factory>(GetProcAddress(module, "Direct3DCreate9")) : nullptr;
    if (!factory) return 1;
    auto* runtime = factory(D3D_SDK_VERSION);
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!runtime || !window || IsWindowVisible(window)) return 2;
    D3DDISPLAYMODE display{}; auto display_status = runtime->GetAdapterDisplayMode(0, &display);
    std::printf("adapters=%u display=%08lx %u,%u,%d\n", runtime->GetAdapterCount(), static_cast<unsigned long>(display_status), display.Width, display.Height, int(display.Format));
    const D3DDEVTYPE types[] = {D3DDEVTYPE_HAL, D3DDEVTYPE_REF, D3DDEVTYPE_NULLREF};
    for (auto type : types) {
        D3DPRESENT_PARAMETERS pp{};
        pp.BackBufferWidth = 640; pp.BackBufferHeight = 480; pp.Windowed = TRUE;
        pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = window;
        pp.BackBufferCount = 1; pp.BackBufferFormat = display.Format; pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        DWORD flags = type == D3DDEVTYPE_HAL ? D3DCREATE_HARDWARE_VERTEXPROCESSING : D3DCREATE_SOFTWARE_VERTEXPROCESSING;
        flags |= D3DCREATE_MULTITHREADED | D3DCREATE_NOWINDOWCHANGES | D3DCREATE_FPU_PRESERVE;
        IDirect3DDevice9 *device{};
        auto status = runtime->CreateDevice(D3DADAPTER_DEFAULT, type, window, flags, &pp, &device);
        std::printf("requested=%d hresult=%08lx", int(type), static_cast<unsigned long>(status));
        if (device) {
            D3DDEVICE_CREATION_PARAMETERS actual{};
            auto got = device->GetCreationParameters(&actual);
            std::printf(" get=%08lx actual=%d", static_cast<unsigned long>(got), int(actual.DeviceType));
            for (auto pool : {D3DPOOL_MANAGED, D3DPOOL_DEFAULT, D3DPOOL_SYSTEMMEM}) {
                IDirect3DTexture9 *texture{};
                auto created = device->CreateTexture(256, 256, 1, 0, D3DFMT_A8R8G8B8, pool, &texture, nullptr);
                std::printf(" pool%d=%08lx", int(pool), static_cast<unsigned long>(created));
                if (texture) texture->Release();
            }
            device->Release();
        }
        std::puts("");
    }
    runtime->Release(); DestroyWindow(window); FreeLibrary(module);
}

