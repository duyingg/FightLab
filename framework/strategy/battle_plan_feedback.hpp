#pragma once

#include "battle_projection.hpp"
#include <memory>

namespace fightlab::strategy {

enum class BattlePlanFeedbackStatus {
    evaluated, no_supported_endpoint, different_own_path, unconfirmed_input,
    discontinuity, round_changed, terminal_before_horizon, missing_observation
};
struct BattlePlanFieldError {
    double support{}; // Original, unconditional probability mass supporting this particular field.
    std::optional<double> predicted,actual,error; // Signed error is actual minus predicted.
};
struct BattlePlanActualCommand {
    std::uint64_t decision_id{},first_applied_tick{};
    MoveId family{};
    std::vector<MoveId> physical_inputs; // Immutably registered, then confirmed against real per-update readbacks.
};
struct BattlePlanFeedback {
    std::string match_id;
    std::uint64_t decision_id{},round{},start_tick{},due_tick{},observed_tick{};
    unsigned updates{};
    MoveId chosen{};
    BattlePlanFeedbackStatus status=BattlePlanFeedbackStatus::no_supported_endpoint;
    double forecast_support{},retained_path_mass{},matched_path_mass{},unmatched_path_mass{};
    double unretained_support{},unknown_mass{};
    std::array<BattlePlanFieldError,2> health,resources;
    std::array<BattlePlanFieldError,4> positions;
    // Mass of matched retained endpoint paths attributed to their final
    // transition's provider, indexed by BattleWorldSource (rule, learned, observation).
    std::array<double,3> source_mass{};
    double source_unassigned_mass{};
    std::vector<BattleProjectedPath> matched_paths; // Up to three, with each transition's provider and witness hypotheses.
    std::vector<BattlePlanActualCommand> actual_own_path;
    BattlePlanFieldError terminal;
    bool used_full_root_forecast{};
};
struct BattlePlanFeedbackStats {
    std::uint64_t registered{},evaluated{},censored{},capacity_dropped{},horizons_out_of_range{},reset_dropped{};
    std::size_t pending{};
};

// Game-thread owner. Call acknowledge before observe for the newly arrived
// update, then expect only after successful physical submission of a new plan.
// No pointers into a mutable search/observation are retained.
class BattlePlanFeedbackTracker {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit BattlePlanFeedbackTracker(std::size_t max_pending=64,unsigned max_horizon_updates=256);
    ~BattlePlanFeedbackTracker();
    BattlePlanFeedbackTracker(BattlePlanFeedbackTracker&&) noexcept;
    BattlePlanFeedbackTracker& operator=(BattlePlanFeedbackTracker&&) noexcept;
    void begin(std::string match_id);
    // Registers the selection's certified physical sequence even when no horizon
    // has support; later real choices are needed to resolve earlier plans.
    bool expect(std::uint64_t decision_id,std::uint64_t round,std::uint64_t tick,MoveId chosen,
                const std::vector<MoveId>& inputs,const std::vector<BattleHorizonForecast>& forecasts);
    void acknowledge(std::uint64_t round,std::uint64_t tick,std::uint64_t decision_id,std::size_t offset,
                     MoveId actual_mask,bool known_and_matched);
    std::vector<BattlePlanFeedback> observe(std::uint64_t round,std::uint64_t tick,const BattlePercept& actual,
                                            bool continuous,bool terminal=false,
                                            BattleEvidenceOrigin origin=BattleEvidenceOrigin::live);
    void reset();
    BattlePlanFeedbackStats stats() const noexcept;
};
} // namespace fightlab::strategy
