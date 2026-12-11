#include "strategy/battle_reasoning.hpp"
#include "strategy/idle_worker.hpp"
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace fightlab::strategy;
using namespace std::chrono_literals;
void require(bool yes,const char* msg){if(!yes)throw std::runtime_error(msg);}
bool close(double a,double b){return std::abs(a-b)<1e-9;}
BattlePercept position(unsigned coarse,unsigned detail){BattlePercept p;p.coarse=coarse;p.detail=detail;p.self_hp=p.foe_hp=1.;return p;}
BattleExperience record(unsigned tick,BattlePercept before,BattlePercept after,MoveId own,MoveId reply,double value,bool terminal,bool first){
    return {1,tick,before,after,own,reply,value,terminal,first};
}
double probability(const BattleForecast& f,MoveId move){for(auto p:f.moves)if(p.move==move)return p.probability;return 0.;}
const BattleCandidate& value(const BattleReasoning& result,MoveId move){
    for(const auto& c:result.candidates)if(c.command==move)return c;
    throw std::runtime_error("missing root candidate");
}

std::vector<BattleExperience> additive_game(){
    const auto begin=position(1,1),end=position(3,8);
    std::vector<BattleExperience> rows;
    for(MoveId command:{10u,20u,30u})for(MoveId reply:{1u,2u})for(MoveId next:{41u,42u})for(MoveId foe:{7u,8u}){
        auto middle=position(2,command);
        const double immediate=command==10?.7:command==20?.2:-.4;
        const double follow=command==10?-.6:command==20?.4:.7;
        rows.push_back(record(unsigned(rows.size()*4),begin,middle,command,reply,immediate,false,true));
        rows.push_back(record(unsigned(rows.size()*4),middle,end,next,foe,follow-(next==42?.1:0.),true,false));
    }
    return rows;
}
BattleQuery root(){return {position(1,1),"live",{},{},{10,20,30},{1,2},30};}
void external_model_heads(){
    auto frozen=BattleReasoner().freeze();
    auto q=root();q.strategic_play=true;
    auto output=std::make_shared<BattleModelOutput>();
    output->generation="frozen-test";output->provider="contract-fixture";output->horizon=4;
    output->policy_head={true,true,{}};output->policy={{20,1.}};
    output->reply_head=output->value_head=output->onset_head={true,true,"heldout-fixture"};
    for(auto command:q.own){
        output->replies.push_back({command,1,1.});
        const auto v=command==20?.8:-.8;
        output->values.push_back({command,1,v,v,1.});
        output->onsets.push_back({command,700,2,.9});
        output->onsets.push_back({command,{},0,.1});
    }
    q.model=output;
    auto r=frozen->think(q,{1,128,0,1});
    require(r.choice==20 && r.candidates.size()==3 && r.candidates[1].command==20 &&
        close(value(r,20).lower,.8) && close(probability(r.forecast,1),1.),"model did not steer root order, joint utility and conditional reply");
    require(close(probability(frozen->predict_command(q,20),1),1.),"post-decision model forecast diverges from planned forecast");
    auto prefix=r.onsets.front().assess_prefix({true,{},0},2);
    require(prefix && close(prefix->probability_upper,.1),"timed model onset failed to reach the commitment interruption criterion");
    output->value_head.runtime_enabled=false;output->onset_head.trained=false;
    auto fallback=frozen->think(q,{1,128,0,1});
    require(fallback.choice==q.incumbent && fallback.onsets.front().moves.empty(),"disabled heads changed a decision");
    output->policy.push_back({90,0.});
    bool refused=false;try{frozen->think(q,{1,128,0,1});}catch(const std::invalid_argument&){refused=true;}
    require(refused,"illegal model token bypassed executable menu");
}
void additive_and_budget(){
    {
        BattleReasoner memory;memory.observe_match("source","player",true,additive_game());
        auto snap=memory.freeze();auto q=root();q.strategic_play=true;q.opponent_forecasting=false;
        auto anonymous=snap->think(q,{1,300,0,1});
        require(anonymous.forecast.unknown_mass==1. && anonymous.intent.intents.empty(),"disabled opponent expert emitted an informed forecast");
        for(const auto& p:anonymous.forecast.moves)require(p.probability==0.,"planning-only proposal counted as measured probability");
        q.opponent_forecasting=true;q.world_rollouts=false;
        auto blind=snap->think(q,{2,300,0,1});
        require(blind.states.empty() && blind.branches.empty() && blind.observed_branches==0 &&
                blind.forecast.unknown_mass<1., "disabling rollouts must remove successors while preserving observable opponent belief");
    }
    BattleReasoner reasoner;const auto cold=reasoner.freeze();auto rows=additive_game();
    require(!reasoner.observe_match("current","live",false,rows) && cold==reasoner.freeze(),"incomplete game entered memory");
    reasoner.observe_match("h","archive-human",true,rows);reasoner.observe_match("n","live",true,rows);
    auto s=reasoner.freeze();require(s->match_count()==2 && s!=cold && s==reasoner.freeze(),"frozen memory version");
    require(!reasoner.observe_match("n","live",true,rows),"duplicate source counted twice");
    auto invalid=rows;invalid.front().before.self_action=12;
    bool conflict=false;try{reasoner.observe_match("n","live",true,invalid);}catch(const std::invalid_argument&){conflict=true;}
    require(conflict && s==reasoner.freeze(),"conflicting duplicate altered the memory");
    auto q=root();std::vector<unsigned> layers;
    auto r=s->think(q,{2,300,0,2},{},[&](const BattleReasoning& layer){layers.push_back(layer.depth);});
    require(r.choice==20 && r.depth==2 && layers==std::vector<unsigned>({1,2}),"publish complete additive search layers");
    require(close(value(r,10).lower,.1) && close(value(r,20).lower,.6) && close(value(r,30).upper,.3),
            "total expected net exchange must include both four-update windows");
    require(close(value(r,10).immediate_lower,.7) && close(value(r,10).immediate_coverage,1.),"one-window prediction lost at deeper search");
    require(r.forecast.sources.size()==2 && r.forecast.named_matches==1 && r.forecast.prior_matches==1,
            "named opponent and historical prior must expose separate source matches");
    bool linked=false;
    for(const auto& b:r.branches)if(b.ply==2 && b.parent){const auto& p=r.branches.at(*b.parent);
        linked|=p.ply==1 && p.next_detail==b.detail && !b.source_match.empty();}
    require(linked && r.likely_successors.size()==3 && r.likely_successors[0].successor.has_value(),"no witnessed multistep route or next observation");
    auto narrow=s->think(q,{1,300,1,2});
    require(close(value(narrow,20).coverage,.5) && value(narrow,20).upper-value(narrow,20).lower>.99 && narrow.choice==30,
            "a pruned enemy hypothesis lost its unknown utility interval");
    auto limited=s->think(q,{2,7,0,2});
    require(limited.depth==1 && limited.choice==10 && limited.budget_exhausted && limited.joint_evaluations==7,
            "incomplete deeper layer biased a choice");
    q.own.push_back(99);auto missing=s->think(q,{2,400,0,2});
    require(value(missing,99).coverage==0. && value(missing,99).lower==-2. && value(missing,99).upper==2.,
            "an unmeasured joint acquired a fabricated utility");
}

