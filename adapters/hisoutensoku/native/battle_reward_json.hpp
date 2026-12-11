#pragma once

#include "battle_reward.hpp"
#include <cmath>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace fightlab::battle_reward {
using Json = nlohmann::json;

inline Weights read_weights(const Json &overrides) {
    if (!overrides.is_object()) throw std::runtime_error("Battle reward weights must be an object");
    auto weights = default_weights();
    for (auto it = overrides.begin(); it != overrides.end(); ++it) {
        bool found = false;
        for (std::size_t i = 0; i < terms.size(); ++i) {
            if (it.key() != terms[i].key) continue;
            if (!it->is_number() || !std::isfinite(it->get<double>()) || it->get<double>() < 0.)
                throw std::runtime_error("Battle reward weight must be finite and nonnegative: " + it.key());
            weights[i] = it->get<double>();
            found = true;
            break;
        }
        if (!found) throw std::runtime_error("Unknown battle reward weight: " + it.key());
    }
    return weights;
}

inline Json write_weights(const Weights &weights) {
    auto values = Json::object();
    for (std::size_t i = 0; i < terms.size(); ++i) values[std::string(terms[i].key)] = weights[i];
    return values;
}

inline Json profile(const Weights &weights) { return {{"version",version},{"weights",write_weights(weights)}}; }

inline Json receipt(const Counts &totals, double reward) {
    auto events = Json::object();
    auto missing = Json::array();
    for (std::size_t i = 0; i < terms.size(); ++i) {
        const auto key = std::string(terms[i].key);
        events[key] = count(totals,static_cast<Event>(i),true);
        if (totals.unknown & (1u << i)) missing.push_back(key);
    }
    if (totals.unknown & Counts::damage_unknown) missing.push_back("actor_damage_dealt");
    return {{"version",version},{"events",std::move(events)},{"missing",std::move(missing)},
            {"completed_combos",totals.combos},{"circle_combos",totals.finished_circles},{"total",reward}};
}
} // namespace fightlab::battle_reward
