#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>

namespace fightlab_projectiles {
constexpr unsigned slots = 2, stride = 8;
enum Field : unsigned { present, action, dx, dy, vx, vy, threat, outlived_action };
using Features = std::array<float, slots * stride>;
using Wire = std::array<Features, 2>; // Observer seat P1, then P2. Each observes the other seat's objects.
static_assert(sizeof(Wire) == 128);
constexpr unsigned dense_slots = 8, temporal_offset = dense_slots * stride, temporal_stride = 4;
enum TemporalField : unsigned { visible_age, parked_time, delayed_launch, parked_trap };
enum DenseSummary : unsigned {
    visible_count = temporal_offset + dense_slots * temporal_stride, overflow_count, threat_count,
    lingering_threat_count, delayed_threat_count, trap_threat_count, outlived_count, delayed_count,
    trap_count, nearby_left_count, nearby_right_count, nearby_low_count, nearby_high_count,
    soon_threat_count, mid_threat_count, late_threat_count
};
using DenseFeatures = std::array<float, late_threat_count + 1>;
using DenseWire = std::array<DenseFeatures, 2>;
static_assert(sizeof(DenseFeatures) == 112 * sizeof(float) && sizeof(DenseWire) == 896);

inline bool has_threat(const Features &f) {
    return f[threat] != 0 || f[stride + threat] != 0;
}
inline bool has_lingering_threat(const Features &f) {
    return (f[threat] && f[outlived_action]) || (f[stride + threat] && f[stride + outlived_action]);
}

struct FighterPose {
    float x, y;
    unsigned action, frame;
};

// A rendered anchor, using the same translation and zoom as the 640x480 game surface.
// World y points upward, screen y downward. Partly visible sprites whose anchor is offscreen are omitted.
inline bool visible_anchor(float x, float y, float cameraX, float cameraY, float zoom) {
    const float screenX = (x + cameraX) * zoom, screenY = (cameraY - y) * zoom;
    return zoom > 0 && screenX >= 0 && screenX <= 640 && screenY >= 0 && screenY <= 480;
}

// One tracker per observer. Identity is only used to match consecutive visible positions;
// neither the game address nor the allocation handle enters the observation or breaks ties.
class Tracker {
    struct History {
        int handle{};
        uint32_t seen{};
        float x{}, y{};
        bool linger{};
        unsigned age{}, parked{};
        bool launched{};
    };
    struct Candidate {
        std::array<float, stride> data{};
        float cost = std::numeric_limits<float>::infinity();
        std::array<float, temporal_stride> temporal{};
    };
    std::unordered_map<uintptr_t, History> history;
    Features features{};
    DenseFeatures dense{};
    FighterPose lastSource{}, lastSelf{};
    uint32_t lastTick{};
    bool sampled{};

  public:
    void reset() { history.clear(); sampled = false; features = {}; dense = {}; }
    const DenseFeatures &dense_features() const { return dense; }

