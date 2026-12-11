#pragma once
#include "../../../framework/native/common.hpp"
#include "engine.hpp"
#include "../../../framework/native/worker_diagnostics.hpp"
#include "../soku_live/battle_reward_mailbox.hpp"
#include "../soku_live/object_list_mailbox.hpp"
#include "../soku_live/frame_ipc.hpp"
#include "../soku_live/game_frames.hpp"
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <cmath>
#include <cstring>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace fightlab::packaged {
struct Config {
    std::filesystem::path executable, data, cache;
    std::string digest;
    bool combat{}, fusion{}, reward_events{}, tactical_events{};
    bool duel{}; // FLDUEL1: base observations and two independently owned physical inputs.
};

using WireFrame = fightlab_game_wire::Base;
using CombatWire = fightlab_game_wire::Combat;
using FusionWire = fightlab_game_wire::Fusion;
struct Packet {
    WireFrame base{};
    std::array<uint8_t,sizeof(FusionWire)-sizeof(WireFrame)> extension{};
};
static_assert(sizeof(Packet)==sizeof(FusionWire) && offsetof(Packet,extension)==sizeof(WireFrame));

inline void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

class PackagedStartupExit : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Release a permit at the first decoded frame. Running games and warm restarts
// do not reserve cold-start capacity.
class ColdStartPermit {
    struct Pool {
        std::mutex mutex;
        std::condition_variable available;
        unsigned boots=0;
    };
    static Pool &pool() { static Pool shared; return shared; }
public:
    ColdStartPermit() {
        auto &p=pool();
        std::unique_lock lock(p.mutex);
        p.available.wait(lock,[&]{return p.boots<8;});
        ++p.boots;
    }
    ColdStartPermit(const ColdStartPermit &)=delete;
    ColdStartPermit &operator=(const ColdStartPermit &)=delete;
    ~ColdStartPermit() {
        auto &p=pool();
        { std::lock_guard lock(p.mutex); --p.boots; }
        p.available.notify_one();
    }
};

