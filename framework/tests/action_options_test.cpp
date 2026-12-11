#include "strategy/action_options.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace fightlab::strategy;
namespace {
void require(bool v,const char* msg) {if (!v) throw std::runtime_error(msg);}
template<class F> void rejects(F f) {
    try {f();} catch(const std::invalid_argument&) {return;}
    throw std::runtime_error("invalid evidence or legality contract accepted");
}
ActionOptionContext context(unsigned state,MoveId actor=12) {
    return {actor,77,state,state,state*17,.20,.7,{}};
}
ObservedActionStage event(std::uint64_t tick,ActionOptionContext before,ActionOptionContext after,
                          MoveId move,double value,ActionContact contact=ActionContact::unknown) {
    ObservedActionStage r;r.before=before;r.after=after;r.round=1;r.tick=tick;r.updates=2;r.move=move;
    r.inputs={move,move};r.utility=value;r.contact=contact;r.origin=ActionStageOrigin::observed;return r;
}
const ActionOptionEstimate& get(const std::vector<ActionOptionEstimate>& estimates,MoveId move) {
    auto i=std::find_if(estimates.begin(),estimates.end(),[&](const auto& x){return x.move==move;});
    if (i==estimates.end())throw std::runtime_error("missing legal action");
    return *i;
}
void learned_stages() {
    ActionOptionConfig cfg;cfg.horizon=3;cfg.discount=1;
    ActionOptionModel model(cfg);
    auto a=context(1),b=context(2),c=context(3),z=context(4);
    const ActionContact conditions[]={ActionContact::hit,ActionContact::blocked,ActionContact::whiff};
    const MoveId follow[]={42,71,83};
    std::vector<ObservedActionStage> rows;
    for (unsigned j=0;j<3;++j) {
        auto t=10+8*j;
        rows.push_back(event(t,a,b,19,0.,conditions[j]));
        auto next=event(t+2,b,c,follow[j],.4);next.startup=2;next.active=1;next.recovery=3;
        rows.push_back(next);rows.push_back(event(t+4,c,z,91,.8));rows.back().terminal=true;
    }
    auto baseline=event(40,a,z,7,.1);baseline.terminal=true;rows.push_back(baseline);
    // Weak independent support cannot start a tactic, even with repeated samples.
    require(model.observe_match("original-a",true,rows),"source should insert");
    auto old=model.freeze();ActionCommitment cold;
    require(cold.choose(*old,a,{7,19},7).move==7,"single-match replication changed action");
    require(!model.observe_match("original-a",true,rows),"duplicate changed support");
    model.observe_match("original-b",true,rows);
    auto snap=model.freeze();require(old->match_count()==1 && snap->match_count()==2,"snapshot mutated");
    ActionOptionGoals short_goal;short_goal.future_weight=0.;ActionCommitment immediate;
    require(immediate.choose(*snap,a,{7,19},7,short_goal).move==7,"immediate payoff should favor incumbent");
    ActionOptionGoals long_goal;long_goal.future_weight=1.;
    for (unsigned j=0;j<3;++j) {
        ActionCommitment plan;
        auto opener=plan.choose(*snap,a,{7,19},7,long_goal);
        require(opener.move==19 && opener.independent_matches==2 && opener.changed && opener.stage==1,"long return did not change physical family");
        plan.submitted(19);
        require(plan.choose(*snap,a,{7,19},7,long_goal).move==19,"unsettled operation was discarded");
        plan.resolved(rows[j*3]);
        auto branched=plan.choose(*snap,b,{7,42,71,83},7,long_goal);
        require(branched.continued && branched.stage==2 && branched.move==follow[j],"wrong contact-conditioned continuation");
        plan.submitted(branched.move);plan.resolved(rows[j*3+1]);
        auto final=plan.choose(*snap,c,{7,91},7,long_goal);
        require(final.move==91 && final.stage==3 && final.continued,"third stage was not learned");
    }
    const auto stats=snap->evaluate(b,{42},long_goal,ActionPredecessor{19,ActionContact::hit});
    require(stats[0].startup==2. && stats[0].active==1. && stats[0].recovery==3. && stats[0].min_distance==.2 &&
            stats[0].witness_inputs==CommandSequence({42,42}) && stats[0].witness_tick==12,"ability measurements lost");
    ActionCommitment unknown;unknown.choose(*snap,a,{7,19},7,long_goal);unknown.submitted(19);
    auto undetermined=rows.front();undetermined.contact=ActionContact::unknown;unknown.resolved(undetermined);
    auto fallback=unknown.choose(*snap,b,{7,42},7,long_goal);
    require(!fallback.continued && fallback.interrupted && fallback.move==7,"unknown contact borrowed a known hit followup");
    ActionCommitment escape;escape.choose(*snap,a,{7,19},7,long_goal);escape.submitted(19);escape.resolved(rows[0]);
    auto emergency=escape.choose(*snap,b,{7,42},7,long_goal,ActionOptionSignals{false,true,false});
    require(emergency.move==7 && emergency.reason==ActionInterruption::escaped && !emergency.continued && emergency.stage==0,
            "opponent escape retained the old continuation");
    ActionCommitment urgent;urgent.choose(*snap,a,{7,19},7,long_goal);urgent.submitted(19);
    auto guard=urgent.choose(*snap,b,{7,42},7,long_goal,ActionOptionSignals{true,false,false});
    require(guard.move==7 && guard.reason==ActionInterruption::emergency,"ongoing execution blocked emergency response");
    ActionCommitment desync;desync.choose(*snap,a,{7,19},7,long_goal);desync.submitted(7);
    require(desync.choose(*snap,b,{7,42},7,long_goal).reason==ActionInterruption::execution_mismatch,"submitted override retained tactic");
    ActionCommitment missed;missed.choose(*snap,a,{7,19},7,long_goal);missed.submitted(19);missed.resolved(rows[0]);
    ActionOptionSignals clock;clock.tick=rows[0].tick+3;
    require(missed.choose(*snap,b,{7,42},7,long_goal,clock).reason==ActionInterruption::discontinuity,"clock gap retained tactic");
    auto conflict=rows;conflict[0].contact=ActionContact::whiff;
    rejects([&]{model.observe_match("original-a",true,conflict);});
    auto invalid=rows;invalid.back().origin=ActionStageOrigin::predicted;
    rejects([&]{model.observe_match("forecast",true,invalid);});
    rejects([&]{model.observe_match("partial",false,rows);});
    require(model.freeze()->match_count()==2,"partial or predicted evidence escaped validation");
}
void capabilities_and_objectives() {
    ActionOptionConfig cfg;cfg.horizon=1;cfg.shared_moves={2,5};cfg.rules={{81,5,true,true,.5,.1,.4},{81,9,false}};
    ActionOptionModel m(cfg);auto a=context(11),z=context(12);auto spent=z;spent.resource=.1;
    for (int j=0;j<2;++j) {
        auto safe=event(0,a,z,2,.16);auto risky=event(8,a,spent,5,j ? -.35 : .95);
        auto private_move=event(16,a,z,9,.9);m.observe_match("source-"+std::to_string(j),true,{safe,risky,private_move});
    }
    auto snap=m.freeze();ActionOptionGoals aggressive;aggressive.risk_aversion=0.;aggressive.resource_price=0.;
    ActionCommitment k;require(k.choose(*snap,a,{2,5},2,aggressive).move==5,"learned payoff did not change legal choice");
    auto protect=aggressive;protect.risk_aversion=2.;protect.resource_price=1.;
    require(k.choose(*snap,a,{2,5},2,protect).move==2,"strategy ignored resource use and downside");
    auto receiver=a;receiver.actor=81;receiver.cancel_open=true;
    auto v=snap->evaluate(receiver,{2,5,9,32},aggressive);
    require(get(v,5).scope==ActionOptionScope::shared_coarse && !get(v,32).score && v.size()==3,"character ownership or legal pruning failed");
    require(k.choose(*snap,receiver,{2,5,9},2,aggressive).move==5,"allowed common skill did not transfer");
    receiver.cancel_open.reset();require(k.choose(*snap,receiver,{2,5},2,aggressive).move==2,"unknown cancel granted ability");
    receiver.cancel_open=true;receiver.resource=.45;
    require(k.choose(*snap,receiver,{2,5},5,aggressive).move==2,"insufficient resource allowed family");
    receiver.resource=.9;receiver.distance=.9;
    rejects([&]{k.choose(*snap,receiver,{5,9},5,aggressive);});
    auto priced=aggressive;priced.recovery_price=.01;
    require(!get(snap->evaluate(a,{5},priced),5).score,"missing recovery became free recovery");
}
void boundaries_and_views() {
    ActionOptionModel m;auto a=context(1),b=context(2),c=context(3);
    auto first=event(1,a,b,21,0,ActionContact::hit),second=event(6,b,c,22,1.);
    auto other=event(3,b,c,22,1.);other.track=1;
    for (int i=0;i<2;++i) m.observe_match("gap-"+std::to_string(i),true,{first,other,second});
    auto s=m.freeze();auto r=s->evaluate(b,{22},{},ActionPredecessor{21,ActionContact::hit});
    require(!r.front().score && !r.front().samples,"joined captures across a clock gap or physical side");
    auto flat=s->evaluate(b,{22});require(flat.front().samples==4 && flat.front().independent_matches==2 && !flat.front().horizon_matches,
            "multiple perspectives inflated support or incomplete endings entered long-term returns");
    auto bad=first;bad.utility=std::numeric_limits<double>::quiet_NaN();
    rejects([&]{m.observe_match("broken",true,{first,bad});});
    BattleExperience e;e.before.self_character=e.after.self_character=2;e.command=0;e.utility=.1;e.tick=6;
    const auto x=option_stage(e,2,{0,0});
    require(x.origin==ActionStageOrigin::observed && x.move==0 && x.contact==ActionContact::unknown && x.inputs.size()==2,
            "zero command or unknown contact was corrupted");
    rejects([&]{option_stage(e,2,{3});});
}
} // namespace
int main() try {
    learned_stages();capabilities_and_objectives();boundaries_and_views();
    std::cout<<"Action-option branching, time scales, interruption, factual isolation, character rules and replay passed.\n";
} catch (const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
