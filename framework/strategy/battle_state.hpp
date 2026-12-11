#pragma once

#include "move.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace fightlab::strategy {
class BattlePublicView;
enum class BattleSeat : unsigned { first, second };
enum class BattleEvidenceOrigin { live, replay, predicted, hypothetical, recorded };
inline bool factual_battle_origin(BattleEvidenceOrigin source){
    return source==BattleEvidenceOrigin::live || source==BattleEvidenceOrigin::replay || source==BattleEvidenceOrigin::recorded;
}
enum class BattleField : std::uint16_t { character=1, action=2, phase=4, action_frame=8,
                                        position=16, hp=32, resource=64, facing=128 };
inline constexpr std::uint16_t battle_base_known=255;
inline bool battle_knows(std::uint16_t mask,BattleField field){return (mask&static_cast<std::uint16_t>(field))!=0;}

struct BattleFighter {
    MoveId character{}, action{}, phase{};
    std::uint32_t action_frame{};
    double x{}, y{}, hp{}, resource{};
    int facing{};
    std::uint16_t known=battle_base_known;
};
inline BattleFighter disclose_battle_fighter(BattleFighter f,std::uint16_t mask){
    if(mask&~battle_base_known)throw std::invalid_argument("invalid fighter disclosure mask");
    f.known&=mask;
    if(!battle_knows(f.known,BattleField::character))f.character=0;
    if(!battle_knows(f.known,BattleField::action))f.action=0;
    if(!battle_knows(f.known,BattleField::phase))f.phase=0;
    if(!battle_knows(f.known,BattleField::action_frame))f.action_frame=0;
    if(!battle_knows(f.known,BattleField::position))f.x=f.y=0.;
    if(!battle_knows(f.known,BattleField::hp))f.hp=0.;
    if(!battle_knows(f.known,BattleField::resource))f.resource=0.;
    if(!battle_knows(f.known,BattleField::facing))f.facing=0;
    return f;
}
struct BattleFrame {
    std::uint64_t tick{}, round{};
    BattleFighter self, foe;
    MoveId applied{};  // Own physical input read back after the preceding update.
    bool acknowledged{}, terminal{}, active=true;
    std::shared_ptr<const BattlePublicView> public_view; // Optional stamped, observer-specific rich evidence.
    std::optional<std::uint64_t> applied_at; // Actual update of this physical readback when the transport measures it.
};
struct BattlePercept {
    std::uint64_t coarse{}, detail{};
    double distance{}, closing{}, height{}, self_hp{}, foe_hp{}, self_resource{}, foe_resource{};
    MoveId self_phase{}, foe_phase{};
    bool motion_known{}, self_air{}, foe_air{}, self_corner{}, foe_corner{};
    MoveId self_character{}, foe_character{}, self_action{}, foe_action{};
    std::optional<std::array<double,4>> positions; // Self x/y, foe x/y; old observations may have no coordinates.
    std::optional<std::uint64_t> temporal_key;
    std::uint16_t self_known=battle_base_known,foe_known=battle_base_known;
    std::optional<std::uint32_t> self_action_frame,foe_action_frame;
};
// Exact observed state for cache reuse and immutable record comparisons. Retrieval keys are deliberately coarser.
inline auto battle_percept_fields(const BattlePercept& p){
    return std::tie(p.coarse,p.detail,p.distance,p.closing,p.height,p.self_hp,p.foe_hp,p.self_resource,p.foe_resource,
                    p.self_phase,p.foe_phase,p.motion_known,p.self_air,p.foe_air,p.self_corner,p.foe_corner,
                    p.self_character,p.foe_character,p.self_action,p.foe_action,p.positions,p.temporal_key,p.self_known,p.foe_known,
                    p.self_action_frame,p.foe_action_frame);
}
struct BattleOnset {
    bool observed{};
    std::optional<MoveId> action; // No onset during the observed horizon is distinct from action zero.
    unsigned offset{};
};
enum class ActionContact { unknown, hit, blocked, whiff };
struct BattleExperience {
    std::uint64_t round{}, tick{};
    BattlePercept before, after;
    MoveId command{}, reply{};
    double utility{};  // Net health exchange over this executed window, in [-1,1].
    bool terminal{}, sequence_start{};
    BattleOnset onset;
    std::vector<MoveId> applied_inputs;
    ActionContact contact=ActionContact::unknown;
    std::optional<bool> cancel_before, cancel_after;
    bool escaped{};
    BattleEvidenceOrigin origin=BattleEvidenceOrigin::recorded; // Factual source; acquisition mode may be absent in older records.
    std::optional<unsigned> startup_updates,active_updates,recovery_updates;
    std::optional<BattleSeat> seat; // Absent for historical single-perspective records.
};
struct BattleMatch {
    std::string id, opponent_id;
    std::vector<BattleExperience> rows;
    std::optional<BattleSeat> controlled_seat;
    std::string self_player_id;
    unsigned lane(const BattleExperience& row) const {return row.seat==controlled_seat?0u:1u;}
    const std::string& opponent(unsigned lane) const {return lane?self_player_id:opponent_id;}
    unsigned matching_lanes(const std::string& name) const {
        if(name.empty())return 0;
        return unsigned(opponent_id==name) | (unsigned(controlled_seat && self_player_id==name)<<1);
    }
    std::string source_opponent(unsigned lanes) const {
        if(lanes==1 || opponent_id==self_player_id)return opponent_id;
        return lanes==2?self_player_id:std::string{};
    }
    bool valid_seats() const {
        if((controlled_seat && static_cast<unsigned>(*controlled_seat)>1) || (!controlled_seat && !self_player_id.empty()))return false;
        std::array<const BattleExperience*,2> previous{};
        for(const auto& row:rows){
            if(row.seat.has_value()!=controlled_seat.has_value())return false;
            if(!row.seat)continue;
            const auto side=static_cast<unsigned>(*row.seat);if(side>1)return false;
            auto& last=previous[side];
            if(last && std::tie(row.round,row.tick)<=std::tie(last->round,last->tick))return false;
            last=&row;
        }
        return true;
    }
};

