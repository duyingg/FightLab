#pragma once
#include <algorithm>
#include <cstdint>
#include <iterator>
namespace fightlab::weather {
struct Change { uint32_t tick; int id; };
struct Schedule { uint32_t start, count, length; };
#include "stock_weather_schedule.inc"
// Each sample contains the active-weather transitions from one complete recorded match.
// Repeating the schedule after its last frame makes long training rounds deterministic.
inline int at(uint32_t seed,uint64_t matchTick) {
    const auto &s=schedules[seed%std::size(schedules)];
    const auto tick=uint32_t(matchTick%s.length);
    const auto *first=changes+s.start;
    const auto *next=std::upper_bound(first,first+s.count,tick,
        [](uint32_t t,const Change &change){return t<change.tick;});
    return next==first ? 21 : (next-1)->id;
}
}
