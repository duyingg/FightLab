#pragma once
#include "fighter.hpp"
#include <cmath>

namespace fightlab::perception {
// Both rows are observer-relative and share units. Velocity here is measured
// displacement per decision, so variable decision intervals are never treated as frames.
inline void write_spacing(float *dst, const float *now, const float *previous,
                          float horizontal_scale, float vertical_scale) {
    const float dx = now[fighter_width + position_x] - now[position_x];
    dst[0] = dx;
    dst[1] = now[fighter_width + position_y] - now[position_y];
    dst[2] = dx * now[facing];
    dst[3] = previous ? 1.f : 0.f;
    if (!previous) { std::fill_n(dst + 4, 5, 0.f); return; }
    for (int side = 0; side < 2; ++side) {
        const int first = side * fighter_width;
        dst[4 + 2*side] = (now[first + position_x] - previous[first + position_x]) * horizontal_scale;
        dst[5 + 2*side] = (now[first + position_y] - previous[first + position_y]) * vertical_scale;
    }
    const float old_dx = previous[fighter_width + position_x] - previous[position_x];
    dst[8] = (std::abs(old_dx) - std::abs(dx)) * horizontal_scale;
}
} // namespace fightlab::perception
