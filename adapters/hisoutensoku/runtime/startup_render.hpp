#pragma once

// This file is included by the private bridge after its battle render callback.
// The stock scene update and asset loading paths continue to run.
bool installStartupRenderTrim() {
    static native_hooks::PointerHook logo(
        reinterpret_cast<uintptr_t>(&VTable_Logo.onRender), reinterpret_cast<void *>(&onRender));
    static native_hooks::PointerHook loading(
        reinterpret_cast<uintptr_t>(&VTable_Loading.onRender), reinterpret_cast<void *>(&onRender));
#ifdef FIGHTLAB_DIRECT_START
    return native_hooks::install_all({&logo, &loading});
#else
    static native_hooks::PointerHook titleDrawing(
        reinterpret_cast<uintptr_t>(&VTable_Title.onRender), reinterpret_cast<void *>(&onRender));
    return native_hooks::install_all({&logo, &titleDrawing, &loading});
#endif
}
