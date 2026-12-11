// Local VS Player P2 controller for a FightLab 26-feature stock Soku export.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
#include "../soku_competitive/policy.hpp"
#include "../soku_live/projectile_soku.hpp"
#ifdef FIGHTLAB_COMBAT_BRIDGE
#include "../soku_live/combat_soku.hpp"
#endif
#ifdef FIGHTLAB_FUSION_BRIDGE
#include "../soku_live/fusion_soku.hpp"
#ifdef FIGHTLAB_PLAYER_COGNITION
#include "player_cognition.hpp"
#endif
#endif
namespace runtime_policy = competitive;
#else
#include "policy.hpp"
namespace runtime_policy = gru;
#endif
#include "VTables.hpp"
#include "PointerHook.hpp"
#include "../strategy/input_delay.hpp"
#include <MinHook.h>

namespace {
using namespace SokuLib;
using SceneUpdate = int(__thiscall *)(void *);
using KeyUpdate = void(__thiscall *)(KeymapManager *);
constexpr uintptr_t updateKeys = 0x0040a370;
constexpr std::array<unsigned char, 16> gameVersion{0xdf,0x35,0xd1,0xfb,0xc7,0xb5,0x83,0x31,0x7a,0xda,0xbe,0x8c,0xd9,0xf5,0x3b,0x2e};
constexpr std::array<unsigned char, 9> keyUpdateVersion{0x53,0x56,0x8b,0xf1,0x33,0xdb,0x38,0x5e,0x64};
KeyUpdate stockKeys = nullptr;
runtime_policy::Model model;
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
fightlab_projectiles::Tracker projectileTracker;
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
fightlab_combat::Tracker combatTracker;
#endif
#ifdef FIGHTLAB_FUSION_BRIDGE
#ifdef FIGHTLAB_PLAYER_COGNITION
fightlab_fusion::Tracker fusionTracker{fightlab_fusion::Tracker::Seats::both};
using PlayerController=fightlab::hisoutensoku::player::Controller;
PlayerController* cognition=nullptr;
std::uint64_t cognitionTick{},cognitionRound{};
bool sawRound{},p2Delivered{};
std::uint16_t incumbentMask{};
std::optional<std::chrono::steady_clock::time_point> previousUpdate;
#else
fightlab_fusion::Tracker fusionTracker{fightlab_fusion::Tracker::Seats::player_two};
#endif
#endif
BattleManager *match = nullptr;
KeymapManager *nextKeys = nullptr;
uint32_t rng{}, lastTick{};
uint32_t decisionCount{};
uint16_t nextMask{};
uint16_t requestedMask{};
fightlab::strategy::DigitalInputDelay actorButtons(fightlab::hisoutensoku::frame_policy_input_delay);
bool wasActive = false, installed = false;
bool local() {
    return sceneId == SCENE_BATTLE && newSceneId == SCENE_BATTLE && mainMode == BATTLE_MODE_VSPLAYER &&
           subMode == BATTLE_SUBMODE_PLAYING2;
}
void forget() {
    actorButtons.reset();
#ifdef FIGHTLAB_PLAYER_COGNITION
    if (match && cognition) cognition->abort();
    sawRound=false;p2Delivered=false;previousUpdate.reset();
#endif
    nextKeys = nullptr; match = nullptr; wasActive = false;
}
void actorState(float *out, const CharacterManager &actor) {
    const auto &obj = actor.objectBase;
    out[0] = float(actor.characterIndex); out[1] = obj.position.x / 1280.f; out[2] = obj.position.y / 1000.f;
    out[3] = float(obj.action) / 1000.f; out[4] = float(obj.frameCount) / 1000.f;
    out[5] = float(obj.hp) / 10000.f; out[6] = float(actor.currentSpirit) / 1000.f;
    out[7] = float(obj.direction);
}
int __fastcall onBattle(void *scene, void *);
native_hooks::PointerHook battleUpdate(reinterpret_cast<uintptr_t>(&VTable_Battle.onProcess), reinterpret_cast<void *>(&onBattle));
int __fastcall onBattle(void *scene, void *) {
    const int next = battleUpdate.original<SceneUpdate>()(scene);
    if (next != SCENE_BATTLE || !local()) { forget(); return next; }
    auto &battle = getBattleMgr();
    auto &right = battle.rightCharacterManager;
    if (right.characterIndex != model.spec.character) { forget(); return next; }
#ifdef FIGHTLAB_PLAYER_COGNITION
    std::optional<competitive::ActorPrecision> cognitionPrecision;
    if(cognition) cognitionPrecision.emplace();
#endif
    if (battle.matchState == 5) {
#ifdef FIGHTLAB_PLAYER_COGNITION
        if (match==&battle && cognition && sawRound) {
            auto& left=battle.leftCharacterManager;
            auto* keys=right.keyManager?right.keyManager->keymapManager:nullptr;
            auto* human=left.keyManager?left.keyManager->keymapManager:nullptr;
            if (keys && human && keys!=human) {
                try {
                    const auto bases=fightlab_fusion::seat_bases(left,right,human->outKeys.raw,keys->outKeys.raw);
                    cognition->step(++cognitionTick,cognitionRound,bases,nullptr,nullptr,
                        wasActive?std::optional<unsigned>(human->outKeys.raw&1023):std::nullopt,
                        p2Delivered?std::optional<unsigned>(keys->outKeys.raw&1023):std::nullopt,true,0,nextMask);
                } catch (...) {++cognition->failures;}
            }
        }
#endif
        forget();return next;
    }
    if (match != &battle) {
        forget();
        model.reset();
        rng = gameParams.randomSeed ? gameParams.randomSeed : 0x9e3779b9u;
        match = &battle; wasActive = false;
#ifdef FIGHTLAB_PLAYER_COGNITION
        cognitionTick=cognitionRound=0;
        if (cognition) {
            try {cognition->begin();}
            catch (...) {++cognition->failures;cognition->abort();}
        }
#endif
    }
    if (battle.matchState != 2) {
        actorButtons.reset();
#ifdef FIGHTLAB_PLAYER_COGNITION
        if (cognition) {cognition->withdraw();++cognitionTick;}
        previousUpdate.reset();p2Delivered=false;
#endif
        nextKeys = nullptr; wasActive = false; return next;
    }
    if (menuManager.size()) return next;  // keep the queued next-frame command while the game is paused
    auto &left = battle.leftCharacterManager;
    auto *keys = right.keyManager ? right.keyManager->keymapManager : nullptr;
    auto *human = left.keyManager ? left.keyManager->keymapManager : nullptr;
    if (!human || !keys || human == keys || &left == &right) { forget();return next; }
    if (wasActive && battle.frameCount == lastTick) return next;
#ifdef FIGHTLAB_PLAYER_COGNITION
    const auto callbackStart=std::chrono::steady_clock::now();
    if (cognition) {
        cognition->withdraw();
        if (!wasActive && sawRound) ++cognitionRound;
        sawRound=true;
        cognitionTick+=wasActive && battle.frameCount>lastTick ? battle.frameCount-lastTick : 1;
    }
#endif
    const auto legacy_observation=[&] {
        runtime_policy::Observation obs{};
        actorState(obs.data(), right); actorState(obs.data() + 8, left);
        for (unsigned bit = 0; bit < 10; ++bit) obs[16+bit] = float((keys->outKeys.raw >> bit) & 1);
        return obs;
    };
    const auto quantile = runtime_policy::nextRandom(rng);
    bool planned=false;
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
#ifdef FIGHTLAB_FUSION_BRIDGE
    if (model.fusion_aware) {
        if (!wasActive) {
            fusionTracker.reset();
            // The capture bridge starts a new observed round on reentry into
            // active fighting. The SDK round counter can change on another tick.
            model.previous_valid=false;
        }
        const auto bases=fightlab_fusion::seat_bases(left,right,human->outKeys.raw,keys->outKeys.raw);
        fusionTracker.set_variable_objects(model.variable_object_aware);
        const auto &features=fusionTracker.sample(battle,bases);
        model.observe_objects(fusionTracker.object_list(),bases[1].data(),1);
        nextMask = uint16_t(model.step(fusionTracker.raw_observations()[1].base,quantile,features[1],fusionTracker.object_rows(1)));
#ifdef FIGHTLAB_PLAYER_COGNITION
        incumbentMask=nextMask;
        if (cognition) {
            try {
                planned=cognition->step(cognitionTick,cognitionRound,bases,&features,&fusionTracker.object_list(),
                    wasActive?std::optional<unsigned>(human->outKeys.raw&1023):std::nullopt,
                    p2Delivered?std::optional<unsigned>(keys->outKeys.raw&1023):std::nullopt,
                    false,incumbentMask,nextMask,&model);
            } catch (...) {
                ++cognition->failures;cognition->abort();nextMask=incumbentMask;
            }
        }
#endif
    } else
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
    if (model.combat_aware) {
        if (!wasActive) combatTracker.reset();
        nextMask = uint16_t(model.step(legacy_observation(), quantile,
            fightlab_combat::observe(combatTracker, battle.frameCount, right, left)));
    } else
#endif
    if (model.projectile_aware) {
        if (!wasActive) projectileTracker.reset();
#ifdef FIGHTLAB_DENSE_PROJECTILES
        if (model.dense_aware)
            nextMask = uint16_t(model.step(legacy_observation(), quantile,
                fightlab_projectiles::observe_dense(projectileTracker, battle.frameCount, right, left)));
        else
#endif
            nextMask = uint16_t(model.step(legacy_observation(), quantile,
                fightlab_projectiles::observe(projectileTracker, battle.frameCount, right, left)));
    } else
#endif
        nextMask = uint16_t(model.step(legacy_observation(), quantile));
    requestedMask=nextMask;
    if(!planned)nextMask=static_cast<uint16_t>(actorButtons.sample(0,battle.frameCount,nextMask));
#ifdef FIGHTLAB_PLAYER_COGNITION
    else {requestedMask=cognition->requested_input;actorButtons.reset();}
#endif
    ++decisionCount;
    nextKeys = keys; wasActive = true; lastTick = battle.frameCount;
#ifdef FIGHTLAB_PLAYER_COGNITION
    p2Delivered=false;
    if (cognition && previousUpdate) {
        const auto interval=callbackStart-*previousUpdate;
        // No presentation slack is assumed for an unpaced or interrupted callback.
        if(interval>=std::chrono::milliseconds(12) && interval<=std::chrono::milliseconds(21))
            cognition->grant(callbackStart+std::min(interval,std::chrono::steady_clock::duration(std::chrono::milliseconds(15))));
    }
    previousUpdate=callbackStart;
#endif
    return next;
}
void __fastcall onKeys(KeymapManager *channel, void *) {
    if (channel != nextKeys || !local() || menuManager.size()) { stockKeys(channel); return; }
    auto &battle = getBattleMgr();
    if (&battle != match || battle.matchState != 2 || battle.rightCharacterManager.characterIndex != model.spec.character ||
        !battle.rightCharacterManager.keyManager || battle.rightCharacterManager.keyManager->keymapManager != channel ||
        !battle.leftCharacterManager.keyManager || battle.leftCharacterManager.keyManager->keymapManager == channel) {
        stockKeys(channel); return;
    }
    const auto originalInput = channel->inKeys;
    const bool originalSource = channel->readInKeys;
    channel->inKeys.raw = nextMask;
    channel->readInKeys = true;
    stockKeys(channel);  // decode held directions, counters, spells and key edges using the stock code
#ifdef FIGHTLAB_PLAYER_COGNITION
    p2Delivered=true;
#endif
    channel->readInKeys = originalSource;
    channel->inKeys = originalInput;
}
}
extern "C" __declspec(dllexport) bool CheckVersion(const BYTE *hash) {
    return hash && !std::memcmp(hash, gameVersion.data(), gameVersion.size());
}
// Read-only observation for the independent private-desktop validation host.
extern "C" __declspec(dllexport) uint32_t FightLabP2DecisionCount() { return decisionCount; }
extern "C" __declspec(dllexport) uint32_t FightLabRequestedButtonsV1() { return requestedMask; }
extern "C" __declspec(dllexport) bool FightLabFramePolicyInputV2() {
#ifdef FIGHTLAB_PLAYER_COGNITION
    return !cognition;
#else
    return true;
#endif
}
#if defined(FIGHTLAB_COMPETITIVE_ACTOR) && defined(FIGHTLAB_FUSION_BRIDGE)
#ifdef FIGHTLAB_PLAYER_COGNITION
extern "C" __declspec(dllexport) bool FightLabBattleCognitionV1(uint32_t* proposal,uint32_t* physical,uint32_t* counters) {
    if(!cognition) return false;
    *proposal=incumbentMask;*physical=nextMask;
    counters[0]=cognition->decisions;counters[1]=cognition->overrides;counters[2]=cognition->receipts;
    counters[3]=cognition->mismatches;counters[4]=cognition->failures;counters[5]=cognition->completed_matches;
    return true;
}
extern "C" __declspec(dllexport) void AtExit() {
    forget();delete cognition;cognition=nullptr;
}
#endif
extern "C" __declspec(dllexport) uint32_t FightLabFocusSlotsV1() { return fightlab_fusion::focus::width; }
extern "C" __declspec(dllexport) uint32_t FightLabSkillContextV1() { return fightlab_fusion::focus::skill_width; }
extern "C" __declspec(dllexport) uint32_t FightLabFighterStatesV1() { return soku_fighters::width; }
extern "C" __declspec(dllexport) uint32_t FightLabAdapterObjectListV1() { return soku_list::width; }
extern "C" __declspec(dllexport) uint32_t FightLabPolicyObjectRowsV1() { return fightlab_fusion::projectile_stride; }
#endif
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
extern "C" __declspec(dllexport) void FightLabSelectionTrace(uint32_t *mask, uint32_t *word, double *cdf) {
    *mask=nextMask; *word=rng; cdf[0]=model.intervalLow; cdf[1]=model.intervalHigh;
}
#endif
extern "C" __declspec(dllexport) bool Initialize(HMODULE self, HMODULE) {
    if (installed) return true;
    if (!self || GetModuleHandleW(nullptr) != reinterpret_cast<HMODULE>(0x00400000)) return false;
    try {
        wchar_t path[32768]{};
        auto length = GetModuleFileNameW(self, path, DWORD(std::size(path)));
        if (!length || length >= std::size(path) || !model.load(std::filesystem::path(path).parent_path()/L"policy.bin"))
            return false;
#if defined(FIGHTLAB_COMPETITIVE_ACTOR) && !defined(FIGHTLAB_FUSION_BRIDGE)
        if (model.fusion_aware) return false;
#endif
#ifdef FIGHTLAB_PLAYER_COGNITION
        std::unique_ptr<PlayerController> ready;
        if(model.skill_context && model.spec.character==5) {
            competitive::ActorPrecision cognitionPrecision;
            ready=std::make_unique<PlayerController>(std::filesystem::path(path).parent_path());
        }
#endif
        auto *target = reinterpret_cast<void *>(updateKeys);
        if (std::memcmp(target, keyUpdateVersion.data(), keyUpdateVersion.size())) return false;
        const auto init = MH_Initialize();
        if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
        void *previous{};
        if (MH_CreateHook(target, reinterpret_cast<void *>(&onKeys), &previous) != MH_OK) return false;
        stockKeys = reinterpret_cast<KeyUpdate>(previous);
        if (!battleUpdate.install() || MH_EnableHook(target) != MH_OK) {
            battleUpdate.rollback(); MH_RemoveHook(target); return false;
        }
        installed = true;
#ifdef FIGHTLAB_PLAYER_COGNITION
        cognition=ready.release();
        if (cognition) actorButtons = fightlab::strategy::DigitalInputDelay(fightlab::hisoutensoku::ai_input_delay);
#endif
        return true;
    } catch (...) { return false; }
}
