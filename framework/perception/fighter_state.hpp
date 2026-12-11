#pragma once
#include "fighter.hpp"
#include <cmath>

namespace fightlab::perception {
// Independent evidence masks let an adapter replace individual same-frame facts.
enum class PoseFlag : unsigned { crouch, airborne, down, guard_available, guarding, cancellable,
    melee_invincible, throw_invincible, armored, common_count };
struct Pose {
    std::uint32_t known{}, values{};
    void set(unsigned bit,bool value) {
        const auto mask=1u<<bit;
        known|=mask;
        values=(values&~mask)|(value ? mask : 0u);
    }
    Pose with_adapter(Pose other) const {
        return {known|other.known,(values&~other.known)|(other.values&other.known)};
    }
    float read(unsigned bit) const {
        const auto mask=1u<<bit;
        return known&mask ? float(bool(values&mask)) : -1.f;
    }
};
// Signed changes since the previous decision in this round. Spacing carries
// the common history-availability bit for changes in health and resources.
inline void vital_changes(float *out,const float *now,const float *previous) {
    out[0]=previous ? now[health]-previous[health] : 0.f;
    out[1]=previous ? now[resource]-previous[resource] : 0.f;
}
inline float rear_room(float x,float facing,float left,float right) {
    if(right<=left || (facing!=1 && facing!=-1)) return -1.f;
    return std::clamp((facing==1 ? x-left : right-x)/(right-left),0.f,1.f);
}
}
