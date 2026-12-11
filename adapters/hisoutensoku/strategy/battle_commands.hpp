#pragma once

#include "exchange_observation.hpp"
#include "strategy/battle_loop.hpp"
#include <filesystem>
#include <fstream>
#include <set>

namespace fightlab::hisoutensoku {
inline constexpr char sequence_schema[]="hisoutensoku-1.10a:flsrep9-raw-held-v1:own-history8-anchor-facing:coarse3x2x2x5:detail5x5x16x16:four-inputs:net-hp16-div10000-v1";
inline std::shared_ptr<const strategy::CommandSequenceModel::Snapshot> load_sequences(const std::filesystem::path& path) {
    if(path.empty())return {};
    std::ifstream input(path,std::ios::binary);
    if(!input)throw std::runtime_error("Cannot open frozen human command model");
    auto model=strategy::CommandSequenceModel::Snapshot::read(input,sequence_schema);
    if(model->horizon()!=4 || !model->match_count())throw std::runtime_error("Invalid human command horizon");
    return model;
}
inline std::optional<strategy::MoveId> classify_inputs(int facing,const strategy::CommandSequence& inputs) {
    if(inputs.size()!=4 || !std::all_of(inputs.begin(),inputs.end(),exchange::legal_physical))return {};
    std::array<strategy::MoveId,4> keys;
    std::copy(inputs.begin(),inputs.end(),keys.begin());
    if(facing==1 || facing==-1)return exchange::command_family(keys,facing);
    const auto facing_right=exchange::command_family(keys,1);
    if(facing_right==exchange::command_family(keys,-1))return facing_right;
    return {};
}
inline std::optional<strategy::MoveId> input_family(const strategy::BattleFrame& start,const strategy::CommandSequence& inputs) {
    return classify_inputs(start.self.facing,inputs);
}
inline std::optional<strategy::MoveId> training_family(const strategy::BattleTemporalState&,int facing,
                                                        const strategy::CommandSequence& readbacks) {
    return classify_inputs(facing,readbacks);
}

class BattleCommands {
    const strategy::CommandSequenceModel::Snapshot* sequences_;
    bool incumbent_only_;
public:
    std::size_t sequence_queries{},sequence_menu_commands{};
    explicit BattleCommands(const strategy::CommandSequenceModel::Snapshot* sequences=nullptr,bool incumbent_only=false)
        :sequences_(sequences),incumbent_only_(incumbent_only) {}
    bool incumbent_only() const {return incumbent_only_;}
    std::vector<strategy::BattleCommand> commands(const strategy::BattleFrame& f,const strategy::BattlePercept& p,
            const strategy::CommandSequence& recent,strategy::MoveId player_input){
        namespace s=strategy;namespace x=exchange;
        std::set<s::CommandSequence> used;
        std::vector<s::BattleCommand> menu;
        auto add=[&](s::CommandSequence keys){
            const auto family=input_family(f,keys);
            if(!family || !used.insert(keys).second)return false;
            menu.push_back({*family,std::move(keys)});
            return true;
        };
        if(!x::legal_physical(player_input))throw std::invalid_argument("Illegal incumbent physical input");
        if(!add(s::CommandSequence(4,player_input)))add(s::CommandSequence(4,0));
        if(incumbent_only_)return menu;
        const bool facing_known=f.self.facing==1 || f.self.facing==-1;
        if(sequences_ && facing_known && f.self.known==s::battle_base_known && f.foe.known==s::battle_base_known &&
           !recent.empty() && f.self.action<=10){
            const auto a=f.foe.action;
            const unsigned posture=a<50?0:a<200?1:a<300?2:a<700?3:4;
            const auto distance=p.distance<.125?0u:p.distance<.3125?1u:2u;
            s::CommandSituation q{};
            q.coarse=(((distance*2u+(f.self.y>.001))*2u+(f.foe.y>.001))*5u)+posture;
            q.detail=(std::uint64_t(f.self.character)<<37)|(std::uint64_t(f.foe.character)<<32)|
                     (std::uint64_t(std::uint16_t(f.self.action))<<16)|std::uint16_t(f.foe.action);
            for(auto mask:recent)q.recent.push_back(x::canonical_input(mask,f.self.facing));
            const auto proposals=sequences_->propose(q,s::CommandSequence(4,q.recent.back()),4,[](const auto& keys){
                return keys.size()==4 && std::all_of(keys.begin(),keys.end(),x::legal_physical);
            });
            ++sequence_queries;
            for(const auto& proposal:proposals.candidates){
                auto keys=proposal.commands;
                for(auto& mask:keys)mask=x::physical_input(mask,f.self.facing);
                sequence_menu_commands+=add(std::move(keys));
            }
        }
        // A family can contain a human sequence, an incumbent hold and its basic input.
        // The framework compares these physical alternatives against completed matches.
        for(s::MoveId family=0;family<=x::use_card;++family){
            const auto keys=x::representative_input(family,facing_known?f.self.facing:1);
            add({keys.begin(),keys.end()});
            if(family!=x::no_key)add({keys.front(),0,0,0});
        }
        return menu;
    }
};
} // namespace fightlab::hisoutensoku
