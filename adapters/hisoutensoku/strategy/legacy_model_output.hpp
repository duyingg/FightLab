#pragma once
#include "exchange_observation.hpp"
#include "../soku_competitive/policy.hpp"
#include "../../../framework/strategy/battle_model.hpp"

namespace fightlab::hisoutensoku {
inline std::shared_ptr<const strategy::BattleModelOutput> legacy_model_output(const competitive::Model& actor,
        const std::string& generation,const strategy::BattleFrame& frame,const std::vector<strategy::MoveId>& legal){
    auto result=std::make_shared<strategy::BattleModelOutput>();
    result->provider=std::string(actor.spec.magic,7)+"/"+actor.file_sha256;
    result->generation=generation;
    result->value_head.available=true;
    if(std::isfinite(actor.value))result->state_value=actor.value;
    if(frame.self.facing!=1 && frame.self.facing!=-1)return result;
    // Group the native categorical law by its actual held-input proposal. This
    // is a search priority, and assigns no likelihood to the planner's later keys.
    if(actor.logits.size()!=576 || !std::all_of(actor.logits.begin(),actor.logits.end(),[](float x){return std::isfinite(x);}))
        return result;
    std::map<strategy::MoveId,double> masses;
    for(auto id:legal)masses.emplace(id,0.);
    const auto max=*std::max_element(actor.logits.begin(),actor.logits.end());
    double sum=0.;unsigned i=0;
    for(unsigned key=0;key<1024;++key)if(gru::legal(key)){
        const auto weight=std::exp(double(actor.logits[i++])-max);
        sum+=weight;
        const auto family=exchange::command_family({key,key,key,key},frame.self.facing);
        auto allowed=masses.find(family);
        if(allowed!=masses.end())allowed->second+=weight;
    }
    for(auto entry:masses)if(entry.second>0.)result->policy.push_back({entry.first,entry.second/sum});
    result->policy_head={true,true,{}}; // Exported actor's sampling law. No combat calibration delivered.
    return result;
}
}
