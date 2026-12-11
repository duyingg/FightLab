#pragma once
#include "adapter.hpp"
#include "controllers.hpp"
#include <algorithm>
#include <stdexcept>

namespace soku_sure {
inline int action_index(std::uint16_t mask) {
    const auto &masks = soku_sure_stock::legal_masks();
    auto it = std::lower_bound(masks.begin(), masks.end(), mask);
    return it != masks.end() && *it == mask ? static_cast<int>(it - masks.begin()) : -1;
}
inline std::uint16_t action_mask(int index) { return soku_sure_stock::legal_masks().at(index); }

inline Observation encode(const Base &base, const Field *field, const Hud &h, int seat, const PhantomPair *phantoms,
                   const GrazePair *graze) {
    if (seat != 0 && seat != 1)
        throw std::invalid_argument("Invalid seat");
    Observation out;
    out.base = base;
    if (field) {
        out.objects = *field;
        out.objects_known = true;
        for (auto &object : out.objects)
            object.owner ^= seat;
    }
    if (h.display >= 0 && h.display <= 21)
        out.hud[h.display] = 1;
    out.hud[22] = static_cast<float>(h.active);
    out.hud[23] = h.meter < 0 ? -1.f : h.meter / 1000.f;
    out.hud[24] = h.concealed ? 0.f : 1.f;
    // A forecast has no effect. Aurora reveals its name, but masks the actual rule.
    const int effect = h.active == 0 ? 21 : h.active == 1 && h.display != 19 ? h.display : -1;
    constexpr int weather_ids[]{0, 1, 2, 3, 5, 8, 9, 10, 13};
    for (int i = 0; i < 9; ++i)
        out.weather_rules[i] = effect < 0 ? -1 : int(effect == weather_ids[i]);
    out.weather_rules[9] = effect < 0 ? -1 : int(effect == 2); // Double card gauge gain.
    out.weather_rules[10] = effect < 0 ? -1 : int(effect == 7); // Snow can destroy the lead card.
    out.weather_rules[11] = effect < 0 ? -1 : int(effect == 11); // Underfunded spells under Mountain Vapor.
    out.weather_rules[12] = effect < 0 ? -1 : int(effect == 2 || effect == 11); // Card use ends these weathers.
    for (int i = 0; i < 2; ++i) {
        if (graze) out.graze[i] = (*graze)[seat ^ i];
        auto &slot = out.youmu_phantom[i];
        slot.applicable = base[i * 8] == 5;
        if (slot.applicable) {
            if (phantoms) {
                slot.position = (*phantoms)[seat ^ i];
            } else {
                // Older v4 captures positively identified the idle companion. Other
                // 899 objects can be trails or attacks and lack a stable main-body marker.
                const Entity *candidate = nullptr;
                for (const auto &e : out.objects)
                    if (e.owner == i && e.action == 899 && e.kind == static_cast<int>(CombatKind::companion)) {
                        if (candidate) { candidate = nullptr; break; }
                        candidate = &e;
                    }
                if (candidate) slot.position = {candidate->sequence, candidate->id, -1, candidate->x, candidate->y};
            }
            if (slot.position.known()) {
                const auto &pos = slot.position;
                const int owner = i * 8, other = (1 - i) * 8;
                slot.from_owner = {pos.x - 1280 * base[owner+1], pos.y - 1000 * base[owner+2]};
                slot.to_opponent = {1280 * base[other+1] - pos.x, 1000 * base[other+2] - pos.y};
            }
        }
        const auto &p = h.players[seat ^ i];
        const int start = 25 + i * 5;
        out.hud[start] = p.count < 0 ? -1.f : p.count / 5.f;
        out.hud[start + 1] = p.gauge < 0 ? -1.f : p.gauge / 500.f;
        out.hud[start + 2] = p.max_spirit < 0 ? -1.f : p.max_spirit / 1000.f;
        const bool visible = !h.concealed && p.visible && p.count >= 0 && p.count <= 5;
        out.hud[start + 3] = visible && p.count && p.cost >= 0 ? p.cost / 5.f : -1.f;
        out.hud[start + 4] = visible ? 1.f : 0.f;
        for (int slot = 0; slot < 5; ++slot)
            out.cards[i][slot] = !visible ? -1 : slot < p.count ? p.hand[slot] : -2;
        auto &play = out.card_play[i];
        play.fill(-1);
        if (visible && p.count > 0) {
            int id = p.hand.front();
            play[0] = id < 100 ? 0 : id < 200 ? 1 : 2;
            if (play[0] == 2 && p.cost >= 1 && p.cost <= 5 && effect >= 0 && effect != 11) {
                play[1] = effect == 2 ? std::max(1, p.cost - 1) : p.cost;
                play[2] = int(p.count >= play[1]);
                out.spell_payment_mask[i] = play[2] ? (1 << play[1]) - 1 : 0;
            }
            if (base[i * 8] == 5 && play[0] == 2) {
                if (id == 203)
                    play[3] = 1; // First slash must connect to enter the lock sequence.
                if (id == 208)
                    play[3] = 2; // Counter trigger.
                if (id == 202 || id == 205)
                    play[3] = 3; // Half-phantom reinforcement.
            }
        }
    }
    return out;
}
} // namespace soku_sure
