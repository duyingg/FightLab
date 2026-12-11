#pragma once
#include "fighter.hpp"
#include "motion.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace fightlab::perception {
using Quad = std::array<std::array<int,2>,4>;

// Ordered convex corners in a common world coordinate system. Quantization can
// collapse two adjacent corners without collapsing the entire region.
inline bool has_area(const Quad &q) {
    unsigned first = 1;
    while (first < q.size() && q[first] == q[0]) ++first;
    if (first == q.size()) return false;
    const auto dx = std::int64_t(q[first][0]) - q[0][0];
    const auto dy = std::int64_t(q[first][1]) - q[0][1];
    // The magnitude of a product of two int32 differences fits in uint64.
    const auto magnitude = [](std::int64_t v) { return std::uint64_t(v < 0 ? -v : v); };
    for (unsigned i = first + 1; i < q.size(); ++i) {
        const auto x = std::int64_t(q[i][0]) - q[0][0], y = std::int64_t(q[i][1]) - q[0][1];
        const auto lhs = magnitude(dx)*magnitude(y), rhs = magnitude(dy)*magnitude(x);
        const bool left_negative = (dx < 0) != (y < 0), right_negative = (dy < 0) != (x < 0);
        if (lhs != rhs || (lhs && left_negative != right_negative)) return true;
    }
    return false;
}
inline bool axis_aligned(const Quad &q) {
    return (q[0][0]==q[3][0] && q[1][0]==q[2][0] && q[0][1]==q[1][1] && q[2][1]==q[3][1]) ||
           (q[0][1]==q[3][1] && q[1][1]==q[2][1] && q[0][0]==q[1][0] && q[2][0]==q[3][0]);
}
namespace detail {
inline bool clip_axis(double a_min, double a_max, double b_min, double b_max,
                      double speed, double &entry, double &exit_time) {
    if (speed == 0) return a_min <= b_max && b_min <= a_max;
    double first = (b_min-a_max)/speed, last = (b_max-a_min)/speed;
    if (speed < 0) std::swap(first,last);
    entry = std::max(entry,first);
    exit_time = std::min(exit_time,last);
    return entry <= exit_time;
}
inline bool motion_interval(const Quad &a, const Quad &b, double vx, double vy,
                            double &entry, double &exit_time) {
    if (axis_aligned(a) && axis_aligned(b)) {
        for (unsigned k = 0; k < 2; ++k) {
            const auto u = std::minmax(a[0][k],a[2][k]), v = std::minmax(b[0][k],b[2][k]);
            if (u.first == u.second || v.first == v.second ||
                !clip_axis(u.first,u.second,v.first,v.second,k == 0 ? vx : vy,entry,exit_time)) return false;
        }
        return true;
    }
    if (!has_area(a) || !has_area(b)) return false;
    // Use every measured edge. Integer rounding can perturb the engine's rotated opposite corner.
    for (auto polygon : {&a,&b}) for (int i=0; i<4; ++i) {
        const auto &p=(*polygon)[i], &r=(*polygon)[(i+1)%4];
        const double nx=double(p[1])-r[1], ny=double(r[0])-p[0];
        auto interval=[&](const Quad &q) {
            const auto project = [&](const auto &v) {
                return nx*(double(v[0])-a[0][0]) + ny*(double(v[1])-a[0][1]);
            };
            double low=project(q[0]), high=low;
            for (unsigned j=1;j<4;++j) {
                const double d=project(q[j]);
                low=std::min(low,d); high=std::max(high,d);
            }
            return std::pair<double,double>{low,high};
        };
        const auto u=interval(a), v=interval(b);
        if (!clip_axis(u.first,u.second,v.first,v.second,nx*vx+ny*vy,entry,exit_time)) return false;
    }
    return true;
}
} // namespace detail

inline bool sweep_pair(const Quad &a, const Quad &b, double vx, double vy,
                       double horizon, double &entry, double &exit_time) {
    if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(horizon) || horizon < 0) return false;
    entry = 0;
    exit_time = horizon;
    return detail::motion_interval(a,b,vx,vy,entry,exit_time);
}

enum class RegionContact { unknown = -1, separated = 0, touching = 1 };

namespace detail {
// A single empty set settles the question, even if the opposite source is
// missing. An invalid count never grants access to the backing storage.
template<std::size_t A, std::size_t B>
std::optional<RegionContact> incomplete_pair(RegionView<Quad,A> a, RegionView<Quad,B> b) {
    if (a.count == 0 || b.count == 0) return RegionContact::separated;
    if (!a.known() || !b.known()) return RegionContact::unknown;
    return std::nullopt;
}
} // namespace detail

