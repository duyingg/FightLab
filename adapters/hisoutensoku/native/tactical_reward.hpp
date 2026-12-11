#pragma once
#include "tactical_defense.hpp"

namespace fightlab::tactical_reward {
constexpr bool is_border_escape(unsigned a) { return a==220 || (a>=222 && a<=226); }
constexpr bool is_tech(unsigned a) { return a==180 || a==181 || (a>=197 && a<=199); }
constexpr bool is_down(unsigned a) { return a==97 || a==98 || a==99; }
constexpr bool is_blocking(unsigned a) { return a>=150 && a<=166; }

struct Followups {
    unsigned borders{}, safe_borders{}, caught_borders{}, safe_techs{}, caught_techs{};
    unsigned wakeup_hits{}, recovery_hits{}, covered_hits{};
    unsigned border{}, tech{}, wake{}, cover{};
    float border_distance{}, cover_distance{};
    bool border_hit{};

    void end_round() { border=tech=wake=cover=0; }

    void observe(unsigned before, unsigned after, bool damaged, bool crushed, bool mobile,
                 bool taken, bool landed, bool recovery, bool enemy_blocked_bullet, float distance) {
        if (taken) {
            // Attribute a confirmed hit to one opening on the defender's side.
            if (border) ++caught_borders;
            else if (tech) ++caught_techs;
            else if (wake) ++wakeup_hits;
            else if (recovery) ++recovery_hits;
        }
        if (damaged || crushed) {
            border=tech=wake=cover=0;
        } else {
            if (border) border_hit |= landed;
            if (border && --border==0 && mobile && !is_border_escape(after) && !is_tech(after) &&
                (border_hit || distance>=border_distance+60.f)) ++safe_borders;
            if (tech && --tech==0 && mobile && !is_tech(after)) ++safe_techs;
            if (wake) --wake;
            if (cover) {
                if (landed) {
                    if (distance+32.f<=cover_distance) ++covered_hits;
                    cover=0;
                }
                else --cover;
            }
        }
        if (!damaged && !crushed && is_blocking(before) && is_border_escape(after)) {
            ++borders;
            border=40;
            border_distance=distance;
            border_hit=false;
        }
        if (!damaged && !crushed && !is_tech(before) && is_tech(after)) {
            tech=25;
            wake=0;
        } else if (!damaged && !crushed && is_down(before) && !is_down(after) &&
                   !is_border_escape(after)) {
            wake=24;
        }
        if (!damaged && !crushed && !landed && enemy_blocked_bullet && cover==0) {
            cover=24;
            cover_distance=distance;
        }
    }
};

enum TacticalEvent {
    circle, charged_mixup, charged_punished, reversal_countered, graze_clear, graze_hit,
    bullet_opener_taken, guard_break_hit, spell_thousands, border_clear, border_caught,
    tech_caught, wakeup_hit, recovery_hit, bullet_cover, event_total
};
struct ScoringRule { float weight, limit; unsigned group; };
inline constexpr std::array<ScoringRule,event_total> scoring{{
    {.006f,.018f,0},{.005f,.010f,0},{-.005f,.010f,0},{-.005f,.010f,0},
    {.006f,.012f,1},{.005f,.010f,1},{-.004f,.012f,1},{.009f,.018f,2},
    {.003f,.012f,2},{.007f,.014f,1},{-.009f,.018f,1},{-.006f,.012f,1},
    {-.006f,.012f,0},{-.007f,.014f,0},{.006f,.012f,0},
}};
struct Ledger {
    std::array<int32_t,event_total> totals{};
    std::array<uint32_t,2> missing{};
    // P2 then P1 for these unscored diagnostics.
    std::array<uint32_t,4> movement{};
};
inline Ledger make_ledger(const br::Snapshot &stock, const std::array<DefenseWindow,2> &defense,
                          const std::array<Followups,2> &follow) {
    const auto delta = [](unsigned own,unsigned other) { return int32_t(own) - int32_t(other); };
    const auto event = [&](br::Event key) {
        return delta(stock.seats[1].events[key],stock.seats[0].events[key]);
    };
    const auto &a=defense[1].counts();
    const auto &b=defense[0].counts();
    const auto &x=follow[1];
    const auto &y=follow[0];
    return {{event(br::ring_out),event(br::charged_success),event(br::punished_charge),event(br::invulnerable_counter),
             delta(a.clean_graze,b.clean_graze),delta(a.graze_conversion,b.graze_conversion),
             event(br::projectile_opener),delta(b.punished_guard_breaks,a.punished_guard_breaks),event(br::spell_damage),
             delta(x.safe_borders,y.safe_borders),delta(x.caught_borders,y.caught_borders),
             delta(x.caught_techs,y.caught_techs),delta(x.wakeup_hits,y.wakeup_hits),
             delta(x.recovery_hits,y.recovery_hits),delta(x.covered_hits,y.covered_hits)},
            {stock.seats[1].unknown,stock.seats[0].unknown},
            {x.borders,y.borders,x.safe_techs,y.safe_techs}};
}
inline float event_score(unsigned i,int count) {
    const auto &rule=scoring[i];
    return std::clamp(rule.weight*float(count),-rule.limit,rule.limit);
}
inline float hp_potential(int own,int other) {
    return .000012f * float(std::clamp(own,0,10000)-std::clamp(other,0,10000));
}
struct Snapshot {
    uint64_t update{};
    Ledger ledger{};
};
static_assert(sizeof(Snapshot)==96);

inline constexpr char version[] = "soku-tactical-v3";
enum class Mode { legacy, full, half, outcome, potential };
constexpr float scale(Mode mode) { return mode==Mode::full ? 1.f : mode==Mode::half ? .5f : 0.f; }
} // namespace fightlab::tactical_reward
