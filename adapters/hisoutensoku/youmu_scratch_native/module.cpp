#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <MinHook.h>
#include "controller.hpp"

namespace {
using namespace scratch;
using Update = void (__thiscall*)(void*);
constexpr uintptr_t updateAddress = 0x0040A370;
constexpr std::array<BYTE,16> gameHash{0xdf,0x35,0xd1,0xfb,0xc7,0xb5,0x83,0x31,0x7a,0xda,0xbe,0x8c,0xd9,0xf5,0x3b,0x2e};
constexpr std::array<BYTE,9> updatePrefix{0x53,0x56,0x8b,0xf1,0x33,0xdb,0x38,0x5e,0x64};
static_assert(sizeof(void*)==4);
Model model;
Playback playback;
std::mt19937 rng;
Update stock{};
bool installed{};
SRWLOCK installLock = SRWLOCK_INIT;

// Retail 1.10a local match and logical keymap ABI, shared with the trace recorder.
template<class T> T field(uintptr_t at) {
    T value;
    std::memcpy(&value,reinterpret_cast<const void*>(at),sizeof(T));
    return value;
}
Scene scene() {
    return {field<int>(0x008A0044),field<int>(0x008A0040),field<BYTE>(0x00898690),
            field<BYTE>(0x00898688),field<unsigned>(0x0089A88C)};
}
Actor fighter(uintptr_t p) {
    return {field<float>(p+0xec),field<float>(p+0xf0),field<int8_t>(p+0x104),
            field<int16_t>(p+0x184),field<int16_t>(p+0x49e),field<unsigned>(p+0x144),
            field<int>(p+0x34c),field<uint16_t>(p+0x13c)};
}
uintptr_t keymap(uintptr_t p) {
    const auto input = field<uintptr_t>(p+0x750);
    return input ? field<uintptr_t>(input) : 0;
}
bool apply(uintptr_t channel) {
    if (!scene().local()) return false;
    const auto battle = field<uintptr_t>(0x008985e4);
    if (!battle || field<int>(battle+0x88)!=2) return false;
    const auto left=field<uintptr_t>(battle+0xc), right=field<uintptr_t>(battle+0x10);
    if (!left || !right || left==right) return false;
    Seats seats{left,right,keymap(left),keymap(right),2,field<int>(right+0x34c)};
    if (!seats.eligible()) return false;
    if (!seats.owns(channel)) return true;
    const auto self=fighter(right), opponent=fighter(left);
    if (!playback.step(model,rng,self,opponent,battle,channel,field<unsigned>(battle+4),
                       field<BYTE>(battle+0x904)) || !scene().local()) return false;
    const uint16_t output = (field<uint16_t>(channel+0x62) & ~0x03ffu) | playback.last;
    std::memcpy(reinterpret_cast<void*>(channel+0x38),playback.counters.data(),sizeof(playback.counters));
    std::memcpy(reinterpret_cast<void*>(channel+0x62),&output,sizeof(output));
    return true;
}
void __fastcall update(void* channel, void*) {
    stock(channel);
    bool applied=false;
    __try { applied=apply(reinterpret_cast<uintptr_t>(channel)); }
    __except(EXCEPTION_EXECUTE_HANDLER) { applied=false; }
    if (!applied) playback={};
}
}
extern "C" __declspec(dllexport) bool CheckVersion(const BYTE* hash) {
    return hash && !std::memcmp(hash,gameHash.data(),gameHash.size());
}
extern "C" __declspec(dllexport) bool Initialize(HMODULE self, HMODULE) {
    AcquireSRWLockExclusive(&installLock);
    struct Unlock { ~Unlock() { ReleaseSRWLockExclusive(&installLock); } } lock;
    if (installed) return true;
    if (!self || reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))!=0x400000) return false;
    try {
        wchar_t buf[32768]{};
        const DWORD size=GetModuleFileNameW(self,buf,DWORD(std::size(buf)));
        if (!size || size>=std::size(buf) || !model.load(std::filesystem::path(buf).parent_path()/L"youmu-scratch.bin")) return false;
        SIZE_T count=0;
        std::array<BYTE,9> bytes{};
        auto target=reinterpret_cast<void*>(updateAddress);
        if (!ReadProcessMemory(GetCurrentProcess(),target,bytes.data(),bytes.size(),&count) ||
            count!=bytes.size() || bytes!=updatePrefix) return false;
        HMODULE pinned{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(&Initialize),&pinned)) return false;
        const auto status=MH_Initialize();
        if (status!=MH_OK && status!=MH_ERROR_ALREADY_INITIALIZED) return false;
        void* previous{};
        if (MH_CreateHook(target,reinterpret_cast<void*>(&update),&previous)!=MH_OK) return false;
        stock=reinterpret_cast<Update>(previous);
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        rng.seed(now.LowPart ^ GetCurrentProcessId());
        if (MH_EnableHook(target)!=MH_OK) {
            MH_RemoveHook(target);
            stock=nullptr;
            return false;
        }
        installed=true;
        // Retain a signaled process-local readiness marker until game exit.
        // The private smoke runner opens it to distinguish load from binding.
        wchar_t marker[96]{};
        swprintf_s(marker,L"Local\\FightLab.YoumuScratch.Ready.%lu",GetCurrentProcessId());
        static HANDLE ready=CreateEventW(nullptr,TRUE,TRUE,marker);
        if (ready) SetEvent(ready);
        return true;
    } catch (...) { return false; }
}
