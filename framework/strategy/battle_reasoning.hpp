#pragma once

#include "battle_state.hpp"
#include "battle_model.hpp"
#include "battle_game_policy.hpp"
#include "battle_projection.hpp"
#include "action_options.hpp"
#include "opponent_intent.hpp"
#include "move.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fightlab::strategy {

class BattleOnsetPrior;
struct BattleMoveGuess {
    std::optional<MoveId> action; // Verified absence of an onset is a separate outcome from action zero.
    double probability{},mean_offset{};
    std::size_t matches{},named_matches{},corrections{},visible_action_matches{};
    // Joint mass P(first action == action, first offset == t | our command), sorted by t.
    std::vector<std::pair<unsigned,double>> offset_probabilities;
};
struct BattlePrefixEvidence {
    unsigned update{};
    std::optional<MoveId> first_action; // Empty means the observed prefix still had no onset.
    double supported_risk_mass{},unknown_mass{},probability_upper{},rarity_upper{};
};
struct BattleOnsetForecast {
    MoveId command{};
    std::vector<BattleMoveGuess> moves;
    double unknown_mass=1.;
    double backoff_mass{}; // Residual probability allocated by the empirical prior.
    std::size_t backoff_sources{};
    bool backoff_conditioned_on_command{},backoff_conditioned_on_clock{};
    std::optional<BattlePrefixEvidence> assess_prefix(const BattleOnset& observed,unsigned elapsed) const;
};
// The command ended before the prediction horizon; this only contradicts first onsets at offsets <= quiet_updates.
struct BattleCensoredOnset {
    std::uint64_t coarse{},round{},end_tick{};
    MoveId self_role{},foe_role{},foe_action{},command{};
    std::optional<std::uint32_t> foe_frame;
    unsigned quiet_updates{};
    double premature_mass{};
    CommandSequence physical_inputs;
    auto fields() const {return std::tie(coarse,round,end_tick,self_role,foe_role,foe_action,command,foe_frame,quiet_updates,premature_mass,physical_inputs);}
    bool operator==(const BattleCensoredOnset& other) const {return fields()==other.fields();}
};

struct BattleInnovation {
    MoveId actual{};
    std::vector<MoveProbability> contextual, marginal;
    std::optional<std::uint64_t> coarse;
    std::string opponent_id;
    std::vector<MoveProbability> predicted;
    MoveId command{};
    std::optional<double> utility_error; // Actual minus the previously predicted four-update joint payoff.
    BattleOnset onset;
    std::vector<BattleMoveGuess> onset_forecast;
    std::optional<MoveId> before_foe_action; // Public action at prediction time, when recorded.
    bool observed_window{}; // Complete factual window; hypothetical successor evidence is kept out of style learning.
    std::optional<MoveId> observed_foe_character;
    std::optional<double> state_error; // Mean absolute error of supported, comparable real field groups.
    std::uint64_t decision_id{};
    std::optional<double> continuation_error;
    bool factual_onset{}; // A first onset actually seen before early interruption is fully identified.
    std::optional<std::uint32_t> before_foe_frame;
    CommandSequence physical_inputs;
};

struct BattleQuery {
    BattlePercept percept;
    std::string opponent_id;
    std::vector<MoveId> recent_replies;
    std::vector<BattleInnovation> innovations; // Real, already observed updates in chronological order.
    std::vector<MoveId> own, enemy;
    MoveId incumbent{};
    bool personalize_opponent=true;
    bool strategic_play=false;
    std::uint64_t selection_seed{}; // Derived from this match and current public update.
    std::vector<MoveId> recent_own;
    std::uint64_t round{},tick{};
    std::shared_ptr<const BattlePublicView> public_view;
    std::shared_ptr<const BattleWorldModel> world;
    std::shared_ptr<const BattleWorldRuleState> rule_state;
    std::optional<BattleStrategy> objectives;
    std::optional<MoveId> ordered_challenger; // Advisory only; it is evaluated again with the actual observation.
    std::vector<BattleCensoredOnset> censored_onsets; // Previously executed and observed, match-local only.
    std::map<MoveId,CommandSequence> physical_inputs; // Legal root representative of each actionable family.
    std::vector<BattleFollowupReply> followup_replies; // Frozen match evidence conditional on the preceding observed or simulated exchange.
    std::shared_ptr<const BattleModelOutput> model; // Root observation only. Never reused at a projected endpoint.
    std::shared_ptr<const BattleOnsetPrior> empirical_onset_prior;
    bool opponent_forecasting=true,world_rollouts=true,world_confidence_gate=false;
};

struct BattleRecallSource {
    std::string match_id, opponent_id;
    std::uint64_t coarse{}, detail{};
    unsigned context_level{}; // 0: broad prior, 1: coarse, 2: coarse and detail.
    std::size_t samples{}, history_samples{};
    bool same_opponent{};
};

struct BattleReplySupport {
    MoveId reply{};
    std::size_t prior_matches{}, named_matches{}, history_matches{};
    double confidence{}; // Independent-match support n/(n+4), using the selected history level when available.
};

struct BattleForecast {
    std::vector<MoveProbability> moves, contextual, marginal;
    double context_weight=.5, unknown_mass=1., recent_error{};
    std::size_t calibration_observations{}, prior_matches{}, named_matches{};
    unsigned history_length{}, context_level{};
    std::vector<BattleReplySupport> support;
    std::vector<BattleRecallSource> sources;
};

