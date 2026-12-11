#include "action_options.hpp"
#include "immutable_record.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>

namespace fightlab::strategy {
namespace {

struct QueryBudget {
    const std::function<void()>& checkpoint;
    std::size_t count{};
    void step() {if (checkpoint && (count++ & 31u)==0) checkpoint();}
};

bool unit(double v) { return std::isfinite(v) && v>=0. && v<=1.; }
bool nonnegative(double v) { return std::isfinite(v) && v>=0.; }

void check(const ActionOptionContext& c) {
    if (!nonnegative(c.distance) || !unit(c.resource)) throw std::invalid_argument("invalid action-option public state");
}
void check(const ActionOptionGoals& goals) {
    if (!nonnegative(goals.risk_aversion) || !nonnegative(goals.resource_price) || !unit(goals.future_weight)
        || !nonnegative(goals.minimum_gain) || !nonnegative(goals.recovery_price) || !nonnegative(goals.startup_price))
        throw std::invalid_argument("invalid action-option goals");
}
bool valid_contact(ActionContact c) {
    return c==ActionContact::unknown || c==ActionContact::hit || c==ActionContact::blocked || c==ActionContact::whiff;
}
void check(const ObservedActionStage& row) {
    check(row.before);check(row.after);
    if (row.origin!=ActionStageOrigin::observed || !row.updates || row.before.actor!=row.after.actor
        || !std::isfinite(row.utility) || row.utility < -1. || row.utility > 1. || !valid_contact(row.contact)
        || (!row.inputs.empty() && row.inputs.size()!=row.updates)
        || row.tick>std::numeric_limits<std::uint64_t>::max()-row.updates)
        throw std::invalid_argument("action stage must contain a complete observed execution");
}
auto fields(const ActionOptionContext& c) {
    return std::tie(c.actor,c.opponent,c.self_action,c.coarse,c.detail,c.distance,c.resource,c.cancel_open,c.temporal_key);
}
bool equal_rows(const ObservedActionStage& a,const ObservedActionStage& b) {
    auto rest=[](const auto& v){return std::tie(v.track,v.round,v.tick,v.updates,v.move,v.inputs,v.utility,v.contact,
        v.sequence_start,v.terminal,v.escaped,v.startup,v.active,v.recovery,v.origin);};
    return fields(a.before)==fields(b.before) && fields(a.after)==fields(b.after) && rest(a)==rest(b);
}
bool same_boundary(const ActionOptionContext& a,const ActionOptionContext& b) {
    return a.actor==b.actor && a.opponent==b.opponent && a.self_action==b.self_action && a.coarse==b.coarse &&
           a.detail==b.detail && std::abs(a.distance-b.distance)<=1e-9 && std::abs(a.resource-b.resource)<=1e-9 &&
           (!a.cancel_open || !b.cancel_open || a.cancel_open==b.cancel_open) &&
           (!a.temporal_key || !b.temporal_key || a.temporal_key==b.temporal_key);
}
bool linked(const ObservedActionStage& a,const ObservedActionStage& b) {
    return !a.terminal && !a.escaped && !b.sequence_start && a.track==b.track && a.round==b.round &&
           a.tick+a.updates==b.tick && same_boundary(a.after,b.before);
}
void validate_order(const std::vector<ObservedActionStage>&);

struct Settings {
    ActionOptionConfig config;
    std::set<MoveId> shared;
    std::map<std::pair<MoveId,MoveId>,ActionOptionRule> rules;
    explicit Settings(ActionOptionConfig c):config(std::move(c)),shared(config.shared_moves.begin(),config.shared_moves.end()) {
        if (!config.horizon || !config.min_matches || !unit(config.discount))
            throw std::invalid_argument("invalid action-option learning horizon or support threshold");
        for (const auto& r:config.rules) {
            if (!unit(r.min_resource) || !nonnegative(r.min_distance) || std::isnan(r.max_distance) ||
                r.max_distance<r.min_distance || !rules.emplace(std::make_pair(r.actor,r.move),r).second)
                throw std::invalid_argument("invalid or repeated character action rule");
        }
    }
    bool allows(const ActionOptionContext& ctx,MoveId m) const {
        const auto at=rules.find({ctx.actor,m});
        if (at==rules.end()) return true;
        const auto& r=at->second;
        return r.enabled && ctx.resource>=r.min_resource && ctx.distance>=r.min_distance && ctx.distance<=r.max_distance &&
            (!r.requires_cancel || ctx.cancel_open.value_or(false));
    }
};

struct Return {
    double value{}, downside{}, resource{};
};
Return measured(const ObservedActionStage& row) {
    return {row.utility,std::max(0.,-row.utility),std::max(0.,row.before.resource-row.after.resource)};
}
void add(Return& to,const Return& r,double w=1.) {
    to.value+=w*r.value;to.downside+=w*r.downside;to.resource+=w*r.resource;
}
Return fraction(Return r,double n) {return {r.value/n,r.downside/n,r.resource/n};}

struct Measure {
    double total{};std::size_t n{};
    void record(double v) {total+=v;++n;}
    std::optional<double> mean() const {return n ? std::optional<double>(total/n) : std::nullopt;}
};
struct SequenceReturns {
    std::size_t count{},long_count{};
    Return immediate,future;
    Measure startup,recovery;
    std::uint64_t round{},tick{},continued_round{},continued_tick{};
    void record(const ObservedActionStage& stage,const std::optional<Return>& continuation){
        if(!count){round=stage.round;tick=stage.tick;}
        if(continuation && !long_count){continued_round=stage.round;continued_tick=stage.tick;}
        ++count;add(immediate,measured(stage));
        if(continuation){++long_count;add(future,*continuation);}
        if(stage.startup)startup.record(*stage.startup);
        if(stage.recovery)recovery.record(*stage.recovery);
    }
    std::optional<double> score(const ActionOptionGoals& g,bool horizon) const {
        if(!count || (horizon && !long_count) || (g.startup_price && !startup.n) || (g.recovery_price && !recovery.n))return {};
        Return value=fraction(immediate,static_cast<double>(count));
        if(horizon){
            Return blended{};add(blended,value,1.-g.future_weight);
            add(blended,fraction(future,static_cast<double>(long_count)),g.future_weight);value=blended;
        }
        return value.value-g.risk_aversion*value.downside-g.resource_price*value.resource
               -g.startup_price*startup.mean().value_or(0.)-g.recovery_price*recovery.mean().value_or(0.);
    }
};
struct PairedGain {
    std::size_t count{};double mean{},squared_deviation{};
    void add(double difference){
        ++count;const double shift=difference-mean;
        mean+=shift/static_cast<double>(count);squared_deviation+=shift*(difference-mean);
    }
    double conservative() const {
        return mean-std::sqrt(std::max(0.,squared_deviation)/(static_cast<double>(count)*(count-1)));
    }
};
struct SampleGroup {
    std::size_t count{},long_count{},witness{};
    Return immediate, future;
    double min_distance{},max_distance{};
    Measure startup,active,recovery;
    std::map<MoveId,std::size_t> resulting_actions;
    std::map<ActionContact,std::size_t> contacts;
    using TrackInputs=std::map<CommandSequence,SequenceReturns>;
    std::map<std::uint64_t,TrackInputs> physical;
};

using History=std::optional<std::pair<MoveId,ActionContact>>;
using IndexKey=std::tuple<ActionOptionScope,MoveId,std::uint64_t,std::uint64_t,MoveId,MoveId,unsigned,std::optional<bool>,
                          std::optional<std::uint64_t>,History>;
using MoveTable=std::map<MoveId,SampleGroup>;
IndexKey key(ActionOptionScope scope,const ActionOptionContext& c,History previous) {
    const bool temporal=scope==ActionOptionScope::character_temporal;
    const bool detail=temporal || scope==ActionOptionScope::character_detail;
    return {scope,scope==ActionOptionScope::shared_coarse ? 0 : c.actor,c.coarse,detail ? c.detail : 0,
        detail ? c.opponent : 0,detail ? c.self_action : 0,detail ? std::min(3u,static_cast<unsigned>(4*c.resource)) : 0,
        detail ? c.cancel_open : std::nullopt,temporal ? c.temporal_key : std::nullopt,previous};
}
struct Match {
    std::string id;
    std::vector<ObservedActionStage> rows;
    std::map<IndexKey,MoveTable> table;
};

std::optional<Return> trajectory(const Match& match,const std::vector<std::size_t>& track,std::size_t start,
                                 const ActionOptionConfig& config) {
    Return sum{};double weight=1.,denom=0.;
    for (std::size_t i=start;i<track.size();++i) {
        const auto& row=match.rows[track[i]];
        add(sum,measured(row),weight);denom+=weight;
        if (i-start+1==config.horizon || row.terminal || row.escaped) return fraction(sum,denom);
        if (i+1==track.size() || !linked(row,match.rows[track[i+1]])) break;
        weight*=config.discount;
    }
    return {}; // A broken capture is censored; its unobserved final return is unavailable.
}
void add_stage(Match& m,std::size_t index,const Settings& settings,const std::optional<Return>& future,History history) {
    const auto& row=m.rows[index];
    for (auto scope:{ActionOptionScope::character_temporal,ActionOptionScope::character_detail,ActionOptionScope::character_coarse,ActionOptionScope::shared_coarse}) {
        if (scope==ActionOptionScope::character_temporal && !row.before.temporal_key) continue;
        if (scope==ActionOptionScope::shared_coarse &&
            (!settings.shared.count(row.move) || (history && !settings.shared.count(history->first)))) continue;
        auto& g=m.table[key(scope,row.before,history)][row.move];
        if((scope==ActionOptionScope::character_temporal || scope==ActionOptionScope::character_detail) && !row.inputs.empty())
            g.physical[row.track][row.inputs].record(row,future);
        if (!g.count) {g.witness=index;g.min_distance=g.max_distance=row.before.distance;}
        else if (m.rows[g.witness].inputs.empty() && !row.inputs.empty()) g.witness=index;
        ++g.count;add(g.immediate,measured(row));
        ++g.resulting_actions[row.after.self_action];++g.contacts[row.contact];
        g.min_distance=std::min(g.min_distance,row.before.distance);g.max_distance=std::max(g.max_distance,row.before.distance);
        if (future) {++g.long_count;add(g.future,*future);}
        if (row.startup) g.startup.record(*row.startup);
        if (row.active) g.active.record(*row.active);
        if (row.recovery) g.recovery.record(*row.recovery);
    }
}
std::shared_ptr<Match> index_match(const std::string& id,const std::vector<ObservedActionStage>& rows,const Settings& settings) {
    validate_order(rows);
    auto m=std::make_shared<Match>();m->id=id;m->rows=rows;
    std::map<std::uint64_t,std::vector<std::size_t>> tracks;
    for (std::size_t i=0;i<rows.size();++i) tracks[rows[i].track].push_back(i);
    for (const auto& entry:tracks) {
        const auto& track=entry.second;
        for (std::size_t i=0;i<track.size();++i) {
            const auto index=track[i];const auto value=trajectory(*m,track,i,settings.config);
            add_stage(*m,index,settings,value,{});
            if (i && linked(rows[track[i-1]],rows[index])) {
                const auto& prior=rows[track[i-1]];
                add_stage(*m,index,settings,value,std::make_pair(prior.move,prior.contact));
            }
        }
    }
    return m;
}

struct Pooled {
    std::size_t matches{},samples{},long_matches{};
    Return immediate,future;
    Measure startup,active,recovery;
    double min_distance{},max_distance{};
    const Match* source{};std::size_t witness{};
    struct ByKeys {bool operator()(const CommandSequence* a,const CommandSequence* b) const {return *a<*b;}};
    struct PhysicalSource {const Match* first{};std::size_t witness{},matches{};};
    std::map<const CommandSequence*,PhysicalSource,ByKeys> input_sources;
    std::map<MoveId,double> resulting_actions;
    std::map<ActionContact,double> contacts;
    void include(const Match& match,const SampleGroup& g,QueryBudget& budget,bool physical,bool full) {
        if (!matches) {source=&match;witness=g.witness;min_distance=g.min_distance;max_distance=g.max_distance;}
        const auto& inputs=match.rows[g.witness].inputs;
        if (physical && !inputs.empty()) {
            auto& sequence=input_sources[&inputs];
            if (!sequence.matches) {sequence.first=&match;sequence.witness=g.witness;}
            ++sequence.matches;
        }
        ++matches;samples+=g.count;add(immediate,fraction(g.immediate,static_cast<double>(g.count)));
        if (full) {
            for (const auto& [id,n]:g.resulting_actions) {budget.step();resulting_actions[id]+=static_cast<double>(n)/g.count;}
            for (const auto& [id,n]:g.contacts) {budget.step();contacts[id]+=static_cast<double>(n)/g.count;}
        }
        min_distance=std::min(min_distance,g.min_distance);max_distance=std::max(max_distance,g.max_distance);
        if (g.long_count) {++long_matches;add(future,fraction(g.future,static_cast<double>(g.long_count)));}
        if (auto v=g.startup.mean()) startup.record(*v);
        if (auto v=g.active.mean()) active.record(*v);
        if (auto v=g.recovery.mean()) recovery.record(*v);
    }
    ActionOptionEstimate estimate(MoveId move,ActionOptionScope scope,const Settings& settings,const ActionOptionGoals& goals,
                                  QueryBudget& budget,bool physical) const {
        ActionOptionEstimate out;out.move=move;out.scope=scope;out.independent_matches=matches;out.samples=samples;
        out.horizon_matches=long_matches;out.startup=startup.mean();out.active=active.mean();out.recovery=recovery.mean();
        out.min_distance=min_distance;out.max_distance=max_distance;
        const Match* sample=source;auto record=witness;
        for (const auto& entry:input_sources) {
            budget.step();const auto& support=entry.second;
            if (support.matches>out.witness_input_matches) {
                sample=support.first;record=support.witness;out.witness_input_matches=support.matches;
            }
        }
        const auto& row=sample->rows[record];
        if (physical) {
            out.witness_match=sample->id;out.witness_track=row.track;out.witness_round=row.round;out.witness_tick=row.tick;
            out.witness_inputs=row.inputs;
        }
        for (const auto& [id,mass]:resulting_actions) {budget.step();out.resulting_actions.push_back({id,mass/matches});}
        for (const auto& [id,mass]:contacts) {budget.step();out.contact_probabilities.emplace_back(id,mass/matches);}
        const Return now=fraction(immediate,static_cast<double>(matches));out.mean_utility=now.value;
        const Return later=long_matches ? fraction(future,static_cast<double>(long_matches)) : Return{};
        if (long_matches) out.horizon_utility=later.value;
        const double w=long_matches>=settings.config.min_matches ? goals.future_weight : 0.;
        Return combined{};add(combined,now,1.-w);add(combined,later,w);
        out.downside=combined.downside;out.resource_spent=combined.resource;
        // A requested timing cost needs an actual observed recovery duration.
        if (matches>=settings.config.min_matches && (!goals.recovery_price || recovery.n>=settings.config.min_matches) &&
            (!goals.startup_price || startup.n>=settings.config.min_matches))
            out.score=combined.value-goals.risk_aversion*combined.downside-goals.resource_price*combined.resource
                      -goals.recovery_price*out.recovery.value_or(0.)-goals.startup_price*out.startup.value_or(0.);
        return out;
    }
};
} // namespace

ActionOptionContext option_context(const BattlePercept& p) {
    return {p.self_character,p.foe_character,p.self_action,p.coarse,p.detail,p.distance,p.self_resource,{},p.temporal_key};
}
ObservedActionStage option_stage(const BattleExperience& r,unsigned updates) {
    return option_stage(r,updates,r.applied_inputs);
}
ObservedActionStage option_stage(const BattleExperience& r,unsigned updates,CommandSequence inputs) {
    if(!factual_battle_origin(r.origin))throw std::invalid_argument("action stages require factual physical windows");
    ObservedActionStage stage;
    stage.track=static_cast<unsigned>(r.seat.value_or(BattleSeat::first));
    stage.round=r.round;stage.tick=r.tick;stage.updates=updates;stage.before=option_context(r.before);stage.after=option_context(r.after);
    stage.move=r.command;stage.inputs=std::move(inputs);stage.utility=r.utility;stage.sequence_start=r.sequence_start;
    stage.terminal=r.terminal;stage.origin=ActionStageOrigin::observed;stage.contact=r.contact;stage.escaped=r.escaped;
    stage.before.cancel_open=r.cancel_before;stage.after.cancel_open=r.cancel_after;
    stage.startup=r.startup_updates;stage.active=r.active_updates;stage.recovery=r.recovery_updates;check(stage);return stage;
}

ObservedActionStage option_stage(const BattleExperience& r,unsigned updates,CommandSequence inputs,const ActionStageFeedback& f) {
    auto stage=option_stage(r,updates,std::move(inputs));
    if (f.cancel_before) stage.before.cancel_open=f.cancel_before;
    if (f.cancel_after) stage.after.cancel_open=f.cancel_after;
    if (f.escaped) stage.escaped=*f.escaped;
    if(f.startup)stage.startup=f.startup;
    if(f.active)stage.active=f.active;
    if(f.recovery)stage.recovery=f.recovery;
    std::optional<std::uint64_t> last;
    for (const auto& event:f.contacts) {
        if (!valid_contact(event.outcome) || (last && event.tick<*last)) throw std::invalid_argument("invalid public contact event order");
        const bool same_update=last && *last==event.tick;
        if (event.actor!=stage.before.actor || event.move!=stage.move || event.tick<=r.tick || event.tick>r.tick+updates) continue;
        // Simultaneous incompatible public contacts cannot identify a single result.
        if (same_update && event.outcome!=stage.contact) stage.contact=ActionContact::unknown;
        else stage.contact=event.outcome;
        last=event.tick;
    }
    return stage;
}

ActionStageBatch option_stages(const std::vector<BattleExperience>& exchanges,unsigned updates) {
    if (!updates) throw std::invalid_argument("zero action stage horizon");
    ActionStageBatch batch;batch.rows.reserve(exchanges.size());
    using TrackRound=std::pair<std::optional<BattleSeat>,std::uint64_t>;
    std::map<TrackRound,std::uint64_t> next_by_round,last_by_round;
    for (const auto& r:exchanges) {
        const TrackRound key{r.seat,r.round};
        const auto last=last_by_round.find(key);
        if (last!=last_by_round.end() && r.tick<last->second) throw std::invalid_argument("reversed replay clock");
        last_by_round[key]=r.tick;
        auto& next=next_by_round[key];
        if (r.tick<next) {++batch.overlapping_windows;continue;}
        auto stage=option_stage(r,updates);
        next=r.tick+updates;batch.rows.push_back(std::move(stage));
    }
    return batch;
}

std::optional<ObservedActionLink> observed_action_link(const ObservedActionStage& first,const ObservedActionStage& next) {
    check(first);check(next);
    if (!linked(first,next)) return {};
    return ObservedActionLink{first.move,next.move,first.contact,next.track,next.round,first.tick,next.tick,
        next.before.distance,next.before.resource,next.before.cancel_open,next.inputs};
}

struct ActionOptionModel::Snapshot::Data {
    std::shared_ptr<const Settings> settings;
    std::vector<std::shared_ptr<const Match>> matches;
};
struct ActionOptionModel::Impl {
    explicit Impl(ActionOptionConfig config):settings(std::make_shared<const Settings>(std::move(config))) {}
    std::shared_ptr<const Settings> settings;
    mutable std::mutex mutex;
    std::mutex writers;
    std::map<std::string,std::shared_ptr<const Match>> matches;
};
ActionOptionModel::ActionOptionModel(ActionOptionConfig config):impl_(std::make_unique<Impl>(std::move(config))) {}
ActionOptionModel::~ActionOptionModel()=default;
bool ActionOptionModel::observe_match(const std::string& id,bool complete,const std::vector<ObservedActionStage>& rows) {
    return observe_match(id,complete,rows,nullptr);
}
bool ActionOptionModel::observe_match(const std::string& id,bool complete,const std::vector<ObservedActionStage>& rows,
                                      const ActionOptionJournal* durable) {
    if (!complete || id.empty() || rows.empty()) throw std::invalid_argument("finished source ID and observed action stages required");
    if (!durable) {
        std::shared_ptr<const Match> cached;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            const auto it=impl_->matches.find(id);if (it!=impl_->matches.end()) cached=it->second;
        }
        if (cached) {
            if (cached->rows.size()!=rows.size() || !std::equal(rows.begin(),rows.end(),cached->rows.begin(),equal_rows))
                throw std::invalid_argument("conflicting action evidence for the same source ID");
            return false;
        }
    }
    auto m=index_match(id,rows,*impl_->settings);
    decltype(impl_->matches) prepared;prepared.emplace(id,m);
    std::lock_guard<std::mutex> writer(impl_->writers);
    std::shared_ptr<const Match> saved;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto it=impl_->matches.find(id);if (it!=impl_->matches.end()) saved=it->second;
    }
    if (saved) {
        const auto& old=saved->rows;
        if (old.size()!=rows.size() || !std::equal(rows.begin(),rows.end(),old.begin(),equal_rows))
            throw std::invalid_argument("conflicting action evidence for the same source ID");
    }
    if (durable) durable->commit(id,true,rows);
    if (saved) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->matches.insert(prepared.extract(prepared.begin()));return true;
}
std::shared_ptr<const ActionOptionModel::Snapshot> ActionOptionModel::freeze() const {
    auto data=std::make_shared<Snapshot::Data>();data->settings=impl_->settings;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    data->matches.reserve(impl_->matches.size());
    for (const auto& entry:impl_->matches) data->matches.push_back(entry.second);
    return std::shared_ptr<const Snapshot>(new Snapshot(std::move(data)));
}
ActionOptionModel::Snapshot::Snapshot(std::shared_ptr<const Data> data):data_(std::move(data)) {}
std::size_t ActionOptionModel::Snapshot::match_count() const noexcept {return data_->matches.size();}
unsigned ActionOptionModel::Snapshot::horizon() const noexcept {return data_->settings->config.horizon;}
bool ActionOptionModel::Snapshot::allows(const ActionOptionContext& ctx,MoveId move) const {
    check(ctx);return data_->settings->allows(ctx,move);
}
std::vector<ActionOptionEstimate> ActionOptionModel::Snapshot::evaluate(const ActionOptionContext& ctx,
    const std::vector<MoveId>& legal,const ActionOptionGoals& goals,std::optional<ActionPredecessor> previous,
    const std::function<void()>& checkpoint) const {
    return evaluate_impl(ctx,legal,goals,previous,checkpoint,Evidence::full);
}
std::vector<ActionOptionEstimate> ActionOptionModel::Snapshot::evaluate_impl(const ActionOptionContext& ctx,
    const std::vector<MoveId>& legal,const ActionOptionGoals& goals,std::optional<ActionPredecessor> previous,
    const std::function<void()>& checkpoint,Evidence detail) const {
    check(ctx);check(goals);
    QueryBudget budget{checkpoint};budget.step();
    if (previous && !valid_contact(previous->contact)) throw std::invalid_argument("invalid preceding contact");
    const auto& settings=*data_->settings;
    std::vector<ActionOptionEstimate> result;std::map<MoveId,std::size_t> indices;
    for (auto move:legal) {
        budget.step();
        if (settings.allows(ctx,move) && indices.emplace(move,result.size()).second) {
            ActionOptionEstimate e;e.move=move;result.push_back(e);
        }
    }
    const History history=previous ? History(std::make_pair(previous->move,previous->contact)) : History{};
    for (auto scope:{ActionOptionScope::character_temporal,ActionOptionScope::character_detail,ActionOptionScope::character_coarse,ActionOptionScope::shared_coarse}) {
        if (scope==ActionOptionScope::character_temporal && !ctx.temporal_key) continue;
        if (scope==ActionOptionScope::shared_coarse && settings.shared.empty()) continue;
        std::map<MoveId,Pooled> pooled;const auto k=key(scope,ctx,history);
        for (const auto& match:data_->matches) {
            budget.step();
            const auto found=match->table.find(k);if (found==match->table.end()) continue;
            for (const auto& [move,g]:found->second) {
                budget.step();
                const auto index=indices.find(move);
                if (index!=indices.end() && !result[index->second].score)
                    pooled[move].include(*match,g,budget,detail!=Evidence::values,detail==Evidence::full);
            }
        }
        for (const auto& [move,v]:pooled) {
            budget.step();auto& e=result[indices.at(move)];
            auto candidate=v.estimate(move,scope,settings,goals,budget,detail!=Evidence::values);
            if (candidate.score || candidate.independent_matches>e.independent_matches) e=std::move(candidate);
        }
        if (std::all_of(result.begin(),result.end(),[&](const auto& e){budget.step();return e.score.has_value();})) break;
    }
    return result;
}

