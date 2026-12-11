#pragma once
#include "battle_state.hpp"
#include <memory>
#include <vector>

namespace fightlab::strategy {
struct BattleOnsetForecast;

// Immutable empirical evidence, built only from completed source matches. This
// component predicts first public motion, never the opponent's physical key.
class BattleOnsetPrior {
    struct Data;
    std::shared_ptr<const Data> data_;
public:
    BattleOnsetPrior(const std::vector<std::shared_ptr<const BattleMatch>>& matches, std::size_t updates);
    void fill(BattleOnsetForecast& forecast, const BattlePercept& public_state,
              const std::string& opponent_id) const;
};
}
