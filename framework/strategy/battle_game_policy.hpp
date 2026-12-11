#pragma once
#include "battle_state.hpp"
#include <functional>

namespace fightlab::strategy {

struct BattlePayoff {
    MoveId reply{};
    double probability{},lower=-1.,upper=1.,coverage{};
};
struct BattleResponsePolicy {
    MoveId command{};
    std::vector<MoveProbability> replies;
    std::size_t independent_matches{};
    double information_gain{}; // Jensen-Shannon divergence across observed opponent policies, in nats.
    double unknown_mass=1.;
    double planning_only_mass{}; // Unidentified responses retained in the adversarial game.
    std::size_t physical_matches{};
    std::size_t followup_matches{};
};
struct BattleGameAction {
    MoveId command{};
    std::vector<BattlePayoff> payoffs;
    BattleResponsePolicy response;
};
struct BattleStrategy {
    double downside{},robustness{},resource_value{},information_value{},disclosure_cost{};
};
bool operator==(const BattleStrategy&,const BattleStrategy&) noexcept;
struct BattleStrategicState {
    BattleStrategy objectives;
    double health_trend{},resource_trend{},decision_interval{};
    std::size_t observations{};
};
class BattleStrategyController {
    BattleStrategicState state_;
    std::optional<BattlePercept> previous_;
    std::uint64_t round_{},tick_{};
public:
    void reset() noexcept;
    const BattleStrategicState& observe(const BattlePercept&,std::uint64_t round,std::uint64_t tick,
                                        unsigned command_updates,double opponent_error,bool emergency);
};
struct BattlePolicyWeight {
    MoveId command{};
    double probability{},expected_value{},worst_value{},coverage{};
};
struct BattleGamePolicy {
    MoveId choice{};
    std::vector<BattlePolicyWeight> mixture;
    BattleStrategy objectives;
};

BattleStrategy battle_objectives(const BattlePercept&,double recent_prediction_error);
BattleGamePolicy solve_battle_game(const std::vector<BattleGameAction>&,MoveId incumbent,
    const BattleStrategy&,const std::vector<MoveId>& recent_own,std::uint64_t selection_seed,
    const std::function<void()>& checkpoint={});
std::uint64_t battle_draw_seed(std::uint64_t match_seed,std::uint64_t round,std::uint64_t tick);
} // namespace fightlab::strategy
