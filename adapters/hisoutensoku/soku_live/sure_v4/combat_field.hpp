#pragma once
#include "adapter.hpp"
#include <algorithm>

namespace soku_sure {
// The current pose and custom collision shape identify attack carriers. A cached
// box alone can belong to the object's previous move (e.g. Youmu's phantom).
inline CombatKind combat_kind(bool attack_carrier, int visible_boxes, int budget, bool contact_clear,
                              bool grazable, bool setup, bool companion) {
    if (attack_carrier && visible_boxes > 0 && budget > 0 && contact_clear)
        return grazable ? CombatKind::active_grazable : CombatKind::active_other;
    if (attack_carrier || setup)
        return CombatKind::inactive_attack;
    return companion ? CombatKind::companion : CombatKind::omit;
}

// Engine hit boxes use world X and downward Y. For rotated boxes the SDK gives
// an origin, its opposite corner, and both edge vectors from the origin.
struct Point { int x, y; };
struct Viewport { float left, top, right, bottom; };
// Geometric coverage at this update. Overlapping regions answer true once.
inline bool covers_attack_point(const Entity &e, double x, double y) {
    if (e.runtime_boxes < 0 || e.runtime_boxes > static_cast<int>(e.regions.size()) ||
        (!active(static_cast<CombatKind>(e.kind)) && e.kind != static_cast<int>(CombatKind::fighter_attack)))
        return false;
    for (int i = 0; i < e.runtime_boxes; ++i) {
        const auto &r = e.regions[i];
        bool positive = false, negative = false;
        for (size_t j = 0; j < r.size(); ++j) {
            const auto &a = r[j], &b = r[(j + 1) % r.size()];
            const double cross = (double(b[0]) - a[0]) * (y - a[1]) - (double(b[1]) - a[1]) * (x - a[0]);
            positive |= cross > 0;
            negative |= cross < 0;
        }
        if (positive != negative) return true;
    }
    return false;
}

inline bool intersects(const std::array<Point, 4> &p, const Viewport &v) {
    const Point u{p[1].x - p[0].x, p[1].y - p[0].y};
    const Point w{p[3].x - p[0].x, p[3].y - p[0].y};
    if (double(u.x) * w.y == double(u.y) * w.x)
        return false;
    for (Point axis : {Point{1, 0}, Point{0, 1}, Point{-u.y, u.x}, Point{-w.y, w.x}}) {
        double lo = double(axis.x) * p[0].x + double(axis.y) * p[0].y, hi = lo;
        for (auto corner : p) {
            const double d = double(axis.x) * corner.x + double(axis.y) * corner.y;
            lo = std::min(lo, d);
            hi = std::max(hi, d);
        }
        const double x0 = double(axis.x) * v.left, x1 = double(axis.x) * v.right;
        const double y0 = double(axis.y) * v.top, y1 = double(axis.y) * v.bottom;
        if (hi < std::min(x0, x1) + std::min(y0, y1) || lo > std::max(x0, x1) + std::max(y0, y1))
            return false;
    }
    return true;
}
struct FieldPeaks {
    size_t tracked{}, active_grazable{};
    void observe(const Field &field) {
        tracked = std::max(tracked, field.size());
        auto n = std::count_if(field.begin(), field.end(), [](const Entity &e) {
            return e.kind == static_cast<int>(CombatKind::active_grazable);
        });
        active_grazable = std::max(active_grazable, static_cast<size_t>(n));
    }
};
} // namespace soku_sure
