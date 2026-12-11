#pragma once
#include "battle_reasoning.hpp"
#include "battle_store.hpp"
#include "command_sequence.hpp"
#include "idle_worker.hpp"
#include "battle_temporal.hpp"
#include "battle_trajectory.hpp"
#include "battle_plan_feedback.hpp"
#include "battle_decision_journal.hpp"
#include "input_delay.hpp"
#include <chrono>
#include <memory>
#include <optional>

namespace fightlab::strategy {

struct BattleCommand {
    MoveId family{};
    CommandSequence inputs; // Absolute physical inputs, one for each upcoming update.
    std::optional<ActionInputComparison> comparison;
};
class BattlePort {
public:
    virtual ~BattlePort()=default;
    virtual std::vector<BattleCommand> commands(const BattleFrame&,const BattlePercept&,const CommandSequence& recent)=0;
    virtual std::vector<MoveId> enemy_phases(const BattleFrame&)=0;
    virtual std::shared_ptr<const BattleModelOutput> model_predictions(const BattleFrame&,const std::vector<MoveId>&) const {return {};}
    virtual void apply(MoveId physical_input)=0;
    virtual bool legal(const BattleFrame&,MoveId) const {return true;}
    // Only attributed, already public contact receipts are accepted as combo outcomes.
    virtual ActionStageFeedback action_feedback(const BattleFrame&,MoveId) const {return {};}
    virtual ActionStageFeedback action_feedback(const BattleFrame&,const BattleFrame& now,MoveId command) const {
        return action_feedback(now,command);
    }
    virtual std::shared_ptr<const BattleWorldRuleState> public_rule_state(const BattleFrame&) const {return {};}
    virtual std::optional<MoveId> input_family(const BattleFrame&,const CommandSequence&) const {return {};}
    // Learning tap. Called after physical submission and never passed to the decision model.
    virtual std::optional<BattleFrame> other_training_view(const BattleFrame&) const {return {};}
    // Offer only the time left after the current input has been physically submitted.
    virtual std::optional<IdleWorker::Clock::time_point> idle_deadline() const {return {};}
};
struct BattleLoopConfig {
    std::size_t command_updates=4, recent_inputs=8, innovation_window=24;
    BattleReasoningLimits foreground{2,512,4,1,128};
    BattleReasoningLimits background{3,4096,4,1,256};
    std::size_t future_positions=2;
    double surprise_probability=.10;
    bool interrupt_on_surprise=true;
    MoveId neutral_input{};
    IdleWorker::Clock::duration foreground_time=std::chrono::milliseconds(4); // Offline callers may explicitly use a work-only budget.
    IdleWorker::Clock::duration reserve=std::chrono::microseconds(100);
    bool personalize_opponent=true;
    bool strategic_play=true;
    std::optional<std::uint64_t> sampling_seed;
    std::shared_ptr<const ActionOptionModel::Snapshot> learned_options;
    std::shared_ptr<const BattleWorldModel> world_model;
    std::shared_ptr<BattleTrajectorySink> trajectory_sink;
    BattleSeat controlled_seat=BattleSeat::first;
    std::optional<std::string> self_player_id;
    std::shared_ptr<BattleDecisionSink> decision_sink;
    BattleFamilyDecoder training_decoder; // Classifies actual readbacks from independently observed seats.
    bool learn_completed_matches=true; // Disable cross-match publication during frozen evaluation.
    bool empirical_onset_backoff=false;
    bool opponent_forecasting=true,world_rollouts=true,world_confidence_gate=false;
    InputDelay input_delay{};
    bool execution_aware_search=false;
    bool allow_model_fallback=false;
};
struct BattleDecision {
    std::uint64_t id{},round{},tick{},snapshot_matches{};
    BattlePercept perception;
    std::vector<MoveId> recent_replies;
    std::size_t prior_reflections{};
    std::vector<BattleCommand> menu;
    MoveId incumbent{},chosen{};
    CommandSequence inputs;
    BattleReasoning reasoning;
    std::shared_ptr<const BattleQuery> query; // Exact, pre-execution evidence for reproducible decision audits.
    std::uint64_t last_reflection_id{};
    bool from_ponder{}, reconsidered{}, foreground_timed_out{};
    std::shared_ptr<const BattleTemporalState> situation;
    OptionSelection tactical_option;
    BattleStrategicState strategy;
    std::optional<MoveId> ponder_challenger;
    std::optional<unsigned> followup_context_level;
    ActionContact followup_contact=ActionContact::unknown;
    CommandSequence base_inputs; // Exact first proposal before same-family replacement or tactical commitment.
    MoveId tactical_family{},search_family{};
    bool search_unavailable{},commitment_overrode_search{};
    std::optional<MoveId> expected_family;
    CommandSequence expected_inputs,base_expected_inputs;
    std::string model_fallback;
    std::size_t evaluated_input_families{};
    std::chrono::nanoseconds model_time{},search_time{};
    MoveId forecast_family() const {return expected_family.value_or(chosen);}
    const char* selection_mode() const noexcept {
        return commitment_overrode_search?"tactical_commitment":search_unavailable?"incumbent_fallback":"search";
    }
};
inline constexpr char decision_attribution_schema[]="fightlab.decision-attribution.v1";
inline constexpr char behavior_probability_unavailable[]="unavailable: sampled proposal, timed search and commitment do not expose a marginal execution law";
struct BattleExecution {
    std::uint64_t decision_id{},round{},tick{};
    std::size_t offset{}; // Zero-based in the committed command.
    MoveId input{};
    std::chrono::nanoseconds observation_to_submit{},transport_elapsed{};
    std::optional<std::chrono::nanoseconds> foreground_budget;
    bool submission_deadline_missed{};
    MoveId requested_input{}; // Current AI intent; input is the mask physically submitted.
};
struct BattleAck {
    std::uint64_t decision_id{},round{},tick{};
    std::size_t offset{};
    MoveId expected{},actual{};
    bool known{},matched{};
};
enum class BattleFailureCause { opponent_prediction, world_prediction, tactical_choice, risk_assessment,
                                input_timing, execution_mismatch, unresolved };
struct BattleAttribution {
    BattleFailureCause cause{};
    double magnitude{}; // Measured discrepancy in the units named by evidence.
    std::string evidence;
};
struct BattleReflection {
    std::uint64_t decision_id{},round{},start_tick{},end_tick{};
    std::size_t updates{};
    MoveId chosen{},actual_reply{};
    double probability_before{},probability_after{},actual_utility{};
    double predicted_lower=-1., predicted_upper=1., predicted_coverage{};
    // Conditional error for the measured one-window payoff when the actual
    // joint action has historical support. Deep totals use a different horizon.
    std::optional<double> predicted_given_reply, utility_error, log_loss;
    BattleOnset actual_onset;
    std::optional<MoveId> most_likely_onset;
    double onset_probability{}, onset_unknown_mass=1.;
    std::optional<double> onset_log_loss, expected_onset_offset;
    std::optional<double> timed_onset_probability,timed_onset_log_loss;
    bool utility_observed{},complete_window{},forecast_resolved{},calibration_updated{},experience_recorded{},surprise{},ponder_ready{};
    unsigned ponder_depth{};
    std::size_t idle_grants{},idle_checkpoints{};
    double idle_max_overrun_us{};
    bool ponder_failed{};
    bool revised_forecast_available{};
    std::optional<ActionContact> confirmed_stage_contact;
    std::vector<ActionPublicChange> public_changes;
    std::string end_reason;
    std::vector<BattleAttribution> causes;
    std::optional<BattlePrefixEvidence> onset_prefix;
    std::optional<BattleCensoredOnset> censored_onset;
    std::optional<double> health_prediction_error,resource_prediction_error,position_prediction_error;
};
struct BattleStep {
    std::optional<BattleDecision> decision;
    std::optional<BattleReflection> reflection;
    std::optional<BattleExecution> execution;
    std::optional<BattleExecution> uncertain_submission; // Transport threw and could already have submitted the input.
    std::optional<BattleAck> ack;
    bool finished{},committed{},duplicate{};
    std::optional<BattleCaptureStatus> trajectory_status;
    std::optional<BattleSinkResult> trajectories;
    std::string capture_error;
    std::vector<BattlePlanFeedback> matured_forecasts;
    bool decision_log_gap{};
    std::string fallback_reason; // No valid decision was available; execution records the legal fallback.
};

// A single game-thread entry on every new observed update. It calls the
// supplied transport itself; the next actual frame supplies the acknowledgement.
class BattleLoop {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit BattleLoop(BattleReasoner&,BattleLoopConfig config={},BattleJournal* learned=nullptr);
    ~BattleLoop();
    void begin_match(std::string match_id,std::string opponent_id);
    std::shared_ptr<const BattleReasoner::Snapshot> match_snapshot() const;
    std::optional<IdleWorker::Status> idle_status() const;
    BattleStep step(const BattleFrame&,BattlePort&);
    void grant_idle(IdleWorker::Clock::time_point deadline);
    void withdraw_idle();
    void abort_match(); // Discard the interrupted match's pending experience.
};
} // namespace fightlab::strategy
