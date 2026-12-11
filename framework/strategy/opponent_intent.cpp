#include "opponent_intent.hpp"
#include "battle_reasoning.hpp"
#include "battle_source_counts.hpp"
#include "battle_probability.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>

namespace fightlab::strategy {
namespace {
constexpr std::size_t kinds=5;
using Mass=std::array<double,kinds>;
using Maybe=std::optional<MoveId>;
struct Budget {
    const std::function<void()>& callback;std::size_t count{};
    void step(){if (callback && (count++&31u)==0) callback();}
};
Mass uniform(){Mass m{};m.fill(1./kinds);return m;}
double total(const Mass& m){double sum=0.;for(double x:m)sum+=x;return sum;}
Mass normalized(Mass m){const auto n=total(m);if(n<=0.)return uniform();for(auto& x:m)x/=n;return m;}
Mass mix(const Mass& a,const Mass& b,double w){Mass v{};for(std::size_t i=0;i<kinds;++i)v[i]=(1.-w)*a[i]+w*b[i];return v;}
bool stable(const std::string& s){return s.find_first_not_of(" \r\n\t")!=std::string::npos;}
double signal(double x,double scale){return x<=0. ? 0. : x/(scale+x);}
bool positive(double x){return std::isfinite(x) && x>0.;}
bool known(const BattlePercept& p,BattleField f,bool self=false){return battle_knows(self?p.self_known:p.foe_known,f);}
bool unit(double v){return std::isfinite(v) && v>=0. && v<=1.;}

struct Observable {Mass weights{};double quality{};};
Observable describe(const BattleExperience& r,const OpponentIntentConfig& cfg,Maybe last_onset) {
    Mass w{};double cues=0.;
    const auto& a=r.before;const auto& b=r.after;
    if (known(a,BattleField::position) && known(b,BattleField::position) &&
        known(a,BattleField::position,true) && known(b,BattleField::position,true)) {
        double progress=a.distance-b.distance,reliability=.5; // Relative spacing also includes self motion.
        if (a.positions && b.positions) {
            const auto toward=(*a.positions)[0]-(*a.positions)[2];
            if (toward!=0.) {
                progress=std::abs(toward)-std::abs((*a.positions)[0]-(*b.positions)[2]);
                reliability=1.;
            }
        }
        if (!std::isfinite(progress)) throw std::invalid_argument("invalid observed tactical displacement");
        const auto amount=signal(std::abs(progress),cfg.distance_scale);
        w[0]+=reliability*(progress>0.?amount:0.);w[1]+=reliability*(progress<0.?amount:0.);
        w[3]+=reliability*(1.-amount);cues+=reliability;
    }
    if (known(a,BattleField::resource) && known(b,BattleField::resource)) {
        if (!unit(a.foe_resource) || !unit(b.foe_resource)) throw std::invalid_argument("invalid observed tactical resource");
        const auto spend=signal(a.foe_resource-b.foe_resource,cfg.resource_scale);
        w[2]+=spend;cues+=spend;
    }
    if(known(a,BattleField::hp,true) && known(b,BattleField::hp,true) && known(a,BattleField::hp) && known(b,BattleField::hp)) {
        if(!unit(a.self_hp) || !unit(b.self_hp) || !unit(a.foe_hp) || !unit(b.foe_hp))
            throw std::invalid_argument("invalid observed tactical health exchange");
        // An observed costly exchange is an attrition cue; damage is not attributed to an unobserved input.
        const auto exchange=signal(std::max(0.,a.self_hp-b.self_hp)+std::max(0.,a.foe_hp-b.foe_hp),cfg.resource_scale);
        w[2]+=.5*exchange;cues+=.5*exchange;
    }
    if (r.onset.observed) {
        if (!r.onset.action) {w[3]+=.35;cues+=.35;}
        else if (last_onset) {
            const bool changed=*last_onset!=*r.onset.action;
            w[changed?4:3]+=.65;cues+=.65;
        }
    }
    return {normalized(w),std::min(1.,cues)};
}
struct Cue {
    Maybe role,action,previous,own_role,own_action;
    std::optional<std::uint64_t> coarse,temporal;
};
Cue public_cue(const BattlePercept& p,Maybe previous) {
    Cue c;c.previous=previous;
    if (known(p,BattleField::character)) c.role=p.foe_character;
    if (known(p,BattleField::action)) c.action=p.foe_action;
    if (known(p,BattleField::character,true)) c.own_role=p.self_character;
    if (known(p,BattleField::action,true)) c.own_action=p.self_action;
    c.temporal=p.temporal_key;
    if (known(p,BattleField::position,true) && known(p,BattleField::position)) c.coarse=p.coarse;
    return c;
}
using Key=std::tuple<MoveId,unsigned,std::uint64_t,MoveId,Maybe,MoveId,MoveId,std::optional<std::uint64_t>>;
std::optional<Key> key(const Cue& c,unsigned level) {
    if (!c.role || (level>=1 && !c.coarse) || (level>=2 && !c.action) || (level==3 && !c.previous) ||
        (level>=4 && (!c.own_role || !c.own_action)) || (level==5 && !c.temporal)) return {};
    return Key{*c.role,level,level>=1?*c.coarse:0,level>=2?*c.action:0,(level==3 || level==5)?c.previous:Maybe{},
               level>=4?*c.own_role:0,level>=4?*c.own_action:0,level==5?c.temporal:std::nullopt};
}
struct Counts {
    std::size_t n{};double quality{};Mass modes{};std::map<MoveId,Mass> replies;
    void observe(const Observable& obs,MoveId reply,bool response) {
        ++n;quality+=obs.quality;
        Mass* out=response?&replies[reply]:nullptr;
        for(std::size_t j=0;j<kinds;++j) {modes[j]+=obs.weights[j];if(out)(*out)[j]+=obs.weights[j];}
    }
};
using SeatCounts=detail::BattleSourceCounts<Counts>;
struct Bucket {SeatCounts prior;std::map<MoveId,SeatCounts> by_command;};
struct Match {BattleMatch source;std::string signature;std::map<Key,Bucket> table;};
void append(std::string& out,std::uint64_t value,unsigned width) {
    for(unsigned i=0;i<width;++i){out.push_back(static_cast<char>(value&255u));value>>=8;}
}
void append_real(std::string& out,double v) {
    std::uint64_t bits;static_assert(sizeof(bits)==sizeof(v));std::memcpy(&bits,&v,sizeof(v));append(out,bits,8);
}
void append_optional(std::string& out,Maybe m) {append(out,m.has_value(),1);if(m)append(out,*m,4);}
std::shared_ptr<const Match> prepare(const BattleMatch& source,const OpponentIntentConfig& cfg) {
    auto match=std::make_shared<Match>();
    match->source={source.id,source.opponent_id,{},source.controlled_seat,source.self_player_id};
    struct Lane {const BattleExperience* previous{};Maybe last_onset;std::map<std::uint64_t,std::uint64_t> next_by_round;};
    std::array<Lane,2> lanes;
    for(const auto& row:source.rows) {
        const auto side=source.lane(row);
        auto& [previous,last_onset,next_by_round]=lanes[side];
        if(!factual_battle_origin(row.origin))throw std::invalid_argument("opponent tactics require observed transitions");
        auto& next=next_by_round[row.round];
        if(row.tick<next)continue; // A stride-one replay still describes one underlying physical sequence.
        if(row.tick>std::numeric_limits<std::uint64_t>::max()-cfg.window_updates)throw std::invalid_argument("invalid tactical window clock");
        next=row.tick+cfg.window_updates;
        const bool linked=previous && !previous->terminal && !row.sequence_start && previous->round==row.round &&
            row.tick>previous->tick && row.tick-previous->tick==cfg.window_updates &&
            previous->after.foe_character==row.before.foe_character;
        if (!linked) last_onset.reset();
        if (row.onset.action ? (!row.onset.observed || !row.onset.offset || row.onset.offset>cfg.window_updates) : row.onset.offset!=0)
            throw std::invalid_argument("invalid factual opponent onset");
        const auto obs=describe(row,cfg,last_onset);
        const bool reply_visible=known(row.before,BattleField::phase) && known(row.after,BattleField::phase);
        const auto cue=public_cue(row.before,linked && known(previous->after,BattleField::phase)?Maybe(previous->reply):Maybe{});
        auto& sig=match->signature;
        append(sig,side,1);
        append(sig,row.round,8);append(sig,row.tick,8);append(sig,row.command,4);append(sig,row.reply,4);
        append(sig,row.sequence_start|(row.terminal<<1)|(row.onset.observed<<2),1);
        append_optional(sig,cue.role);append_optional(sig,cue.action);append_optional(sig,cue.previous);
        append_optional(sig,cue.own_role);append_optional(sig,cue.own_action);append(sig,reply_visible,1);
        append(sig,cue.temporal.has_value(),1);if(cue.temporal)append(sig,*cue.temporal,8);
        append(sig,cue.coarse.has_value(),1);if(cue.coarse)append(sig,*cue.coarse,8);
        append_optional(sig,row.onset.action);append(sig,row.onset.offset,4);
        append_real(sig,obs.quality);for(double v:obs.weights)append_real(sig,v);
        for(unsigned level=0;level<6;++level) if(auto k=key(cue,level)) {
            auto& bucket=match->table[*k];bucket.prior.record(side,[&](Counts& counts){counts.observe(obs,row.reply,false);});
            if(reply_visible)bucket.by_command[row.command].record(side,[&](Counts& counts){counts.observe(obs,row.reply,true);});
        }
        if(row.onset.action)last_onset=row.onset.action;
        if(row.terminal || !row.onset.observed)last_onset.reset();
        previous=&row;
    }
    return match;
}
struct Pool {
    std::size_t matches{};double quality{};Mass modes{};std::map<MoveId,Mass> joint;
    void include(const Counts& c,Budget& budget) {
        ++matches;const double weight=1./c.n;quality+=weight*c.quality;
        for(std::size_t j=0;j<kinds;++j)modes[j]+=weight*c.modes[j];
        for(const auto& [id,m]:c.replies){budget.step();auto& to=joint[id];for(std::size_t j=0;j<kinds;++j)to[j]+=weight*m[j];}
    }
};
struct Retrieved {Pool role,named;unsigned level{};};
using Sources=std::vector<std::shared_ptr<const Match>>;
class Recall {
    const Sources& matches_;const OpponentIntentConfig& config_;const std::string& player_;bool personal_;Budget& budget_;
    using CacheKey=std::pair<Key,Maybe>;
    std::map<CacheKey,Retrieved> cache_;Retrieved empty_;
    const Retrieved& at(const Key& k,Maybe command) {
        auto prior=cache_.find({k,command});if(prior!=cache_.end())return prior->second;
        Retrieved result;result.level=std::get<1>(k);
        for(const auto& m:matches_){
            budget_.step();const auto it=m->table.find(k);if(it==m->table.end())continue;
            const SeatCounts* stats=&it->second.prior;
            if(command){
                const auto by=it->second.by_command.find(*command);if(by==it->second.by_command.end())continue;
                stats=&by->second;
            }
            result.role.include(stats->pooled,budget_);
            const unsigned wanted=m->source.matching_lanes(player_);
            if(personal_ && (stats->lanes&wanted))result.named.include(stats->get(wanted),budget_);
        }
        return cache_.emplace(CacheKey{k,command},std::move(result)).first->second;
    }
public:
    Recall(const Sources& sources,const OpponentIntentConfig& cfg,const std::string& player,bool enabled,Budget& budget)
        :matches_(sources),config_(cfg),player_(player),personal_(enabled&&stable(player)),budget_(budget){}
    const Retrieved& get(const Cue& cue,Maybe command={}) {
        const Retrieved* best=&empty_;
        for(int level=5;level>=0;--level)if(auto k=key(cue,static_cast<unsigned>(level))){
            const auto& group=at(*k,command);if(group.role.matches>=config_.min_context_matches)return group;
            if(group.role.matches>best->role.matches)best=&group;
        }
        return *best;
    }
};
double confidence(double n,double prior){return n/(n+prior);}
Mass prior_for(const Retrieved& data,const OpponentIntentConfig& cfg,double personal) {
    const auto& role=data.role;
    const auto base=mix(uniform(),normalized(role.modes),confidence(static_cast<double>(role.matches),cfg.prior_matches));
    const double w=personal*confidence(static_cast<double>(data.named.matches),cfg.prior_matches);
    return mix(base,normalized(data.named.modes),w);
}
struct LocalCounts {double weight{};std::size_t count{};std::map<MoveId,double> replies;};
using LocalKey=std::pair<MoveId,std::optional<std::uint64_t>>;
class LocalHistory {
    std::map<LocalKey,LocalCounts> cells_;
public:
    const LocalCounts* find(MoveId command,std::optional<std::uint64_t> coarse) const {
        auto match=cells_.find({command,coarse});if(match==cells_.end())match=cells_.find({command,{}});
        return match==cells_.end()?nullptr:&match->second;
    }
    void observe(MoveId command,std::optional<std::uint64_t> coarse,MoveId reply,double stay,Budget& budget) {
        for(auto& item:cells_){budget.step();auto& cell=item.second;cell.weight*=stay;
            for(auto& p:cell.replies){budget.step();p.second*=stay;}}
        const auto add=[&](std::optional<std::uint64_t> location){auto& cell=cells_[{command,location}];
            cell.weight+=1.;++cell.count;cell.replies[reply]+=1.;};
        add({});if(coarse)add(coarse);
    }
};
struct Emission {
    std::vector<Mass> by_reply;
    Mass unknown{};
};
Emission emissions(const Retrieved& d,const std::vector<MoveId>& legal,const OpponentIntentConfig& cfg,double personal,
                   const LocalCounts* local,Budget& budget) {
    Emission e;e.by_reply.resize(legal.size());e.unknown.fill(1.);
    const double named=personal*confidence(static_cast<double>(d.named.matches),cfg.prior_matches);
    const double source_weight[]={.55,.7,.8,.87,.94,1.};
    const auto entry=[&](const Pool& pool,MoveId reply,std::size_t mode){
        const auto at=pool.joint.find(reply);
        if(at==pool.joint.end() || pool.modes[mode]<=0.)return 0.;
        return source_weight[d.level]*confidence(pool.modes[mode],cfg.prior_matches/kinds)*at->second[mode]/pool.modes[mode];
    };
    const double recent=local?confidence(local->weight,cfg.prior_matches):0.;
    for(std::size_t i=0;i<legal.size();++i) {
        budget.step();double local_p=0.;
        if(local && local->weight>0.) {const auto it=local->replies.find(legal[i]);if(it!=local->replies.end())local_p=it->second/local->weight;}
        for(std::size_t j=0;j<kinds;++j){
            const double from_archive=(1.-named)*entry(d.role,legal[i],j)+named*entry(d.named,legal[i],j);
            const double p=detail::battle_probability((1.-recent)*from_archive+recent*local_p);e.by_reply[i][j]=p;e.unknown[j]-=p;
        }
    }
    for(auto& u:e.unknown)u=detail::battle_probability(u);
    return e;
}
std::vector<MoveId> unique(const std::vector<MoveId>& ids,Budget& budget){
    std::set<MoveId> seen;std::vector<MoveId> v;for(auto id:ids){budget.step();if(seen.insert(id).second)v.push_back(id);}return v;
}
std::vector<MoveId> historical_legal(const BattleInnovation& e,Budget& budget) {
    const auto* p=&e.predicted;if(p->empty())p=&e.contextual;if(p->empty())p=&e.marginal;
    std::vector<MoveId> ids;for(const auto& m:*p){budget.step();ids.push_back(m.move);}return unique(ids,budget);
}
Mass likelihood(const Emission& emission,const std::vector<MoveId>& legal,MoveId actual,Budget& budget) {
    const auto at=std::find_if(legal.begin(),legal.end(),[&](auto m){budget.step();return m==actual;});
    Mass p{};const double reserve=1./(1.+legal.size());
    for(std::size_t i=0;i<kinds;++i) {
        p[i]=reserve*emission.unknown[i];
        if(at!=legal.end())p[i]+=emission.by_reply[static_cast<std::size_t>(at-legal.begin())][i];
        p[i]=std::max(p[i],1e-15);
    }
    return p;
}
double dot(const Mass& a,const Mass& b){double value=0.;for(std::size_t i=0;i<kinds;++i)value+=a[i]*b[i];return value;}
struct Filter {
    Mass styles{},no_reset{};
    LocalHistory local;
    double retention=1.,last_reset{},log_loss{},issued_loss{};std::size_t scored{},issued{};
    bool tracking{};
};
void update(Filter& f,const BattleInnovation& v,const Cue& cue,const std::vector<MoveId>& legal,Recall& recall,
            const OpponentIntentConfig& cfg,bool in_recent,Budget& budget) {
    const auto& match=recall.get(cue,v.command);
    const auto* local=f.local.find(v.command,cue.coarse);
    auto stay=likelihood(emissions(match,legal,cfg,f.retention,local,budget),legal,v.actual,budget);
    auto reset=likelihood(emissions(match,legal,cfg,0.,nullptr,budget),legal,v.actual,budget);
    if(!v.predicted.empty()) {
        double before=0.,all=0.;
        for(const auto& m:v.predicted) {
            budget.step();const double p=detail::battle_probability(m.probability);
            all+=p;if(m.move==v.actual)before+=p;
        }
        detail::battle_probability(all);
        if(all>0.) {
            const auto issued_p=std::max(1e-15,before/all);f.issued_loss-=std::log(issued_p);++f.issued;
            // A convex expert mixture uses the decision-time forecast without counting it as another observation.
            const auto issued_weight=1./(1.+cfg.prior_matches);
            for(auto& p:stay)p=(1.-issued_weight)*p+issued_weight*issued_p;
        }
    }
    // A new playing style can introduce a legal reply absent even from the character population.
    const double open_weight=1./(1.+cfg.prior_matches);
    for(auto& p:reset)p=(1.-open_weight)*p+open_weight/(1.+legal.size());
    const auto new_prior=prior_for(recall.get(cue),cfg,0.);
    const double hazard=cfg.change_hazard;
    const double old_l=(1.-hazard)*dot(f.styles,stay),new_l=hazard*dot(new_prior,reset),evidence=old_l+new_l;
    if(in_recent && !f.tracking){f.no_reset=f.styles;f.tracking=true;}
    for(std::size_t j=0;j<kinds;++j) {
        f.styles[j]=((1.-hazard)*f.styles[j]*stay[j]+hazard*new_prior[j]*reset[j])/evidence;
        if(f.tracking)f.no_reset[j]=(1.-hazard)*f.no_reset[j]*stay[j]/evidence;
    }
    f.last_reset=new_l/evidence;f.log_loss-=std::log(evidence);++f.scored;
    const double shock=std::clamp((f.last_reset-hazard)/(1.-hazard),0.,1.);
    f.retention=(f.retention+(1.-f.retention)*hazard)*(1.-shock);
    f.local.observe(v.command,cue.coarse,v.actual,cfg.local_retention*(1.-shock),budget);
}
} // namespace

struct OpponentIntentModel::Impl {
    explicit Impl(OpponentIntentConfig c):config(c){}
    OpponentIntentConfig config;mutable std::mutex mutex;std::map<std::string,std::shared_ptr<const Match>> matches;
};
struct OpponentIntentModel::Snapshot::Data {OpponentIntentConfig cfg;Sources sources;};
OpponentIntentModel::OpponentIntentModel(OpponentIntentConfig cfg):impl_(std::make_unique<Impl>(cfg)){
    if(!cfg.window_updates || !cfg.min_context_matches || !positive(cfg.prior_matches) || !positive(cfg.distance_scale) ||
       !positive(cfg.resource_scale) || !positive(cfg.change_hazard) || cfg.change_hazard>=1. ||
       !positive(cfg.local_retention) || cfg.local_retention>1.)
        throw std::invalid_argument("invalid opponent-intent configuration");
}
OpponentIntentModel::~OpponentIntentModel()=default;
bool OpponentIntentModel::observe_match(const std::string& id,const std::string& player,bool complete,const std::vector<BattleExperience>& rows) {
    return observe_match({id,stable(player)?player:"",rows},complete);
}
bool OpponentIntentModel::observe_match(const BattleMatch& source,bool complete) {
    const auto& id=source.id;
    if(!complete || !stable(id) || source.rows.empty() || !source.valid_seats())throw std::invalid_argument("opponent tactics require a complete factual source");
    auto m=prepare(source,impl_->config);
    std::lock_guard<std::mutex> lock(impl_->mutex);auto it=impl_->matches.find(id);
    if(it!=impl_->matches.end()) {
        const auto& old=it->second->source;
        if(it->second->signature!=m->signature || old.opponent_id!=source.opponent_id ||
           old.self_player_id!=source.self_player_id || old.controlled_seat!=source.controlled_seat)
            throw std::invalid_argument("conflicting completed opponent-intent source");
        return false;
    }
    impl_->matches.emplace(id,std::move(m));return true;
}
std::shared_ptr<const OpponentIntentModel::Snapshot> OpponentIntentModel::freeze() const {
    auto d=std::make_shared<Snapshot::Data>();d->cfg=impl_->config;
    std::lock_guard<std::mutex> lock(impl_->mutex);d->sources.reserve(impl_->matches.size());
    for(const auto& p:impl_->matches)d->sources.push_back(p.second);
    return std::shared_ptr<const Snapshot>(new Snapshot(std::move(d)));
}
OpponentIntentModel::Snapshot::Snapshot(std::shared_ptr<const Data> d):data_(std::move(d)){}
std::size_t OpponentIntentModel::Snapshot::match_count() const noexcept {return data_->sources.size();}
OpponentIntentForecast OpponentIntentModel::Snapshot::predict(const BattleQuery& q,const std::function<void()>& checkpoint) const {
    Budget budget{checkpoint};budget.step();const auto& cfg=data_->cfg;
    Recall recall(data_->sources,cfg,q.opponent_id,q.personalize_opponent,budget);
    const Cue current=public_cue(q.percept,q.recent_replies.empty()?Maybe{}:Maybe(q.recent_replies.back()));
    Cue role_only;role_only.role=current.role;
    const auto& population=recall.get(role_only);
    Filter f;f.styles=prior_for(population,cfg,1.);
    std::vector<std::pair<const BattleInnovation*,std::vector<MoveId>>> facts;
    std::size_t remaining_scores=0;
    for(const auto& v:q.innovations) {
        budget.step();
        if(v.observed_window && v.opponent_id==q.opponent_id && v.observed_foe_character==current.role) {
            auto legal=historical_legal(v,budget);remaining_scores+=!legal.empty();
            facts.emplace_back(&v,std::move(legal));
        }
    }
    for(const auto& entry:facts) {
        const auto& v=*entry.first;const auto& legal=entry.second;
        Cue c;c.role=v.observed_foe_character;c.coarse=v.coarse;c.action=v.before_foe_action;
        if(legal.empty()) {f.local.observe(v.command,c.coarse,v.actual,cfg.local_retention,budget);continue;}
        update(f,v,c,legal,recall,cfg,remaining_scores<=4,budget);--remaining_scores;
    }
    const auto& current_pool=recall.get(current);
    const auto base=prior_for(population,cfg,f.retention),conditioned=prior_for(current_pool,cfg,f.retention);
    Mass posterior=f.styles;
    for(std::size_t j=0;j<kinds;++j)posterior[j]*=conditioned[j]/base[j];
    posterior=normalized(posterior);
    OpponentIntentForecast out;out.role_matches=current_pool.role.matches;out.named_matches=current_pool.named.matches;
    const double quality=current_pool.role.matches?current_pool.role.quality/current_pool.role.matches:0.;
    out.unknown_intent_mass=1.-confidence(static_cast<double>(out.role_matches),cfg.prior_matches)*quality;
    for(std::size_t j=0;j<kinds;++j)out.intents.push_back({static_cast<OpponentTactic>(j),posterior[j]});
    out.change_probability=f.tracking?std::clamp(1.-total(f.no_reset),0.,1.):0.;
    out.named_retention=f.retention;
    out.issued_forecast_windows=f.issued;out.issued_forecast_log_loss=f.issued?f.issued_loss/f.issued:0.;
    out.last_change_probability=f.last_reset;out.scored_windows=f.scored;out.prequential_log_loss=f.scored?f.log_loss/f.scored:0.;
    const auto own=unique(q.own,budget),legal=unique(q.enemy,budget);
    for(auto cmd:own) {
        budget.step();const auto& sample=recall.get(current,cmd);const auto* local=f.local.find(cmd,current.coarse);
        const auto e=emissions(sample,legal,cfg,f.retention,local,budget);
        IntentCommandForecast command;command.command=cmd;command.context_level=sample.level;
        command.role_matches=sample.role.matches;command.named_matches=sample.named.matches;command.local_observations=local?local->count:0;
        command.unknown_mass=detail::battle_probability(dot(e.unknown,posterior));
        for(std::size_t j=0;j<kinds;++j) {
            IntentTacticResponse mode;mode.tactic=static_cast<OpponentTactic>(j);mode.unknown_mass=e.unknown[j];
            for(std::size_t i=0;i<legal.size();++i){budget.step();mode.replies.push_back({legal[i],e.by_reply[i][j]});}
            command.by_tactic.push_back(std::move(mode));
        }
        const double coverage=1.-command.unknown_mass;Mass known{};
        if(coverage>0.)for(std::size_t j=0;j<kinds;++j)known[j]=posterior[j]*(1.-e.unknown[j])/coverage;
        for(std::size_t i=0;i<legal.size();++i) {
            budget.step();const double p=detail::battle_probability(dot(e.by_reply[i],posterior));command.replies.push_back({legal[i],p});
            if(p<=0. || coverage<=0.)continue;
            for(std::size_t j=0;j<kinds;++j)if(known[j]>0. && e.by_reply[i][j]>0.) {
                const auto joint=posterior[j]*e.by_reply[i][j];
                command.information_gain+=joint*std::log(joint/(known[j]*p));
            }
        }
        command.information_gain=std::max(0.,command.information_gain)*(1.-out.unknown_intent_mass);
        out.commands.push_back(std::move(command));
    }
    return out;
}
std::vector<MoveProbability> intent_response(const IntentCommandForecast& intent,const std::vector<MoveProbability>& fallback,
                                            const std::function<void()>& checkpoint) {
    Budget budget{checkpoint};budget.step();
    std::vector<MoveProbability> result;result.reserve(intent.replies.size());std::map<MoveId,double> original;
    const double unknown=detail::battle_probability(intent.unknown_mass);
    std::set<MoveId> legal;double observed=0.;
    for(const auto& m:intent.replies){
        budget.step();if(!legal.insert(m.move).second)throw std::invalid_argument("invalid tactical response support");
        const double p=detail::battle_probability(m.probability);observed+=p;result.push_back({m.move,p});
    }
    if(std::abs(observed+unknown-1.)>1e-12)throw std::invalid_argument("incomplete tactical response mass");
    double fallback_mass=0.;
    for(const auto& m:fallback) {
        budget.step();
        const double p=detail::battle_probability(m.probability);
        original[m.move]+=p;fallback_mass+=p;
    }
    detail::battle_probability(fallback_mass);
    for(auto& m:result){
        budget.step();const auto it=original.find(m.move);
        if(it!=original.end())m.probability=detail::battle_probability(m.probability+unknown*it->second);
    }
    return result;
}
} // namespace fightlab::strategy
