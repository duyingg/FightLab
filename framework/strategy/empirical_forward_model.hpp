#pragma once

#include "move.hpp"
#include "payoff_regression.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace fightlab::strategy {

struct EmpiricalTransition {
    std::uint64_t state;
    MoveId self_move;
    MoveId opponent_move;
    std::uint64_t next;
    double value;
    bool terminal;
    // Optional fitted model inputs. Use the decision observation, the candidate
    // joint move and only successor information reproducible from 'next'.
    std::vector<double> payoff_features{};

    friend bool operator==(const EmpiricalTransition& left, const EmpiricalTransition& right) {
        return std::tie(left.state, left.self_move, left.opponent_move, left.next, left.value, left.terminal, left.payoff_features)
            == std::tie(right.state, right.self_move, right.opponent_move, right.next, right.value, right.terminal, right.payoff_features);
    }
};

struct EmpiricalPrediction {
    std::size_t matches = 0;
    std::size_t samples = 0;
    // Empty until this exact state and joint move have enough independent matches.
    std::vector<ForwardOutcome<std::uint64_t>> outcomes;
};

class EmpiricalForwardModel {
    using Joint = std::tuple<std::uint64_t, MoveId, MoveId>;
    using Outcome = std::pair<std::uint64_t, bool>;
    struct WeightedOutcome {
        long double probability_mass = 0;
        long double value_mass = 0;
    };
    struct Evidence {
        std::size_t matches = 0;
        std::size_t samples = 0;
        std::map<Outcome, WeightedOutcome> outcomes;
    };
    using Table = std::map<Joint, Evidence>;
public:
    EmpiricalForwardModel() = default;
    EmpiricalForwardModel(std::size_t payoff_features, double ridge_penalty)
        : payoff_features_(payoff_features), ridge_penalty_(ridge_penalty) {
        if (!payoff_features || !std::isfinite(ridge_penalty) || ridge_penalty <= 0)
            throw std::invalid_argument("fitted payoff model requires features and a positive finite penalty");
    }

    // Supply the observed exchanges of one finished match. Gaps between exchanges
    // imply no additional transitions. Replay the same persisted match records to
    // rebuild the table; retaining each submitted sequence detects conflicting IDs.
    bool observe_match(const std::string& match_id, bool complete,
                       const std::vector<EmpiricalTransition>& transitions) {
        if (match_id.empty() || !complete || transitions.empty())
            throw std::invalid_argument("empirical evidence requires a completed match, ID and observations");

        Table additions;
        detail::PayoffMoments match_payoff(payoff_features_);
        for (const auto& row : transitions) {
            if (!std::isfinite(row.value) || row.value < -1.0 || row.value > 1.0)
                throw std::invalid_argument("empirical transition value must be finite and in [-1,1]");
            if (payoff_features_ && !row.terminal) match_payoff.observe(row.payoff_features, row.value);
            else if (!row.payoff_features.empty()) detail::validate_payoff_features(row.payoff_features, payoff_features_);
            auto& joint = additions[{row.state, row.self_move, row.opponent_move}];
            auto& outcome = joint.outcomes[{row.next, row.terminal}];
            ++joint.samples;
            outcome.probability_mass += 1;
            outcome.value_mass += row.value;
        }
        for (auto& entry : additions) {
            auto& joint = entry.second;
            joint.matches = 1;
            for (auto& outcome : joint.outcomes) {
                outcome.second.probability_mass /= joint.samples;
                outcome.second.value_mass /= joint.samples;
            }
        }

        std::unique_lock writer(writers_);
        std::shared_ptr<const detail::PayoffMoments> previous;
        {
            std::shared_lock read(mutex_);
            const auto saved = matches_.find(match_id);
            if (saved != matches_.end()) {
                if (saved->second == transitions) return false;
                throw std::invalid_argument("different observations for the same completed match ID");
            }
            for (const auto& [joint, added] : additions) {
                const auto existing = table_.find(joint);
                if (existing != table_.end() &&
                    added.samples > (std::numeric_limits<std::size_t>::max)() - existing->second.samples)
                    throw std::overflow_error("empirical sample count overflow");
            }
            previous = payoff_;
        }

        // Model construction and replay copies run outside the readers' lock.
        std::shared_ptr<detail::PayoffMoments> updated;
        if (!match_payoff.empty()) {
            updated = previous ? std::make_shared<detail::PayoffMoments>(*previous)
                               : std::make_shared<detail::PayoffMoments>(payoff_features_);
            updated->add_completed_match(match_payoff);
        }
        decltype(matches_) record;
        record.emplace(match_id, transitions);
        std::unique_lock publish(mutex_);
        matches_.merge(record);
        if (updated) payoff_ = std::move(updated);
        table_.merge(additions);
        for (auto& [joint, added] : additions) {
            auto& total = table_.find(joint)->second;
            ++total.matches;
            total.samples += added.samples;
            total.outcomes.merge(added.outcomes);
            for (const auto& [result, mass] : added.outcomes) {
                auto& existing = total.outcomes.find(result)->second;
                existing.probability_mass += mass.probability_mass;
                existing.value_mass += mass.value_mass;
            }
        }
        return true;
    }

