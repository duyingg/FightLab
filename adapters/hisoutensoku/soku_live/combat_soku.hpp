#pragma once

#include "combat_features.hpp"
#include "projectile_soku.hpp"

namespace fightlab_combat {
inline void observe_timing(Features &out, const SokuLib::v2::GameObjectBase &body) {
    const auto *sequence = body.gameData.sequenceData;
    const auto &state = body.frameState;
    if (!sequence || sequence->isLoop || body.customHitBox || !state.sequenceSize ||
        state.poseId >= state.sequenceSize) return;
    const auto &frames = sequence->frames;
    if (!frames.m_first || frames.size() != state.sequenceSize) return;
    const auto &current = frames.m_first[state.poseId];
    if (body.frameData != &current || state.poseDuration != current.duration) return;
    write_timing(out, state.sequenceSize, state.poseId, state.poseFrame, state.currentFrame,
        [&](unsigned i) {
            const auto &frame = frames.m_first[i];
            return Pose{frame.duration, !frame.attackBoxes.empty()};
        });
}

inline Bounds native_bounds(const SokuLib::Box &box, const SokuLib::RotationBox *rotation) {
    if (rotation)
        return rotated_bounds(float(box.left), float(box.top), float(rotation->pt1.x),
                              float(rotation->pt1.y), float(rotation->pt2.x), float(rotation->pt2.y));
    return {float(std::min(box.left, box.right)), float(std::min(box.top, box.bottom)),
            float(std::max(box.left, box.right)), float(std::max(box.top, box.bottom))};
}

inline void observe_boxes(Features &out, const SokuLib::ObjectManager &body) {
    const unsigned attacks = std::min<unsigned>(box_slots, body.hitBoxCount);
    const unsigned hurts = std::min<unsigned>(box_slots, body.hurtBoxCount);
    out[attack_count] = float(attacks) / box_slots;
    out[hurt_count] = float(hurts) / box_slots;
    out[attack_present] = float(attacks != 0);
    for (unsigned i = 0; i < attacks; ++i)
        write_box(out, attack_boxes + i * box_stride, native_bounds(body.hitBoxes[i], body.hitBoxesRotation[i]),
                  body.position.x, body.position.y);
    for (unsigned i = 0; i < hurts; ++i)
        write_box(out, hurt_boxes + i * box_stride, native_bounds(body.hurtBoxes[i], body.hurtBoxesRotation[i]),
                  body.position.x, body.position.y);
}

inline Features observe(Tracker &tracker, uint32_t tick, const SokuLib::CharacterManager &self,
                        const SokuLib::CharacterManager &other) {
    Features out{};
    copy_projectiles(out, fightlab_projectiles::observe_dense(tracker, tick, self, other));
    // CharacterManager is the legacy SDK view of the same native player. v2
    // exposes the typed CharacterSequenceData and the current animation cursor.
    const auto &body = reinterpret_cast<const SokuLib::v2::GameObjectBase &>(self.objectBase);
    observe_timing(out, body);
    observe_boxes(out, self.objectBase);
    return out;
}
}