struct BattleReasoningLimits {
    unsigned depth=2;
    std::size_t joint_evaluations=512, opponent_width=4, min_matches=1;
    std::size_t trace_limit=256; // Evidence records retained in the report; the search budget is independent.
    bool coarse_transitions=true;
    std::size_t successors_per_command=1; // Root continuations retained independently of the diagnostic trace.
};

struct BattleCandidate {
    MoveId command{};
    double lower{},upper{},coverage{}; // Total measured window utility through the completed search depth.
    double immediate_lower=-1.,immediate_upper=1.,immediate_coverage{};
};

struct BattleContinuationState {
    std::uint64_t tick{};
    std::shared_ptr<const BattlePublicView> view;
    std::shared_ptr<const BattleWorldRuleState> rule_state;
    std::vector<MoveId> own,enemy;
    std::vector<BattleFollowupReply> followup_replies;
};

struct BattleBranch {
    unsigned ply{}; // One-based from the actual decision.
    std::uint64_t coarse{},detail{},next_coarse{},next_detail{};
    MoveId command{},reply{};
    double reply_probability{},outcome_probability{},utility{};
    bool terminal{};
    std::size_t matches{},named_matches{};
    std::string source_match,source_opponent; // One factual witness of this successor.
    std::vector<MoveId> recent_replies;
    std::optional<std::size_t> parent; // Link to the preceding reported branch, if any.
    std::optional<BattlePercept> successor;
    double immediate_mean{};
    unsigned context_level{};
    std::uint64_t source_detail{},source_round{},source_tick{};
    BattleOnset onset; // Exact witnessed label of the selected representative, including its actual offset.
    double observed_outcome_probability{};
    bool conditioned_on_foe_action{};
    bool physical_sequence_matched{};
    BattleWorldSource world_source=BattleWorldSource::observation;
    BattleWorldBounds model_error;
    std::string world_provider;
    double planning_only_probability{};
    double uncalibrated_probability{};
    std::optional<BattleContinuationState> continuation;
    std::size_t followup_matches{}; // Match support for the predecessor-conditioned distribution.
    std::vector<BattlePolicyWeight> continuation_mixture; // Conditional on reaching this projected endpoint.
    std::optional<MoveId> continuation_fallback;
};

struct BattleImmediate {
    MoveId command{},reply{};
    double mean{},observed_mean{},coverage{}; // Conditional on witnessed successors; coverage excludes unknown mass.
    std::size_t matches{},named_matches{},corrections{};
    unsigned context_level{};
    std::optional<double> certified_minimum,certified_maximum;
};

struct BattleReasoning {
    BattleForecast forecast;
    MoveId choice{};
    unsigned depth{};
    std::size_t joint_evaluations{},observed_branches{},unknown_joints{},modeled_branches{};
    bool budget_exhausted{};
    std::vector<BattleCandidate> candidates;
    std::vector<BattleBranch> branches;
    std::vector<BattleBranch> likely_successors; // Ranked nonterminal root alternatives, grouped by command.
    std::vector<BattleImmediate> immediate; // Measured root joints, independent of trace_limit.
    std::vector<BattleOnsetForecast> onsets; // First public onset conditional on each candidate command.
    std::vector<BattleGameAction> game_actions;
    BattleGamePolicy policy;
    std::vector<BattleHorizonForecast> states;
    OpponentIntentForecast intent;
    bool partial_root{};
    bool partial_continuations{}; // At least one supported continuation; unresolved alternatives retain full payoff intervals.
    std::optional<MoveId> shallow_choice; // Root representative selected before bounded continuation comparison.
};

class BattleReasoner {
    struct Impl;
public:
    explicit BattleReasoner(std::size_t window_updates=4,std::string schema={});
    ~BattleReasoner();
    std::size_t window_updates() const noexcept;
    void bind_schema(const std::string& schema);
    bool observe_match(BattleMatch source,bool complete);
    bool observe_match(const std::string& match_id,const std::string& opponent_id,bool complete,
                       const std::vector<BattleExperience>& rows);
    class Snapshot {
        struct Data;
        friend class BattleReasoner;
        explicit Snapshot(std::shared_ptr<const Data> data);
        std::shared_ptr<const Data> data_;
    public:
        std::size_t match_count() const noexcept;
        std::size_t window_updates() const noexcept;
        std::shared_ptr<const ActionOptionModel::Snapshot> action_options() const;
        std::shared_ptr<const BattleOnsetPrior> empirical_onset_prior() const;
        std::shared_ptr<const LearnedBattleWorld> learned_world() const;
        std::shared_ptr<const BattleWorldModel> world_model(bool persistence_gate=false) const;
        BattleForecast predict(const BattleQuery& query,const std::function<void()>& checkpoint={}) const;
        BattleForecast predict_command(const BattleQuery& query,MoveId command,const std::function<void()>& checkpoint={}) const;
        BattleReasoning think(const BattleQuery& query,BattleReasoningLimits limits={},
                              const std::function<void()>& checkpoint={},
                              const std::function<void(const BattleReasoning&)>& completed_layer={}) const;
        // A cooperative interruption leaves the last completed layer in result. A caller can also
        // opt into a bounded comparison before layer one completes, then retain
        // individually evaluated continuations while a complete deeper layer is pending.
        void think_into(BattleReasoning& result,const BattleQuery& query,BattleReasoningLimits limits,
                        const std::function<void()>& checkpoint,bool retain_root_pair,
                        const std::function<void(const BattleReasoning&)>& completed_layer={}) const;
    };
    std::shared_ptr<const Snapshot> freeze() const;
    std::shared_ptr<const Snapshot> freeze_for_match(const std::string& current_match_id) const;
private:
    std::unique_ptr<Impl> impl_;
};
} // namespace fightlab::strategy