void bounded_continuation_reports_only_measured_paths(){
    auto state=[](double distance,MoveId action){
        auto p=position(0,0);p.distance=distance;p.self_action=action;
        refresh_battle_keys(p);return p;
    };
    const auto start=state(.5,10),middle=state(.2,11),end=state(.05,12);
    std::vector<BattleExperience> rows;
    for(MoveId command:{10u,20u,30u}){
        rows.push_back(record(unsigned(rows.size()*4),start,middle,command,3,.1,false,true));
        rows.back().applied_inputs={command,0,0,0};
        rows.push_back(record(unsigned(rows.size()*4),middle,end,40,7,.15,true,false));
    }
    BattleReasoner memory;
    memory.observe_match("two-stage-a","other",true,rows);
    memory.observe_match("two-stage-b","other",true,rows);
    BattleQuery q{start,"other",{},{},{10,20,30},{3},10};q.strategic_play=true;
    for(auto command:q.own)q.physical_inputs[command]={command,0,0,0};
    BattleReasoning result;
    memory.freeze()->think_into(result,q,{2,4,0,1,8},[]{},true);
    require(result.depth==2 && result.partial_continuations && result.budget_exhausted &&
            result.shallow_choice==result.choice && result.joint_evaluations==4,"lost bounded incumbent continuation");
    bool path=false;
    for(const auto& forecast:result.states)if(forecast.updates==8){
        require(forecast.command==result.choice && forecast.support>0. && forecast.support<=1. &&
                !forecast.likely_paths.empty() && forecast.likely_paths.front().steps.size()==2,
                "unexecuted alternative or fabricated horizon");
        path=true;
    }
    require(path && result.branches.size()>=2 && result.branches[1].parent==0 &&
            result.branches.front().physical_sequence_matched && result.branches.front().continuation_fallback==40,
            "missing actual input sequence or linked second step");
    for(const auto& candidate:result.candidates)if(candidate.command!=result.choice)
        require(candidate.coverage==0. && close(candidate.lower,candidate.immediate_lower-1.) &&
                close(candidate.upper,candidate.immediate_upper+1.),"untested continuation acquired measured payoff");
}

