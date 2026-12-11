#include "../strategy/battle_observation.hpp"
#include <stdexcept>

namespace s=fightlab::strategy;
namespace f=fightlab_fusion;
void require(bool condition){if(!condition)throw std::runtime_error("public resource regression");}
int main(){
    // A real guard-break debit can cross zero. Raw values and model validity must be kept distinct.
    const auto own=f::fighter_base(5,100,0,50,1,8500,-13,1);
    const auto foe=f::fighter_base(7,900,0,0,1,9000,1200,-1);
    const auto bases=f::perspective_base(own,foe,0);
    f::Features fields{};
    fields[f::hud+24]=1;
    for(unsigned i=0;i<2;++i){
        auto* hud=fields.data()+25+5*i;
        hud[0]=2;hud[1]=-1;hud[2]=.8f;hud[3]=-1;hud[4]=0;
        fields[f::graze+6*i+5]=1; // Privileged timer alone must not expose immunity.
    }
    soku_list::Frame objects;
    objects.fighters[0].source=soku_fighters::Source::measured;
    objects.fighters[1].source=soku_fighters::Source::hidden;
    auto frame=fightlab::hisoutensoku::make_public_observation(bases,&fields,&objects,
        {"resource-test","fixture",s::BattleSeat::first,0,30,s::BattleEvidenceOrigin::replay},{},{});
    require(!s::battle_knows(frame.self.known,s::BattleField::resource));
    require(!s::battle_knows(frame.foe.known,s::BattleField::resource));
    require(!s::battle_knows(frame.foe.known,s::BattleField::action));
    for(const auto* facts:{&frame.public_view->self(),&frame.public_view->foe()}){
        require(facts->resources.size()==1 && facts->resources.front().kind==4 && facts->resources.front().value==800);
        for(const auto& flag:facts->constraints)require(flag.kind!=s::BattleConstraintKind::projectile_invulnerable);
    }
    auto zero=bases;zero[6]=0;zero[14]=1;
    auto good=fightlab::hisoutensoku::make_public_observation(zero,&fields,&objects,
        {"resource-test","fixture",s::BattleSeat::first,0,31,s::BattleEvidenceOrigin::replay},{},{});
    require(s::battle_knows(good.self.known,s::BattleField::resource) && good.self.resource==0);
    require(good.public_view->self().resources.front().maximum==800);
    require(good.public_view->foe().resources.size()==2 && !good.public_view->foe().resources.front().maximum);
    require(good.public_view->foe().resources.back().kind==4);
}
