// Private 1.10a battles. SokuLib supplies the fighter and keymap layouts.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#ifndef FIGHTLAB_GAME_ONLY
#include <winsock2.h>
#endif
#include <windows.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <share.h>
#include <MinHook.h>
#include "VTables.hpp"
#include "PointerHook.hpp"
#include "stock_match.hpp"
#ifdef FIGHTLAB_GAME_ONLY
#include "worker_protocol.hpp"
#include "InputManager.hpp"
#include <atomic>
#endif
#ifdef FIGHTLAB_PROJECTILE_BRIDGE
#include "projectile_soku.hpp"
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
#include "combat_soku.hpp"
#endif
#ifdef FIGHTLAB_FUSION_BRIDGE
#include "fusion_soku.hpp"
#include "object_list_mailbox.hpp"
#ifdef FIGHTLAB_GOD_SCRIPT
#include "god_script.hpp"
#endif
#endif
#ifdef FIGHTLAB_FAST_FRAME_IPC
#include "frame_ipc.hpp"
#endif
#ifdef FIGHTLAB_REWARD_EVENTS
#include "battle_reward_mailbox.hpp"
#include "battle_reward_soku.hpp"
#include "tactical_reward_soku.hpp"
#endif

// Isolated rendering is the same implementation used by the stock arena launcher.
// It creates an invisible nonactivating device window and never sends desktop input.
namespace headless_arena { constexpr bool enabled = true; unsigned presents = 0; }
namespace calibration { FILE *trace = nullptr; }
#ifdef FIGHTLAB_CPU_RESOURCES
#include "TextureManager.hpp"
#include "../runtime/game/graphics_loader.hpp"
#elif defined(FIGHTLAB_GAME_ONLY)
#include "../runtime/game/software_render.hpp"
#else
#include "RenderBridge.hpp"
#endif
#ifdef FIGHTLAB_OFFLINE_IMPORTS
#include "../runtime/game/offline_wait_counts.hpp"
#endif
#ifdef FIGHTLAB_MEMORY_JOURNAL
#include "runtime_journal.hpp"
#endif
#if defined(FIGHTLAB_GAME_ONLY) && defined(FIGHTLAB_OFFLINE_IMPORTS)
#include "../runtime/game/archive_io.hpp"
#endif
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
#include "probe.hpp"
#endif
#ifdef FIGHTLAB_STARTUP_AUDIT
#include "../runtime/game/startup_audit.hpp"
#endif

