#pragma once

#include "../native/battle_reward.hpp"

namespace fightlab::battle_reward::capture {

enum class Truth { unknown, no, yes };
enum class Path { hit, direct, special, guard };

struct Contact {
    int attacker = -1, target = -1;
    Path path = Path::direct;
    Truth projectile{}, charged_body{}, counter{}, invulnerable_startup{}, guard_opportunity{};
    int target_action = -1, target_weather = -1, hit_weather = -1, guard_kind = -1;
    unsigned damage{}, combo_limit{}, combo_hits{};
    std::uint64_t move{}, failed_charge{};
    int spell_action = -1;
};

// Verified hit reactions and actionable poses from Replay Lab CombatRules.cs.
inline bool hit_reaction(int action) {
    switch (action) {
    case 50: case 51: case 52: case 53: case 56: case 57: case 58: case 62:
    case 63: case 64: case 70: case 71: case 72: case 73: case 74: case 75:
    case 76: case 77: case 78: case 88: case 89: case 97: case 98: case 99:
    case 100: case 143: case 145:
        return true;
    default:
        return false;
    }
}

inline bool actionable(int action) {
    return (action >= 0 && action <= 10) || (action >= 197 && action <= 226) ||
        action == 180 || action == 181 || action >= 300;
}

inline bool recovered(int action) {
    return actionable(action) || (action >= 150 && action <= 166);
}

class Tracker {
    struct Spell {
        SpellProgress progress;
        unsigned start{};
        bool bounded = false, effect = false, complete = true;
    };
    struct Seat {
        ComboProgress combo;
        unsigned combo_damage{}, combo_hits{};
        bool boundary_known = true;
        std::array<Spell, 20> spells;
        std::uint64_t charged_move{}, wrong_guard_move{}, punished_move{};
    };

    std::array<Counts, 2> totals_{};
    std::array<Seat, 2> seats_{};
    std::array<int, 2> hp_writes_{};
    std::array<bool, 2> counter_hit_{}, uncertainty_{};
    std::array<unsigned, 2> inv_counter_{};
    unsigned round_updates_{}, spell_starts_{};

    void finish_combo(int side) {
        auto &seat = seats_[side];
        seat.combo.finish(totals_[side]);
        seat.combo_damage = 0;
        seat.combo_hits = 0;
    }

    void combo_unknown(int side) {
        missing(side, ring_out);
        missing(side, low_ring_out_rate);
        missing(side, large_combo);
        missing(1 - side, projectile_opener);
        finish_combo(side);
        seats_[side].boundary_known = false;
    }

    void finish_spell(int side, Spell &spell, bool ended) {
        spell.progress.finish(totals_[side], ended && spell.complete);
        spell = {};
    }

    void charged(const Contact &c, bool opening) {
        if (c.charged_body == Truth::no) return;
        if (c.charged_body != Truth::yes || !c.move) {
            if (opening && c.guard_opportunity != Truth::no) missing(c.attacker, charged_success);
            if (c.path == Path::guard && (c.guard_kind == 2 || c.guard_kind == 4 || c.guard_kind < 0)) {
                missing(c.attacker, charged_success);
                missing(c.target, charged_wrong_guard);
            }
            return;
        }
        auto &source = seats_[c.attacker];
        const bool wrong = c.path == Path::guard && (c.guard_kind == 2 || c.guard_kind == 4);
        if ((wrong || (opening && c.guard_opportunity == Truth::yes)) && source.charged_move != c.move) {
            ++totals_[c.attacker].events[charged_success];
            source.charged_move = c.move;
        }
        if (wrong && source.wrong_guard_move != c.move) {
            ++totals_[c.target].events[charged_wrong_guard];
            source.wrong_guard_move = c.move;
        }
        if (c.path == Path::guard && c.guard_kind < 0) {
            missing(c.attacker, charged_success);
            missing(c.target, charged_wrong_guard);
        }
        if (opening && c.guard_opportunity == Truth::unknown) missing(c.attacker, charged_success);
    }

    void counter(const Contact &c) {
        counter_hit_[c.target] |= c.counter == Truth::yes;
        uncertainty_[c.target] |= c.counter == Truth::unknown;
        if (c.counter == Truth::no || c.target_action < 300 || c.target_action > 669 ||
            c.hit_weather == 16 || c.target_weather == 13 || c.invulnerable_startup == Truth::no) return;
        if (c.counter == Truth::unknown || c.hit_weather < 0 || c.target_weather < 0 ||
            c.invulnerable_startup == Truth::unknown) missing(c.target, invulnerable_counter);
        else ++inv_counter_[c.target];
    }

public:
    Snapshot snapshot(std::uint64_t update) const { return {update, totals_}; }
    void missing(int side, Event event) { totals_[side].unknown |= 1u << event; }
    void damage_unknown(int side) {
        totals_[side].unknown |= Counts::damage_unknown;
        missing(side, spell_damage);
        for (auto &spell : seats_[side].spells) if (spell.progress.active) spell.complete = false;
    }