inline bool consecutive_battle_frames(const BattleFrame& before,const BattleFrame& after) {
    return before.active && !before.terminal && before.round==after.round && after.tick>before.tick &&
           after.tick-before.tick==1;
}
inline void validate_battle_frame(const BattleFrame& frame) {
    for (const BattleFighter* f : {&frame.self,&frame.foe}) {
        const auto safe=disclose_battle_fighter(*f,f->known);
        if(safe.character!=f->character||safe.action!=f->action||safe.phase!=f->phase||safe.action_frame!=f->action_frame||
           safe.x!=f->x||safe.y!=f->y||safe.hp!=f->hp||safe.resource!=f->resource||safe.facing!=f->facing)
            throw std::invalid_argument("an unavailable fighter field contains undisclosed data");
        if (!std::isfinite(f->x) || !std::isfinite(f->y) || !std::isfinite(f->hp) || !std::isfinite(f->resource) ||
            f->hp<0 || f->hp>1 || f->resource<0 || f->resource>1 || f->facing < -1 || f->facing > 1)
            throw std::invalid_argument("invalid public fighter observation");
    }
}
inline void refresh_battle_keys(BattlePercept& p) {
    p.coarse=((p.distance<.125 ? 0ull : p.distance<.3125 ? 1ull : 2ull)*2+p.self_air)*2+p.foe_air;
    if(!battle_knows(p.self_known,BattleField::position)||!battle_knows(p.foe_known,BattleField::position))p.coarse=~std::uint64_t{0};
    std::uint64_t hash=14695981039346656037ULL;
    auto append=[&](std::uint64_t value) {
        for (unsigned i=0;i<8;++i) {hash=(hash^(value&255))*1099511628211ULL; value>>=8;}
    };
    append(p.coarse); append(p.self_character); append(p.foe_character); append(p.self_phase); append(p.foe_phase);
    append(p.motion_known ? (p.closing>.002 ? 1 : p.closing<-.002 ? 2 : 3) : 0);
    append(p.self_corner); append(p.foe_corner); append(p.self_hp<.25); append(p.foe_hp<.25);
    append(p.self_resource<.25); append(p.foe_resource<.25);
    if(p.self_known!=battle_base_known || p.foe_known!=battle_base_known){append(p.self_known);append(p.foe_known);}
    p.detail=hash;
}
inline BattlePercept perceive_battle(const BattleFrame& frame,const BattleFrame* previous=nullptr) {
    validate_battle_frame(frame);
    BattlePercept p;
    p.self_known=frame.self.known;p.foe_known=frame.foe.known;
    const bool self_position=battle_knows(p.self_known,BattleField::position),foe_position=battle_knows(p.foe_known,BattleField::position);
    if(self_position&&foe_position){p.distance=std::abs(frame.self.x-frame.foe.x);p.height=frame.foe.y-frame.self.y;}
    p.motion_known=self_position && foe_position && previous && consecutive_battle_frames(*previous,frame) &&
                   battle_knows(previous->self.known,BattleField::position) && battle_knows(previous->foe.known,BattleField::position);
    if (p.motion_known) p.closing=std::abs(previous->self.x-previous->foe.x)-p.distance;
    p.self_hp=frame.self.hp; p.foe_hp=frame.foe.hp;
    p.self_resource=frame.self.resource; p.foe_resource=frame.foe.resource;
    p.self_phase=frame.self.phase; p.foe_phase=frame.foe.phase;
    p.self_air=frame.self.y>.001; p.foe_air=frame.foe.y>.001;
    p.self_corner=self_position&&(frame.self.x<.10 || frame.self.x>.90);p.foe_corner=foe_position&&(frame.foe.x<.10 || frame.foe.x>.90);
    p.self_character=frame.self.character; p.foe_character=frame.foe.character;
    p.self_action=frame.self.action; p.foe_action=frame.foe.action;
    if(battle_knows(p.self_known,BattleField::action_frame))p.self_action_frame=frame.self.action_frame;
    if(battle_knows(p.foe_known,BattleField::action_frame))p.foe_action_frame=frame.foe.action_frame;
    if(self_position&&foe_position)p.positions=std::array<double,4>{frame.self.x,frame.self.y,frame.foe.x,frame.foe.y};
    refresh_battle_keys(p);
    return p;
}
inline double battle_exchange(const BattlePercept& start,const BattlePercept& end) {
    return std::clamp((start.foe_hp-end.foe_hp)-(start.self_hp-end.self_hp),-1.0,1.0);
}
inline std::optional<double> measured_battle_exchange(const BattlePercept& a,const BattlePercept& b){
    if(!battle_knows(a.self_known,BattleField::hp)||!battle_knows(a.foe_known,BattleField::hp)||
       !battle_knows(b.self_known,BattleField::hp)||!battle_knows(b.foe_known,BattleField::hp))return {};
    return battle_exchange(a,b);
}

