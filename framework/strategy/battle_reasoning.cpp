#include "battle_reasoning.hpp"
#include "battle_onset_prior.hpp"
#include "battle_source_counts.hpp"
#include "battle_probability.hpp"
#include "lookahead.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace fightlab::strategy {
namespace {
using Key=std::tuple<std::uint64_t,std::uint64_t,MoveId,MoveId>;
using Joint=std::pair<MoveId,MoveId>;
using Check=std::function<void()>;
Key key(const BattlePercept& p) {return {p.coarse,p.detail,p.self_character,p.foe_character};}
bool identifier(const std::string& id) {return id.find_first_not_of(" \t\r\n\v\f")!=std::string::npos;}
bool same_player(const std::string& observed,const std::string& target) {
    return !target.empty() && observed==target;
}
const std::string& target_player(const BattleQuery& q){
    static const std::string unpersonalized;
    return q.personalize_opponent?q.opponent_id:unpersonalized;
}

void validate_percept(const BattlePercept& p) {
    if((p.self_action_frame && !battle_knows(p.self_known,BattleField::action_frame)) ||
       (p.foe_action_frame && !battle_knows(p.foe_known,BattleField::action_frame)))
        throw std::invalid_argument("action clock without public disclosure");
    for (double v:{p.distance,p.closing,p.height,p.self_hp,p.foe_hp,p.self_resource,p.foe_resource})
        if (!std::isfinite(v)) throw std::invalid_argument("nonfinite battle perception");
    for (double v:{p.self_hp,p.foe_hp,p.self_resource,p.foe_resource})
        if (v<0. || v>1.) throw std::invalid_argument("battle HP and resource must be normalized");
    if(p.positions)for(double v:*p.positions)if(!std::isfinite(v))throw std::invalid_argument("invalid public world position");
}
void validate_onset(const BattleOnset& o,std::size_t window){
    if(o.action ? (!o.observed || !o.offset || o.offset>window) : o.offset!=0)
        throw std::invalid_argument("incorrect first public action or offset in the measured window");
}
bool same(const BattleExperience& a,const BattleExperience& b) {
    return std::tie(a.seat,a.round,a.tick,a.command,a.reply,a.utility,a.terminal,a.sequence_start)==
           std::tie(b.seat,b.round,b.tick,b.command,b.reply,b.utility,b.terminal,b.sequence_start) &&
           battle_percept_fields(a.before)==battle_percept_fields(b.before) && battle_percept_fields(a.after)==battle_percept_fields(b.after) &&
           std::tie(a.onset.observed,a.onset.action,a.onset.offset,a.applied_inputs,a.contact,a.cancel_before,a.cancel_after,a.escaped,a.origin,
                    a.startup_updates,a.active_updates,a.recovery_updates)==
           std::tie(b.onset.observed,b.onset.action,b.onset.offset,b.applied_inputs,b.contact,b.cancel_before,b.cancel_after,b.escaped,b.origin,
                    b.startup_updates,b.active_updates,b.recovery_updates);
}

struct Pulse {
    const Check& check;
    unsigned ticks{};
    void operator()(){if(check && ++ticks==32){ticks=0;check();}}
};
struct History {
    unsigned length{};
    MoveId older{},last{};
    bool operator<(const History& h) const {return std::tie(length,older,last)<std::tie(h.length,h.older,h.last);}
    History add(MoveId move) const {return length ? History{2,last,move} : History{1,0,move};}
    History suffix(unsigned n) const {return n==2 ? *this : n==1 ? History{1,0,last} : History{};}
    std::vector<MoveId> moves() const {if(length==2)return {older,last};if(length)return {last};return {};}
};
History recent(const std::vector<MoveId>& moves) {
    if(moves.empty())return {};
    return moves.size()==1 ? History{1,0,moves.back()} : History{2,moves[moves.size()-2],moves.back()};
}
using Match=BattleMatch;
struct Histogram {std::size_t samples{};std::map<MoveId,std::size_t> counts;};
template<class T>struct SourceGroup : detail::BattleSourceCounts<T>{
    explicit SourceGroup(std::size_t id):game(id){}
    std::size_t game;
};
using Histograms=std::vector<SourceGroup<Histogram>>;
using ExactMove=std::optional<MoveId>;
struct Outcome {std::size_t count{};long double value{},squares{};const BattleExperience* witness{};};
using ActionClock=std::pair<std::optional<MoveId>,std::optional<std::uint32_t>>;
using Destination=std::tuple<std::uint64_t,std::uint64_t,std::optional<MoveId>,bool,
                             std::optional<std::uint32_t>,std::optional<std::uint32_t>>;
struct Fact {
    std::optional<MoveId> before_action;Destination destination;bool observed{};ExactMove onset;
    unsigned offset{};
    std::optional<std::uint32_t> before_frame;
    ActionClock clock() const {return {before_action,before_frame};}
    auto fields() const {return std::tie(before_action,before_frame,destination,observed,onset,offset);}
};
struct FactOrder {
    using is_transparent=void;
    bool operator()(const Fact& a,const Fact& b) const {return a.fields()<b.fields();}
    bool operator()(const Fact& a,MoveId b) const {return a.before_action<b;}
    bool operator()(MoveId a,const Fact& b) const {return a<b.before_action;}
    bool operator()(const Fact& a,const ActionClock& b) const {return a.clock()<b;}
    bool operator()(const ActionClock& a,const Fact& b) const {return a<b.clock();}
};
using Facts=std::map<Fact,Outcome,FactOrder>;
struct ExecutedJoint {std::size_t samples{};Facts outcomes;};
struct GameJoint {std::size_t samples{};Facts outcomes;std::map<CommandSequence,ExecutedJoint> physical;};
struct Bucket {
    std::map<History,Histograms> histories;
    std::map<Joint,std::vector<SourceGroup<GameJoint>>> joints;
    std::vector<MoveId> own,enemy;
    void record(std::size_t game,unsigned lane,const BattleExperience& row,History h,bool transitions) {
        for(unsigned n=0;n<=h.length;++n){
            auto& groups=histories[h.suffix(n)];
            if(groups.empty() || groups.back().game!=game)groups.emplace_back(game);
            groups.back().record(lane,[&](Histogram& h){++h.samples;++h.counts[row.reply];});
        }
        if(!transitions)return;
        auto& groups=joints[{row.command,row.reply}];
        if(groups.empty() || groups.back().game!=game)groups.emplace_back(game);
        const auto public_move=[](const auto& p)->std::optional<MoveId>{
            if(battle_knows(p.foe_known,BattleField::action))return p.foe_action;return {};
        };
        const Fact fact{public_move(row.before),{row.after.coarse,row.after.detail,public_move(row.after),row.terminal,
                                     row.after.self_action_frame,row.after.foe_action_frame},row.onset.observed,row.onset.action,
                                     row.onset.offset,row.before.foe_action_frame};
        auto observe=[&](Outcome& result){
            ++result.count;result.value+=row.utility;result.squares+=row.utility*row.utility;result.witness=&row;
        };
        groups.back().record(lane,[&](GameJoint& group){
            ++group.samples;observe(group.outcomes[fact]);
            if(!row.applied_inputs.empty()){
                auto& physical=group.physical[row.applied_inputs];++physical.samples;observe(physical.outcomes[fact]);
            }
        });
    }
    void finish(){
        for(const auto& joint:joints){own.push_back(joint.first.first);enemy.push_back(joint.first.second);}
        auto unique=[](auto& v){std::sort(v.begin(),v.end());v.erase(std::unique(v.begin(),v.end()),v.end());};
        unique(own);unique(enemy);
    }
};
struct Memory {
    std::size_t window_updates{};
    std::shared_ptr<const OpponentIntentModel::Snapshot> policy_memory;
    std::vector<std::shared_ptr<const Match>> games;
    std::map<Key,Bucket> exact;
    std::map<std::pair<Key,std::uint64_t>,Bucket> temporal;
    using Matchup=std::tuple<std::uint64_t,MoveId,MoveId>;
    std::map<Matchup,Bucket> coarse;
    std::map<MoveId,Bucket> roles;
    Bucket broad;
    static Matchup matchup(const BattlePercept& state){return {state.coarse,state.self_character,state.foe_character};}
    const Bucket* area(const BattlePercept& state) const {
        auto it=coarse.find(matchup(state));return it==coarse.end()?nullptr:&it->second;
    }
    void index(){
        for(std::size_t i=0;i<games.size();++i){
            // On sliding-window recordings, an adjacent row can start before
            // the prior reply is observable. Allocate only actually pending
            // end ticks and attach history when a measured window ends here.
            struct Lane {std::map<std::uint64_t,History> pending;const BattleExperience* previous{};};
            std::array<Lane,2> lanes;
            for(const auto& row:games[i]->rows){
                const auto lane=games[i]->lane(row);auto& [pending,previous]=lanes[lane];
                if(!previous || previous->terminal || row.sequence_start || previous->round!=row.round || row.tick<=previous->tick)pending.clear();
                while(!pending.empty() && pending.begin()->first<row.tick)pending.erase(pending.begin());
                const auto h=!pending.empty() && pending.begin()->first==row.tick?pending.begin()->second:History{};
                exact[key(row.before)].record(i,lane,row,h,true);
                if(row.before.temporal_key)temporal[{key(row.before),*row.before.temporal_key}].record(i,lane,row,h,true);
                coarse[matchup(row.before)].record(i,lane,row,h,true);
                roles[row.before.foe_character].record(i,lane,row,h,false);
                broad.record(i,lane,row,h,false);
                if(!row.terminal && row.tick<=(std::numeric_limits<std::uint64_t>::max)()-window_updates)
                    pending.emplace(row.tick+window_updates,h.add(row.reply));
                previous=&row;
            }
        }
        for(auto& state:exact)state.second.finish();
        for(auto& state:temporal)state.second.finish();
        for(auto& state:coarse)state.second.finish();
    }
    const Bucket* transitions(const BattlePercept& state) const {
        const auto it=exact.find(key(state));return it==exact.end()?nullptr:&it->second;
    }
    const Bucket* timeline(const BattlePercept& state) const {
        if(!state.temporal_key)return nullptr;
        auto it=temporal.find({key(state),*state.temporal_key});return it==temporal.end()?nullptr:&it->second;
    }
    const Bucket& recall(const BattlePercept& p,unsigned& level) const {
        if(const auto* b=timeline(p)){level=3;return *b;}
        if(const auto* b=transitions(p)){level=2;return *b;}
        if(const auto* b=area(p)){level=1;return *b;}
        if(auto it=roles.find(p.foe_character);it!=roles.end()){level=0;return it->second;}
        level=0;return broad;
    }
};
std::vector<MoveId> legal_menu(const std::vector<MoveId>& source,Pulse& pulse){
    std::vector<MoveId> v;v.reserve(source.size());
    for(auto move:source){pulse();v.push_back(move);}
    std::sort(v.begin(),v.end(),[&](MoveId a,MoveId b){pulse();return a<b;});
    auto end=std::unique(v.begin(),v.end(),[&](MoveId a,MoveId b){pulse();return a==b;});
    v.erase(end,v.end());return v;
}

double named_weight(std::size_t named,std::size_t other){
    if(!named)return 0.;if(!other)return 1.;return double(named)/(double(named)+4.);
}
std::vector<double> pooled(const Histograms& groups,const std::vector<MoveId>& legal,const Memory& bank,
        const std::string& target,Pulse& pulse,std::vector<BattleReplySupport>* support,bool conditional){
    std::vector<double> other(legal.size()),named(legal.size());std::size_t nn=0;
    for(const auto& source:groups){
        pulse();const auto wanted=bank.games[source.game]->matching_lanes(target);
        const bool personal=(wanted&source.lanes)!=0;if(personal)++nn;
        const auto& group=source.get(wanted);
        auto& total=personal?named:other;
        for(const auto& [reply,count]:group.counts){
            pulse();const auto it=std::lower_bound(legal.begin(),legal.end(),reply);
            if(it==legal.end() || *it!=reply)continue;
            const auto i=std::size_t(it-legal.begin());total[i]+=double(count)/double(group.samples);
            if(support){auto& entry=(*support)[i];if(conditional)++entry.history_matches;
                else if(personal)++entry.named_matches;else ++entry.prior_matches;}
        }
    }
    const auto no=groups.size()-nn;const auto w=named_weight(nn,no);
    for(std::size_t i=0;i<legal.size();++i){pulse();other[i]=detail::battle_probability((no?(1.-w)*other[i]/no:0.)+(nn?w*named[i]/nn:0.));}
    return other;
}

struct Scoring {double actual{},loss{};};
Scoring scored(const std::vector<MoveProbability>& distribution,MoveId actual,Pulse& pulse){
    Scoring score{};double mass=0;std::map<MoveId,bool> seen;
    for(auto p:distribution){pulse();p.probability=detail::battle_probability(p.probability);if(!seen.emplace(p.move,true).second)
        throw std::invalid_argument("invalid recorded battle forecast");
        mass+=p.probability;score.loss+=p.probability*p.probability;if(p.move==actual)score.actual=p.probability;}
    if(mass>1.+1e-9)throw std::invalid_argument("battle forecast mass exceeds one");
    const auto unknown=std::max(0.,1.-mass);
    score.loss+=1.-2.*score.actual+unknown*unknown;
    return score;
}
struct Calibration {
    struct Correction {double errors{},weight{};std::size_t count{};};
    struct Timing {std::map<unsigned,double> offsets;double weight{};};
    struct Onsets {std::map<ExactMove,double> counts;double weight{};std::size_t updates{};std::map<MoveId,Timing> timing;};
    using Executed=std::pair<Joint,CommandSequence>;
    static const CommandSequence& keys(const CommandSequence* inputs){
        static const CommandSequence unspecified;return inputs?*inputs:unspecified;
    }
    using OnsetContext=std::tuple<MoveId,MoveId,std::optional<MoveId>,std::optional<std::uint32_t>,CommandSequence>;
    struct Local {std::map<MoveId,double> observed;std::map<Executed,Correction> payoffs,world_errors;
        std::map<OnsetContext,Onsets> onsets;double weight{},error{},ticks{};std::size_t count{};};
    double contextual=.5;std::map<std::uint64_t,Local> by_context;
    using CensorKey=std::tuple<std::uint64_t,MoveId,MoveId,MoveId,std::optional<std::uint32_t>,MoveId,CommandSequence>;
    std::map<CensorKey,std::vector<std::pair<unsigned,double>>> censored;
    Calibration(const BattleQuery& q,Pulse& pulse,std::size_t window){
        for(const auto& c:q.censored_onsets){
            pulse();
            if(!c.quiet_updates || c.quiet_updates>=window || !std::isfinite(c.premature_mass) ||
               c.premature_mass<0. || c.premature_mass>1.)throw std::invalid_argument("invalid censored onset observation");
            if(c.round!=q.round || c.end_tick>q.tick || !c.premature_mass)continue;
            const double windows_ago=double(q.tick-c.end_tick)/window;
            if(windows_ago>=16.)continue;
            auto& penalties=censored[{c.coarse,c.self_role,c.foe_role,c.foe_action,c.foe_frame,c.command,c.physical_inputs}];
            penalties.emplace_back(c.quiet_updates,c.premature_mass*std::exp2(-windows_ago/4.));
        }
        double reliability=0.,age=1.;std::size_t used=0;
        for(auto it=q.innovations.rbegin();it!=q.innovations.rend() && used<16;++it){
            pulse();if(!it->opponent_id.empty() && it->opponent_id!=q.opponent_id)continue;
            const auto a=scored(it->contextual,it->actual,pulse),b=scored(it->marginal,it->actual,pulse);
            reliability+=age*(b.loss-a.loss);
            if(it->coarse && it->opponent_id==q.opponent_id){
                const double p=it->predicted.empty() ? (a.actual+b.actual)*.5 : scored(it->predicted,it->actual,pulse).actual;
                const double error=std::max(0.,1.-p),weight=age*error;
                auto& local=by_context[*it->coarse];local.observed[it->actual]+=weight;local.weight+=weight;
                local.error+=age*error;local.ticks+=age;++local.count;
                if(it->utility_error){
                    const double residual=*it->utility_error;
                    if(!std::isfinite(residual) || std::abs(residual)>2.+1e-12)throw std::invalid_argument("invalid observed joint payoff residual");
                    auto& correction=local.payoffs[{{it->command,it->actual},it->physical_inputs}];
                    correction.errors+=age*std::clamp(residual,-2.,2.);correction.weight+=age;++correction.count;
                }
                if(it->observed_window && it->state_error){
                    if(!std::isfinite(*it->state_error) || *it->state_error<0.)throw std::invalid_argument("invalid observed world-state error");
                    auto& correction=local.world_errors[{{it->command,it->actual},it->physical_inputs}];
                    correction.errors+=age*std::min(1.,*it->state_error);correction.weight+=age;++correction.count;
                }
                if(it->observed_window && it->continuation_error){
                    if(!std::isfinite(*it->continuation_error) || *it->continuation_error<0.)
                        throw std::invalid_argument("invalid observed continuation error");
                    auto& correction=local.world_errors[{{it->command,it->actual},it->physical_inputs}];
                    correction.errors+=age*.5*std::min(1.,*it->continuation_error);correction.weight+=age*.5;++correction.count;
                }
                validate_onset(it->onset,window);
                if(it->onset.observed){
                    double predicted=0.,mass=0.;std::map<ExactMove,bool> seen;
                    for(const auto& move:it->onset_forecast){pulse();
                        if(!std::isfinite(move.probability) || move.probability<0. || !seen.emplace(move.action,true).second)
                            throw std::invalid_argument("invalid recorded concrete move forecast");
                        mass+=move.probability;if(move.action==it->onset.action)predicted=move.probability;
                    }
                    if(mass>1.+1e-9)throw std::invalid_argument("concrete move forecast mass exceeds one");
                    const double evidence=age*std::max(0.,1.-predicted);
                    auto& onsets=local.onsets[{it->command,it->actual,it->before_foe_action,it->before_foe_frame,it->physical_inputs}];
                    onsets.counts[it->onset.action]+=evidence;onsets.weight+=evidence;++onsets.updates;
                    if(it->onset.action && predicted>0. && (it->observed_window || it->factual_onset)){
                        for(const auto& move:it->onset_forecast)if(move.action==it->onset.action){
                            double timed=0.,correct=0.;unsigned last=0;
                            for(const auto& [offset,p]:move.offset_probabilities){
                                pulse();
                                if(offset<=last || offset>window || !std::isfinite(p) || p<0.)
                                    throw std::invalid_argument("invalid recorded first-onset timing distribution");
                                last=offset;timed+=p;if(offset==it->onset.offset)correct=p;
                            }
                            if(timed>predicted+1e-9)throw std::invalid_argument("timed onset mass exceeds action probability");
                            const double timing_error=age*std::max(0.,timed-correct)/predicted;
                            if(timing_error>0.){
                                auto& t=onsets.timing[*move.action];t.offsets[it->onset.offset]+=timing_error;t.weight+=timing_error;
                            }
                            break;
                        }
                    }
                }
            }
            age*=.85;++used;
        }
        contextual=1./(1.+std::exp(-reliability));
    }
    Correction payoff(std::uint64_t coarse,Joint joint,const CommandSequence* inputs) const {
        auto local=by_context.find(coarse);if(local==by_context.end())return {};
        auto found=local->second.payoffs.find({joint,keys(inputs)});return found==local->second.payoffs.end()?Correction{}:found->second;
    }
    double timing_confidence(const BattlePercept& p,MoveId command,unsigned offset,const CommandSequence* inputs) const {
        if(censored.empty() || !offset || !battle_knows(p.foe_known,BattleField::action))return 1.;
        auto it=censored.find({p.coarse,p.self_character,p.foe_character,p.foe_action,p.foe_action_frame,command,keys(inputs)});
        if(it==censored.end())return 1.;
        double contradictions=0.;for(const auto& [quiet,weight]:it->second)if(offset<=quiet)contradictions+=weight;
        return 2./(2.+contradictions);
    }
    const Onsets* exact_moves(std::uint64_t coarse,Joint joint,std::optional<MoveId> visible,std::optional<std::uint32_t> action_frame,const CommandSequence* inputs) const {
        auto context=by_context.find(coarse);if(context==by_context.end())return nullptr;
        const auto& table=context->second.onsets;
        auto it=table.find({joint.first,joint.second,visible,action_frame,keys(inputs)});
        if(it==table.end() && action_frame)it=table.find({joint.first,joint.second,visible,std::nullopt,keys(inputs)});
        if(it==table.end() && visible)it=table.find({joint.first,joint.second,std::nullopt,std::nullopt,keys(inputs)});
        return it==table.end()?nullptr:&it->second;
    }
    double world_reliability(std::uint64_t coarse,Joint joint,const CommandSequence* inputs) const {
        auto area=by_context.find(coarse);if(area==by_context.end())return 1.;
        auto it=area->second.world_errors.find({joint,keys(inputs)});if(it==area->second.world_errors.end())return 1.;
        return 1./(1.+4.*it->second.errors/(2.+it->second.weight));
    }
};

BattleForecast forecast(const Memory& bank,const std::string& opponent,const BattlePercept& state,History history,
        const std::vector<MoveId>& legal,const Calibration& calibration,bool report,Pulse& pulse){
    BattleForecast f;f.context_weight=calibration.contextual;
    const auto& bucket=bank.recall(state,f.context_level);
    const auto base=bucket.histories.find(History{});
    if(report)for(auto move:legal){pulse();f.support.push_back({move});}
    std::vector<double> marginal(legal.size()),conditioned(legal.size());
    if(base!=bucket.histories.end()){
        marginal=pooled(base->second,legal,bank,opponent,pulse,report?&f.support:nullptr,false);
        conditioned=marginal;const Histograms* specific=nullptr;
        for(unsigned n=history.length;n>0;--n){auto it=bucket.histories.find(history.suffix(n));
            if(it!=bucket.histories.end()){specific=&it->second;f.history_length=n;break;}}
        if(specific){
            conditioned=pooled(*specific,legal,bank,opponent,pulse,report?&f.support:nullptr,true);
            const double w=double(specific->size())/(double(specific->size())+2.);
            for(std::size_t i=0;i<legal.size();++i){pulse();conditioned[i]=detail::battle_probability(w*conditioned[i]+(1.-w)*marginal[i]);}
        }
        if(report){
            std::size_t j=0;
            for(const auto& g:base->second){pulse();const auto& game=*bank.games[g.game];
                const auto wanted=game.matching_lanes(opponent);
                const bool named=(wanted&g.lanes)!=0;if(named)++f.named_matches;else ++f.prior_matches;
                std::size_t support=0;if(specific && j<specific->size() && (*specific)[j].game==g.game)support=(*specific)[j++].get(wanted).samples;
                f.sources.push_back({game.id,game.source_opponent(g.selected(wanted)),f.context_level?state.coarse:0,f.context_level>=2?state.detail:0,
                                     f.context_level,g.get(wanted).samples,support,named});
            }
        }
    }
    const auto it=calibration.by_context.find(state.coarse);
    const auto* local=it==calibration.by_context.end()?nullptr:&it->second;
    if(local){f.calibration_observations=local->count;f.recent_error=local->error/local->ticks;}
    double mass=0.;
    for(std::size_t i=0;i<legal.size();++i){
        pulse();const auto move=legal[i];double p=f.context_weight*conditioned[i]+(1.-f.context_weight)*marginal[i];
        if(local){const auto found=local->observed.find(move);const double n=found==local->observed.end()?0.:found->second;
            p=(2.*p+n)/(2.+local->weight);}
        p=detail::battle_probability(p);f.moves.push_back({move,p});mass+=p;
        if(report){
            f.contextual.push_back({move,conditioned[i]});f.marginal.push_back({move,marginal[i]});
            auto& evidence=f.support[i];const auto n=f.history_length?evidence.history_matches:evidence.prior_matches+evidence.named_matches;
            evidence.confidence=double(n)/(double(n)+4.);
        }
    }
    std::sort(f.moves.begin(),f.moves.end(),[&](auto a,auto b){pulse();return a.probability!=b.probability ? a.probability>b.probability : a.move<b.move;});
    f.unknown_mass=std::clamp(1.-mass,0.,1.);return f;
}

struct Arc {
    const BattleExperience* witness{};std::size_t game{},matches{},named{};
    double probability{},value{},prior_probability{},prior_value{},witness_weight{};unsigned context_level{};
    std::size_t joint_matches{},joint_named{};
    std::size_t last_game=(std::numeric_limits<std::size_t>::max)();
    bool visible{};
    double dispersion{};
};
struct LabelEvidence {
    struct TimeBin {double mass{},ratio=1.;};
    double mass{},ratio=1.;std::size_t corrections{};
    std::map<unsigned,TimeBin> timing;
    std::vector<std::pair<std::size_t,bool>> games;
    double factor(unsigned offset) const {
        const auto it=timing.find(offset);return ratio*(it==timing.end()?1.:it->second.ratio);
    }
};
struct JointPrediction {
    std::vector<Arc> arcs;
    std::map<ExactMove,LabelEvidence> labels;
    bool visible{};
    bool physical_sequence_matched{};
};
struct Slice {std::size_t game{},samples{};Facts::const_iterator first,end;bool personal{};double weight{};};

JointPrediction retrieve(const Memory& memory,const BattlePercept& state,Joint joint,const std::string& target,
                         const BattleReasoningLimits& limits,const Calibration& calibration,const CommandSequence* inputs,Pulse& pulse){
    JointPrediction result;std::vector<Slice> slices;unsigned level=0;
    auto consider=[&](const Bucket* bucket,unsigned specificity,bool exact_action,bool exact_clock,bool physical){
        if(!bucket || level || (exact_action && !battle_knows(state.foe_known,BattleField::action)))return;
        if(exact_clock && !state.foe_action_frame)return;
        const auto it=bucket->joints.find(joint);
        if(it==bucket->joints.end() || it->second.size()<limits.min_matches)return;
        slices.clear();
        for(const auto& source:it->second){
            pulse();const auto wanted=memory.games[source.game]->matching_lanes(target);
            const auto& group=source.get(wanted);const Facts* facts=&group.outcomes;std::size_t samples=group.samples;
            if(physical){
                const auto found=group.physical.find(*inputs);if(found==group.physical.end())continue;
                facts=&found->second.outcomes;samples=found->second.samples;
            }
            auto first=facts->begin(),end=facts->end();
            if(exact_action){
                const auto range=exact_clock?facts->equal_range(ActionClock{state.foe_action,state.foe_action_frame}):
                                             facts->equal_range(state.foe_action);
                first=range.first;end=range.second;
                if(first==end)continue;
                samples=0;for(auto row=first;row!=end;++row){pulse();samples+=row->second.count;}
            }
            slices.push_back({source.game,samples,first,end,(source.lanes&wanted)!=0});
        }
        const auto minimum=physical?std::max<std::size_t>(2,limits.min_matches):limits.min_matches;
        if(slices.size()>=minimum){level=specificity;result.visible=exact_action;result.physical_sequence_matched=physical;}
    };
    const auto* exact=memory.transitions(state);
    const auto* coarse=limits.coarse_transitions?memory.area(state):nullptr;
    const auto* timed=memory.timeline(state);
    for(bool physical:{true,false}){
        if(physical && !inputs)continue;
        consider(timed,3,true,true,physical);consider(exact,2,true,true,physical);consider(coarse,1,true,true,physical);
        consider(timed,3,true,false,physical);consider(exact,2,true,false,physical);consider(coarse,1,true,false,physical);
        consider(timed,3,false,false,physical);consider(exact,2,false,false,physical);consider(coarse,1,false,false,physical);
        if(level)break;
    }
    if(!level)return result;
    std::size_t named=0;for(const auto& slice:slices){pulse();named+=slice.personal;}
    const auto other=slices.size()-named;const double personal_share=named_weight(named,other);
    const double fallback=double(slices.size())/(double(slices.size())+4.);
    const double supported=level>=2?1.:fallback;
    const double annotated=result.visible?1.:fallback;
    double label_mass=0.;
    for(auto& slice:slices){
        pulse();const bool personal=slice.personal;
        slice.weight=supported*(personal ? personal_share/named : (1.-personal_share)/other)/slice.samples;
        for(auto row=slice.first;row!=slice.end;++row){
            pulse();if(!row->first.observed)continue;
            auto& label=result.labels[row->first.onset];const auto& counts=row->second;
            const double mass=slice.weight*double(counts.count)*annotated;
            label.mass+=mass;label_mass+=mass;
            if(row->first.onset)label.timing[row->first.offset].mass+=mass;
            if(label.games.empty() || label.games.back().first!=slice.game)label.games.emplace_back(slice.game,personal);
        }
    }
    const auto visible=battle_knows(state.foe_known,BattleField::action)?std::optional<MoveId>(state.foe_action):std::nullopt;
    const auto* residual=calibration.exact_moves(state.coarse,joint,visible,state.foe_action_frame,inputs);
    if(residual && label_mass>0.){
        // Reweight only outcomes witnessed for this joint. Feedback on an unseen
        // ID absorbs unknown mass, with no invented movement, payoff or successor.
        for(auto& [action,label]:result.labels){pulse();const auto observed=residual->counts.find(action);
            const double n=observed==residual->counts.end()?0.:observed->second;
            const double adjusted=(2.*label.mass+label_mass*n)/(2.+residual->weight);
            label.ratio=adjusted/label.mass;label.corrections=residual->updates;
            if(!action)continue;
            auto timing=residual->timing.find(*action);
            if(timing==residual->timing.end())continue;
            for(auto& [offset,bin]:label.timing){
                pulse();const auto observed_offset=timing->second.offsets.find(offset);
                const double n=observed_offset==timing->second.offsets.end()?0.:observed_offset->second;
                bin.ratio=(2.*bin.mass+label.mass*n)/((2.+timing->second.weight)*bin.mass);
            }
        }
    }
    for(auto& [move,label]:result.labels)for(auto& [offset,bin]:label.timing){
        pulse();bin.ratio*=calibration.timing_confidence(state,joint.first,offset,inputs);
    }
    std::map<std::tuple<Destination,bool,ExactMove,unsigned>,Arc> aggregate;
    for(const auto& slice:slices){
        pulse();const bool personal=slice.personal;
        for(auto row=slice.first;row!=slice.end;++row){
            pulse();const auto& fact=row->first;const auto& batch=row->second;
            const double prior=slice.weight*double(batch.count),value=double(batch.value/batch.count);
            const double ratio=fact.observed ? (1.-annotated)+annotated*result.labels.at(fact.onset).factor(fact.offset) : 1.;
            const double mass=prior*ratio;
            auto& arc=aggregate[{fact.destination,fact.observed,fact.onset,fact.offset}];arc.probability+=mass;arc.value+=mass*value;
            arc.dispersion+=mass*static_cast<double>(batch.squares/batch.count);
            arc.prior_probability+=prior;arc.prior_value+=prior*value;
            if(!arc.witness || mass>arc.witness_weight){arc.witness=batch.witness;arc.game=slice.game;arc.witness_weight=mass;}
            if(arc.last_game!=slice.game){arc.last_game=slice.game;++arc.matches;if(personal)++arc.named;}
        }
    }
    result.arcs.reserve(aggregate.size());
    for(auto& [destination,arc]:aggregate){pulse();arc.value/=arc.probability;arc.prior_value/=arc.prior_probability;
        arc.dispersion=std::sqrt(std::max(0.,arc.dispersion/arc.probability-arc.value*arc.value));
        arc.context_level=level;arc.visible=result.visible;arc.joint_matches=slices.size();arc.joint_named=named;
        result.arcs.push_back(arc);}
    return result;
}

struct OutOfBudget {};
BattleResponsePolicy responses_to(const Memory& memory,const BattlePercept& state,MoveId command,
        const BattleForecast& base,const std::string& opponent,Pulse& pulse,const CommandSequence* inputs=nullptr){
    BattleResponsePolicy out;out.command=command;out.replies=base.moves;out.unknown_mass=base.unknown_mass;
    std::map<std::size_t,detail::BattleSourceCounts<Histogram>> found;
    for(const auto* bucket:{memory.timeline(state),memory.transitions(state),memory.area(state)}){
        if(!bucket)continue;
        found.clear();
        for(auto it=bucket->joints.lower_bound({command,0});it!=bucket->joints.end() && it->first.first==command;++it){
            for(const auto& source:it->second){
                pulse();
                for(unsigned lane=0;lane<2;++lane){
                    const auto mask=1u<<lane;if(!(source.lanes&mask))continue;
                    const auto& group=source.get(mask);auto samples=group.samples;
                    if(inputs){
                        auto physical=group.physical.find(*inputs);if(physical==group.physical.end())continue;
                        samples=physical->second.samples;
                    }
                    found[source.game].record(lane,[&](Histogram& h){h.samples+=samples;h.counts[it->first.second]+=samples;});
                }
            }
        }
        if(!found.empty())break;
    }
    out.independent_matches=found.size();
    if(found.empty())return out;
    std::size_t named=0;
    for(const auto& [id,source]:found)named+=(memory.games[id]->matching_lanes(opponent)&source.lanes)!=0;
    const auto others=found.size()-named;
    const double personal=named_weight(named,others);
    const double reliability=double(found.size())/(4.+double(found.size()));
    std::map<MoveId,double> marginal;double within_entropy=0.;
    for(const auto& [id,source]:found){
        pulse();const auto wanted=memory.games[id]->matching_lanes(opponent);const auto& group=source.get(wanted);
        const double w=(wanted&source.lanes)?personal/named:(1.-personal)/others;
        for(const auto& [reply,count]:group.counts){
            pulse();const double p=double(count)/group.samples;
            marginal[reply]+=w*p;within_entropy-=w*p*std::log(p);
        }
    }
    double entropy=0.;
    for(const auto& entry:marginal)if(entry.second>0.)entropy-=entry.second*std::log(entry.second);
    out.information_gain=reliability*std::max(0.,entropy-within_entropy);
    double known=0.;
    for(auto& reply:out.replies){
        pulse();reply.probability=detail::battle_probability((1.-reliability)*reply.probability+reliability*marginal[reply.move]);
        known+=reply.probability;
    }
    std::sort(out.replies.begin(),out.replies.end(),[](const auto& a,const auto& b){
        return a.probability!=b.probability?a.probability>b.probability:a.move<b.move;
    });
    out.unknown_mass=std::clamp(1.-known,0.,1.);return out;
}
void refine_physical_response(BattleResponsePolicy& policy,const Memory& memory,const BattleQuery& query,
                              const BattlePercept& state,Pulse& pulse){
    const auto sequence=query.physical_inputs.find(policy.command);
    if(sequence==query.physical_inputs.end() || sequence->second.empty())return;
    BattleForecast prior;prior.moves=policy.replies;prior.unknown_mass=policy.unknown_mass;
    auto refined=responses_to(memory,state,policy.command,prior,target_player(query),pulse,&sequence->second);
    if(!refined.independent_matches)return;
    policy.replies=std::move(refined.replies);policy.unknown_mass=refined.unknown_mass;
    policy.physical_matches=refined.independent_matches;
}
void fuse_model_response(BattleResponsePolicy& base,const BattleModelOutput& model){
    double mass=0.;
    std::map<MoveId,double> predicted;
    for(const auto& p:model.replies)if(p.command==base.command){predicted.emplace(p.reply,p.mass);mass+=p.mass;}
    if(mass==0.)return;
    const double unidentified=std::max(0.,1.-mass);
    for(auto& r:base.replies){
        r.probability*=unidentified;
        auto p=predicted.find(r.move);if(p!=predicted.end())r.probability+=p->second;
    }
    base.unknown_mass*=unidentified;
    std::stable_sort(base.replies.begin(),base.replies.end(),[](auto a,auto b){return a.probability>b.probability;});
}
const BattleResponsePolicy& condition_followup(const BattleResponsePolicy& base,const std::vector<BattleFollowupReply>& rows,
                                               BattleResponsePolicy& adjusted,Pulse& pulse){
    auto first=std::lower_bound(rows.begin(),rows.end(),base.command,[](const auto& row,MoveId command){return row.command<command;});
    if(first==rows.end() || first->command!=base.command)return base;
    auto end=std::upper_bound(first,rows.end(),base.command,[](MoveId command,const auto& row){return command<row.command;});
    adjusted=base;
    adjusted.followup_matches=first->matches;
    // Four prior-match equivalents, as in the single-window response estimator. A missing legal reply keeps its prior share.
    const double prior=4.,denominator=prior+double(first->matches);
    double known=0.;
    for(auto& reply:adjusted.replies){
        pulse();
        auto entry=std::lower_bound(first,end,reply.move,[](const auto& row,MoveId move){return row.reply<move;});
        const auto weight=entry!=end && entry->reply==reply.move?entry->match_weight:0.;
        reply.probability=detail::battle_probability((prior*reply.probability+weight)/denominator);
        known+=reply.probability;
    }
    std::sort(adjusted.replies.begin(),adjusted.replies.end(),[&](const auto& a,const auto& b){
        pulse();
        return a.probability!=b.probability?a.probability>b.probability:a.move<b.move;
    });
    adjusted.unknown_mass=std::clamp(1.-known,0.,1.);
    return adjusted;
}
struct RootOnset {
    double probability{};
    std::map<unsigned,double> timing;
    std::set<std::size_t> games, visible_games,named_games;
    std::size_t model_support{},model_named{};
    std::size_t corrections{};
};
BattleForecast unknown_replies(const std::vector<MoveId>& legal){
    BattleForecast result;
    for(auto move:legal)result.moves.push_back({move,0.});
    return result;
}
using RootOnsets=std::map<ExactMove,RootOnset>;
struct Search {
    const Memory& memory;const BattleQuery& query;const Calibration& calibration;const BattleReasoningLimits& limits;
    Pulse& pulse;std::size_t calls{};bool frontier{};
    using Context=std::tuple<Key,std::optional<std::uint64_t>,MoveId,std::optional<std::uint32_t>>;
    static Context context(const BattlePercept& p){return {key(p),p.temporal_key,p.foe_action,p.foe_action_frame};}
    std::map<std::tuple<Context,Joint,bool>,JointPrediction> transitions;
    std::map<std::tuple<Context,History,std::vector<MoveId>>,BattleForecast> forecasts;
    std::map<std::tuple<Context,History,std::vector<MoveId>,std::vector<MoveId>>,OpponentIntentForecast> future_intents;
    std::map<std::tuple<Context,History,MoveId,std::vector<MoveId>,bool>,BattleResponsePolicy> responses;
    const OpponentIntentForecast* root_intent{};
    BattleReasoning* layer{};
    std::map<MoveId,std::vector<BattleBranch>> previews;

