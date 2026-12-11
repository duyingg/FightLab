#pragma once
#include "../soku_live/fighter_states.hpp"
#include "strategy/action_options.hpp"
#include "strategy/battle_temporal.hpp"

namespace fightlab::hisoutensoku {
namespace feedback_detail {
inline std::optional<strategy::ActionPublicChangeKind> named_reaction(strategy::MoveId action){
    using Change=strategy::ActionPublicChangeKind;
    if(soku_fighters::hit_reaction(static_cast<int>(action)))return Change::hit_reaction_started;
    if(action>=150 && action<=166)return Change::guard_reaction_started;
    // Named stock air and ground recovery actions. These certify a visible tech,
    // not escape from every possible pressure, projectile or trap.
    if(action==180 || action==181 || (action>=197 && action<=199))return Change::recovery_tech_started;
    return {};
}
}
inline strategy::ActionStageFeedback public_action_feedback(const strategy::BattleFrame& old,const strategy::BattleFrame& now){
    namespace s=strategy;
    s::ActionStageFeedback result;
    if(!old.public_view || !now.public_view || !s::consecutive_battle_frames(old,now) || !now.active || now.terminal)return result;
    const auto& prior=old.public_view->stamp();const auto& stamp=now.public_view->stamp();
    if(prior.match_id!=stamp.match_id || prior.source!=stamp.source || prior.observer!=stamp.observer ||
       prior.origin!=stamp.origin || (stamp.origin!=s::BattleEvidenceOrigin::live && stamp.origin!=s::BattleEvidenceOrigin::replay) ||
       prior.round!=old.round || stamp.round!=now.round || prior.tick!=old.tick || stamp.tick!=now.tick)return result;
    auto known=[](const s::BattleFighter& f){return s::battle_knows(f.known,s::BattleField::character);};
    if(!known(old.self)||!known(old.foe)||!known(now.self)||!known(now.foe)||
       old.self.character!=now.self.character || old.foe.character!=now.foe.character)return result;
    auto cancel=[](const s::BattleFighterFacts& facts,std::uint64_t tick){
        // Published only when the current visible rendered pose matches the SDK frame data.
        return s::battle_constraint(facts,s::BattleConstraintKind::cancel,tick,tick);
    };
    result.cancel_before=cancel(old.public_view->self(),old.tick);
    result.cancel_after=cancel(now.public_view->self(),now.tick);
    for(unsigned i=0;i<2;++i){
        const auto& a=i?old.foe:old.self;const auto& b=i?now.foe:now.self;
        if(!s::battle_knows(a.known & b.known,s::BattleField::action))continue;
        const auto& a_facts=i?old.public_view->foe():old.public_view->self();
        const auto& b_facts=i?now.public_view->foe():now.public_view->self();
        if(!cancel(a_facts,old.tick).has_value() || !cancel(b_facts,now.tick).has_value())continue;
        const auto kind=feedback_detail::named_reaction(b.action);
        if(kind && kind!=feedback_detail::named_reaction(a.action))
            result.public_changes.push_back({now.tick,static_cast<s::BattleSeat>(static_cast<unsigned>(stamp.observer)^i),
                a.action,b.action,*kind,"hisoutensoku-1.10a-visible-matched-pose"});
    }
    // Neither the command in progress nor a same-tick HP/pose event establishes
    // the originating physical command. Keep command contact, whiff and escape unknown.
    return result;
}
}
