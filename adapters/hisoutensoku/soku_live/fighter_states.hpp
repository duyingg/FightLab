#pragma once
#include "../../../framework/perception/fighter_state.hpp"
#include <istream>
#include <ostream>
#include <stdexcept>

namespace soku_fighters {
namespace common=fightlab::perception;
constexpr unsigned guard_point=unsigned(common::PoseFlag::common_count), high_jump_cancel=guard_point+1;
constexpr unsigned pose_count=high_jump_cancel+1;
enum class Source : std::uint32_t { unavailable, hidden, no_pose, mismatched_pose, measured };
struct FighterState {
    Source source{};
    common::Pose pose;
    std::int32_t hitstop=-1; // Current visible freeze, or unknown.
};
using Pair=std::array<FighterState,2>;
static_assert(sizeof(Pair)==32);
inline bool acquired(const Pair &p) { return p[0].source!=Source::unavailable && p[1].source!=Source::unavailable; }
inline Pair perspective(const Pair &p,unsigned seat) { return {p[seat],p[1-seat]}; }
inline void write(std::ostream &out,const Pair &p) {
    if(!out.write(reinterpret_cast<const char*>(p.data()),sizeof(p))) throw std::runtime_error("Cannot write fighter states");
}
inline Pair read(std::istream &in) {
    Pair p;
    if(!in.read(reinterpret_cast<char*>(p.data()),sizeof(p))) throw std::runtime_error("Truncated fighter states");
    for(const auto &s:p) if(unsigned(s.source)>unsigned(Source::measured) || (s.pose.known>>pose_count) || (s.pose.values&~s.pose.known) || s.hitstop < -1 || s.hitstop>1)
        throw std::runtime_error("Invalid fighter state flags");
    return p;
}
// Named shared reaction actions in the 1.10a action table. These report the
// current animation category, independent of remaining time or legal follow-ups.
inline bool hit_reaction(int a) {
    return (a>=50 && a<=53) || (a>=56 && a<=58) || (a>=62 && a<=64) ||
           (a>=70 && a<=78) || a==88 || a==89;
}
constexpr unsigned per_fighter=pose_count+6, width=2*per_fighter;
inline void encode(float *out,const Pair &states,const float *base,const float *previous) {
    for(unsigned i=0;i<2;++i,out+=per_fighter) {
        const auto &s=states[i];
        const auto *b=base+i*common::fighter_width;
        for(unsigned k=0;k<pose_count;++k) out[k]=s.pose.read(k);
        out[pose_count]=float(s.hitstop);
        const int action=int(std::lround(b[common::move_id]*1000));
        out[pose_count+1]=float(hit_reaction(action));
        out[pose_count+2]=float(action>=150 && action<=166);
        common::vital_changes(out+pose_count+3,b,previous ? previous+i*common::fighter_width : nullptr);
        // Original stock fighter anchor bounds, in the base observation's units.
        out[pose_count+5]=common::rear_room(b[common::position_x],b[common::facing],40.f/1280,1240.f/1280);
    }
}
}