    std::pair<const std::vector<MoveId>&,const std::vector<MoveId>&> next_menus(const BattleWorldOutcome& incoming) const {
        const auto& state=incoming.next.percept;
        const auto* bucket=memory.timeline(state);
        if(!bucket)bucket=memory.transitions(state);
        if(!bucket && limits.coarse_transitions)bucket=memory.area(state);
        return {incoming.own_legal_complete || !incoming.next_own.empty() || !bucket?incoming.next_own:bucket->own,
                incoming.enemy_legal_complete || !incoming.next_enemy.empty() || !bucket?incoming.next_enemy:bucket->enemy};
    }
    void collect_previews(BattleReasoning& result) const {
        for(const auto& [command,branches]:previews)
            result.likely_successors.insert(result.likely_successors.end(),branches.begin(),branches.end());
    }

    struct Edge {
        BattleWorldOutcome outcome;
        double raw_probability{},raw_utility{};
        std::size_t named{};
        bool exact_visible{};
        std::uint64_t witness_detail{};
        double payoff_radius{};
    };

    std::vector<Edge> world_edges(const BattleWorldState& position,Joint pair,const JointPrediction& experience,const CommandSequence* inputs){
        BattleWorldPrediction modeled;
        if(query.world){
            auto request=position;if(inputs)request.command_inputs=*inputs;
            modeled=query.world->predict(request,pair.first,pair.second,pulse.check);
        }
        if(query.world_confidence_gate){
            auto& outcomes=modeled.outcomes;
            outcomes.erase(std::remove_if(outcomes.begin(),outcomes.end(),[&](const auto& outcome){
                if(outcome.evidence.source==BattleWorldSource::rule || (outcome.evidence.vs_persistence &&
                   outcome.evidence.vs_persistence->qualifies()))return false;
                modeled.unknown_mass+=outcome.probability;return true;
            }),outcomes.end());
            modeled.unknown_mass=std::min(1.,modeled.unknown_mass);
        }
        if(experience.physical_sequence_matched && !query.world_confidence_gate){
            // Specific recorded inputs take precedence over a family-wide learned estimate.
            // Rules and actually sequence-conditioned predictions retain their original shares.
            auto& entries=modeled.outcomes;
            entries.erase(std::remove_if(entries.begin(),entries.end(),[&](const auto& outcome){
                pulse();
                if(outcome.evidence.source!=BattleWorldSource::learned || outcome.evidence.physical_sequence_matched)return false;
                modeled.unknown_mass+=outcome.probability;return true;
            }),entries.end());
            modeled.unknown_mass=std::min(1.,modeled.unknown_mass);
        }
        const auto residual=BattleWorldModel::remainder(modeled,pulse.check);
        std::vector<Edge> edges;edges.reserve(modeled.outcomes.size()+experience.arcs.size());
        const auto reliability=calibration.world_reliability(position.percept.coarse,pair,inputs);
        for(auto& outcome:modeled.outcomes){
            pulse();const auto raw=outcome.probability;
            // Transfer only witnessed, situation-specific onset corrections to learned trajectories.
            // A complete rules branch already accounts for its own certified probabilities.
            if(outcome.evidence.source==BattleWorldSource::learned && outcome.onset.observed){
                auto it=experience.labels.find(outcome.onset.action);
                if(it!=experience.labels.end())outcome.probability*=it->second.factor(outcome.onset.offset);
                if(outcome.onset.action && (it==experience.labels.end() || !it->second.timing.count(outcome.onset.offset)))
                    outcome.probability*=calibration.timing_confidence(position.percept,pair.first,outcome.onset.offset,inputs);
            }
            if(outcome.evidence.source!=BattleWorldSource::rule)outcome.probability*=reliability;
            const auto u=outcome.utility;
            const bool personal=same_player(outcome.evidence.source_opponent,target_player(query));
            const auto radius=outcome.evidence.source==BattleWorldSource::rule?outcome.bounds.utility_absolute:
                outcome.bounds.loo_utility_max.value_or(outcome.bounds.utility_absolute);
            edges.push_back({std::move(outcome),raw,u,std::size_t(personal),false,position.percept.detail,radius});
        }
        double eligible_prior=0.;
        for(const auto& arc:experience.arcs){
            pulse();const auto& row=*arc.witness;
            if(residual.allows(battle_world_event(row.before,row.after,row.terminal,row.onset)))eligible_prior+=arc.prior_probability;
        }
        const double scale=eligible_prior>0. && !position.rule_state && !query.world_confidence_gate?std::min(1.,residual.mass/eligible_prior):0.;
        if(scale>0.)for(const auto& arc:experience.arcs){
            pulse();const auto& row=*arc.witness;
            const auto event=battle_world_event(row.before,row.after,row.terminal,row.onset);
            if(!residual.allows(event))continue;
            BattleWorldOutcome out;out.probability=scale*arc.probability*reliability;out.utility=arc.value;
            out.terminal=row.terminal;out.updates=static_cast<unsigned>(memory.window_updates);out.onset=row.onset;
            if(position.tick>(std::numeric_limits<std::uint64_t>::max)()-out.updates)continue;
            out.next={row.after,position.tick+out.updates,{},{}};
            if(query.strategic_play){
                const auto& start=position.percept;auto& next=out.next.percept;
                next.temporal_key.reset();
                next.self_known&=start.self_known&row.before.self_known;
                next.foe_known&=start.foe_known&row.before.foe_known;
                if(!battle_knows(next.self_known,BattleField::action_frame) || !start.self_action_frame ||
                   start.self_action!=row.before.self_action || start.self_action_frame!=row.before.self_action_frame)next.self_action_frame.reset();
                if(!battle_knows(next.foe_known,BattleField::action_frame) || !start.foe_action_frame ||
                   start.foe_action!=row.before.foe_action || start.foe_action_frame!=row.before.foe_action_frame)next.foe_action_frame.reset();
                const auto apply_delta=[](double now,double after,double before){return std::clamp(now+(after-before),0.,1.);};
                next.self_hp=apply_delta(start.self_hp,next.self_hp,row.before.self_hp);
                next.foe_hp=apply_delta(start.foe_hp,next.foe_hp,row.before.foe_hp);
                next.self_resource=apply_delta(start.self_resource,next.self_resource,row.before.self_resource);
                next.foe_resource=apply_delta(start.foe_resource,next.foe_resource,row.before.foe_resource);
                if(start.positions && row.before.positions && next.positions){
                    for(std::size_t i=0;i<4;++i)(*next.positions)[i]=(*start.positions)[i]+((*next.positions)[i]-(*row.before.positions)[i]);
                    next.distance=std::abs((*next.positions)[2]-(*next.positions)[0]);
                    next.height=(*next.positions)[3]-(*next.positions)[1];
                    next.self_air=(*next.positions)[1]>.001;next.foe_air=(*next.positions)[3]>.001;
                    next.self_corner=(*next.positions)[0]<.10 || (*next.positions)[0]>.90;
                    next.foe_corner=(*next.positions)[2]<.10 || (*next.positions)[2]>.90;
                }else{
                    next.positions.reset();
                    next.distance=std::max(0.,start.distance+row.after.distance-row.before.distance);
                    next.height=start.height+row.after.height-row.before.height;
                }
                refresh_battle_keys(next);
                const auto observed=measured_battle_exchange(row.before,row.after),projected=measured_battle_exchange(start,next);
                if(observed && projected)out.utility=std::clamp(out.utility+*projected-*observed,-1.,1.);
            }
            out.event=event;
            const auto& game=*memory.games[arc.game];
            out.evidence={BattleWorldSource::observation,"observed-transition",game.id,game.opponent(game.lane(row)),row.round,row.tick,
                          arc.matches,0,arc.context_level};
            out.evidence.physical_sequence_matched=experience.physical_sequence_matched;
            // A support penalty and the observed spread are planning uncertainty, never a certified error bound.
            const auto radius=std::min(2.,arc.dispersion+1./std::sqrt(1.+static_cast<double>(arc.matches)));
            edges.push_back({std::move(out),scale*arc.prior_probability,arc.prior_value,arc.named,arc.visible,row.before.detail,radius});
        }
        double base=0.,adjusted=0.;
        for(const auto& edge:edges)if(edge.outcome.evidence.source!=BattleWorldSource::rule){
            base+=edge.raw_probability;adjusted+=edge.outcome.probability;
        }
        if(adjusted>base)for(auto& edge:edges)if(edge.outcome.evidence.source!=BattleWorldSource::rule)
            edge.outcome.probability*=base/adjusted;
        return edges;
    }

