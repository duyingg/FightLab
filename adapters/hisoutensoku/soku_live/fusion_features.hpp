#pragma once
#include "fusion_base.hpp"
#include "../../../framework/perception/geometry.hpp"
#include "../../../framework/perception/projectiles.hpp"

#if defined(FIGHTLAB_EXTERNAL_SURE) || defined(FIGHTLAB_EXTERNAL_SURE_HEADERS)
#include <adapter.hpp>
#include <entity_fields.hpp>
#else
#include "sure_v4/adapter.hpp"
#include "sure_v4/entity_fields.hpp"
#endif
#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <vector>

namespace fightlab_fusion {
inline constexpr char adapter_schema_sha[] = "8928bcd2effaa3ba19cdc3ae3d31a48fec9dcf4bc091549c6be5048dbeb95b34";
inline constexpr char contract[] = "fightlab-fusion-v7|th123-1.10a|sure=soku110a-youmu-v4:8928bcd2effaa3ba19cdc3ae3d31a48fec9dcf4bc091549c6be5048dbeb95b34|base26=own8,opp8,own10physical|ext640=hud35,cards10,play8,payment2,weather13,graze12,phantom2x11,summary26,own96,opp96,enemy4x80|body=phase11,sequence,attackKnown,count,hurtKnown,count,attack5x8,hurt5x8|slot=mask,entity26,velocityKnown,geomKnown,overlap,sweepKnown,swept,eta,anchorDistance,dx,dy,active,trap,linkedPhantom,ageExceedsOwnerFrame,quad5x8|geometry=Yup,relativeToObserver1280x1000,union,satClosed,sweepStaticHurt24|rank=overlap,swept,eta,active,distanceToHurtOrAnchor,id|counts=/32";
inline constexpr char protocol[] = "76cf0d84823ccda3ff49cf087a844f767dcf162449adb8a5defb90923ac82444";
enum Offset : unsigned {
    hud=0, cards=35, card_play=45, payment=53, weather_rules=55, graze=68, phantom=80,
    field_summary=102, own_body=128, opponent_body=224, projectiles=320, width=640
};
constexpr unsigned body_stride=96, projectile_slots=fightlab::perception::projectile_slots, projectile_stride=80;
using Features = std::array<float,width>;
using Wire = std::array<Features,2>;
using ObjectRow = std::array<float,projectile_stride>;
using ObjectRows = std::vector<ObjectRow>;
using Quad = soku_sure::HitRegion; // Ordered world corners, right-positive X, up-positive Y.
static_assert(projectiles + projectile_slots * projectile_stride == width);
enum SummaryIndex : unsigned {
    field_known=field_summary, object_count, own_kinds, opponent_kinds=own_kinds+5,
    own_projectiles=opponent_kinds+5, enemy_projectiles, enemy_overflow,
    own_geometry_known, opponent_geometry_known, enemy_current, enemy_swept, own_current, own_swept,
    own_body_overlap, opponent_body_overlap, enemy_velocities, enemy_launched, enemy_traps
};
static_assert(enemy_traps + 1 == own_body);
enum BodyIndex : unsigned {
    phase=0, sequence=11, attack_known=12, attack_count=13, hurt_known=14, hurt_count=15,
    attack_regions=16, hurt_regions=56
};
enum SlotIndex : unsigned {
    present=0, entity_fields=1, velocity_known=27, geometry_known, overlap, sweep_known, swept,
    entry_time, anchor_distance, relative_x, relative_y, is_active, trap, linked_phantom,
    age_exceeds_action, regions
};
static_assert(regions + 5 * 8 == projectile_stride);

// Adapter stock/module.cpp::observe and stock/engine.cpp::observe map the same SDK view on
// opposite ends of its socket. Retain their physical held input and exact seat/base order here.
template<class Fighter>
inline auto seat_bases(const Fighter &left,const Fighter &right,uint16_t left_keys,uint16_t right_keys) {
    const auto view=[](const Fighter &fighter) {
        const auto &body=fighter.objectBase;
        return fighter_base(fighter.characterIndex,body.position.x,body.position.y,uint32_t(body.action),
                            body.frameCount,body.hp,fighter.currentSpirit,body.direction);
    };
    const auto first=view(left), second=view(right);
    return std::array{perspective_base(first,second,left_keys),perspective_base(second,first,right_keys)};
}

using BodyEvidence = fightlab::perception::BodySlots<Quad,5>;
using Bodies = std::array<BodyEvidence,2>; // Own first, opponent second.

inline void write_quads(float *dst, const std::array<Quad,5> &quads, int count, float x, float y) {
    for (int i=0; i<count; ++i)
        for (const auto &p : quads[i]) {
            *dst++ = (p[0]-x)/1280.f;
            *dst++ = (p[1]-y)/1000.f;
        }
}

struct Coverage {
    bool known{}, now{}, forecast_known{}, forecast{};
    double eta=std::numeric_limits<double>::infinity();
    double distance2=std::numeric_limits<double>::infinity();
};
inline Coverage coverage(const soku_sure::Entity &entity, const BodyEvidence &target, bool rank) {
    Coverage c;
    c.known=target.hurt_boxes>=0 && target.hurt_boxes<=5 &&
            entity.runtime_boxes>=0 && entity.runtime_boxes<=5;
    const auto kind=static_cast<soku_sure::CombatKind>(entity.kind);
    const bool active=soku_sure::active(kind) || kind==soku_sure::CombatKind::fighter_attack;
    c.forecast_known=c.known && active && entity.age>1;
    if (!c.known || !active) return c;
    const double vx=c.forecast_known ? entity.vx : 0, vy=c.forecast_known ? entity.vy : 0;
    for (int i=0;i<entity.runtime_boxes;++i) for (int j=0;j<target.hurt_boxes;++j) {
        const auto &a=entity.regions[i], &b=target.hurts[j];
        // Ranking needs the distance only for nondegenerate regions. For
        // unranked pairs sweep_pair already performs the degeneracy check.
        if (rank && (!fightlab::perception::has_area(a) || !fightlab::perception::has_area(b))) continue;
        double entry, exit_time;
        if (fightlab::perception::sweep_pair(a,b,vx,vy,24,entry,exit_time)) {
            c.now |= entry==0;
            if (c.forecast_known) { c.forecast=true; c.eta=std::min(c.eta,entry); }
        }
        if (c.now) { c.distance2=0; return c; }
        if (rank) c.distance2=std::min(c.distance2,fightlab::perception::edge_distance2(a,b));
    }
    return c;
}

inline void write_fixed(Features &out, const soku_sure::Observation &o) {
    std::copy(o.hud.begin(),o.hud.end(),out.begin()+hud);
    std::transform(o.weather_rules.begin(),o.weather_rules.end(),out.begin()+weather_rules,[](int v){return float(v);});
    for (unsigned side=0;side<2;++side) {
        for (unsigned i=0;i<5;++i) {
            const int id=o.cards[side][i];
            out[cards+side*5+i]=id<0 ? float(id) : id/256.f;
        }
        const auto &play=o.card_play[side];
        constexpr float play_scale[]{2,5,1,3};
        for (unsigned i=0;i<4;++i)
            out[card_play+4*side+i]=play[i]<0 ? -1.f : play[i]/play_scale[i];
        const int mask=o.spell_payment_mask[side];
        out[payment+side]=mask<0 ? -1.f : mask/31.f;
        const auto g=o.graze[side].features();
        std::transform(g.begin(),g.end(),out.begin()+graze+side*g.size(),[](int v){return float(v);});
        const auto &slot=o.youmu_phantom[side];
        const auto &p=slot.position;
        float *f=out.data()+phantom+11*side;
        f[0]=float(slot.applicable); f[1]=float(p.known());
        if (p.known()) {
            f[2]=p.x/1280.f; f[3]=p.y/1000.f;
            f[4]=slot.from_owner[0]/1280.f; f[5]=slot.from_owner[1]/1000.f;
            f[6]=slot.to_opponent[0]/1280.f; f[7]=slot.to_opponent[1]/1000.f;
            f[8]=p.sequence/100.f; f[9]=p.entity_id/65536.f; f[10]=float(p.anchor_in_view);
        }
    }
}

struct Candidate {
    const soku_sure::Entity *entity{};
    Coverage contact;
    double anchor2{}, rank_distance2{};
    auto key() const {
        return std::make_tuple(!contact.now,!contact.forecast,contact.eta,
            !soku_sure::active(static_cast<soku_sure::CombatKind>(entity->kind)),
            rank_distance2,entity->id);
    }
};
inline void write_slot(float *f, const Candidate &candidate, const soku_sure::Observation &o,
                       float self_x, float self_y) {
    const auto &e=*candidate.entity;
    const auto &c=candidate.contact;
    f[present]=1;
    // Corresponds one-for-one to describe.object_fields (before hit_regions).
    constexpr float scale[]={65536,65536,1,1000,100,100,120,1,5,1,1,1,1000,60,1,1,
                             1280,1000,32,32,1280,1000,1280,1000,5,5};
    unsigned i=0;
    soku_sure::entity_fields(e,[&](auto v){ f[entity_fields+i]=float(v)/scale[i]; ++i; });
    f[velocity_known]=float(e.age>1); f[geometry_known]=float(c.known); f[overlap]=float(c.now);
    f[sweep_known]=float(c.forecast_known); f[swept]=float(c.forecast);
    f[entry_time]=c.forecast ? float(c.eta/24) : 0.f;
    f[anchor_distance]=float(std::sqrt(candidate.anchor2)/1280);
    f[relative_x]=(e.x-self_x)/1280.f; f[relative_y]=(e.y-self_y)/1000.f;
    f[is_active]=float(soku_sure::active(static_cast<soku_sure::CombatKind>(e.kind)));
    f[trap]=float(e.parked>=6);
    const auto &p=o.youmu_phantom[e.owner].position;
    f[linked_phantom]=float(p.known() && p.entity_id && p.entity_id==e.id);
    const auto owner_frame=fighter_width*unsigned(e.owner)+fightlab::perception::move_frame;
    f[age_exceeds_action]=float(e.age>1 && (e.age-1)>std::lround(o.base[owner_frame]*1000.f));
    if (e.runtime_boxes>=0 && e.runtime_boxes<=5)
        write_quads(f+regions,e.regions,e.runtime_boxes,self_x,self_y);
}

// An omitted Bodies argument represents an offline adapter frame without joined same-tick PAT/hurt evidence.
// Every adapter object contributes before top-four selection. Multiple overlapping boxes count once per object.
// When requested, rows includes both owners' projectile and setup objects in adapter order.
inline Features project(const soku_sure::Observation &o, const Bodies &bodies={}, ObjectRows *rows=nullptr) {
    Features out{};
    if (rows) {
        rows->clear();
        if (o.objects_known) rows->reserve(o.objects.size());
    }
    write_fixed(out,o);
    const float self_x=o.base[1]*1280.f, self_y=o.base[2]*1000.f;
    out[field_known]=float(o.objects_known);
    // The SURE field contains at most one fighter attack per owner. A known
    // field without such an entity is authoritative evidence of an empty set.
    std::array<const soku_sure::Entity *,2> fighter_attacks{};
    for (unsigned side=0;side<2;++side) {
        const auto &b=bodies[side];
        float *f=out.data()+own_body+side*body_stride;
        const bool known=b.hurt_boxes>=0 && b.hurt_boxes<=5;
        std::copy(b.timing.begin(),b.timing.end(),f+phase);
        f[sequence]=b.sequence_id<0 ? -1.f : b.sequence_id/100.f;
        f[hurt_known]=float(known);
        if (known) {
            f[hurt_count]=b.hurt_boxes/5.f;
            write_quads(f+hurt_regions,b.hurts,b.hurt_boxes,self_x,self_y);
        }
        out[own_geometry_known+side]=float(o.objects_known && known);
    }
    if (o.objects_known) out[object_count]=float(o.objects.size())/32.f;
    std::array<Candidate,projectile_slots> best{};
    for (const auto &e : o.objects) {
        if (!o.objects_known) break;
        if (e.owner<0 || e.owner>1 || e.kind<1 || e.kind>5) continue;
        const unsigned side=unsigned(e.owner);
        out[own_kinds+5*side+e.kind-1]+=1.f/32;
        if (e.kind==int(soku_sure::CombatKind::fighter_attack)) {
            fighter_attacks[side]=&e;
            continue;
        }
        if (e.kind>int(soku_sure::CombatKind::inactive_attack)) continue;
        out[own_projectiles+side]+=1.f/32;
        const auto c=coverage(e,bodies[1-side],side==1);
        const unsigned current=side ? enemy_current : own_current;
        out[current]+=float(c.now)/32; out[current+1]+=float(c.forecast)/32;
        if (side!=1 && !rows) continue;
        const double dx=double(e.x)-self_x, dy=double(e.y)-self_y;
        const double anchor2=dx*dx+dy*dy;
        Candidate candidate{&e,c,anchor2,std::isfinite(c.distance2) ? c.distance2 : anchor2};
        if (rows) {
            rows->push_back({});
            write_slot(rows->back().data(),candidate,o,self_x,self_y);
        }
        if (side!=1) continue;
        out[enemy_velocities]+=float(e.age>1)/32;
        out[enemy_launched]+=float(e.launched!=0)/32;
        out[enemy_traps]+=float(e.parked>=6)/32;
        fightlab::perception::offer_threat(best,candidate);
    }
    for (unsigned side=0;side<2;++side) {
        const auto &body=bodies[side], &target=bodies[1-side];
        const auto *entity=fighter_attacks[side];
        const int measured=entity ? entity->runtime_boxes : (o.objects_known ? 0 : -1);
        using View=fightlab::perception::RegionView<Quad,5>;
        const auto attack=View{body.attack_boxes,body.attacks}.with_adapter(
            {measured,entity ? entity->regions : body.attacks});
        float *f=out.data()+own_body+side*body_stride;
        out[own_body_overlap+side]=-1.f;
        if (!attack.known()) continue;
        f[attack_known]=1;
        f[attack_count]=attack.count/5.f;
        write_quads(f+attack_regions,attack.regions,attack.count,self_x,self_y);
        if (target.hurt_boxes<0 || target.hurt_boxes>5) continue;
        float &contact=out[own_body_overlap+side];
        contact=0;
        for (int a=0;a<attack.count && !contact;++a) for (int h=0;h<target.hurt_boxes;++h) {
            double enter,exit;
            if (fightlab::perception::sweep_pair(attack.regions[a],target.hurts[h],0,0,0,enter,exit)) { contact=1; break; }
        }
    }
    out[enemy_overflow]=std::max(0.f,out[enemy_projectiles]-projectile_slots/32.f);
    for (unsigned i=0;i<best.size() && best[i].entity;++i)
        write_slot(out.data()+projectiles+i*projectile_stride,best[i],o,self_x,self_y);
    return out;
}
} // namespace fightlab_fusion