std::vector<BattleExperience> cue_game(){
    std::vector<BattleExperience> rows;auto cue=position(7,9),start=position(3,4),end=position(8,1);
    for(MoveId previous:{1u,2u})for(MoveId own:{10u,20u,30u}){
        const auto reply=previous==1?3u:4u;auto middle=position(5,own*10+reply);
        rows.push_back(record(unsigned(rows.size()*4),cue,start,0,previous,0.,false,true));
        rows.push_back(record(unsigned(rows.size()*4),start,middle,own,reply,0.,false,false));
        const double payoff=own==30?.05:((own==10)==(reply==3)?1.:-1.);
        rows.push_back(record(unsigned(rows.size()*4),middle,end,40,9,payoff,true,false));
    }
    return rows;
}
void history_and_live_reflection(){
    BattleReasoner model;auto rows=cue_game();
    for(int i=0;i<12;++i)model.observe_match(std::to_string(i),i<8?"human":"live",true,rows);
    auto snap=model.freeze();BattleQuery q{position(3,4),"live",{1},{},{10,20,30},{3,4},30};
    auto left=snap->think(q);q.recent_replies={2};auto right=snap->think(q);
    require(left.depth==2 && right.depth==2 && left.choice==10 && right.choice==20 &&
            probability(left.forecast,3)>probability(right.forecast,3),"observed enemy history did not change two-ply response");
    require(left.forecast.support.size()==2 && left.forecast.support[0].confidence>left.forecast.support[1].confidence,
            "history-specific confidence must show how many independent games support each hypothesis");
    q.recent_replies.clear();auto prior=snap->think(q);require(prior.choice==30,"balanced hypotheses should keep the incumbent");
    for(int i=0;i<7;++i){const auto old=snap->predict(q);q.innovations.push_back({4,old.contextual,old.marginal,q.percept.coarse,"live",old.moves});}
    auto adapted=snap->think(q);
    require(adapted.choice==20 && probability(adapted.forecast,4)>.65 && adapted.forecast.calibration_observations==7 &&
            adapted.forecast.recent_error>0 && close(adapted.forecast.context_weight,prior.forecast.context_weight),
            "same-match corrections must change the actual class and decision even with identical forecast experts");
    for(auto& obs:q.innovations)obs.opponent_id="someone else";
    require(snap->think(q).choice==30 && snap->match_count()==12,"another player's innovations entered personal memory");
    for(auto& obs:q.innovations){obs.opponent_id="live";obs.coarse=555;}
    require(snap->think(q).choice==30,"class residual leaked across public situations");
}

