#pragma once
#include "../soku_live/object_list.hpp"
#include "../soku_live/fusion_features.hpp"
#include "battle_reward.hpp"
#include "tactical_reward.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

namespace fightlab {
std::filesystem::path training_bridge_path(int observation_features = -1);
class EngineTimeout : public std::runtime_error {
  public:
    explicit EngineTimeout(bool startup)
        : EngineTimeout(startup, startup ? "Private game startup timed out" : "Private game step timed out") {}
    EngineTimeout(bool startup, const std::string &message)
        : std::runtime_error(message), starting(startup) {}
    const bool starting;
};

struct Frame {
    soku_list::Frame object_list;
    std::array<fightlab_fusion::ObjectRows, 2> policy_objects;
    bool policy_objects_available{};
    std::array<std::array<float, 26>, 2> obs{};
    std::array<std::array<float, 16>, 2> projectiles{};
    bool projectiles_available{};
    std::array<std::array<float, 112>, 2> dense_projectiles{};
    std::array<std::array<float, 102>, 2> combat_features{};
    bool combat_features_available{};
    std::array<std::array<float, 640>, 2> fusion_features{};
    bool fusion_features_available{}, fusion_measured{};
    // Retrospective contacts per defender, excluded from the actor input.
    std::array<uint32_t, 2> graze_events{}, projectile_blocks{}, projectile_hits{};
    bool dense_projectiles_available{};
    std::array<uint16_t, 2> applied{};
    std::array<int, 2> score{};
    std::array<uint32_t, 2> hp_lost{};
    battle_reward::Snapshot combat_rewards{};
    bool combat_rewards_available{};
    tactical_reward::Snapshot tactical_rewards{};
    bool tactical_rewards_available{};
    int stock_seat{-1}, stock_difficulty{-1}, stock_input_type{-1};
    uint64_t elapsed{}, update{}, sampled_qpc{}, available_qpc{}, submitted_qpc{}, accepted_qpc{},
        readback_qpc{}, applied_update{};
    uint32_t tick{}, index{}, phase{};
    int god_p2_keys{-1};
    int round{};
    bool terminal{};
};
// Ordinary versus bridges expose HP at each decision boundary. Positive drops
// accumulate across rounds; heals and round resets do not subtract from them.
inline uint32_t observed_hp_drop(const Frame &before, const Frame &after, int seat) {
    auto hp=[seat](const Frame &f){return std::max(0L,std::lround(f.obs[seat][5]*10000.f));};
    return static_cast<uint32_t>(std::max(0L,hp(before)-hp(after)));
}
struct StartupTiming {
    double queue_seconds{}, prepare_seconds{}, bootstrap_seconds{}, first_frame_seconds{};
};
struct EngineFiles {
    std::filesystem::path original_exe, bootstrap, scratch, archives;
    std::filesystem::path packed_stock;
    bool persistent_worker{};
    std::filesystem::path replay;
    bool replay_fusion{};
};
#ifdef FIGHTLAB_GAME_ONLY
struct WorkerStats {
    uint32_t pid;
    uint64_t read_bytes, write_bytes, cpu_microseconds;
};
#endif
class Engine {
  public:
    Engine(int p1, int p2, uint32_t seed, const std::filesystem::path &probe_actor_directory = {},
           int stock_seat = -1, const std::filesystem::path &bridge = {},
           const std::filesystem::path &session_parent = {}, const EngineFiles *files = nullptr,
           const std::filesystem::path &god_scripts = {}, bool reward_events = false, bool tactical_events = false);
    ~Engine();
    // The current frame stays valid through the next step. A second step reuses its storage.
    const Frame &frame() const;
    const StartupTiming &startup_timing() const noexcept;
    const char *transport() const noexcept;
    const Frame &step(uint16_t p1, uint16_t p2);
#ifdef FIGHTLAB_GAME_ONLY
    const Frame &restart(int p1, int p2, uint32_t seed);
    WorkerStats worker_stats() const;
    void close_worker();
#endif
    // Run work on the submitting thread while the game advances this frame.
    template<class AfterSubmit>
    const Frame &step(uint16_t p1, uint16_t p2, AfterSubmit after_submit) {
        return step_impl(p1, p2, [](void *p) { (*static_cast<AfterSubmit *>(p))(); }, &after_submit);
    }
    std::string journal() const;
    static uint64_t qpc();
    static uint64_t frequency();

  private:
    const Frame &step_impl(uint16_t p1, uint16_t p2, void (*after_submit)(void *), void *context);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace fightlab