std::vector<ActionPhysicalChoice> ActionOptionModel::Snapshot::physical_menu(const ActionOptionContext& ctx,
    const std::vector<MoveId>& legal,const std::vector<ActionPhysicalChoice>& base,const ActionInputClassifier& classify,
    const ActionInputLegal& legal_input,const SequenceMenu* learned,std::optional<ActionPredecessor> previous,
    const std::function<void()>& checkpoint,const ActionOptionGoals& goals) const {
    check(ctx);check(goals);
    if(!legal_input || (previous && !valid_contact(previous->contact)))throw std::invalid_argument("invalid physical menu context");
    QueryBudget budget{checkpoint};budget.step();
    const auto& settings=*data_->settings;
    const std::size_t minimum=std::max<std::size_t>(2,settings.config.min_matches);
    std::set<MoveId> families;
    for(auto move:legal){budget.step();if(settings.allows(ctx,move))families.insert(move);}
    std::map<MoveId,std::map<CommandSequence,ActionInputSource>> permitted;
    std::map<MoveId,std::size_t> slots;
    std::vector<ActionPhysicalChoice> chosen;
    auto offer=[&](MoveId family,const CommandSequence& inputs,ActionInputSource source,std::size_t support){
        budget.step();
        if(inputs.empty() || !families.count(family) || !legal_input(family,inputs))return;
        if(!permitted[family].emplace(inputs,source).second)return;
        if(slots.emplace(family,chosen.size()).second)chosen.push_back({family,inputs,source,support});
    };
    for(const auto& a:base){
        budget.step();
        if(!classify || classify(a.inputs)==std::optional<MoveId>(a.family))offer(a.family,a.inputs,ActionInputSource::adapter,0);
    }
    if(learned && classify)for(const auto& candidate:learned->candidates){
        budget.step();
        if(candidate.matches<settings.config.min_matches || candidate.commands.empty())continue;
        if(auto family=classify(candidate.commands))offer(*family,candidate.commands,ActionInputSource::sequence_model,candidate.matches);
    }
    if(!classify && !chosen.empty() && std::all_of(permitted.begin(),permitted.end(),[](const auto& group){
        return group.second.size()<=1;
    }))return chosen;
    const History history=previous?History(std::make_pair(previous->move,previous->contact)):History{};
    std::set<MoveId> resolved;
    for(auto scope:{ActionOptionScope::character_temporal,ActionOptionScope::character_detail}){
        if(scope==ActionOptionScope::character_temporal && !ctx.temporal_key)continue;
        const auto k=key(scope,ctx,history);
        using GroupSource=std::pair<const Match*,const SampleGroup*>;
        std::map<MoveId,std::vector<GroupSource>> groups;
        for(const auto& match:data_->matches){
            budget.step();auto found=match->table.find(k);if(found==match->table.end())continue;
            for(const auto& [family,group]:found->second){
                budget.step();
                if(families.count(family) && !resolved.count(family) && !group.physical.empty())groups[family].emplace_back(match.get(),&group);
            }
        }
        for(const auto& [family,sources]:groups){
            budget.step();
            if(sources.size()<settings.config.min_matches)continue;
            std::map<CommandSequence,std::size_t> support;
            for(const auto& [match,group]:sources){
                std::set<CommandSequence> in_match;
                for(const auto& [track,variants]:group->physical)for(const auto& [inputs,record]:variants){
                    budget.step();if(in_match.insert(inputs).second)++support[inputs];
                }
            }
            const bool needs_reference=!slots.count(family);
            const CommandSequence* best_observed=nullptr;std::size_t best_support=0;
            if(classify)for(const auto& [inputs,n]:support){
                budget.step();if(n<settings.config.min_matches || permitted[family].count(inputs))continue;
                if(classify(inputs)==std::optional<MoveId>(family)){
                    offer(family,inputs,ActionInputSource::observed_stage,n);
                    if(needs_reference && n>best_support && permitted[family].count(inputs)){best_observed=&inputs;best_support=n;}
                }
            }
            const auto slot=slots.find(family);if(slot==slots.end())continue;
            auto& selected=chosen[slot->second];
            if(best_observed)selected={family,*best_observed,ActionInputSource::observed_stage,best_support};
            const auto reference=selected.inputs;
            selected.independent_matches=std::max(selected.independent_matches,support[reference]);
            struct Witness {
                const Match* match{};std::uint64_t track{};
                const SequenceReturns* reference{};const SequenceReturns* alternative{};
            };
            struct Difference {PairedGain immediate,horizon;Witness first,continued;};
            std::map<CommandSequence,Difference> pairs;
            for(const auto& [match,group]:sources){
                std::map<CommandSequence,std::pair<Measure,Measure>> tracks;
                for(const auto& [track,variants]:group->physical){
                    budget.step();const auto base_it=variants.find(reference);if(base_it==variants.end())continue;
                    const auto now=base_it->second.score(goals,false),later=base_it->second.score(goals,true);
                    if(!now)continue;
                    for(const auto& [inputs,record]:variants){
                        budget.step();if(inputs==reference || !permitted[family].count(inputs))continue;
                        const auto alternative=record.score(goals,false);if(!alternative)continue;
                        auto& origins=pairs[inputs];
                        const Witness witness{match,track,&base_it->second,&record};
                        if(!origins.first.match)origins.first=witness;
                        auto& pair=tracks[inputs];pair.first.record(*alternative-*now);
                        if(later)if(const auto future=record.score(goals,true)){
                            pair.second.record(*future-*later);
                            if(!origins.continued.match)origins.continued=witness;
                        }
                    }
                }
                for(const auto& [inputs,tracks_for_variant]:tracks){
                    budget.step();
                    auto& pair=pairs[inputs];
                    if(auto delta=tracks_for_variant.first.mean())pair.immediate.add(*delta);
                    if(auto delta=tracks_for_variant.second.mean())pair.horizon.add(*delta);
                }
            }
            double best=goals.minimum_gain;
            for(const auto& [inputs,pair]:pairs){
                budget.step();const bool continuing=goals.future_weight>0. && pair.horizon.count>=minimum;
                const auto& gain=continuing?pair.horizon:pair.immediate;
                if(gain.count<minimum)continue;
                resolved.insert(family); // Broader contexts cannot overturn a supported local comparison.
                const auto lower=gain.conservative();if(lower<=best)continue;
                best=lower;
                const auto& witness=continuing?pair.continued:pair.first;
                const auto& ref=*witness.reference;const auto& candidate=*witness.alternative;
                selected={family,inputs,permitted.at(family).at(inputs),support.at(inputs),
                          ActionInputComparison{reference,gain.count,scope,gain.mean,lower,continuing,witness.match->id,witness.track,
                              continuing?ref.continued_round:ref.round,continuing?ref.continued_tick:ref.tick,
                              continuing?candidate.continued_round:candidate.round,continuing?candidate.continued_tick:candidate.tick}};
            }
        }
        if(resolved.size()==families.size())break;
    }
    if(chosen.empty())throw std::invalid_argument("no currently executable physical action is available");
    return chosen;
}

