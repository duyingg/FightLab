#pragma once
#include "sdk_hud.hpp"
#include "combat_field.hpp"
#include "../object_list.hpp"
#include "GameObject.hpp"
#include "Camera.hpp"
#include <algorithm>
#include <cmath>
#include <unordered_map>
namespace soku_sure {
class FieldReader {
    using Object = SokuLib::v2::GameObject;
    using BaseObject = SokuLib::v2::GameObjectBase;
    struct Track {
        int handle, id, age, parked, launched, kind;
        float x, y;
    };
    std::unordered_map<const BaseObject *, Track> previous;
    struct Identity { const Object *ptr{}; int handle{}; };
    std::array<Identity, 2> main_phantom{};
    int next_id = 1;
    unsigned last_tick = ~0u;
    soku_list::Frame inventory;
    using Status=soku_list::Status;
    static soku_fighters::FighterState fighter_state(const BaseObject &o) {
        soku_fighters::FighterState result;
        using Source=soku_fighters::Source;
        if(!o.renderInfos.color.a || !o.renderInfos.scale.x || !o.renderInfos.scale.y) {
            result.source=Source::hidden;
            return result;
        }
        result.hitstop=int(o.hitStop>0);
        if(!o.gameData.frameData || !o.frameData) { result.source=Source::no_pose; return result; }
        if(o.frameData!=o.gameData.frameData) { result.source=Source::mismatched_pose; return result; }
        result.source=Source::measured;
        const auto f=o.gameData.frameData->frameFlags;
        using Flag=fightlab::perception::PoseFlag;
        result.pose.set(unsigned(Flag::crouch),f.crouch);
        result.pose.set(unsigned(Flag::airborne),f.airborne);
        result.pose.set(unsigned(Flag::down),f.down);
        result.pose.set(unsigned(Flag::guard_available),f.guardAvailable);
        result.pose.set(unsigned(Flag::guarding),f.guarding);
        result.pose.set(unsigned(Flag::cancellable),f.cancellable);
        result.pose.set(unsigned(Flag::melee_invincible),f.meleeInvincible);
        result.pose.set(unsigned(Flag::throw_invincible),f.grabInvincible);
        result.pose.set(unsigned(Flag::armored),f.superArmor || f.extendedArmor);
        result.pose.set(soku_fighters::guard_point,f.guardPoint);
        result.pose.set(soku_fighters::high_jump_cancel,f.highJumpCancellable);
        return result;
    }
    static Status collect(Entity &e, const BaseObject &o, int role, bool fighter, const Viewport &v) {
        if (o.isGui) return Status::gui;
        if (!o.frameData) return Status::pose_unknown;
        if (!o.renderInfos.color.a || !o.renderInfos.scale.x || !o.renderInfos.scale.y) return Status::hidden;
        const auto *f = o.gameData.frameData;
        if (!f) return Status::pose_unknown;
        e.x = o.position.x;
        e.y = o.position.y;
        e.direction = o.direction;
        e.action = o.frameState.actionId;
        e.sequence = o.frameState.sequenceId;
        e.pose = o.frameState.poseId;
        e.hit_boxes = static_cast<int>(f->attackBoxes.size());
        e.grazable = f->attackFlags.grazable;
        e.unblockable = f->attackFlags.unblockable;
        e.grab = f->attackFlags.grab;
        e.spirit_damage = f->spiritdamage;
        const bool custom = o.customHitBox && (f->damage || f->spiritdamage || e.grazable || e.grab);
        const bool attack = e.hit_boxes > 0 || custom;
        const auto &boxes = o.boxData;
        // Cached boxes sometimes outlive an entire move. Accept the previous pose of
        // the same sequence only when both poses independently have an attack box.
        const bool matching = boxes.frameData == f ||
            (boxes.frameData && boxes.actionId == e.action && boxes.sequenceData == o.gameData.sequenceData &&
             e.hit_boxes > 0 && boxes.frameData->attackBoxes.size() > 0);
        if (attack && matching && boxes.hitBoxCount > 0 && boxes.hitBoxCount <= 5) {
            for (int i = 0; i < boxes.hitBoxCount; ++i) {
                const auto &b = boxes.hitBoxes[i];
                std::array<Point, 4> p{{{b.left, b.top}, {b.right, b.top},
                                         {b.right, b.bottom}, {b.left, b.bottom}}};
                if (const auto *rot = boxes.hitBoxesRotation[i]) {
                    p[1] = {b.left + rot->pt1.x, b.top + rot->pt1.y};
                    p[3] = {b.left + rot->pt2.x, b.top + rot->pt2.y};
                }
                if (!intersects(p, v)) continue;
                auto &region = e.regions[e.runtime_boxes];
                for (size_t j = 0; j < p.size(); ++j) {
                    int x = p[j].x, y = -p[j].y;
                    region[j] = {x, y};
                    if (!e.runtime_boxes && !j) e.bounds = {x, y, x, y};
                    else e.bounds = {std::min(e.bounds[0], x), std::min(e.bounds[1], y),
                                     std::max(e.bounds[2], x), std::max(e.bounds[3], y)};
                }
                ++e.runtime_boxes;
            }
        }
        if (!e.runtime_boxes && !(v.left <= e.x && e.x <= v.right && v.top <= -e.y && -e.y <= v.bottom))
            return Status::outside_view;
        const bool clear = o.collisionType == BaseObject::COLLISION_TYPE_NONE;
        if (fighter) {
            if (!e.runtime_boxes || o.collisionLimit <= 0 || !clear) return Status::other_visual;
            e.kind = static_cast<int>(CombatKind::fighter_attack);
            return Status::measured;
        }
        // Only the main phantom carries positioning information outside its attacks.
        const bool phantom = role == 5 && e.action == 899 && (e.sequence == 0 || e.sequence == 6);
        bool setup = role == 4 && e.action == 815 && e.sequence == 0;
        // Current-sequence startup, based on the static moveset, not on future replay frames.
        if (!attack && !phantom && !setup && o.gameData.sequenceData) {
            const auto &frames = o.gameData.sequenceData->frames;
            for (size_t i = static_cast<size_t>(e.pose) + 1; i < frames.size(); ++i)
                if (frames[i].attackBoxes.size()) { setup = true; break; }
        }
        auto k = combat_kind(attack, e.runtime_boxes, o.collisionLimit, clear, e.grazable, setup, phantom);
        e.kind = static_cast<int>(k);
        return k != CombatKind::omit ? Status::measured : Status::other_visual;
    }

