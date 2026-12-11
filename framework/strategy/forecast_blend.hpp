#pragma once

#include "move.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace fightlab::strategy {

struct BlendObservation {
    // Each component's probability for the actual move, recorded before it was seen.
    double context_probability;
    double marginal_probability;

    friend bool operator==(const BlendObservation& a, const BlendObservation& b) {
        return a.context_probability == b.context_probability &&
               a.marginal_probability == b.marginal_probability;
    }
};

// Keep a separate instance per opponent and forecast contract (legal moves,
// ruleset, horizon and component definitions). Restore it by replaying that
// contract's completed historical matches. Prediction never updates the model.
class ForecastBlend {
public:
    // Lambda weights the contextual component. Each match contributes eight
    // times its mean log score to each candidate, regardless of match duration.
    // The floor bounds scoring of surprises; it does not add mass to forecasts.
    bool observe_match(const std::string& match_id, bool complete,
                       const std::vector<BlendObservation>& observations) {
        if (!complete) return false;
        if (match_id.find_first_not_of(" \t\r\n\f\v") == std::string::npos || observations.empty())
            throw std::invalid_argument("forecast calibration requires a completed match ID and observations");

        std::array<long double, grid_.size()> score{};
        for (const auto& row : observations) {
            check_probability(row.context_probability);
            check_probability(row.marginal_probability);
            for (std::size_t i = 0; i < grid_.size(); ++i) {
                const auto probability = grid_[i] * row.context_probability +
                                         (1 - grid_[i]) * row.marginal_probability;
                score[i] += std::log((std::max)(probability_floor_, probability));
            }
        }

        std::unique_lock lock(mutex_);
        const auto [saved, added] = matches_.try_emplace(match_id, observations);
        if (!added) {
            if (saved->second == observations) return false;
            throw std::invalid_argument("different forecast evidence for the same completed match ID");
        }

        const auto scale = effective_decisions_ / observations.size();
        for (std::size_t i = 0; i < grid_.size(); ++i) log_weights_[i] += score[i] * scale;
        const auto largest = *std::max_element(log_weights_.begin(), log_weights_.end());
        long double total = 0, weighted_lambda = 0;
        for (std::size_t i = 0; i < grid_.size(); ++i) {
            // Preserve even extremely unlikely candidates in log space so later
            // matches can recover their weight after exp() underflows to zero.
            log_weights_[i] -= largest;
            const auto mass = std::exp(log_weights_[i]);
            total += mass;
            weighted_lambda += grid_[i] * mass;
        }
        context_weight_ = static_cast<double>(weighted_lambda / total);
        return true;
    }

    double context_weight() const {
        std::shared_lock lock(mutex_);
        return context_weight_;
    }

    std::size_t match_count() const {
        std::shared_lock lock(mutex_);
        return matches_.size();
    }

    // Condition each component on the legal set, retaining the first occurrence
    // of each legal move. With one usable component follow it; with neither,
    // use a uniform legal distribution. An empty legal set has no forecast.
    std::vector<MoveProbability> predict(const std::vector<MoveId>& legal,
                                         const std::vector<MoveProbability>& context,
                                         const std::vector<MoveProbability>& marginal) const {
        std::vector<MoveProbability> result;
        if (legal.empty()) return result;
        std::unordered_map<MoveId, std::size_t> index;
        index.reserve(legal.size());
        result.reserve(legal.size());
        for (MoveId move : legal) {
            if (index.emplace(move, result.size()).second) result.push_back({move, 0});
        }

        const auto contextual = conditional(context, index);
        const auto frequency = conditional(marginal, index);
        if (contextual.empty() && frequency.empty()) {
            const auto uniform = 1.0 / static_cast<double>(result.size());
            for (auto& item : result) item.probability = uniform;
            return result;
        }
        const auto& left = contextual.empty() ? frequency : contextual;
        const auto& right = frequency.empty() ? contextual : frequency;
        const long double lambda = context_weight();
        for (std::size_t i = 0; i < result.size(); ++i)
            result[i].probability = static_cast<double>(lambda * left[i] + (1 - lambda) * right[i]);
        return result;
    }

private:
    static constexpr std::array<long double, 5> grid_{0, 0.25L, 0.5L, 0.75L, 1};
    static constexpr long double effective_decisions_ = 8;
    static constexpr long double probability_floor_ = 1e-15L;

    static void check_probability(double value) {
        if (!std::isfinite(value) || value < 0 || value > 1)
            throw std::invalid_argument("forecast probability must be finite and in [0,1]");
    }

    static std::vector<long double> conditional(
        const std::vector<MoveProbability>& component,
        const std::unordered_map<MoveId, std::size_t>& index) {
        std::vector<long double> probabilities(index.size());
        long double total = 0;
        for (const auto& item : component) {
            check_probability(item.probability);
            const auto found = index.find(item.move);
            if (found == index.end()) continue;
            probabilities[found->second] += item.probability;
            total += item.probability;
        }
        if (total == 0) return {};
        for (auto& value : probabilities) value /= total;
        return probabilities;
    }

    mutable std::shared_mutex mutex_;
    std::map<std::string, std::vector<BlendObservation>> matches_;
    std::array<long double, grid_.size()> log_weights_{};
    double context_weight_ = 0.5;
};

} // namespace fightlab::strategy
