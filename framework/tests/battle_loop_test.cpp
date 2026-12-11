#include "strategy/battle_loop.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace fightlab::strategy;
using namespace std::chrono_literals;
namespace fs=std::filesystem;
void require(bool ok,const char* message) {if(!ok)throw std::runtime_error(message);}
struct Folder {
    fs::path root;
    Folder() {
        auto n=IdleWorker::Clock::now().time_since_epoch().count();
        do {root=fs::temp_directory_path()/("fightlab-deliberation-test-"+std::to_string(n++));}
        while(!fs::create_directory(root));
    }
    ~Folder(){std::error_code ec;fs::remove_all(root,ec);}
};
BattleFrame frame(unsigned t) {
    BattleFrame f;
    f.tick=t;f.self={5,0,0,0,.45,0,.9,.8,1};f.foe={5,0,0,0,.55,0,.9,.8,-1};
    f.acknowledged=t!=0;return f;
}
struct Port:BattlePort {
    std::vector<MoveId> sent;
    bool grant=false,fail=false;
    std::vector<BattleCommand> commands(const BattleFrame&,const BattlePercept&,const CommandSequence&) override {
        return {{0,{7,7,7,7}},{1,{7,9,0,8}}};
    }
    std::vector<MoveId> enemy_phases(const BattleFrame&) override {return {0,1};}
    void apply(MoveId command) override {
        if (fail) throw std::runtime_error("transport failure");
        sent.push_back(command);
    }
    std::optional<IdleWorker::Clock::time_point> idle_deadline() const override {
        return grant ? std::optional<IdleWorker::Clock::time_point>(IdleWorker::Clock::now()+50ms) : std::nullopt;
    }
};
void learn(BattleReasoner& reasoner) {
    for(unsigned game=0;game<4;++game) {
        std::vector<BattleExperience> rows;
        auto f=frame(4),g=frame(3);
        for(unsigned motion:{0u,1u}) for(MoveId phase:{0u,1u}) for(MoveId own:{0u,1u}) for(MoveId reply:{0u,1u}) {
            f.foe.phase=phase;f.foe.action=phase;g.foe.phase=phase;g.foe.action=phase;
            auto before=perceive_battle(f,motion?&g:nullptr);
            auto h=f;h.tick+=4;h.foe.phase=reply;h.foe.action=reply;
            if (own) h.foe.hp-=.2; else h.self.hp-=.2;
            auto previous=h;--previous.tick;
            auto after=perceive_battle(h,&previous);
            rows.push_back({0,rows.size()*4,before,after,own,reply,battle_exchange(before,after),false,true});
        }
        reasoner.observe_match("archive-"+std::to_string(game),"historical-player",true,rows);
    }
}
BattleLoopConfig config() {
    BattleLoopConfig cfg;
    cfg.foreground={2,2048,0,1,96};cfg.background={3,8192,0,1,96};
    cfg.interrupt_on_surprise=false;cfg.reserve={};
    return cfg;
}
void real_feedback_drives_the_following_decision() {
    Folder folder;BattleJournal journal(folder.root,"physical-four-v1");
    BattleReasoner bank;learn(bank);BattleLoop loop(bank,config(),&journal);Port port;
    loop.begin_match("game-one","same-controller");auto f=frame(0);
    auto opening=loop.step(f,port);
    const auto& d=*opening.decision;
    require(d.base_inputs==CommandSequence({7,7,7,7}) && d.incumbent==0 && d.search_family==1 &&
            d.chosen==1 && std::string(d.selection_mode())=="search","proposal, search choice and final executor action lost their identities");
    require(d.query && d.perception.distance>.09 && d.perception.distance<.11 && !d.perception.motion_known,
            "decision did not perceive this actual origin");
    require(d.reasoning.forecast.prior_matches==4 && d.reasoning.forecast.named_matches==0 &&
            !d.reasoning.forecast.sources.empty() && d.reasoning.forecast.moves.size()==2,
            "historical recall must supply sourced rival hypotheses");
    require(d.reasoning.depth==2 && d.reasoning.modeled_branches && d.incumbent==0 && d.chosen==1 &&
            d.inputs==CommandSequence({7,9,0,8}) && opening.execution->input==7 && port.sent.size()==1,
            "simulated alternatives did not drive physical execution");
    auto duplicate=loop.step(f,port);
    require(duplicate.duplicate && !duplicate.execution && port.sent.size()==1,"duplicate observation sent a second command");
    for(unsigned t=1;t<=8;++t) {
        f=frame(t);f.applied=port.sent.back();
        if(t>=2){f.foe.phase=1;f.foe.action=300;f.foe.action_frame=t-2;}
        if(t>=4)f.self.hp=.8;
        if(t==8)f.terminal=true;
        auto result=loop.step(f,port);
        require(result.ack && result.ack->matched,"actual physical acknowledgement lost");
        if(t<4) require(result.execution->input==d.inputs[t] && !result.reflection,"sequence shifted by one update");
        if(t==4) {
            auto& r=*result.reflection;
            require(r.decision_id==d.id && r.complete_window && r.forecast_resolved && r.actual_reply==1 &&
                    r.experience_recorded && r.utility_error && *r.utility_error<-.1 && r.probability_after>r.probability_before,
                    "real observed reply and damage did not correct the forecast");
            require(result.decision && result.decision->last_reflection_id==d.id && result.decision->prior_reflections==1 &&
                    result.decision->query->innovations.back().actual==1 && result.decision->query->recent_replies.back()==1,
                    "next decision was disconnected from its predecessor's reflection");
        }
        if(t==8)require(result.finished && result.committed && !result.execution,"terminal feedback did not commit once");
    }
    require(loop.step(f,port).duplicate && bank.freeze()->match_count()==5,"duplicate terminal counted twice");
    BattleReasoner restarted;
    require(journal.restore(restarted)==1 && journal.restore(restarted)==0,"real complete match failed to survive restart");
    BattleQuery q=*d.query;
    require(restarted.freeze()->predict(q).named_matches==1,"restored memory lost the opponent identity");
    q.opponent_id="new-controller";
    require(restarted.freeze()->predict(q).named_matches==0,"a different opponent inherited personal experience");
}
void delayed_keys_follow_continuous_holds() {
    struct SequencePort : Port {
        std::vector<BattleCommand> commands(const BattleFrame&,const BattlePercept&,const CommandSequence&) override {
            return {{1,{3,3,1,1}}};
        }
    } port;
    auto cfg=config();
    cfg.strategic_play=false;
    cfg.input_delay={200ms,0ms,60};
    BattleReasoner bank;
    BattleLoop loop(bank,cfg);
    loop.begin_match("delayed","rival");
    for(unsigned t=0;t<=28;++t) {
        auto f=frame(t);
        if(t)f.applied=port.sent.back();
        auto result=loop.step(f,port);
        if(t) {
            require(result.ack && result.ack->matched,"delayed physical readback did not match");
            require(f.applied==(t<12?0:1),"continuous hold or cancelled tap arrived at the wrong update");
            require(result.ack->expected==f.applied,"readback checked against intent instead of physical submission");
        }
        require(bool(result.decision)==(t%4==0),"input delay stalled the planning cadence");
        require(loop.step(f,port).duplicate && port.sent.size()==t+1,"duplicate advanced the delay queue");
        if(t && t%4==0)require(result.reflection && !result.reflection->experience_recorded &&
                               result.reflection->end_reason=="delayed_input_path","learned an unexecuted command");
    }
    auto restarted=frame(40);restarted.round=1;
    require(loop.step(restarted,port).execution->input==0,"buffered keys crossed a round boundary");
    loop.abort_match();
    loop.begin_match("new-match","rival");
    require(loop.step(frame(0),port).execution->input==0,"aborted match left pending input");
    DigitalInputDelay exact({200ms,0ms,60});
    for(unsigned t=0;t<11;++t)require(exact.sample(0,t,3)==0,"early delivery");
    require(exact.sample(0,11,1)==1,"tap cancelled on the last update before delivery should stay released");
    require(exact.sample(0,12,0)==0,"release acquired an extra frame of latency");
    DigitalInputDelay releases({0ms,50ms,60});
    require(releases.sample(0,0,3)==3 && releases.sample(0,1,0)==3 && releases.sample(0,2,1)==3 &&
            releases.sample(0,3,1)==1,"separate release timing or cancellation of a pending release failed");
}
void mismatch_gap_abort_and_send_failure() {
    BattleReasoner bank;learn(bank);BattleLoop loop(bank,config());Port port;
    loop.begin_match("interrupted","rival");
    auto a=loop.step(frame(0),port);auto f=frame(1);f.applied=123;
    auto mismatch=loop.step(f,port);
    require(mismatch.ack && !mismatch.ack->matched && mismatch.reflection && !mismatch.reflection->experience_recorded &&
            !mismatch.reflection->calibration_updated && mismatch.decision && mismatch.decision->id!=a.decision->id,
            "mismatched physical input contaminated a decision");
    f=frame(90);f.round=1;f.applied=port.sent.back();auto next=loop.step(f,port);
    require(next.decision && next.decision->recent_replies.empty() && !next.decision->perception.motion_known &&
            !next.reflection->utility_observed,"round transition created an invented outcome");
    loop.abort_match();require(bank.freeze()->match_count()==4,"aborted round entered long-term memory");
    loop.begin_match("broken-transport","rival");port.fail=true;
    bool failed=false;try {loop.step(frame(0),port);} catch(const std::runtime_error&){failed=true;}
    require(failed,"transport failure not propagated");port.fail=false;
    require(loop.step(frame(0),port).duplicate,"ambiguous same-frame send was automatically retried");
    loop.abort_match();
}
void projects_only_deliverable_buttons_and_handles_model_failure() {
    struct ProjectedPort : Port {
        bool reject_menu{};
        std::vector<BattleCommand> commands(const BattleFrame&,const BattlePercept&,const CommandSequence&) override {
            if(reject_menu)return {{2,{999,999,999,999}}};
            return {{1,{1,1,1,1}},{0,{0,0,0,0}}};
        }
        std::optional<MoveId> input_family(const BattleFrame&,const CommandSequence& sequence) const override {
            return sequence.back();
        }
        std::shared_ptr<const BattleModelOutput> model_predictions(const BattleFrame&,const std::vector<MoveId>&) const override {
            throw std::runtime_error("bad optional head output");
        }
        bool legal(const BattleFrame&,MoveId key) const override {return key<=1;}
    } port;
    auto cfg=config();cfg.execution_aware_search=true;cfg.allow_model_fallback=true;
    cfg.input_delay={200ms,0ms,60};cfg.strategic_play=false;cfg.foreground_time={};
    BattleReasoner bank;BattleLoop loop(bank,cfg);
    loop.begin_match("input-projection","rival");
    for(unsigned tick=0;tick<=12;++tick){
        auto now=frame(tick);if(tick)now.applied=port.sent.back();
        auto result=loop.step(now,port);
        if(tick==0)require(result.decision && result.decision->model_fallback=="bad optional head output" &&
            result.decision->inputs==CommandSequence(4,1) && result.decision->query->own==CommandSequence{0} &&
            result.decision->expected_inputs==CommandSequence(4,0),"projected menu must keep intended hold while scoring real neutral");
        if(tick==4)require(result.reflection && result.reflection->chosen==0 && result.reflection->complete_window &&
            result.reflection->experience_recorded,"could not attribute the confirmed physical neutral window");
        if(tick==8)require(result.decision && result.decision->base_expected_inputs==CommandSequence({0,0,0,1}),
            "preview did not inherit the live per-button timer");
    }
    port.reject_menu=true;
    auto boundary=frame(20);boundary.round=1;
    auto fallback=loop.step(boundary,port);
    require(!fallback.decision && !fallback.fallback_reason.empty() && fallback.execution->input==0 &&
        loop.step(boundary,port).duplicate,"illegal command failed to send exactly one legal fallback");
    port.reject_menu=false;
    auto next=frame(21);next.round=1;next.applied=0;
    require(loop.step(next,port).decision.has_value(),"valid model-free decision could not resume after fallback");
}
void independent_release_cannot_submit_opposing_directions() {
    struct Directions : Port {
        std::vector<BattleCommand> commands(const BattleFrame& f,const BattlePercept&,const CommandSequence&) override {
            const MoveId key=f.tick<4?1:2;
            return {{key,CommandSequence(4,key)}};
        }
        bool legal(const BattleFrame&,MoveId key) const override {return key!=3;}
    } port;
    auto cfg=config();cfg.input_delay={0ms,50ms,60};cfg.allow_model_fallback=true;cfg.strategic_play=false;
    BattleReasoner bank;BattleLoop loop(bank,cfg);loop.begin_match("release-conflict","rival");
    for(unsigned i=0;i<=5;++i){
        auto f=frame(i);if(i)f.applied=port.sent.back();
        auto result=loop.step(f,port);
        require(port.sent.back()!=3,"both opposing directions reached the game");
        if(i==4)require(port.sent.back()==0 && !result.fallback_reason.empty(),"release overlap did not fall back");
        if(i==5)require(port.sent.back()==2,"legal direction failed to resume after release conflict");
    }
}
void store_rejects_corruption() {
    Folder folder;BattleJournal journal(folder.root,"schema");
    auto p=perceive_battle(frame(0));
    BattleMatch m{"real-game","rival",{{0,0,p,p,0,1,0.,true,true}}};
    require(journal.commit(m) && !journal.commit(m),"immutable match retry failed");
    auto changed=m;changed.rows[0].reply=9;bool conflict=false;
    try {journal.commit(changed);} catch(const std::exception&){conflict=true;}
    require(conflict,"a different trial replaced the same match ID");
    BattleReasoner b;require(journal.restore(b)==1,"valid source was damaged by a conflicting save");
    for(const auto& entry:fs::directory_iterator(folder.root)) if(entry.path().extension()==".flbm") {
        std::ofstream corrupt(entry.path(),std::ios::binary|std::ios::app);corrupt.put('x');
    }
    bool rejected=false;try {journal.restore(b);} catch(const std::exception&){rejected=true;}
    require(rejected,"a damaged experience record was accepted");
}
void same_match_both_seats_survive_a_durable_retry() {
    struct TwoSeats : Port {
        std::vector<MoveId> enemy_phases(const BattleFrame&) override {return {1,2};}
        std::optional<BattleFrame> other_training_view(const BattleFrame& own) const override {
            auto other=own;std::swap(other.self,other.foe);other.applied=42;
            other.public_view=make_battle_public_view({"one-source","raw-p1",BattleSeat::first,other.round,other.tick});
            return other;
        }
    } port;
    Folder tmp;auto path=tmp.root/"memory";
    {std::ofstream blocked(path);blocked<<"temporary publication failure";}
    BattleJournal journal(path,"two-seats");BattleReasoner model;
    auto cfg=config();cfg.foreground_time={};cfg.background.depth=0;cfg.strategic_play=false;
    cfg.controlled_seat=BattleSeat::second;cfg.self_player_id="player-p2";
    cfg.training_decoder=[](const BattleTemporalState& state,int facing,const std::vector<MoveId>& keys)->std::optional<MoveId>{
        if(keys.size()!=4 || facing!=state.self.facing)return {};
        return keys.front()==42?MoveId{9}:MoveId{0};
    };
    BattleLoop loop(model,cfg,&journal);loop.begin_match("one-source","player-p1");BattleFrame f;
    for(unsigned t=0;t<=4;++t){
        f=frame(t);if(t){f.applied=port.sent.back();f.self.phase=f.self.action=1;f.foe.phase=f.foe.action=2;}
        f.terminal=t==4;
        f.public_view=make_battle_public_view({"one-source","raw-p2",BattleSeat::second,f.round,f.tick});
        if(t<4){loop.step(f,port);continue;}
        bool interrupted=false;try{loop.step(f,port);}catch(const fs::filesystem_error&){interrupted=true;}
        require(interrupted && model.freeze()->match_count()==0,"failed journal publication exposed partial seat learning");
    }
    fs::remove(path);
    auto retry=loop.step(f,port);
    require(retry.duplicate && retry.committed && retry.finished,"terminal retry lost the original two-seat batch");
    require(!loop.step(f,port).committed,"completed terminal published twice");
    BattleReasoner restarted;
    require(journal.restore(restarted)==1 && journal.restore(restarted)==0,"bilateral durable source was counted twice on restart");
    auto snapshot=restarted.freeze();
    require(snapshot->match_count()==1 && snapshot->action_options()->match_count()==1 && snapshot->learned_world()->match_count()==1 &&
            restarted.freeze_for_match("one-source")->match_count()==0,"one game became two independent sources");
    BattleQuery q;q.percept=perceive_battle(frame(0));q.enemy={1,2};
    for(const auto& [player,reply]:std::vector<std::pair<std::string,MoveId>>{{"player-p1",2},{"player-p2",1}}){
        q.opponent_id=player;auto predicted=snapshot->predict(q);
        require(predicted.named_matches==1 && predicted.prior_matches==0 && predicted.sources.size()==1 &&
                predicted.sources[0].match_id=="one-source" && predicted.sources[0].opponent_id==player &&
                predicted.sources[0].samples==1 && predicted.moves.front().move==reply &&
                predicted.moves.front().probability==1.,"the mirrored seat or duplicate self windows contaminated named recall");
    }
    q.personalize_opponent=false;auto population=snapshot->predict(q);
    require(population.named_matches==0 && population.prior_matches==1 && population.sources.size()==1 &&
            population.sources[0].samples==2 && population.moves.front().probability==.5,"bilateral pooled learning lost a lane or doubled independent support");
}
void frozen_evaluation_keeps_only_within_match_feedback() {
    Folder tmp;BattleJournal journal(tmp.root/"frozen","evaluation");BattleReasoner model;
    auto cfg=config();cfg.learn_completed_matches=false;cfg.strategic_play=false;cfg.background.depth=0;cfg.foreground_time={};
    BattleLoop loop(model,cfg,&journal);Port port;
    for(unsigned replay=0;replay<2;++replay){
        loop.begin_match("holdout","opponent");
        for(unsigned t=0;t<=8;++t){
            auto f=frame(t);if(t)f.applied=port.sent.back();f.terminal=t==8;
            auto result=loop.step(f,port);
            if(t==4)require(result.reflection && result.reflection->experience_recorded && result.decision &&
                result.decision->prior_reflections==1,"frozen evaluation lost current-match feedback");
            if(t==8)require(result.finished && !result.committed,"holdout was committed");
        }
    }
    require(model.freeze()->match_count()==0 && !fs::exists(journal.directory()),"evaluation wrote a cross-match source");
}
}
int main() try {
    delayed_keys_follow_continuous_holds();
    projects_only_deliverable_buttons_and_handles_model_failure();
    independent_release_cannot_submit_opposing_directions();
    real_feedback_drives_the_following_decision();mismatch_gap_abort_and_send_failure();store_rejects_corruption();
    same_match_both_seats_survive_a_durable_retry();
    frozen_evaluation_keeps_only_within_match_feedback();
    std::cout<<"Battle perception, recall, inference, rollout, choice, applied inputs and reflection verified\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