namespace {
#ifdef FIGHTLAB_OFFLINE_IMPORTS
ReadOfflineWaitCounts read_offline_wait_counts;
#endif
#ifdef FIGHTLAB_MEMORY_JOURNAL
fightlab_ipc::RuntimeJournal memoryJournal;
#ifdef FIGHTLAB_FUSION_BRIDGE
bool (__cdecl *isCpuDevice)(const void *){};
#endif
LONG WINAPI noteStockAccessViolation(EXCEPTION_POINTERS *fault) noexcept {
    const auto &record = *fault->ExceptionRecord;
    if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2)
        memoryJournal.note_access_violation(record);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif
#if defined(FIGHTLAB_GAME_ONLY) && defined(FIGHTLAB_OFFLINE_IMPORTS)
ReadArchiveIoCounts readArchiveIo;
#endif
static_assert(sizeof(void *) == 4);
using namespace SokuLib;
using SceneUpdate = int(__thiscall *)(void *);
using Channels = std::array<KeymapManager *, 2>;
constexpr int active = 2, result = 5;
constexpr uint16_t keyBits = 0x3ff;
#ifndef FIGHTLAB_GAME_ONLY
SOCKET peer = INVALID_SOCKET;
#endif
#ifdef FIGHTLAB_FAST_FRAME_IPC
fightlab_ipc::FrameMailbox frameMailbox;
bool useFrameMailbox = false;
#endif
#ifdef FIGHTLAB_REWARD_EVENTS
fightlab::battle_reward::Mailbox rewardMailbox;
fightlab::battle_reward::capture::SokuCapture rewardCapture;
bool sendRewards = false;
fightlab::battle_reward::TacticalMailbox tacticalMailbox;
fightlab::tactical_reward::NativeCapture tacticalCapture;
bool sendTactical = false;
#endif
uint32_t sequence = 0, seed = 0;
#ifndef FIGHTLAB_FAST_FRAME_IPC
uint32_t titleFrames = 0;
#endif
uint32_t roundOrdinal = 0;
#ifdef FIGHTLAB_FUSION_BRIDGE
bool sendFusion = false;
fightlab_fusion::Tracker fusionTracker;
soku_list::Mailbox objectMailbox;
soku_list::PolicyRowsMailbox policyRowsMailbox;
#else
constexpr bool sendFusion = false;
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
bool sendCombat = false;
std::array<fightlab_combat::Tracker, 2> combatTrackers;
using CombatWire = std::array<std::array<float, 102>, 2>;
#endif
std::array<int, 2> characters{};
std::array<uint16_t, 2> submitted{}, acknowledged{};
bool started = false, awaitingEcho = false;
bool sawActiveRound = false, previouslyActive = false;
bool stockLunatic = false;
#ifdef FIGHTLAB_GAME_ONLY
bool persistentWorker = false, reloadedMatch = false, replayCapture = false;
std::atomic<bool> rematchPending{false};
std::atomic<void *> retiringBattle{};
std::atomic<HANDLE> retirementJob{};
bool loadingReachedBeforeRetirement = false;
#endif
#ifdef FIGHTLAB_PROJECTILE_BRIDGE
bool sendProjectiles = false;
std::array<fightlab_projectiles::Tracker, 2> projectileTrackers;
#endif
#ifdef FIGHTLAB_DENSE_PROJECTILES
bool sendDense = false;
std::array<fightlab_projectiles::ContactTracker, 2> contactTrackers;
#endif
fightlab_stock::Evidence stockProof{};
std::array<int, 2> previousHp{};
bool sampledHp = false;

#pragma pack(push, 1)
struct Fighter {
    uint32_t character;
    float x, y;
    uint32_t action, actionFrame;
    int32_t hp, spirit, direction;
    uint32_t held;
};
struct State {
    char magic[4] = {'F','L','S','1'};
    uint32_t sequence, tick, phase, round;
    uint16_t applied[2], score[2];
    Fighter fighter[2];
};
struct Command {
    char magic[4];
    uint32_t sequence;
    uint16_t keys[2];
};
#pragma pack(pop)
static_assert(sizeof(State) == 100 && sizeof(Command) == 12);

#ifdef FIGHTLAB_COMPETITIVE_TIMING
struct Timing {
    uint64_t update, observationQpc, appliedUpdate, acceptedQpc, readbackQpc;
};
Timing timing{};
uint64_t qpc() {
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return uint64_t(counter.QuadPart);
}
#endif

void journal(const char *message) {
#ifdef FIGHTLAB_MEMORY_JOURNAL
    memoryJournal.append(message);
#else
    if (calibration::trace) {
        std::fprintf(calibration::trace, "%s\n", message);
        std::fflush(calibration::trace);
    }
#endif
}

bool transfer(void *buffer, int size, bool sending) {
#ifdef FIGHTLAB_FAST_FRAME_IPC
    if (useFrameMailbox) {
        if (sending) return frameMailbox.send(buffer, size, true);
        size_t received = 0;
        return frameMailbox.receive(buffer, size, received, false, INFINITE) == WAIT_OBJECT_0 &&
               received == static_cast<size_t>(size);
    }
#endif
#ifdef FIGHTLAB_GAME_ONLY
    return false;
#else
    auto data = static_cast<char *>(buffer);
    while (size > 0) {
        const int amount = sending ? send(peer, data, size, 0) : recv(peer, data, size, 0);
        if (amount <= 0) return false;
        data += amount;
        size -= amount;
    }
    return true;
#endif
}
[[noreturn]] void finish(unsigned status) {
#ifndef FIGHTLAB_GAME_ONLY
    if (peer != INVALID_SOCKET) {
        shutdown(peer, SD_SEND);
        closesocket(peer);
    }
#endif
    if (calibration::trace) std::fclose(calibration::trace);
    ExitProcess(status);
}
[[noreturn]] void failed(const char *reason) {
    journal(reason);
    char error[132] = {'F','L','E','1'};
    strncpy_s(error + 4, sizeof(error) - 4, reason, _TRUNCATE);
    transfer(error, sizeof(error), true);
    finish(42);
}
bool validInput(uint16_t value) {
    return value <= keyBits && (value & 3) != 3 && (value & 12) != 12;
}
uint16_t held(const CharacterManager &player, const KeymapManager *keys) {
    if (keys) return keys->outKeys.raw & keyBits;
    // COM has no keymap manager. Only read its fighter-side input counters.
    const auto &input = player.keyMap;
    return (input.verticalAxis < 0) | ((input.verticalAxis > 0) << 1) |
           ((input.horizontalAxis < 0) << 2) | ((input.horizontalAxis > 0) << 3) |
           ((input.a > 0) << 4) | ((input.b > 0) << 5) | ((input.c > 0) << 6) |
           ((input.d > 0) << 7) | ((input.changeCard > 0) << 8) | ((input.spellcard > 0) << 9);
}
Fighter observe(const CharacterManager &player, const KeymapManager *keys) {
    const auto &body = player.objectBase;
    return {player.characterIndex, body.position.x, body.position.y, uint32_t(body.action),
            body.frameCount, body.hp, player.currentSpirit, body.direction, held(player, keys)};
}
uint8_t inputType(const CharacterManager &fighter) {
    // Player::inputData.inputType in the 1.10a v2 layout. The stock fighter
    // constructor copies PlayerInfo::inputType here only for a CPU-owned seat.
    return reinterpret_cast<const uint8_t *>(&fighter)[0x7cc];
}
void sampleHp(const BattleManager &battle) {
    const std::array<int, 2> hp{std::max(0, int(battle.leftCharacterManager.objectBase.hp)),
                                std::max(0, int(battle.rightCharacterManager.objectBase.hp))};
    if (sampledHp)
        for (size_t i = 0; i < hp.size(); ++i)
            stockProof.hp_lost[i] += std::max(0, previousHp[i] - hp[i]);
    previousHp = hp;
    sampledHp = true;
}
Channels channels(BattleManager &battle) {
    auto left = battle.leftCharacterManager.keyManager;
    auto right = battle.rightCharacterManager.keyManager;
    if (stockLunatic) {
        std::memcpy(&stockProof.difficulty, gameParams.offset_0x00, sizeof(stockProof.difficulty));
        stockProof.mode = mainMode;
        stockProof.submode = subMode;
        stockProof.p1_input = inputType(battle.leftCharacterManager);
        stockProof.p2_input = inputType(battle.rightCharacterManager);
        if (stockProof.mode != BATTLE_MODE_VSCOM || stockProof.submode != BATTLE_SUBMODE_PLAYING1 ||
            stockProof.difficulty != fightlab_stock::lunatic || stockProof.p1_input != 0 ||
            stockProof.p2_input != fightlab_stock::cpu_input || gameParams.rightPlayerInfo.keyManager || right ||
            !left || left != gameParams.leftPlayerInfo.keyManager || !left->keymapManager)
            failed("Stock VS COM Lunatic, P1 keymap or P2 CPU ownership validation failed");
        sampleHp(battle);
        return {left->keymapManager, nullptr};
    }
#ifdef FIGHTLAB_GAME_ONLY
    stockProof.mode = mainMode;
    stockProof.submode = subMode;
    sampleHp(battle);
    if (replayCapture)
        return {left ? left->keymapManager : nullptr, right ? right->keymapManager : nullptr};
#endif
    if (!left || !right || !left->keymapManager || !right->keymapManager ||
        left->keymapManager == right->keymapManager) failed("Two distinct local player keymaps are required");
    return {left->keymapManager, right->keymapManager};
}
void supply(const Channels &keys, const std::array<uint16_t, 2> &masks) {
    // Use the game's native physical input decoder, the same held-key path as a replay.
    for (size_t i = 0; i < keys.size(); ++i) {
        if (!keys[i]) continue; // The game's CPU never receives replay inputs.
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
        if (i == 1) continue;  // P2 is owned exclusively by the staged production DLL under test.
#endif
        keys[i]->inKeys.raw = masks[i];
        keys[i]->readInKeys = true;
    }
}
void exchangeFrame(BattleManager &battle, const Channels &keys) {
#ifdef FIGHTLAB_REWARD_EVENTS
    if (sendRewards) {
        const auto snapshot=rewardCapture.snapshot(timing.update);
        rewardMailbox.publish(snapshot);
        if (sendTactical) tacticalMailbox.publish(tacticalCapture.snapshot(snapshot));
    }
#endif
#ifdef FIGHTLAB_CPU_RESOURCES
    if (!sequence || battle.matchState == result) {
#ifdef FIGHTLAB_MEMORY_JOURNAL
        const bool writeProof = !reloadedMatch;
#ifdef FIGHTLAB_FUSION_BRIDGE
        if (!isCpuDevice || !isCpuDevice(SokuLib::pd3dDev))
            failed("The original game is not using the verified training CPU device");
#endif
        if (!graphics_audit::verify(nullptr, writeProof ? &journal : nullptr))
            failed("An excluded runtime library was loaded in the CPU-only battle");
#else
        auto *trace = calibration::trace;
#ifdef FIGHTLAB_GAME_ONLY
        if (reloadedMatch) trace = nullptr;
#endif
        if (!graphics_audit::verify(trace)) failed("An excluded runtime library was loaded in the CPU-only battle");
        const bool writeProof = trace != nullptr;
#endif
        if (writeProof) {
#ifdef FIGHTLAB_FUSION_BRIDGE
            journal(!sequence ? "graphics_device,verified_cpu,first_frame" : "graphics_device,verified_cpu,terminal");
#else
            journal(!sequence ? "graphics_runtime,none,first_frame" : "graphics_runtime,none,terminal");
#endif
#ifdef FIGHTLAB_OFFLINE_IMPORTS
            journal(!sequence ? "offline_runtime,none,first_frame" : "offline_runtime,none,terminal");
            OfflineWaitCounts counts{};
            read_offline_wait_counts(&counts);
            char summary[128]{};
            std::snprintf(summary, sizeof(summary), "offline_waits,%s,sleep_calls=%lu,sleep_ms=%lu,wait_calls=%lu,wait_ms=%lu",
                !sequence ? "first_frame" : "terminal", counts.sleep_calls, counts.sleep_requested_ms,
                counts.object_wait_calls, counts.object_wait_requested_ms);
            journal(summary);
#endif
        }
    }
#endif
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
    if (sequence % 16 == 0 || battle.matchState == result) {
        char line[90]{};
        sprintf_s(line, "production_decisions,%u,%u", sequence, releaseDecisionCount());
        journal(line);
    }
#endif
    if (battle.matchState == result) {
#ifdef FIGHTLAB_GAME_ONLY
        if (!reloadedMatch) journal("stock_match_result");
#ifdef FIGHTLAB_OFFLINE_IMPORTS
        if (readArchiveIo) {
            ArchiveIoCounts counts{};
            readArchiveIo(&counts);
            char summary[160]{};
            std::snprintf(summary, sizeof(summary), "archive_io,files=%llu,reads=%llu,bytes=%llu,seeks=%llu",
                          counts.files, counts.reads, counts.bytes, counts.seeks);
            journal(summary);
        }
#endif
#else
        journal("stock_match_result");
#endif
    }
    State state{};
    state.sequence = sequence;
    state.tick = battle.frameCount;
    state.phase = uint32_t(battle.matchState);
    state.round = roundOrdinal;
#ifdef FIGHTLAB_GAME_ONLY
    if (replayCapture && !sendFusion) state.round = uint8_t(battle.currentRound);
#endif
    state.score[0] = battle.leftCharacterManager.score;
    state.score[1] = battle.rightCharacterManager.score;
    state.fighter[0] = observe(battle.leftCharacterManager, keys[0]);
    state.fighter[1] = observe(battle.rightCharacterManager, keys[1]);
    std::copy(acknowledged.begin(), acknowledged.end(), state.applied);
#ifdef FIGHTLAB_COMPETITIVE_TIMING
    char clockType[4] = {'F','L','T','3'};
    if (stockLunatic) std::memcpy(clockType, "FLC1", 4);
#ifdef FIGHTLAB_GAME_ONLY
    else std::memcpy(clockType, replayCapture ? "FLR2" : "FLD1", 4);
    constexpr bool standalone = true;
#else
    constexpr bool standalone = false;
#endif
    constexpr size_t baseSize = sizeof(clockType) + sizeof(timing) + sizeof(state);
#ifdef FIGHTLAB_FUSION_BRIDGE
    constexpr size_t legacyDuelBytes = sizeof(CombatWire) + sizeof(fightlab_projectiles::DenseWire) +
                                       sizeof(fightlab_projectiles::ContactWire);
    std::array<unsigned char, baseSize + sizeof(stockProof) + sizeof(fightlab_fusion::Wire) + legacyDuelBytes> packet{};
    static_assert(sizeof(packet) == 7016);
#elif defined(FIGHTLAB_DENSE_PROJECTILES)
    constexpr size_t denseSize = sizeof(fightlab_projectiles::DenseWire) + sizeof(fightlab_projectiles::ContactWire);
    std::array<unsigned char, baseSize + sizeof(stockProof) + denseSize> packet{};
    static_assert(sizeof(packet) == 1080);
#elif defined(FIGHTLAB_PROJECTILE_BRIDGE)
    std::array<unsigned char, baseSize + sizeof(stockProof) + sizeof(fightlab_projectiles::Wire)> packet{};
#elif defined(FIGHTLAB_COMBAT_BRIDGE)
    std::array<unsigned char, baseSize + sizeof(stockProof) + sizeof(CombatWire)> packet{};
    static_assert(sizeof(packet) == 976);
#else
    std::array<unsigned char, baseSize + sizeof(stockProof)> packet{};
#endif
    size_t size = baseSize;
    if (stockLunatic || standalone) {
        std::memcpy(packet.data() + size, &stockProof, sizeof(stockProof));
        size += sizeof(stockProof);
    }
#ifdef FIGHTLAB_FUSION_BRIDGE
    if (sendFusion) {
        std::memcpy(clockType, stockLunatic ? "FLC5" : "FLT7", 4);
#if defined(FIGHTLAB_PRIVATE_GRU_CHECK) && defined(FIGHTLAB_COMPETITIVE_ACTOR)
        if(cognitionProbe) std::memcpy(clockType,"FLP7",4);
#endif
#ifdef FIGHTLAB_GAME_ONLY
        if(replayCapture) std::memcpy(clockType,"FLR7",4);
#endif
        if (state.phase == active) {
            const auto &left = battle.leftCharacterManager, &right = battle.rightCharacterManager;
            const auto bases=fightlab_fusion::seat_bases(left,right,uint16_t(state.fighter[0].held),
                                                        uint16_t(state.fighter[1].held));
            const auto &wire=fusionTracker.sample(battle,bases);
#ifdef FIGHTLAB_REWARD_EVENTS
            if (sendTactical) tacticalCapture.remember(battle,wire[1]);
#endif
            objectMailbox.publish(timing.update,fusionTracker.object_list());
            policyRowsMailbox.publish(timing.update,fusionTracker.object_rows());
            std::memcpy(packet.data()+size,wire.data(),sizeof(wire));
        }
        if(state.phase!=active) objectMailbox.publish(timing.update,{});
        if(state.phase!=active) policyRowsMailbox.publish(timing.update,{});
        size+=sizeof(fightlab_fusion::Wire);
    }
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
    if (sendCombat) {
        static_assert(sizeof(packet) >= baseSize + sizeof(stockProof) + sizeof(CombatWire));
        if (!sendFusion) std::memcpy(clockType, stockLunatic ? "FLC4" : "FLT6", 4);
        CombatWire wire{};
        if (state.phase == active) {
            const auto &left = battle.leftCharacterManager, &right = battle.rightCharacterManager;
            wire[0] = fightlab_combat::observe(combatTrackers[0], state.tick, left, right);
            wire[1] = fightlab_combat::observe(combatTrackers[1], state.tick, right, left);
        }
        std::memcpy(packet.data() + size, &wire, sizeof(wire));
        size += sizeof(wire);
    }
#endif
#ifdef FIGHTLAB_DENSE_PROJECTILES
    if (sendDense) {
        if (!sendFusion) std::memcpy(clockType, stockLunatic ? "FLC3" : "FLT5", 4);
        fightlab_projectiles::DenseWire wire{};
        if (state.phase == active) {
            const auto &left = battle.leftCharacterManager, &right = battle.rightCharacterManager;
            wire[0] = fightlab_projectiles::observe_dense(projectileTrackers[0], state.tick, left, right);
            wire[1] = fightlab_projectiles::observe_dense(projectileTrackers[1], state.tick, right, left);
        }
        std::memcpy(packet.data() + size, &wire, sizeof(wire));
        size += sizeof(wire);
        fightlab_projectiles::ContactWire contacts{};
        for (size_t i = 0; i < contactTrackers.size(); ++i) {
            const auto &totals = contactTrackers[i].totals();
            contacts.graze_events[i] = totals.grazes;
            contacts.projectile_blocks[i] = totals.blocks;
            contacts.projectile_hits[i] = totals.hits;
        }
        std::memcpy(packet.data() + size, &contacts, sizeof(contacts));
        size += sizeof(contacts);
    } else
#endif
#ifdef FIGHTLAB_PROJECTILE_BRIDGE
    if (sendProjectiles) {
        std::memcpy(clockType, stockLunatic ? "FLC2" : "FLT4", 4);
        fightlab_projectiles::Wire wire{};
        if (state.phase == active) {
            const auto &left = battle.leftCharacterManager, &right = battle.rightCharacterManager;
            wire[0] = fightlab_projectiles::observe(projectileTrackers[0], state.tick, left, right);
            wire[1] = fightlab_projectiles::observe(projectileTrackers[1], state.tick, right, left);
        }
        std::memcpy(packet.data() + size, &wire, sizeof(wire));
        size += sizeof(wire);
    }
#endif
#ifdef FIGHTLAB_GOD_SCRIPT
    if (!sendFusion || stockLunatic) failed("God AI requires a private two-seat fusion battle");
    uint16_t scriptKeys=0;
    if (state.phase==active) {
        static fightlab_god::Session script;
        try { scriptKeys=uint16_t(script.tick(battle,seed)); }
        catch(const std::exception &e){failed(e.what());}
    }
    std::memcpy(clockType,"FLG1",4);
    std::memcpy(packet.data()+size,&scriptKeys,sizeof(scriptKeys));size+=sizeof(scriptKeys);
#endif
#if defined(FIGHTLAB_PRIVATE_GRU_CHECK) && defined(FIGHTLAB_COMPETITIVE_ACTOR) && defined(FIGHTLAB_FUSION_BRIDGE)
    if(cognitionProbe) {
        static_assert(sizeof(cognitionReceipt)<=sizeof(stockProof));
        std::memcpy(packet.data()+size,cognitionReceipt,sizeof(cognitionReceipt));size+=sizeof(cognitionReceipt);
    }
#endif
    timing.observationQpc = qpc();
    std::memcpy(packet.data(),clockType,sizeof(clockType));
    std::memcpy(packet.data()+sizeof(clockType),&timing,sizeof(timing));
    std::memcpy(packet.data()+sizeof(clockType)+sizeof(timing),&state,sizeof(state));
    if (!transfer(packet.data(), int(size), true)) finish(0);
#else
    if (!transfer(&state, sizeof(state), true)) finish(0);
#endif
    if (state.phase == result) {
#ifdef FIGHTLAB_GAME_ONLY
        if (persistentWorker) return;
#endif
        finish(0);
    }
    Command cmd{};
    if (!transfer(&cmd, sizeof(cmd), false)) finish(0);
    if (std::memcmp(cmd.magic, "FLI1", 4) || cmd.sequence != sequence ||
        !validInput(cmd.keys[0]) || !validInput(cmd.keys[1])) failed("Invalid simultaneous input command");
    if (stockLunatic && cmd.keys[1]) failed("P2 is owned by the stock CPU");
#ifdef FIGHTLAB_GOD_SCRIPT
    if(cmd.keys[1]!=scriptKeys) failed("God AI P2 dispatch mismatch");
#endif
    ++sequence;
#ifdef FIGHTLAB_GAME_ONLY
    if (replayCapture) {
        if (cmd.keys[0] || cmd.keys[1]) failed("Cannot replace the original replay inputs");
        return;
    }
#endif
    std::copy(std::begin(cmd.keys), std::end(cmd.keys), submitted.begin());
    supply(keys, submitted);
#ifdef FIGHTLAB_COMPETITIVE_TIMING
    timing.acceptedQpc = qpc();
#endif
    awaitingEcho = true;
}
int __fastcall onBattle(void *, void *);
int __fastcall onRender(void *, void *) { return 1; }
#ifdef FIGHTLAB_DIRECT_START
int __fastcall onLogo(void *, void *);
native_hooks::PointerHook entryScene(reinterpret_cast<uintptr_t>(&VTable_Logo.onProcess), reinterpret_cast<void *>(&onLogo));
#else
int __fastcall onTitle(void *, void *);
native_hooks::PointerHook entryScene(reinterpret_cast<uintptr_t>(&VTable_Title.onProcess), reinterpret_cast<void *>(&onTitle));
#endif
native_hooks::PointerHook battleUpdate(reinterpret_cast<uintptr_t>(&VTable_Battle.onProcess), reinterpret_cast<void *>(&onBattle));
native_hooks::PointerHook render(reinterpret_cast<uintptr_t>(&VTable_Battle.onRender), reinterpret_cast<void *>(&onRender));
#ifdef FIGHTLAB_TRIM_STARTUP_RENDER
#include "../runtime/startup_render.hpp"
#endif

void disableFrameWait() {
    // Wall-clock pacing only. The stock scene still performs each 60 Hz update.
    *reinterpret_cast<volatile int *>(0x008a0ff8) = 0;
}

void configureBattle() {
    // The stock arena's local VS startup ABI, shared with the Replay Lab calibration launcher.
    *reinterpret_cast<uint8_t *>(ADDR_INPUT_MANAGER_CLUSTER + 0x74) = 0xff;
    if (stockLunatic) {
        // 1.10a's stock match setup at 0x43f13b copies this private-process
        // configuration value into gameParams.difficulty before battle loads.
        *reinterpret_cast<int *>(0x008998a4) = fightlab_stock::lunatic;
        setBattleMode(BATTLE_MODE_VSCOM, BATTLE_SUBMODE_PLAYING1);
    } else {
        setBattleMode(BATTLE_MODE_VSPLAYER, BATTLE_SUBMODE_PLAYING2);
    }
    gameParams.leftPlayerInfo.character = static_cast<Character>(characters[0]);
    gameParams.rightPlayerInfo.character = static_cast<Character>(characters[1]);
    gameParams.stageId = gameParams.musicId = 0;
    reinterpret_cast<void(__cdecl *)()>(0x0043eef0)();  // initialize selected local decks and keymaps
    gameParams.randomSeed = seed;
}

int launchBattle() {
    started = true;
#ifdef FIGHTLAB_GAME_ONLY
    if (replayCapture) {
        if (!inputMgr.readReplay("input.rep")) failed("Original 1.10a replay loader rejected the file");
        *reinterpret_cast<uint8_t *>(ADDR_INPUT_MANAGER_CLUSTER + 0x74) = 0xff;
        setBattleMode(BATTLE_MODE_VSPLAYER, BATTLE_SUBMODE_REPLAY);
        journal("stock_replay_loading");
        return SCENE_LOADING;
    }
#endif
    configureBattle();
    journal(stockLunatic ? "stock_vs_com_lunatic_loading" : "stock_local_versus_loading");
    return SCENE_LOADING;
}

#ifdef FIGHTLAB_GAME_ONLY
using SceneJob = bool (__cdecl *)(int);
using SceneDestroy = void *(__thiscall *)(void *, unsigned char);
SceneJob sceneJob{};

bool __cdecl scheduleSceneJob(int job) {
    // The loading constructor can run on the scene creation thread before the
    // outgoing Battle destructor has scheduled its own teardown job.
    if (job == 3 && rematchPending.load()) return true;
    return sceneJob(job);
}

int __fastcall onLoading(void *, void *);
native_hooks::PointerHook loadingUpdate(reinterpret_cast<uintptr_t>(&VTable_Loading.onProcess),
                                        reinterpret_cast<void *>(&onLoading));
void *__fastcall onBattleDestroy(void *, void *, unsigned char);
native_hooks::PointerHook battleDestroy(reinterpret_cast<uintptr_t>(&VTable_Battle.destructor),
                                        reinterpret_cast<void *>(&onBattleDestroy));

void *__fastcall onBattleDestroy(void *scene, void *, unsigned char flags) {
    const bool tracked = retiringBattle.load() == scene;
    // The stock scene disposal thread runs this destructor after Loading can
    // already be current. The original destructor schedules battle job 5.
    auto *result = battleDestroy.original<SceneDestroy>()(scene, flags);
    if (tracked) {
        const auto stockJob = *reinterpret_cast<const HANDLE *>(0x00898710);
        HANDLE cleanup{};
        const auto process = GetCurrentProcess();
        if (!stockJob || !DuplicateHandle(process, stockJob, process, &cleanup, SYNCHRONIZE, FALSE, 0))
            cleanup = INVALID_HANDLE_VALUE;
        retirementJob.store(cleanup);
    }
    return result;
}

int __fastcall onLoading(void *scene, void *) {
    if (rematchPending.load()) {
        if (currentScene != scene || sceneId != SCENE_LOADING || newSceneId != SCENE_LOADING)
            return SCENE_LOADING;
        // Being the current scene only establishes the transition. Wait for
        // the outgoing Battle's own destructor to publish its cleanup job.
        const auto cleanup = retirementJob.exchange(nullptr);
        if (!cleanup) {
            loadingReachedBeforeRetirement = true;
            return SCENE_LOADING;
        }
        if (cleanup == INVALID_HANDLE_VALUE) failed("Could not capture the previous stock battle cleanup job");
        const auto waited = WaitForSingleObject(cleanup, 20000);
        CloseHandle(cleanup);
        if (waited != WAIT_OBJECT_0)
            failed("Previous stock battle did not release its resources");
        retiringBattle.store(nullptr);
#ifdef FIGHTLAB_MEMORY_JOURNAL
        journal(loadingReachedBeforeRetirement ? "stock_rematch_cleanup,loading_arrived_first=1" :
                                                "stock_rematch_cleanup,loading_arrived_first=0");
#endif
        configureBattle();
        const auto reset_keys = [](auto *manager) {
            if (!manager || !manager->keymapManager) return;
            auto *keys = manager->keymapManager;
            keys->input = {};
            keys->inKeys.raw = 0;
            keys->outKeys.raw = 0;
            keys->readInKeys = true;
        };
        reset_keys(gameParams.leftPlayerInfo.keyManager);
        if (!stockLunatic) reset_keys(gameParams.rightPlayerInfo.keyManager);
        rematchPending.store(false);
        if (!sceneJob(3)) failed("Could not schedule the next stock battle");
    }
    return loadingUpdate.original<SceneUpdate>()(scene);
}

int awaitRematch(void *battleScene) {
    fightlab_worker::Command request{};
    if (!transfer(&request, sizeof(request), false)) finish(0);
    if (!std::memcmp(request.magic, "FLQ1", 4)) finish(0);
    if (std::memcmp(request.magic, "FLR1", 4) || request.reserved || request.p1 >= 20 || request.p2 >= 20)
        failed("Invalid next stock battle request");
    characters = {request.p1, request.p2};
    seed = request.seed;
    sequence = roundOrdinal = 0;
    submitted = acknowledged = {};
    awaitingEcho = sawActiveRound = previouslyActive = sampledHp = false;
    stockProof = {};
    timing = {};
#ifdef FIGHTLAB_REWARD_EVENTS
    if (sendRewards) rewardCapture.reset();
    if (sendTactical) tacticalCapture.reset();
#endif
    reloadedMatch = true;
    loadingReachedBeforeRetirement = false;
    retiringBattle.store(battleScene);
    rematchPending.store(true);
    return SCENE_LOADING;
}
#endif

#ifdef FIGHTLAB_DIRECT_START
int __fastcall onLogo(void *scene, void *) {
#ifdef FIGHTLAB_STARTUP_AUDIT
    static bool first = true;
    if (first) {
        first = false;
        char message[100]{};
        std::snprintf(message, sizeof(message), "startup_scene,first_logo_update,current=%d,pending=%d",
                      int(sceneId), int(newSceneId));
        journal(message);
    }
#endif
    if (started) return SCENE_LOGO;
    if (currentScene != scene || sceneId != SCENE_LOGO || newSceneId != SCENE_LOGO)
        return entryScene.original<SceneUpdate>()(scene);
    // Scene ownership is established. Skip the presentation update that would
    // normally start the opening or title scene.
    disableFrameWait();
    journal("training_direct_from_logo");
    return launchBattle();
}
#else
int __fastcall onTitle(void *scene, void *) {
#ifdef FIGHTLAB_STARTUP_AUDIT
    static bool first = true;
    if (first) {
        first = false;
        journal("startup_scene,first_title_update");
    }
#endif
    const int next = entryScene.original<SceneUpdate>()(scene);
    if (started || next != SCENE_TITLE) return next;
#ifdef FIGHTLAB_FAST_FRAME_IPC
    // Wait until the title scene is current and no scene transition is pending.
    if (currentScene != scene || sceneId != SCENE_TITLE || newSceneId != SCENE_TITLE) return next;
    disableFrameWait();
#else
    if (++titleFrames < 45) return next;
#endif
    return launchBattle();
}
#endif
int __fastcall onBattle(void *scene, void *) {
    disableFrameWait();
#if defined(FIGHTLAB_COMPETITIVE_ACTOR) && defined(FIGHTLAB_PRIVATE_GRU_CHECK)
    if(pendingCognitionResult) {
        auto& battle=getBattleMgr();
        uint32_t actor{},planned{},counts[6]{};
        if(battle.matchState!=result || !releaseCognitionTrace(&actor,&planned,counts) ||
           counts[5]!=1 || counts[3] || counts[4]) failed("P2 cognition did not commit its completed match");
        char receipt[128]{};
        sprintf_s(receipt,"cognition_complete,%u,%u,%u,%u",counts[0],counts[1],counts[2],counts[5]);
        journal(receipt);
        if (checkedButtonMasks) {
            sprintf_s(receipt,"input_delay_verified,%u",checkedButtonMasks);
            journal(receipt);
        }
        exchangeFrame(battle,channels(battle)); // Sends the original result before the private host exits.
        return SCENE_BATTLE;
    }
#endif
#ifdef FIGHTLAB_REWARD_EVENTS
    // The previous reply identifies the phase entered by this stock update.
    // Count the finishing combat update and exclude the intro that opens combat.
    const bool captureUpdate = sendRewards && previouslyActive;
    if (captureUpdate) {
        auto &battle=getBattleMgr();
        if (sendTactical) tacticalCapture.begin_update(battle,rewardCapture.snapshot(0));
        rewardCapture.begin_update(battle);
    }
#endif
    const int next = battleUpdate.original<SceneUpdate>()(scene);
#ifdef FIGHTLAB_REWARD_EVENTS
    if (captureUpdate) {
        rewardCapture.finish_update();
        if (sendTactical) tacticalCapture.finish_update(getBattleMgr(),rewardCapture.snapshot(0));
    }
#endif
#ifdef FIGHTLAB_COMPETITIVE_TIMING
    ++timing.update; // Includes updates spent between rounds and in result animations.
#endif
    if (next != SCENE_BATTLE) failed("The stock battle scene exited before the match result");
    auto expectedSubMode = BATTLE_SUBMODE_PLAYING2;
#ifdef FIGHTLAB_GAME_ONLY
    if (replayCapture) expectedSubMode = BATTLE_SUBMODE_REPLAY;
#endif
    if (!stockLunatic && (mainMode != BATTLE_MODE_VSPLAYER || subMode != expectedSubMode))
        failed("Expected a private local VS Player match");
    auto &battle = getBattleMgr();
    const auto keys = channels(battle);
    if (awaitingEcho) {
        for (size_t i = 0; i < keys.size(); ++i) {
            if (!keys[i]) {
                acknowledged[i] = held(battle.rightCharacterManager, nullptr);
                continue;
            }
            acknowledged[i] = keys[i]->outKeys.raw & keyBits;
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
            if(i==1 && releaseRequestedButtons && releaseDecisionCount() && expectedPlayerButtons()!=acknowledged[i])
                failed("P2 game readback differs from the player input contract");
#endif
#if defined(FIGHTLAB_COMPETITIVE_ACTOR) && defined(FIGHTLAB_PRIVATE_GRU_CHECK)
            if(i==1 && cognitionProbe) {
                uint32_t actor{},planned{},counts[6]{};
                if(!releaseCognitionTrace(&actor,&planned,counts) || counts[3] || counts[4] ||
                   actor!=submitted[1] || planned!=acknowledged[1] || !counts[0]) {
                    char detail[128]{};
                    sprintf_s(detail,"P2 cognition mismatch step %u: actor %u/%u planner %u/%u decisions %u errors %u/%u",
                              sequence,actor,submitted[1],planned,acknowledged[1],counts[0],counts[3],counts[4]);
                    failed(detail);
                }
                cognitionReceipt[0]=static_cast<uint16_t>(actor);
                cognitionReceipt[1]=static_cast<uint16_t>(planned);
                if(sequence%16==0 || battle.matchState==result) {
                    char detail[128]{};
                    sprintf_s(detail,"cognition_probe,%u,%u,%u,%u,%u",sequence,counts[0],counts[1],counts[2],planned);
                    journal(detail);
                }
                continue;
            }
#endif
            if (acknowledged[i] != submitted[i]) {
                char detail[128]{};
                sprintf_s(detail, "Stock input mismatch on seat %u at decision %u: submitted %u, observed %u",
                          unsigned(i + 1), sequence, submitted[i], acknowledged[i]);
#if defined(FIGHTLAB_COMPETITIVE_ACTOR) && defined(FIGHTLAB_PRIVATE_GRU_CHECK)
                uint32_t mask,word; double cdf[2];
                releaseSelectionTrace(&mask,&word,cdf);
                sprintf_s(detail,"step %u seat %u expected %u held %u DLL %u rng %u cdf %.10f..%.10f",
                          sequence,unsigned(i+1),submitted[i],acknowledged[i],mask,word,cdf[0],cdf[1]);
#endif
                failed(detail);
            }
        }
#ifdef FIGHTLAB_COMPETITIVE_TIMING
        timing.appliedUpdate = timing.update;
        timing.readbackQpc = qpc();
#endif
        awaitingEcho = false;
    }
    const bool isActive = battle.matchState == active;
#ifdef FIGHTLAB_REWARD_EVENTS
    if (sendRewards && isActive != previouslyActive) {
        if (isActive) rewardCapture.begin_round();
        else rewardCapture.finish_round();
        if (sendTactical) {
            if (isActive) tacticalCapture.begin_round();
            else tacticalCapture.finish_round();
        }
    }
#endif
    if (isActive && !previouslyActive) {
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
        requestedHistory.fill(0);
#endif
        if (sawActiveRound) ++roundOrdinal;
        sawActiveRound = true;
#ifdef FIGHTLAB_FUSION_BRIDGE
        fusionTracker.reset();
#endif
#ifdef FIGHTLAB_PROJECTILE_BRIDGE
        for (auto &tracker : projectileTrackers) tracker.reset();
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
        for (auto &tracker : combatTrackers) tracker.reset();
#endif
#ifdef FIGHTLAB_DENSE_PROJECTILES
        for (auto &tracker : contactTrackers) tracker.reset_round();
#endif
    }
#ifdef FIGHTLAB_DENSE_PROJECTILES
    if (sendDense && (isActive || previouslyActive)) {
        fightlab_projectiles::observe_contacts(contactTrackers[0], battle.frameCount, battle.rightCharacterManager);
        fightlab_projectiles::observe_contacts(contactTrackers[1], battle.frameCount, battle.leftCharacterManager);
    }
#endif
    previouslyActive = isActive;
#ifdef FIGHTLAB_GAME_ONLY
    if (replayCapture) {
        acknowledged = {held(battle.leftCharacterManager, keys[0]), held(battle.rightCharacterManager, keys[1])};
        exchangeFrame(battle, keys);
        return next;
    }
#endif
#if defined(FIGHTLAB_COMPETITIVE_ACTOR) && defined(FIGHTLAB_PRIVATE_GRU_CHECK)
    // This validation bridge is nested inside the production callback. Let the
    // latter see the result and finish its journal before returning terminal to the host.
    if(cognitionProbe && battle.matchState==result){pendingCognitionResult=true;return next;}
#endif
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
    if (battle.matchState == result && checkedButtonMasks) {
        char receipt[64]{};
        sprintf_s(receipt, "input_delay_verified,%u", checkedButtonMasks);
        journal(receipt);
    }
#endif
    if (isActive || battle.matchState == result) exchangeFrame(battle, keys);
    else supply(keys, {});
#ifdef FIGHTLAB_GAME_ONLY
    if (battle.matchState == result && persistentWorker) return awaitRematch(scene);
#endif
    return next;
}

bool connectOwner() {
    wchar_t expected[100]{}, actual[100]{}, logPath[32768]{};
    DWORD count = 0;
    const auto desktop = GetEnvironmentVariableW(L"SOKU_PRACTICE_DESKTOP", expected, DWORD(std::size(expected)));
    if (!desktop || desktop >= std::size(expected) || std::wcsncmp(expected, L"SokuTraining-", 13) ||
        !GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, actual, sizeof(actual), &count) ||
        std::wcscmp(expected, actual)) return false;
    char token[33]{}, settings[80]{};
    if (GetEnvironmentVariableA("SOKU_ENGINE_TOKEN", token, sizeof(token)) != 32 ||
        !GetEnvironmentVariableA("SOKU_PRACTICE_CASE", settings, sizeof(settings))) return false;
    if (std::strspn(token, "0123456789abcdef") != 32) return false;
#ifdef FIGHTLAB_REWARD_EVENTS
    char rewards[2]{};
    sendRewards = GetEnvironmentVariableA("FIGHTLAB_REWARD_EVENTS", rewards, sizeof(rewards)) == 1 && rewards[0] == '1';
    if (sendRewards && !rewardMailbox.open(token, false)) return false;
    sendTactical=GetEnvironmentVariableA("FIGHTLAB_TACTICAL_EVENTS",rewards,sizeof(rewards))==1 && rewards[0]=='1';
    if (sendTactical && (!sendRewards || !tacticalMailbox.open(token,false))) return false;
#endif
#ifdef FIGHTLAB_MEMORY_JOURNAL
    if (!memoryJournal.open(token, false)) return false;
#else
    const auto pathLength = GetEnvironmentVariableW(L"SOKU_PRACTICE_TRACE", logPath, DWORD(std::size(logPath)));
    if (!pathLength || pathLength >= std::size(logPath)) return false;
    calibration::trace = _wfsopen(logPath, L"wb", _SH_DENYWR);
    if (!calibration::trace) return false;
#endif
    unsigned value = 0;
    if (sscanf_s(settings, "%d %d %u", &characters[0], &characters[1], &value) != 3 ||
        characters[0] < 0 || characters[0] > 19 || characters[1] < 0 || characters[1] > 19) return false;
    seed = value;
#ifdef FIGHTLAB_FUSION_BRIDGE
    char fusionOffer[2]{};
    sendFusion = GetEnvironmentVariableA("FIGHTLAB_FUSION_FEATURES",fusionOffer,sizeof(fusionOffer))==1 &&
                 fusionOffer[0]=='1';
    if(sendFusion) {
        objectMailbox.open(token,false);
        policyRowsMailbox.open(token,false);
        fusionTracker.set_variable_objects(policyRowsMailbox.available());
    }
#endif
#ifdef FIGHTLAB_COMBAT_BRIDGE
    char combatOffer[2]{};
    sendCombat = GetEnvironmentVariableA("FIGHTLAB_COMBAT_FEATURES", combatOffer, sizeof(combatOffer)) == 1 &&
                 combatOffer[0] == '1';
#endif
#ifdef FIGHTLAB_PROJECTILE_BRIDGE
    char projectiles[2]{};
    sendProjectiles = GetEnvironmentVariableA("FIGHTLAB_PROJECTILES", projectiles, sizeof(projectiles)) == 1 &&
                      projectiles[0] == '1';
#endif
#ifdef FIGHTLAB_DENSE_PROJECTILES
    char denseOffer[2]{};
    sendDense = GetEnvironmentVariableA("FIGHTLAB_DENSE_PROJECTILES", denseOffer, sizeof(denseOffer)) == 1 &&
                denseOffer[0] == '1';
#endif
#if defined(FIGHTLAB_COMBAT_BRIDGE) && defined(FIGHTLAB_DENSE_PROJECTILES)
    if (sendCombat) sendProjectiles = sendDense = false;
#endif
    char stock[4]{};
    if (GetEnvironmentVariableA("FIGHTLAB_STOCK_LUNATIC", stock, sizeof(stock))) {
#if defined(FIGHTLAB_COMPETITIVE_TIMING) && !defined(FIGHTLAB_PRIVATE_GRU_CHECK)
        if (std::strcmp(stock, "P2") != 0) return false;
        stockLunatic = true;
#else
        return false;
#endif
    }
#ifdef FIGHTLAB_FUSION_BRIDGE
#ifdef FIGHTLAB_GAME_ONLY
    sendCombat = sendDense = sendProjectiles = false;
#endif
    if (sendFusion) {
        // A private duel can pair v7 with v3-v6. Sample the real historical
        // channels on this same update and append them in their original order.
        sendCombat = sendDense = !stockLunatic;
#ifdef FIGHTLAB_GAME_ONLY
        sendCombat = sendDense = false;
#endif
        sendProjectiles = false;
    }
#endif
#ifdef FIGHTLAB_FAST_FRAME_IPC
    char ipc[2]{};
#ifdef FIGHTLAB_PROJECTILE_BRIDGE
    const bool extended = sendProjectiles;
#else
    const bool extended = false;
#endif
#ifdef FIGHTLAB_DENSE_PROJECTILES
    const bool dense = sendDense;
#else
    const bool dense = false;
#endif
    bool fullPayload = dense;
#ifdef FIGHTLAB_COMBAT_BRIDGE
    fullPayload = fullPayload || sendCombat;
#endif
    const bool mapped = GetEnvironmentVariableA("FIGHTLAB_FRAME_IPC", ipc, sizeof(ipc)) == 1 &&
                        ipc[0] == '1' && frameMailbox.open(token, false, extended, fullPayload,sendFusion);
#endif
#ifdef FIGHTLAB_GAME_ONLY
    if (!mapped || !frameMailbox.adaptiveAvailable()) return false;
    char capture[2]{};
    replayCapture = GetEnvironmentVariableA("FIGHTLAB_REPLAY_CAPTURE", capture, sizeof(capture)) == 1 &&
                    capture[0] == '1';
    char worker[2]{};
    persistentWorker = GetEnvironmentVariableA("FIGHTLAB_PERSISTENT_WORKER", worker, sizeof(worker)) == 1 &&
                       worker[0] == '1';
    if (replayCapture && (stockLunatic || persistentWorker)) return false;
    useFrameMailbox = true;
    frameMailbox.enableAdaptive();
    journal("frame_transport_shared_memory_only");
    return true;
#else
    char port[8]{}, hello[36] = {'F','L','H','1'};
    if (!GetEnvironmentVariableA("SOKU_ENGINE_PORT", port, sizeof(port))) return false;
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2,2), &winsock)) return false;
    peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int enabled = 1;
    setsockopt(peer, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char *>(&enabled), sizeof(enabled));
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    target.sin_port = htons(static_cast<uint16_t>(std::atoi(port)));
#ifdef FIGHTLAB_FAST_FRAME_IPC
    if (mapped) std::memcpy(hello, frameMailbox.adaptiveAvailable() ? "FLM2" : "FLM1", 4);
