#pragma once

#include "strategy/battle_state.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace fightlab::hisoutensoku::exchange {
using strategy::MoveId;
inline constexpr char schema[]="hisoutensoku-1.10a:visible-duel4-v2";

struct PublicFighter {
    int character, action, action_frame;
    double x, y;                   // Original world pixels, y upward.
    int hp, spirit, facing;        // Capacity 10000 HP and 1000 spirit, facing +/-1.
};

enum Phase : MoveId { neutral, approach, retreat, airborne, blockstun, forced_reaction,
                      melee, shot, skill, spell_card, recovery, other };
enum Command : MoveId { no_key, forward_key, back_key, crouch_key, jump_key,
                        button_a, button_b, button_c, button_d, switch_card, use_card };

inline const char* phase_name(MoveId phase) {
    static constexpr std::array<const char*,12> names{"neutral","approach","retreat","air_movement","blockstun",
        "forced_reaction","melee","shot","skill","spell_card","recovery","other"};
    return names.at(phase);
}
inline const char* visible_intent(MoveId phase) {
    switch (phase) {
    case neutral:return "waiting";
    case approach:return "closing";
    case retreat:return "withdrawing";
    case airborne:return "air_mobility";
    case blockstun:return "blocking_contact";
    case forced_reaction:return "forced_reaction";
    case melee:case shot:case skill:case spell_card:return "attacking";
    case recovery:return "recovering";
    default:return "unclassified";
    }
}
inline const char* command_name(MoveId family) {
    static constexpr std::array<const char*,11> names{"neutral","forward","back","crouch","jump","A","B","C","D","switch_card","use_card"};
    return names.at(family);
}
inline MoveId visible_phase(int action) {
    if (action>=0 && action<=3) return neutral;
    if (action==4 || action==200 || action==202 || action==206) return approach;
    if (action==5 || action==201 || action==203 || action==207) return retreat;
    if ((action>=6 && action<=9) || (action>=208 && action<=212) || action==214 || action==218 || action==219) return airborne;
    if (action>=150 && action<=166) return blockstun;
    if (action>=50 && action<150) return forced_reaction;
    if (action>=300 && action<400) return melee;
    if (action>=400 && action<500) return shot;
    if (action>=500 && action<600) return skill;
    if (action>=600 && action<700) return spell_card;
    return action==10 || action==204 || action==215 ? recovery : other;
}

inline const std::vector<MoveId>& legal_replies() {
    static const std::vector<MoveId> phases{neutral,approach,retreat,airborne,blockstun,forced_reaction,melee,shot,skill,spell_card,recovery,other};
    return phases;
}
inline bool legal_physical(MoveId mask) {
    return mask<1024 && (mask&3u)!=3u && (mask&12u)!=12u;
}
inline MoveId canonical_input(MoveId mask,int facing) {
    if (!legal_physical(mask) || (facing!=1 && facing!=-1)) throw std::invalid_argument("illegal physical input or unknown facing");
    return facing==1 ? mask : (mask&~12u)|((mask&4u)<<1)|((mask&8u)>>1);
}
inline MoveId physical_input(MoveId canonical,int facing) { return canonical_input(canonical,facing); }

inline MoveId command_family(const std::array<MoveId,4>& absolute_keys,int start_facing) {
    std::array<MoveId,4> keys{};
    for (std::size_t i=0;i<keys.size();++i) keys[i]=canonical_input(absolute_keys[i],start_facing);
    // The first button-bearing update takes precedence over movement preparation.
    // Multiple simultaneous buttons use card use, switch, A, B, C, D in order.
    for (auto k:keys) {
        if (k&512u) return use_card;
        if (k&256u) return switch_card;
        if (k&16u) return button_a;
        if (k&32u) return button_b;
        if (k&64u) return button_c;
        if (k&128u) return button_d;
    }
    for (auto k:keys) {
        if (k&1u) return jump_key;
        if (k&2u) return crouch_key;
        if (k&4u) return back_key;
        if (k&8u) return forward_key;
    }
    return no_key;
}
inline std::array<MoveId,4> representative_input(MoveId family,int facing) {
    static constexpr std::array<MoveId,11> canonical{0,8,4,2,1,16,32,64,128,256,512};
    const auto mask=physical_input(canonical.at(family),facing);
    return {mask,mask,mask,mask};
}

inline strategy::BattleFighter fighter(const PublicFighter& src) {
    if (src.character<0 || src.character>=20 || src.action<0 || src.action_frame<0 ||
        (src.facing!=1 && src.facing!=-1) || !std::isfinite(src.x) || !std::isfinite(src.y))
        throw std::invalid_argument("unavailable public fighter observation");
    strategy::BattleFighter f{};
    f.character=MoveId(src.character);f.action=MoveId(src.action);f.phase=visible_phase(src.action);
    f.action_frame=std::uint32_t(src.action_frame);f.x=src.x/1280.;f.y=src.y/1000.;
    f.hp=std::clamp(src.hp/10000.,0.,1.);f.facing=src.facing;
    // Engine arithmetic can temporarily publish negative spirit (guard break).
    // Keep the signed measurement in the original trace; it is outside the public balance scale.
    if(src.spirit>=0 && src.spirit<=1000)f.resource=src.spirit/1000.;
    else f.known &= ~static_cast<std::uint16_t>(strategy::BattleField::resource);
    return f;
}
inline strategy::BattleFrame battle_frame(std::uint64_t tick,std::uint64_t round,const PublicFighter& self,
        const PublicFighter& foe,MoveId own_applied,bool acknowledged,bool terminal=false,bool active=true) {
    strategy::BattleFrame frame{};
    frame.tick=tick;frame.round=round;frame.self=fighter(self);frame.foe=fighter(foe);
    frame.applied=own_applied;frame.acknowledged=acknowledged;frame.terminal=terminal;frame.active=active;
    return frame;
}
} // namespace fightlab::hisoutensoku::exchange
