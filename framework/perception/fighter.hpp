#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace fightlab::perception {
// Per-seat common slots, in the game's declared model units. Both providers
// must describe the same tick, seat and coordinate system before merging.
enum Slot : unsigned { identity, position_x, position_y, move_id, move_frame, health, resource, facing, fighter_width };
struct Fighter {
    float character, x, y, action, action_frame, health, resource, facing;
};
struct Position { float x, y; };
struct Move { float id, frame; };
struct FighterPatch {
    std::optional<float> character, health, resource, facing;
    std::optional<Position> position;
    std::optional<Move> move;
};
inline Fighter merge(Fighter base, const FighterPatch &patch) {
    base.character=patch.character.value_or(base.character);
    base.health=patch.health.value_or(base.health);
    base.resource=patch.resource.value_or(base.resource);
    base.facing=patch.facing.value_or(base.facing);
    if (patch.position) { base.x=patch.position->x; base.y=patch.position->y; }
    if (patch.move) { base.action=patch.move->id; base.action_frame=patch.move->frame; }
    return base;
}
inline std::array<float,fighter_width> pack(const Fighter &f) {
    return {f.character,f.x,f.y,f.action,f.action_frame,f.health,f.resource,f.facing};
}

template<unsigned Buttons>
inline auto seat_view(const Fighter &own, const Fighter &other, std::uint32_t held) {
    static_assert(Buttons<=32);
    std::array<float,2*fighter_width+Buttons> result{};
    const auto first=pack(own), second=pack(other);
    std::copy(first.begin(),first.end(),result.begin());
    std::copy(second.begin(),second.end(),result.begin()+fighter_width);
    for (unsigned bit=0;bit<Buttons;++bit) result[2*fighter_width+bit]=float((held>>bit)&1u);
    return result;
}

// Nominal phase & frame evidence, plus independent, world-space attack/hurt
// sets. -1 means unavailable; a measured count of zero clears an older set.
// A game selects its coordinate type and maximum regions when binding slots.
template<class Quad, unsigned MaxRegions>
struct BodySlots {
    std::array<float,11> timing{}; // valid, startup, active, recovery, gap, elapsed and durations
    int sequence_id=-1;
    int attack_boxes=-1, hurt_boxes=-1;
    std::array<Quad,MaxRegions> attacks{}, hurts{};
};

// Both views must come from this tick and obey the same visibility rules.
// Resolve the whole set at once: appending two measurements of a punch
// would duplicate its hitboxes. Zero is a measured empty set.
template<class Quad, std::size_t N>
struct RegionView {
    int count;
    const std::array<Quad,N> &regions;
    bool known() const { return count>=0 && count<=int(N); }
    RegionView with_adapter(RegionView adapter) const {
        return adapter.known() ? adapter : *this;
    }
};
} // namespace fightlab::perception