class Worker {
    HANDLE process_{};
    fightlab_ipc::FrameMailbox mailbox_;
    battle_reward::Mailbox reward_mailbox_;
    battle_reward::TacticalMailbox tactical_mailbox_;
    soku_list::Mailbox object_mailbox_;
    soku_list::PolicyRowsMailbox policy_rows_;
    bool waiting_for_next_ = false;
    Config config_;
    WorkerDiagnostics diagnostics_;
    size_t frame_bytes() const {
        return config_.fusion ? sizeof(FusionWire) : config_.combat ? sizeof(CombatWire) : sizeof(WireFrame);
    }
public:
    DWORD pid{};
    Worker(const Config &config, int p1, int p2, uint32_t seed) : config_(config) {
        check(!(config.fusion && config.combat),"Conflicting packaged game protocols");
        unsigned char random[16];
        check(BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0,
              "Cannot generate a game mailbox token");
        constexpr char hex[] = "0123456789abcdef";
        std::string token;
        for (auto n : random) { token += hex[n >> 4]; token += hex[n & 15]; }
        check(mailbox_.open(token,true,false,false,config.fusion) && mailbox_.adaptiveAvailable(), "Cannot create game mailbox");
        mailbox_.enableAdaptive();
        if(config.fusion) {
            check(object_mailbox_.open(token,true),"Cannot create packaged adapter object mailbox");
            policy_rows_.open(token,true);
        }
        if (config.reward_events)
            check(reward_mailbox_.open(token,true), "Cannot create the packaged battle reward mailbox");
        if (config.tactical_events)
            check(tactical_mailbox_.open(token,true),"Cannot create the packaged tactical reward mailbox");
        // A trailing directory separator before a closing quote must be escaped.
        auto quote = [](const std::filesystem::path &p) {
            auto value = p.wstring();
            auto tail = value.find_last_not_of(L'\\');
            size_t trailing = tail == std::wstring::npos ? value.size() : value.size() - tail - 1;
            return L"\"" + value + std::wstring(trailing,L'\\') + L"\"";
        };
        check(!config.duel || !(config.fusion || config.combat || config.reward_events || config.tactical_events),"Invalid FLDUEL1 extensions");
        auto cmd = quote(config.executable) + (config.duel?L" --duel-shm ":L" --worker-shm ") + std::wstring(token.begin(),token.end()) +
            L" " + std::to_wstring(GetCurrentProcessId()) + L" " + quote(config.data) + L" " +
            std::to_wstring(p1) + L" " + std::to_wstring(p2) + L" " + std::to_wstring(seed) + L" " + quote(config.cache);
        if (config.tactical_events) cmd += L" --tactical-events";
        else if (config.reward_events) cmd += L" --reward-events";
        process_=diagnostics_.launch(config.executable,config.cache,token,cmd,pid);
    }
    ~Worker() {
        // A zero-byte request also allows an unfinished match to close cleanly.
        mailbox_.send(nullptr,0,false);
        if (WaitForSingleObject(process_,10000) != WAIT_OBJECT_0) {
            TerminateProcess(process_,1);
            WaitForSingleObject(process_,5000);
        }
        CloseHandle(process_);
    }
    Worker(const Worker &) = delete;
    Worker &operator=(const Worker &) = delete;
    bool reusable(const Config &cfg) const {
        return waiting_for_next_ && cfg.executable==config_.executable && cfg.digest==config_.digest &&
            cfg.data==config_.data && cfg.cache==config_.cache && cfg.fusion==config_.fusion &&
            cfg.combat==config_.combat && cfg.duel==config_.duel && cfg.reward_events==config_.reward_events &&
            cfg.tactical_events==config_.tactical_events &&
            WaitForSingleObject(process_,0)==WAIT_TIMEOUT;
    }
    void receive(void *out, size_t expected, DWORD timeout,bool starting=false) {
        size_t size{};
        DWORD result = mailbox_.receive(out,expected,size,true,timeout,process_);
        if (result != WAIT_OBJECT_0 || size != expected) {
            DWORD code{}; GetExitCodeProcess(process_,&code);
            auto detail=std::string(starting ? "Packaged game first frame failed" : "Packaged game frame failed") +
                ": pid=" + std::to_string(pid) + " wait=" + std::to_string(result) +
                " bytes=" + std::to_string(size) + " exit=" + std::to_string(code)+diagnostics_.failure();
            if (result==WAIT_TIMEOUT)
                throw EngineTimeout(starting,detail);
            if (starting && result==WAIT_OBJECT_0+1 && code!=STILL_ACTIVE)
                throw PackagedStartupExit(detail);
            throw std::runtime_error(detail);
        }
    }
    void send(const void *data,size_t size) {
        check(mailbox_.send(data,size,false),"Packaged game request was not accepted");
    }
    void read_frame(Packet &out,DWORD timeout) {
        receive(&out,frame_bytes(),timeout);
    }
    Packet begin(int p1, int p2, uint32_t seed, bool restart) {
        Packet frame{};
        if (restart) {
            std::array<uint8_t,6> command{uint8_t(p1),uint8_t(p2)};
            std::memcpy(command.data()+2,&seed,sizeof(seed));
            waiting_for_next_ = false;
            reward_mailbox_.reset();
            tactical_mailbox_.reset();
            send(command.data(),command.size()); receive(&frame,frame_bytes(),150000,true);
        } else {
            std::array<char,8+sizeof(FusionWire)> initial{};
            const auto bytes=frame_bytes();
            receive(initial.data(),8+bytes,150000,true);
            const char *magic=config_.duel ? "FLDUEL1" : config_.fusion ? "FLGAME4" : config_.combat ? "FLGAME3" : "FLGAME2";
            check(std::memcmp(initial.data(),magic,8)==0,"Incorrect packaged game protocol");
            std::memcpy(&frame,initial.data()+8,bytes);
        }
        return frame;
    }
    void read_rewards(Frame &frame) {
        if(config_.fusion) {
            object_mailbox_.read(frame.update,frame.object_list);
            if (!frame.terminal) frame.policy_objects_available = policy_rows_.read(frame.update,frame.policy_objects);
        }
        if (!config_.reward_events) return;
        check(reward_mailbox_.read(frame.combat_rewards) && frame.combat_rewards.update==frame.update,
              "Missing or mismatched packaged battle reward snapshot");
        frame.combat_rewards_available = true;
        if (config_.tactical_events) {
            check(tactical_mailbox_.read(frame.tactical_rewards) && frame.tactical_rewards.update==frame.update,
                  "Missing or mismatched packaged tactical reward snapshot");
            frame.tactical_rewards_available=true;
        }
    }
    void terminal() { waiting_for_next_ = true; }
};

