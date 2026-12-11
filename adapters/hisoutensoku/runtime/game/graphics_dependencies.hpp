#pragma once
#include <windows.h>
#include <cwchar>

inline constexpr const wchar_t *graphics_libraries[]{
    L"d3d8.dll", L"d3d9.dll", L"d3d9on12.dll", L"d3dref9.dll", L"d3dx9_33.dll",
    L"d3d10.dll", L"d3d10core.dll", L"d3d10_1.dll", L"d3d11.dll", L"d3d12.dll", L"dxgi.dll",
    L"d3dcompiler_33.dll", L"d3dcompiler_43.dll", L"d3dcompiler_47.dll",
#ifdef FIGHTLAB_OFFLINE_IMPORTS
    L"ws2_32.dll", L"mswsock.dll", L"winmm.dll", L"winmmbase.dll", L"dsound.dll",
#endif
};

#ifdef FIGHTLAB_FUSION_BRIDGE
// DirectInput and Windows composition can bring these system components into
// the private process while the game still uses the verified CPU D3D9 device.
inline bool system_graphics_component(const wchar_t *path) noexcept {
    const auto *filename=std::wcsrchr(path,L'\\');
    if (!filename || (_wcsicmp(filename+1,L"d3d11.dll") && _wcsicmp(filename+1,L"dxgi.dll"))) return false;
    const auto length=size_t(filename-path);
    wchar_t system[MAX_PATH]{},wow64[MAX_PATH]{};
    const auto local=GetSystemDirectoryW(system,MAX_PATH),alternate=GetSystemWow64DirectoryW(wow64,MAX_PATH);
    return (local && local<MAX_PATH && local==length && !_wcsnicmp(system,path,length)) ||
           (alternate && alternate<MAX_PATH && alternate==length && !_wcsnicmp(wow64,path,length));
}
inline bool system_graphics_component(HMODULE module) noexcept {
    wchar_t path[MAX_PATH]{};
    const auto n=GetModuleFileNameW(module,path,MAX_PATH);
    return n && n<MAX_PATH && system_graphics_component(path);
}
#endif
inline bool graphics_libraries_absent() noexcept {
    for (const auto library : graphics_libraries) {
        if (const auto module=GetModuleHandleW(library)) {
#ifdef FIGHTLAB_FUSION_BRIDGE
            if (system_graphics_component(module)) continue;
#endif
            return false;
        }
    }
    return true;
}
