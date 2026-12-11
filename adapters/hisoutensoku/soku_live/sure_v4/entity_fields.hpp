#pragma once
#include "adapter.hpp"
#include <algorithm>
#include <cmath>
namespace soku_sure {
inline bool valid_phantom(const PhantomPosition &p, int role, int side, const Field &objects) {
    if (!p.known())
        return p.sequence == -1 && !p.entity_id && p.anchor_in_view == -1 && !p.x && !p.y;
    if (role != 5 || p.sequence > 65535 || p.entity_id < 0 || !std::isfinite(p.x) || !std::isfinite(p.y) ||
        p.anchor_in_view < -1 || p.anchor_in_view > 1) return false;
    if (!p.entity_id) return true; // Body is tracked even outside the combat field.
    return std::any_of(objects.begin(), objects.end(), [&](const Entity &e) {
        return e.id == p.entity_id && e.owner == side && e.action == 899 && e.sequence == p.sequence &&
               e.x == p.x && e.y == p.y;
    });
}
template <class Pair, class Visit> void phantom_fields(Pair &pair, Visit one) {
    for (auto &p : pair) {
        one(p.sequence);
        one(p.entity_id);
        one(p.anchor_in_view);
        one(p.x);
        one(p.y);
    }
}
template <class E, class Visit> void entity_fields(E &e, Visit one) {
    one(e.id);
    one(e.parent);
    one(e.owner);
    one(e.action);
    one(e.sequence);
    one(e.pose);
    one(e.age);
    one(e.direction);
    one(e.hit_boxes);
    one(e.grazable);
    one(e.unblockable);
    one(e.grab);
    one(e.spirit_damage);
    one(e.parked);
    one(e.launched);
    one(e.armed_edge);
    one(e.x);
    one(e.y);
    one(e.vx);
    one(e.vy);
    for (auto &coord : e.bounds)
        one(coord);
    one(e.runtime_boxes);
    one(e.kind);
}
template <class H, class Visit> void hud_fields(H &h, Visit one) {
    one(h.display);
    one(h.active);
    one(h.meter);
    one(h.concealed);
    for (auto &p : h.players) {
        one(p.count);
        one(p.gauge);
        one(p.max_spirit);
        one(p.visible);
        one(p.cost);
        for (auto &card : p.hand)
            one(card);
    }
}
} // namespace soku_sure
