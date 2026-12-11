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
    if (FAILED(device->GetCreationParameters(&check)) || check.DeviceType != D3DDEVTYPE_REF) return 6;
    if (FAILED(device->Present(nullptr, nullptr, nullptr, nullptr)) || headless_arena::presents != 1) return 7;
    std::printf("actual=%d discarded_presents=%u\n", int(check.DeviceType), headless_arena::presents);
    std::fflush(stdout);
    if (FAILED(device->Clear(0, nullptr, 0xffffffff, 0, 0, 0)) ||
        FAILED(device->DrawPrimitive(D3DPT_TRIANGLELIST, 0, 1)) ||
        FAILED(device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1)) ||
        FAILED(device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, nullptr, 0)) ||
        FAILED(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 3, 1, nullptr, D3DFMT_INDEX16, nullptr, 0)) ||
        FAILED(device->DrawRectPatch(0, nullptr, nullptr)) || FAILED(device->DrawTriPatch(0, nullptr, nullptr))) return 8;
    IDirect3DTexture9 *texture{};
    if (FAILED(device->CreateTexture(8, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr)) || !texture) return 9;
    D3DSURFACE_DESC shape{};
    if (FAILED(texture->GetLevelDesc(0, &shape)) || shape.Width != 8 || shape.Height != 4) return 10;
    texture->Release();
    std::puts("clear_and_draw_calls_discarded=7 resource_query_preserved=1");
    std::fflush(stdout);
    device->Release(); runtime->Release(); DestroyWindow(window);
    return 0;
}



