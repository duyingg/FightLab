#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../game/graphics_loader.hpp"

int wmain(int argc, wchar_t **argv) {
    if (argc != 2 || MH_Initialize() != MH_OK || !graphics_audit::verify(stdout) || !graphics_audit::install())
        return 1;

    for (auto name : {L"D3D11.DLL", L"dxgi"}) {
        SetLastError(ERROR_SUCCESS);
        if (LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) || GetLastError() != ERROR_MOD_NOT_FOUND)
            return 2;
    }
    const auto version = LoadLibraryExW(L"version.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!version || !graphics_audit::verify(stdout)) return 3;
    FreeLibrary(version);
    std::puts("explicit_d3d_requests=refused regular_library=loaded mapped_graphics=none");

    // Test a DLL's ordinary PE import without calling any graphics export.
    const auto dependency = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto load_error = GetLastError();
    const auto clean = graphics_audit::verify(stdout);
    if (dependency || load_error != ERROR_MOD_NOT_FOUND || !clean) return 4;
    std::puts("transitive_import=refused mapped_graphics=none");

    wchar_t path[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(path, MAX_PATH);
    if (!length || length >= MAX_PATH || wcscat_s(path, L"\\dxgi.dll")) return 5;
    const auto data = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (data == INVALID_HANDLE_VALUE) return 6;
    CloseHandle(data);
    std::puts("nonexecuting_read=allowed");
    return 0;
}
