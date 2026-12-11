#pragma once

#include "projectile_features.hpp"

namespace fightlab_combat {
using Tracker = fightlab_projectiles::Tracker;
constexpr unsigned bullet_slots = 4;
constexpr unsigned bullet_time = bullet_slots * fightlab_projectiles::stride;
constexpr unsigned box_slots = 5, box_stride = 4;
enum Field : unsigned {
    timing_valid = bullet_time + bullet_slots * fightlab_projectiles::temporal_stride,
    startup, active, recovery, inter_hit_gap, subsequence_elapsed, phase_elapsed, phase_remaining,
    startup_length, active_length, recovery_length, attack_count, hurt_count, attack_present,
    attack_boxes, hurt_boxes = attack_boxes + box_slots * box_stride,
    width = hurt_boxes + box_slots * box_stride
};
using Features = std::array<float, width>;
using Wire = std::array<Features, 2>;
static_assert(timing_valid == 48 && attack_boxes == 62 && hurt_boxes == 82 && width == 102);

inline void copy_projectiles(Features &out, const fightlab_projectiles::DenseFeatures &dense) {
    std::copy_n(dense.begin(), bullet_time, out.begin());
    std::copy_n(dense.begin() + fightlab_projectiles::temporal_offset,
                bullet_slots * fightlab_projectiles::temporal_stride, out.begin() + bullet_time);
}

struct Pose {
    int duration;
    bool has_attack_box;
};

// Nominal body-box timing for this finite PAT subsequence only. Intervals are
// [begin,end), so the final tick of a phase has one tick remaining. Input,
// cancels, hitstop and scripts can change when the fighter actually leaves it.
// The caller supplies a zeroed Features. Unknown timing leaves 48..58 zero.
template<class ReadPose>
void write_timing(Features &out, unsigned pose_count, unsigned pose_id, unsigned pose_tick,
                  unsigned sequence_tick, ReadPose read_pose) {
    if (pose_id >= pose_count) return;
    int elapsed = 0, total = 0, first_active = -1, last_active_end = 0, active_ticks = 0;
    int phase_begin = 0, phase_end = -1;
    bool previous_active = false, current_active = false;
    for (unsigned i = 0; i < pose_count; ++i) {
        const Pose pose = read_pose(i);
        // Stock PATs include 6000- and 9999-tick wait poses (e.g. Yukari
        // 721.1 and Suika 605.10). Treat their exit time as unknown.
        if (pose.duration <= 0 || pose.duration >= 6000) return;
        if (i == pose_id) {
            if (pose_tick >= unsigned(pose.duration)) return;
            elapsed = total + int(pose_tick);
            // A script that seeks, stalls or repeats poses can break the PAT timeline.
            if (unsigned(elapsed) != sequence_tick) return;
            current_active = pose.has_attack_box;
        }
        if (i && pose.has_attack_box != previous_active) {
            if (i <= pose_id) phase_begin = total;
            else if (phase_end < 0) phase_end = total;
        }
        if (pose.has_attack_box) {
            if (first_active < 0) first_active = total;
            active_ticks += pose.duration;
            last_active_end = total + pose.duration;
        }
        previous_active = pose.has_attack_box;
        total += pose.duration;
    }
    if (first_active < 0) return; // Idle, movement and object-only attacks have no body attack window.
    if (phase_end < 0) phase_end = total;
    Field phase = inter_hit_gap;
    if (current_active) phase = active;
    else if (elapsed < first_active) phase = startup;
    else if (elapsed >= last_active_end) phase = recovery;
    out[timing_valid] = out[phase] = 1.f;
    out[subsequence_elapsed] = elapsed / 120.f;
    out[phase_elapsed] = (elapsed - phase_begin) / 120.f;
    out[phase_remaining] = (phase_end - elapsed) / 120.f;
    out[startup_length] = first_active / 120.f;
    out[active_length] = active_ticks / 120.f;
    out[recovery_length] = (total - last_active_end) / 120.f;
}

struct Bounds { float min_x, min_y, max_x, max_y; };

// Native transformed boxes use world X and downward Y. Rotated boxes give an
// origin and two edge vectors. The 4-value wire rectangle encloses all corners.
inline Bounds rotated_bounds(float x, float y, float ux, float uy, float vx, float vy) {
    return {x + std::min(0.f, ux) + std::min(0.f, vx), y + std::min(0.f, uy) + std::min(0.f, vy),
            x + std::max(0.f, ux) + std::max(0.f, vx), y + std::max(0.f, uy) + std::max(0.f, vy)};
}

inline void write_box(Features &out, unsigned offset, Bounds bounds, float actor_x, float actor_y) {
    // Stage axes as used by the projectile features: right-positive X and up-positive Y.
    out[offset]     = (bounds.min_x - actor_x) / 1280.f;
    out[offset + 1] = (-bounds.max_y - actor_y) / 1000.f;
    out[offset + 2] = (bounds.max_x - actor_x) / 1280.f;
    out[offset + 3] = (-bounds.min_y - actor_y) / 1000.f;
}
}
