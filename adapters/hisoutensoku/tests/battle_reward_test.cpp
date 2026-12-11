#include "../native/battle_reward.hpp"

#include <cassert>
#include <cmath>

using namespace fightlab::battle_reward;

int main() {
    static_assert(!reaches_limit(99) && reaches_limit(100) && reaches_limit(108));
    static_assert(!long_round(7200) && long_round(7201));
    static_assert(!heavy_combo(4000) && heavy_combo(4001));
    static_assert(!low_conversion(0,0) && !low_conversion(3,10) && low_conversion(2,10));

    Counts counts;
    ComboProgress combo;
    combo.observe(counts, 96, 4000);
    combo.observe(counts, 108, 4001);
    combo.observe(counts, 112, 4500);
    combo.finish(counts);
    assert(counts.events[ring_out] == 1 && counts.events[large_combo] == 1 && counts.combos == 1);

    SpellProgress spell;
    spell.begin();
    spell.damage(counts, 999);
    spell.damage(counts, 1002);
    spell.finish(counts, true);
    assert(counts.events[spell_damage] == 2 && counts.events[empty_spell] == 0);
    spell.begin();
    spell.finish(counts, false);
    spell.begin();
    spell.finish(counts, true);
    assert(counts.events[empty_spell] == 1);

    const Weights weights = default_weights();
    assert(std::abs(reward_delta({},counts,weights,true) - (.10+.15+.16-.08)) < 1e-6);
    assert(reward_delta(counts,counts,weights,false) == 0.);

    Counts recent;
    recent.combos = 10;
    recent.finished_circles = 2;
    assert(count(recent,low_ring_out_rate,false) == 0 && count(recent,low_ring_out_rate,true) == 1);
    recent.unknown |= 1u << low_ring_out_rate;
    assert(count(recent,low_ring_out_rate,true) == 0);
    assert(progresses({},recent) && !progresses(recent,{}));
}
