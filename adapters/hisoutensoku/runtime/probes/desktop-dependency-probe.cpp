#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imm.h>
#include <objbase.h>
#include <mmsystem.h>
#include <initguid.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <cstdio>
#include <initializer_list>
#include "../game/graphics_dependencies.hpp"

static void checkpoint(const char *phase) {
    std::printf("%s", phase);
    for (auto library : graphics_libraries) {
        if (auto module = GetModuleHandleW(library)) {
            wchar_t path[MAX_PATH]{};
            GetModuleFileNameW(module, path, MAX_PATH);
            std::printf(" [%ls]", path);
        }
    }
    std::puts("");
}

static BOOL CALLBACK count_device(const DIDEVICEINSTANCEA *, void *count) {
    ++*static_cast<unsigned *>(count);
    return DIENUM_CONTINUE;
}

static DWORD WINAPI private_desktop(void *value) {
    if (!SetThreadDesktop(static_cast<HDESK>(value))) return 1;
    checkpoint("desktop_bound");
    CoInitialize(nullptr);
    checkpoint("ole_initialized");
    timeBeginPeriod(1);
    checkpoint("timer_initialized");
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        0, 0, 640, 480, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 2;
    checkpoint("window_visible_on_private_desktop");
    auto imc = ImmGetContext(window);
    if (imc) ImmReleaseContext(window, imc);
    checkpoint("ime_context_queried");
    auto dc = GetDC(window);
    auto bitmap = CreateCompatibleBitmap(dc, 640, 480);
    DeleteObject(bitmap);
    const auto font = CreateFontA(17, 0, 0, 0, FW_NORMAL, 0, 0, 0, SHIFTJIS_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, "MS Gothic");
    const auto old_font = SelectObject(dc, font);
    TEXTMETRICA metrics{};
    GetTextMetricsA(dc, &metrics);
    GLYPHMETRICS glyph{};
    MAT2 transform{};
    transform.eM11.value = transform.eM22.value = 1;
    GetGlyphOutlineA(dc, 0x82a0, GGO_METRICS, &glyph, 0, nullptr, &transform);
    checkpoint("gdi_font_metrics");
    SelectObject(dc, old_font);
    DeleteObject(font);
    ReleaseDC(window, dc);
    checkpoint("gdi_backing_created");

    IDirectInput8A *input = nullptr;
    const auto created = CoCreateInstance(CLSID_DirectInput8, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_IDirectInput8A, reinterpret_cast<void **>(&input));
    std::printf("directinput_create=0x%08lx ", static_cast<unsigned long>(created));
    checkpoint("directinput_created");
    if (SUCCEEDED(created)) {
        const auto initialized = input->Initialize(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION);
        std::printf("directinput_initialize=0x%08lx ", static_cast<unsigned long>(initialized));
        checkpoint("directinput_initialized");
        unsigned devices = 0;
        input->EnumDevices(DI8DEVCLASS_ALL, count_device, &devices, DIEDFL_ATTACHEDONLY);
        std::printf("attached_device_count=%u ", devices);
        checkpoint("directinput_devices_enumerated");
        IDirectInputDevice8A *keyboard{};
        if (SUCCEEDED(input->CreateDevice(GUID_SysKeyboard, &keyboard, nullptr))) {
            keyboard->SetCooperativeLevel(window, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
            checkpoint("directinput_keyboard_created");
            keyboard->Release();
        }
        input->Release();
    }
    MSG msg{};
    for (unsigned i = 0; i < 50 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++i) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    checkpoint("messages_dispatched");
    DestroyWindow(window);
    timeEndPeriod(1);
    CoUninitialize();
    return 0;
}

int main() {
    checkpoint("process_started");
    for (auto name : {L"GDI32.dll", L"WINMM.dll", L"IMM32.dll", L"ole32.dll", L"WS2_32.dll", L"imagehlp.dll"}) {
        if (!LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) return 3;
        std::printf("loaded=%ls ", name);
        checkpoint("dependency_check");
    }
    wchar_t name[80]{};
    swprintf_s(name, L"FightLabDependencyProbe-%lu", GetCurrentProcessId());
    const auto desktop = CreateDesktopW(name, nullptr, nullptr, 0, 0x1ff, nullptr);
    if (!desktop) return 4;
    const auto thread = CreateThread(nullptr, 0, private_desktop, desktop, 0, nullptr);
    if (!thread) return 5;
    WaitForSingleObject(thread, INFINITE);
    DWORD result{};
    GetExitCodeThread(thread, &result);
    CloseHandle(thread);
    CloseDesktop(desktop);
    return result;
}