    ValueRange joint(const BattleWorldState& position,History h,MoveId command,MoveProbability reply,double factual_probability,std::size_t followup_matches,unsigned remaining,
                     const std::vector<MoveId>& own_history,
                     unsigned ply,std::optional<std::size_t> parent,RootOnsets* root_onsets,detail::BattleProjections& projections){
        const auto& state=position.percept;
        if(calls==limits.joint_evaluations)throw OutOfBudget{};
        ++calls;if(pulse.check)pulse.check();
        if(!query.world_rollouts){++layer->unknown_joints;return {};}
        const Joint pair{command,reply.move};
        const auto physical=query.physical_inputs.find(command);
        const CommandSequence* inputs=ply==1 && physical!=query.physical_inputs.end() && !physical->second.empty()?&physical->second:nullptr;
        auto [cached,fresh]=transitions.try_emplace(std::make_tuple(context(state),pair,inputs!=nullptr));
        if(fresh)cached->second=retrieve(memory,state,pair,target_player(query),limits,calibration,inputs,pulse);
        const auto& prediction=cached->second;
        if(root_onsets && !query.world){
            for(const auto& [move,evidence]:prediction.labels){
                pulse();auto& total=(*root_onsets)[move];const double weight=factual_probability*evidence.ratio;
                if(!move)total.probability+=weight*evidence.mass;
                for(const auto& [offset,bin]:evidence.timing){
                    pulse();const double p=weight*bin.mass*bin.ratio;
                    total.timing[offset]+=p;total.probability+=p;
                }
                for(auto [game,named]:evidence.games){
                    pulse();total.games.insert(game);
                    if(named)total.named_games.insert(game);
                    if(prediction.visible)total.visible_games.insert(game);
                }
                total.corrections+=evidence.corrections;
            }
        }
        const auto edges=world_edges(position,pair,prediction,inputs);
        if(edges.empty()){++layer->unknown_joints;return {};}
        detail::WeightedResults sum;
        const auto correction=calibration.payoff(state.coarse,pair,inputs);
        const double adjustment=correction.errors/(2.+correction.weight);
        const auto goals=query.objectives.value_or(battle_objectives(state,layer->forecast.recent_error));
        double known=0.,prior_known=0.,empirical=0.,predicted=0.;bool adjustable=false;
        bool certified=true;double rule_min=1.,rule_max=-1.;
        std::size_t support=0,named=0;unsigned level=0;
        if(!prediction.arcs.empty()){
            support=prediction.arcs.front().joint_matches;named=prediction.arcs.front().joint_named;
            level=prediction.arcs.front().context_level;
        }
        for(const auto& edge:edges){
            pulse();const auto& out=edge.outcome;const double mass=out.probability;
            if(mass<=0.)continue;
            if(root_onsets && query.world && out.onset.observed){
                auto& total=(*root_onsets)[out.onset.action];const auto weight=factual_probability*mass;
                total.probability+=weight;
                if(out.onset.action)total.timing[out.onset.offset]+=weight;
                total.model_support=std::max(total.model_support,out.evidence.matches);
                total.model_named=std::max(total.model_named,edge.named);
                if(auto evidence=prediction.labels.find(out.onset.action);evidence!=prediction.labels.end()){
                    total.corrections=std::max(total.corrections,evidence->second.corrections);
                    for(auto [g,personal]:evidence->second.games){
                        pulse();total.games.insert(g);if(personal)total.named_games.insert(g);if(prediction.visible)total.visible_games.insert(g);
                    }
                }
            }
            if(out.evidence.source==BattleWorldSource::observation)++layer->observed_branches;
            else ++layer->modeled_branches;
            const auto& next=out.next.percept;
            const bool may_adjust=!out.terminal && out.evidence.source!=BattleWorldSource::rule;
            const double health_value=std::clamp(out.utility+(may_adjust?adjustment:0.),-1.,1.);
            double value=health_value;
            if(query.strategic_play && battle_knows(state.self_known&state.foe_known&next.self_known&next.foe_known,BattleField::resource)){
                const double change=(next.self_resource-state.self_resource)-(next.foe_resource-state.foe_resource);
                value=std::clamp(value+goals.resource_value*change,-1.,1.);
            }
            if(ply==1){known+=mass;prior_known+=edge.raw_probability;empirical+=edge.raw_probability*edge.raw_utility;
                predicted+=mass*health_value;adjustable|=may_adjust;support=std::max(support,out.evidence.matches);
                certified=certified && out.evidence.source==BattleWorldSource::rule && (!inputs || out.evidence.physical_sequence_matched);
                rule_min=std::min(rule_min,std::max(-1.,out.utility-out.bounds.utility_absolute));
                rule_max=std::max(rule_max,std::min(1.,out.utility+out.bounds.utility_absolute));}
            std::optional<std::size_t> trace;
            const bool keep=layer->branches.size()<limits.trace_limit;
            std::vector<BattleBranch>* retained=nullptr;
            if(ply==1 && !out.terminal && limits.successors_per_command && out.updates==memory.window_updates)
                retained=&previews[command];
            auto priority=[](const BattleBranch& b){
                return std::make_pair((b.reply_probability-b.planning_only_probability)*b.outcome_probability,
                                      b.reply_probability*b.outcome_probability);
            };
            const auto rank=std::make_pair(factual_probability*mass,reply.probability*mass);
            const bool top=retained && (retained->size()<limits.successors_per_command || rank>priority(retained->back()));
            if(keep || top){
                BattleBranch b;b.ply=ply;b.coarse=state.coarse;b.detail=state.detail;
                b.next_coarse=next.coarse;b.next_detail=next.detail;b.command=command;b.reply=reply.move;
                b.reply_probability=reply.probability;b.outcome_probability=mass;b.uncalibrated_probability=edge.raw_probability;
                if(out.evidence.source==BattleWorldSource::observation)b.observed_outcome_probability=edge.raw_probability;
                b.planning_only_probability=std::max(0.,reply.probability-factual_probability);
                b.utility=out.utility;b.immediate_mean=health_value;b.terminal=out.terminal;b.matches=out.evidence.matches;
                b.named_matches=edge.named;b.source_match=out.evidence.source_match;b.source_opponent=out.evidence.source_opponent;
                b.recent_replies=h.moves();b.parent=parent;b.successor=next;b.context_level=out.evidence.context_level;
                b.source_detail=edge.witness_detail;b.source_round=out.evidence.source_round;b.source_tick=out.evidence.source_tick;
                b.onset=out.onset;b.conditioned_on_foe_action=edge.exact_visible;b.world_source=out.evidence.source;
                b.model_error=out.bounds;b.world_provider=out.evidence.provider;
                b.followup_matches=followup_matches;
                b.physical_sequence_matched=out.evidence.physical_sequence_matched;
                if(keep){trace=layer->branches.size();layer->branches.push_back(std::move(b));}
                if(top){
                    auto preview=keep?layer->branches.back():std::move(b);
                    const auto [own,enemy]=next_menus(out);
                    preview.continuation=BattleContinuationState{out.next.tick,out.next.view,out.next.rule_state,own,enemy,out.followup_replies};
                    auto where=std::find_if(retained->begin(),retained->end(),[&](const auto& old){return rank>priority(old);});
                    retained->insert(where,std::move(preview));
                    if(retained->size()>limits.successors_per_command)retained->pop_back();
                }
            }
            const BattleProjectedStep step{command,reply.move,out.onset,out.updates,out.evidence.source};
            projections.state(next,mass,step,out.terminal);
            ValueRange child{0.,0.,1.};
            if(!out.terminal){
                if(remaining>1){
                    detail::BattleProjections following;
                    child=descend(out,h.add(reply.move),own_history,remaining-1,ply+1,trace,following);
                    projections.add(following,mass,&step);
                }else frontier=true;
            }
            const double tail=double(remaining-1);
            const double radius=query.strategic_play?edge.payoff_radius:0.;
            sum.add(mass,{(std::max(-1.,value-radius)+tail*child.lower)/remaining,
                          (std::min(1.,value+radius)+tail*child.upper)/remaining,child.coverage});
        }
        if(ply==1 && known>0. && prior_known>0.){
            BattleImmediate measured{command,reply.move,predicted/known,empirical/prior_known,
                                     std::min(1.,known),support,named,adjustable?correction.count:0,level};
            if(certified && known>=1.-1e-10){measured.certified_minimum=rule_min;measured.certified_maximum=rule_max;}
            layer->immediate.push_back(std::move(measured));
        }
        return sum.finish();
    }

