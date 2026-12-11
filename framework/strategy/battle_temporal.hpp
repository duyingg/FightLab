#pragma once

#include "battle_state.hpp"
#include "../perception/geometry.hpp"
#include <array>
#include <deque>
#include <optional>
#include <string_view>

namespace fightlab::strategy {

bool valid_battle_identity(std::string_view id) noexcept;
struct BattleObservationStamp {
    std::string match_id,source;
    BattleSeat observer=BattleSeat::first;
    std::uint64_t round{},tick{};
    BattleEvidenceOrigin origin=BattleEvidenceOrigin::live;
    std::optional<std::uint64_t> game_frame; // Independent game clock when supplied; tick is the logical update.
};

enum class BattleCoverage { missing, partial, complete };
struct BattleExtent {
    BattleCoverage coverage=BattleCoverage::missing;
    std::optional<std::size_t> visible_total; // Count in this observer's field only, if known.
};
template<class T> struct BattleInventory {
    BattleExtent extent;
    std::vector<T> items;
    std::optional<std::size_t> omitted() const {
        if(extent.coverage==BattleCoverage::complete)return 0;
        if(!extent.visible_total || *extent.visible_total<items.size())return {};
        return *extent.visible_total-items.size();
    }
};
// An adapter can supply a common disclosure, a complete replacement for a
// specific observer, or neither. Unselected data is never stored in BattlePublicView.
template<class T> struct BattleDisclosure {
    std::optional<T> common;
    std::array<std::optional<T>,2> per_seat;
};
struct BattlePoint {double x{},y{};};
struct BattleTickWindow {
    std::uint64_t first{};
    std::optional<std::uint64_t> last; // Inclusive clock of this round; omitted end means open-ended.
    bool contains(std::uint64_t t) const {return first<=t && (!last || t<=*last);}
};
enum class BattleConstraintKind { can_act, hitstun, blockstun, hitstop, guarding, guard_available, invulnerable,
                                 melee_invulnerable, projectile_invulnerable, throw_invulnerable, armored, cancel };
struct BattleConstraint {
    BattleConstraintKind kind{};
    bool value{};
    std::optional<MoveId> command; // An action-specific cancel/permission if present.
    std::optional<BattleTickWindow> window; // Missing window certifies only the sampled tick.
};
struct BattleResource {std::uint32_t kind{};double value{};std::optional<double> maximum;};
enum class BattleActionStage { startup, active, recovery, inter_hit_gap };
// Timings prescribed by an already visible animation, in simulation updates. Cancels and hitstop may change them.
struct BattleNominalTiming {
    BattleActionStage stage{};
    std::optional<std::uint32_t> sequence_elapsed,stage_elapsed,stage_remaining;
    std::optional<std::uint32_t> startup_length,active_length,recovery_length;
};
struct BattleFighterFacts {
    std::optional<BattlePoint> geometry_anchor; // Same world coordinates and units as quads.
    BattleInventory<perception::Quad> attacks,hurts;
    std::vector<BattleConstraint> constraints;
    std::vector<BattleResource> resources;
    std::optional<BattleNominalTiming> nominal_timing;
};
struct BattleTrack {
    std::uint64_t id{},generation{}; // id and lifetime together identify a continuous body.
    friend bool operator==(BattleTrack a,BattleTrack b){return a.id==b.id && a.generation==b.generation;}
    friend bool operator<(BattleTrack a,BattleTrack b){return a.id!=b.id?a.id<b.id:a.generation<b.generation;}
};
enum class BattleEntityKind { projectile, trap, summon, persistent_effect, other };
struct BattleEntitySample {
    std::uint32_t sequence{},pose{}; // Adapter vocabulary, observed at stamp.tick only.
    std::optional<BattleTrack> parent; // Only a positively joined, disclosed parent.
    std::optional<bool> activated; // Transition relative to the preceding observed update.
};
struct BattleEntity {
    std::optional<BattleTrack> track;
    BattleEntityKind kind=BattleEntityKind::other;
    std::uint32_t type{}; // Game vocabulary.
    std::optional<BattleSeat> owner;
    std::optional<BattlePoint> position;
    std::optional<perception::Velocity> velocity; // Publicly measured in geometry units/update.
    BattleInventory<perception::Quad> attacks;
    std::optional<BattleTickWindow> active;
    std::optional<std::uint8_t> target_seats; // Physical-seat bit mask, 0 for a known harmless effect.
    std::optional<BattleEntitySample> sample;
};
struct BattleGlobalFacts {
    std::optional<std::uint32_t> displayed_rule,meter;
    std::optional<bool> rule_active;
    std::uint32_t known_rules{},enabled_rules{}; // Adapter vocabulary. An undisclosed rule is not disabled.
};
struct BattleDelayedEvent {
    std::uint32_t type{};
    std::optional<BattleSeat> owner;
    std::optional<BattleTrack> origin;
    BattleTickWindow possible_updates; // Telegraph/rule visible now, not an observation of future resolution.
};
struct BattleSensing {
    std::array<BattleDisclosure<BattleFighterFacts>,2> fighters; // Physical seats prior to projection.
    std::vector<BattleDisclosure<BattleEntity>> entities;
    std::vector<BattleDisclosure<BattleDelayedEvent>> events;
    std::array<BattleExtent,2> entity_extent,event_extent;
    BattleDisclosure<BattleGlobalFacts> global;
};
class BattlePublicView {
    BattleObservationStamp stamp_;
    BattleFighterFacts self_,foe_;
    BattleInventory<BattleEntity> entities_;
    BattleInventory<BattleDelayedEvent> events_;
    BattleGlobalFacts global_;
    BattlePublicView(BattleObservationStamp,const BattleSensing&);
    friend std::shared_ptr<const BattlePublicView> make_battle_public_view(BattleObservationStamp,const BattleSensing&);
public:
    const BattleObservationStamp& stamp() const {return stamp_;}
    const BattleFighterFacts& self() const {return self_;}
    const BattleFighterFacts& foe() const {return foe_;}
    const BattleInventory<BattleEntity>& entities() const {return entities_;}
    const BattleInventory<BattleDelayedEvent>& events() const {return events_;}
    const BattleGlobalFacts& global() const {return global_;}
};
std::shared_ptr<const BattlePublicView> make_battle_public_view(BattleObservationStamp stamp,const BattleSensing& input={});

struct BattleActionSpan {MoveId action{},phase{};std::uint64_t first{},last{};bool onset_known{};std::uint16_t known=battle_base_known;};
std::optional<bool> observed_battle_onset(const BattleFighter& before,const BattleFighter& after);
struct BattlePhysicalSample {std::uint64_t tick{};std::optional<MoveId> applied;};
struct BattleGeometryRisk {
    perception::RegionContact contact=perception::RegionContact::unknown;
    std::optional<double> first_contact; // Linear extrapolation in updates when public geometry/motion allow it.
    bool forecast_complete{};
};
struct BattleEntityMotion {
    std::optional<BattleTrack> track;
    std::optional<perception::Velocity> velocity;
    std::optional<bool> entered;
    BattleGeometryRisk incoming; // Public targets, movement and regions at this update.
};
enum class BattleEntityField : std::uint16_t { track=1,owner=2,position=4,velocity=8,targets=16,
    complete_attacks=32,stage=64,parent=128,activation=256,active_window=512 };
enum class BattleEntityResponse { no_entity_alarm, withhold_clearance, reserve_defense, protect_now };
enum class BattleEntityEvidence { incomplete_source, aggregate, individual };
struct BattleEntityAssessment {
    BattleEntityResponse response;
    BattleEntityEvidence evidence;
    std::optional<double> contact_by; // Earliest measured linear contact, in logical updates.
    bool permits_unprotected_commitment() const {return response==BattleEntityResponse::no_entity_alarm;}
};
struct BattleEntityBatch {
    static constexpr unsigned rule_version=1;
    std::optional<std::size_t> visible_total; // Source completeness, independent of batch capacity.
    BattleCoverage coverage=BattleCoverage::missing;
    std::size_t observed{},processed{},overflow{},omitted_touching{},omitted_projected{},omitted_unknown{};
    std::optional<double> earliest_omitted_contact,individual_coverage; // Measured retention fraction, not probability.
    std::vector<std::size_t> indices; // Into the original ragged list, one index per set mask bit.
    std::vector<std::uint8_t> mask; // Dense prefix of valid rows followed by padding.
    std::vector<std::uint16_t> field_masks; // BattleEntityField bits per padded row. Position zero is a valid coordinate.
    BattleGeometryRisk retained_incoming{perception::RegionContact::separated,{},true};
    bool retained_uncertain{};
    bool cautious() const {return overflow || coverage!=BattleCoverage::complete;}
    BattleEntityAssessment assess() const;
};
struct BattleTemporalState {
    BattlePercept percept;
    BattleFighter self,foe;
    std::uint64_t context_key{},segment_first{},oldest_tick{};
    std::size_t dropped_updates{};
    bool continuous{},terminal{},active{};
    std::optional<perception::Velocity> self_velocity,foe_velocity;
    std::vector<BattleActionSpan> self_actions,foe_actions;
    std::vector<BattlePhysicalSample> own_readback;
    std::shared_ptr<const BattlePublicView> observation;
    std::vector<BattleEntityMotion> entities; // Same order as observation->entities().items.
    std::vector<BattleTrack> disappeared; // Requires a complete, individually identified current inventory.
    bool disappearances_complete{};
    BattleGeometryRisk incoming,outgoing;
    std::optional<double> health_lead,resource_lead,self_rear_room,foe_rear_room;
    std::optional<bool> opportunity; // A known current opening on an actionable fighter against a constrained opponent.
    BattleEntityBatch entity_batch(std::size_t capacity) const;
    // Summaries for the whole contiguous segment, including updates evicted from the short window.
    std::uint64_t self_onsets{},foe_onsets{},acknowledged_updates{};
};
std::optional<bool> battle_constraint(const BattleFighterFacts&,BattleConstraintKind,std::uint64_t sampled_tick,
                                     std::uint64_t at_tick,std::optional<MoveId> command={});

class BattleTemporalHistory {
    struct Entry {BattleFrame frame;bool self_onset{},foe_onset{};};
    std::size_t capacity_,dropped_{};
    double projection_updates_;
    std::deque<Entry> frames_;
    std::uint64_t segment_{};
    std::optional<BattleTemporalState> previous_state_;
public:
    explicit BattleTemporalHistory(std::size_t retained_updates=32,double projection_updates=12.);
    BattleTemporalState observe(const BattleFrame&);
    void reset();
};
// Exact same-update publication, including source, disclosure, clock and readback.
// Never advances or resets an existing seat history.
bool same_battle_update(const BattleFrame&,const BattleFrame&);
} // namespace fightlab::strategy
