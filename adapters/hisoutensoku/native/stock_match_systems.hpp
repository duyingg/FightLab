#pragma once

#include "stock_moves.hpp"
#include "stock_weather.hpp"
#include "../soku_live/stock_card_tables.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <random>

namespace fightlab::matchsystems {

namespace detail {
using soku_cards::defaultDecks;
using soku_cards::spellCosts;
using soku_cards::skillCommands;
using soku_cards::skillMasks;
struct ReplayDeck { int role; std::array<int, 20> cards; };
inline constexpr ReplayDeck replayDecks[] = {
#include "stock_replay_decks.inc"
};
struct CastEntry { int role, card, air, action, observations; };
struct CastTransition { int role, action, air, from, tick, to, observations; };
#include "stock_spell_entries.inc"
} // namespace detail

inline constexpr int Clear = 21;
inline constexpr int MistyRain = 1; // 霧雨
inline constexpr int Cloudy = 2;    // 曇天
inline constexpr int Sprinkle = 9;  // 疎雨
inline constexpr int MountainVapor = 11; // 晴嵐

struct CardState {
    int character = -1;
    std::array<int, 20> deck{};
    int remaining = 0;
    std::array<int, 5> hand{};
    int handSize = 0;
    int gauge = 0;
    std::array<int, 5> variant{};
    std::array<int, 5> level{};
};

inline bool validCharacter(int character) { return character >= 0 && character < 20; }

inline void shuffle(int* cards, unsigned length, std::uint32_t seed) {
    // The independent match seed determines a stable Fisher-Yates permutation.
    // The replay's original game RNG and player profile are separate inputs.
    std::mt19937 rng(seed);
    for (unsigned count = length; count > 1; --count) {
        const auto rejected = static_cast<std::uint32_t>(-count) % count;
        std::uint32_t sample;
        do { sample = static_cast<std::uint32_t>(rng()); } while (sample < rejected);
        std::swap(cards[count - 1], cards[sample % count]);
    }
}

inline void initialize(CardState& state, int role, std::uint32_t seed) {
    state = {};
    if (!validCharacter(role)) return;
    state.character = role;
    std::copy_n(detail::defaultDecks[role], state.deck.size(), state.deck.begin());
    state.remaining = static_cast<int>(state.deck.size());
    shuffle(state.deck.data(), static_cast<unsigned>(state.remaining), seed);
}

// Include the retail preset as the first choice. Each other choice is a
// complete composition from a stock REP. Shuffle only after choosing a deck.
inline void initializeMatchDeck(CardState& state, int role, std::uint32_t roll, std::uint32_t seed) {
    initialize(state, role, seed);
    const auto begin = std::lower_bound(std::begin(detail::replayDecks), std::end(detail::replayDecks), role,
        [](const auto& deck, int id) { return deck.role < id; });
    const auto end = std::upper_bound(begin, std::end(detail::replayDecks), role,
        [](int id, const auto& deck) { return id < deck.role; });
    const auto selected = roll % (1 + static_cast<unsigned>(end - begin));
    if (selected) {
        state.deck = begin[selected - 1].cards;
        shuffle(state.deck.data(), 20, seed);
    }
}

inline void reshuffleForMountainVapor(CardState& state, std::uint32_t seed) {
    std::copy_n(state.hand.begin(), state.handSize, state.deck.begin() + state.remaining);
    shuffle(state.deck.data(), static_cast<unsigned>(state.remaining + state.handSize), seed);
    std::copy_n(state.deck.begin() + state.remaining, state.handSize, state.hand.begin());
}

inline bool draw(CardState& state) {
    if (!state.remaining || state.handSize == static_cast<int>(state.hand.size())) return false;
    state.hand[state.handSize++] = state.deck[--state.remaining];
    return true;
}

// 03.rep (complete.csv, round 0 frames 1139/1140) shows the 500 -> card/0
// transition. Contact contributions come from each attacking pose's PAT.
inline void addGauge(CardState& state, int points, int weather = Clear) {
    if (points <= 0 || !state.remaining || state.handSize == static_cast<int>(state.hand.size())) return;
    state.gauge += points * (weather == Cloudy ? 2 : 1);
    if (state.gauge >= 500) {
        draw(state);
        state.gauge = 0;
    }
}

inline void rotate(CardState& state) {
    if (state.handSize > 1)
        std::rotate(state.hand.begin(), state.hand.begin() + 1, state.hand.begin() + state.handSize);
}

inline int skillCount(int role) {
    if (!validCharacter(role)) return 0;
    return detail::skillCommands[role][4] ? 5 : 4;
}

inline int skillAction(const CardState& state, int defaultSkillAction) {
    if (defaultSkillAction < 500 || defaultSkillAction > 583) return -1;
    const int slot = (defaultSkillAction - 500) / 20;
    const int button = (defaultSkillAction - 500) % 20;
    if (slot >= skillCount(state.character) || button > 3) return -1;
    const int id = defaultSkillAction + state.variant[slot] * 5;
    return stock::action(state.character, id) ? id : -1;
}

inline int commandSkillAction(const CardState& state, int command, bool useC, bool airborne) {
    for (int slot = 0; slot < skillCount(state.character); ++slot) {
        if (detail::skillCommands[state.character][slot] == command)
            return skillAction(state, 500 + slot * 20 + (airborne ? 2 : 0) + (useC ? 1 : 0));
    }
    return -1;
}

inline int skillLevel(const CardState& state, int slot, int weather = Clear) {
    if (slot < 0 || slot >= skillCount(state.character)) return -1;
    return weather == Sprinkle ? 4 : state.level[slot];
}

inline int actionSkillSlot(int action) { return action >= 500 && action <= 593 ? (action-500)/20 : -1; }
inline bool spell(int action) { return (action >= 600 && action <= 619) || (action >=650 && action<=669); }
inline const detail::CastEntry* castEntry(int role,int card,bool air) {
    for (const auto& entry : detail::castEntries)
        if (entry.role==role && entry.card==card && entry.air==int(air)) return &entry;
    return nullptr;
}
inline int spellEntryAction(int role,int card,bool air) {
    if (card<200 || card>=220) return -1;
    if (const auto* entry=castEntry(role,card,air)) return entry->action;
    return air ? -1 : card+400;
}
inline const detail::CastTransition* castTransition(int role,int action,bool air,int seq) {
    for (const auto& edge : detail::castTransitions)
        if (edge.role==role && edge.action==action && edge.air==int(air) && edge.from==seq) return &edge;
    return nullptr;
}
inline bool scriptedSpell(int role, int action) {
    return (role == 2 && (action == 601 || action == 604)) || (role == 4 && action == 606) ||
           (role == 9 && (action == 603 || action == 608)) || (role == 14 && action == 606);
}

inline bool breakFrontCard(CardState& state) {
    if (state.handSize == 0) return false;
    std::move(state.hand.begin()+1, state.hand.begin()+state.handSize, state.hand.begin());
    state.hand[--state.handSize] = 0;
    return true;
}
inline bool snowGauge(CardState& state, int amount) {
    if (amount <= state.gauge) { state.gauge -= amount; return false; }
    const bool broken = breakFrontCard(state);
    state.gauge = broken ? std::max(0, 500 + state.gauge - amount) : 0;
    return broken;
}

inline int cardCost(int character, int id, int weather = Clear) {
    if (!validCharacter(character) || id < 0) return -1;
    if (id < 21) return id == 12 ? 0 : 1;
    if (id >= 100 && id < 115) return (detail::skillMasks[character] & (1u << (id - 100))) ? 1 : -1;
    if (id < 200 || id >= 220) return -1;
    const int cost = detail::spellCosts[character][id - 200];
    return cost > 0 && weather == Cloudy ? std::max(1, cost - 1) : cost;
}

// Only advertise spells whose entry sequence can produce a body attack.
// Object launches, spell installations, throws and scripted follow-ups are
// implemented separately when their scripts are known.
inline bool entryBodyStrike(int character, int id,int sequence=0) {
    const auto* move = stock::action(character, id,sequence);
    if (!move) return false;
    for (int i = 0; i < move->poseCount; ++i) {
        const auto* frame = stock::poseAt(*move, i);
        if (frame->duration && !(frame->attackFlags & 0x80u) && !stock::attacks(*frame).empty())
            return true;
    }
    return false;
}
inline bool castBodyStrike(int role,int action,bool air) {
    unsigned visited=0;
    for (int seq=0;seq>=0 && seq<32 && !(visited & (1u<<seq));) {
        if (entryBodyStrike(role,action,seq)) return true;
        visited |= 1u<<seq;
        const auto* next=castTransition(role,action,air,seq);
        seq=next ? next->to : -1;
    }
    return false;
}

// Calls originate from an actionable grounded character. Card 0's zero-damage
// active pose has original knockback; potion 1 unlocks spirit capacity. Gourd
// 9 draws after payment. Other system-item effects require their own scripts.
inline int cardAction(const CardState& state, int weather = Clear, bool objectAttack = false,bool air=false) {
    if (!state.handSize) return -1;
    const int id = state.hand[0], cost = cardCost(state.character, id, weather);
    if (cost < 0 || (cost > state.handSize && !(weather == MountainVapor && id >= 200))) return -1;
    int action = -1;
    if (id >= 200) {
        action=spellEntryAction(state.character,id,air);
        if (action<0 || (!objectAttack && !scriptedSpell(state.character, action) && !castBodyStrike(state.character, action,air))) return -1;
        if (castEntry(state.character,id,air) && stock::action(state.character,action)) return action;
    } else if (air) {
        return -1;
    } else if (id >= 100) {
        action = 690;
    } else if (id == 0) action = 695;
    else if (id == 1) action = 694;
    else if (id == 9) action = 692;
    else if (id == 8 || id == 11) action = id == 8 ? 697 : 698;
    else if (id == 14 || id == 10) action = 691;
    else if (id == 15) action = 693;
    const auto* move = stock::action(state.character, action);
    const auto* entry = move ? stock::poseAt(*move, 0) : nullptr;
    return entry && (entry->frameFlags & 3u) ? action : -1;
}

inline int use(CardState& state, int weather = Clear, bool objectAttack = false,bool air=false) {
    if (cardAction(state, weather, objectAttack,air) < 0) return -1;
    const int id = state.hand[0];
    const int payment = std::min(state.handSize, cardCost(state.character, id, weather));
    if (id >= 200 && weather == MountainVapor && payment < cardCost(state.character,id,weather)) state.gauge = 0;
    std::move(state.hand.begin() + payment, state.hand.begin() + state.handSize, state.hand.begin());
    state.handSize -= payment;
    std::fill(state.hand.begin() + state.handSize, state.hand.end(), 0);
    if (id >= 100 && id < 200) {
        const int count = skillCount(state.character);
        const int slot = (id - 100) % count, variant = (id - 100) / count;
        const int level = state.variant[slot] == variant ? std::min(4, state.level[slot] + 1) : 1;
        state.variant[slot] = variant;
        state.level[slot] = level;
    }
    if (id == 9) {
        draw(state);
        draw(state);
    }
    return id;
}

// Canonical spirit capacity is 1000 in the exported frame format (five orbs).
// Potion recovery acceleration is independent of restoring the sealed cap.
inline void applyResourceCard(int card, int& /*hp*/, int& /*spirit*/, int& maxSpirit) {
    if (card == 1) maxSpirit = 1000;
}

inline bool endsWeatherOnUse(int card, int weather) {
    return card >= 0 && (weather == Cloudy || weather == MountainVapor);
}

inline int spellWeatherDamage(int damage, int sourceAction, int weather) {
    return weather == MistyRain && spell(sourceAction)
        ? damage * 5 / 4 : damage;
}

} // namespace fightlab::matchsystems
