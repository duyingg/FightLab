#include "strategy/battle_world.hpp"
#include "strategy/battle_temporal.hpp"
#include <stdexcept>
namespace s=fightlab::strategy;
void verify(bool value){if(!value)throw std::runtime_error("world persistence validation failed");}
s::BattlePercept start(){
    s::BattlePercept p;p.self_character=5;p.foe_character=5;p.self_hp=p.foe_hp=.8;
    p.self_resource=p.foe_resource=1.;p.distance=.4;p.positions=std::array<double,4>{.3,0.,.7,0.};
    s::refresh_battle_keys(p);return p;
}
s::BattleMatch source(unsigned id,double delta){
    s::BattleMatch m;m.id="source-"+std::to_string(id);s::BattleExperience r;r.before=start();r.after=r.before;
    (*r.after.positions)[0]+=delta;r.after.distance-=delta;r.command=1;r.reply=2;r.tick=4;
    s::refresh_battle_keys(r.after);m.rows.push_back(r);return m;
}
int main(){
    std::vector<s::BattleMatch> games{source(0,.02),source(1,.02),source(2,.02),source(3,.02)};
    s::BattleWorldState state{start(),4};s::BattleWorldRemainder remainder;
    auto predict=[&](const auto& rows,bool gate){
        s::LearnedBattleWorld model(rows,4,2,{},gate);
        return model.predict(state,1,2,remainder,{});
    };
    const auto positive=predict(games,true);
    verify(positive.outcomes.size()==1 && positive.unknown_mass>0.);
    const auto& b=positive.outcomes.front();const auto& v=b.evidence.vs_persistence;
    verify(v && v->qualifies() && v->matches==4 && v->rows==4 && v->predicted_xy_mae<v->persistence_xy_mae);
    verify(v->transferable_fraction==1.);
    s::BattleEntity body;body.position=s::BattlePoint{2.,1.};body.velocity=fightlab::perception::Velocity{1.,0.};
    body.sample=s::BattleEntitySample{1,2,{},true};
    s::BattleSensing sensed;sensed.entity_extent[0]={s::BattleCoverage::complete,1};
    sensed.entities.push_back({body,{}});
    state.view=s::make_battle_public_view({"game","real",s::BattleSeat::first,0,4,s::BattleEvidenceOrigin::live,100},sensed);
    auto composed=s::BattleWorldModel({std::make_shared<s::LearnedBattleWorld>(games,4,2,s::BattleWorldCheckpoint{},true)});
    const auto future=composed.predict(state,1,2);
    const auto& view=*future.outcomes.at(0).next.view;
    verify(view.stamp().origin==s::BattleEvidenceOrigin::predicted && !view.stamp().game_frame);
    verify(view.entities().items.at(0).position->x==6. && !view.entities().items.at(0).sample);
    verify(state.view->entities().items.at(0).sample->pose==2);
    verify(b.evidence.source==s::BattleWorldSource::learned && b.bounds.utility_absolute>=1);
    s::LearnedBattleWorld gated(games,4,2,{},true);
    s::BattleWorldRemainder residual{.5,{s::battle_world_event(state.percept,state.percept,true)}};
    verify(gated.predict(state,1,2,residual,{}).unknown_mass==1);
    games.back()=source(3,-.001);
    const auto mixed=predict(games,true);
    verify(!mixed.outcomes.empty() && mixed.unknown_mass>positive.unknown_mass);
    verify(mixed.outcomes[0].evidence.vs_persistence->transferable_fraction==.75);
    for(unsigned i=0;i<4;++i)games[i]=source(i,i%2?.02:-.02);
    verify(predict(games,true).unknown_mass==1 && !predict(games,false).outcomes.empty());
    games={source(0,.02),source(1,.02)};
    verify(predict(games,true).outcomes.empty());
    games={source(0,0.),source(1,0.),source(2,0.),source(3,0.)};
    verify(predict(games,true).outcomes.empty());
    games.back().rows[0].origin=s::BattleEvidenceOrigin::hypothetical;
    bool rejected=false;try{predict(games,true);}catch(const std::invalid_argument&){rejected=true;}
    verify(rejected);
}
