#pragma once
#include <cstdint>

namespace fightlab_stock {
constexpr int p2 = 1;
constexpr int lunatic = 3;
constexpr uint8_t cpu_input = 1;

// FLT3 remains unchanged for VS Player. FLC1 carries this extension after
// the same timing/state payload. Both endpoints check the engine's readbacks.
struct Evidence {
    int32_t difficulty;
    uint8_t mode, submode, p1_input, p2_input;
    uint32_t hp_lost[2];
};
static_assert(sizeof(Evidence) == 16);
}
