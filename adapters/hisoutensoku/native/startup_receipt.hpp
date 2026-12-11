#pragma once
#include "engine.hpp"
#include <nlohmann/json.hpp>

namespace fightlab {
inline void to_json(nlohmann::json &receipt, const StartupTiming &timing) {
    receipt = {{"queue_seconds", timing.queue_seconds}, {"prepare_seconds", timing.prepare_seconds},
               {"bootstrap_seconds", timing.bootstrap_seconds}, {"first_frame_seconds", timing.first_frame_seconds}};
}
}
