#pragma once

#include "../strategy/battle_commands.hpp"
#include "../strategy/input_delay.hpp"
#include "../strategy/legacy_model_output.hpp"
#include "../strategy/battle_observation.hpp"
#include "../strategy/public_action_feedback.hpp"
#include "cognition_bundle.hpp"
#include <objbase.h>
#include <fstream>

namespace fightlab::hisoutensoku::player {
namespace s = strategy;
namespace fs = std::filesystem;

inline std::string new_match_id() {
    GUID id{};
    if (FAILED(CoCreateGuid(&id))) throw std::runtime_error("Cannot allocate player match ID");
    wchar_t guid[40]{};
    if (!StringFromGUID2(id, guid, int(std::size(guid)))) throw std::runtime_error("Cannot format player match ID");
    const std::wstring value(guid);
    return "local-" + std::string(value.begin()+1, value.end()-1);
}

inline fs::path storage(const fs::path& module) {
    if (GetEnvironmentVariableW(L"SOKU_PRACTICE_DESKTOP", nullptr, 0)) return module/"probe-memory";
    wchar_t path[32768]{};
    const auto size = GetEnvironmentVariableW(L"LOCALAPPDATA", path, DWORD(std::size(path)));
    if (!size || size >= std::size(path)) throw std::runtime_error("Missing local player storage");
    return fs::path(path)/"FightLab"/"Hisoutensoku"/"cognition-v1";
}

inline std::string declared_opponent() {
    if (GetEnvironmentVariableW(L"SOKU_PRACTICE_DESKTOP",nullptr,0)) return {};
    wchar_t name[129]{};
    const auto count=GetEnvironmentVariableW(L"FIGHTLAB_PLAYER_OPPONENT_ID",name,DWORD(std::size(name)));
    if(!count || count>=std::size(name)) return {};
    const auto bytes=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,name,int(count),nullptr,0,nullptr,nullptr);
    if(bytes<=0) return {};
    std::string id(bytes,'\0');
    if(!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,name,int(count),id.data(),bytes,nullptr,nullptr) ||
       !s::valid_battle_identity(id)) return {};
    return "local-profile:"+id;
}

class Port final : public s::BattlePort {
    BattleCommands menu_;
    const competitive::Model* actor_;
    s::MoveId proposal_;
    const s::BattleFrame& other_;
    std::uint16_t& queue_;
public:
    Port(const s::CommandSequenceModel::Snapshot* model, s::MoveId proposal,
         const s::BattleFrame& other, std::uint16_t& queue,const competitive::Model* actor)
        :menu_(model),actor_(actor),proposal_(proposal),other_(other),queue_(queue) {}
    s::ActionStageFeedback action_feedback(const s::BattleFrame& previous,const s::BattleFrame& current,s::MoveId) const override {
        return public_action_feedback(previous,current);
    }
    std::shared_ptr<const s::BattleModelOutput> model_predictions(const s::BattleFrame& frame,const std::vector<s::MoveId>& legal) const override {
        return actor_?legacy_model_output(*actor_,actor_->file_sha256,frame,legal):nullptr;
    }
    std::vector<s::BattleCommand> commands(const s::BattleFrame& frame,const s::BattlePercept& percept,
                                          const s::CommandSequence& recent) override {
        return menu_.commands(frame,percept,recent,proposal_);
    }
    std::vector<s::MoveId> enemy_phases(const s::BattleFrame&) override {return exchange::legal_replies();}
    bool legal(const s::BattleFrame&,s::MoveId key) const override {return exchange::legal_physical(key);}
    std::optional<s::MoveId> input_family(const s::BattleFrame& frame,const s::CommandSequence& seq) const override {
        return hisoutensoku::input_family(frame,seq);
    }
    std::optional<s::BattleFrame> other_training_view(const s::BattleFrame&) const override {return other_;}
    void apply(s::MoveId key) override {
        if (!exchange::legal_physical(key)) throw std::logic_error("Invalid planned player input");
        queue_ = static_cast<std::uint16_t>(key);
    }
};

