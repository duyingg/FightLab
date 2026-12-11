#pragma once
#include "battle_observation.hpp"
#include "../native/engine.hpp"

namespace fightlab::hisoutensoku {
inline strategy::BattleFrame packaged_observation(const Frame& frame, strategy::BattleSeat seat,
        const std::string& match_id,const std::string& protocol,
        strategy::BattleEvidenceOrigin origin=strategy::BattleEvidenceOrigin::live,bool structured=false){
    const auto side=static_cast<unsigned>(seat);
    if(side>1 || frame.round<0)throw std::invalid_argument("Invalid packaged observer or round");
    std::optional<strategy::MoveId> applied;
    std::optional<std::uint64_t> applied_at;
    if(frame.index && (frame.applied_update || frame.elapsed==1)){
        applied=frame.applied[side];
        applied_at=frame.applied_update?frame.applied_update:frame.update;
    }
    const bool measured=frame.fusion_features_available && frame.fusion_measured;
    return make_public_observation(frame.obs[side],measured?&frame.fusion_features[side]:nullptr,
        measured?&frame.object_list:nullptr,{match_id,protocol,seat,std::uint64_t(frame.round),frame.update,origin,frame.tick},
        applied,applied_at,frame.terminal,!frame.terminal,false,structured);
}
} // namespace fightlab::hisoutensoku