void ActionCommitment::interrupt(ActionInterruption reason) {
    proposed_.reset();proposed_context_.reset();submitted_.reset();previous_.reset();expected_.reset();
    round_.reset();next_tick_.reset();track_.reset();stages_=0;pending_=reason;
}

OptionSelection ActionCommitment::choose(const ActionOptionModel::Snapshot& model,const ActionOptionContext& ctx,
    const std::vector<MoveId>& legal,MoveId incumbent,const ActionOptionGoals& goals,ActionOptionSignals signals,
    const std::function<void()>& checkpoint) {
    ActionCommitment pending=*this;
    auto selected=pending.choose_next(model,ctx,legal,incumbent,goals,signals,checkpoint);
    *this=std::move(pending);return selected;
}
OptionSelection ActionCommitment::choose_next(const ActionOptionModel::Snapshot& model,const ActionOptionContext& ctx,
    const std::vector<MoveId>& legal,MoveId incumbent,const ActionOptionGoals& goals,ActionOptionSignals signals,
    const std::function<void()>& checkpoint) {
    check(ctx);check(goals);
    QueryBudget budget{checkpoint};budget.step();
    const auto is_legal=[&](MoveId m){return std::any_of(legal.begin(),legal.end(),[&](auto v){budget.step();return v==m;}) && model.allows(ctx,m);};
    auto first=std::find_if(legal.begin(),legal.end(),[&](MoveId m){budget.step();return model.allows(ctx,m);});
    if (first==legal.end()) throw std::invalid_argument("action commitment needs an executable move");
    const MoveId fallback=is_legal(incumbent) ? incumbent : *first;
    auto save=[&](MoveId chosen,unsigned stage,ActionInterruption reason,bool continuation,const ActionOptionEstimate* evidence){
        OptionSelection result{chosen,chosen!=incumbent,continuation,reason!=ActionInterruption::none,reason};
        result.stage=stage;
        if (evidence) {result.independent_matches=evidence->independent_matches;result.score=evidence->score;}
        proposed_=result;proposed_context_=ctx;pending_=ActionInterruption::none;return result;
    };
    const auto stop=signals.emergency ? ActionInterruption::emergency : signals.escaped ? ActionInterruption::escaped :
        signals.discontinuity ? ActionInterruption::discontinuity : ActionInterruption::none;
    if (stop!=ActionInterruption::none) {
        interrupt(stop);
        return save(fallback,0,stop,false,nullptr);
    }
    if (submitted_) {
        if (is_legal(*submitted_)) return *proposed_; // An acknowledged boundary or an explicit interrupt advances the tactic.
        interrupt(ActionInterruption::illegal);
        return save(fallback,0,ActionInterruption::illegal,false,nullptr);
    }
    if (previous_) {
        if (!expected_ || !same_boundary(*expected_,ctx) || (signals.round && round_!=signals.round) ||
            (signals.tick && next_tick_!=signals.tick) || (signals.track && track_!=signals.track))
            interrupt(ActionInterruption::discontinuity);
        else if (stages_>=model.horizon()) interrupt(ActionInterruption::horizon);
    }
    const auto select=[&](const std::vector<ActionOptionEstimate>& scores,bool continuation)->const ActionOptionEstimate* {
        const auto incumbent_score=std::find_if(scores.begin(),scores.end(),[&](const auto& s){budget.step();return s.move==fallback;});
        if (incumbent_score==scores.end()) throw std::logic_error("legal fallback disappeared during option evaluation");
        const auto* best=&*incumbent_score;
        if (best->score) {
            for (const auto& s:scores) {budget.step();if (s.scope==incumbent_score->scope && s.score && *s.score>*best->score) best=&s;}
            if (*best->score<=*incumbent_score->score+goals.minimum_gain) best=&*incumbent_score;
            return best;
        }
        if (continuation) {
            // A formerly committed branch can continue a witnessed positive action when the
            // present baseline never occurred on this branch. Unseen actions have no score.
            for (const auto& s:scores) {budget.step();if (s.score && *s.score>goals.minimum_gain &&
                (!best->score || s.scope>best->scope || (s.scope==best->scope && *s.score>*best->score))) best=&s;}
        }
        return best;
    };
    if (previous_) {
        const auto candidates=model.evaluate_impl(ctx,legal,goals,previous_,checkpoint,ActionOptionModel::Snapshot::Evidence::values);
        const auto* best=select(candidates,true);
        if (best->score && *best->score>=0.) return save(best->move,stages_+1,ActionInterruption::none,true,best);
        interrupt(ActionInterruption::unsupported);
    }
    const auto candidates=model.evaluate_impl(ctx,legal,goals,{},checkpoint,ActionOptionModel::Snapshot::Evidence::values);
    const auto* best=select(candidates,false);
    return save(best->move,1,pending_,false,best);
}

