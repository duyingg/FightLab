#pragma once
#include "adapter.hpp"
#include "BattleManager.hpp"
#include "CharacterManager.hpp"
#include "Weather.hpp"
#include "GameObject.hpp"
#include <cstring>
namespace soku_sure {
inline GrazePair sample_graze(const SokuLib::BattleManager &battle) {
    GrazePair states;
    const SokuLib::CharacterManager *sides[]{&battle.leftCharacterManager, &battle.rightCharacterManager};
    for (int i = 0; i < 2; ++i) {
        auto &s = states[i];
        const auto &player = *sides[i];
        const auto &body = reinterpret_cast<const SokuLib::v2::GameObjectBase &>(player);
        if (const auto *f = body.gameData.frameData) {
            s.pose_graze = f->frameFlags.graze;
            s.pose_shot_invul = f->frameFlags.projectileInvincible;
        }
        // Original 1.10a +0x522, also recorded by native_trace::FrameReader.
        static_assert(offsetof(SokuLib::CharacterManager, offset_0x522) == 0x522);
        int16_t graze_timer;
        std::memcpy(&graze_timer, player.offset_0x522, sizeof(graze_timer));
        s.timer_graze = graze_timer != 0;
        s.timer_shot_invul = player.projectileInvulTimer != 0;
    }
    return states;
}
inline Hud sample_hud(const SokuLib::BattleManager &battle) {
    Hud h;
    h.active = SokuLib::activeWeather != SokuLib::WEATHER_CLEAR;
    h.display = int(SokuLib::displayedWeather);
    h.meter = SokuLib::weatherCounter;
    h.concealed = h.active && (SokuLib::activeWeather == SokuLib::WEATHER_MOUNTAIN_VAPOR ||
                               SokuLib::displayedWeather == SokuLib::WEATHER_MOUNTAIN_VAPOR);
    const SokuLib::CharacterManager *sides[]{&battle.leftCharacterManager, &battle.rightCharacterManager};
    for (int i = 0; i < 2; ++i) {
        const auto &p = *sides[i];
        auto &dest = h.players[i];
        dest.count = p.cardCount;
        dest.gauge = p.cardGauge;
        dest.max_spirit = p.maxSpirit;
        if (h.concealed || p.hand.size != p.cardCount || p.cardCount > 5)
            continue;
        dest.visible = 1;
        for (int j = 0; j < p.cardCount; ++j) {
            if (!p.hand.handCardBase || p.hand.handCardMax <= 0 || p.hand.handCardMax > 256 ||
                p.hand.selectedCard < 0 || p.hand.selectedCard >= p.hand.handCardMax) {
                dest.visible = 0;
                break;
            }
            auto *card = p.hand.handCardBase[(p.hand.selectedCard + j) % p.hand.handCardMax];
            if (!card) {
                dest.visible = 0;
                break;
            }
            dest.hand[j] = card->id;
            if (j == 0)
                dest.cost = card->cost <= 5 ? card->cost : -1;
        }
    }
    return h;
}
} // namespace soku_sure
