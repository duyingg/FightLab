#pragma once
#if defined(FIGHTLAB_EXTERNAL_SURE) || defined(FIGHTLAB_EXTERNAL_SURE_HEADERS)
#include <adapter.hpp>
#else
#include "sure_v4/adapter.hpp"
#endif
#include <array>
#include <cstdint>
#include <limits>
#include "fighter_states.hpp"
#include "skill_slots.hpp"

namespace soku_list {
enum class Status : std::uint32_t { measured, missing_node, expired, duplicate, camera_unknown,
    gui, hidden, pose_unknown, outside_view, other_visual };
struct Entry {
    std::int32_t handle{};
    Status status{};
    soku_sure::Entity object{};
};
static_assert(sizeof(Entry)==272);
struct Header {
    std::uint32_t available{}, camera_known{};
    std::array<std::uint32_t,2> declared{}, visited{}, list_known{};
};
static_assert(sizeof(Header)==32);
struct Frame {
    Header header{};
    std::vector<Entry> entries; // Native owner order. One row per visited list node.
    soku_fighters::Pair fighters{}; // Independent same-tick observations, physical P1/P2.
    soku_skills::Pair skills{};
    bool enumeration_known() const {
        return header.available && header.list_known[0] && header.list_known[1] && header.visited==header.declared;
    }
    bool complete() const {
        if(!enumeration_known() || !header.camera_known) return false;
        for(const auto &e:entries)
            if(e.status==Status::missing_node || e.status==Status::pose_unknown || e.status==Status::camera_unknown)
                return false;
        return true;
    }
};
inline bool valid(const Frame &f) {
    if(f.header.available>1 || f.header.camera_known>1 ||
       std::uint64_t(f.header.visited[0])+f.header.visited[1]!=f.entries.size()) return false;
    std::array<std::uint32_t,2> counts{};
    for(const auto &r:f.entries) {
        if(r.object.owner<0 || r.object.owner>1 || unsigned(r.status)>unsigned(Status::other_visual)) return false;
        ++counts[r.object.owner];
    }
    return counts==f.header.visited && (f.header.available || f.entries.empty());
}
}
