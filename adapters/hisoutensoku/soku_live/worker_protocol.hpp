#pragma once
#include <cstdint>

namespace fightlab_worker {
struct Command {
    char magic[4];
    std::uint8_t p1, p2;
    std::uint16_t reserved;
    std::uint32_t seed;
};
static_assert(sizeof(Command) == 12);
}