void ActionCommitment::submitted(MoveId actual) {
    if (submitted_ && *submitted_==actual) return;
    if (!proposed_ || proposed_->move!=actual) {
        interrupt(ActionInterruption::execution_mismatch);return;
    }
    submitted_=actual;
}
void ActionCommitment::resolved(const ObservedActionStage& row) {
    if (!submitted_ || !proposed_ || !proposed_context_ || row.origin!=ActionStageOrigin::observed ||
        row.move!=*submitted_ || !row.updates) {
        interrupt(ActionInterruption::execution_mismatch);return;
    }
    check(row);
    if (!same_boundary(*proposed_context_,row.before) || (stages_ && (row.sequence_start || track_!=row.track ||
        round_!=row.round || next_tick_!=row.tick))) {
        interrupt(ActionInterruption::discontinuity);return;
    }
    if (row.terminal || row.escaped) {
        interrupt(row.terminal ? ActionInterruption::terminal : ActionInterruption::escaped);return;
    }
    if (!proposed_->stage) {interrupt(ActionInterruption::none);return;}
    stages_=proposed_->stage;track_=row.track;round_=row.round;next_tick_=row.tick+row.updates;
    previous_=ActionPredecessor{row.move,row.contact};expected_=row.after;
    submitted_.reset();proposed_.reset();proposed_context_.reset();
}

