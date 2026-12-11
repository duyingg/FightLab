#pragma once
#include <array>
#include <cstdint>
#include <optional>

namespace fightlab::perception {
// Four directional bits followed by independent buttons. Direction is the
// fast-varying axis of the joint action table. Opposite directions are excluded.
template<unsigned Buttons>
struct DigitalController {
    static_assert(Buttons <= 12);
    static constexpr int directions = 9, chords = 1 << Buttons;
    static constexpr bool legal_direction(unsigned mask) {
        return (mask & 3) != 3 && (mask & 12) != 12;
    }
    static constexpr bool legal(unsigned mask) {
        return mask < 16u*chords && legal_direction(mask);
    }
    static constexpr int action_index(unsigned mask) {
        if (!legal(mask)) return -1;
        return int((mask >> 4)*directions + ((mask >> 2) & 3u)*3 + (mask & 3u));
    }
private:
    static constexpr std::uint16_t mask_at(unsigned index) {
        const unsigned dir = index % directions;
        return std::uint16_t(((index / directions) << 4) | ((dir / 3) << 2) | (dir % 3));
    }
    // For each ternary axis exchange neutral with the held direction. The
    // opposite direction retains its code. Applying this map twice is identity.
    static constexpr unsigned toggle_axis(unsigned held, unsigned value) {
        // Devices can report both directions before the game arbitrates them.
        // Without that evidence encode the next legal direction on this axis absolutely.
        if (held == 3) return value;
        if (value == held) return 0;
        return value == 0 ? held : value;
    }
    static constexpr unsigned toggle(unsigned held, unsigned value) {
        const unsigned first = toggle_axis(held & 3u, value & 3u);
        const unsigned second = toggle_axis((held >> 2) & 3u, (value >> 2) & 3u);
        return ((held ^ value) & ~15u) | (second << 2) | first;
    }
public:
    // Both arguments are physical inputs. Only the already observed held
    // input is required to decode the next action. Label zero holds every
    // unambiguous axis and button and chooses neutral on conflicting axes.
    static constexpr int transition_index(unsigned held, unsigned next) {
        if (held >= 16u*chords || !legal(next)) return -1;
        return action_index(toggle(held,next));
    }
    static constexpr std::optional<std::uint16_t> apply_transition(unsigned held, int label) {
        if (held >= 16u*chords || label < 0 || label >= directions*chords) return std::nullopt;
        return std::uint16_t(toggle(held,mask_at(unsigned(label))));
    }
    static const auto &legal_masks() {
        static constexpr auto masks = [] {
            std::array<std::uint16_t, directions * chords> result{};
            for (unsigned index = 0; index < result.size(); ++index)
                result[index] = mask_at(index);
            return result;
        }();
        return masks;
    }
};
} // namespace fightlab::perception
