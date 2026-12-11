#pragma once
#include "fusion_features.hpp"
#include "fighter_states.hpp"
#include "object_list_encoding.hpp"
#include "../../../framework/perception/spacing.hpp"

namespace fightlab_fusion::focus {
// Model view of v7 evidence. The wire keeps every measured corner for exact
// collision queries, rotations, replay inspection and older policies.
constexpr unsigned spacing=0, reach=9, fixed=13, body=fixed+113, body_size=56;
constexpr unsigned projectile=body+2*body_size;
constexpr std::array<unsigned,28> projectile_fields{
    present, entity_fields+3,entity_fields+4,entity_fields+5,entity_fields+6,entity_fields+7,
    entity_fields+8,entity_fields+9,entity_fields+10,entity_fields+11,entity_fields+12,
    entity_fields+13,entity_fields+14,entity_fields+15,entity_fields+18,entity_fields+19,
    entity_fields+24,entity_fields+25,velocity_known,geometry_known,overlap,sweep_known,swept,
    entry_time,relative_x,relative_y,linked_phantom,age_exceeds_action};
constexpr unsigned projectile_size=unsigned(projectile_fields.size())+20;
constexpr unsigned width=projectile+4*projectile_size;
constexpr char layout[]="soku-focus-v1", fighter_layout[]="soku-fighter-states-v1";
constexpr unsigned duplicated=18; // 12 weather rules, 2 card types, 2 payment masks, 2 phantom applicability bits.
constexpr unsigned fighter_fixed_width=width-duplicated, fighter_state_offset=fighter_fixed_width+soku_list::width;
constexpr unsigned fighter_width=fighter_state_offset+soku_fighters::width;
static_assert(fighter_width==576);
constexpr char skill_layout[]="soku-skill-context-v1";
constexpr unsigned skill_width=fighter_width+soku_skills::width;
constexpr unsigned context_size=soku_skills::per_fighter+5+5+3+soku_fighters::per_fighter+2+2;
constexpr auto context_columns(unsigned side) {
    std::array<unsigned,context_size> columns{};
    unsigned n=0;
    auto add=[&](unsigned start,unsigned count) { for(unsigned i=0;i<count;++i) columns[n++]=start+i; };
    add(fighter_width+side*soku_skills::per_fighter,soku_skills::per_fighter);
    add(fixed+cards+5*side,5);        // Visible hand in playing order; negative sentinel survives.
    add(fixed+25+5*side,5);           // Hand count, gauge, max spirit, lead cost, visibility.
    add(fixed+card_play+3*side,3);    // Effective payment cost, affordability, lead mechanic.
    add(fighter_state_offset+side*soku_fighters::per_fighter,soku_fighters::per_fighter);
    add(reach+2*side,2);
    add(fixed+22,2);                  // Active weather and its public meter.
    return columns;
}
constexpr std::array context_index{context_columns(0),context_columns(1)};
static_assert(skill_width==606 && context_size==49);

inline int region_count(float count) { return std::clamp(int(std::lround(count*5)),0,5); }
inline void bounds(float *dst,const float *corners,int count) {
    for (int i=0;i<count;++i,dst+=4,corners+=8) {
        dst[0]=std::min({corners[0],corners[2],corners[4],corners[6]});
        dst[1]=std::min({corners[1],corners[3],corners[5],corners[7]});
        dst[2]=std::max({corners[0],corners[2],corners[4],corners[6]});
        dst[3]=std::max({corners[1],corners[3],corners[5],corners[7]});
    }
}
// Minimum separation among vertically aligned, nonempty measured AABBs.
// The independent exact quad overlap bit remains authoritative for contact.
inline float horizontal_gap(const float *attacks,int num_attacks,const float *hurts,int num_hurts) {
    float best=std::numeric_limits<float>::infinity();
    for(int i=0;i<num_attacks;++i) for(int j=0;j<num_hurts;++j) {
        const auto *a=attacks+4*i,*h=hurts+4*j;
        if(a[0]>=a[2] || a[1]>=a[3] || h[0]>=h[2] || h[1]>=h[3] || a[3]<h[1] || h[3]<a[1]) continue;
        best=std::min(best,std::max({0.f,h[0]-a[2],a[0]-h[2]}));
    }
    return std::isfinite(best) ? best : -1.f;
}
inline void encode(float *out,const float *base,const float *raw,const float *previous,bool fighters=false) {
    const unsigned shift=fighters ? duplicated : 0;
    std::fill_n(out,width-shift,0.f);
    fightlab::perception::write_spacing(out,base,previous,1280.f/32,1000.f/32);
    float *dst=out+fixed;
    if(fighters) {
        dst=std::copy_n(raw,card_play,dst);
        for(unsigned side=0;side<2;++side) dst=std::copy_n(raw+card_play+4*side+1,3,dst);
    } else {
        dst=std::copy_n(raw,weather_rules,dst);
        for(unsigned i=0;i<13;++i) if(i!=9) *dst++=raw[weather_rules+i];
    }
    for(unsigned side=0;side<2;++side)
        for(unsigned i:{0u,1u,3u,4u}) *dst++=raw[graze+6*side+i];
    for(unsigned side=0;side<2;++side)
        for(unsigned i:{0u,1u,4u,5u,8u,10u}) if(!fighters || i!=0) *dst++=raw[phantom+11*side+i];
    std::copy_n(raw+field_summary,26,dst);
    for(unsigned side=0;side<2;++side) {
        const auto *b=raw+own_body+side*body_stride;
        auto *compact=out+body-shift+side*body_size;
        std::copy_n(b,16,compact);
        bounds(compact+16,b+attack_regions,region_count(b[attack_count]));
        bounds(compact+36,b+hurt_regions,region_count(b[hurt_count]));
    }
    for(unsigned side=0;side<2;++side) {
        const auto *a=out+body-shift+side*body_size,*h=out+body-shift+(1-side)*body_size;
        const bool known=a[attack_known]>0 && h[hurt_known]>0;
        out[reach+2*side]=float(known);
        out[reach+2*side+1]=known ? horizontal_gap(a+16,region_count(a[attack_count]),h+36,region_count(h[hurt_count])) : -1.f;
    }
    for(unsigned i=0;i<projectile_slots;++i) {
        const float *s=raw+projectiles+i*projectile_stride;
        if (!s[present]) continue;
        float *p=out+projectile-shift+i*projectile_size;
        for(auto field:projectile_fields) *p++=s[field];
        bounds(p,s+regions,region_count(s[entity_fields+24]));
    }
}
} // namespace fightlab_fusion::focus