// The PPO pool keeps its worker threads for the whole sampling batch. A worker
// is reusable only after its terminal frame has been accepted.
inline std::unique_ptr<Worker> &lane_worker() {
    thread_local std::unique_ptr<Worker> process;
    return process;
}
class Match {
    std::array<Frame,2> frames_{};
    std::array<int,2> roles_;
    StartupTiming timing_{};
    unsigned current_ = 0;
    bool restarted_ = false;
    bool combat_,fusion_,duel_;
    void decode(const Packet &packet, Frame &out) const {
        const auto &wire=packet.base;
        check(wire.terminal <= 1 && wire.round <= 3 && wire.score[0] <= 2 && wire.score[1] <= 2 &&
              (!wire.terminal || (std::max(wire.score[0],wire.score[1]) == 2 && wire.score[0] != wire.score[1])),
              "Invalid packaged game score");
        for (int s=0;s<2;++s) {
            const auto &obs=wire.observations[s];
            check(obs[0]==roles_[s] && obs[8]==roles_[1-s] &&
                  std::all_of(std::begin(obs),std::end(obs),[](float x){return std::isfinite(x);}),
                  "Invalid packaged game observation");
            const auto mask=wire.applied[s];
            check(mask<1024 && (mask&3)!=3 && (mask&12)!=12,"Illegal packaged game readback");
            std::copy_n(obs,26,out.obs[s].begin());
            out.applied[s]=mask; out.score[s]=wire.score[s]; out.hp_lost[s]=wire.hp_lost[s];
            auto read_features=[&](auto &features) {
                std::memcpy(features.data(),packet.extension.data()+s*sizeof(features),sizeof(features));
                check(std::all_of(features.begin(),features.end(),[](float v){return std::isfinite(v);}),
                      "Nonfinite observation feature in game frame");
            };
            if (fusion_) read_features(out.fusion_features[s]);
            if (combat_) {
                auto &features=out.combat_features[s];
                read_features(features);
                std::copy_n(features.begin(),out.projectiles[s].size(),out.projectiles[s].begin());
            }
        }
        out.combat_features_available=out.projectiles_available=combat_;
        out.fusion_features_available=fusion_;
        out.round=int(wire.round); out.tick=wire.tick; out.index=wire.index; out.update=wire.update;
        out.terminal=wire.terminal!=0;
        out.available_qpc=out.readback_qpc=Engine::qpc();
        if (combat_ || fusion_) {
            const auto *stock=packet.extension.data()+(fusion_ ? sizeof(out.fusion_features) : sizeof(out.combat_features));
            out.stock_seat=stock[0]; out.stock_difficulty=stock[1]; out.stock_input_type=stock[2];
            check(out.stock_seat==1 && out.stock_difficulty==3 && out.stock_input_type==1,"Invalid original COM readback");
            if (fusion_) {
                check(stock[3]==uint8_t(!out.terminal),"Invalid fusion measurement tag");
                out.fusion_measured=stock[3]!=0;
            }
        } else if(!duel_) {
            // The pinned FLGAME2 build checks all three before sending any frame.
            out.stock_seat=1; out.stock_difficulty=3; out.stock_input_type=1;
        }
    }
public:
    Match(const Config &cfg,int p1,int p2,uint32_t seed): roles_{p1,p2},combat_(cfg.combat),fusion_(cfg.fusion),duel_(cfg.duel) {
        const auto begin=Engine::qpc();
        auto &worker=lane_worker();
        try {
            restarted_=worker && worker->reusable(cfg);
            std::optional<ColdStartPermit> cold;
            if (!restarted_) {
                worker.reset();
                cold.emplace();
                worker=std::make_unique<Worker>(cfg,p1,p2,seed);
            }
            const auto first=worker->begin(p1,p2,seed,restarted_);
            check(!first.base.index && !first.base.round && !first.base.terminal && !first.base.score[0] && !first.base.score[1],
                  "Packaged game did not reset");
            decode(first,frames_[0]);
            worker->read_rewards(frames_[0]);
            timing_.first_frame_seconds=double(frame().available_qpc-begin)/Engine::frequency();
        } catch (...) { worker.reset(); throw; }
    }
    ~Match() { if (!frame().terminal) lane_worker().reset(); }
    const Frame &frame() const {return frames_[current_];}
    const StartupTiming &startup_timing() const {return timing_;}
    const char *transport() const {return duel_ ? "flduel1-shm" : fusion_ ? "flgame4-worker-shm" : combat_ ? "flgame3-worker-shm" : "flgame2-worker-shm";}
    bool hot_restart() const {return restarted_;}
    DWORD host_pid() const {return lane_worker()->pid;}
    template<class AfterSubmit> const Frame &step(uint16_t p1,uint16_t p2,AfterSubmit after_submit) {
        auto &before=frame();
        check(!before.terminal && (duel_ || !p2),"Packaged stock game requires original CPU in P2");
        auto &worker=*lane_worker();
        const std::array<uint16_t,2> submitted{p1,p2};
        worker.send(submitted.data(),duel_?sizeof(submitted):sizeof(p1));
        after_submit();
        Packet incoming;
        worker.read_frame(incoming,30000);
        auto &out=frames_[current_^1u];
        decode(incoming,out);
        worker.read_rewards(out);
        check(out.index==before.index+1 && out.update>before.update && out.applied[0]==p1 &&
              out.round>=before.round && out.score[0]>=before.score[0] && out.score[1]>=before.score[1] &&
              out.hp_lost[0]>=before.hp_lost[0] && out.hp_lost[1]>=before.hp_lost[1],"Packaged game frame discontinuity");
        out.elapsed=out.update-before.update;
        check(!duel_ || out.applied[1]==p2,"Duel P2 input readback mismatch");
        current_^=1u;
        if(out.terminal) worker.terminal();
        return out;
    }
};
} // namespace fightlab::packaged
