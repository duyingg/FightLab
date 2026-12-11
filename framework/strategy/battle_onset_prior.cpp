#include "battle_onset_prior.hpp"
#include "battle_reasoning.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace fightlab::strategy {
namespace {
using Move = std::optional<MoveId>;
using Label = std::pair<Move,unsigned>; // No motion is {nullopt,0}; action zero remains a real ID.
using Key = std::tuple<MoveId,std::string,Move,Move,std::optional<unsigned>,std::optional<unsigned>>;
using Keys = std::vector<Key>;
struct Sample {std::size_t n{};std::map<Label,std::size_t> counts;};
struct Prior {
    std::vector<BattleMoveGuess> moves;
    std::size_t matches{};
    double allocation{};
};

Keys keys(const BattlePercept& p,MoveId command,const std::string& name,std::size_t horizon){
    Keys out;
    if(!battle_knows(p.foe_known,BattleField::character))return out;
    Move action;
    if(battle_knows(p.foe_known,BattleField::action))action=p.foe_action;
    std::optional<unsigned> distance;
    if(battle_knows(p.self_known,BattleField::position) && battle_knows(p.foe_known,BattleField::position))
        distance=static_cast<unsigned>(std::clamp(p.distance*4.,0.,3.));
    auto add=[&](const std::string& who){
        auto context=[&](Move previous,Move own,std::optional<unsigned> dist){
            if(previous && p.foe_action_frame && battle_knows(p.foe_known,BattleField::action_frame)){
                const auto age=static_cast<unsigned>(std::min<std::size_t>(*p.foe_action_frame/horizon,3));
                out.emplace_back(p.foe_character,who,previous,own,dist,age);
            }
            out.emplace_back(p.foe_character,who,previous,own,dist,std::nullopt);
        };
        if(action && distance)context(action,command,distance);
        if(action)context(action,command,std::nullopt);
        if(action && distance)context(action,std::nullopt,distance);
        if(action)context(action,std::nullopt,std::nullopt);
        if(distance)context(std::nullopt,command,distance);
        context(std::nullopt,command,std::nullopt);
        context(std::nullopt,std::nullopt,std::nullopt);
    };
    if(!name.empty())add(name);
    add({});
    return out;
}

Prior estimate(const std::map<std::size_t,Sample>& sources){
    Prior prior;prior.matches=sources.size();
    std::size_t windows=0;
    std::map<Label,std::size_t> witnesses;
    std::map<Move,std::size_t> action_witnesses;
    for(const auto& item:sources){
        windows+=item.second.n;
        std::set<Move> seen;
        for(const auto& entry:item.second.counts){
            ++witnesses[entry.first];
            seen.insert(entry.first.first);
        }
        for(auto move:seen)++action_witnesses[move];
    }
    if(prior.matches<2 || windows<8)return prior;
    std::map<Move,BattleMoveGuess> estimates;
    double heldout_unseen=0.;
    for(const auto& item:sources){
        for(const auto& [label,count]:item.second.counts){
            // Each source contributes unit probability regardless of its window
            // count. Its own frequency of unseen timed outcomes measures how much
            // mass the other source matches would have failed to support.
            const double p=double(count)/double(item.second.n)/double(prior.matches);
            if(witnesses.at(label)==1)heldout_unseen+=p;
            auto& g=estimates[label.first];
            g.action=label.first;g.probability+=p;g.matches=action_witnesses.at(label.first);
            if(label.first){
                auto& bins=g.offset_probabilities;
                const auto pos=std::lower_bound(bins.begin(),bins.end(),label.second,
                    [](const auto& a,unsigned offset){return a.first<offset;});
                if(pos==bins.end() || pos->first!=label.second)bins.insert(pos,{label.second,p});
                else pos->second+=p;
            }
        }
    }
    prior.allocation=std::clamp(1.-heldout_unseen,0.,1.)*double(prior.matches)/double(prior.matches+1);
    for(auto& item:estimates)prior.moves.push_back(std::move(item.second));
    return prior;
}
}

struct BattleOnsetPrior::Data {std::map<Key,Prior> table;std::size_t horizon{};};

BattleOnsetPrior::BattleOnsetPrior(const std::vector<std::shared_ptr<const BattleMatch>>& matches,std::size_t updates){
    if(!updates)throw std::invalid_argument("zero onset horizon");
    std::map<Key,std::map<std::size_t,Sample>> buckets;
    std::set<std::string> seen;
    for(std::size_t i=0;i<matches.size();++i){
        const auto& match=matches[i];
        if(!match || match->id.empty())throw std::invalid_argument("missing onset source");
        if(!seen.insert(match->id).second)continue;
        for(const auto& row:match->rows){
            if(!row.onset.observed || row.applied_inputs.size()!=updates ||
               (row.origin!=BattleEvidenceOrigin::live && row.origin!=BattleEvidenceOrigin::replay &&
                row.origin!=BattleEvidenceOrigin::recorded))continue;
            if(row.onset.action ? (!row.onset.offset || row.onset.offset>updates) : row.onset.offset!=0)continue;
            for(auto& k:keys(row.before,row.command,match->opponent(match->lane(row)),updates)){
                auto& sample=buckets[k][i];
                ++sample.n;++sample.counts[{row.onset.action,row.onset.offset}];
            }
        }
    }
    auto data=std::make_shared<Data>();data->horizon=updates;
    for(auto& [k,sources]:buckets){
        auto prior=estimate(sources);
        if(prior.allocation>1e-12)data->table.emplace(k,std::move(prior));
    }
    data_=std::move(data);
}

void BattleOnsetPrior::fill(BattleOnsetForecast& forecast,const BattlePercept& p,const std::string& name) const {
    if(forecast.unknown_mass<1e-12 || forecast.backoff_mass>0.)return;
    for(const auto& k:keys(p,forecast.command,name,data_->horizon)){
        const auto it=data_->table.find(k);
        if(it==data_->table.end())continue;
        const auto& prior=it->second;
        const double added=forecast.unknown_mass*prior.allocation;
        for(const auto& source:prior.moves){
            auto found=std::find_if(forecast.moves.begin(),forecast.moves.end(),
                                    [&](const auto& move){return move.action==source.action;});
            if(found==forecast.moves.end()){
                forecast.moves.push_back({source.action});
                found=std::prev(forecast.moves.end());
            }
            auto& g=*found;
            // Existing and fallback witnesses can refer to the same source.
            g.matches=std::max(g.matches,source.matches);
            g.probability+=added*source.probability;
            if(g.action){
                for(const auto& [offset,mass]:source.offset_probabilities){
                    auto bin=std::lower_bound(g.offset_probabilities.begin(),g.offset_probabilities.end(),offset,
                                              [](const auto& a,unsigned t){return a.first<t;});
                    if(bin==g.offset_probabilities.end() || bin->first!=offset)g.offset_probabilities.insert(bin,{offset,added*mass});
                    else bin->second+=added*mass;
                }
                double total=0.;
                for(const auto& bin:g.offset_probabilities)total+=bin.first*bin.second;
                g.mean_offset=total/g.probability;
            }
        }
        forecast.unknown_mass-=added;
        forecast.backoff_mass=added;
        forecast.backoff_sources=prior.matches;
        forecast.backoff_conditioned_on_command=std::get<3>(k).has_value();
        forecast.backoff_conditioned_on_clock=std::get<5>(k).has_value();
        return;
    }
}
}
