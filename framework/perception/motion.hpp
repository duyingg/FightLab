#pragma once
#include <cmath>
#include <cstdint>
#include <optional>

namespace fightlab::perception {
struct FrameStamp {
    std::uint64_t match, round, tick;
};
struct PositionSample {
    FrameStamp frame;
    std::uint64_t track;  // identify a continuous body or object, including its lifetime
    double x, y;
};
struct Velocity { double x, y; }; // world units per simulation tick

inline std::optional<Velocity> consecutive_velocity(const PositionSample &before, const PositionSample &after) {
    if (before.frame.match != after.frame.match || before.frame.round != after.frame.round ||
        before.track != after.track || after.frame.tick <= before.frame.tick ||
        after.frame.tick-before.frame.tick != 1) return std::nullopt;
    const Velocity velocity{after.x-before.x,after.y-before.y};
    if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y)) return std::nullopt;
    return velocity;
}
} // namespace fightlab::perception