    ValueRange action(const BattleWorldState& position,History history,MoveId own,const BattleForecast& f,
                      unsigned d,unsigned ply,std::optional<std::size_t> parent,detail::BattleProjections& projections,
                      const OpponentIntentForecast* style,const std::vector<BattleFollowupReply>& followups,
                      const std::vector<MoveId>& previous_own,std::vector<BattleGameAction>* actions){
        const auto& state=position.percept;
        detail::WeightedResults backup;std::size_t used=0;
        RootOnsets onsets;
        const auto* replies=&f.moves;
        std::vector<MoveProbability> explored;
        double unidentified=0.;
        std::vector<MoveId> own_history;
        if(query.strategic_play && d>1){
            const auto keep=std::min<std::size_t>(previous_own.size(),15);
            own_history.assign(previous_own.end()-keep,previous_own.end());
            own_history.push_back(own);
        }
        BattleGameAction selected;selected.command=own;
        BattleResponsePolicy adjusted;
        if(query.strategic_play && !query.opponent_forecasting){
            explored=f.moves;
            for(auto& reply:explored)reply.probability=1./explored.size();
            unidentified=1.;replies=&explored;
            selected.response.command=own;selected.response.planning_only_mass=1.;
            selected.response.replies=f.moves;
        }else if(query.strategic_play){
            std::vector<MoveId> legal;legal.reserve(f.moves.size());for(auto reply:f.moves)legal.push_back(reply.move);
            auto [it,needs]=responses.try_emplace(std::make_tuple(context(state),history,own,std::move(legal),ply==1));
            if(needs){
                auto& policy=it->second;
                policy=responses_to(memory,state,own,f,target_player(query),pulse);
                if(style)for(const auto& intent:style->commands)if(intent.command==own){
                    policy.replies=intent_response(intent,policy.replies,pulse.check);
                    double sum=0.;for(const auto& reply:policy.replies)sum+=reply.probability;
                    policy.unknown_mass=std::clamp(1.-sum,0.,1.);
                    policy.information_gain=intent.information_gain+intent.unknown_mass*policy.information_gain;
                    policy.independent_matches=std::max(policy.independent_matches,intent.role_matches);
                    std::sort(policy.replies.begin(),policy.replies.end(),[](auto a,auto b){
                        return a.probability!=b.probability?a.probability>b.probability:a.move<b.move;
                    });
                    break;
                }
            }
            if(needs && ply==1)refine_physical_response(it->second,memory,query,state,pulse);
            const auto* conditioned=&condition_followup(it->second,followups,adjusted,pulse);
            if(ply==1 && query.opponent_forecasting && query.model && query.model->reply_head.calibrated()){
                if(conditioned!=&adjusted)adjusted=*conditioned;
                fuse_model_response(adjusted,*query.model);
                conditioned=&adjusted;
            }
            const auto& response=*conditioned;
            replies=&response.replies;
            if(actions)selected.response=response;
            if(query.world && !replies->empty() && response.unknown_mass>1e-12){
                unidentified=response.unknown_mass;
                explored=*replies;
                // Proposal mass only orders adversarial scenarios. It is never recorded as an observed frequency.
                for(auto& r:explored)r.probability+=unidentified/explored.size();
                if(actions)selected.response.planning_only_mass=unidentified;
                replies=&explored;
            }
        }
        double least=1.,most=-1.;
        for(auto reply:*replies){
            pulse();if(reply.probability<=0 || (limits.opponent_width && used==limits.opponent_width))break;
            ++used;
            detail::BattleProjections branch;
            const double known=std::max(0.,reply.probability-(unidentified>0.?unidentified/replies->size():0.));
            auto evaluated=joint(position,history,own,reply,known,adjusted.followup_matches,d,own_history,ply,parent,ply==1?&onsets:nullptr,branch);
            if(ply==1 && query.model && query.model->value_head.calibrated()){
                for(const auto& v:query.model->values)if(v.command==own && v.reply==reply.move){
                    const auto w=v.confidence*(1.-evaluated.coverage);
                    // The head covers the first window only. Later windows retain the full possible range.
                    evaluated.lower=(1.-w)*evaluated.lower+w*(v.lower-(d-1))/d;
                    evaluated.upper=(1.-w)*evaluated.upper+w*(v.upper+(d-1))/d;
                    evaluated.coverage+=w/d;
                    break;
                }
            }
            projections.add(branch,known);
            backup.add(known,evaluated);
            least=std::min(least,evaluated.lower);most=std::max(most,evaluated.upper);
            if(query.strategic_play && actions)
                selected.payoffs.push_back({reply.move,reply.probability,evaluated.lower,evaluated.upper,evaluated.coverage});
        }
        if(unidentified>0. && used==replies->size())backup.add(unidentified,{least,most,0.});
        if(ply==1){
            BattleOnsetForecast result;result.command=own;
            for(const auto& [move,total]:onsets){
                pulse();
                if(total.probability<=0.)continue;
                const auto named=total.named_games.size();
                const double assigned=total.probability;
                if(assigned<=0.)continue;
                BattleMoveGuess guess{move,assigned,0.,std::max(total.games.size(),total.model_support),
                                      std::max(named,total.model_named),total.corrections,total.visible_games.size()};
                for(const auto& [offset,p]:total.timing){
                    pulse();guess.offset_probabilities.emplace_back(offset,p);guess.mean_offset+=offset*p/assigned;
                }
                result.moves.push_back(std::move(guess));
                result.unknown_mass-=assigned;
            }
            result.unknown_mass=std::clamp(result.unknown_mass,0.,1.);
            if(query.opponent_forecasting && query.model && query.model->onset_head.calibrated()){
                double mass=0.;
                for(const auto& v:query.model->onsets)if(v.command==own)mass+=v.mass;
                const auto remaining=std::max(0.,1.-mass);
                for(auto& g:result.moves){
                    g.probability*=remaining;
                    for(auto& bin:g.offset_probabilities)bin.second*=remaining;
                }
                for(const auto& v:query.model->onsets)if(v.command==own && v.mass>0.){
                    auto it=std::find_if(result.moves.begin(),result.moves.end(),[&](auto& g){return g.action==v.action;});
                    if(it==result.moves.end()){result.moves.push_back({v.action});it=std::prev(result.moves.end());}
                    it->probability+=v.mass;
                    if(v.action){
                        auto& bins=it->offset_probabilities;
                        auto bin=std::lower_bound(bins.begin(),bins.end(),v.offset,[](auto& b,unsigned t){return b.first<t;});
                        if(bin==bins.end() || bin->first!=v.offset)bins.insert(bin,{v.offset,v.mass});
                        else bin->second+=v.mass;
                    }
                }
                for(auto& g:result.moves)if(g.probability>0.){
                    double sum=0.;for(auto& bin:g.offset_probabilities)sum+=bin.first*bin.second;
                    g.mean_offset=sum/g.probability;
                }
                result.unknown_mass*=remaining;
            }
            if(query.opponent_forecasting && query.empirical_onset_prior)
                query.empirical_onset_prior->fill(result,position.percept,target_player(query));
            layer->onsets.push_back(std::move(result));
        }
        if(query.strategic_play && actions)actions->push_back(std::move(selected));
        return backup.finish();
    }

