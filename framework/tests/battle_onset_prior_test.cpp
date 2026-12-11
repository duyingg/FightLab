#include "strategy/battle_onset_prior.hpp"
#include "strategy/battle_reasoning.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace fightlab::strategy;
namespace {
void require(bool condition,const char* issue){if(!condition)throw std::runtime_error(issue);}
void close(double a,double b){require(std::abs(a-b)<1e-10,"probability or timing differs");}
std::shared_ptr<BattleMatch> match(const char* id,int attack_count,int none_count){
    auto m=std::make_shared<BattleMatch>();m->id=id;m->opponent_id="stock-five";
    BattleExperience row;row.before.foe_character=5;row.before.foe_action=70;row.command=4;
    row.applied_inputs.assign(4,0);row.after=row.before;
    for(int i=0;i<attack_count+none_count;++i){
        row.tick=i*4;row.onset=i<attack_count?BattleOnset{true,MoveId(0),2}:BattleOnset{true,{},0};
        m->rows.push_back(row);
    }
    return m;
}
const BattleMoveGuess& guess(const BattleOnsetForecast& f,std::optional<MoveId> id){
    auto found=std::find_if(f.moves.begin(),f.moves.end(),[&](const auto& x){return x.action==id;});
    require(found!=f.moves.end(),"missing expected outcome");return *found;
}
}

int main() try {
    auto long_match=match("long",18,6),short_match=match("short",1,3);
    auto p=long_match->rows.front().before;
    auto fake=match("counterfactual",20,0);
    for(auto& r:fake->rows)r.origin=BattleEvidenceOrigin::hypothetical;
    auto incomplete=match("censored",10,0);
    for(auto& r:incomplete->rows)r.applied_inputs.resize(1);
    auto unseen=match("unknown",20,0);
    for(auto& r:unseen->rows)r.onset={};
    BattleOnsetPrior prior({long_match,short_match,long_match,fake,incomplete,unseen},4);
    BattleOnsetForecast f;f.command=4;f.unknown_mass=.8;
    f.moves.push_back({MoveId(12),.2,1.,1,0,0,0,{{1,.2}}});
    prior.fill(f,p,"stock-five");require(f.backoff_sources==2,"duplicate or censored match used");
    close(f.backoff_mass,.8*2./3.);close(f.unknown_mass,.8/3.);
    close(guess(f,MoveId(0)).probability,.8/3.);close(guess(f,std::nullopt).probability,.8/3.);
    close(guess(f,MoveId(0)).mean_offset,2.);close(guess(f,MoveId(0)).offset_probabilities.at(0).second,.8/3.);
    close(guess(f,MoveId(12)).probability,.2);
    prior.fill(f,p,"stock-five");close(f.unknown_mass,.8/3.);
    BattleOnsetForecast hidden;hidden.command=4;
    p.foe_character=9;prior.fill(hidden,p,"stock-five");require(hidden.moves.empty(),"unseen role inherited concrete moves");
    p.foe_character=5;p.foe_known=0;prior.fill(hidden,p,"stock-five");require(hidden.moves.empty(),"hidden role inherited moves");
    p=long_match->rows.front().before;
    BattleOnsetPrior singleton({long_match},4);singleton.fill(hidden,p,"stock-five");require(hidden.moves.empty(),"one source confidence");
    for(auto& r:short_match->rows)r.onset={true,MoveId(111),1};
    BattleOnsetPrior disjoint({long_match,short_match},4);disjoint.fill(hidden,p,"stock-five");
    require(hidden.moves.empty(),"leave-one-match-out never covered any outcome");
    auto one=match("clock-one",4,4),two=match("clock-two",4,4);
    for(auto m:{one,two})for(auto& row:m->rows)row.before.foe_action_frame=row.onset.action?1u:8u;
    BattleOnsetPrior clocks({one,two},4);p=one->rows.front().before;
    BattleOnsetForecast early;early.command=4;clocks.fill(early,p,"stock-five");
    require(early.backoff_conditioned_on_command && early.backoff_conditioned_on_clock && early.moves.size()==1,
        "supported clock and command context not selected");
    close(guess(early,MoveId(0)).probability,2./3.);
    p.foe_known &= ~static_cast<std::uint16_t>(BattleField::action_frame);
    BattleOnsetForecast masked;masked.command=9;clocks.fill(masked,p,"stock-five");
    require(!masked.backoff_conditioned_on_command && !masked.backoff_conditioned_on_clock,"marginal or hidden clock misreported");
    close(guess(masked,MoveId(0)).probability,1./3.);
    std::cout<<"one vote/source, timed mass, none vs action zero, residual allocation, censored, unseen and held-out support passed\n";
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
