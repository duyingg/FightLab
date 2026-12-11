#pragma once
#include "../../../framework/strategy/input_delay.hpp"

namespace fightlab::hisoutensoku {
inline constexpr strategy::InputDelay ai_input_delay{
    std::chrono::milliseconds(200), std::chrono::milliseconds(0), 60};
// Frame policies were built from the physical input used at the next game
// poll. The execution-aware planner models its own delay separately.
inline constexpr strategy::InputDelay frame_policy_input_delay{};
inline constexpr char frame_policy_input_contract[] = "soku-frame-policy-input-v2";
}
