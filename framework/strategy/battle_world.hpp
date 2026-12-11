#pragma once

#include "battle_state.hpp"
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace fightlab::strategy {

// A game or learned dynamics backend can own its publicly reconstructible branch
// state (moving bodies, timers, contacts, resource conditions, etc.). Successors
// own immutable snapshots, so siblings and foreground/background readers can fork.
struct BattleWorldRuleState {
    virtual ~BattleWorldRuleState()=default;
    // Upper bound for this immutable snapshot, including anything kept alive
    // transitively. An opaque backend can decline retention in the shared cache.
    virtual std::optional<std::size_t> cache_bytes() const noexcept {return {};}
};
struct BattleWorldState {
    BattlePercept percept;
    std::uint64_t tick{};
    std::shared_ptr<const BattlePublicView> view;
    std::shared_ptr<const BattleWorldRuleState> rule_state;
    // Additional retained bytes beyond the public view's own fields: zero for
    // an ordinary make_battle_public_view owner, otherwise the backend's bound.
    // An unreported external successor owner remains usable but is not cached.
    std::optional<std::size_t> view_owner_extra_bytes;
    std::vector<MoveId> command_inputs; // Exact proposed physical updates for this query only.
};

// A disjoint visible outcome class for this joint action. Providers that
// distinguish additional hidden cases may emit several branches of this class
// within one component. Later components must condition on the remaining classes.
struct BattleWorldEvent {
    MoveId self_character{},foe_character{};
    MoveId self_action{},foe_action{},self_phase{},foe_phase{};
    int self_health_direction{},foe_health_direction{}; // -1 loss, 0 unchanged, +1 gain, 2 unavailable.
    bool self_air{},foe_air{},self_corner{},foe_corner{},terminal{};
    BattleOnset onset;
    std::uint16_t self_fields{},foe_fields{}; // Knowledge of visible class fields, independent of their values.
    bool operator<(const BattleWorldEvent&) const;
    bool operator==(const BattleWorldEvent&) const;
};
BattleWorldEvent battle_world_event(const BattlePercept& before,const BattlePercept& after,bool terminal,BattleOnset onset={});

enum class BattleWorldSource { rule, learned, observation };
struct BattlePersistenceComparison {
    std::size_t matches{},rows{};
    double predicted_hp_mae{},persistence_hp_mae{},predicted_xy_mae{},persistence_xy_mae{};
    // Equal-source held-out support: transferable rows and non-regressing sources
    // limit how much probability can travel onward into each search depth.
    double transferable_fraction{};
    bool qualifies() const noexcept {
        for(auto error:{predicted_hp_mae,persistence_hp_mae,predicted_xy_mae,persistence_xy_mae})
            if(!std::isfinite(error) || error<0.)return false;
        return matches>=3 && rows>=matches && predicted_hp_mae<=persistence_hp_mae &&
            predicted_xy_mae<=persistence_xy_mae &&
            (persistence_hp_mae-predicted_hp_mae)+(persistence_xy_mae-predicted_xy_mae)>1.e-9;
    }
};
struct BattleWorldEvidence {
    BattleWorldSource source=BattleWorldSource::learned;
    std::string provider;
    std::string source_match,source_opponent;
    std::uint64_t source_round{},source_tick{};
    std::size_t matches{},samples{};
    unsigned context_level{}; // 1 area/phase, 2 actions, 3 detail, 4 temporal, 5 foe clock, 6 exact inputs, 7 inputs and foe clock.
    bool physical_sequence_matched{};
    std::optional<BattlePersistenceComparison> vs_persistence; // Whole-source validation of the pre-action law, not a certificate.
};
struct BattleWorldBounds {
    // Hard absolute utility-error bound in the public [-1,1] payoff domain.
    // A rules backend can certify a tighter one. Sample maxima have a separate meaning.
    double utility_absolute=2.;
    std::optional<double> loo_utility_max,loo_health_max,loo_resource_max,loo_position_max;
    std::size_t calibration_matches{};
    std::optional<double> loo_distance_max,loo_height_max;
    std::size_t position_calibration_matches{},resource_calibration_matches{};
};
struct BattleWorldLegality {
    std::vector<MoveId> own,enemy;
    bool own_complete{},enemy_complete{};
};
struct BattleFollowupReply {
    MoveId command{},reply{};
    double match_weight{}; // Sum of within-match reply frequencies given this command and predecessor event.
    std::size_t matches{}; // Independent matches with a measured reply to this follow-up command.
    bool operator==(const BattleFollowupReply& b) const {
        return command==b.command && reply==b.reply && match_weight==b.match_weight && matches==b.matches;
    }
};
struct BattleFollowupRecall {
    unsigned context_level{};
    ActionContact contact=ActionContact::unknown;
    std::vector<BattleFollowupReply> replies;
};
struct BattleWorldOutcome {
    BattleWorldState next;
    double probability{},utility{};
    unsigned updates{};
    bool terminal{};
    std::vector<MoveId> next_own,next_enemy;
    bool own_legal_complete{},enemy_legal_complete{};
    // Learned marginals are witnessed feasible continuations. Pairs below
    // retain actual joint evidence, while a game rule may certify a full menu.
    std::vector<std::pair<MoveId,MoveId>> witnessed_next_joints;
    BattleWorldEvent event;
    BattleWorldEvidence evidence;
    BattleWorldBounds bounds;
    std::string scene_evidence; // Rule name or a partial, publicly measured motion assumption.
    BattleOnset onset; // First visible action and its measured offset; absence and missing differ.
    std::vector<BattleFollowupReply> followup_replies; // Sorted by command and reply. Missing mass is unresolved.
};
struct BattleWorldPrediction {
    std::vector<BattleWorldOutcome> outcomes;
    double unknown_mass=1.;
};
using BattleWorldCheckpoint=std::function<void()>;
void validate_battle_followups(const std::vector<BattleFollowupReply>&,const BattleWorldCheckpoint& checkpoint={});
struct BattleWorldRemainder {
    double mass=1.; // Absolute unresolved total at the original query.
    std::vector<BattleWorldEvent> claimed; // Sorted and unique, from higher-priority providers.
    bool allows(const BattleWorldEvent&) const;
};
class BattleWorldProvider {
public:
    virtual ~BattleWorldProvider()=default;
    // Opt in only for immutable, deterministic distribution-valued queries.
    virtual bool cacheable() const noexcept {return false;}
    // Return conditional probabilities on the still-eligible region. Empty
    // observations, absent support, or an unrepresentable region mean abstention.
    virtual BattleWorldPrediction predict(const BattleWorldState&,MoveId own,MoveId enemy,
        const BattleWorldRemainder&,const BattleWorldCheckpoint&) const=0;
};
// Wrap an existing public rule simulator whose normal contract is an
// unconditional law on this joint action. It owns branch snapshots; this
// adapter handles disjoint remainder conditioning and common provenance.
using BattleWorldRuleQuery=std::function<BattleWorldPrediction(const BattleWorldState&,MoveId,MoveId,
                                                              const BattleWorldCheckpoint&)>;
class RuleBattleWorld final:public BattleWorldProvider {
    std::string name_;
    BattleWorldRuleQuery rule_;
    bool immutable_{};
public:
    RuleBattleWorld(std::string rule_name,BattleWorldRuleQuery rule,bool immutable=false);
    bool cacheable() const noexcept override {return immutable_;}
    BattleWorldPrediction predict(const BattleWorldState&,MoveId own,MoveId enemy,
        const BattleWorldRemainder&,const BattleWorldCheckpoint&) const override;
};
using BattleWorldLegalQuery=std::function<std::optional<BattleWorldLegality>(
    const BattleWorldState&,const BattleWorldCheckpoint&)>;
struct BattleWorldScene {
    std::shared_ptr<const BattlePublicView> view;
    std::shared_ptr<const BattleWorldRuleState> rule_state;
    std::string evidence;
    std::optional<std::size_t> view_owner_extra_bytes;
};
using BattleWorldSceneAdvance=std::function<std::optional<BattleWorldScene>(
    const BattleWorldState& origin,MoveId own,MoveId enemy,const BattleWorldOutcome& numerical,
    const BattleWorldCheckpoint&)>;

struct BattleWorldCacheOptions {
    std::size_t max_entries=256, max_bytes=32u*1024u*1024u;
    // Required when legal/scene callbacks are supplied: their outputs must be
    // immutable functions of the same key as the rule/learning providers.
    bool immutable_callbacks=false;
};
struct BattleWorldCacheStats {
    std::uint64_t hits{},misses{},bypasses{},contentions{},insertions{},evictions{};
    std::size_t resident_entries{},estimated_bytes{};
};

class BattleWorldModel {
    struct Cache;
    std::vector<std::shared_ptr<const BattleWorldProvider>> providers_;
    BattleWorldLegalQuery legal_;
    BattleWorldSceneAdvance scene_;
    std::shared_ptr<Cache> cache_;
    BattleWorldPrediction compute(const BattleWorldState&,MoveId,MoveId,const BattleWorldCheckpoint&) const;
public:
    explicit BattleWorldModel(std::vector<std::shared_ptr<const BattleWorldProvider>> providers,
                              BattleWorldLegalQuery legal={},BattleWorldSceneAdvance scene={},BattleWorldCacheOptions cache={});
    std::shared_ptr<const BattleWorldPrediction> predict_shared(const BattleWorldState&,MoveId own,MoveId enemy,
                                                               const BattleWorldCheckpoint& checkpoint={}) const;
    BattleWorldPrediction predict(const BattleWorldState&,MoveId own,MoveId enemy,
                                 const BattleWorldCheckpoint& checkpoint={}) const;
    BattleWorldCacheStats cache_stats() const noexcept;
    std::shared_ptr<const BattleWorldModel> with_fallback(std::shared_ptr<const BattleWorldProvider>) const;
    // Supply the exact unclaimed classes when an external witness fallback
    // is appended after this model, with its probabilities conditional on them.
    static BattleWorldRemainder remainder(const BattleWorldPrediction&,const BattleWorldCheckpoint& checkpoint={});
};

// Immutable, match-balanced conditional delta model of completed visible
// transitions. It learns on observations provided to the constructor only.
class LearnedBattleWorld final:public BattleWorldProvider {
    struct Impl;
    std::shared_ptr<const Impl> impl_;
public:
    explicit LearnedBattleWorld(const std::vector<BattleMatch>& complete_matches,unsigned window_updates=4,
                                std::size_t minimum_matches=2,const BattleWorldCheckpoint& checkpoint={},bool compare_persistence=false);
    bool cacheable() const noexcept override {return true;}
    BattleFollowupRecall recall_followups(const BattleExperience& completed,const BattleWorldCheckpoint& checkpoint={}) const;
    BattleWorldPrediction predict(const BattleWorldState&,MoveId own,MoveId enemy,
        const BattleWorldRemainder&,const BattleWorldCheckpoint&) const override;
    std::size_t match_count() const noexcept;
    unsigned window_updates() const noexcept;
};

} // namespace fightlab::strategy
