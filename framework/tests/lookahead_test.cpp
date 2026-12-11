#include "strategy/lookahead.hpp"
#include "strategy/opponent_search.hpp"
#include "strategy/opponent_model.hpp"
#include "strategy/empirical_forward_model.hpp"
#include <iostream>
#include <stdexcept>

namespace s=fightlab::strategy;
using Moves=std::vector<s::MoveId>;
using Dist=std::vector<s::MoveProbability>;
using Steps=std::vector<s::ForwardOutcome<int>>;

void require(bool condition,const char *message) {
    if (!condition) throw std::runtime_error(message);
}
int main() try {
    // Counter 10 wins the first exchange, but is punished at the next
    // decision. Counter 20 gives up that immediate advantage and wins later.
    const auto own=[](int state){return state==0 ? Moves{10,20} : Moves{30};};
    const auto enemy=[](int){return Moves{1,2};};
    const auto forecast=[](int,const Moves &){return Dist{{1,.8},{2,.2}};};
    const auto advance=[](int state,s::MoveId ours,s::MoveId theirs)->Steps {
        if (!state && ours==10) return {{1,1.,.8,false}};
        if (!state && ours==20) return {{2,1.,.1,false}};
        if (state==1) return {{3,1.,-.8,true}};
        return {{3,1.,theirs==1 ? .9 : -.3,true}};
    };
    s::SearchLimits opt; opt.depth=1;
    require(s::plan_counters(0,own,enemy,forecast,advance,opt).choice==10, "one-ply immediate advantage");
    opt.depth=2;
    auto deep=s::plan_counters(0,own,enemy,forecast,advance,opt);
    require(deep.depth==2 && deep.choice==20 && deep.candidates.size()==2, "two-ply counter to delayed punishment");
    require(deep.candidates[1].result.lower>.65 && deep.candidates[1].result.upper<.67, "joint probability backup");
    opt.joint_evaluations=5;
    auto budget=s::plan_counters(0,own,enemy,forecast,advance,opt);
    require(budget.choice==10 && budget.depth==1 && budget.budget_exhausted && budget.joint_evaluations==5,
            "discard partial depths without favoring the first root action");
    opt.depth=1; opt.joint_evaluations=100;
    const auto unseen=[](int,s::MoveId ours,s::MoveId theirs)->Steps {
        if (ours==10 && theirs==2) return {{1,1.,1.,true}};
        if (ours==20) return {{1,1.,0.,true}};
        return {};
    };
    auto known=s::plan_counters(0,own,enemy,forecast,unseen,opt);
    require(known.choice==20 && known.candidates[0].result.lower<-.59 &&
            known.candidates[0].result.coverage==.2, "rare observed successes retain unknown mass");
    auto shared=s::compare_responses(known,20,10);
    require(shared && shared->opponent_mass==.2 && shared->lower_margin==-1. && shared->upper_margin==-1.,
            "comparison uses the same modeled opponent moves for both responses");
    opt.opponent_width=1;
    auto truncated=s::plan_counters(0,own,enemy,forecast,unseen,opt);
    require(truncated.candidates[1].result.coverage==.8 &&
            truncated.candidates[1].result.lower<-.19, "pruning does not renormalize away rare moves");
    auto unsupported=s::plan_counters(0,own,enemy,forecast,[](int,s::MoveId,s::MoveId){return Steps{};},opt);
    require(!unsupported.choice,"unsupported actions cannot be recommended as counters");
    require(!s::compare_responses(unsupported,20,10),"two unknown alternatives give no comparable evidence");
    const auto risky=[](int,s::MoveId ours,s::MoveId theirs)->Steps {
        if (ours==10) return {{1,1.,theirs==1 ? 1. : -1.,true}};
        return {{1,.5,.2,true},{2,.5,.4,true}};
    };
    opt.opponent_width=0;
    require(s::plan_counters(0,own,enemy,forecast,risky,opt).choice==10, "expectation weights opposing move and chance");
    opt.downside_weight=1;
    require(s::plan_counters(0,own,enemy,forecast,risky,opt).choice==20, "protecting the downside can change the counter");
    bool rejected=false;
    try { s::plan_counters(0,own,enemy,[](int,const Moves &){return Dist{{9,1.}};},advance,opt); }
    catch (const std::invalid_argument &) { rejected=true; }
    require(rejected,"a forecast cannot expand an illegal next move");

    s::OpponentModel profile({"fixture","moves-v1","sparring-partner"});
    for (int i=0;i<24;++i)
        profile.commit_match(std::to_string(i),{{0,1},{7,3},{0,2},{7,4}},true);
    s::EmpiricalForwardModel dynamics;
    std::vector<s::EmpiricalTransition> exchanges;
    for (auto their:{1u,2u}) {
        exchanges.push_back({0,10,their,2,.25,true});
        exchanges.push_back({0,20,their,1,0.,false});
    }
    for (auto our:{11u,12u}) for (auto their:{3u,4u})
        exchanges.push_back({1,our,their,2,((our==11)==(their==3)) ? 1. : -1.,true});
    dynamics.observe_match("first",true,exchanges);
    dynamics.observe_match("second",true,exchanges);
    auto attack=[](unsigned state){return state==0 ? Moves{10,20} : Moves{11,12};};
    auto defense=[](unsigned state){return state==0 ? Moves{1,2} : Moves{3,4};};
    const auto simulate=[&](unsigned state,s::MoveId our,s::MoveId their){
        return dynamics.predict(state,our,their,2).outcomes;
    };
    const auto context=[](std::uint64_t state){return state==0 ? 0u : 7u;};
    opt.depth=2; opt.downside_weight=0.; opt.joint_evaluations=200;
    const auto combined=s::plan_against_opponent(std::uint64_t{0},profile,{},context,attack,defense,simulate,opt);
    require(combined.choice==20 && combined.depth==2 && profile.match_count()==24 && dynamics.match_count()==2,
            "each simulated branch predicts the follow-up to its own previous opponent move");
    const auto reset=s::plan_against_opponent(std::uint64_t{0},profile,{},context,attack,defense,simulate,opt,
        [](std::uint64_t,std::uint64_t){return false;});
    require(reset.choice==10,"a simulated round break clears the opponent's move history");
    const auto unused_context=[](std::uint64_t)->unsigned {throw std::runtime_error("a marginal-only search read context");};
    const auto marginal=s::plan_against_opponent(std::uint64_t{0},profile,{},unused_context,attack,defense,simulate,opt,
        [](std::uint64_t,std::uint64_t){return true;},0.);
    require(marginal.choice==10,"a marginal-only calibrated forecast cannot use branch-specific follow-ups");
    struct PartialProfile {
        Dist predict(unsigned,const Moves &,const Moves &) const {return {{4,.2},{3,.8}};}
        Dist marginal(const Moves &) const {return {{4,1.}};}
    };
    const auto mix=s::detail::profile_forecast(PartialProfile{},[]{return 0u;},{},Moves{3,4},.5);
    require(mix.size()==2 && mix[0].move==3 && std::abs(mix[0].probability-.4)<1e-12 &&
            mix[1].move==4 && std::abs(mix[1].probability-.6)<1e-12,
            "mixture aligns sparse and differently ordered component forecasts by the move ID");
    std::cout<<"Counter search contracts passed\n";
    return 0;
} catch(const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
