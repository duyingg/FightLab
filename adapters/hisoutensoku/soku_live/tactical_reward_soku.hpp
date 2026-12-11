#pragma once

#include "../native/tactical_reward.hpp"
#include "battle_reward_capture.hpp"
#include "fusion_soku.hpp"
#include "projectile_soku.hpp"

namespace fightlab::tactical_reward {

class NativeCapture {
    std::array<DefenseWindow,2> defense;
    std::array<Followups,2> followups;
    std::array<fightlab_projectiles::ContactTracker,2> contacts;
    std::array<int,2> hp{};
    std::array<unsigned,2> actions{}, timed_actions{};
    std::array<bool,2> recovery{}, timed_recovery{};
    uint32_t timed_frame{};
    br::Snapshot before{};

public:
    void reset() { *this={}; }
    void begin_round() {
        for (auto &tracker:contacts) tracker.reset_round();
        timed_recovery={};
    }
    void finish_round() {
        for (auto &window:defense) window.end_round();
        for (auto &window:followups) window.end_round();
    }
    void remember(const SokuLib::BattleManager &battle, const fightlab_fusion::Features &features) {
        const auto in_recovery=[&](unsigned body) {
            constexpr auto field=fightlab_combat::recovery-fightlab_combat::timing_valid;
            return features[body+fightlab_fusion::phase]>.5f && features[body+fightlab_fusion::phase+field]>.5f;
        };
        timed_actions={unsigned(battle.leftCharacterManager.objectBase.action),
                       unsigned(battle.rightCharacterManager.objectBase.action)};
        timed_recovery={in_recovery(fightlab_fusion::opponent_body),in_recovery(fightlab_fusion::own_body)};
        timed_frame=battle.frameCount;
    }
    void begin_update(const SokuLib::BattleManager &battle, const br::Snapshot &counts) {
        const auto &left=battle.leftCharacterManager.objectBase;
        const auto &right=battle.rightCharacterManager.objectBase;
        hp={int(left.hp),int(right.hp)};
        actions={unsigned(left.action),unsigned(right.action)};
        for (int side=0;side<2;++side)
            recovery[side]=battle.frameCount==timed_frame && actions[side]==timed_actions[side] && timed_recovery[side];
        before=counts;
    }
    void finish_update(const SokuLib::BattleManager &battle, const br::Snapshot &after) {
        namespace capture = br::capture;
        const SokuLib::CharacterManager *players[]={&battle.leftCharacterManager,&battle.rightCharacterManager};
        std::array<bool,2> grazed{}, blocked{}, landed{};
        for (int side=0;side<2;++side) {
            auto &tracker=contacts[side];
            const auto previous=tracker.totals();
            fightlab_projectiles::observe_contacts(tracker,battle.frameCount,*players[side]);
            grazed[1-side]=tracker.totals().grazes>previous.grazes;
            blocked[side]=tracker.totals().blocks>previous.blocks;
            const auto &target=players[1-side]->objectBase;
            landed[side]=after.seats[side].dealt_damage>before.seats[side].dealt_damage &&
                         target.hp<hp[1-side] && capture::hit_reaction(target.action) &&
                         !guard_broken(unsigned(target.action));
        }
        const float distance=std::abs(players[0]->objectBase.position.x-players[1]->objectBase.position.x);
        for (int side=0;side<2;++side) {
            const auto &body=players[side]->objectBase;
            const bool crushed=!guard_broken(actions[side]) && guard_broken(unsigned(body.action));
            const bool mobile=capture::actionable(body.action);
            const bool damaged=body.hp<hp[side];
            defense[side].observe(grazed[side],damaged,crushed,mobile,landed[1-side],landed[side]);
            followups[side].observe(actions[side],unsigned(body.action),damaged,crushed,mobile,landed[1-side],
                                    landed[side],recovery[side],blocked[side],distance);
        }
    }
    Snapshot snapshot(const br::Snapshot &stock) const {
        return {stock.update,make_ledger(stock,defense,followups)};
    }
};
} // namespace fightlab::tactical_reward