    void missing_contact(int target) {
        damage_unknown(1 - target);
        combo_unknown(1 - target);
        missing(1 - target, charged_success);
        missing(target, charged_wrong_guard);
        missing(target, punished_charge);
        missing(target, invulnerable_counter);
        uncertainty_[target] = true;
    }

    void begin_round() {
        round_updates_ = 0;
        for (auto &seat : seats_) seat.boundary_known = true;
    }

    void active_update() {
        if (round_updates_ <= 7200 && long_round(++round_updates_))
            for (auto &totals : totals_) ++totals.events[slow_round];
    }

    void finish_round() {
        for (int side = 0; side < 2; ++side) {
            finish_combo(side);
            for (auto &spell : seats_[side].spells) finish_spell(side, spell, spell.bounded && spell.effect);
        }
        seats_ = {};
    }

    void useful(int side) { ++totals_[side].events[useful_card]; }

    void spell_start(int side, int card, bool timed, bool tracked_objects = false) {
        auto &spell = seats_[side].spells[card - 200];
        finish_spell(side, spell, false);
        spell.start = ++spell_starts_;
        spell.bounded = timed || tracked_objects;
        spell.effect = tracked_objects;
        spell.progress.begin();
        if (!spell.bounded) missing(side, spell_damage);
    }

    void spell_effect(int side, int card, bool active) {
        auto &spell = seats_[side].spells[card - 200];
        if (!spell.progress.active) return;
        if (active) spell.effect = true;
        else if (spell.effect) finish_spell(side, spell, true);
    }

    void spell_incomplete(int side, int card) {
        seats_[side].spells[card - 200].complete = false;
        missing(side, spell_damage);
        missing(side, empty_spell);
    }

    void hp_write(int target, int delta) { hp_writes_[target] += delta; }

    void contact(const Contact &c) {
        if (c.target < 0) return;
        hp_write(c.target, static_cast<int>(c.damage));
        if (c.attacker < 0) {
            missing_contact(c.target);
            return;
        }
        if (c.attacker == c.target) return;
        auto &source = seats_[c.attacker];
        auto &defender = seats_[c.target];
        totals_[c.attacker].dealt_damage += c.damage;

        Spell *spell = nullptr;
        if (c.spell_action >= 200 && c.spell_action <= 219) {
            auto &exact = source.spells[c.spell_action - 200];
            if (exact.progress.active) spell = &exact;
        }
        if (!spell) for (auto &candidate : source.spells)
            if (candidate.effect && (!spell || candidate.start > spell->start)) spell = &candidate;
        if (spell) spell->progress.damage(totals_[c.attacker], c.damage);

        if (c.path == Path::guard) {
            charged(c, false);
            return;
        }
        if (c.path != Path::hit) {
            if (c.damage) combo_unknown(c.attacker);
            return;
        }
        if (!c.damage) return;
        counter(c);
        if (c.failed_charge && defender.punished_move != c.failed_charge) {
            ++totals_[c.target].events[punished_charge];
            defender.punished_move = c.failed_charge;
        }
        if (c.target_weather == 13) {
            // Typhoon suppresses the usual hitstun and combo boundary.
            if (c.charged_body != Truth::no) missing(c.attacker, charged_success);
            return;
        }
        if (c.target_weather < 0 || c.target_action < 0) combo_unknown(c.attacker);
        if (recovered(c.target_action) || c.combo_hits == 1 ||
            (c.combo_hits && c.combo_hits < source.combo_hits)) {
            finish_combo(c.attacker);
            source.boundary_known = true;
        }
        const bool opening = !source.combo.active && source.boundary_known;
        if (opening && c.projectile == Truth::yes) ++totals_[c.target].events[projectile_opener];
        else if (c.projectile != Truth::no && !source.combo.active) missing(c.target, projectile_opener);
        charged(c, opening);
        if (!source.boundary_known) return;
        source.combo_hits = c.combo_hits;
        source.combo_damage += c.damage;
        source.combo.observe(totals_[c.attacker], c.combo_limit, source.combo_damage);
    }

    void finish_update(const std::array<int, 2> &hp_delta, const std::array<int, 2> &actions = {-1, -1}) {
        for (int target = 0; target < 2; ++target) {
            if (hp_delta[target] > hp_writes_[target]) missing_contact(target);
            else if (hp_delta[target] < hp_writes_[target]) damage_unknown(1 - target);
        }
        for (int target = 0; target < 2; ++target) {
            if (inv_counter_[target] && !counter_hit_[1 - target]) {
                if (uncertainty_[1 - target]) missing(target, invulnerable_counter);
                else totals_[target].events[invulnerable_counter] += inv_counter_[target];
            }
            if (actions[target] >= 0 && !hit_reaction(actions[target])) {
                finish_combo(1 - target);
                seats_[1 - target].boundary_known = true;
            }
        }
        hp_writes_ = {};
        counter_hit_ = uncertainty_ = {};
        inv_counter_ = {};
    }
};

} // namespace fightlab::battle_reward::capture
