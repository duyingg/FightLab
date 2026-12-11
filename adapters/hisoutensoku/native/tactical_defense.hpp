#pragma once
#include "battle_reward.hpp"
#include <algorithm>

namespace fightlab::tactical_reward {
namespace br = fightlab::battle_reward;

struct DefenseEvents {
    unsigned clean_graze{}, graze_conversion{}, punished_guard_breaks{};
};

constexpr bool guard_broken(unsigned action) { return action == 143 || action == 145; }

// An observed graze only earns credit after an uninterrupted clean escape.
// Cluster nearby contacts into a single exchange, with a cooldown per side.
class DefenseWindow {
    DefenseEvents events{};
    unsigned remaining{}, cooldown{}, break_remaining{};
    bool connected_hit{};

public:
    void end_round() { remaining=break_remaining=0; connected_hit=false; }
    const DefenseEvents &counts() const { return events; }

    void observe(bool graze, bool damaged, bool crushed, bool mobile, bool was_hit, bool landed_hit) {
        if (crushed) {
            break_remaining=45;
        } else if (break_remaining) {
            if (was_hit) {
                ++events.punished_guard_breaks;
                break_remaining=0;
            } else if (mobile) {
                break_remaining=0;
            } else {
                --break_remaining;
            }
        }
        if (cooldown) --cooldown;
        if (damaged || crushed) {
            remaining=0;
            connected_hit=false;
            return;
        }
        if (remaining) {
            connected_hit |= landed_hit;
            if (--remaining==0 && (mobile || connected_hit)) {
                ++events.clean_graze;
                events.graze_conversion += connected_hit;
                cooldown=60;
            }
        } else if (graze && !cooldown) {
            remaining=30;
            connected_hit=false;
        }
    }
};

} // namespace fightlab::tactical_reward
