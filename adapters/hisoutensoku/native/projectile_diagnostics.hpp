#pragma once

#include "engine.hpp"
#include "../soku_live/projectile_features.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fightlab {
// A decision can belong to several groups. Summary counts cover every visible
// fighter-owned object, including those outside the eight ranked slots.
inline constexpr std::array dense_group_names{
    "no_visible_objects", "visible_objects", "more_than_two_visible", "more_than_eight_visible",
    "geometric_threat", "outlived_issuer_action", "lingering_threat", "observed_delayed_release",
    "observed_delayed_release_threat", "parked_trap_like", "parked_trap_like_threat"
};
using DenseGroups = std::array<bool, dense_group_names.size()>;
inline DenseGroups dense_groups(const fightlab_projectiles::DenseFeatures &p) {
    using namespace fightlab_projectiles;
    const auto visible = p[visible_count] * 32.f;
    return {visible == 0, visible > 0, visible > 2, visible > 8, p[threat_count] > 0,
            p[outlived_count] > 0, p[lingering_threat_count] > 0, p[delayed_count] > 0,
            p[delayed_threat_count] > 0, p[trap_count] > 0, p[trap_threat_count] > 0};
}

struct ProjectileResponses {
    unsigned decisions{}, back_input{}, dash_button{}, up_input{}, next_updates{},
             guard_entries{}, dash_flight_entries{}, hitstun_entries{}, hp_loss_updates{},
             outcome_measured_updates{}, graze_event_updates{}, projectile_block_updates{}, projectile_hit_updates{};
    uint64_t hp_lost{}, graze_events{}, projectile_blocks{}, projectile_hits{};

    void observe(const Frame &before, const Frame &after, int seat) {
        ++decisions;
        const auto &obs = before.obs[seat];
        const unsigned keys = after.applied[seat];
        back_input += (obs[9] > obs[1] && (keys & 4u)) || (obs[9] < obs[1] && (keys & 8u));
        dash_button += (keys & 128u) != 0;
        up_input += (keys & 1u) != 0;
        if (after.update != before.update + 1 || before.round != after.round) return;
        ++next_updates;
        const auto action = [](const Frame &f, int s) { return std::lround(f.obs[s][3] * 1000.f); };
        const auto guard = [](long a) { return a >= 150 && a <= 158; };
        // Named standing, crouching and airborne hit reactions in SokuLib Action.hpp.
        const auto hitstun = [](long a) {
            return (a >= 50 && a <= 53) || (a >= 56 && a <= 58) || (a >= 62 && a <= 64) ||
                   (a >= 70 && a <= 78) || a == 88 || a == 89;
        };
        const auto dash_flight = [](long a) {
            return (a >= 200 && a <= 203) || (a >= 206 && a <= 212) || a == 214;
        };
        const auto prior = action(before, seat), next = action(after, seat);
        guard_entries += !guard(prior) && guard(next);
        hitstun_entries += !hitstun(prior) && hitstun(next);
        dash_flight_entries += !dash_flight(prior) && dash_flight(next);
        if (before.dense_projectiles_available && after.dense_projectiles_available &&
            after.graze_events[seat] >= before.graze_events[seat] &&
            after.projectile_blocks[seat] >= before.projectile_blocks[seat] &&
            after.projectile_hits[seat] >= before.projectile_hits[seat]) {
            ++outcome_measured_updates;
            const auto grazes = after.graze_events[seat] - before.graze_events[seat];
            const auto blocks = after.projectile_blocks[seat] - before.projectile_blocks[seat];
            const auto hits = after.projectile_hits[seat] - before.projectile_hits[seat];
            graze_events += grazes;
            projectile_blocks += blocks;
            projectile_hits += hits;
            graze_event_updates += grazes != 0;
            projectile_block_updates += blocks != 0;
            projectile_hit_updates += hits != 0;
        }
        const auto hp = [](const Frame &f, int s) { return std::lround(f.obs[s][5] * 10000.f); };
        const long lost = std::max(0L, hp(before, seat) - hp(after, seat));
        hp_loss_updates += lost > 0;
        hp_lost += static_cast<unsigned long>(lost);
    }
    nlohmann::json json() const {
        return {{"decisions", decisions}, {"back_input_decisions", back_input},
                {"dash_button_decisions", dash_button}, {"up_input_decisions", up_input},
                {"contiguous_next_updates", next_updates}, {"correct_guard_entries", guard_entries},
                {"dash_high_jump_flight_entries", dash_flight_entries},
                {"hitstun_entries", hitstun_entries}, {"object_outcome_measured_updates", outcome_measured_updates},
                {"confirmed_graze_updates", graze_event_updates}, {"confirmed_graze_events", graze_events},
                {"observed_projectile_block_updates", projectile_block_updates}, {"observed_projectile_blocks", projectile_blocks},
                {"observed_projectile_hit_updates", projectile_hit_updates}, {"observed_projectile_hits", projectile_hits},
                {"hp_loss_updates", hp_loss_updates}, {"hp_lost", hp_lost}};
    }
};

struct SeatProjectileDiagnostics {
    unsigned available{}, occupied{};
    unsigned dense_available{};
    std::array<ProjectileResponses, dense_group_names.size()> groups{};
    ProjectileResponses calm, threat, lingering, lingering_neutral;

    void observe(const Frame &before, const Frame &after, int seat) {
        if (before.dense_projectiles_available) {
            ++dense_available;
            const auto active = dense_groups(before.dense_projectiles[seat]);
            for (size_t i = 0; i < active.size(); ++i)
                if (active[i]) groups[i].observe(before, after, seat);
        }
        if (!before.projectiles_available) return;
        ++available;
        const auto &p = before.projectiles[seat];
        using namespace fightlab_projectiles;
        occupied += p[present] > 0 || p[stride + present] > 0;
        if (!has_threat(p)) {
            calm.observe(before, after, seat);
            return;
        }
        threat.observe(before, after, seat);
        if (has_lingering_threat(p)) {
            lingering.observe(before, after, seat);
            const long owner_action = std::lround(before.obs[seat][11] * 1000.f);
            if (owner_action >= 0 && owner_action <= 10)
                lingering_neutral.observe(before, after, seat);
        }
    }
    nlohmann::json json() const {
        nlohmann::json dense;
        for (size_t i = 0; i < groups.size(); ++i) dense[dense_group_names[i]] = groups[i].json();
        return {{"available_decisions", available}, {"occupied_decisions", occupied},
                {"dense_available_decisions", dense_available}, {"dense_groups", std::move(dense)},
                {"calm", calm.json()}, {"threat", threat.json()}, {"lingering_threat", lingering.json()},
                {"lingering_threat_issuer_neutral", lingering_neutral.json()}};
    }
};
} // namespace fightlab
