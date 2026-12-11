#pragma once
#include <filesystem>
inline uint32_t (__cdecl *releaseDecisionCount)() = nullptr;
inline uint32_t (__cdecl *releaseRequestedButtons)() = nullptr;
inline bool (__cdecl *releaseFramePolicyInput)() = nullptr;
// Independent 60 Hz oracle for the 200 ms press / immediate release contract.
inline std::array<uint16_t,12> requestedHistory{};
inline unsigned requestedIndex{}, checkedButtonMasks{};
inline uint16_t expectedPlayerButtons() {
    const auto requested = static_cast<uint16_t>(releaseRequestedButtons());
    ++checkedButtonMasks;
    if (releaseFramePolicyInput && releaseFramePolicyInput()) return requested;
    requestedHistory[requestedIndex] = requested;
    requestedIndex=(requestedIndex+1)%requestedHistory.size();
    uint16_t held=1023;
    for(auto mask:requestedHistory)held &= mask;
    return held;
}
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
inline void (__cdecl *releaseSelectionTrace)(uint32_t*, uint32_t*, double*) = nullptr;
inline bool (__cdecl *releaseCognitionTrace)(uint32_t*,uint32_t*,uint32_t*) = nullptr;
inline bool cognitionProbe=false;
inline bool pendingCognitionResult=false;
inline uint16_t cognitionReceipt[2]{};
#endif

// Built into the private validation host only. Load the fixed, colocated game
// module through the same two exported entry points used by the stock mod loader.
inline bool loadReleaseProbe(HMODULE self, HMODULE host) {
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(self, path, DWORD(std::size(path)));
    if (!length || length >= std::size(path)) return false;
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
    constexpr auto filename = L"FightLabCompetitive.dll";
#else
    constexpr auto filename = L"FightLabGRU.dll";
#endif
    const auto plugin = std::filesystem::path(path).parent_path() / filename;
    const auto dll = LoadLibraryExW(plugin.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return false;
    const auto check = reinterpret_cast<bool(__cdecl *)(const BYTE *)>(GetProcAddress(dll, "CheckVersion"));
    const auto start = reinterpret_cast<bool(__cdecl *)(HMODULE, HMODULE)>(GetProcAddress(dll, "Initialize"));
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
    releaseSelectionTrace = reinterpret_cast<decltype(releaseSelectionTrace)>(GetProcAddress(dll, "FightLabSelectionTrace"));
    if (!releaseSelectionTrace) return false;
    releaseCognitionTrace=reinterpret_cast<decltype(releaseCognitionTrace)>(GetProcAddress(dll,"FightLabBattleCognitionV1"));
#endif
    releaseDecisionCount = reinterpret_cast<uint32_t(__cdecl *)()>(GetProcAddress(dll, "FightLabP2DecisionCount"));
    releaseRequestedButtons = reinterpret_cast<decltype(releaseRequestedButtons)>(GetProcAddress(dll, "FightLabRequestedButtonsV1"));
    releaseFramePolicyInput = reinterpret_cast<decltype(releaseFramePolicyInput)>(GetProcAddress(dll, "FightLabFramePolicyInputV2"));
    constexpr BYTE version[]{0xdf,0x35,0xd1,0xfb,0xc7,0xb5,0x83,0x31,0x7a,0xda,0xbe,0x8c,0xd9,0xf5,0x3b,0x2e};
    return check && start && releaseDecisionCount && check(version) && start(dll, host);
}
