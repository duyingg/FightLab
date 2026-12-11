#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace fightlab::strategy::detail {

inline void validate_payoff_features(const std::vector<double>& features, std::size_t count) {
    if (features.size() != count) throw std::invalid_argument("payoff feature count differs from model schema");
    for (double value : features)
        if (!std::isfinite(value) || value < -1.0 || value > 1.0)
            throw std::invalid_argument("payoff features must be finite and in [-1,1]");
}

// An upper triangular QR factor stores the weighted least-squares problem
// for [intercept, features | payoff]. Merging scaled factors gives every
// completed match equal weight without forming the less accurate Gram matrix.
class PayoffMoments {
public:
    explicit PayoffMoments(std::size_t features = 0) : features_(features) {
        if (!features) return;
        const auto maximum = upper_.max_size();
        if (features >= maximum - 1 || features + 1 > maximum / (features + 2))
            throw std::length_error("payoff feature matrix is too large");
        upper_.resize((features + 1) * (features + 2));
        row_.resize(features + 2);
    }

    bool empty() const noexcept { return count_ == 0; }

    void observe(const std::vector<double>& x, double value) {
        validate_payoff_features(x, features_);
        row_[0] = 1;
        std::copy(x.begin(), x.end(), row_.begin() + 1);
        row_.back() = value;
        fold_row(0);
        ++count_;
    }

    void add_completed_match(const PayoffMoments& batch) noexcept {
        if (!batch.count_) return;
        const auto scale = 1.0L / std::sqrt(static_cast<long double>(batch.count_));
        for (std::size_t i = 0; i <= features_; ++i) {
            const auto* source = &batch.upper_[i * row_.size()];
            for (std::size_t j = i; j < row_.size(); ++j) row_[j] = source[j] * scale;
            fold_row(i);
        }
        ++count_;
    }

    std::vector<double> fit(double penalty) && {
        if (!count_) return {};
        const auto order = resolve_data_rank(penalty);
        // Ridge contributes sqrt(lambda) rows. They remain representable even
        // when adding lambda to an existing diagonal would round it away.
        const auto scale = std::sqrt(static_cast<long double>(penalty));
        for (std::size_t i = 1; i <= features_; ++i) {
            std::fill(row_.begin() + i, row_.end(), 0.0L);
            row_[i] = scale;
            fold_row(i);
        }
        const auto width = features_ + 1;
        std::vector<long double> solution(width);
        for (std::size_t i = width; i-- > 0;) {
            const auto* upper_row = &upper_[i * row_.size()];
            auto residual = upper_row[width];
            for (std::size_t j = i + 1; j < width; ++j) residual -= upper_row[j] * solution[j];
            solution[i] = residual / upper_row[i];
        }
        if (order.empty()) return {solution.begin(), solution.end()};
        std::vector<double> coefficients(width);
        for (std::size_t i = 0; i < width; ++i) coefficients[order[i]] = static_cast<double>(solution[i]);
        return coefficients;
    }

private:
    void eliminate(long double* target, long double* source, std::size_t i) const noexcept {
        if (source[i] == 0) return;
        const auto norm = std::hypot(target[i], source[i]);
        const auto cosine = target[i] / norm, sine = source[i] / norm;
        target[i] = norm;
        source[i] = 0;
        for (std::size_t j = i + 1; j < row_.size(); ++j) {
            const auto previous = target[j];
            target[j] = cosine * previous + sine * source[j];
            source[j] = cosine * source[j] - sine * previous;
        }
    }
    void fold_row(std::size_t first) noexcept {
        for (std::size_t i = first; i <= features_; ++i)
            eliminate(&upper_[i * row_.size()], row_.data(), i);
    }

    std::vector<std::size_t> resolve_data_rank(double penalty) {
        // With very weak ridge, roundoff in a dependent feature can appear
        // to explain unrelated payoff noise. Pivot the centered data factor
        // before regularizing and discard only numerically unresolved rows.
        const auto stride = row_.size();
        long double norm_squared = 0;
        for (std::size_t i = 0; i <= features_; ++i)
            for (std::size_t j = std::max(i, std::size_t{1}); j <= features_; ++j) {
                const auto x = upper_[i*stride+j];
                norm_squared += x*x;
            }
        const auto epsilon = std::numeric_limits<long double>::epsilon();
        if (penalty > std::sqrt(epsilon) * norm_squared) return {};
        const auto tolerance_squared = norm_squared * std::pow(epsilon * (features_ + 1), 2);
        std::vector<std::size_t> order(features_ + 1);
        std::iota(order.begin(), order.end(), std::size_t{0});
        for (std::size_t first = 1; first <= features_; ++first) {
            auto pivot = first;
            long double largest = 0;
            for (std::size_t column = first; column <= features_; ++column) {
                long double square = 0;
                for (std::size_t i = first; i <= features_; ++i) {
                    const auto x = upper_[i*stride+column];
                    square += x*x;
                }
                if (square > largest) { largest = square; pivot = column; }
            }
            if (largest <= tolerance_squared) {
                std::fill(upper_.begin() + first*stride, upper_.end(), 0.0L);
                break;
            }
            if (pivot != first) {
                for (std::size_t i = 0; i <= features_; ++i)
                    std::swap(upper_[i*stride+first], upper_[i*stride+pivot]);
                std::swap(order[first], order[pivot]);
            }
            for (std::size_t i = first + 1; i <= features_; ++i)
                eliminate(&upper_[first*stride], &upper_[i*stride], first);
        }
        return order;
    }
    std::size_t features_;
    std::size_t count_ = 0;
    std::vector<long double> upper_, row_;
};

inline double fitted_payoff(const std::vector<double>& coefficients, const std::vector<double>& features) {
    if (coefficients.empty()) throw std::logic_error("no completed match with nonterminal payoff evidence");
    validate_payoff_features(features, coefficients.size() - 1);
    double value = coefficients[0];
    for (std::size_t i = 0; i < features.size(); ++i) value += coefficients[i + 1] * features[i];
    return std::clamp(value, -1.0, 1.0);
}

} // namespace fightlab::strategy::detail
