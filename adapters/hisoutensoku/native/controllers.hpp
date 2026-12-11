#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include "../soku_live/sure_v4/controllers.hpp"

namespace fightlab {
using Controller = soku_sure_stock::Controller;
using soku_sure_stock::legal_masks;
inline uint32_t next_word(uint32_t &state) {
    if (!state)
        state = 0x9e3779b9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}
inline uint16_t baseline_action(std::string_view name, const std::array<float, 26> &obs) {
    if (name != "rule")
        throw std::invalid_argument("Unknown fixed native controller");
    float dx = (obs[9] - obs[1]) * 1280.f;
    return std::abs(dx) > 100.f ? (dx > 0.f ? 8 : 4) : 16;
}
template<class Model, class... ExtraObservation>
uint16_t frozen_action(Model &opponent, const std::array<float, 26> &observation,
                       const ExtraObservation &...extra) {
    // Advance the recurrent state once, then select the most likely legal action.
    opponent.step(observation, 0, extra...);
    const auto best = std::max_element(opponent.logits.begin(), opponent.logits.end());
    return legal_masks().at(best - opponent.logits.begin());
}
} // namespace fightlab
