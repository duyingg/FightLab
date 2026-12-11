#pragma once
#include "engine.hpp"
#include "../../../framework/native/kernel_stats.hpp"
#include <cmath>
#include <limits>

namespace fightlab::independent {
// A match owns two host frames. A rollout may still read the pre-action
// observation and score after step() has installed the post-action frame.
class TrainingMatch {
  public:
    TrainingMatch(const Kernel &kernel, int p1, int p2, uint32_t seed)
        : kernel_(kernel), match_(nullptr, kernel.api.destroy), roles_{p1, p2} {
        const auto begin = Engine::qpc();
        FightLabKernelFrameV1 first{};
        match_.reset(kernel_.api.create(p1, p2, seed, &first));
        if (!match_ || first.terminal || first.score[0] || first.score[1])
            throw std::runtime_error("Independent kernel failed to start a fresh match");
        receive(first, frames_[0], Engine::qpc());
        startup_.first_frame_seconds = double(frame().available_qpc - begin) / Engine::frequency();
    }

    const Frame &frame() const noexcept { return frames_[current_]; }
    const StartupTiming &startup_timing() const noexcept { return startup_; }
    const char *transport() const noexcept { return "in-process-kernel-v1"; }
    void record_stats(nlohmann::json &receipt) const {
        record_kernel_stats(kernel_, match_.get(), receipt);
    }

    template<class AfterSubmit>
    const Frame &step(uint16_t p1, uint16_t p2, AfterSubmit after_submit) {
        FightLabKernelFrameV1 next{};
        if (kernel_.api.step(match_.get(), p1, p2, &next) != 1)
            throw std::runtime_error("Independent kernel step failed");
        const auto readback = Engine::qpc();
        const auto &before = frame();
        if (next.applied[0] != p1 || next.applied[1] != p2 ||
            next.tick <= before.update || next.round < uint32_t(before.round) ||
            next.score[0] < before.score[0] || next.score[1] < before.score[1] ||
            next.tick - before.update > uint64_t(std::numeric_limits<int64_t>::max()))
            throw std::runtime_error("Invalid independent kernel input readback, clock or score");
        after_submit();
        auto &output = frames_[current_ ^ 1u];
        receive(next, output, readback);
        output.elapsed = next.tick - before.update;
        current_ ^= 1u;
        return frame();
    }

  private:
    const Kernel &kernel_;
    Match match_;
    std::array<int, 2> roles_;
    std::array<Frame, 2> frames_{};
    unsigned current_{};
    StartupTiming startup_{};

    void receive(const FightLabKernelFrameV1 &input, Frame &out, uint64_t readback) const {
        if (input.terminal > 1 || input.round > uint32_t(std::numeric_limits<int>::max()) ||
            input.score[0] > 2 || input.score[1] > 2 ||
            bool(input.terminal) != (std::max(input.score[0], input.score[1]) == 2) ||
            (input.terminal && input.score[0] == input.score[1]))
            throw std::runtime_error("Invalid independent kernel round or terminal score");
        for (int side = 0; side < 2; ++side) {
            const auto &obs = input.observations[side];
            if (obs[0] != float(roles_[side]) || obs[8] != float(roles_[1 - side]) ||
                !std::all_of(std::begin(obs), std::end(obs), [](float v) { return std::isfinite(v); }))
                throw std::runtime_error("Invalid independent kernel observation or role ordering");
            std::copy(std::begin(obs), std::end(obs), out.obs[side].begin());
            out.applied[side] = input.applied[side];
            out.score[side] = input.score[side];
        }
        out.update = input.tick;
        out.round = int(input.round);
        out.terminal = input.terminal != 0;
        out.readback_qpc = readback;
        out.available_qpc = Engine::qpc();
    }
};
} // namespace fightlab::independent