ActionOptionCapture::ActionOptionCapture(std::string id):id_(std::move(id)) {
    if (id_.empty()) throw std::invalid_argument("missing source ID for observed action capture");
}
std::optional<ObservedActionLink> ActionOptionCapture::append(ObservedActionStage row) {
    if (sealed_) throw std::logic_error("action capture is sealed");
    check(row);
    const auto where=last_by_track_.find(row.track);
    std::optional<ObservedActionLink> link;
    if (where!=last_by_track_.end()) {
        const auto& previous=rows_[where->second];
        if (previous.round==row.round && previous.tick==row.tick && equal_rows(previous,row)) return {};
        if (previous.round==row.round && row.tick<previous.tick+previous.updates)
            throw std::invalid_argument("overlapping or conflicting live action stage");
        link=observed_action_link(previous,row);
    }
    const auto count=rows_.size();rows_.push_back(std::move(row));
    try {last_by_track_.insert_or_assign(rows_.back().track,count);}
    catch (...) {rows_.pop_back();throw;}
    return link;
}
bool ActionOptionCapture::finish(ActionOptionModel& model,const ActionOptionJournal* durable) {
    if (sealed_) return false;
    if (rows_.empty()) {sealed_=true;return false;}
    const bool added=model.observe_match(id_,true,rows_,durable);
    sealed_=true;rows_.clear();last_by_track_.clear();return added;
}
void ActionOptionCapture::abandon() {sealed_=true;rows_.clear();last_by_track_.clear();}

