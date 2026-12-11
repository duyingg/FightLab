#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi.h>

extern "C" __declspec(dllexport) HRESULT WINAPI graphics_import_fixture(REFIID iid, void **out) {
    return CreateDXGIFactory(iid, out);
}
