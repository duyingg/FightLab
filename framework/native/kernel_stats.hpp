#pragma once
#include "independent_provider.hpp"
#include <nlohmann/json.hpp>

namespace fightlab::independent {
inline void record_kernel_stats(const Kernel &kernel, void *match, nlohmann::json &receipt) {
    auto counters = nlohmann::json::object();
    if (kernel.query_stats) {
        FightLabKernelStatsV1 s{};
        if (kernel.query_stats(match, &s, sizeof(s)) != 1)
            throw std::runtime_error("Independent kernel failed to report match statistics");
        counters = {{"knockouts", s.knockouts}, {"time_decisions", s.time_decisions},
            {"tied_time_decisions", s.tied_time_decisions}, {"melee_hits", s.melee_hits},
            {"blocks", s.blocks}, {"grazes", s.grazes}, {"shots_emitted", s.shots_emitted},
            {"projectile_hits", s.projectile_hits}, {"cards_used", s.cards_used}};
    }
    if (kernel.query_stats_v2) {
        FightLabKernelStatsV2 s{};
        if (kernel.query_stats_v2(match, &s, sizeof(s)) != 1)
            throw std::runtime_error("Independent kernel failed to report extended match statistics");
        counters.update(nlohmann::json{{"weather_activations", s.weather_activations},
            {"forecast_changes", s.forecast_changes}, {"weather_orbs", s.weather_orbs},
            {"spell_cards_used", s.spell_cards_used}, {"skill_cards_used", s.skill_cards_used},
            {"skill_ranks_gained", s.skill_ranks_gained}, {"ranked_skill_hits", s.ranked_skill_hits},
            {"grab_starts", s.grab_starts}, {"grab_releases", s.grab_releases},
            {"tracking_shots", s.tracking_shots}, {"tracking_shot_hits", s.tracking_shot_hits},
            {"parked_releases", s.parked_releases}, {"parked_release_hits", s.parked_release_hits},
            {"trap_triggers", s.trap_triggers}, {"trap_hits", s.trap_hits},
            {"object_pool_overflow", s.object_pool_overflow}});
    }
    if (!counters.empty()) receipt["kernel_stats"] = std::move(counters);
    if (kernel.query_coverage) {
        FightLabKernelCoverageV1 counts{};
        if (kernel.query_coverage(match, &counts, sizeof(counts)) != 1)
            throw std::runtime_error("Independent kernel failed to report rule coverage");
        auto coverage = nlohmann::json::object();
        for (unsigned id = 0; id < 20; ++id) {
            const auto key = std::to_string(id);
            if (counts.weather[id]) coverage["effective_weather"][key] = counts.weather[id];
            if (counts.grabs[id]) coverage["grab_by_role"][key] = counts.grabs[id];
            if (counts.skill_upgrades[id]) coverage["upgrade_by_role"][key] = counts.skill_upgrades[id];
            for (unsigned spell = 0; spell < 20; ++spell)
                if (counts.spells[id][spell]) coverage["spell_by_role_and_card"][key + "/" + std::to_string(200 + spell)] = counts.spells[id][spell];
        }
        receipt["kernel_coverage"] = std::move(coverage);
    }
}

inline void add_kernel_stats(nlohmann::json &totals, const nlohmann::json &receipt) {
    auto counters = receipt.find("kernel_stats");
    if (counters == receipt.end()) return;
    for (auto &[key, value] : counters->items())
        totals[key] = totals.value(key, uint64_t(0)) + value.get<uint64_t>();
}
} // namespace fightlab::independent
