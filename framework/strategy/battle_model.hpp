#pragma once
#include "battle_world.hpp"
#include <map>
#include <set>

namespace fightlab::strategy {
// In-process, post-decoder outputs. File/weight layout belongs to the exporting backend.
struct BattleModelHead {
    bool available{}, trained{};
    std::string calibration; // Empty when no validation set/contract certifies the stated scale.
    bool runtime_enabled=true; // A present, trained head can still be isolated by the exporter.
    bool enabled() const {return available && trained && runtime_enabled;}
    bool calibrated() const {return enabled() && !calibration.empty();}
};
struct BattleModelValue {
    MoveId command{},reply{};
    double lower{},upper{},confidence{}; // Supported one-window exchange interval, acting perspective.
};
struct BattleModelOnset {
    MoveId command{};
    std::optional<MoveId> action; // Empty: observed no onset in the complete horizon.
    unsigned offset{}; // 1-based game update, zero for no onset.
    double mass{}; // Absolute calibrated joint mass; missing mass is unknown.
};
struct BattleModelReply {MoveId command{},reply{};double mass{};};
struct BattleModelOutput {
    std::string provider,generation;
    BattleModelHead policy_head,value_head,reply_head,onset_head,world_head;
    std::vector<MoveProbability> policy; // Legal candidate ordering only, no implication for executed behavior.
    std::optional<double> state_value; // Backend's raw V(s), diagnostic only.
    unsigned horizon{}; // Span of action values and onset predictions in logic updates.
    std::vector<BattleModelValue> values;
    std::vector<BattleModelReply> replies;
    std::vector<BattleModelOnset> onsets;
    std::shared_ptr<const BattleWorldProvider> world; // Calibrated, immutable, action-conditioned.
    void validate(const std::vector<MoveId>& legal,const std::vector<MoveId>& enemy,unsigned window) const {
        if(provider.empty() || generation.empty() || (state_value && !std::isfinite(*state_value)))
            throw std::invalid_argument("invalid inference provenance or state value");
        if((value_head.calibrated() && !values.empty()) || (reply_head.calibrated() && !replies.empty()) || (onset_head.calibrated() && !onsets.empty()))
            if(horizon!=window)throw std::invalid_argument("model prediction horizon differs from planning window");
        const auto admitted=[&](MoveId m){return std::find(legal.begin(),legal.end(),m)!=legal.end();};
        const auto unit=[](double x){return std::isfinite(x) && x>=0. && x<=1.;};
        std::set<MoveId> seen;
        double total=0.;
        if(policy_head.enabled())for(auto p:policy){
            if(!admitted(p.move) || !seen.insert(p.move).second || !unit(p.probability))
                throw std::invalid_argument("invalid masked model policy");
            total+=p.probability;
        }
        if(total>1.+1e-7)throw std::invalid_argument("model policy exceeds unit mass");
        const auto admitted_reply=[&](MoveId m){return std::find(enemy.begin(),enemy.end(),m)!=enemy.end();};
        std::set<std::pair<MoveId,MoveId>> joints;
        if(value_head.calibrated())for(auto v:values)
            if(!admitted(v.command) || !admitted_reply(v.reply) || !joints.emplace(v.command,v.reply).second || !unit(v.confidence) ||
                !std::isfinite(v.lower) || !std::isfinite(v.upper) || v.lower< -1. || v.upper>1. || v.lower>v.upper)
                throw std::invalid_argument("invalid masked action value");
        std::map<MoveId,double> mass;
        joints.clear();
        if(reply_head.calibrated())for(auto p:replies)
            if(!admitted(p.command) || !admitted_reply(p.reply) || !joints.emplace(p.command,p.reply).second ||
               !unit(p.mass) || (mass[p.command]+=p.mass)>1.+1e-7)
                throw std::invalid_argument("invalid conditional model reply");
        mass.clear();
        std::set<std::tuple<MoveId,std::optional<MoveId>,unsigned>> bins;
        if(onset_head.calibrated())for(auto& p:onsets)
            if(!admitted(p.command) || !unit(p.mass) || (p.action ? !p.offset || p.offset>window : p.offset!=0) ||
               !bins.emplace(p.command,p.action,p.offset).second || (mass[p.command]+=p.mass)>1.+1e-7)
                throw std::invalid_argument("invalid conditional model onset");
    }
};
}
