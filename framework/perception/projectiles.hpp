#pragma once
#include <array>
#include <utility>

namespace fightlab::perception {
// Bounded common threat view. A game's complete entity list is owned by its
// adapter and is never resized or moved into this selection.
inline constexpr unsigned projectile_slots = 4;
template<class Candidate>
void offer_threat(std::array<Candidate,projectile_slots> &slots, Candidate candidate) {
    for (auto &slot:slots) {
        if (!slot.entity) { slot=candidate; break; }
        if (candidate.key()<slot.key()) std::swap(candidate,slot);
    }
}
}
