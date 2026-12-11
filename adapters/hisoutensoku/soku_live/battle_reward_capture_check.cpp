#include "battle_reward_capture.hpp"
#include <cassert>

using namespace fightlab::battle_reward;
using namespace fightlab::battle_reward::capture;

int main() {
    Tracker fight;
    fight.begin_round();
    for (unsigned i = 0; i < 7200; ++i) fight.active_update();
    assert(fight.snapshot(7200).seats[0].events[slow_round] == 0);
    fight.active_update();
    fight.active_update();
    assert(fight.snapshot(7202).seats[1].events[slow_round] == 1);

    Contact hit{};
    hit.attacker = 0;
    hit.target = 1;
    hit.path = Path::hit;
    hit.projectile = Truth::yes;
    hit.target_action = 0;
    hit.target_weather = 21;
    hit.combo_limit = 96;
    hit.damage = 4000;
    fight.contact(hit);
    assert(fight.snapshot(7202).seats[0].events[large_combo] == 0);
    hit.target_action = 50;
    hit.combo_limit = 108;
    hit.damage = 1;
    fight.contact(hit);
    fight.contact(hit);
    fight.finish_update({0, 4002}, {0, 0});
    auto snapshot = fight.snapshot(7202);
    assert(snapshot.update == 7202);
    assert(snapshot.seats[0].dealt_damage == 4002);
    assert(snapshot.seats[0].events[ring_out] == 1);
    assert(snapshot.seats[0].events[large_combo] == 1);
    assert(snapshot.seats[0].combos == 1 && snapshot.seats[0].finished_circles == 1);
    assert(snapshot.seats[1].events[projectile_opener] == 1);

    Contact guard{};
    guard.attacker = 0;
    guard.target = 1;
    guard.path = Path::guard;
    guard.guard_kind = 2;
    guard.charged_body = Truth::yes;
    guard.move = 1;
    fight.contact(guard);
    fight.contact(guard);
    assert(fight.snapshot(0).seats[0].events[charged_success] == 1);
    assert(fight.snapshot(0).seats[1].events[charged_wrong_guard] == 1);

    auto blocked_opening = hit;
    blocked_opening.target_action = 500;
    blocked_opening.charged_body = Truth::yes;
    blocked_opening.guard_opportunity = Truth::no;
    blocked_opening.move = 2;
    blocked_opening.failed_charge = 3;
    fight.contact(blocked_opening);
    fight.contact(blocked_opening);
    assert(fight.snapshot(0).seats[0].events[charged_success] == 1);
    assert(fight.snapshot(0).seats[1].events[punished_charge] == 1);

    fight.spell_start(0, 205, true);
    fight.spell_effect(0, 205, true);
    hit.target_action = 0;
    hit.damage = 1250;
    fight.contact(hit);
    fight.spell_effect(0, 205, false);
    assert(fight.snapshot(0).seats[0].events[spell_damage] == 1);
    assert(fight.snapshot(0).seats[0].events[empty_spell] == 0);
    fight.spell_start(0, 205, true);
    fight.spell_effect(0, 205, true);
    fight.spell_effect(0, 205, false);
    assert(fight.snapshot(0).seats[0].events[empty_spell] == 1);
    fight.spell_start(0, 201, false);
    fight.finish_round();
    assert(fight.snapshot(0).seats[0].events[empty_spell] == 1);
    assert(fight.snapshot(0).seats[0].unknown & (1u << empty_spell));

    fight = {};
    fight.spell_start(0, 201, false, true);
    fight.spell_start(0, 204, false, true);
    hit.spell_action = 201;
    hit.damage = 2100;
    fight.contact(hit);
    fight.spell_effect(0, 201, false);
    fight.spell_effect(0, 204, false);
    assert(fight.snapshot(0).seats[0].events[spell_damage] == 2);
    assert(fight.snapshot(0).seats[0].events[empty_spell] == 1);

    fight = {};
    fight.begin_round();
    Contact counter{};
    counter.path = Path::hit;
    counter.damage = 50;
    counter.target_weather = counter.hit_weather = 21;
    counter.target_action = 500;
    counter.counter = Truth::yes;
    counter.invulnerable_startup = Truth::yes;
    counter.attacker = 0;
    counter.target = 1;
    fight.contact(counter);
    counter.attacker = 1;
    counter.target = 0;
    fight.contact(counter);
    fight.finish_update({50, 50});
    assert(fight.snapshot(0).seats[1].events[invulnerable_counter] == 0);
    assert(fight.snapshot(0).seats[0].events[invulnerable_counter] == 0);
    fight.contact(counter);
    fight.finish_update({50, 0});
    assert(fight.snapshot(0).seats[0].events[invulnerable_counter] == 1);
    assert(fight.snapshot(0).seats[1].events[invulnerable_counter] == 0);
    fight.finish_update({80, 0});
    assert(fight.snapshot(0).seats[1].dealt_damage == 100);
    assert(fight.snapshot(0).seats[1].unknown & Counts::damage_unknown);
}