void payoff_feedback(){
    BattleReasoner reasoner;auto s=position(12,8),next=position(13,9),end=position(14,1);
    std::vector<BattleExperience> rows{
        record(0,s,next,10,3,.2,false,true), record(4,next,end,1,4,0.,true,false),
        record(8,s,next,20,3,.1,false,true), record(12,next,end,1,4,0.,true,false),
        record(16,s,end,30,3,.15,true,true)};
    reasoner.observe_match("m","live",true,rows);auto model=reasoner.freeze();
    BattleQuery query{s,"live",{},{},{10,20,30,99},{3},10};BattleReasoningLimits limits{2,100,0,1,0};
    auto before=model->think(query,limits);
    auto joint=[](const BattleReasoning& result,MoveId command)->const BattleImmediate&{
        for(const auto& i:result.immediate)if(i.command==command&&i.reply==3)return i;
        throw std::runtime_error("expected a supported one-window joint");};
    require(before.choice==10 && before.branches.empty() && close(joint(before,20).mean,.1),
            "the actual joint mean must survive a zero diagnostic trace limit");
    auto error=BattleInnovation{3,before.forecast.contextual,before.forecast.marginal,s.coarse,"live",before.forecast.moves,20,
                                .8-joint(before,20).mean};
    query.innovations.push_back(error);
    auto corrected=model->think(query,limits);const auto& info=joint(corrected,20);
    require(corrected.choice==20 && close(info.mean,.1+.7/3.) && close(info.observed_mean,.1) && info.corrections==1 &&
            close(value(corrected,20).immediate_lower,info.mean) && close(value(corrected,20).lower,info.mean) &&
            close(probability(before.forecast,3),probability(corrected.forecast,3)),
            "a measured reward residual must cross the incumbent .2 threshold without changing enemy probabilities");
    query.innovations[0].opponent_id="other";require(model->think(query,limits).choice==10,"utility feedback crossed opponents");
    query.innovations[0]=error;query.innovations[0].coarse=65;require(model->think(query,limits).choice==10,"utility feedback crossed situations");
    query.innovations[0]=error;query.innovations[0].command=30;
    require(close(joint(model->think(query,limits),30).mean,.15),"a measured terminal must never be rewritten");
    query.innovations[0].command=99;auto no_evidence=model->think(query,limits);
    require(value(no_evidence,99).coverage==0. && no_evidence.immediate.size()==3,"feedback invented an unmeasured joint");
}

void gaps_and_match_weight(){
    BattleReasoner model;auto p=position(4,1),cue=position(2,9),end=position(5,1);
    std::vector<BattleExperience> long_game;
    for(unsigned i=0;i<30;++i) long_game.push_back(record(i*4,p,end,8,2,1.,true,true));
    model.observe_match("long","human-A",true,long_game);
    model.observe_match("short","human-B",true,{record(0,p,end,8,2,-1.,true,true)});
    model.observe_match("named","live",true,{record(0,cue,p,3,7,0.,false,true),record(2,p,end,8,2,.9,true,false)});
    BattleQuery q{p,"live",{7},{},{8},{2},8};auto output=model.freeze()->think(q);
    require(output.forecast.history_length==0,"a retrospective overlapping window leaked an unobserved enemy reply");
    require(output.immediate.size()==1 && close(output.immediate.front().mean,.18) && output.immediate.front().matches==3,
            "long human games must not dominate the prior; named evidence keeps its separate share");
}

void unknown_future_counter(){
    BattleReasoner memory;auto root_state=position(1,2),middle=position(3,4),end=position(5,6);
    memory.observe_match("observed","live",true,{
        record(0,root_state,middle,10,1,0.,false,true),record(4,root_state,end,20,1,.1,true,true),
        record(8,middle,end,41,3,0.,true,true),record(12,middle,end,41,4,0.,true,true),
        record(16,middle,end,42,3,0.,true,true)});
    BattleQuery q{root_state,"live",{},{},{10,20},{1},10};BattleReasoningLimits limits{2,100,0,1};
    limits.coarse_transitions=false;
    auto result=memory.freeze()->think(q,limits);
    require(close(value(result,10).lower,0.) && value(result,10).upper>.3 && result.choice==10,
            "a second-ply option with a missing reply must widen the incumbent upper bound");
}

