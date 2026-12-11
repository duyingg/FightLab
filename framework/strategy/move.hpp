#pragma once
#include <cstdint>

namespace fightlab::strategy {
using MoveId = std::uint32_t;
struct MoveProbability {
    MoveId move;
    double probability;
};
// Value is from the acting player's perspective in [-1,1]. It is the
// assessment of the resulting position, or its final result when terminal.
template<class State>
struct ForwardOutcome {
    State next;
    double probability;
    double value;
    bool terminal;
};
} // namespace fightlab::strategy