// The first newly visible opponent action supplies the label. When no onset
// occurs the continuing phase at the end of the window remains the label.
class BattleReplyWindow {
    MoveId action_, phase_, reply_;
    std::uint32_t elapsed_;
    bool onset_{};
    unsigned updates_{}, first_offset_{};
    std::optional<MoveId> first_action_;
    bool prefix_visible_{};
    static bool visible(const BattleFighter& f) {
        return battle_knows(f.known,BattleField::action) && battle_knows(f.known,BattleField::phase) &&
               battle_knows(f.known,BattleField::action_frame);
    }
public:
    explicit BattleReplyWindow(const BattleFrame& start)
        :action_(start.foe.action),phase_(start.foe.phase),reply_(phase_),elapsed_(start.foe.action_frame),prefix_visible_(visible(start.foe)) {}
    void add(const BattleFrame& next) {
        ++updates_;
        const auto& foe=next.foe;
        if (!onset_) {
            prefix_visible_ = prefix_visible_ && visible(foe);
            if(battle_knows(foe.known,BattleField::phase))reply_=foe.phase;
            onset_=prefix_visible_ && (foe.action!=action_ || foe.phase!=phase_ || (foe.action_frame < elapsed_ && foe.action_frame<=1));
            if (onset_) {first_action_=foe.action;first_offset_=updates_;}
        }
        action_=foe.action; phase_=foe.phase; elapsed_=foe.action_frame;
    }
    MoveId reply() const { return reply_; }
    bool reply_known() const { return updates_!=0 && prefix_visible_; }
    bool has_onset() const { return onset_; }
    BattleOnset onset() const { return {reply_known(),first_action_,first_offset_}; }
};
} // namespace fightlab::strategy
