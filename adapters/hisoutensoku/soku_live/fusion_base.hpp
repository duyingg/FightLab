#pragma once
#include "../../../framework/perception/fighter.hpp"

namespace fightlab_fusion {
using FighterBase = fightlab::perception::Fighter;
constexpr unsigned fighter_width=fightlab::perception::fighter_width;
constexpr unsigned held_offset=2*fighter_width, held_width=10, base_width=held_offset+held_width;

inline FighterBase fighter_base(std::uint32_t character,float x,float y,std::uint32_t action,
                                std::uint32_t action_frame,int hp,int spirit,int direction) {
    // Primary resource is a common slot. Soku supplies spirit in v7 units.
    FighterBase common{float(character),x/1280.f,y/1000.f,float(action)/1000.f,
                       float(action_frame)/1000.f,float(hp)/10000.f,0.f,float(direction)};
    fightlab::perception::FighterPatch soku;
    soku.resource=spirit/1000.f;
    return fightlab::perception::merge(common,soku);
}
inline auto perspective_base(const FighterBase &own,const FighterBase &opponent,std::uint16_t held) {
    return fightlab::perception::seat_view<held_width>(own,opponent,held);
}
} // namespace fightlab_fusion
