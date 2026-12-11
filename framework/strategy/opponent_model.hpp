#pragma once

#include "move.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

namespace fightlab::strategy {

struct OpponentKey {
    std::string game;
    std::string ruleset;      // Includes the adapter's context and move vocabulary versions.
    std::string opponent_id;  // A stable player/controller identity supplied by the caller.
};

struct ObservedMove {
    std::uint64_t context;    // Public situation immediately before the opponent chose the move.
    MoveId move;              // The actual move observed at that decision.
    bool sequence_start = false; // True at a new round or after an observation gap.
};

class OpponentModel {
    struct Impl;
public:
    explicit OpponentModel(OpponentKey key);
    ~OpponentModel();
    OpponentModel(OpponentModel&&) noexcept;
    OpponentModel& operator=(OpponentModel&&) noexcept;

    // Recent opponent moves are oldest first, within this match. The last two are used.
    // Results follow the first occurrence of each legal move. An empty menu returns empty.
    // A supplied prior is restricted to the legal menu and mixed with uniform support.
    // Each available history/context table adds its legal counts to eight prior observations.
    std::vector<MoveProbability> predict(std::uint64_t context, const std::vector<MoveId>& recent,
                                         const std::vector<MoveId>& legal,
                                         const std::vector<MoveProbability>& prior = {}) const;
    // Add-one-smoothed frequency across this opponent's completed matches, restricted to the legal menu.
    std::vector<MoveProbability> marginal(const std::vector<MoveId>& legal) const;

    // Hold one version of the evidence for an entire search. Release it on the same thread
    // before committing another match. The view keeps the underlying state alive.
    class ReadView {
    public:
        ReadView(ReadView&&) noexcept = default;
        ReadView& operator=(ReadView&& other) noexcept;
        std::vector<MoveProbability> predict(std::uint64_t context, const std::vector<MoveId>& recent,
                                             const std::vector<MoveId>& legal,
                                             const std::vector<MoveProbability>& prior = {}) const;
        std::vector<MoveProbability> marginal(const std::vector<MoveId>& legal) const;
        std::size_t match_count() const;
    private:
        friend class OpponentModel;
        explicit ReadView(std::shared_ptr<const Impl> state);
        std::shared_ptr<const Impl> state_;
        std::shared_lock<std::shared_mutex> lock_;
    };
    ReadView read() const;

    class Snapshot {
    public:
        ~Snapshot();
        Snapshot(const Snapshot&) = delete;
        Snapshot& operator=(const Snapshot&) = delete;
        const OpponentKey& key() const noexcept;
        std::size_t match_count() const noexcept;
        std::vector<MoveProbability> marginal(const std::vector<MoveId>& legal) const;
        std::vector<MoveProbability> predict(std::uint64_t context, const std::vector<MoveId>& recent,
                                             const std::vector<MoveId>& legal,
                                             const std::vector<MoveProbability>& prior = {}) const;
    private:
        friend class OpponentModel;
        struct Data;
        explicit Snapshot(const Impl& source);
        std::unique_ptr<const Data> data_;
    };
    // At match start or after accepting a match, freeze once on the owner thread
    // and reuse the returned pointer across frames. The first call for a new
    // version copies its prediction tables. Workers may retain it on any thread.
    std::shared_ptr<const Snapshot> freeze() const;

    // Supply actual decisions in order, with this instance's game/rules/opponent identity.
    // An incomplete or identical repeated match returns false. Reusing an ID with other moves throws.
    bool commit_match(const std::string& match_id, const std::vector<ObservedMove>& moves, bool complete);
    std::size_t match_count() const;

    // A dedicated directory stores one immutable contract and one checksummed file per completed match.
    // Concurrent saves add complete records. A failed save can be retried with the same match IDs.
    // Windows publishes with a same-directory rename; other systems use an atomic hard link.
    void save(const std::filesystem::path& directory) const;
    static OpponentModel load(const std::filesystem::path& directory, const OpponentKey& expected);

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace fightlab::strategy
