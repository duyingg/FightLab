#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../soku_live/projectile_features.hpp"
#include <cassert>

using namespace fightlab_projectiles;

int main() {
    assert(visible_anchor(500, 90, -400, 420, 1));
    assert(!visible_anchor(380, 90, -400, 420, 1));
    assert(!visible_anchor(500, 450, -400, 420, 1));
    assert(!visible_anchor(800, 20, -400, 420, 2));

    Tracker tracker;
    FighterPose self{500, 0, 0, 0}, source{140, 0, 403, 17};
    auto first = [](auto emit) { emit(123, 1, 800, 240.f, 55.f); };
    auto f = tracker.sample(1, self, source, first);
    assert(f[present] == 1 && f[vx] == 0 && !has_threat(f));
    // The source has recovered. One incoming object, a harmless high flyover and a decoy moving away.
    source.action = 0;
    auto second = [](auto emit) {
        emit(132, 1, 801, 505.f, 400.f);
        emit(123, 1, 800, 255.f, 55.f);
        emit(111, 1, 805, 630.f, 55.f);
    };
    f = tracker.sample(2, self, source, second);
    assert(f[action] == .8f && f[vx] == 15.f / 32 && f[vy] == 0 && f[dx] == -245.f / 1280);
    assert(has_threat(f) && has_lingering_threat(f));
    assert(f[stride + present] == 1 && f[stride + threat] == 0);
    assert(tracker.sample(2, self, source, [](auto) { assert(false); }) == f);
    // A recycled allocation at the same address is a fresh observation.
    f = tracker.sample(3, self, source, [](auto emit) { emit(123, 2, 800, 270.f, 55.f); });
    assert(f[vx] == 0 && f[outlived_action] == 0);
    f = tracker.sample(4, self, source, [](auto) {});
    assert(f == Features{});
    // A gap in visibility also clears velocity and source-action history.
    f = tracker.sample(5, self, source, first);
    assert(f[vx] == 0 && f[outlived_action] == 0);
    // The defender approaches a stationary object; relative velocity contributes to threat.
    self.x = 478.f;
    f = tracker.sample(6, self, source, first);
    assert(has_threat(f) && f[vx] == 0 && !has_lingering_threat(f));
    // Discontinuity and round reset both discard history.
    f = tracker.sample(50, self, source, first);
    assert(!has_threat(f));
    tracker.reset();
    f = tracker.sample(50, self, source, [](auto) {});
    assert(f == Features{});

    // A parked ninth object stays in the all-object counts despite the newer, closer eight.
    tracker.reset();
    self = {500, 0, 0, 0};
    source = {200, 0, 405, 0};
    for (unsigned tick = 1; tick <= 8; ++tick) {
        if (tick == 4) source.action = 0;
        f = tracker.sample(tick, self, source, [&](auto emit) {
            emit(130, 7, 925, tick < 8 ? 600.f : 596.f, 55.f);
            if (tick >= 7)
                for (unsigned i = 0; i < 8; ++i) emit(200 + i, 1, 820 + i, 500.f, 55.f);
        });
        const auto &d = tracker.dense_features();
        assert(std::equal(f.begin(), f.end(), d.begin()));
        if (tick == 6) {
            assert(d[temporal_offset + visible_age] == 6.f / 120);
            assert(d[temporal_offset + parked_time] == 5.f / 60);
            assert(d[temporal_offset + parked_trap] == 0);
        }
        if (tick >= 7) {
            for (unsigned i = 0; i < 8; ++i) assert(d[i * stride + action] == float(820 + i) / 1000);
            assert(d[visible_count] == 9.f / 32 && d[overflow_count] == 1.f / 32);
            assert(d[outlived_count] == 1.f / 32);
            assert(d[nearby_right_count] == 9.f / 16 && d[nearby_high_count] == 9.f / 16);
        }
        if (tick == 7) {
            assert(d[trap_count] == 1.f / 32 && d[trap_threat_count] == 0);
            assert(d[delayed_count] == 0 && d[threat_count] == 8.f / 16);
        }
        if (tick == 8) {
            assert(d[trap_count] == 0 && d[delayed_count] == 1.f / 32);
            assert(d[delayed_threat_count] == 1.f / 16 && d[lingering_threat_count] == 1.f / 16);
            assert(d[threat_count] == 9.f / 16 && d[soon_threat_count] == 8.f / 16 &&
                   d[mid_threat_count] == 0 && d[late_threat_count] == 1.f / 16);
        }
    }
    tracker.sample(9, self, source, [](auto emit) { emit(130, 7, 925, 592.f, 55.f); });
    assert(tracker.dense_features()[temporal_offset + delayed_launch] == 1);
    tracker.sample(10, self, source, [](auto emit) { emit(130, 8, 925, 588.f, 55.f); });
    assert(tracker.dense_features()[temporal_offset + delayed_launch] == 0);
    tracker.sample(11, self, source, [](auto) {});
    assert(tracker.dense_features() == DenseFeatures{});

    ContactTracker contacts;
    auto contact = [&](unsigned tick, Contact state, int counter, int handle = 1) {
        contacts.sample(tick, [&](auto emit) { emit(19, handle, state, counter); });
    };
    contact(1, Contact::none, 0);
    contact(2, Contact::grazed, 0);
    contact(3, Contact::grazed, 0);
    contact(4, Contact::none, 1); // The stock handler acknowledges the previously observed graze.
    assert(contacts.totals().grazes == 1);
    contact(5, Contact::none, 2); // A second contact was consumed between the two samples.
    contact(5, Contact::none, 3);
    contact(6, Contact::blocked, 2);
    contact(7, Contact::blocked, 2);
    contact(8, Contact::hit, 2);
    contact(9, Contact::hit, 2);
    assert(contacts.totals().grazes == 2 && contacts.totals().blocks == 1 && contacts.totals().hits == 1);
    contact(10, Contact::grazed, 6, 2); // Reused allocation, then disappearance and skipped updates.
    contacts.sample(11, [](auto) {});
    contact(12, Contact::grazed, 7, 2);
    contact(14, Contact::hit, 8, 2);
    contacts.reset_round();
    contact(1, Contact::blocked, 0);
    contact(2, Contact::none, 0);
    contact(3, Contact::blocked, 0);
    assert(contacts.totals().grazes == 2 && contacts.totals().blocks == 2 && contacts.totals().hits == 1);
}
