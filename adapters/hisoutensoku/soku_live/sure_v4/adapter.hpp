#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>

namespace soku_sure {
using Base = std::array<float, 26>;
enum class CombatKind : int { omit, active_grazable, active_other, inactive_attack, companion, fighter_attack };
inline bool active(CombatKind k) { return k == CombatKind::active_grazable || k == CombatKind::active_other; }
// One tracked combat instance. IDs exist only for temporal and parent joins.
using HitRegion = std::array<std::array<int, 2>, 4>;
struct Entity {
    int id{}, parent{}, owner{}, action{}, sequence{}, pose{}, age{}, direction{};
    int hit_boxes{}, grazable{}, unblockable{}, grab{}, spirit_damage{};
    int parked{}, launched{}, armed_edge{};
    float x{}, y{}, vx{}, vy{};
    // Union of the runtime attack boxes intersecting the viewport, in world coordinates (Y up).
    std::array<int, 4> bounds{};
    int runtime_boxes{}, kind{};
    // One quadrilateral per on-screen engine box, in world coordinates.
    std::array<HitRegion, 5> regions{};
};
static_assert(sizeof(Entity) == 264);
using Field = std::vector<Entity>;
using InputPair = std::array<std::uint16_t, 2>;
struct PlayerHud {
    std::int32_t count = -1, gauge = -1, max_spirit = -1, visible = 0, cost = -1;
    std::array<std::int32_t, 5> hand{-1, -1, -1, -1, -1};
};
struct Hud {
    std::int32_t display = -1, active = -1, meter = -1, concealed = 1;
    std::array<PlayerHud, 2> players{};
};
static_assert(sizeof(Hud) == 96);
struct PhantomPosition {
    int sequence{-1}, entity_id{}, anchor_in_view{-1};
    float x{}, y{};
    bool known() const { return sequence >= 0; }
};
using PhantomPair = std::array<PhantomPosition, 2>;
static_assert(sizeof(PhantomPair) == 40);
struct PhantomSlot {
    bool applicable{};
    PhantomPosition position;
    std::array<float, 2> from_owner{}, to_opponent{};
};
struct GrazeState {
    int pose_graze{-1}, timer_graze{-1}, pose_shot_invul{-1}, timer_shot_invul{-1};
    static int either(int a, int b) { return a == 1 || b == 1 ? 1 : (a == 0 && b == 0 ? 0 : -1); }
    std::array<int, 6> features() const {
        return {pose_graze, timer_graze, either(pose_graze, timer_graze),
                pose_shot_invul, timer_shot_invul, either(pose_shot_invul, timer_shot_invul)};
    }
};
using GrazePair = std::array<GrazeState, 2>;
static_assert(sizeof(GrazePair) == 32);
struct Observation {
    Base base{};
    Field objects;
    bool objects_known{};
    std::array<float, 35> hud{};
    std::array<std::array<int, 5>, 2> cards{}; // Own, opponent. -1 unknown, -2 empty.
    std::array<int, 13> weather_rules{};
    // Type, payable spell cost, sufficient cards, Youmu-specific trigger (per seat).
    std::array<std::array<int, 4>, 2> card_play{};
    GrazePair graze{};
    std::array<int, 2> spell_payment_mask{-1,-1}; // Slot bits, 0 insufficient, -1 unknown/inapplicable.
    std::array<PhantomSlot, 2> youmu_phantom{}; // Own, opponent.
};
Observation encode(const Base &, const Field *, const Hud &, int seat, const PhantomPair *phantoms = nullptr,
                   const GrazePair *graze = nullptr);
int action_index(std::uint16_t mask);
std::uint16_t action_mask(int index);
inline constexpr char schema[] = "soku110a-youmu-v4";
inline constexpr char game_sha[] = "f0db93660ceb8635a1921e0ba4686fcfbd5c492311dee6ef7061b7bada16731e";

struct Snapshot {
    std::array<Observation, 2> seats;
    std::uint32_t sequence{}, tick{};
    std::uint64_t update{}, sampled_qpc{}, available_qpc{}, submitted_qpc{}, accepted_qpc{}, readback_qpc{},
        applied_update{};
    int round{}, stock_seat = -1, stock_difficulty = -1;
    std::array<int, 2> score{};
    bool terminal{};
    InputPair applied{};
    std::array<std::uint32_t, 2> hp_lost{}, grazes{}, blocks{}, hits{};
};
enum class FaultKind { startup, startup_timeout, step, step_timeout };
struct GameFault : std::runtime_error {
    FaultKind kind;
    GameFault(FaultKind k, const char *reason) : std::runtime_error(reason), kind(k) {}
};
class Match {
  public:
    Match(int p1, int p2, std::uint32_t seed, bool lunatic_p2, const std::filesystem::path &bridge);
    ~Match();
    const Snapshot &frame() const;
    const Snapshot &advance(std::uint32_t request_sequence, InputPair actions);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace soku_sure
