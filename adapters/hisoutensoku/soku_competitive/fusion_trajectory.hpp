#pragma once
#include "../soku_live/fusion_features.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace competitive::fusion_trace {
// Little-endian FLTRJ701: magic[8], u32 count, then count rows of:
// base[26] + extension[640] (float32), Stamp, chosen/P1/P2 (3*u16),
// elapsed (i64), logp/value/reward (3*f32). The base and two body slices
// carry reversible engine action/frame and nominal current-subsequence timing.
// FLFRM701 has the same header and stores Stamp + Fighter[2] per row.
struct Stamp {
    uint64_t update;
    uint32_t tick, round;
};
struct Fighter {
    uint8_t role, phase; // 0 unknown, 1 startup, 2 active, 3 recovery, 4 inter-hit gap
    uint16_t action;
    uint32_t action_frame, phase_elapsed, phase_remaining;
};
static_assert(sizeof(Stamp) == 16 && sizeof(Fighter) == 16);
constexpr unsigned full_row_bytes = 130 + 4 * fightlab_fusion::width + sizeof(Stamp);
constexpr unsigned compact_row_bytes = sizeof(Stamp) + 2 * sizeof(Fighter);
inline constexpr const char *phase_names[]{"unknown", "startup", "active", "recovery", "inter_hit_gap"};

inline uint32_t integer(float value, double scale, uint32_t maximum) {
    const double scaled = double(value) * scale;
    if (!std::isfinite(scaled) || scaled < -.01 || scaled > double(maximum) + .01)
        throw std::runtime_error("Invalid fusion frame counter");
    return static_cast<uint32_t>(std::llround(scaled));
}
inline Fighter decode(const float *base, const float *features, unsigned side) {
    namespace f = fightlab_fusion;
    base += side * 8;
    const float *timing = features + (side ? f::opponent_body : f::own_body) + f::phase;
    Fighter result{};
    result.role = static_cast<uint8_t>(integer(base[0], 1, 19));
    result.action = static_cast<uint16_t>(integer(base[3], 1000, 65535));
    result.action_frame = integer(base[4], 1000, UINT32_MAX);
    if (timing[0] == 1.f) {
        for (unsigned i=1; i<=4; ++i) {
            if (timing[i] != 1.f) continue;
            if (result.phase) throw std::runtime_error("Ambiguous fusion phase");
            result.phase = static_cast<uint8_t>(i);
        }
        if (!result.phase) throw std::runtime_error("Missing fusion phase");
        result.phase_elapsed = integer(timing[6], 120, UINT32_MAX);
        result.phase_remaining = integer(timing[7], 120, UINT32_MAX);
    } else if (timing[0] != 0.f) throw std::runtime_error("Invalid fusion phase availability");
    return result;
}
} // namespace competitive::fusion_trace
