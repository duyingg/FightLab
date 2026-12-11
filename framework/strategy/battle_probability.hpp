#pragma once
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace fightlab::strategy::detail {
// Match-balanced sums and convex mixtures can drift across an endpoint by a few
// binary rounding units. Keep missing probability mass and reject broken inputs.
inline double battle_probability(double value){
    constexpr double roundoff=1e-12;
    if(!std::isfinite(value) || value < -roundoff || value > 1.+roundoff)
        throw std::invalid_argument("battle probability outside the unit interval");
    return std::clamp(value,0.,1.);
}
}