template<std::size_t A, std::size_t B>
RegionContact contact(RegionView<Quad,A> attacks, RegionView<Quad,B> hurts) {
    if (auto result = detail::incomplete_pair(attacks,hurts)) return *result;
    for (int i = 0; i < attacks.count; ++i) {
        for (int j = 0; j < hurts.count; ++j) {
            double enter, leave;
            if (sweep_pair(attacks.regions[i], hurts.regions[j], 0, 0, 0, enter, leave))
                return RegionContact::touching;
        }
    }
    return RegionContact::separated;
}

struct HorizontalReach {
    RegionContact contact;
    std::optional<double> left, right;  // world units to first touch, translating attacks
};

template<std::size_t A, std::size_t B>
HorizontalReach horizontal_reach(RegionView<Quad,A> attacks, RegionView<Quad,B> hurts) {
    if (auto result = detail::incomplete_pair(attacks,hurts)) return {*result,{},{}};
    HorizontalReach reach{RegionContact::separated,{},{}};
    for (int i = 0; i < attacks.count; ++i) {
        for (int j = 0; j < hurts.count; ++j) {
            double end = std::numeric_limits<double>::infinity(), begin = -end;
            if (!detail::motion_interval(attacks.regions[i],hurts.regions[j],1,0,begin,end)) continue;
            if (begin <= 0 && end >= 0) return {RegionContact::touching,0.,0.};
            if (end < 0 && (!reach.left || -end < *reach.left)) reach.left = -end;
            if (begin > 0 && (!reach.right || begin < *reach.right)) reach.right = begin;
        }
    }
    return reach;
}

struct ContactForecast {
    bool known;
    std::optional<double> first_tick; // 0 includes an existing contact
};

template<std::size_t A, std::size_t B>
ContactForecast time_to_contact(RegionView<Quad,A> attacks, RegionView<Quad,B> hurts,
                                std::optional<Velocity> attack_velocity,
                                std::optional<Velocity> hurt_velocity, double horizon) {
    if (!std::isfinite(horizon) || horizon < 0) return {false,{}};
    if (auto result = detail::incomplete_pair(attacks,hurts)) return {*result==RegionContact::separated,{}};
    const auto finite = [](const std::optional<Velocity> &v) {
        return v && std::isfinite(v->x) && std::isfinite(v->y);
    };
    if (horizon == 0 || !finite(attack_velocity) || !finite(hurt_velocity)) {
        if (contact(attacks,hurts)==RegionContact::touching) return {true,0.};
        return {horizon == 0,{}};
    }
    const double vx = attack_velocity->x - hurt_velocity->x, vy = attack_velocity->y - hurt_velocity->y;
    if (!std::isfinite(vx) || !std::isfinite(vy)) return {false,{}};
    ContactForecast prediction{true,{}};
    for (int i = 0; i < attacks.count; ++i) {
        for (int j = 0; j < hurts.count; ++j) {
            double entry = 0, exit_time = prediction.first_tick.value_or(horizon);
            if (!detail::motion_interval(attacks.regions[i],hurts.regions[j],vx,vy,entry,exit_time)) continue;
            if (entry == 0) return {true,0.};
            prediction.first_tick = entry;
        }
    }
    return prediction;
}

inline double edge_distance2(const Quad &a, const Quad &b) {
    if (axis_aligned(a) && axis_aligned(b)) {
        // Opposite corners suffice for exact separation on each Cartesian axis.
        const auto gap=[&](unsigned axis) {
            const auto u=std::minmax(a[0][axis],a[2][axis]), v=std::minmax(b[0][axis],b[2][axis]);
            return std::max({0.,double(u.first)-v.second,double(v.first)-u.second});
        };
        const double dx=gap(0), dy=gap(1);
        return dx*dx+dy*dy;
    }
    double best=std::numeric_limits<double>::infinity();
    // A disjoint pair reaches its minimum at an endpoint projected onto the other polygon's edge.
    for (auto polygon : {&a,&b}) {
        const Quad &other=(polygon==&a ? b : a);
        for (const auto &p : *polygon) for (unsigned i=0;i<4;++i) {
            const auto &u=other[i], &v=other[(i+1)%4];
            const double dx=double(v[0])-u[0], dy=double(v[1])-u[1];
            const double px=double(p[0])-u[0], py=double(p[1])-u[1], length2=dx*dx+dy*dy;
            const double t=length2 ? std::clamp((px*dx+py*dy)/length2,0.,1.) : 0.;
            const double x=px-t*dx,y=py-t*dy;
            best=std::min(best,x*x+y*y);
        }
    }
    return best;
}

} // namespace fightlab::perception
