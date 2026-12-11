#pragma once

#include "battle_temporal.hpp"
#include <functional>
#include <filesystem>
#include <iosfwd>

namespace fightlab::strategy {

struct BattleActorCondition {
    BattleSeat seat=BattleSeat::first;
    std::optional<MoveId> character,opponent_character;
    std::optional<std::string> player_id,opponent_id;
};
struct BattleTrajectorySample {
    BattleActorCondition actor;
    std::shared_ptr<const BattleTemporalState> before,after;
    std::optional<MoveId> applied; // Own hardware acknowledgement on after, including a measured zero.
    std::optional<MoveId> visible_action,visible_opponent_action;
    std::optional<bool> action_onset,opponent_onset;
    std::optional<double> net_hp_exchange;
};
struct BattleSeatTrajectory {
    BattleSeat seat=BattleSeat::first;
    std::optional<std::string> player_id;
    std::size_t observations{},transitions{},discontinuities{},missing_commands{},drained{};
    std::size_t capture_dropped{};
    bool terminal_seen{};
    std::vector<std::shared_ptr<const BattleTemporalState>> frames;
    std::vector<BattleTrajectorySample> samples;
};
struct BattleTrajectoryChunk {
    BattleSeat seat{};
    std::vector<std::shared_ptr<const BattleTemporalState>> frames;
    std::vector<BattleTrajectorySample> samples;
};
struct BattleTrajectories {
    std::string match_id;
    bool complete{}; // Match completion; each lane separately reports its observation coverage.
    std::array<BattleSeatTrajectory,2> seats;
};

// Each independently supplied seat has its own observation history. A transport that
// supplies one seat produces one lane; the other is never synthesized from this lane.
class BattleTrajectoryRecorder {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit BattleTrajectoryRecorder(std::string match_id,std::array<std::optional<std::string>,2> player_ids={},
                                      std::size_t retained_updates=32);
    ~BattleTrajectoryRecorder();
    bool observe(BattleSeat seat,const BattleFrame& frame); // False for an identical retry.
    void break_segment(BattleSeat seat); // New real segment; no transition crosses this boundary.
    BattleTrajectoryChunk drain(BattleSeat seat); // Includes isolated observations as well as adjacent transitions.
    BattleTrajectories finish(bool complete);
};

struct BattleTrajectoryFilter {
    std::optional<BattleSeat> seat;
    std::optional<MoveId> character,opponent_character;
    std::optional<std::string> player_id,opponent_id;
    bool require_physical_input{};
};
// No filter pools characters; any combination can select a role, matchup, player or acknowledged commands.
std::size_t visit_battle_samples(const BattleTrajectories&,const BattleTrajectoryFilter&,
                                 const std::function<void(const BattleTrajectorySample&)>& visitor);

struct BattleObservedWindow {
    std::string source_match_id,source;
    BattleActorCondition actor;
    int start_facing{};
    std::uint64_t end_tick{};
    BattleExperience experience;
};
using BattleFamilyDecoder = std::function<std::optional<MoveId>(const BattleTemporalState& public_start,
                  int public_start_facing,const std::vector<MoveId>& own_absolute_readbacks)>;
// Opt-in, self-contained public snapshot. The original v1 writer and exchange remain readable unchanged.
void write_battle_structured_observation(std::ostream&,const BattleTemporalState&,std::size_t batch_capacity);
struct BattleWindowCounts {
    std::size_t considered{},emitted{},missing_controls{},missing_opponent{},missing_payoff{},unclassified{};
};
// Default hop uses consecutive non-overlapping windows. Both exported lanes carry the original match ID.
std::array<BattleWindowCounts,2> visit_battle_experience_windows(const BattleTrajectories&,std::size_t window_updates,
                 const BattleFamilyDecoder&,const std::function<void(const BattleObservedWindow&)>& visitor,std::size_t hop=0);

// Same factual decoder as file capture. Keep a bounded public-frame history and
// retain only classified windows for the final source transaction.
class BattleExperienceRecorder {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    BattleExperienceRecorder(std::string id,std::array<std::optional<std::string>,2> players,
                             std::size_t width,BattleFamilyDecoder decoder);
    ~BattleExperienceRecorder();
    void observe(BattleSeat seat,const BattleFrame& frame);
    std::array<std::vector<BattleExperience>,2> finish();
};

// Portable UTF-8 JSON Lines. Each public observation appears once per seat; labels reference its two timestamps.
// Chunks written before finish are provisional until the final match record certifies completion.
class BattleTrajectoryWriter {
    std::ostream* stream_;
    std::array<std::ostream*,2> lanes_;
    std::string match_id_;
    bool finished_{},failed_{};
    std::array<std::size_t,2> frames_{},samples_{};
    std::array<std::shared_ptr<const BattleTemporalState>,2> last_;
    void append(BattleSeat,const std::vector<std::shared_ptr<const BattleTemporalState>>&,
                const std::vector<BattleTrajectorySample>&);
public:
    BattleTrajectoryWriter(std::ostream&,std::string match_id);
    BattleTrajectoryWriter(std::ostream& envelope,std::ostream& first,std::ostream& second,std::string match_id);
    BattleTrajectoryWriter(const BattleTrajectoryWriter&)=delete;
    BattleTrajectoryWriter& operator=(const BattleTrajectoryWriter&)=delete;
    void write(const BattleTrajectoryChunk& chunk);
    void finish(const BattleTrajectories& match);
};

enum class BattleCaptureStatus { queued, over_capacity, failed };
struct BattleSinkResult {
    bool complete{},published{},reused{},overflowed{};
    std::filesystem::path path;
    std::array<std::size_t,2> observations{},transitions{},duplicates{},dropped{};
};
class BattleTrajectorySink {
public:
    virtual ~BattleTrajectorySink()=default;
    virtual void begin_match(std::string match_id,std::array<std::optional<std::string>,2> players={})=0;
    virtual BattleCaptureStatus observe(BattleSeat,const BattleFrame&)=0;
    virtual void break_segment(BattleSeat)=0;
    virtual BattleSinkResult end_match(bool complete)=0;
};
// One background writer handles a whole match. A full queue reports loss immediately;
// a match with lost updates can never be published as a complete trajectory.
class BattleTrajectoryFileSink final : public BattleTrajectorySink {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit BattleTrajectoryFileSink(std::filesystem::path directory,std::size_t batch_updates=64,
           std::size_t max_pending=256,std::size_t retained_updates=32,bool keep_partial=false);
    ~BattleTrajectoryFileSink() override;
    using WindowCommit=std::function<void(const std::string& source_match_id,
                      const std::array<std::vector<BattleObservedWindow>,2>&,
                      const std::array<BattleWindowCounts,2>&)>;
    // Configure between matches. Receives one batch on the worker after the real complete trajectory is published.
    void learn_windows(std::size_t window_updates,BattleFamilyDecoder decoder,WindowCommit commit,std::size_t hop=0);
    void begin_match(std::string match_id,std::array<std::optional<std::string>,2> players={}) override;
    BattleCaptureStatus observe(BattleSeat,const BattleFrame&) override;
    void break_segment(BattleSeat) override;
    BattleSinkResult end_match(bool complete) override;
};
} // namespace fightlab::strategy