class Controller {
    fs::path store_;
    s::BattleJournal journal_;
    s::BattleReasoner reasoner_;
    std::shared_ptr<const s::CommandSequenceModel::Snapshot> sequences_;
    std::unique_ptr<s::BattleLoop> loop_;
    std::string match_;
    bool trace_{},round3_{};
public:
    unsigned decisions{}, overrides{}, receipts{}, mismatches{}, failures{}, completed_matches{};
    std::uint16_t requested_input{};
    explicit Controller(const fs::path& module) :store_(storage(module)),journal_(store_/"completed",exchange::schema) {
        const auto data=module/bundle;
        if (!fs::is_regular_file(data/"battle-contract.bin") ||
            s::BattleJournal(data,exchange::schema).restore(reasoner_)!=13)
            throw std::runtime_error("Incomplete frozen cognition journal");
        sequences_=load_sequences(data/"sequence-model.bin");
        if (sequences_->match_count()!=190) throw std::runtime_error("Invalid command archive");
        journal_.restore(reasoner_);
        wchar_t flag[2]{};
        trace_=GetEnvironmentVariableW(L"FIGHTLAB_PLAYER_TRACE",flag,2)==1 && flag[0]==L'1';
    }
    void begin() {
        abort();
        s::BattleLoopConfig cfg;
        cfg.input_delay=ai_input_delay;
        wchar_t round3[2]{};
        round3_=GetEnvironmentVariableW(L"FIGHTLAB_ROUND3",round3,2)==1 && round3[0]==L'1';
        if(round3_){
            cfg.execution_aware_search=true;cfg.allow_model_fallback=true;
            cfg.empirical_onset_backoff=true;cfg.world_confidence_gate=true;
        }
        cfg.foreground={2,512,2,1,10};cfg.background={3,1024,2,1,12};cfg.future_positions=1;
        cfg.controlled_seat=s::BattleSeat::second;
        cfg.self_player_id="fightlab-local-p2";
        cfg.training_decoder=hisoutensoku::training_family;
        match_=new_match_id();
        if (trace_) {
            auto dir=store_/"traces";
            // The private probe removes its session directory at exit. An explicit
            // trace directory keeps this run's evidence without touching the player install.
            if(GetEnvironmentVariableW(L"SOKU_PRACTICE_DESKTOP",nullptr,0))
                if(const auto* probe=_wgetenv(L"FIGHTLAB_PLAYER_PROBE_TRACE_DIR")){
                    const fs::path location(probe);
                    if(!location.is_absolute())throw std::invalid_argument("probe trace directory must be absolute");
                    dir=location;
                }
            fs::create_directories(dir);
            cfg.decision_sink=std::make_shared<s::BattleDecisionJournal>(dir/(match_+".jsonl"));
        }
        loop_=std::make_unique<s::BattleLoop>(reasoner_,cfg,&journal_);
        // Character selection is not a human identity.
        loop_->begin_match(match_,declared_opponent());
    }
    void abort() {
        if (loop_) {loop_->abort_match();loop_.reset();}
    }
    void withdraw() {if(loop_) loop_->withdraw_idle();}
    void grant(s::IdleWorker::Clock::time_point deadline) {if(loop_) loop_->grant_idle(deadline);}
    bool step(std::uint64_t tick,std::uint64_t round,const std::array<soku_sure::Base,2>& bases,
              const fightlab_fusion::Wire* fusion,const soku_list::Frame* objects,
              std::optional<s::MoveId> p1_readback,std::optional<s::MoveId> p2_readback,
              bool terminal,std::uint16_t proposal,std::uint16_t& queue,const competitive::Model* actor=nullptr) {
        if (!loop_) return false;
        const auto view=[&](unsigned seat,std::optional<s::MoveId> ack) {
            s::BattleObservationStamp stamp{match_,"hisoutensoku-local-vs",static_cast<s::BattleSeat>(seat),round,tick};
            return make_public_observation(bases[seat],fusion?&(*fusion)[seat]:nullptr,objects,std::move(stamp),
                                           ack,ack?std::optional<std::uint64_t>(tick):std::nullopt,terminal,!terminal,false,round3_);
        };
        const auto self=view(1,p2_readback),other=view(0,p1_readback);
        Port port(sequences_.get(),proposal,other,queue,actor);
        auto result=loop_->step(self,port);
        if (result.decision) ++decisions;
        if (result.execution) {
            requested_input=static_cast<std::uint16_t>(result.execution->requested_input);
            if(requested_input!=proposal)++overrides;
        }
        if (result.ack && result.ack->known) {++receipts;if(!result.ack->matched) ++mismatches;}
        if (terminal) {
            if(result.committed) ++completed_matches;
            if(!result.capture_error.empty()) ++failures;
            loop_.reset();
        }
        return true;
    }
};
} // namespace fightlab::hisoutensoku::player
