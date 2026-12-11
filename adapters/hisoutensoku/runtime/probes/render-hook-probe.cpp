#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <MinHook.h>
namespace headless_arena { unsigned presents = 0; }
namespace calibration { FILE* trace = stdout; }
#include "../game/software_render.hpp"
int main() {
    wchar_t path[MAX_PATH]{};
    if (!GetSystemDirectoryW(path, MAX_PATH) || wcscat_s(path, L"\\d3d9.dll")) return 1;
    const auto system_d3d9 = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!system_d3d9 || MH_Initialize() != MH_OK || !calibration_render::install(system_d3d9)) return 2;
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 3;
    auto* runtime = calibration_render::factory(D3D_SDK_VERSION);
    if (!runtime) return 4;
    D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = 640; pp.BackBufferHeight = 480; pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = window;
    pp.BackBufferFormat = D3DFMT_UNKNOWN; pp.BackBufferCount = 1;
    IDirect3DDevice9* device{};
    if (FAILED(runtime->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device)) || !device) return 5;
    D3DDEVICE_CREATION_PARAMETERS check{};
    if (FAILED(device->GetCreationParameters(&check)) || check.DeviceType != D3DDEVTYPE_NULLREF) return 6;
    if (FAILED(device->Present(nullptr, nullptr, nullptr, nullptr)) || headless_arena::presents != 1) return 7;
    std::printf("actual=%d discarded_presents=%u\\n", int(check.DeviceType), headless_arena::presents);
    device->Release(); runtime->Release(); DestroyWindow(window);
    return 0;
}
