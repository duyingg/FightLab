#include "battle_plan_feedback.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace fightlab::strategy {
namespace {
constexpr double tolerance=1.e-8;
void need(bool ok,const char* detail){if(!ok)throw std::invalid_argument(detail);}
bool probability(double v){return std::isfinite(v) && v>=0. && v<=1.+tolerance;}
bool same_percept(const BattlePercept& a,const BattlePercept& b){
    return battle_percept_fields(a)==battle_percept_fields(b);
}
struct ClockKey {
    std::uint64_t round{},tick{};
    bool operator==(const ClockKey& o) const{return round==o.round && tick==o.tick;}
};
struct Commitment {
    std::uint64_t id{},round{},start{};
    MoveId family{};
    std::vector<MoveId> physical;
};
struct Acknowledgment {
    ClockKey clock;
    std::uint64_t id{};
    std::size_t offset{};
    MoveId family{},actual{};
    bool verified{};
};
struct RetainedPath {
    BattleProjectedPath forecast;
    std::size_t step{};
    unsigned offset{};
    std::uint64_t executing_decision{};
    bool compatible=true;
    void advance(const Acknowledgment& receipt,std::uint64_t initial_id) {
        if(!compatible)return;
        if(step>=forecast.steps.size()){compatible=false;return;}
        const auto& projected=forecast.steps[step];
        if(!offset)executing_decision=receipt.id;
        compatible=receipt.verified && receipt.family==projected.command && receipt.offset==offset &&
                   receipt.id==executing_decision && (step!=0 || receipt.id==initial_id);
        if(compatible && ++offset==projected.updates){++step;offset=0;}
    }
    bool finished() const{return compatible && step==forecast.steps.size() && !offset;}
};
struct Pending {
    std::uint64_t id{},round{},start{},due{};
    MoveId chosen{};
    BattleHorizonForecast summary; // Holds aggregate first moments, not any unbounded source vectors.
    std::vector<RetainedPath> paths;
    std::vector<BattlePlanActualCommand> actual;
    bool root_unchanged=true;
};

void validate_horizon(const BattleHorizonForecast& h) {
    need(probability(h.support),"invalid registered forecast support");
    for(double s:{h.health_support,h.resource_support,h.position_support,h.terminal_probability})
        need(probability(s) && s<=h.support+tolerance,"field exceeds the registered forecast support");
    if(h.health_support>0)for(double n:h.health)need(probability(n),"invalid forecast health");
    if(h.resource_support>0)for(double n:h.resources)need(probability(n),"invalid forecast resource");
    if(h.position_support>0)for(double n:h.positions)need(std::isfinite(n),"invalid forecast coordinate");
}
void validate_path(const BattleProjectedPath& p,const BattleHorizonForecast& h) {
    need(probability(p.probability) && !p.steps.empty() && p.steps.front().command==h.command,
         "invalid retained forecast path");
    need(!h.single_command || p.steps.size()==1,"certified single-command horizon contains a later command");
    unsigned total=0;
    for(const auto& step:p.steps) {
        need(step.updates && step.updates<=h.updates-total,"retained path runs beyond its forecast horizon");
        total+=step.updates;
    }
    need(total==h.updates,"retained path ends before its forecast horizon");
    if(p.endpoint) {
        const auto& e=*p.endpoint;
        if(battle_knows(e.self_known,BattleField::hp))need(probability(e.self_hp),"invalid endpoint health");
        if(battle_knows(e.foe_known,BattleField::hp))need(probability(e.foe_hp),"invalid endpoint health");
        if(battle_knows(e.self_known,BattleField::resource))need(probability(e.self_resource),"invalid endpoint resource");
        if(battle_knows(e.foe_known,BattleField::resource))need(probability(e.foe_resource),"invalid endpoint resource");
        if(e.positions)for(auto v:*e.positions)need(std::isfinite(v),"invalid endpoint position");
    }
}
Pending make_pending(std::uint64_t id,std::uint64_t round,std::uint64_t tick,const BattleHorizonForecast& h) {
    validate_horizon(h);
    Pending p;p.id=id;p.round=round;p.start=tick;p.due=tick+h.updates;p.chosen=h.command;
    auto& dest=p.summary;
    dest.command=h.command;dest.updates=h.updates;dest.support=h.support;dest.health_support=h.health_support;
    dest.resource_support=h.resource_support;dest.position_support=h.position_support;dest.terminal_probability=h.terminal_probability;
    dest.health=h.health;dest.resources=h.resources;dest.positions=h.positions;dest.single_command=h.single_command;
    double mass=0.;
    for(const auto& path:h.likely_paths){
        validate_path(path,h);mass+=path.probability;
        if(!path.probability)continue;
        auto pos=std::find_if(p.paths.begin(),p.paths.end(),[&](const auto& old){return old.forecast.probability<path.probability;});
        if(pos==p.paths.end() && p.paths.size()==3)continue;
        p.paths.insert(pos,RetainedPath{path});if(p.paths.size()>3)p.paths.pop_back();
    }
    need(mass<=h.support+tolerance,"retained path mass exceeds the original forecast support");
    return p;
}
BattlePlanFeedback report(const Pending& p,const std::string& match,std::uint64_t at,BattlePlanFeedbackStatus status) {
    BattlePlanFeedback out;
    out.match_id=match;out.decision_id=p.id;out.round=p.round;out.start_tick=p.start;out.due_tick=p.due;
    out.observed_tick=at;out.updates=p.summary.updates;out.chosen=p.chosen;out.status=status;
    out.forecast_support=p.summary.support;out.unknown_mass=std::max(0.,1.-out.forecast_support);
    out.actual_own_path=p.actual;
    for(const auto& path:p.paths)out.retained_path_mass+=path.forecast.probability;
    out.unretained_support=std::max(0.,out.forecast_support-out.retained_path_mass);
    return out;
}
void sum(BattlePlanFieldError& v,double mass,double value) {
    if(mass>0.){v.support+=mass;v.predicted=v.predicted.value_or(0.)+mass*value;}
}
void conditional_mean(BattlePlanFieldError& v) {if(v.predicted)v.predicted=*v.predicted/v.support;}
void truth(BattlePlanFieldError& v,std::optional<double> actual) {
    need(!actual || std::isfinite(*actual),"nonfinite observed plan feedback");
    v.actual=actual;
    if(actual && v.predicted)v.error=*actual-*v.predicted;
}
BattlePlanFeedback resolve(const Pending& p,const std::string& match,const BattlePercept& observed,bool terminal) {
    auto out=report(p,match,p.due,BattlePlanFeedbackStatus::no_supported_endpoint);
    const auto& h=p.summary;
    std::array<BattlePlanFieldError,2> single_health,single_resource;
    for(const auto& path:p.paths) {
        if(!path.finished()) {out.unmatched_path_mass+=path.forecast.probability;continue;}
        const auto& q=path.forecast;const auto mass=q.probability;
        out.matched_paths.push_back(q);out.matched_path_mass+=mass;
        const auto source=static_cast<unsigned>(q.steps.back().source);
        if(source<out.source_mass.size())out.source_mass[source]+=mass;
        sum(out.terminal,mass,q.terminal?1.:0.);
        if(!q.endpoint)continue;
        const auto& endpoint=*q.endpoint;
        for(unsigned i=0;i<2;++i) {
            const auto mask=i?endpoint.foe_known:endpoint.self_known;
            const auto opposite=i?endpoint.self_known:endpoint.foe_known;
            if(battle_knows(mask,BattleField::hp)){
                const double health=i?endpoint.foe_hp:endpoint.self_hp;
                sum(out.health[i],mass,health);
                if(!battle_knows(opposite,BattleField::hp))sum(single_health[i],mass,health);
            }
            if(battle_knows(mask,BattleField::resource)){
                const double resource=i?endpoint.foe_resource:endpoint.self_resource;
                sum(out.resources[i],mass,resource);
                if(!battle_knows(opposite,BattleField::resource))sum(single_resource[i],mass,resource);
            }
            if(endpoint.positions && battle_knows(mask,BattleField::position))
                for(unsigned j=i*2;j<i*2+2;++j)sum(out.positions[j],mass,(*endpoint.positions)[j]);
        }
    }
    out.used_full_root_forecast=h.single_command && p.root_unchanged && h.support>0.;
    if(out.used_full_root_forecast) {
        // Every represented path at this horizon belongs to the one real,
        // uninterrupted initial physical command. Use all measured support.
        auto assign=[](BattlePlanFieldError& v,double support,double mean){if(support>0.){v.support=support;v.predicted=mean;}};
        auto full_and_single=[](BattlePlanFieldError& result,double paired_support,double paired_mean,BattlePlanFieldError single){
            sum(single,paired_support,paired_mean);conditional_mean(single);result=single;
        };
        for(unsigned i=0;i<2;++i){
            full_and_single(out.health[i],h.health_support,h.health[i],single_health[i]);
            full_and_single(out.resources[i],h.resource_support,h.resources[i],single_resource[i]);
        }
        for(unsigned i=0;i<4;++i){
            if(h.position_support>0.)assign(out.positions[i],h.position_support,h.positions[i]);else conditional_mean(out.positions[i]);
        }
        assign(out.terminal,h.support,h.terminal_probability/h.support);
        out.source_unassigned_mass=std::max(0.,h.support-out.matched_path_mass);
    }else{
        for(auto& v:out.health)conditional_mean(v);
        for(auto& v:out.resources)conditional_mean(v);
        for(auto& v:out.positions)conditional_mean(v);
        conditional_mean(out.terminal);
    }
    bool scored=false,predicted=false;
    for(unsigned i=0;i<2;++i){
        const auto mask=i?observed.foe_known:observed.self_known;
        if(battle_knows(mask,BattleField::hp))truth(out.health[i],i?observed.foe_hp:observed.self_hp);
        if(battle_knows(mask,BattleField::resource))truth(out.resources[i],i?observed.foe_resource:observed.self_resource);
        if(observed.positions && battle_knows(mask,BattleField::position))
            for(unsigned j=i*2;j<i*2+2;++j)truth(out.positions[j],(*observed.positions)[j]);
    }
    for(auto* fields:{&out.health,&out.resources})for(const auto& v:*fields){scored|=v.error.has_value();predicted|=v.predicted.has_value();}
    for(const auto& v:out.positions){scored|=v.error.has_value();predicted|=v.predicted.has_value();}
    truth(out.terminal,terminal?1.:0.);
    if(scored)out.status=BattlePlanFeedbackStatus::evaluated;
    else if(predicted)out.status=BattlePlanFeedbackStatus::missing_observation;
    else if(!out.matched_path_mass && !p.paths.empty())out.status=BattlePlanFeedbackStatus::different_own_path;
    return out;
}
} // namespace