namespace {
void journal_check(bool ok) {if (!ok) throw std::runtime_error("invalid or damaged action option journal");}
struct OptionWriter {
    std::string bytes;
    void integer(std::uint64_t value,unsigned width) {
        for (unsigned i=0;i<width;++i) {bytes.push_back(static_cast<char>(value&255));value>>=8;}
    }
    void string(const std::string& value) {integer(value.size(),8);bytes+=value;}
    void real(double v) {
        std::uint64_t bits;
        static_assert(sizeof(v)==sizeof(bits) && std::numeric_limits<double>::is_iec559);
        std::memcpy(&bits,&v,sizeof(v));integer(bits,8);
    }
    void context(const ActionOptionContext& c) {
        integer(c.actor,4);integer(c.opponent,4);integer(c.self_action,4);integer(c.coarse,8);integer(c.detail,8);
        real(c.distance);real(c.resource);integer(c.cancel_open ? (*c.cancel_open ? 2 : 1) : 0,1);
        integer(c.temporal_key.has_value(),1);if (c.temporal_key) integer(*c.temporal_key,8);
    }
    void row(const ObservedActionStage& s) {
        integer(s.track,8);integer(s.round,8);integer(s.tick,8);integer(s.updates,4);context(s.before);context(s.after);
        integer(s.move,4);real(s.utility);integer(static_cast<unsigned>(s.contact),1);
        integer(s.sequence_start | s.terminal<<1 | s.escaped<<2,1);
        for (auto v:{s.startup,s.active,s.recovery}) {integer(v.has_value(),1);if (v) integer(*v,4);}
        integer(s.inputs.size(),8);for (auto v:s.inputs) integer(v,4);
    }
    void finish(){integer(detail::record_checksum(bytes),8);}
};
struct OptionReader {
    std::string_view bytes;
    std::uint64_t integer(unsigned width) {
        journal_check(width<=bytes.size());std::uint64_t v=0;
        for (unsigned i=0;i<width;++i) v|=static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[i]))<<(8*i);
        bytes.remove_prefix(width);return v;
    }
    std::string string() {
        const auto n=integer(8);journal_check(n<=bytes.size());const auto size=static_cast<std::size_t>(n);
        std::string result(bytes.substr(0,size));bytes.remove_prefix(size);return result;
    }
    std::uint32_t u32() {return static_cast<std::uint32_t>(integer(4));}
    bool flag() {const auto value=integer(1);journal_check(value<=1);return value!=0;}
    double real() {const auto bits=integer(8);double v;std::memcpy(&v,&bits,sizeof(v));return v;}
    ActionOptionContext context() {
        ActionOptionContext c;c.actor=u32();c.opponent=u32();c.self_action=u32();c.coarse=integer(8);c.detail=integer(8);
        c.distance=real();c.resource=real();const auto cancel=integer(1);journal_check(cancel<=2);
        if (cancel) c.cancel_open=cancel==2;
        if (flag()) c.temporal_key=integer(8);
        return c;
    }
    ObservedActionStage row() {
        ObservedActionStage s;s.track=integer(8);s.round=integer(8);s.tick=integer(8);s.updates=u32();
        s.before=context();s.after=context();s.move=u32();s.utility=real();const auto contact=integer(1);
        journal_check(contact<=static_cast<unsigned>(ActionContact::whiff));s.contact=static_cast<ActionContact>(contact);
        const auto f=integer(1);journal_check(f<8);s.sequence_start=f&1;s.terminal=f&2;s.escaped=f&4;
        const auto timing=[&]()->std::optional<unsigned>{if (flag()) return u32();return {};};
        s.startup=timing();s.active=timing();s.recovery=timing();
        const auto n=integer(8);journal_check(n<=bytes.size()/4 && (!n || n==s.updates));
        s.inputs.reserve(static_cast<std::size_t>(n));for (std::uint64_t i=0;i<n;++i) s.inputs.push_back(u32());
        s.origin=ActionStageOrigin::observed;check(s);return s;
    }
};
std::string option_filename(const std::string& id) {
    std::ostringstream name;name<<"match-"<<std::hex<<std::setw(16)<<std::setfill('0')<<detail::record_checksum(id)<<".flao";
    return name.str();
}
std::string option_contract(const std::string& schema) {
    OptionWriter w;w.bytes="FLAOCT01";w.string(schema);w.finish();return std::move(w.bytes);
}
void validate_order(const std::vector<ObservedActionStage>& rows) {
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::uint64_t> ends;
    for (const auto& row:rows) {
        check(row);
        auto& end=ends[{row.track,row.round}];
        if (end>row.tick) throw std::invalid_argument("overlapping factual option stages");
        end=row.tick+row.updates;
    }
}
} // namespace

