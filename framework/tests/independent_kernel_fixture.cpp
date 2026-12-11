#include "../native/independent_kernel.h"
#include <chrono>
#include <cstdlib>
#include <new>
#include <thread>

namespace {
struct State {
    uint32_t roles[2];
    uint32_t seed, elapsed{};
};

void observe(const State &state, FightLabKernelFrameV1 &frame) {
    frame.tick = state.elapsed;
    frame.round = state.elapsed / 8;
    frame.terminal = state.elapsed == 16;
    for (size_t i = 0; i < 2; ++i) {
        frame.observations[i][0] = float(state.roles[i]);
        frame.observations[i][1] = float(state.seed + state.elapsed * (i + 1)) / 1000;
        frame.observations[i][8] = float(state.roles[1 - i]);
    }
    frame.score[state.seed % 2] = uint16_t(state.elapsed / 8);
}

void *create(uint32_t p1, uint32_t p2, uint32_t seed, FightLabKernelFrameV1 *initial) {
    auto state = new (std::nothrow) State{{p1, p2}, seed};
    if (state) observe(*state, *initial);
    return state;
}

int step(void *match, uint16_t p1, uint16_t p2, FightLabKernelFrameV1 *next) {
    auto &state = *static_cast<State *>(match);
    if (!state.elapsed && std::getenv("FIGHTLAB_TEST_HOLD_FIRST_STEP"))
        std::this_thread::sleep_for(std::chrono::milliseconds(750));
    ++state.elapsed;
    observe(state, *next);
    next->applied[0] = state.seed == 999 ? (p1 ^ 16) : p1;
    next->applied[1] = p2;
    return 1;
}

void destroy(void *match) { delete static_cast<State *>(match); }
} // namespace

extern "C" __declspec(dllexport) int fightlab_kernel_query(uint32_t version, uint32_t size,
                                                         FightLabKernelV1 *out) {
    if (version != FIGHTLAB_KERNEL_ABI_V1 || size != sizeof(*out)) return 0;
    *out = {version, FIGHTLAB_KERNEL_CONCURRENT_MATCHES, "fixture-only", &create, &step, &destroy};
    return 1;
}
