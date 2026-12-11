#pragma once
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include "../../../../framework/perception/digital_controller.hpp"

namespace soku_sure_stock {
using Controller = fightlab::perception::DigitalController<6>;
inline const auto &legal_masks() { return Controller::legal_masks(); }
} // namespace soku_sure_stock