  public:
    const soku_list::Frame &object_list() const { return inventory; }
    void reset() {
        previous.clear();
        main_phantom = {};
        next_id = 1;
        last_tick = ~0u;
    }
    Field read(const SokuLib::BattleManager &battle, PhantomPair &phantoms) {
        const auto tick = battle.frameCount;
        if (tick != last_tick + 1u || tick == 0)
            reset();
        last_tick = tick;
        phantoms = {};
        inventory.header={};
        inventory.entries.clear();
        inventory.header.available=1;
        Field result;
        const auto &cam = SokuLib::camera;
        const bool camera_known = cam.scale > 0 && std::isfinite(cam.scale) &&
                                  std::isfinite(cam.translate.x) && std::isfinite(cam.translate.y);
        inventory.header.camera_known=camera_known;
        Viewport view{};
        if (camera_known) view = {-cam.translate.x, -cam.translate.y,
                                  640 / cam.scale - cam.translate.x, 480 / cam.scale - cam.translate.y};
        std::unordered_map<const BaseObject *, Track> current;
        current.reserve(previous.size());
        result.reserve(previous.size());
        struct Link { size_t index; const BaseObject *primary, *alternate; };
        std::vector<Link> links;
        std::vector<std::pair<size_t,size_t>> accepted;
        const SokuLib::CharacterManager *sides[]{&battle.leftCharacterManager, &battle.rightCharacterManager};
        auto record = [&](const BaseObject *o, int handle, int side, bool fighter,
                          const BaseObject *parent, const BaseObject *alternate) {
            Entity e;
            e.owner = side;
            if (!o) return;
            e.action=o->frameState.actionId; e.sequence=o->frameState.sequenceId; e.pose=o->frameState.poseId;
            e.x=o->position.x; e.y=o->position.y;
            const auto status=!camera_known ? Status::camera_unknown : current.count(o) ? Status::duplicate :
                collect(e,*o,sides[side]->characterIndex,fighter,view);
            if (!fighter) {
                if(status==Status::measured) accepted.emplace_back(inventory.entries.size(),result.size());
                inventory.entries.push_back({handle,status,e});
            }
            if(status!=Status::measured) return;
            auto it = previous.find(o);
            if (it != previous.end() && it->second.handle == handle) {
                const auto &old = it->second;
                e.id = old.id;
                e.age = old.age + 1;
                e.vx = e.x - old.x;
                e.vy = e.y - old.y;
                e.parked = std::hypot(e.vx, e.vy) <= 1 ? old.parked + 1 : 0;
                e.launched = old.launched || (old.parked >= 6 && std::hypot(e.vx, e.vy) >= 3);
                auto armed = [](int k) { return active(static_cast<CombatKind>(k)) ||
                                                      k == static_cast<int>(CombatKind::fighter_attack); };
                e.armed_edge = !armed(old.kind) && armed(e.kind);
            } else {
                e.id = next_id++;
                e.age = 1;
                e.armed_edge = -1;
            }
            current.emplace(o, Track{handle, e.id, e.age, e.parked, e.launched, e.kind, e.x, e.y});
            if (parent || alternate) links.push_back({result.size(), parent, alternate});
            result.push_back(e);
        };
        for (int side = 0; side < 2; ++side) {
            auto &skills=inventory.skills[side];
            skills.role=sides[side]->characterIndex;
            static_assert(offsetof(SokuLib::CharacterManager,skillMap)==0x6c4 && sizeof(SokuLib::Skill)==1);
            static_assert(offsetof(SokuLib::CharacterManager,skillLevels)==0x6a4);
            std::memcpy(skills.learned.data(),sides[side]->skillMap,skills.learned.size());
            std::copy_n(sides[side]->skillLevels,skills.effective.size(),skills.effective.begin());
            inventory.fighters[side]=fighter_state(*reinterpret_cast<const BaseObject *>(sides[side]));
            record(reinterpret_cast<const BaseObject *>(sides[side]), 0, side, true, nullptr, nullptr);
            const bool youmu = sides[side]->characterIndex == 5;
            const Object *continuing = nullptr, *idle = nullptr;
            unsigned idle_count = 0;
            const auto &list = sides[side]->objects.list;
            inventory.header.declared[side]=list.size;
            auto node = list.head ? list.head->next : nullptr;
            for (unsigned i = 0; i < list.size && node && node != list.head; ++i, node = node->next) {
                ++inventory.header.visited[side];
                auto *o = reinterpret_cast<const Object *>(node->val);
                if (!o || o->lifetime <= 0) {
                    Entity e; e.owner=side;
                    inventory.entries.push_back({o ? o->handleId : 0,o ? Status::expired : Status::missing_node,e});
                    continue;
                }
                record(o, o->handleId, side, false, o->parentObject, o->parentB);
                if (!youmu || o->frameState.actionId != 899) continue;
                if (main_phantom[side].ptr == o && main_phantom[side].handle == o->handleId) continuing = o;
                if (o->frameState.sequenceId == 0) { idle = o; ++idle_count; }
            }
            inventory.header.list_known[side]=list.head && node==list.head && inventory.header.visited[side]==list.size;
            // Only the unique idle body seeds a track. Once acquired, keep the
            // original live handle through attack, recovery and off-screen phases.
            const Object *body = continuing ? continuing : (idle_count == 1 ? idle : nullptr);
            if (!body) { main_phantom[side] = {}; continue; }
            main_phantom[side] = {body, body->handleId};
            const float x = body->position.x, y = body->position.y;
            if (!std::isfinite(x) || !std::isfinite(y)) continue;
            const auto item = current.find(body);
            const int id = item == current.end() ? 0 : item->second.id;
            const int in_view = camera_known ? int(view.left <= x && x <= view.right &&
                                                    view.top <= -y && -y <= view.bottom) : -1;
            phantoms[side] = {body->frameState.sequenceId, id, in_view, x, y};
        }
        for (const auto &link : links) {
            auto &e = result[link.index];
            auto parent = current.find(link.primary);
            if (parent == current.end()) parent = current.find(link.alternate);
            if (parent != current.end() && e.id != parent->second.id) e.parent = parent->second.id;
        }
        previous.swap(current);
        for(const auto &indices:accepted) inventory.entries[indices.first].object=result[indices.second];
        return result;
    }
};
} // namespace soku_sure
