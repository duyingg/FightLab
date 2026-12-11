#pragma once

#include "battle_state.hpp"
#include "command_sequence.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fightlab::strategy {

enum class ActionStageOrigin { unverified, observed, predicted };
enum class ActionOptionScope { none, shared_coarse, character_coarse, character_detail, character_temporal };

struct ActionOptionContext {
    MoveId actor{}, opponent{}, self_action{};
    std::uint64_t coarse{}, detail{};
    double distance{}, resource{};
    std::optional<bool> cancel_open;
    std::optional<std::uint64_t> temporal_key;
};

struct ObservedActionStage {
    std::uint64_t track{}, round{}, tick{};  // Separate actual perspectives share a completed source ID.
    unsigned updates{};
    ActionOptionContext before, after;
    MoveId move{};
    CommandSequence inputs;                 // Optional acknowledged physical sequence, in execution order.
    double utility{};                       // Realized utility over this stage, in [-1,1].
    ActionContact contact=ActionContact::unknown;
    bool sequence_start{}, terminal{}, escaped{};
    std::optional<unsigned> startup, active, recovery; // Publicly measured durations, in game updates.
    ActionStageOrigin origin=ActionStageOrigin::unverified;
};

ActionOptionContext option_context(const BattlePercept&);
ObservedActionStage option_stage(const BattleExperience&, unsigned updates);
ObservedActionStage option_stage(const BattleExperience&, unsigned updates, CommandSequence acknowledged_inputs);

struct ActionContactEvent {
    std::uint64_t tick{};
    MoveId actor{}, move{};
    ActionContact outcome=ActionContact::unknown;
};
enum class ActionPublicChangeKind { hit_reaction_started, guard_reaction_started, recovery_tech_started };
inline const char* action_public_change_name(ActionPublicChangeKind kind){
    switch(kind){
        case ActionPublicChangeKind::hit_reaction_started:return "hit_reaction_started";
        case ActionPublicChangeKind::guard_reaction_started:return "guard_reaction_started";
        case ActionPublicChangeKind::recovery_tech_started:return "recovery_tech_started";
    }
    return "unknown";
}
struct ActionPublicChange {
    std::uint64_t tick{};
    BattleSeat seat{}; // Physical owner of the visible animation, never a claim about its cause.
    MoveId before{},after{};
    ActionPublicChangeKind kind{};
    std::string source;
};
struct ActionStageFeedback {
    std::vector<ActionContactEvent> contacts; // Public receipts in chronological order, attributed to an actual input family.
    std::optional<bool> cancel_before, cancel_after;
    std::optional<bool> escaped;
    std::optional<unsigned> startup, active, recovery; // Supply only complete, measured durations.
    std::vector<ActionPublicChange> public_changes;
};
ObservedActionStage option_stage(const BattleExperience&, unsigned updates, CommandSequence acknowledged_inputs,
                                const ActionStageFeedback&);

struct ActionStageBatch {
    std::vector<ObservedActionStage> rows;
    std::size_t overlapping_windows{};
};
// Older replay corpora can supply stride-one windows. Select the first chronological
// nonoverlapping execution grid per round and retain the number of omitted overlaps.
ActionStageBatch option_stages(const std::vector<BattleExperience>&, unsigned updates);

struct ObservedActionLink {
    MoveId first{}, next{};
    ActionContact contact=ActionContact::unknown;
    std::uint64_t track{}, round{}, first_tick{}, next_tick{};
    double distance{}, resource{};
    std::optional<bool> cancel_open;
    CommandSequence next_inputs;
};
std::optional<ObservedActionLink> observed_action_link(const ObservedActionStage&, const ObservedActionStage&);

struct ActionOptionRule {
    MoveId actor{}, move{};
    bool enabled=true, requires_cancel=false;
    double min_resource{}, min_distance{}, max_distance=std::numeric_limits<double>::infinity();
};

