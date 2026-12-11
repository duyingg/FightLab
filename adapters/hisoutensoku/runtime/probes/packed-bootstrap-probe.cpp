#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

int wmain(int argc, wchar_t **argv) {
    if (argc != 2 || !SetEnvironmentVariableA("SOKU_ENGINE_TOKEN", "0123456789abcdef0123456789abcdef")) return 1;
    const auto bootstrap = LoadLibraryW(argv[1]);
    if (!bootstrap) return 2;
    const auto named_mutex = reinterpret_cast<decltype(&CreateMutexA)>(GetProcAddress(bootstrap, "CreateMutexA"));
    const auto wait = reinterpret_cast<decltype(&WaitForSingleObject)>(GetProcAddress(bootstrap, "WaitForSingleObject"));
    if (!named_mutex || !wait || !GetProcAddress(bootstrap, "Sleep")) return 3;
    const auto mutex = named_mutex(nullptr, FALSE, reinterpret_cast<LPCSTR>(0x00861ba4));
    const auto scoped = OpenMutexA(SYNCHRONIZE, FALSE, "Local\\SokuHeadless-0123456789abcdef0123456789abcdef");
    const auto event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!mutex || !scoped || !event || wait(event, 1) != WAIT_TIMEOUT || !SetEvent(event) ||
        wait(event, 1) != WAIT_OBJECT_0) return 4;
    CloseHandle(event);
    CloseHandle(scoped);
    CloseHandle(mutex);
    FreeLibrary(bootstrap);
    std::puts("bootstrap_init=ok game_memory_access_during_attach=not_required private_mutex=ok short_wait=ok");
    return 0;
}
