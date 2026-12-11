#include "../strategy/public_action_feedback.hpp"
#include "../strategy/battle_observation.hpp"
#include <stdexcept>
namespace g=fightlab::hisoutensoku;
namespace s=fightlab::strategy;
namespace f=fightlab_fusion;
void verify(bool ok){if(!ok)throw std::runtime_error("public action feedback regression");}
s::BattleFrame frame(unsigned tick,unsigned left,unsigned right,unsigned observer=1,bool hidden=false){
    const auto p1=f::fighter_base(5,300,0,left,0,9000,800,1);
    const auto p2=f::fighter_base(7,800,0,right,0,7000,300,-1);
    auto base=observer?f::perspective_base(p2,p1,0):f::perspective_base(p1,p2,0);
    f::Features features{};soku_list::Frame list;
    for(auto& body:list.fighters){
        body.source=soku_fighters::Source::measured;
        body.pose.set(static_cast<unsigned>(fightlab::perception::PoseFlag::cancellable),tick%2);
    }
    if(hidden)list.fighters[0].source=soku_fighters::Source::hidden;
    return g::make_public_observation(base,&features,&list,{"test","stock",static_cast<s::BattleSeat>(observer),0,tick},0,tick);
}
int main(){
    const auto idle=frame(10,0,0);
    const auto both=frame(11,50,150);
    const auto changes=g::public_action_feedback(idle,both);
    verify(changes.public_changes.size()==2 && changes.contacts.empty() && !changes.escaped);
    verify(changes.public_changes[0].seat==s::BattleSeat::second && changes.public_changes[0].kind==s::ActionPublicChangeKind::guard_reaction_started);
    verify(changes.public_changes[1].seat==s::BattleSeat::first && changes.public_changes[1].kind==s::ActionPublicChangeKind::hit_reaction_started);
    verify(changes.cancel_before==false && changes.cancel_after==true);
    verify(g::public_action_feedback(both,frame(12,51,151)).public_changes.empty());
    auto tech=g::public_action_feedback(both,frame(12,180,0));
    verify(tech.public_changes.size()==1 && tech.public_changes[0].kind==s::ActionPublicChangeKind::recovery_tech_started &&
           !tech.escaped && tech.contacts.empty());
    verify(g::public_action_feedback(idle,frame(12,50,150)).public_changes.empty());
    verify(g::public_action_feedback(idle,frame(11,50,150,0)).public_changes.empty());
    auto partial=g::public_action_feedback(idle,frame(11,50,150,1,true));
    verify(partial.public_changes.size()==1 && partial.public_changes[0].seat==s::BattleSeat::second);
    auto lost=both;lost.public_view.reset();
    verify(g::public_action_feedback(idle,lost).public_changes.empty());
    auto hurt=frame(11,0,0);hurt.self.hp=0.; // HP drop alone has no command provenance.
    verify(g::public_action_feedback(idle,hurt).public_changes.empty() && g::public_action_feedback(idle,hurt).contacts.empty());
}