const BattleOnsetForecast& onset_menu(const BattleReasoning& r,MoveId command){
    for(const auto& item:r.onsets)if(item.command==command)return item;
    throw std::runtime_error("no per-command concrete move forecast");
}
const BattleMoveGuess& guess(const BattleOnsetForecast& menu,std::optional<MoveId> move){
    for(const auto& item:menu.moves)if(item.action==move)return item;
    throw std::runtime_error("no concrete move hypothesis");
}
void exact_enemy_moves_change_the_future(){
    BattleReasoner memory;auto start=position(3,7),bad=position(4,8),good=position(5,9),end=position(9,10);
    start.foe_action=50;bad.foe_action=101;good.foe_action=202;
    auto other=start;other.foe_action=80;
    std::vector<BattleExperience> rows;
    auto add=[&](BattlePercept from,BattlePercept to,MoveId self,MoveId phase,double payoff,bool terminal,BattleOnset onset){
        auto r=record(unsigned(rows.size()*4),from,to,self,phase,payoff,terminal,true);r.onset=onset;rows.push_back(r);
    };
    add(start,bad,10,7,0.,false,{true,101,1});add(start,bad,10,7,0.,false,{true,101,3});
    add(start,good,10,7,0.,false,{true,202,4});add(start,good,10,7,0.,false,{true,202,4});
    add(other,bad,10,7,0.,false,{true,101,1});
    add(start,end,20,7,0.,true,{true,std::nullopt,0});add(start,end,20,7,0.,true,{true,0,3});
    add(start,end,20,7,0.,true,{});add(start,end,20,7,0.,true,{});
    add(start,end,30,7,.1,true,{true,std::nullopt,0});add(other,end,30,7,.1,true,{true,std::nullopt,0});
    add(bad,end,40,9,-.8,true,{});add(good,end,40,9,.8,true,{});
    for(int i=0;i<4;++i)memory.observe_match(std::to_string(i),i==0?"human":"live",true,rows);
    auto s=memory.freeze();BattleQuery q{start,"live",{},{},{10,20,30},{7},30};
    BattleReasoningLimits limits{2,120,0,1};limits.coarse_transitions=false;
    auto first=s->think(q,limits);const auto& forecast=onset_menu(first,10);
    require(first.choice==30 && close(guess(forecast,101).probability,.5) && close(guess(forecast,101).mean_offset,2.) &&
            close(guess(forecast,202).mean_offset,4.) && guess(forecast,101).matches==4 && guess(forecast,101).named_matches==3,
            "current visible move, independent support and observed first-onset timing are required");
    const auto& old=onset_menu(first,20);
    require(close(guess(old,0).probability,.25) && close(guess(old,0).mean_offset,3.) &&
            close(guess(old,std::nullopt).probability,.25) && close(old.unknown_mass,.5),
            "actual action zero, verified no onset, and absent annotations are three different outcomes");
    BattleInnovation memory_error{7,first.forecast.contextual,first.forecast.marginal,start.coarse,"live",first.forecast.moves,10,{}};
    memory_error.onset={true,202,4};memory_error.onset_forecast=forecast.moves;memory_error.before_foe_action=50;
    q.innovations.push_back(memory_error);auto updated=s->think(q,limits);
    require(updated.choice==10 && close(guess(onset_menu(updated,10),202).probability,.6) && close(value(updated,10).lower,.16) &&
            close(value(updated,10).immediate_lower,0.) && close(probability(updated.forecast,7),1.),
            "changing only the exact move posterior must reweight the measured successors and switch the two-step choice");
    bool witnessed=false;for(const auto& b:updated.branches)if(b.ply==1 && b.command==10 && b.next_coarse==good.coarse)
        witnessed|=b.onset.action==202 && close(b.outcome_probability,.6) && close(b.observed_outcome_probability,.5);
    require(witnessed,"the updated forecast was not used by the actual tree branch");
    q.percept=other;require(s->think(q,limits).choice==30 && close(guess(onset_menu(s->think(q,limits),10),101).probability,1.),
            "two visible moves in the same public phase cannot share the exact forecast blindly");
    q.percept=start;q.innovations[0].onset={true,999,2};auto unseen=s->think(q,limits);
    require(onset_menu(unseen,10).unknown_mass>0. && value(unseen,10).coverage<1.,"an unobserved exact move must retain unknown successor mass");
    for(const auto& b:unseen.branches)require(b.onset.action!=999,"a new observation fabricated a historical transition");
}