#endif
    std::memcpy(hello + 4, token, 32);
#ifdef FIGHTLAB_FAST_FRAME_IPC
    if (peer == INVALID_SOCKET || connect(peer, reinterpret_cast<sockaddr *>(&target), sizeof(target)) ||
        !transfer(hello, sizeof(hello), true)) return false;
    useFrameMailbox = mapped;
    if (mapped && frameMailbox.adaptiveAvailable()) frameMailbox.enableAdaptive();
    journal(frameMailbox.usesAdaptive() ? "frame_transport_shared_memory_adaptive" :
            mapped ? "frame_transport_shared_memory" : "frame_transport_loopback_tcp");
    return true;
#else
    return peer != INVALID_SOCKET && !connect(peer, reinterpret_cast<sockaddr *>(&target), sizeof(target)) &&
        transfer(hello, sizeof(hello), true);
#endif
#endif
}
}
#ifdef FIGHTLAB_CPU_RESOURCES
extern "C" __declspec(dllexport) void NoteGraphicsContractCall(const char *name) {
    char line[160]{};
    std::snprintf(line, sizeof(line), "cpu_resource_unhandled,%s", name);
    journal(line);
}
#endif
extern "C" __declspec(dllexport) bool Initialize(HMODULE self, HMODULE host) {
    if (!connectOwner()) return false;
#ifdef FIGHTLAB_MEMORY_JOURNAL
    if (!AddVectoredExceptionHandler(1, &noteStockAccessViolation)) failed("Could not register stock crash diagnostics");
#endif
    if (MH_Initialize() != MH_OK) failed("Could not initialize private arena hooks");
#ifdef FIGHTLAB_REWARD_EVENTS
    if (sendRewards && !rewardCapture.install()) failed("Could not establish original 1.10a reward event hooks");
#endif
#ifdef FIGHTLAB_CPU_RESOURCES
    if (!host || !graphics_audit::verify(calibration::trace, &journal) || !graphics_audit::install())
        failed("Could not establish the CPU resource contract");
#if defined(FIGHTLAB_FUSION_BRIDGE) && defined(FIGHTLAB_MEMORY_JOURNAL)
    isCpuDevice=reinterpret_cast<decltype(isCpuDevice)>(GetProcAddress(host,"FightLabIsCpuDevice"));
    if (!isCpuDevice) failed("Missing CPU device ownership check");
    journal("graphics_device,awaiting_stock_initialization,bootstrap");
#else
    journal("graphics_runtime,none,bootstrap");
#endif
#ifdef FIGHTLAB_OFFLINE_IMPORTS
    read_offline_wait_counts = reinterpret_cast<ReadOfflineWaitCounts>(GetProcAddress(host, "OfflineReadWaitCounts"));
    if (!read_offline_wait_counts) failed("Could not find the private wait adapter");
    journal("offline_runtime,none,bootstrap");
#ifdef FIGHTLAB_GAME_ONLY
    if (auto *fastRead = reinterpret_cast<void *>(GetProcAddress(host, "OfflineArchiveRead"))) {
        auto *target = reinterpret_cast<void *>(0x0041c1f0);
        readArchiveIo = reinterpret_cast<ReadArchiveIoCounts>(GetProcAddress(host, "OfflineReadArchiveIo"));
        if (!readArchiveIo || MH_CreateHook(target, fastRead, nullptr) != MH_OK || MH_EnableHook(target) != MH_OK)
            failed("Could not initialize the private archive reader");
        journal("training_archive_reader,mapped_sse2");
    }
#endif
#endif
#elif defined(FIGHTLAB_GAME_ONLY)
    if (!calibration_render::install(host)) failed("Could not initialize the private non-HAL renderer");
#else
    if (!calibration_render::install()) failed("Could not initialize the private renderer");
#endif
    if (!native_hooks::install_all({&entryScene, &battleUpdate, &render})) failed("Could not initialize private arena callbacks");
#ifdef FIGHTLAB_STARTUP_AUDIT
    if (!startup_audit::install(calibration::trace)) failed("Could not enable the startup resource audit");
#endif
#ifdef FIGHTLAB_TRIM_STARTUP_RENDER
    if (!installStartupRenderTrim()) failed("Could not disable startup scene drawing");
#endif
#ifdef FIGHTLAB_GAME_ONLY
    if (persistentWorker) {
        auto *target = reinterpret_cast<void *>(0x0043e8f0);
        if (!native_hooks::install_all({&loadingUpdate, &battleDestroy}) ||
            MH_CreateHook(target, reinterpret_cast<void *>(&scheduleSceneJob), reinterpret_cast<void **>(&sceneJob)) != MH_OK ||
            MH_EnableHook(target) != MH_OK) failed("Could not initialize stock battle reuse");
        journal("persistent_stock_worker");
    }
#endif
#ifdef FIGHTLAB_PRIVATE_GRU_CHECK
    if (!loadReleaseProbe(self, host)) failed("Staged FightLab game module did not initialize");
#ifdef FIGHTLAB_COMPETITIVE_ACTOR
    uint32_t actor{},physical{},counts[6]{};
    cognitionProbe=releaseCognitionTrace && releaseCognitionTrace(&actor,&physical,counts) && characters[1]==5;
#endif
    journal("production_P2_module_loaded");
#endif
    journal("initialized");
    return true;
}