ActionOptionJournal::ActionOptionJournal(std::filesystem::path dir,std::string schema):directory_(std::move(dir)),schema_(std::move(schema)) {
    if (directory_.empty() || schema_.find_first_not_of(" \t\r\n")==std::string::npos)
        throw std::invalid_argument("action journal directory and action schema required");
}
bool ActionOptionJournal::commit(const std::string& id,bool complete,const std::vector<ObservedActionStage>& rows) const {
    if (!complete || id.empty() || rows.empty()) throw std::invalid_argument("incomplete action evidence");
    validate_order(rows);
    OptionWriter w;w.bytes="FLAOEX01";w.string(schema_);w.string(id);w.integer(rows.size(),8);
    for (const auto& s:rows) w.row(s);
    w.finish();std::filesystem::create_directories(directory_);
    detail::publish_immutable_record(directory_/"action-contract.bin",option_contract(schema_));
    return detail::publish_immutable_record(directory_/option_filename(id),w.bytes);
}
std::size_t ActionOptionJournal::restore(ActionOptionModel& model) const {
    if (!std::filesystem::exists(directory_)) return 0;
    std::vector<std::filesystem::path> files;
    for (const auto& e:std::filesystem::directory_iterator(directory_)) if (e.path().extension()==".flao") files.push_back(e.path());
    const auto contract=directory_/"action-contract.bin";
    if (files.empty() && !std::filesystem::exists(contract)) return 0;
    journal_check(detail::read_immutable_record(contract)==option_contract(schema_));
    std::sort(files.begin(),files.end());std::size_t added=0;
    for (const auto& f:files) {
        const std::string blob=detail::read_immutable_record(f);
        journal_check(blob.size()>=16);const std::string_view view=blob;
        const auto payload=view.substr(0,view.size()-8);OptionReader end{view.substr(payload.size())};
        journal_check(payload.substr(0,8)=="FLAOEX01" && detail::record_checksum(payload)==end.integer(8));
        OptionReader r{payload.substr(8)};journal_check(r.string()==schema_);const auto id=r.string();
        journal_check(!id.empty() && f.filename()==option_filename(id));
        const auto n=r.integer(8);journal_check(n && n<=r.bytes.size()/140);
        std::vector<ObservedActionStage> rows;rows.reserve(static_cast<std::size_t>(n));
        for (std::uint64_t i=0;i<n;++i) rows.push_back(r.row());
        journal_check(r.bytes.empty());validate_order(rows);added+=model.observe_match(id,true,rows);
    }
    return added;
}
} // namespace fightlab::strategy
