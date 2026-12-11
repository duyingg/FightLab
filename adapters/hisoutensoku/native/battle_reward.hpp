#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fightlab::battle_reward {

enum Event : std::size_t {
    ring_out, slow_round, charged_success, low_ring_out_rate, punished_charge,
    useful_card, spell_damage, empty_spell, invulnerable_counter, charged_wrong_guard,
    projectile_opener, large_combo, event_count
};

struct Term {
    std::string_view key, label;
    char coefficient;
    bool positive;
    double initial;
};

inline constexpr std::array<Term,event_count> terms{{
    {"ring_out",u8"连段出圈",'a',true,.10},
    {"slow_round",u8"对局超过2分钟的本数",'b',false,.15},
    {"charged_success",u8"蓄力择择对次数",'c',true,.08},
    {"low_ring_out_rate",u8"单场连段出圈率低于30%的次数",'d',false,.10},
    {"punished_charge",u8"蓄力择错被反击次数",'e',false,.10},
    {"useful_card",u8"技能卡升级与系统卡成功使用次数",'f',true,.04},
    {"spell_damage",u8"符卡有效期每1000伤害的档数",'g',true,.08},
    {"empty_spell",u8"零伤害符卡次数",'h',false,.08},
    {"invulnerable_counter",u8"被有发动无敌的招式康次数",'i',false,.12},
    {"charged_wrong_guard",u8"被蓄力择错防次数",'j',false,.08},
    {"projectile_opener",u8"被弹幕首次击中次数",'k',false,.06},
    {"large_combo",u8"单次连段伤害大于4000的次数",'l',true,.15},
}};

using Weights = std::array<double,event_count>;
constexpr Weights default_weights() {
    Weights weights{};
    for (std::size_t i = 0; i < weights.size(); ++i) weights[i] = terms[i].initial;
    return weights;
}

inline constexpr char version[] = "soku-battle-events-v1";
constexpr bool reaches_limit(unsigned limit) { return limit >= 100; }
constexpr bool long_round(unsigned frames) { return frames > 120 * 60; }
constexpr bool heavy_combo(unsigned damage) { return damage > 4000; }
constexpr bool low_conversion(unsigned successes, unsigned combos) {
    return combos > 0 && std::uint64_t(successes) * 10 < std::uint64_t(combos) * 3;
}

struct Counts {
    std::array<std::uint32_t,event_count> events{};
    std::uint32_t combos{}, finished_circles{}, dealt_damage{};
    // The corresponding zero may be unavailable. Observed positives remain countable.
    std::uint32_t unknown{};
    static constexpr std::uint32_t damage_unknown = 1u << event_count;
};

struct Snapshot {
    std::uint64_t update{};
    std::array<Counts,2> seats{};
};
static_assert(sizeof(Snapshot) == 136);

constexpr bool progresses(const Counts &before, const Counts &after) {
    if (after.dealt_damage < before.dealt_damage || after.combos < before.combos ||
        after.finished_circles < before.finished_circles || after.finished_circles > after.combos ||
        (after.unknown & before.unknown) != before.unknown) return false;
    for (std::size_t i = 0; i < terms.size(); ++i)
        if (after.events[i] < before.events[i]) return false;
    return true;
}

struct ComboProgress {
    bool active = false, circled = false, heavy = false;

    void observe(Counts &totals, unsigned limit, unsigned damage) {
        active = true;
        if (!circled && reaches_limit(limit)) {
            circled = true;
            ++totals.events[ring_out];
        }
        if (!heavy && heavy_combo(damage)) {
            heavy = true;
            ++totals.events[large_combo];
        }
    }
    void finish(Counts &totals) {
        if (!active) return;
        ++totals.combos;
        totals.finished_circles += circled;
        *this = {};
    }
};

struct SpellProgress {
    unsigned damage_total{};
    bool active = false;

    void begin() { damage_total = 0; active = true; }
    void damage(Counts &totals, unsigned actual) {
        if (!active) return;
        const auto previous_bracket = damage_total / 1000;
        damage_total += actual;
        totals.events[spell_damage] += damage_total / 1000 - previous_bracket;
    }
    void finish(Counts &totals, bool complete) {
        if (!active) return;
        if (complete && !damage_total) ++totals.events[empty_spell];
        if (!complete) totals.unknown |= 1u << empty_spell;
        *this = {};
    }
};

constexpr std::uint32_t count(const Counts &totals, Event event, bool terminal) {
    if (event == low_ring_out_rate) {
        return terminal && !(totals.unknown & (1u << low_ring_out_rate)) &&
            low_conversion(totals.finished_circles,totals.combos);
    }
    return totals.events[event];
}

constexpr double reward_delta(const Counts &before, const Counts &after, const Weights &weights, bool terminal) {
    double reward = 0.;
    for (std::size_t i = 0; i < terms.size(); ++i) {
        const auto event = static_cast<Event>(i);
        const auto delta = std::int64_t(count(after,event,terminal)) - count(before,event,false);
        reward += (terms[i].positive ? weights[i] : -weights[i]) * static_cast<double>(delta);
    }
    return reward;
}

} // namespace fightlab::battle_reward