    // Uniformly choose a supporting match, then uniformly choose one of its
    // observations for this joint move. Value is conditional on the outcome.
    EmpiricalPrediction predict(std::uint64_t state, MoveId self_move, MoveId opponent_move,
                                std::size_t min_matches = 1) const {
        std::shared_lock lock(mutex_);
        return predict_from(table_, state, self_move, opponent_move, min_matches);
    }

    std::size_t match_count() const {
        std::shared_lock lock(mutex_);
        return matches_.size();
    }

    class Snapshot {
    public:
        Snapshot(const Snapshot&) = delete;
        Snapshot& operator=(const Snapshot&) = delete;
        std::size_t match_count() const noexcept { return matches_; }
        EmpiricalPrediction predict(std::uint64_t state, MoveId self_move, MoveId opponent_move,
                                    std::size_t min_matches = 1) const {
            return predict_from(table_, state, self_move, opponent_move, min_matches);
        }
        // Revalue each supported nonterminal successor at the fitted horizon.
        // The callback receives the model's hypothetical successor, including
        // while pondering. Supply the same feature schema as observe_match().
        template<class FeaturesOf>
        EmpiricalPrediction predict_payoff(std::uint64_t state, MoveId self_move, MoveId opponent_move,
                                           FeaturesOf&& features_of, std::size_t min_matches = 1) const {
            if (!payoff_enabled_) throw std::logic_error("this forward model has no fitted payoff schema");
            return predict_from(table_, state, self_move, opponent_move, min_matches,
                [&](std::uint64_t next, bool terminal, double observed) {
                    return terminal ? observed : detail::fitted_payoff(coefficients_, features_of(next));
                });
        }
    private:
        friend class EmpiricalForwardModel;
        Snapshot(Table table, std::size_t matches, bool enabled, std::vector<double> coefficients)
            : table_(std::move(table)), matches_(matches), payoff_enabled_(enabled), coefficients_(std::move(coefficients)) {}
        Table table_;
        std::size_t matches_;
        bool payoff_enabled_;
        std::vector<double> coefficients_;
    };

    // Freeze at match start or after accepting new evidence; reuse the pointer
    // across frames. A retained snapshot supports lock-free queries on other
    // threads and keeps only the aggregated joint transition evidence.
    std::shared_ptr<const Snapshot> freeze() const {
        {
            std::shared_lock lock(mutex_);
            if (snapshot_ && snapshot_->match_count() == matches_.size()) return snapshot_;
        }
        std::unique_lock builder(builders_);
        Table table;
        std::shared_ptr<const detail::PayoffMoments> payoff;
        std::size_t count;
        {
            std::shared_lock read(mutex_);
            count = matches_.size();
            if (snapshot_ && snapshot_->match_count() == count) return snapshot_;
            table = table_;
            payoff = payoff_;
        }
        // Both copies represent the same completed matches. A concurrent
        // commit can proceed while this version is being fitted.
        std::vector<double> coefficients;
        if (payoff) coefficients = detail::PayoffMoments(*payoff).fit(ridge_penalty_);
        auto next = std::shared_ptr<const Snapshot>(
            new Snapshot(std::move(table), count, payoff_features_ != 0, std::move(coefficients)));
        std::shared_ptr<const Snapshot> retired;
        {
            std::unique_lock publish(mutex_);
            retired = std::exchange(snapshot_, next);
        }
        return next;
    }

private:
    struct ObservedValue {
        double operator()(std::uint64_t, bool, double observed) const { return observed; }
    };
    template<class ValueOf = ObservedValue>
    static EmpiricalPrediction predict_from(const Table& table, std::uint64_t state, MoveId self_move,
                                            MoveId opponent_move, std::size_t min_matches, ValueOf value_of = {}) {
        if (!min_matches) throw std::invalid_argument("minimum independent matches must be positive");
        const auto found = table.find({state, self_move, opponent_move});
        if (found == table.end()) return {};
        const auto& evidence = found->second;
        EmpiricalPrediction prediction{evidence.matches, evidence.samples, {}};
        if (evidence.matches < min_matches) return prediction;
        prediction.outcomes.reserve(evidence.outcomes.size());
        for (const auto& [result, mass] : evidence.outcomes) {
            prediction.outcomes.push_back({result.first,
                static_cast<double>(mass.probability_mass / evidence.matches),
                value_of(result.first, result.second, static_cast<double>(mass.value_mass / mass.probability_mass)), result.second});
        }
        return prediction;
    }

    mutable std::shared_mutex mutex_;
    std::mutex writers_;
    mutable std::mutex builders_;
    std::map<std::string, std::vector<EmpiricalTransition>> matches_;
    Table table_;
    std::size_t payoff_features_ = 0;
    std::shared_ptr<const detail::PayoffMoments> payoff_;
    double ridge_penalty_ = 1.0;
    mutable std::shared_ptr<const Snapshot> snapshot_;
};

} // namespace fightlab::strategy
