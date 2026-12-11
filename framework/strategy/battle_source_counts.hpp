#pragma once
#include "battle_state.hpp"

namespace fightlab::strategy::detail {
// All samples from an original match contribute one vote. Keep a split only
// where both perspectives actually supplied evidence for the same lookup.
template<class Counts> struct BattleSourceCounts {
    Counts pooled;
    unsigned lanes{};
    std::unique_ptr<std::array<Counts,2>> separate;
    template<class Add> void record(unsigned lane,Add add) {
        const unsigned bit=1u<<lane;
        if(lanes && !(lanes&bit) && !separate){
            separate=std::make_unique<std::array<Counts,2>>();
            (*separate)[1-lane]=pooled;
        }
        lanes|=bit;
        if(separate)add((*separate)[lane]);
        add(pooled);
    }
    unsigned selected(unsigned wanted) const {return (lanes&wanted)?(lanes&wanted):lanes;}
    const Counts& get(unsigned wanted) const {
        const auto used=selected(wanted);
        if(!separate || used==lanes)return pooled;
        return (*separate)[used==2?1:0];
    }
};
}
