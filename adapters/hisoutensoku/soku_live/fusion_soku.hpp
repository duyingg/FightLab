#pragma once

#include "fusion_features.hpp"
#include "combat_soku.hpp"
#include "sure_v4/adapter_encode.hpp"
#include "sure_v4/sdk_field.hpp"

namespace fightlab_fusion {
inline BodyEvidence native_body(const SokuLib::CharacterManager &fighter) {
    const auto &body=reinterpret_cast<const SokuLib::v2::GameObjectBase &>(fighter.objectBase);
    BodyEvidence result;
    result.sequence_id=body.frameState.sequenceId;
    fightlab_combat::Features timing{};
    fightlab_combat::observe_timing(timing,body);
    std::copy_n(timing.begin()+fightlab_combat::timing_valid,result.timing.size(),result.timing.begin());
    const auto &boxes=body.boxData;
    // Require current-frame runtime hurt geometry. A cached transform from an earlier PAT pose
    // cannot supply observed geometry for the join, even when it belongs to the same action.
    if (!body.frameData || !body.gameData.frameData || body.frameData!=body.gameData.frameData ||
        boxes.frameData!=body.gameData.frameData || boxes.actionId!=body.frameState.actionId ||
        !body.gameData.sequenceData || boxes.sequenceData!=body.gameData.sequenceData ||
        boxes.hurtBoxCount<0 || boxes.hurtBoxCount>5) return result;
    result.hurt_boxes=boxes.hurtBoxCount;
    for (int i=0;i<result.hurt_boxes;++i) {
        const auto &b=boxes.hurtBoxes[i];
        auto &q=result.hurts[i];
        q={{{b.left,-b.top},{b.right,-b.top},{b.right,-b.bottom},{b.left,-b.bottom}}};
        if (const auto *rot=boxes.hurtBoxesRotation[i]) {
            q[1]={b.left+rot->pt1.x,-(b.top+rot->pt1.y)};
            q[3]={b.left+rot->pt2.x,-(b.top+rot->pt2.y)};
        }
    }
    return result;
}

class Tracker {
public:
    enum class Seats { both, player_two };
    explicit Tracker(Seats seats=Seats::both, bool variable_objects=false)
        : seats(seats), variable_objects(variable_objects) {}
private:
    const Seats seats;
    bool variable_objects;
    soku_sure::FieldReader field;
    const SokuLib::BattleManager *last_battle{};
    unsigned last_tick{};
    int last_round=-1;
    Wire features{};
    std::array<soku_sure::Observation,2> observations{};
    std::array<ObjectRows,2> rows;
public:
    void reset() {
        field.reset(); last_battle=nullptr; last_round=-1;
        features={}; observations={};
        for (auto &seat_rows:rows) seat_rows.clear();
    }
    void set_variable_objects(bool enabled) {
        if (variable_objects==enabled) return;
        variable_objects=enabled;
        reset();
    }
    const auto &raw_observations() const { return observations; }
    const auto &object_list() const { return field.object_list(); }
    const ObjectRows &object_rows(unsigned seat) const { return rows[seat]; }
    const auto &object_rows() const { return rows; }

    const Wire &sample(const SokuLib::BattleManager &battle, const std::array<soku_sure::Base,2> &bases) {
        if (last_battle!=&battle || last_round!=battle.currentRound) field.reset();
        else if (last_tick==battle.frameCount) return features;
        last_battle=&battle; last_round=battle.currentRound; last_tick=battle.frameCount;
        soku_sure::PhantomPair phantoms;
        const auto objects=field.read(battle,phantoms);
        const auto &camera=SokuLib::camera;
        const bool visible_field=camera.scale>0 && std::isfinite(camera.scale) &&
            std::isfinite(camera.translate.x) && std::isfinite(camera.translate.y);
        const auto hud=soku_sure::sample_hud(battle);
        const auto graze=soku_sure::sample_graze(battle);
        Bodies bodies{native_body(battle.leftCharacterManager),native_body(battle.rightCharacterManager)};
        for (int seat=0;seat<2;++seat) {
            if (seat) std::swap(bodies[0],bodies[1]);
            else if (seats==Seats::player_two) continue;
            observations[seat]=soku_sure::encode(bases[seat],visible_field && field.object_list().enumeration_known() ? &objects : nullptr,
                                                  hud,seat,&phantoms,&graze);
            features[seat]=project(observations[seat],bodies,variable_objects ? &rows[seat] : nullptr);
        }
        return features;
    }
};
} // namespace fightlab_fusion
