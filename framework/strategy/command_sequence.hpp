#pragma once

#include "move.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fightlab::strategy {

using CommandSequence = std::vector<MoveId>;

struct CommandSituation {
    std::uint64_t coarse, detail;
    // Own executed inputs, oldest first, ending at the decision. Start a new
    // history at a round, seat or observation discontinuity. At most eight are used.
    CommandSequence recent;
};

struct SequenceObservation {
    CommandSituation situation;
    CommandSequence commands;       // Subsequent physical inputs in execution order.
    std::optional<double> value;    // Measured return at one fixed horizon, in [-1,1].
};

struct SequenceCandidate {
    CommandSequence commands;
    double probability{};
    bool incumbent{};
    std::size_t matches{}, samples{};
    unsigned support_level{};
    // Difference of observed returns in the same situation bucket, shrunk
    // by the smaller independent match count. The two groups can be disjoint.
    std::optional<double> advantage;
    std::size_t value_matches{}, incumbent_value_matches{};
    unsigned value_level{};
};

struct SequenceMenu {
    std::vector<SequenceCandidate> candidates;
    double covered_probability{};   // Original behavioral probability of the legal returned commands.
    const SequenceCandidate& behavioral() const;
    // An observational ordering for evaluation. Sequence search compares
    // forward branches against the proposed incumbent before switching.
    const SequenceCandidate& by_value() const;
};

class CommandSequenceModel {
    struct Impl;
public:
    explicit CommandSequenceModel(std::size_t horizon, double prior_matches = 4.0,
                                  std::size_t min_value_matches = 2, std::string schema = {});
    ~CommandSequenceModel();
    CommandSequenceModel(CommandSequenceModel&&) noexcept;
    CommandSequenceModel& operator=(CommandSequenceModel&&) noexcept;

    bool observe_match(const std::string& id, bool complete, const std::vector<SequenceObservation>& rows);

    class Snapshot {
        struct Data;
        friend class CommandSequenceModel;
        explicit Snapshot(std::shared_ptr<const Data> data);
        std::shared_ptr<const Data> data_;
    public:
        std::size_t match_count() const noexcept;
        std::size_t horizon() const noexcept;
        const std::string& schema() const noexcept;
        // Deploy an immutable inference model. The schema binds the game's
        // physical commands, facing convention, public context and value horizon.
        void write(std::ostream& output) const;
        static std::shared_ptr<const Snapshot> read(std::istream& input, const std::string& expected_schema);
        // Zero limit returns every known legal sequence. A positive limit
        // includes the legal incumbent, even if it has never been observed.
        SequenceMenu propose(const CommandSituation& situation, const CommandSequence& incumbent,
                             std::size_t limit, const std::function<bool(const CommandSequence&)>& legal = {},
                             const std::function<void()>& checkpoint = {}) const;
    };
    std::shared_ptr<const Snapshot> freeze() const;
private:
    std::unique_ptr<Impl> impl_;
};

} // namespace fightlab::strategy
