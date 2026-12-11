#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace fightlab_game_wire {
struct Base {
    uint64_t update;
    uint32_t index, tick, round, terminal;
    float observations[2][26];
    uint32_t hp_lost[2];
    uint16_t applied[2], score[2];
};
template<size_t Width> struct Extended {
    Base base;
    std::array<std::array<float,Width>,2> features;
    // P2 stock seat, difficulty, input type, then v7 source-measured bit.
    std::array<uint8_t,8> stock;
};
using Combat = Extended<102>;
using Fusion = Extended<640>;
static_assert(sizeof(Base)==248 && offsetof(Base,applied)==240);
static_assert(sizeof(Combat)==1072 && offsetof(Combat,stock)==1064);
static_assert(sizeof(Fusion)==5376 && offsetof(Fusion,stock)==5368);
}