    // Refine a factual root branch before the exhaustive second layer. Returns an
    // executable fallback policy at this endpoint; unseen replies keep their mass.
    bool refine(BattleReasoning& report,const BattleBranch& root,History history){
        if(!root.successor || !root.continuation || root.terminal)return false;
        const auto& next=*root.continuation;
        const double response=std::max(0.,root.reply_probability-root.planning_only_probability);
        const double mass=response*root.outcome_probability;
        if(mass<=0. || next.own.empty() || next.enemy.empty())return false;
        const auto& state=*root.successor;
        history=history.add(root.reply);
        auto [f,new_context]=forecasts.try_emplace(std::make_tuple(context(state),history,next.enemy));
        if(new_context)f->second=query.opponent_forecasting?forecast(memory,target_player(query),state,history,next.enemy,calibration,false,pulse):unknown_replies(next.enemy);
        auto allowed=[&](MoveId command){return std::find(next.own.begin(),next.own.end(),command)!=next.own.end();};
        MoveId command=allowed(root.command)?root.command:next.own.front();
        std::size_t support=0;
        for(const auto& row:next.followup_replies){
            pulse();
            if(allowed(row.command) && (row.matches>support || (row.matches==support && row.command==root.command))){
                command=row.command;support=row.matches;
            }
        }
        BattleReasoning witnesses;
        layer=&witnesses;
        detail::BattleProjections child;
        const auto value=action({state,next.tick,next.view,next.rule_state},history,command,f->second,1,2,{},child,
                                 nullptr,next.followup_replies,{},nullptr);
        if(value.coverage<=0.)return false;
        detail::BattleProjections projected;
        const BattleProjectedStep first{root.command,root.reply,root.onset,unsigned(memory.window_updates),root.world_source};
        projected.add(child,mass,&first);
        std::vector<BattleHorizonForecast> states;
        projected.publish(root.command,states);
        if(states.empty())return false;
        auto candidate=std::find_if(report.candidates.begin(),report.candidates.end(),
                                    [&](const auto& c){return c.command==root.command;});
        if(candidate==report.candidates.end())return false;
        if(!report.partial_continuations){
            for(auto& c:report.candidates){
                c.lower=c.immediate_lower-1.;c.upper=c.immediate_upper+1.;c.coverage=0.;
            }
            for(auto& a:report.game_actions)for(auto& p:a.payoffs){
                p.lower=(p.lower-1.)/2.;p.upper=(p.upper+1.)/2.;p.coverage=0.;
            }
            report.branches.clear();
            report.shallow_choice=report.choice;report.partial_continuations=true;report.depth=2;
        }
        // The first window is already backed up over every evaluated reply. Add only
        // this continuation's probability; every other outcome may lose or gain one.
        candidate->lower+=mass*(1.+value.lower);candidate->upper-=mass*(1.-value.upper);
        candidate->coverage+=mass*value.coverage;
        for(auto& a:report.game_actions)if(a.command==root.command)for(auto& p:a.payoffs)if(p.reply==root.reply){
            // Factual mass excludes adverse scenarios introduced to test robustness.
            const double weight=mass/p.probability;
            p.lower+=weight*(1.+value.lower)/2.;p.upper-=weight*(1.-value.upper)/2.;
            p.coverage+=weight*value.coverage;
        }
        report.states.insert(report.states.end(),std::make_move_iterator(states.begin()),std::make_move_iterator(states.end()));
        if(report.branches.size()<limits.trace_limit){
            const auto parent=report.branches.size();
            report.branches.push_back(root);
            report.branches.back().continuation_fallback=command;
            for(auto& b:witnesses.branches){
                if(report.branches.size()==limits.trace_limit)break;
                b.parent=parent;report.branches.push_back(std::move(b));
            }
        }
        report.joint_evaluations=calls;report.observed_branches+=witnesses.observed_branches;
        report.modeled_branches+=witnesses.modeled_branches;
        report.unknown_joints+=witnesses.unknown_joints;
        return true;
    }