struct ActionOptionConfig {
    unsigned horizon=3;
    double discount=.8;
    std::size_t min_matches=2;
    std::vector<MoveId> shared_moves; // Explicitly equivalent action families across characters.
    std::vector<ActionOptionRule> rules;
};

struct ActionOptionGoals {
    double risk_aversion=.25, resource_price=.1, future_weight=.6, minimum_gain=.01;
    double recovery_price{};        // Utility per publicly measured recovery update.
    double startup_price{};
};

struct ActionPredecessor { MoveId move{}; ActionContact contact=ActionContact::unknown; };

struct ActionOptionEstimate {
    MoveId move{};
    ActionOptionScope scope=ActionOptionScope::none;
    std::size_t independent_matches{}, samples{}, horizon_matches{};
    std::optional<double> score, mean_utility, horizon_utility, downside, resource_spent;
    std::optional<double> min_distance, max_distance, startup, active, recovery;
    std::string witness_match;
    std::uint64_t witness_track{}, witness_round{}, witness_tick{};
    CommandSequence witness_inputs;
    std::size_t witness_input_matches{}; // Confirmed matches for this physical sequence, separate from family support.
    std::vector<MoveProbability> resulting_actions; // Actual self action at the end of a window.
    std::vector<std::pair<ActionContact,double>> contact_probabilities; // Includes unknown observations.
};

enum class ActionInputSource { adapter, sequence_model, observed_stage };
struct ActionInputComparison {
    CommandSequence reference;
    std::size_t paired_matches{};
    ActionOptionScope scope=ActionOptionScope::none;
    double mean_gain{},conservative_gain{};
    bool includes_continuation{};
    std::string witness_match;
    std::uint64_t track{},reference_round{},reference_tick{},candidate_round{},candidate_tick{};
};
struct ActionPhysicalChoice {
    MoveId family{};
    CommandSequence inputs;
    ActionInputSource source=ActionInputSource::adapter;
    std::size_t independent_matches{};
    std::optional<ActionInputComparison> comparison;
};
using ActionInputClassifier=std::function<std::optional<MoveId>(const CommandSequence&)>;
using ActionInputLegal=std::function<bool(MoveId,const CommandSequence&)>;

class ActionOptionJournal;
class ActionCommitment;
class ActionOptionModel {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit ActionOptionModel(ActionOptionConfig config={});
    ~ActionOptionModel();
    bool observe_match(const std::string& id, bool complete, const std::vector<ObservedActionStage>&);
    bool observe_match(const std::string& id, bool complete, const std::vector<ObservedActionStage>&,
                       const ActionOptionJournal* durable);

    class Snapshot {
        struct Data;
        enum class Evidence { values, physical, full };
        std::shared_ptr<const Data> data_;
        explicit Snapshot(std::shared_ptr<const Data>);
        friend class ActionOptionModel;
        friend class ActionCommitment;
        std::vector<ActionOptionEstimate> evaluate_impl(const ActionOptionContext&,const std::vector<MoveId>&,
            const ActionOptionGoals&,std::optional<ActionPredecessor>,const std::function<void()>&,Evidence) const;
    public:
        std::size_t match_count() const noexcept;
        unsigned horizon() const noexcept;
        bool allows(const ActionOptionContext&, MoveId move) const;
        // Includes legal unseen moves with an empty score. Estimate ranks never authorize an illegal operation.
        std::vector<ActionOptionEstimate> evaluate(const ActionOptionContext&, const std::vector<MoveId>& legal,
            const ActionOptionGoals& goals={}, std::optional<ActionPredecessor> previous={},
            const std::function<void()>& checkpoint={}) const;
        // Adapter candidates already have a declared family. Novel physical sequences additionally
        // require a live classifier. One executable representative is selected per legal family.
        std::vector<ActionPhysicalChoice> physical_menu(const ActionOptionContext&, const std::vector<MoveId>& legal_families,
            const std::vector<ActionPhysicalChoice>& adapter_choices, const ActionInputClassifier&, const ActionInputLegal&,
            const SequenceMenu* learned_inputs=nullptr, std::optional<ActionPredecessor> previous={},
            const std::function<void()>& checkpoint={},const ActionOptionGoals& goals={}) const;
    };
    std::shared_ptr<const Snapshot> freeze() const;
};

