#pragma once
#include "stock_card_tables.hpp"
#include <array>
#include <cstdint>
#include <istream>
#include <ostream>
#include <stdexcept>

namespace soku_skills {
constexpr std::array<int,5> commands{623,236,421,214,22};
constexpr int unavailable=-1, absent=-2;
constexpr unsigned stride=3, per_fighter=commands.size()*stride, width=2*per_fighter;
struct Source {
    std::int32_t role=unavailable;
    // Original 1.10a installed-skill bytes at 0x6c4 and effective levels at 0x6a4.
    std::array<std::uint8_t,16> learned{}, effective{};
};
using Pair=std::array<Source,2>;
static_assert(sizeof(Pair)==72);
inline bool acquired(const Pair &p) { return p[0].role>=0 && p[0].role<20 && p[1].role>=0 && p[1].role<20; }
inline Pair perspective(const Pair &p,unsigned seat) { return {p[seat],p[1-seat]}; }
inline void write(std::ostream &out,const Pair &p) {
    if(!out.write(reinterpret_cast<const char*>(p.data()),sizeof(p))) throw std::runtime_error("Cannot write skill maps");
}
inline Pair read(std::istream &in) {
    Pair p;
    if(!in.read(reinterpret_cast<char*>(p.data()),sizeof(p)) || !acquired(p)) throw std::runtime_error("Invalid skill maps");
    return p;
}
struct Skill { int id,learned,effective; };
inline Skill selected(const Source &s,int command) {
    if(s.role<0 || s.role>=20) return {unavailable,unavailable,unavailable};
    const auto &binding=soku_cards::skillCommands[s.role];
    const int count=binding[4] ? 5 : 4;
    int slot=0;
    while(slot<count && binding[slot]!=command) ++slot;
    if(slot==count) return {absent,absent,absent};
    int chosen=-1;
    for(int i=slot;i<count*3;i+=count) {
        if(!(soku_cards::skillMasks[s.role]&(1u<<i)) || (s.learned[i]&0x80)) continue;
        if(chosen>=0 || s.learned[i]>4) return {unavailable,unavailable,unavailable};
        chosen=i;
    }
    if(chosen<0) return {unavailable,unavailable,unavailable};
    return {100+chosen,s.learned[chosen],s.effective[chosen]<=4 ? int(s.effective[chosen]) : unavailable};
}
inline void encode(float *dst,const Pair &p,const float *base) {
    for(unsigned side=0;side<2;++side) {
        if(p[side].role>=0 && base[side*8]!=p[side].role) throw std::runtime_error("Skill source and fighter role disagree");
        for(int command:commands) {
            const auto skill=selected(p[side],command);
            *dst++=skill.id<0 ? float(skill.id) : (skill.id-100)/16.f;
            *dst++=skill.learned<0 ? float(skill.learned) : skill.learned/4.f;
            *dst++=skill.effective<0 ? float(skill.effective) : skill.effective/4.f;
        }
    }
}
}