    ValueRange descend(const BattleWorldOutcome& incoming,History h,const std::vector<MoveId>& previous_own,unsigned d,unsigned ply,
                       std::optional<std::size_t> parent,detail::BattleProjections& projections){
        const auto& position=incoming.next;const auto& state=position.percept;
        const auto [own,enemy]=next_menus(incoming);
        if(own.empty() || enemy.empty())return {};
        // Legality can differ even at the same public phase (e.g. cancel windows or expiring entities).
        auto [it,fresh]=forecasts.try_emplace(std::make_tuple(context(state),h,enemy));
        if(fresh)it->second=query.opponent_forecasting?forecast(memory,target_player(query),state,h,enemy,calibration,false,pulse):unknown_replies(enemy);
        const OpponentIntentForecast* style=nullptr;
        if(query.strategic_play && query.opponent_forecasting){
            auto [entry,new_context]=future_intents.try_emplace(std::make_tuple(context(state),h,own,enemy));
            if(new_context){
                auto hypothetical=query;hypothetical.percept=state;hypothetical.recent_replies=h.moves();
                hypothetical.tick=position.tick;hypothetical.public_view=position.view;hypothetical.rule_state=position.rule_state;
                hypothetical.own=own;hypothetical.enemy=enemy;
                entry->second=memory.policy_memory->predict(hypothetical,pulse.check);
            }
            style=&entry->second;
        }
        if(own.size()==1){
            if(parent && query.strategic_play)layer->branches[*parent].continuation_fallback=own.front();
            return action(position,h,own.front(),it->second,d,ply,parent,projections,style,incoming.followup_replies,previous_own,nullptr);
        }
        struct ContinuationValue {ValueRange value;detail::BattleProjections projections;};
        std::map<MoveId,ContinuationValue> continuations;
        std::vector<BattleGameAction> actions;
        MoveId incumbent=own.front();
        ValueRange best{};bool have=false;double possible_upper=-1.;
        for(auto self:own){
            pulse();detail::BattleProjections next;
            const auto candidate=action(position,h,self,it->second,d,ply,parent,next,style,incoming.followup_replies,previous_own,&actions);
            possible_upper=std::max(possible_upper,candidate.upper);
            if(!have || candidate.lower>best.lower || (candidate.lower==best.lower && candidate.coverage>best.coverage)){
                best=candidate;have=true;incumbent=self;
                if(!query.strategic_play)projections=std::move(next);
            }
            if(query.strategic_play)continuations.emplace(self,ContinuationValue{candidate,std::move(next)});
        }
        if(query.strategic_play){
            const auto goals=query.objectives.value_or(battle_objectives(state,it->second.recent_error));
            auto policy=solve_battle_game(actions,incumbent,goals,previous_own,query.selection_seed,pulse.check);
            if(!policy.mixture.empty()){
                detail::WeightedResults backup;
                for(const auto& move:policy.mixture){
                    pulse();if(move.probability<=0.)continue;
                    const auto& candidate=continuations.at(move.command);
                    backup.add(move.probability,candidate.value);
                    projections.add(candidate.projections,move.probability);
                }
                if(parent)layer->branches[*parent].continuation_mixture=std::move(policy.mixture);
                return backup.finish();
            }
            projections=std::move(continuations.at(incumbent).projections);
            if(parent)layer->branches[*parent].continuation_fallback=incumbent;
            return best;
        }
        // An incompletely observed future alternative can still beat the
        // verified continuation. Keep its upper bound when backing up a choice.
        best.upper=possible_upper;
        return best;
    }
};
} // namespace

