#pragma once
#include "battle_world.hpp"
#include <limits>
#include <map>

namespace fightlab::strategy {
struct BattleProjectedStep {
    MoveId command{}, reply{};
    BattleOnset onset;
    unsigned updates{};
    BattleWorldSource source=BattleWorldSource::observation;
};
struct BattleProjectedPath {
    std::vector<BattleProjectedStep> steps;
    double probability{};
    std::optional<BattlePercept> endpoint;
    bool terminal{};
};
struct BattleHorizonForecast {
    MoveId command{};
    unsigned updates{};
    double support{},health_support{},resource_support{},position_support{},terminal_probability{};
    std::array<double,2> health{},resources{};
    std::array<double,4> positions{};
    std::vector<BattleProjectedPath> likely_paths;
    bool single_command=true;
};

namespace detail {
// Internally the arrays are probability-weighted sums. Only publish() exposes conditional means.
class BattleProjections {
    std::map<unsigned,BattleHorizonForecast> horizons_;
    static void keep(BattleHorizonForecast& horizon,BattleProjectedPath path){
        constexpr std::size_t limit=3;
        auto at=std::find_if(horizon.likely_paths.begin(),horizon.likely_paths.end(),
                            [&](const auto& old){return old.probability<path.probability;});
        if(at==horizon.likely_paths.end() && horizon.likely_paths.size()==limit)return;
        horizon.likely_paths.insert(at,std::move(path));
        if(horizon.likely_paths.size()>limit)horizon.likely_paths.pop_back();
    }
public:
    void state(const BattlePercept& p,double mass,const BattleProjectedStep& step,bool terminal){
        if(mass<=0.)return;
        auto& h=horizons_[step.updates];h.support+=mass;
        if(terminal)h.terminal_probability+=mass;
        if(battle_knows(p.self_known,BattleField::hp) && battle_knows(p.foe_known,BattleField::hp)){
            h.health_support+=mass;h.health[0]+=mass*p.self_hp;h.health[1]+=mass*p.foe_hp;
        }
        if(battle_knows(p.self_known,BattleField::resource) && battle_knows(p.foe_known,BattleField::resource)){
            h.resource_support+=mass;h.resources[0]+=mass*p.self_resource;h.resources[1]+=mass*p.foe_resource;
        }
        if(p.positions){
            h.position_support+=mass;
            for(std::size_t i=0;i<4;++i)h.positions[i]+=mass*(*p.positions)[i];
        }
        keep(h,{{step},mass,p,terminal});
    }
    void add(const BattleProjections& other,double weight,const BattleProjectedStep* prefix=nullptr){
        if(weight<=0.)return;
        for(const auto& [offset,from]:other.horizons_){
            if(prefix && offset>(std::numeric_limits<unsigned>::max)()-prefix->updates)
                throw std::overflow_error("forecast horizon is too long");
            auto& h=horizons_[offset+(prefix?prefix->updates:0)];
            h.single_command=h.single_command && !prefix && from.single_command;
            h.support+=weight*from.support;h.terminal_probability+=weight*from.terminal_probability;
            h.health_support+=weight*from.health_support;h.resource_support+=weight*from.resource_support;
            h.position_support+=weight*from.position_support;
            for(std::size_t i=0;i<2;++i){h.health[i]+=weight*from.health[i];h.resources[i]+=weight*from.resources[i];}
            for(std::size_t i=0;i<4;++i)h.positions[i]+=weight*from.positions[i];
            for(auto path:from.likely_paths){
                path.probability*=weight;
                if(prefix)path.steps.insert(path.steps.begin(),*prefix);
                keep(h,std::move(path));
            }
        }
    }
    void publish(MoveId command,std::vector<BattleHorizonForecast>& output) const {
        for(const auto& [offset,raw]:horizons_){
            auto h=raw;h.updates=offset;h.command=command;
            if(h.health_support>0.)for(auto& v:h.health)v/=h.health_support;
            if(h.resource_support>0.)for(auto& v:h.resources)v/=h.resource_support;
            if(h.position_support>0.)for(auto& v:h.positions)v/=h.position_support;
            output.push_back(std::move(h));
        }
    }
};
} // namespace detail
} // namespace fightlab::strategy
