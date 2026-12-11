#pragma once
#include "stock_trace.hpp"
#include <array>
#include <filesystem>
#include <string>

namespace fightlab::independent {
struct GoldenTrace {
    std::array<uint32_t, 2> roles{};
    uint32_t seed{}, steps{};
    std::string report_sha256, trace_sha256, bytes;

    StockTraceRecord record(uint32_t step) const;
};

GoldenTrace load_golden(const std::filesystem::path &report, uint32_t max_steps);
} // namespace fightlab::independent