struct BattleReasoner::Impl {
    struct TrainingIndexes {
        explicit TrainingIndexes(unsigned updates):intents(OpponentIntentConfig{updates}),window(updates){}
        ActionOptionModel options;
        OpponentIntentModel intents;
        unsigned window;
        void add(const Match& game){
            auto stages=option_stages(game.rows,window);
            if(!stages.rows.empty())options.observe_match(game.id,true,stages.rows);
            intents.observe_match(game,true);
        }
    };
    explicit Impl(std::size_t updates):window(updates){}
    std::size_t window{};
    std::mutex mutex,builders;
    std::string schema;
    std::map<std::string,std::shared_ptr<const Match>> games;
    std::unique_ptr<TrainingIndexes> indexes;
    TrainingIndexes& learning(){
        if(!indexes){
            auto prepared=std::make_unique<TrainingIndexes>(static_cast<unsigned>(window));
            for(const auto& item:games)prepared->add(*item.second);
            indexes=std::move(prepared);
        }
        return *indexes;
    }
    std::shared_ptr<const Snapshot> snapshot;
};
struct BattleReasoner::Snapshot::Data : Memory {
    mutable std::once_flag build_onset_prior;
    mutable std::shared_ptr<const BattleOnsetPrior> onset_prior;
    mutable std::once_flag build_learned;
    mutable std::shared_ptr<const LearnedBattleWorld> learned;
    mutable std::once_flag build_world;
    mutable std::shared_ptr<const BattleWorldModel> world;
    mutable std::once_flag build_gated_world;
    mutable std::shared_ptr<const BattleWorldModel> gated_world;
    mutable std::shared_ptr<const ActionOptionModel::Snapshot> options;
};
std::optional<BattlePrefixEvidence> BattleOnsetForecast::assess_prefix(const BattleOnset& observed,unsigned elapsed) const {
    if(!elapsed || !observed.observed || (observed.action && observed.offset!=elapsed))return {};
    double known=0.,later=0.,arrivals=0.,actual=0.;
    for(const auto& move:moves){
        if(!move.action){known+=move.probability;later+=move.probability;continue;}
        for(const auto& [offset,p]:move.offset_probabilities){
            known+=p;
            if(offset>elapsed)later+=p;
            if(offset==elapsed){arrivals+=p;if(move.action==observed.action)actual+=p;}
        }
    }
    if(!observed.action)actual=later;
    const double risk=later+arrivals;
    if(known<=0. || risk<=0.)return {};
    // Unknown trajectories might all support the observed event and survive the previous updates.
    // Count tied or less probable outcomes so a diffuse forecast does not interrupt on every reply.
    const double unknown=std::clamp(std::max(unknown_mass,1.-known),0.,1.);
    const double threshold=actual+unknown+1e-12;
    double tail=later<=threshold?later:0.;
    for(const auto& move:moves){
        const auto& times=move.offset_probabilities;
        const auto bin=std::lower_bound(times.begin(),times.end(),elapsed,[](const auto& entry,unsigned t){return entry.first<t;});
        if(bin!=times.end() && bin->first==elapsed && bin->second<=threshold)tail+=bin->second;
    }
    const double before=risk+unknown;
    return BattlePrefixEvidence{elapsed,observed.action,risk,unknown,std::clamp((actual+unknown)/before,0.,1.),
                                std::clamp((tail+unknown)/before,0.,1.)};
}
BattleReasoner::BattleReasoner(std::size_t updates,std::string schema):impl_(nullptr){
    if(!updates || updates>(std::numeric_limits<unsigned>::max)())throw std::invalid_argument("invalid battle observation horizon");
    impl_=std::make_unique<Impl>(updates);
    if(!schema.empty())bind_schema(schema);
}
BattleReasoner::~BattleReasoner()=default;
std::size_t BattleReasoner::window_updates() const noexcept{return impl_->window;}
void BattleReasoner::bind_schema(const std::string& schema){
    if(!identifier(schema))throw std::invalid_argument("missing public game vocabulary and rules schema");
    std::lock_guard lock(impl_->mutex);
    if(!impl_->schema.empty() && impl_->schema!=schema)
        throw std::invalid_argument("cannot merge different observation and action vocabularies");
    impl_->schema=schema;
}