struct ActionOptionSignals {
    bool emergency{}, escaped{}, discontinuity{};
    std::optional<std::uint64_t> track, round, tick;
};

enum class ActionInterruption { none, emergency, escaped, discontinuity, illegal, unsupported, execution_mismatch, terminal, horizon, public_action_change };

inline const char* action_interruption_name(ActionInterruption reason) noexcept {
    switch(reason){
    case ActionInterruption::none:return "none";
    case ActionInterruption::emergency:return "emergency";
    case ActionInterruption::escaped:return "escaped";
    case ActionInterruption::public_action_change:return "public_action_change";
    case ActionInterruption::discontinuity:return "discontinuity";
    case ActionInterruption::illegal:return "illegal";
    case ActionInterruption::unsupported:return "unsupported";
    case ActionInterruption::execution_mismatch:return "execution_mismatch";
    case ActionInterruption::terminal:return "terminal";
    case ActionInterruption::horizon:return "horizon";
    }
    return "unknown";
}

inline const char* action_contact_name(ActionContact contact) noexcept {
    switch(contact){
    case ActionContact::hit:return "hit";
    case ActionContact::blocked:return "blocked";
    case ActionContact::whiff:return "whiff";
    default:return "unknown";
    }
}

struct OptionSelection {
    MoveId move{};
    bool changed{}, continued{}, interrupted{};
    ActionInterruption reason=ActionInterruption::none;
    std::size_t independent_matches{};
    std::optional<double> score;
    unsigned stage{};
};

class ActionCommitment {
public:
    OptionSelection choose(const ActionOptionModel::Snapshot&, const ActionOptionContext&,
        const std::vector<MoveId>& legal, MoveId incumbent, const ActionOptionGoals& goals={},
        ActionOptionSignals signals={},const std::function<void()>& checkpoint={});
    // Called only when the transport accepts a real command, then when its complete observations arrive.
    void submitted(MoveId actual_move);
    void resolved(const ObservedActionStage&);
    void interrupt(ActionInterruption reason=ActionInterruption::discontinuity);
    std::optional<ActionPredecessor> predecessor() const noexcept {return previous_;}
private:
    OptionSelection choose_next(const ActionOptionModel::Snapshot&, const ActionOptionContext&,
        const std::vector<MoveId>&,MoveId,const ActionOptionGoals&,ActionOptionSignals,const std::function<void()>&);
    std::optional<OptionSelection> proposed_;
    std::optional<MoveId> submitted_;
    std::optional<ActionPredecessor> previous_;
    std::optional<ActionOptionContext> expected_;
    std::optional<ActionOptionContext> proposed_context_;
    std::optional<std::uint64_t> round_, next_tick_, track_;
    unsigned stages_{};
    ActionInterruption pending_=ActionInterruption::none;
};

class ActionOptionJournal {
public:
    ActionOptionJournal(std::filesystem::path directory, std::string action_schema);
    bool commit(const std::string& match_id, bool complete, const std::vector<ObservedActionStage>&) const;
    std::size_t restore(ActionOptionModel&) const;
private:
    std::filesystem::path directory_;
    std::string schema_;
};

// One assembler per live match. An acknowledged stage becomes relation evidence immediately.
// Independent-match support only increases when finish publishes that entire source.
class ActionOptionCapture {
public:
    explicit ActionOptionCapture(std::string match_id);
    std::optional<ObservedActionLink> append(ObservedActionStage);
    bool finish(ActionOptionModel&, const ActionOptionJournal* durable=nullptr);
    void abandon();
    std::size_t size() const noexcept {return rows_.size();}
private:
    std::string id_;
    std::vector<ObservedActionStage> rows_;
    std::map<std::uint64_t,std::size_t> last_by_track_;
    bool sealed_{};
};

} // namespace fightlab::strategy
