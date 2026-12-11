#pragma once
#include "projectile_features.hpp"
#include "Camera.hpp"
#include "GameObject.hpp"

namespace fightlab_projectiles {
inline FighterPose pose(const SokuLib::CharacterManager &fighter) {
    const auto &body = fighter.objectBase;
    return {body.position.x, body.position.y, unsigned(body.action), body.frameCount};
}

template<class Visit>
void visit_visible(const SokuLib::CharacterManager &source, Visit visit) {
    // The fighter owns these objects. Scene/particle effect lists are separate.
    const auto &list = source.objects.list;
    if (!list.head) return;
    auto node = list.head->next;
    for (unsigned i = 0; i < list.size && node && node != list.head; ++i, node = node->next) {
        const auto *o = reinterpret_cast<const SokuLib::v2::GameObject *>(node->val);
        if (!o || o->lifetime <= 0 || o->isGui || !o->frameData || !o->renderInfos.color.a ||
            o->renderInfos.scale.x == 0.f || o->renderInfos.scale.y == 0.f) continue;
        const auto &camera = SokuLib::camera;
        if (visible_anchor(o->position.x, o->position.y, camera.translate.x, camera.translate.y, camera.scale))
            visit(*o);
    }
}

inline const Features &observe(Tracker &tracker, uint32_t tick, const SokuLib::CharacterManager &self,
                               const SokuLib::CharacterManager &source) {
    return tracker.sample(tick, pose(self), pose(source), [&](auto emit) {
        visit_visible(source, [&](const SokuLib::v2::GameObject &o) {
            emit(reinterpret_cast<uintptr_t>(&o), o.handleId, o.frameState.actionId, o.position.x, o.position.y);
        });
    });
}

inline const DenseFeatures &observe_dense(Tracker &tracker, uint32_t tick, const SokuLib::CharacterManager &self,
                                         const SokuLib::CharacterManager &source) {
    observe(tracker, tick, self, source);
    return tracker.dense_features();
}

// The bridge calls this after the stock battle update. Collision readback never enters either actor's features.
inline void observe_contacts(ContactTracker &tracker, uint32_t tick, const SokuLib::CharacterManager &source) {
    tracker.sample(tick, [&](auto emit) {
        using Object = SokuLib::v2::GameObject;
        visit_visible(source, [&](const Object &o) {
            Contact contact = Contact::none;
            switch (o.collisionType) {
            case Object::COLLISION_TYPE_GRAZED: contact = Contact::grazed; break;
            case Object::COLLISION_TYPE_BLOCKED: contact = Contact::blocked; break;
            case Object::COLLISION_TYPE_HIT: contact = Contact::hit; break;
            default: break;
            }
            emit(reinterpret_cast<uintptr_t>(&o), o.handleId, contact, o.grazeCounter);
        });
    });
}
}