    // visit emits (identity, allocation handle, current visual action, world x, world y).
    template <class Visit>
    const Features &sample(uint32_t tick, FighterPose self, FighterPose source, Visit visit) {
        if (sampled && tick == lastTick) return features;
        const bool continuous = sampled && tick == lastTick + 1;
        if (!continuous) history.clear();
        const float selfVx = continuous ? self.x - lastSelf.x : 0.f;
        const float selfVy = continuous ? self.y - lastSelf.y : 0.f;
        const bool changedAction = source.action != lastSource.action || source.frame < lastSource.frame;
        dense = {};
        std::array<Candidate, dense_slots> best{};
        visit([&](uintptr_t id, int handle, unsigned animation, float x, float y) {
            if (!std::isfinite(x) || !std::isfinite(y)) return;
            auto [it, fresh] = history.try_emplace(id);
            auto &previous = it->second;
            const bool matched = !fresh && previous.handle == handle && previous.seen == lastTick;
            const float speedX = matched ? x - previous.x : 0.f;
            const float speedY = matched ? y - previous.y : 0.f;
            const bool linger = matched && (previous.linger || changedAction);
            const float travel2 = speedX * speedX + speedY * speedY;
            const unsigned age = matched ? std::min(previous.age + 1, 120u) : 1;
            const unsigned parked = matched && travel2 <= 1.f ? std::min(previous.parked + 1, 60u) : 0;
            const bool launched = matched && (previous.launched || (previous.parked >= 6 && travel2 >= 9.f));
            const bool trap = parked >= 6;
            previous = {handle, tick, x, y, linger, age, parked, launched};

            const float deltaX = x - self.x, deltaY = y - self.y;
            // Constant-motion estimate toward a generic 48x64-radius ellipse centered 55 units
            // above the fighter's feet. This is a geometric cue, independent of game collision data.
            const float rx = deltaX / 48.f, ry = (deltaY - 55.f) / 64.f;
            const float rvx = (speedX - selfVx) / 48.f, rvy = (speedY - selfVy) / 64.f;
            const float speed2 = rvx * rvx + rvy * rvy;
            const float t = speed2 > 1e-8f ? std::clamp(-(rx * rvx + ry * rvy) / speed2, 0.f, 24.f) : 0.f;
            const float missX = rx + t * rvx, missY = ry + t * rvy;
            const float miss2 = missX * missX + missY * missY;
            const bool intersects = miss2 <= 1.f;
            Candidate candidate{{1.f, float(animation) / 1000.f, deltaX / 1280.f, deltaY / 1000.f,
                                 speedX / 32.f, speedY / 32.f, float(intersects), float(linger)},
                                miss2 + t / 24.f,
                                {age / 120.f, parked / 60.f, float(launched), float(trap)}};
            dense[visible_count] += 1.f / 32;
            dense[outlived_count] += float(linger) / 32;
            dense[delayed_count] += float(launched) / 32;
            dense[trap_count] += float(trap) / 32;
            if (intersects) {
                dense[threat_count] += 1.f / 16;
                dense[lingering_threat_count] += float(linger) / 16;
                dense[delayed_threat_count] += float(launched) / 16;
                dense[trap_threat_count] += float(trap) / 16;
                dense[t <= 6.f ? soon_threat_count : t <= 12.f ? mid_threat_count : late_threat_count] += 1.f / 16;
            }
            // Nearby rectangle around the same notional body centre as the threat ellipse.
            if (std::abs(deltaX) <= 144.f && std::abs(deltaY - 55.f) <= 160.f) {
                dense[deltaX < 0.f ? nearby_left_count : nearby_right_count] += 1.f / 16;
                dense[deltaY < 55.f ? nearby_low_count : nearby_high_count] += 1.f / 16;
            }
            for (auto &slot : best) {
                if (candidate.data[threat] > slot.data[threat] ||
                    (candidate.data[threat] == slot.data[threat] && candidate.cost < slot.cost))
                    std::swap(slot, candidate);
            }
        });
        for (auto it = history.begin(); it != history.end();) {
            if (it->second.seen != tick) it = history.erase(it);
            else ++it;
        }
        for (unsigned i = 0; i < dense_slots; ++i) {
            std::copy(best[i].data.begin(), best[i].data.end(), dense.begin() + i * stride);
            std::copy(best[i].temporal.begin(), best[i].temporal.end(),
                      dense.begin() + temporal_offset + i * temporal_stride);
        }
        dense[overflow_count] = std::max(0.f, dense[visible_count] - dense_slots / 32.f);
        std::copy_n(dense.begin(), features.size(), features.begin());
        lastSelf = self; lastSource = source; lastTick = tick; sampled = true;
        return features;
    }
};

// Retrospective evidence for the training bridge. The player controller only uses Tracker.
enum class Contact { none, grazed, blocked, hit };
struct ContactCounts { uint32_t grazes{}, blocks{}, hits{}; };
struct ContactWire {
    std::array<uint32_t, 2> graze_events{}, projectile_blocks{}, projectile_hits{};
};
static_assert(sizeof(ContactWire) == 24);

class ContactTracker {
    struct Previous {
        int handle{};
        uint32_t tick{};
        Contact contact{};
        int grazeCounter{};
    };
    std::unordered_map<uintptr_t, Previous> history;
    uint32_t lastTick{};
    bool sampled{};
    ContactCounts counts{};

  public:
    void reset_round() { history.clear(); sampled = false; } // Counts remain cumulative over a match.
    const ContactCounts &totals() const { return counts; }
    template <class Visit>
    void sample(uint32_t tick, Visit visit) {
        if (sampled && tick == lastTick) return;
        if (!sampled || tick != lastTick + 1) history.clear();
        visit([&](uintptr_t id, int handle, Contact contact, int grazeCounter) {
            auto [it, fresh] = history.try_emplace(id);
            const auto &prev = it->second;
            if (!fresh && prev.handle == handle && prev.tick == lastTick) {
                // checkGrazed can consume GRAZED, increment grazeCounter, then clear the
                // flag before the next sample. Its acknowledgement is the same contact.
                if (prev.contact != Contact::grazed &&
                    (contact == Contact::grazed || grazeCounter > prev.grazeCounter)) ++counts.grazes;
                if (contact == Contact::blocked && prev.contact != contact) ++counts.blocks;
                if (contact == Contact::hit && prev.contact != contact) ++counts.hits;
            }
            it->second = {handle, tick, contact, grazeCounter};
        });
        for (auto it = history.begin(); it != history.end();) {
            if (it->second.tick != tick) it = history.erase(it);
            else ++it;
        }
        lastTick = tick;
        sampled = true;
    }
};
}
