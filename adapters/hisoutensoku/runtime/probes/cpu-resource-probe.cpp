#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3dx9.h>
#include <cstdio>
#include "../game/graphics_dependencies.hpp"

IDirect3D9 *make_cpu_graphics_contract(UINT version) noexcept;
extern "C" HRESULT WINAPI CreateTrainingTexture(IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT,
    D3DPOOL, IDirect3DTexture9 **) noexcept;
extern "C" HRESULT WINAPI CreateTrainingEffect(IDirect3DDevice9 *, const void *, UINT, const D3DXMACRO *,
    ID3DXInclude *, DWORD, ID3DXEffectPool *, ID3DXEffect **, ID3DXBuffer **) noexcept;

int main() {
    auto *factory = make_cpu_graphics_contract(D3D_SDK_VERSION);
    if (!factory || !graphics_libraries_absent()) return 1;
    D3DDISPLAYMODE mode{};
    if (FAILED(factory->GetAdapterDisplayMode(0, &mode)) || mode.Width != 640 || mode.Height != 480) return 2;
    IDirect3DDevice9 *device{};
    D3DPRESENT_PARAMETERS window{};
    window.Windowed = TRUE;
    if (FAILED(factory->CreateDevice(0, D3DDEVTYPE_HAL, nullptr, 0, &window, &device)) || !device) return 3;
    IDirect3DSwapChain9 *swap{};
    if (FAILED(device->GetSwapChain(0, &swap)) || !swap) return 4;
    D3DPRESENT_PARAMETERS current{};
    if (FAILED(swap->GetPresentParameters(&current)) || current.BackBufferWidth != 640) return 5;
    swap->Release();

    IDirect3DTexture9 *texture{};
    if (FAILED(CreateTrainingTexture(device, 13, 5, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture)) || !texture) return 6;
    D3DSURFACE_DESC desc{};
    if (FAILED(texture->GetLevelDesc(0, &desc)) || desc.Width != 13 || desc.Height != 5) return 7;
    D3DLOCKED_RECT locked{};
    if (FAILED(texture->LockRect(0, &locked, nullptr, 0)) || !locked.pBits || locked.Pitch < 52) return 8;
    auto *bytes = static_cast<unsigned char *>(locked.pBits);
    bytes[4 * locked.Pitch + 51] = 17;
    if (FAILED(texture->UnlockRect(0))) return 9;
    texture->Release();

    ID3DXEffect *effect{};
    if (FAILED(CreateTrainingEffect(device, nullptr, 0, nullptr, nullptr, 0, nullptr, &effect, nullptr)) || !effect) return 10;
    UINT passes{};
    if (!effect->GetTechniqueByName("probe") || FAILED(effect->Begin(&passes, 0)) || passes != 1 ||
        FAILED(effect->BeginPass(0)) || FAILED(effect->EndPass()) || FAILED(effect->End())) return 11;
    effect->Release();
    if (FAILED(device->Present(nullptr, nullptr, nullptr, nullptr)) || device->Release() != 0 ||
        factory->Release() != 0 || !graphics_libraries_absent()) return 12;
    std::puts("factory=ok device=ok swapchain=ok texture_shape=13x5 lock_unlock=ok effect=ok graphics_modules=absent");
}
