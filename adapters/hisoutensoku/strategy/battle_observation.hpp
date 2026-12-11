#pragma once

// Only the selected observer's base, measured fusion features and disclosed objects enter this projection.
#include "strategy/battle_temporal.hpp"
#include "../soku_live/combat_features.hpp"
#include "../soku_live/fusion_features.hpp"
#include "../soku_live/object_list.hpp"
#include "exchange_observation.hpp"
#include <limits>
#include <unordered_map>

namespace fightlab::hisoutensoku {
namespace observation_detail {
namespace s=strategy;
namespace x=hisoutensoku::exchange;
namespace fusion=::fightlab_fusion;
inline int rounded(double v){
    if(!std::isfinite(v)||v<(std::numeric_limits<int>::min)()||v>(std::numeric_limits<int>::max)())
        throw std::invalid_argument("invalid FLGAME4 numeric observation");
    return static_cast<int>(std::llround(v));
}
inline x::PublicFighter fighter(const float* p){
    return {rounded(p[0]),rounded(p[3]*1000.),rounded(p[4]*1000.),p[1]*1280.,p[2]*1000.,
            rounded(p[5]*10000.),rounded(p[6]*1000.),rounded(p[7])};
}
inline std::optional<s::BattleNominalTiming> timing(const float* body){
    namespace c=::fightlab_combat;
    const float* base=body+fusion::phase;
    auto field=[&](c::Field k){return base[k-c::timing_valid];};
    if(field(c::timing_valid)!=1)return {};
    const std::array<std::pair<c::Field,s::BattleActionStage>,4> stages{{{c::startup,s::BattleActionStage::startup},
        {c::active,s::BattleActionStage::active},{c::recovery,s::BattleActionStage::recovery},{c::inter_hit_gap,s::BattleActionStage::inter_hit_gap}}};
    std::optional<s::BattleActionStage> stage;
    for(const auto& candidate:stages){const auto bit=field(candidate.first);if(bit==0)continue;
        if(bit!=1 || stage)throw std::invalid_argument("ambiguous FLGAME4 action stage");stage=candidate.second;}
    if(!stage)throw std::invalid_argument("missing FLGAME4 action stage");
    auto ticks=[&](c::Field k){const int n=rounded(field(k)*120.);if(n<0)throw std::invalid_argument("invalid FLGAME4 action timing");
        return static_cast<std::uint32_t>(n);};
    return s::BattleNominalTiming{*stage,ticks(c::subsequence_elapsed),ticks(c::phase_elapsed),ticks(c::phase_remaining),
        ticks(c::startup_length),ticks(c::active_length),ticks(c::recovery_length)};
}
inline s::BattleInventory<perception::Quad> regions(const float* body,unsigned known,unsigned count,unsigned boxes,
                                                    s::BattlePoint observer){
    s::BattleInventory<perception::Quad> result;
    if(body[known]!=1.)return result;
    const int n=rounded(body[count]*5.);if(n<0||n>5)throw std::invalid_argument("invalid FLGAME4 fighter region count");
    result.extent={s::BattleCoverage::complete,static_cast<std::size_t>(n)};
    for(int i=0;i<n;++i){perception::Quad q;for(int j=0;j<4;++j){const auto* v=body+boxes+8*i+2*j;
        q[j]={rounded(observer.x+v[0]*1280.),rounded(observer.y+v[1]*1000.)};}result.items.push_back(q);}
    return result;
}
inline bool body_withheld(const soku_list::Frame* objects,unsigned side,bool require_renderer){
    const auto source=objects?objects->fighters[side].source:soku_fighters::Source::unavailable;
    return source==soku_fighters::Source::hidden || (require_renderer && source==soku_fighters::Source::unavailable);
}
inline s::BattleGlobalFacts global_facts(const fusion::Features& feature){
    s::BattleGlobalFacts out;
    const auto* hud=feature.data()+fusion::hud;
    for(unsigned id=0;id<22;++id){
        if(hud[id]==0)continue;
        if(hud[id]!=1 || out.displayed_rule)throw std::invalid_argument("ambiguous displayed weather");
        out.displayed_rule=id;
    }
    if(hud[22]==0 || hud[22]==1)out.rule_active=hud[22]==1;
    if(hud[23]>=0)out.meter=static_cast<std::uint32_t>(rounded(hud[23]*1000.));
    for(unsigned i=0;i<13;++i){
        const auto flag=feature[fusion::weather_rules+i];
        if(flag==0 || flag==1){
            out.known_rules|=1u<<i;
            if(flag==1)out.enabled_rules|=1u<<i;
        }
    }
    return out;
}
inline s::BattleFighterFacts facts(const fusion::Features* measured,const soku_list::Frame* objects,unsigned observer,
                                   unsigned relative,const x::PublicFighter& f,const x::PublicFighter& perspective,
                                   bool require_renderer){
    const unsigned side=observer^relative;
    const bool visible=!body_withheld(objects,side,require_renderer);
    s::BattleFighterFacts out;
    if(visible)out.geometry_anchor=s::BattlePoint{f.x,f.y};
    const bool spirit_known=f.spirit>=0 && f.spirit<=1000;
    if(spirit_known)out.resources.push_back({0,double(f.spirit),{}});
    auto constraint=[&](s::BattleConstraintKind k,bool value){out.constraints.push_back({k,value,{},{}});};
    if(visible){
        constraint(s::BattleConstraintKind::hitstun,soku_fighters::hit_reaction(f.action));
        constraint(s::BattleConstraintKind::blockstun,f.action>=150 && f.action<=166);
    }
    if(!measured)return out;
    const auto& feature=*measured;
    if(visible){
        // A matching visible pose can establish immunity. A nonimmune pose alone
        // cannot disprove immunity; the independently sampled engine timer is private.
        if(objects && objects->fighters[side].source==soku_fighters::Source::measured &&
           feature[fusion::graze+6*relative+3]==1)
            constraint(s::BattleConstraintKind::projectile_invulnerable,true);
        const auto* body=feature.data()+fusion::own_body+relative*fusion::body_stride;
        out.nominal_timing=timing(body);
        if(!body_withheld(objects,observer,require_renderer)){
            const s::BattlePoint origin{perspective.x,perspective.y};
            out.attacks=regions(body,fusion::attack_known,fusion::attack_count,fusion::attack_regions,origin);
            out.hurts=regions(body,fusion::hurt_known,fusion::hurt_count,fusion::hurt_regions,origin);
        }
    }
    const auto* hud=feature.data()+fusion::hud+25+5*relative;
    const bool hand_visible=feature[fusion::hud+24]==1;
    if(hand_visible && hud[0]>=0 && hud[0]<=1)out.resources.push_back({1,double(rounded(hud[0]*5.)),5.});
    if(hand_visible && hud[1]>=0)out.resources.push_back({2,double(rounded(hud[1]*500.)),{}});
    if(hud[2]>=0 && hud[2]<=1){const double maximum=rounded(hud[2]*1000.);
        if(spirit_known && maximum>=f.spirit)out.resources.front().maximum=maximum;
        else out.resources.push_back({4,maximum,{}});}
    if(hand_visible && hud[4]==1 && hud[3]>=0 && hud[3]<=1)out.resources.push_back({3,double(rounded(hud[3]*5.)),{}});
    if(!objects)return out;
    const auto& physical=objects->fighters[side];
    if(physical.source==soku_fighters::Source::measured){
        auto flag=[&](perception::PoseFlag field,s::BattleConstraintKind kind){const auto v=physical.pose.read(static_cast<unsigned>(field));
            if(v>=0)constraint(kind,v!=0);};
        flag(perception::PoseFlag::guard_available,s::BattleConstraintKind::guard_available);
        flag(perception::PoseFlag::guarding,s::BattleConstraintKind::guarding);
        flag(perception::PoseFlag::cancellable,s::BattleConstraintKind::cancel);
        flag(perception::PoseFlag::melee_invincible,s::BattleConstraintKind::melee_invulnerable);
        flag(perception::PoseFlag::throw_invincible,s::BattleConstraintKind::throw_invulnerable);
        flag(perception::PoseFlag::armored,s::BattleConstraintKind::armored);
        if(physical.hitstop==0||physical.hitstop==1)constraint(s::BattleConstraintKind::hitstop,physical.hitstop!=0);
    }
    return out;
}
inline void objects(s::BattleSensing& capture,const soku_list::Frame& list,unsigned observer,std::uint64_t tick,
                    const std::array<int,2>& physical_roles,bool structured){
    if(!list.header.available || !list.header.camera_known)return;
    if(!soku_list::valid(list))throw std::invalid_argument("inconsistent FLGAME4 object list");
    using Status=soku_list::Status;
    std::unordered_map<int,s::BattleTrack> tracks;
    if(structured)for(const auto& row:list.entries){
        const auto& e=row.object;
        if(row.status==Status::measured && e.kind!=int(soku_sure::CombatKind::fighter_attack) &&
           e.id>0 && e.age>0 && static_cast<std::uint64_t>(e.age-1)<=tick)
            tracks.emplace(e.id,s::BattleTrack{static_cast<std::uint64_t>(e.id),tick-static_cast<std::uint64_t>(e.age-1)});
    }
    for(const auto& row:list.entries){
        if(row.status!=Status::measured && row.status!=Status::other_visual)continue;
        const auto& e=row.object;s::BattleEntity entity;
        entity.owner=static_cast<s::BattleSeat>(e.owner);entity.type=static_cast<std::uint32_t>(e.action);
        entity.position=s::BattlePoint{e.x,e.y};
        if(row.status==Status::measured){
            auto kind=static_cast<soku_sure::CombatKind>(e.kind);
            if(kind==soku_sure::CombatKind::fighter_attack)continue; // Already measured in the fighter's attack set.
            if(kind==soku_sure::CombatKind::companion)entity.kind=s::BattleEntityKind::summon;
            // The stock adapter identifies this Patchouli setup. Stationarity alone
            // does not identify a trap (it also occurs during projectile startup).
            else if(physical_roles[e.owner]==4 && e.action==815 && e.sequence==0)entity.kind=s::BattleEntityKind::trap;
            else if(kind==soku_sure::CombatKind::active_grazable || kind==soku_sure::CombatKind::active_other ||
                    kind==soku_sure::CombatKind::inactive_attack)entity.kind=s::BattleEntityKind::projectile;
            if(soku_sure::active(kind))entity.target_seats=static_cast<std::uint8_t>(1u<<(1u-static_cast<unsigned>(e.owner)));
            if(e.id>0 && e.age>0 && static_cast<std::uint64_t>(e.age-1)<=tick)
                entity.track=s::BattleTrack{static_cast<std::uint64_t>(e.id),tick-static_cast<std::uint64_t>(e.age-1)};
            if(structured && e.sequence>=0 && e.pose>=0){
                s::BattleEntitySample sample{static_cast<std::uint32_t>(e.sequence),static_cast<std::uint32_t>(e.pose)};
                if(auto parent=tracks.find(e.parent);parent!=tracks.end() && e.parent!=e.id)sample.parent=parent->second;
                if(e.age>1 && (e.armed_edge==0 || e.armed_edge==1))sample.activated=e.armed_edge==1;
                entity.sample=sample;
            }
            if(e.age>1)entity.velocity=perception::Velocity{e.vx,e.vy}; // Adapter differences visible positions.
            if(e.runtime_boxes>=0 && e.runtime_boxes<=5){
                if(soku_sure::active(kind))
                    for(int i=0;i<e.runtime_boxes;++i)entity.attacks.items.push_back(e.regions[i]);
                entity.attacks.extent.coverage=soku_sure::active(kind) && e.hit_boxes>e.runtime_boxes ?
                    s::BattleCoverage::partial:s::BattleCoverage::complete;
            }
        }
        s::BattleDisclosure<s::BattleEntity> published;published.per_seat[observer]=std::move(entity);capture.entities.push_back(std::move(published));
    }
    // Counts of hidden/offscreen native nodes are private. Publish only the measured visible count when enumeration is complete.
    capture.entity_extent[observer].coverage=list.complete()?s::BattleCoverage::complete:s::BattleCoverage::partial;
    if(list.complete())capture.entity_extent[observer].visible_total=capture.entities.size();
}
}

inline strategy::BattleFrame make_public_observation(const std::array<float,26>& own_base,const fightlab_fusion::Features* own_fusion,
        const soku_list::Frame* same_tick_objects,strategy::BattleObservationStamp stamp,
        std::optional<strategy::MoveId> own_applied,std::optional<std::uint64_t> applied_at,
        bool terminal=false,bool active=true,bool require_renderer=false,bool structured=false){
    namespace s=strategy;using namespace observation_detail;
    const auto side=static_cast<unsigned>(stamp.observer);
    if(side>1 || (applied_at && (!own_applied || *applied_at>stamp.tick)))
        throw std::invalid_argument("invalid observer or input timestamp");
    const auto self=fighter(own_base.data()),foe=fighter(own_base.data()+8);
    auto result=exchange::battle_frame(stamp.tick,stamp.round,self,foe,own_applied.value_or(0),own_applied.has_value(),terminal,active);
    result.applied_at=applied_at;
    constexpr auto hud_fields=static_cast<std::uint16_t>(s::BattleField::character)|
        static_cast<std::uint16_t>(s::BattleField::hp)|static_cast<std::uint16_t>(s::BattleField::resource);
    if(body_withheld(same_tick_objects,side,require_renderer))result.self=s::disclose_battle_fighter(result.self,hud_fields);
    if(body_withheld(same_tick_objects,1-side,require_renderer))result.foe=s::disclose_battle_fighter(result.foe,hud_fields);
    s::BattleSensing capture;
    if(structured && own_fusion)capture.global.per_seat[side]=global_facts(*own_fusion);
    capture.fighters[side].per_seat[side]=facts(own_fusion,same_tick_objects,side,0,self,self,require_renderer);
    capture.fighters[1-side].per_seat[side]=facts(own_fusion,same_tick_objects,side,1,foe,self,require_renderer);
    if(same_tick_objects)objects(capture,*same_tick_objects,side,stamp.tick,
        side==0?std::array<int,2>{self.character,foe.character}:std::array<int,2>{foe.character,self.character},structured);
    result.public_view=s::make_battle_public_view(std::move(stamp),capture);
    return result;
}
} // namespace fightlab::hisoutensoku