void anonymous_opponents_learn_without_linking_players(){
    BattleReasoner memory;
    auto current=position(4,10),other=current;
    current.foe_character=7;other.foe_character=8;other.detail=20;
    auto row=record(0,current,current,1,3,.5,true,true);row.onset={true,701,2};
    memory.observe_match("unknown-1","",true,{row});
    row.before=row.after=other;row.reply=4;row.onset={true,803,1};
    memory.observe_match("unrelated-role","",true,{row});
    current.detail=99;
    BattleQuery q{current,"",{},{},{1},{3,4},1};
    auto plan=memory.freeze()->think(q);
    require(plan.forecast.named_matches==0 && plan.forecast.prior_matches==1 &&
            probability(plan.forecast,3)==1.,"unknown players must use only the matching role's prior");
    require(guess(onset_menu(plan,1),701).named_matches==0,
            "separate anonymous games were falsely linked to the same player");
    for(const auto& g:onset_menu(plan,1).moves)require(g.action!=803,"borrowed another character's private move ID");
}
void tactical_probability_roundoff() {
    const double half=std::nextafter(.5,1.),issued=std::nextafter(1.,2.);
    IntentCommandForecast tactical;tactical.replies={{7,half},{0,0.}};tactical.unknown_mass=half;
    auto blended=intent_response(tactical,{{7,1.},{0,0.}});
    require(blended.front().probability==1.,"rounded tactical mixture published probability above one");
    require(intent_response(tactical,{{7,issued}}).front().probability==1.,"old one-ulp fallback failed");
    require(close(intent_response(tactical,{{7,.25}}).front().probability,.625),"unobserved fallback mass was normalized away");
    OpponentIntentModel model;BattleQuery q;q.enemy={0,7};q.own={1};
    BattleInnovation observed;observed.actual=7;observed.command=1;observed.observed_window=true;
    observed.observed_foe_character=q.percept.foe_character;observed.predicted={{7,issued},{0,0.}};
    q.innovations.push_back(observed);
    auto forecast=model.freeze()->predict(q);
    require(forecast.issued_forecast_windows==1 && forecast.issued_forecast_log_loss==0.,"historical one-ulp forecast broke real feedback");
    for(const auto excess:{.01,-1.01}){
        bool rejected=false;try{intent_response(tactical,{{7,1.+excess}});}catch(const std::invalid_argument&){rejected=true;}
        require(rejected,"invalid tactical mass was silently clamped");
    }
    bool rejected=false;q.innovations[0].predicted={{7,.8},{0,.8}};
    try{model.freeze()->predict(q);}catch(const std::invalid_argument&){rejected=true;}
    require(rejected,"overfull issued distribution was accepted");
}
void async_slices(){
    BattleReasoner model;model.observe_match("only","live",true,additive_game());auto snap=model.freeze();
    std::promise<void> first,release;auto entered=first.get_future(),resume=release.get_future();
    IdleWorker worker;std::atomic<unsigned> published{};std::atomic<MoveId> selected{};
    auto ticket=worker.start([&](IdleWorker::Work& work){
        const auto result=snap->think(root(),{2,300,0,1},[&]{if(!work.checkpoint())throw std::runtime_error("cancelled");},
            [&](const BattleReasoning& layer){published=layer.depth;if(layer.depth==1){first.set_value();resume.wait();}});
        selected=result.choice;
    });
    require(!published,"thinking ran before a grant");worker.grant(ticket,IdleWorker::Clock::now()+3s);
    const bool started=entered.wait_for(2s)==std::future_status::ready;
    worker.withdraw(ticket);release.set_value();
    auto deadline=IdleWorker::Clock::now()+2s;
    while(worker.status(ticket)->state!=IdleWorker::State::waiting && IdleWorker::Clock::now()<deadline)std::this_thread::sleep_for(1ms);
    const bool paused=published==1 && worker.status(ticket)->state==IdleWorker::State::waiting;
    worker.grant(ticket,IdleWorker::Clock::now()+3s);deadline=IdleWorker::Clock::now()+2s;
    while(worker.status(ticket)->state!=IdleWorker::State::completed && IdleWorker::Clock::now()<deadline)std::this_thread::sleep_for(1ms);
    require(started && paused && published==2 && selected==20,"timed slice lost search continuation or failed to publish the deeper result");
}
}
int main() try{external_model_heads();additive_and_budget();bounded_continuation_reports_only_measured_paths();history_and_live_reflection();payoff_feedback();gaps_and_match_weight();unknown_future_counter();exact_enemy_moves_change_the_future();anonymous_opponents_learn_without_linking_players();tactical_probability_roundoff();async_slices();std::cout<<"Battle reasoning contracts passed\n";}
catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
