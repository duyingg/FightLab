#pragma once
#include <cstdint>

namespace fightlab {
inline constexpr char stock_trace_magic[] = "FLTRACE3";

#pragma pack(push, 1)
struct StockTraceRecord {
    uint32_t index, round, tick;
    uint64_t observed_update, applied_update, following_update, observed, available, decision, submit, accept,
        readback;
    float obs[2][26];
    uint16_t keys[2], applied[2], score[2];
};
#pragma pack(pop)
static_assert(sizeof(StockTraceRecord) == 304);
} // namespace fightlab