struct BattlePlanFeedbackTracker::Impl {
    std::size_t limit;
    unsigned horizon;
    std::string match;
    std::optional<ClockKey> previous;
    std::optional<BattlePercept> last_observation;
    bool terminal{};
    std::optional<Commitment> commit;
    std::optional<Acknowledgment> ack;
    std::deque<Pending> waiting;
    BattlePlanFeedbackStats counts;
    Impl(std::size_t n,unsigned h):limit(n),horizon(h){}
};
BattlePlanFeedbackTracker::BattlePlanFeedbackTracker(std::size_t n,unsigned h):impl_(std::make_unique<Impl>(n,h)) {
    need(n && h,"feedback capacity and horizon must be positive");
}
BattlePlanFeedbackTracker::~BattlePlanFeedbackTracker()=default;
BattlePlanFeedbackTracker::BattlePlanFeedbackTracker(BattlePlanFeedbackTracker&&) noexcept=default;
BattlePlanFeedbackTracker& BattlePlanFeedbackTracker::operator=(BattlePlanFeedbackTracker&&) noexcept=default;
void BattlePlanFeedbackTracker::reset(){
    auto& s=*impl_;s.counts.reset_dropped+=s.waiting.size();s.waiting.clear();s.previous.reset();
    s.last_observation.reset();s.commit.reset();s.ack.reset();s.terminal=false;s.match.clear();
}
void BattlePlanFeedbackTracker::begin(std::string id) {
    need(id.find_first_not_of(" \n\r\t")!=std::string::npos,"missing feedback match identity");
    reset();impl_->match=std::move(id);
}
bool BattlePlanFeedbackTracker::expect(std::uint64_t id,std::uint64_t round,std::uint64_t tick,MoveId command,
    const std::vector<MoveId>& inputs,const std::vector<BattleHorizonForecast>& forecasts) {
    auto& s=*impl_;need(!s.match.empty() && !s.terminal && !inputs.empty(),"missing live feedback match or issued command");
    const ClockKey clock{round,tick};
    if(s.previous)need(*s.previous==clock,"a decision must be registered at the current observed clock");
    if(s.commit && s.commit->id==id) {
        const auto n=std::min<std::size_t>(inputs.size(),s.horizon);
        need(s.commit->round==round && s.commit->start==tick && s.commit->family==command && s.commit->physical.size()==n &&
             std::equal(s.commit->physical.begin(),s.commit->physical.end(),inputs.begin()),"conflicting repeated command identity");
        return true; // Preserve the first frozen forecast; a replan must get a new decision id.
    }
    std::vector<Pending> additions;
    std::vector<unsigned> horizons;
    std::size_t out_of_range=0,full=0;
    for(const auto& forecast:forecasts){
        if(forecast.command!=command)continue;
        if(!forecast.updates || forecast.updates>s.horizon || tick>std::numeric_limits<std::uint64_t>::max()-forecast.updates){++out_of_range;continue;}
        if(additions.size()>=s.limit-s.waiting.size()){++full;continue;}
        need(std::find(horizons.begin(),horizons.end(),forecast.updates)==horizons.end(),"duplicate command forecast horizon");
        horizons.push_back(forecast.updates);additions.push_back(make_pending(id,round,tick,forecast));
    }
    s.commit=Commitment{id,round,tick,command,{inputs.begin(),inputs.begin()+std::min<std::size_t>(inputs.size(),s.horizon)}};
    s.previous=clock;
    for(auto& addition:additions)s.waiting.push_back(std::move(addition));
    s.counts.registered+=additions.size();s.counts.capacity_dropped+=full;s.counts.horizons_out_of_range+=out_of_range;
    return !full && !out_of_range;
}
void BattlePlanFeedbackTracker::acknowledge(std::uint64_t round,std::uint64_t tick,std::uint64_t id,
                                           std::size_t offset,MoveId actual,bool matched) {
    auto& s=*impl_;if(s.match.empty())return;
    const ClockKey clock{round,tick};
    if(s.previous && (round<s.previous->round || (round==s.previous->round && tick<=s.previous->tick)))return;
    bool valid=matched && s.commit && s.commit->round==round && s.commit->id==id && offset<s.commit->physical.size() &&
               tick>s.commit->start && tick-s.commit->start-1==offset && s.commit->physical[offset]==actual;
    Acknowledgment incoming{clock,id,offset,s.commit?s.commit->family:0,actual,valid};
    if(s.ack) {
        if(s.ack->clock==clock && s.ack->id==id && s.ack->offset==offset && s.ack->actual==actual)s.ack->verified&=valid;
        else {s.ack=incoming;s.ack->verified=false;}
    }else s.ack=incoming;
}
std::vector<BattlePlanFeedback> BattlePlanFeedbackTracker::observe(std::uint64_t round,std::uint64_t tick,
    const BattlePercept& actual,bool continuous,bool terminal,BattleEvidenceOrigin origin) {
    need(origin==BattleEvidenceOrigin::live || origin==BattleEvidenceOrigin::replay,"projected worlds cannot resolve real forecast errors");
    auto& s=*impl_;std::vector<BattlePlanFeedback> result;if(s.match.empty())return result;
    const ClockKey clock{round,tick};
    if(s.previous && *s.previous==clock && s.terminal==terminal && (!s.last_observation || same_percept(*s.last_observation,actual))){
        s.last_observation=actual;return result;
    }
    const bool adjacent=s.previous && s.previous->round==round && tick>s.previous->tick && tick-s.previous->tick==1;
    const bool confirmed=s.ack && s.ack->clock==clock && s.ack->verified;
    for(auto it=s.waiting.begin();it!=s.waiting.end();) {
        auto& p=*it;std::optional<BattlePlanFeedbackStatus> invalid;
        if(round!=p.round)invalid=BattlePlanFeedbackStatus::round_changed;
        else if(!continuous || !adjacent || tick<=p.start || tick>p.due)invalid=BattlePlanFeedbackStatus::discontinuity;
        else if(!confirmed)invalid=BattlePlanFeedbackStatus::unconfirmed_input;
        if(!invalid){
            if(p.actual.empty() || p.actual.back().decision_id!=s.ack->id)
                p.actual.push_back({s.ack->id,tick,s.ack->family,{}});
            p.actual.back().physical_inputs.push_back(s.ack->actual);
            p.root_unchanged&=s.ack->id==p.id && s.ack->offset==tick-p.start-1;
            for(auto& path:p.paths)path.advance(*s.ack,p.id);
            if(terminal && tick<p.due)invalid=BattlePlanFeedbackStatus::terminal_before_horizon;
        }
        if(!invalid && tick<p.due){++it;continue;}
        auto out=invalid?report(p,s.match,tick,*invalid):resolve(p,s.match,actual,terminal);
        if(out.status==BattlePlanFeedbackStatus::evaluated)++s.counts.evaluated;else ++s.counts.censored;
        result.push_back(std::move(out));it=s.waiting.erase(it);
    }
    s.ack.reset();s.previous=clock;s.last_observation=actual;s.terminal=terminal;
    if(terminal || !adjacent || !continuous)s.commit.reset();
    return result;
}
BattlePlanFeedbackStats BattlePlanFeedbackTracker::stats() const noexcept {
    auto value=impl_->counts;value.pending=impl_->waiting.size();return value;
}
} // namespace fightlab::strategy