bool BattleReasoner::observe_match(const std::string& id,const std::string& opponent,bool complete,
                                   const std::vector<BattleExperience>& rows){
    if(!complete || rows.empty())return false;
    return observe_match({id,opponent,rows},complete);
}
bool BattleReasoner::observe_match(BattleMatch source,bool complete){
    const auto& id=source.id;const auto& opponent=source.opponent_id;const auto& rows=source.rows;
    if(!complete || rows.empty())return false;
    if(!identifier(id) || (!opponent.empty() && !identifier(opponent)) || !source.valid_seats() ||
       (!source.self_player_id.empty() && !identifier(source.self_player_id)))throw std::invalid_argument("invalid battle identities");
    for(const auto& r:rows){
        validate_percept(r.before);validate_percept(r.after);validate_onset(r.onset,impl_->window);
        if(!factual_battle_origin(r.origin))
            throw std::invalid_argument("only factual battle windows can train the model");
        if(!r.applied_inputs.empty() && r.applied_inputs.size()!=impl_->window)
            throw std::invalid_argument("incomplete physical input window");
        if(!std::isfinite(r.utility) || r.utility < -1. || r.utility > 1.)throw std::invalid_argument("invalid battle exchange");
    }
    auto game=std::make_shared<const Match>(std::move(source));
    std::shared_ptr<const Match> existing;
    {
        std::lock_guard lock(impl_->mutex);auto it=impl_->games.find(game->id);
        if(it==impl_->games.end()){
            try{
                impl_->learning().add(*game);
                impl_->games.emplace(game->id,game);return true;
            }catch(...){
                // Existing snapshots own their immutable source indexes. Rebuild a failed unpublished
                // transaction only from complete, authoritative records on the next access.
                impl_->indexes.reset();throw;
            }
        }
        existing=it->second;
    }
    if(existing->opponent_id==game->opponent_id && existing->controlled_seat==game->controlled_seat &&
       existing->self_player_id==game->self_player_id &&
       std::equal(game->rows.begin(),game->rows.end(),existing->rows.begin(),existing->rows.end(),same))return false;
    throw std::invalid_argument("conflicting evidence for a completed battle");
}
BattleReasoner::Snapshot::Snapshot(std::shared_ptr<const Data> data):data_(std::move(data)){}
std::size_t BattleReasoner::Snapshot::match_count() const noexcept {return data_->games.size();}
std::size_t BattleReasoner::Snapshot::window_updates() const noexcept {return data_->window_updates;}
std::shared_ptr<const ActionOptionModel::Snapshot> BattleReasoner::Snapshot::action_options() const {
    return data_->options;
}
std::shared_ptr<const BattleOnsetPrior> BattleReasoner::Snapshot::empirical_onset_prior() const {
    std::call_once(data_->build_onset_prior,[&]{
        data_->onset_prior=std::make_shared<const BattleOnsetPrior>(data_->games,data_->window_updates);
    });
    return data_->onset_prior;
}
std::shared_ptr<const LearnedBattleWorld> BattleReasoner::Snapshot::learned_world() const {
    std::call_once(data_->build_learned,[&]{
        std::vector<BattleMatch> matches;matches.reserve(data_->games.size());
        for(const auto& game:data_->games)matches.push_back(*game);
        data_->learned=std::make_shared<LearnedBattleWorld>(matches,static_cast<unsigned>(data_->window_updates));
    });
    return data_->learned;
}
std::shared_ptr<const BattleWorldModel> BattleReasoner::Snapshot::world_model(bool persistence_gate) const {
    if(persistence_gate){
        std::call_once(data_->build_gated_world,[&]{
            std::vector<BattleMatch> matches;
            for(const auto& game:data_->games)matches.push_back(*game);
            auto learned=std::make_shared<LearnedBattleWorld>(matches,static_cast<unsigned>(data_->window_updates),2,BattleWorldCheckpoint{},true);
            data_->gated_world=std::make_shared<const BattleWorldModel>(
                std::vector<std::shared_ptr<const BattleWorldProvider>>{std::move(learned)});
        });
        return data_->gated_world;
    }
    std::call_once(data_->build_world,[&]{
        std::vector<std::shared_ptr<const BattleWorldProvider>> dynamics;
        dynamics.push_back(learned_world());
        data_->world=std::make_shared<const BattleWorldModel>(std::move(dynamics));
    });
    return data_->world;
}
std::shared_ptr<const BattleReasoner::Snapshot> BattleReasoner::freeze() const {
    {std::lock_guard lock(impl_->mutex);if(impl_->snapshot && impl_->snapshot->match_count()==impl_->games.size())return impl_->snapshot;}
    std::unique_lock builder(impl_->builders);auto data=std::make_shared<Snapshot::Data>();
    data->window_updates=impl_->window;
    {
        std::lock_guard lock(impl_->mutex);
        if(impl_->snapshot && impl_->snapshot->match_count()==impl_->games.size())return impl_->snapshot;
        data->games.reserve(impl_->games.size());for(const auto& item:impl_->games)data->games.push_back(item.second);
        const auto& indexes=impl_->learning();
        data->options=indexes.options.freeze();
        data->policy_memory=indexes.intents.freeze();
    }
    data->index();auto result=std::shared_ptr<const Snapshot>(new Snapshot(std::move(data)));
    std::shared_ptr<const Snapshot> old;
    {std::lock_guard lock(impl_->mutex);old=std::exchange(impl_->snapshot,result);}
    return result;
}
std::shared_ptr<const BattleReasoner::Snapshot> BattleReasoner::freeze_for_match(const std::string& id) const {
    if(!identifier(id))throw std::invalid_argument("missing match identity");
    const auto all=freeze();
    const auto& games=all->data_->games;
    const auto found=std::lower_bound(games.begin(),games.end(),id,[](const auto& game,const auto& wanted){return game->id<wanted;});
    if(found==games.end() || (*found)->id!=id)return all;
    auto filtered=std::make_shared<Snapshot::Data>();filtered->window_updates=impl_->window;
    Impl::TrainingIndexes learning(static_cast<unsigned>(impl_->window));
    for(const auto& game:games)if(game->id!=id){filtered->games.push_back(game);learning.add(*game);}
    filtered->options=learning.options.freeze();filtered->policy_memory=learning.intents.freeze();
    filtered->index();
    return std::shared_ptr<const Snapshot>(new Snapshot(std::move(filtered)));
}
BattleForecast BattleReasoner::Snapshot::predict(const BattleQuery& q,const Check& checkpoint) const {
    if(!q.opponent_id.empty() && !identifier(q.opponent_id))throw std::invalid_argument("invalid opponent ID");
    validate_percept(q.percept);if(checkpoint)checkpoint();Pulse pulse{checkpoint};Calibration calibration(q,pulse,data_->window_updates);
    const auto legal=legal_menu(q.enemy,pulse);
    return q.opponent_forecasting?forecast(*data_,target_player(q),q.percept,recent(q.recent_replies),legal,calibration,true,pulse):unknown_replies(legal);
}
BattleForecast BattleReasoner::Snapshot::predict_command(const BattleQuery& q,MoveId command,const Check& checkpoint) const {
    auto out=predict(q,checkpoint);
    if(!q.strategic_play || !q.opponent_forecasting)return out;
    validate_battle_followups(q.followup_replies,checkpoint);
    Pulse pulse{checkpoint};auto response=responses_to(*data_,q.percept,command,out,target_player(q),pulse);
    auto conditioned=q;conditioned.own={command};
    const auto intent=data_->policy_memory->predict(conditioned,checkpoint);
    if(!intent.commands.empty())response.replies=intent_response(intent.commands.front(),response.replies,checkpoint);
    refine_physical_response(response,*data_,q,q.percept,pulse);
    BattleResponsePolicy adjusted;
    const auto* final=&condition_followup(response,q.followup_replies,adjusted,pulse);
    if(q.model && q.model->reply_head.calibrated()){
        q.model->validate(q.own,q.enemy,static_cast<unsigned>(data_->window_updates));
        if(final!=&adjusted)adjusted=*final;
        fuse_model_response(adjusted,*q.model);final=&adjusted;
    }
    double mass=0.;for(const auto& p:final->replies){pulse();mass+=p.probability;}
    out.moves=(final==&response)?std::move(response.replies):std::move(adjusted.replies);
    out.unknown_mass=std::clamp(1.-mass,0.,1.);return out;
}
BattleReasoning BattleReasoner::Snapshot::think(const BattleQuery& q,BattleReasoningLimits limits,const Check& checkpoint,
                                               const std::function<void(const BattleReasoning&)>& publish) const {
    BattleReasoning result;
    think_into(result,q,limits,checkpoint,static_cast<bool>(publish),publish);
    return result;
}
void BattleReasoner::Snapshot::think_into(BattleReasoning& result,const BattleQuery& input,BattleReasoningLimits limits,
                                         const Check& checkpoint,bool retain_root_pair,
                                         const std::function<void(const BattleReasoning&)>& publish) const {
    std::optional<BattleQuery> composed;
    if(input.model){
        input.model->validate(input.own,input.enemy,static_cast<unsigned>(data_->window_updates));
        if(input.world_rollouts && input.model->world_head.calibrated() && input.model->world){
            composed=input;
            composed->world=input.world?input.world->with_fallback(input.model->world):
                std::make_shared<const BattleWorldModel>(std::vector<std::shared_ptr<const BattleWorldProvider>>{input.model->world});
        }
    }
    const auto& q=composed?*composed:input;
    if((!q.opponent_id.empty() && !identifier(q.opponent_id)) || !limits.depth || !limits.min_matches)throw std::invalid_argument("invalid battle search request");
    result={};result.choice=q.incumbent;
    validate_battle_followups(q.followup_replies,checkpoint);
    validate_percept(q.percept);if(checkpoint)checkpoint();Pulse pulse{checkpoint};Calibration calibration(q,pulse,data_->window_updates);
    auto own=legal_menu(q.own,pulse);const auto enemy=legal_menu(q.enemy,pulse);const auto h=recent(q.recent_replies);
    result.forecast=q.opponent_forecasting?forecast(*data_,target_player(q),q.percept,h,enemy,calibration,true,pulse):unknown_replies(enemy);
    if(!std::binary_search(own.begin(),own.end(),q.incumbent) || enemy.empty())return;
    Search search{*data_,q,calibration,limits,pulse};
    OpponentIntentForecast intent;
    if(q.strategic_play){
        if(q.opponent_forecasting){intent=data_->policy_memory->predict(q,checkpoint);search.root_intent=&intent;}
        auto original=std::find(own.begin(),own.end(),q.incumbent);
        std::rotate(own.begin(),original,original+1);
        if(q.model && q.model->policy_head.enabled()){
            std::map<MoveId,double> scores;
            for(auto p:q.model->policy)scores.emplace(p.move,p.probability);
            std::stable_sort(own.begin()+1,own.end(),[&](auto a,auto b){return scores[a]>scores[b];});
        }
        if(q.ordered_challenger && own.size()>1){
            auto next=std::find(own.begin()+1,own.end(),*q.ordered_challenger);
            if(next!=own.end())std::rotate(own.begin()+1,next,next+1);
        }
    }
    const auto opening=result.forecast;
    std::map<MoveId,ValueRange> immediate;
    for(unsigned d=1;;++d){
        BattleReasoning layer;layer.choice=q.incumbent;search.layer=&layer;search.frontier=false;search.previews.clear();
        try{
            for(const auto command:own){
                pulse();detail::BattleProjections projections;
                const auto v=search.action({q.percept,q.tick,q.public_view,q.rule_state},h,command,opening,d,1,{},projections,
                                           search.root_intent,q.followup_replies,q.recent_own,&layer.game_actions);
                projections.publish(command,layer.states);
                if(d==1)immediate.emplace(command,v);
                const auto& first=immediate.at(command);
                layer.candidates.push_back({command,v.lower*d,v.upper*d,v.coverage,first.lower,first.upper,first.coverage});
                if(retain_root_pair && q.strategic_play && d==1 && layer.candidates.size()==2 && own.size()>2){
                    BattleReasoning partial=layer;partial.partial_root=true;partial.depth=1;
                    search.collect_previews(partial);
                    partial.joint_evaluations=search.calls;partial.forecast=opening;partial.intent=intent;
                    const auto& incumbent=partial.candidates.front();const auto& alternative=partial.candidates.back();
                    if(incumbent.coverage>0. && alternative.coverage>0. && alternative.lower>incumbent.upper)
                        partial.choice=alternative.command;
                    for(const auto& a:partial.game_actions)if(a.command==partial.choice){
                        partial.forecast.moves=a.response.replies;partial.forecast.unknown_mass=a.response.unknown_mass;
                    }
                    result=std::move(partial);if(publish)publish(result);
                }
            }
        }catch(const OutOfBudget&){result.budget_exhausted=true;break;}
        const auto original=std::find_if(layer.candidates.begin(),layer.candidates.end(),[&](const auto& c){return c.command==q.incumbent;});
        double threshold=original->upper;
        for(const auto& c:layer.candidates){pulse();if(original->coverage>0 && c.coverage>0 && c.lower>threshold+1e-12){layer.choice=c.command;threshold=c.lower;}}
        search.collect_previews(layer);
        layer.depth=d;layer.joint_evaluations=search.calls;layer.forecast=opening;
        if(q.strategic_play){
            layer.intent=intent;
            const auto goals=q.objectives.value_or(battle_objectives(q.percept,opening.recent_error));
            layer.policy=solve_battle_game(layer.game_actions,layer.choice,goals,q.recent_own,q.selection_seed,checkpoint);
            layer.choice=layer.policy.choice;
            for(const auto& action:layer.game_actions)if(action.command==layer.choice){
                layer.forecast.moves=action.response.replies;layer.forecast.unknown_mass=action.response.unknown_mass;
                break;
            }
        }
        result=std::move(layer);
        if(publish)publish(result);
        if(d==limits.depth || !search.frontier)break;
        if(d==1 && checkpoint && retain_root_pair && q.strategic_play && !publish){
            const auto first=result.choice;
            MoveId challenger=q.incumbent;
            if(challenger==first && q.ordered_challenger && *q.ordered_challenger!=first)
                challenger=*q.ordered_challenger;
            if(challenger==first){
                double best=-std::numeric_limits<double>::infinity();
                for(const auto& candidate:result.candidates)if(candidate.command!=first && candidate.coverage>0. && candidate.lower>best){
                    best=candidate.lower;challenger=candidate.command;
                }
            }
            try{
                for(auto command:{first,challenger}){
                    if(command!=first && !result.partial_continuations)break;
                    const auto roots=search.previews.find(command);
                    if(roots==search.previews.end() || roots->second.empty())continue;
                    if(!search.refine(result,roots->second.front(),h))continue;
                    if(first==challenger)break;
                }
                if(result.partial_continuations){
                    // Use deeper evidence for a contest only once both physical
                    // root representatives have a measured continuation.
                    auto supported=[&](MoveId move){return std::any_of(result.candidates.begin(),result.candidates.end(),
                        [&](const auto& c){return c.command==move && c.coverage>0.;});};
                    if(challenger!=first && supported(first) && supported(challenger)){
                        const auto goals=q.objectives.value_or(battle_objectives(q.percept,opening.recent_error));
                        auto policy=solve_battle_game(result.game_actions,first,goals,q.recent_own,q.selection_seed,checkpoint);
                        if(!policy.mixture.empty()){
                            result.choice=policy.choice;result.policy=std::move(policy);
                        }
                    }
                    for(const auto& a:result.game_actions)if(a.command==result.choice){
                        result.forecast.moves=a.response.replies;result.forecast.unknown_mass=a.response.unknown_mass;
                    }
                }
            }catch(const OutOfBudget&){result.budget_exhausted=true;break;}
        }
    }
    result.joint_evaluations=search.calls;
}
} // namespace fightlab::strategy
