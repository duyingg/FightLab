#include "battle_world.hpp"
#include "battle_temporal.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

namespace fightlab::strategy {
namespace {
void require(bool ok,const char* detail){if(!ok)throw std::invalid_argument(detail);}
void pulse(const BattleWorldCheckpoint& checkpoint){if(checkpoint)checkpoint();}
bool name(const std::string& value){return value.find_first_not_of(" \n\r\t")!=std::string::npos;}
bool unit(double value){return std::isfinite(value) && value>=0. && value<=1.;}
bool finite(double value){return std::isfinite(value);}
int direction(double change){return (change>1e-9)-(change< -1e-9);}
auto visible_class(const BattleWorldEvent& e) {
    return std::tie(e.self_character,e.foe_character,e.self_action,e.foe_action,e.self_phase,e.foe_phase,
                    e.self_health_direction,e.foe_health_direction,e.self_air,e.foe_air,e.self_corner,e.foe_corner,e.terminal,
                    e.self_fields,e.foe_fields);
}
auto onset_key(const BattleOnset& o){return std::tie(o.observed,o.action,o.offset);}
void validate(const BattleOnset& o,unsigned duration) {
    require(o.action ? o.observed && o.offset>0 && o.offset<=duration : o.offset==0,"invalid world onset");
}
void validate(const BattlePercept& p) {
    require((!p.self_action_frame || battle_knows(p.self_known,BattleField::action_frame)) &&
            (!p.foe_action_frame || battle_knows(p.foe_known,BattleField::action_frame)),"undisclosed action clock");
    require(finite(p.distance) && p.distance>=0. && finite(p.height) && finite(p.closing),"invalid world geometry");
    require(unit(p.self_hp) && unit(p.foe_hp) && unit(p.self_resource) && unit(p.foe_resource),"invalid world health or resource");
    if(p.positions)for(auto v:*p.positions)require(finite(v),"invalid world position");
}
bool both(const BattlePercept& p,BattleField field){return battle_knows(p.self_known,field) && battle_knows(p.foe_known,field);}
bool measurable(const BattlePercept& p) {
    return both(p,BattleField::character) && both(p,BattleField::action) && both(p,BattleField::phase) &&
           both(p,BattleField::position) && both(p,BattleField::hp);
}
template<class T> void sorted_unique(std::vector<T>& values) {
    std::sort(values.begin(),values.end());values.erase(std::unique(values.begin(),values.end()),values.end());
}
void validate_bounds(const BattleWorldBounds& b) {
    require(finite(b.utility_absolute) && b.utility_absolute>=0. && b.utility_absolute<=2.,"invalid certified payoff bound");
    for(auto value:{b.loo_utility_max,b.loo_health_max,b.loo_resource_max,b.loo_position_max,b.loo_distance_max,b.loo_height_max})
        require(!value || (b.calibration_matches>=2 && finite(*value) && *value>=0.),"invalid independent calibration error");
}
void validate_lane(const BattleWorldState& parent,const BattleWorldOutcome& branch) {
    const auto& view=branch.next.view;
    if(!view)return;
    const auto& tag=view->stamp();
    require(tag.tick==branch.next.tick && (tag.origin==BattleEvidenceOrigin::predicted ||
            tag.origin==BattleEvidenceOrigin::hypothetical),"world successor presented as a real observation");
    if(parent.view) {
        const auto& previous=parent.view->stamp();
        require(tag.observer==previous.observer && tag.match_id==previous.match_id && tag.round==previous.round,
                "world successor changed observed lane or round");
    }
}
void validate(const BattleWorldState& parent,const BattleWorldOutcome& branch,const BattleWorldCheckpoint& checkpoint) {
    require(unit(branch.probability) && finite(branch.utility) && std::abs(branch.utility)<=1.,"invalid world branch mass or utility");
    require(branch.updates!=0 && branch.updates<=std::numeric_limits<std::uint64_t>::max()-parent.tick &&
            branch.next.tick==parent.tick+branch.updates,"invalid world prediction clock");
    validate(branch.next.percept);validate(branch.onset,branch.updates);validate_bounds(branch.bounds);
    require(branch.event==battle_world_event(parent.percept,branch.next.percept,branch.terminal,branch.onset),
            "world event differs from predicted observable state or onset");
    require(name(branch.evidence.provider) && (branch.evidence.source==BattleWorldSource::rule ||
            (branch.evidence.matches && branch.evidence.samples>=branch.evidence.matches && name(branch.evidence.source_match))),
            "world branch lacks rule or independent observational support");
    if(branch.terminal)require(branch.next_own.empty() && branch.next_enemy.empty() && branch.witnessed_next_joints.empty() && branch.followup_replies.empty(),
                               "terminal world branch exposes continuing actions");
    validate_battle_followups(branch.followup_replies,checkpoint);
    validate_lane(parent,branch);
}

// Only publicly measured moving bodies with known velocities can be extrapolated
// without a rule backend. New spawns, collisions, fighter boxes and timer outcomes
// are unknown. A timer or object that already expired is never extended.
std::shared_ptr<const BattlePublicView> projected_scene(const BattlePublicView& origin,std::uint64_t tick,
                                                        const BattleWorldCheckpoint& checkpoint) {
    const auto& old=origin.stamp();
    auto stamp=old;stamp.tick=tick;stamp.game_frame.reset();stamp.origin=BattleEvidenceOrigin::predicted;stamp.source="public-motion";
    BattleSensing sensing;const auto seat=static_cast<unsigned>(old.observer);
    if(origin.entities().extent.coverage!=BattleCoverage::missing)sensing.entity_extent[seat].coverage=BattleCoverage::partial;
    if(origin.events().extent.coverage!=BattleCoverage::missing)sensing.event_extent[seat].coverage=BattleCoverage::partial;
    const double elapsed=double(tick-old.tick);
    for(const auto& e:origin.entities().items) {
        pulse(checkpoint);
        if(!e.position || !e.velocity || (e.active && e.active->last && *e.active->last<tick))continue;
        const double dx=e.velocity->x*elapsed,dy=e.velocity->y*elapsed;
        const BattlePoint next{e.position->x+dx,e.position->y+dy};
        if(!finite(next.x) || !finite(next.y))continue;
        auto moved=e;moved.position=next;moved.sample.reset();
        // Public body translation alone cannot verify that its attack remains active.
        moved.attacks={};
        BattleDisclosure<BattleEntity> item;item.per_seat[seat]=std::move(moved);sensing.entities.push_back(std::move(item));
    }
    for(const auto& e:origin.events().items) {
        pulse(checkpoint);
        if(e.possible_updates.last && *e.possible_updates.last<tick)continue;
        auto pending=e;pending.possible_updates.first=std::max(pending.possible_updates.first,tick);
        BattleDisclosure<BattleDelayedEvent> d;d.per_seat[seat]=std::move(pending);sensing.events.push_back(std::move(d));
    }
    return make_battle_public_view(std::move(stamp),sensing);
}
struct WorldHash {
    std::size_t value=0;
    template<class T> void add(const T& v) {
        value^=std::hash<T>{}(v)+std::size_t(0x9e3779b9u)+(value<<6)+(value>>2);
    }
    template<class T,std::size_t N> void add(const std::array<T,N>& a){for(const auto& x:a)add(x);}
    template<class T> void add(const std::optional<T>& v){add(v.has_value());if(v)add(*v);}
};
std::size_t digest_key(const BattleWorldState& s,MoveId own,MoveId enemy) {
    WorldHash h;
    std::apply([&](const auto&... x){(h.add(x),...);},battle_percept_fields(s.percept));
    h.add(s.command_inputs.size());for(auto key:s.command_inputs)h.add(key);
    h.add(s.tick);h.add(own);h.add(enemy);h.add(s.view.get());h.add(s.rule_state.get());h.add(s.view_owner_extra_bytes);return h.value;
}
template<class T> struct WorldIdentity {
    const T* address{};
    std::weak_ptr<const T> owner;
    explicit WorldIdentity(const std::shared_ptr<const T>& p):address(p.get()),owner(p) {}
    bool same(const std::shared_ptr<const T>& p) const {
        if(address!=p.get())return false;
        if(!address)return true;
        return !owner.expired() && !owner.owner_before(p) && !p.owner_before(owner);
    }
};
struct WorldEntry {
    BattlePercept percept;
    std::uint64_t tick;
    MoveId own,enemy;
    WorldIdentity<BattlePublicView> view;
    WorldIdentity<BattleWorldRuleState> rules;
    std::optional<std::size_t> extra_view;
    std::vector<MoveId> command_inputs;
    std::shared_ptr<const BattleWorldPrediction> value;
    std::size_t bytes{};
    WorldEntry(const BattleWorldState& s,MoveId a,MoveId b,std::shared_ptr<const BattleWorldPrediction> prediction,std::size_t n)
        :percept(s.percept),tick(s.tick),own(a),enemy(b),view(s.view),rules(s.rule_state),extra_view(s.view_owner_extra_bytes),
         command_inputs(s.command_inputs),value(std::move(prediction)),bytes(n){}
    bool matches(const BattleWorldState& s,MoveId a,MoveId b) const {
        return tick==s.tick && own==a && enemy==b && extra_view==s.view_owner_extra_bytes && view.same(s.view) && rules.same(s.rule_state) &&
               command_inputs==s.command_inputs && battle_percept_fields(percept)==battle_percept_fields(s.percept);
    }
};
struct ByteLimit {
    std::size_t maximum,used{};
    bool add(std::size_t count,std::size_t element=1) {
        if(!element || count>(maximum-used)/element)return false;
        used+=count*element;return true;
    }
    template<class T> bool vector(const std::vector<T>& v){return add(v.capacity(),sizeof(T)) && add(32);}
    bool string(const std::string& s){return add(s.capacity()) && add(32);}
};
bool measure_view(ByteLimit& limit,const BattlePublicView& view,const BattleWorldCheckpoint& checkpoint) {
    if(!limit.add(1,sizeof(view)+64) || !limit.string(view.stamp().match_id) || !limit.string(view.stamp().source) ||
       !limit.vector(view.entities().items) || !limit.vector(view.events().items))return false;
    for(const auto* f:{&view.self(),&view.foe()}) {
        if(!limit.vector(f->constraints) || !limit.vector(f->resources) || !limit.vector(f->attacks.items) ||
           !limit.vector(f->hurts.items))return false;
    }
    for(const auto& object:view.entities().items){pulse(checkpoint);if(!limit.vector(object.attacks.items))return false;}
    return true;
}
bool measurable_identity(const BattleWorldState& s) {
    const bool view=s.view?s.view.use_count()>0:s.view.use_count()==0;
    const bool rules=s.rule_state?(s.rule_state.use_count()>0 && s.rule_state->cache_bytes().has_value()):s.rule_state.use_count()==0;
    return view && rules;
}
std::optional<std::size_t> retained_bytes(const BattleWorldPrediction& prediction,const BattleWorldState& query,std::size_t slot_limit,
                                        const BattleWorldCheckpoint& checkpoint) {
    ByteLimit b{slot_limit};
    if(!b.add(1,sizeof(WorldEntry)+sizeof(BattleWorldPrediction)+128) || !b.vector(prediction.outcomes) || !b.vector(query.command_inputs))return {};
    for(const auto& edge:prediction.outcomes) {
        pulse(checkpoint);
        if(!b.vector(edge.next_own) || !b.vector(edge.next_enemy) || !b.vector(edge.next.command_inputs) || !b.vector(edge.witnessed_next_joints) || !b.vector(edge.followup_replies) ||
           !b.string(edge.evidence.provider) || !b.string(edge.evidence.source_match) || !b.string(edge.evidence.source_opponent) ||
           !b.string(edge.scene_evidence))return {};
        if(!measurable_identity(edge.next))return {};
        if(edge.next.view && (!edge.next.view_owner_extra_bytes || !b.add(*edge.next.view_owner_extra_bytes) ||
                             !measure_view(b,*edge.next.view,checkpoint)))return {};
        if(edge.next.rule_state) {
            const auto bound=edge.next.rule_state->cache_bytes();
            if(!bound || !b.add(*bound) || !b.add(64))return {};
        }
    }
    return b.used;
}
} // namespace

void validate_battle_followups(const std::vector<BattleFollowupReply>& rows,const BattleWorldCheckpoint& checkpoint){
    const BattleFollowupReply* previous=nullptr;
    long double total=0.;
    for(const auto& entry:rows){
        pulse(checkpoint);
        require(!previous || std::tie(previous->command,previous->reply)<std::tie(entry.command,entry.reply),
                "duplicate or unordered conditional follow-up");
        if(!previous || previous->command!=entry.command)total=0.;
        else require(previous->matches==entry.matches,"inconsistent conditional follow-up match count");
        require(entry.matches && finite(entry.match_weight) && entry.match_weight>0.,"invalid conditional follow-up support");
        total+=entry.match_weight;
        require(total<=entry.matches*(1.+1e-10),"conditional follow-up exceeds independent match support");
        previous=&entry;
    }
}

struct BattleWorldModel::Cache {
    using Entry=std::shared_ptr<const WorldEntry>;
    const BattleWorldCacheOptions options;
    std::vector<Entry> slots;
    std::size_t slot_limit{};
    std::mutex mutex;
    std::atomic<std::uint64_t> hits{},misses{},bypasses{},contentions{},insertions{},evictions{};
    std::atomic<std::size_t> resident{},bytes{};
    Cache(const BattleWorldCacheOptions& options,bool enabled):options(options) {
        if(!enabled || !options.max_entries || !options.max_bytes)return;
        const auto count=std::min(options.max_entries,options.max_bytes/(sizeof(Entry)+sizeof(WorldEntry)+256));
        if(!count)return;
        slots.resize(count);
        const auto slot_storage=slots.capacity()*sizeof(Entry);
        if(slot_storage>=options.max_bytes){slots.clear();return;}
        slot_limit=(options.max_bytes-slot_storage)/count;bytes.store(slot_storage,std::memory_order_relaxed);
    }
    std::shared_ptr<const BattleWorldPrediction> lookup(std::size_t slot,const BattleWorldState& state,MoveId own,MoveId enemy) {
        std::unique_lock<std::mutex> lock(mutex,std::try_to_lock);
        if(!lock){++contentions;return {};}
        const auto& entry=slots[slot];
        if(entry && entry->matches(state,own,enemy)){++hits;return entry->value;}
        ++misses;return {};
    }
    std::shared_ptr<const BattleWorldPrediction> admit(std::size_t slot,const BattleWorldState& state,MoveId own,MoveId enemy,
                                                       std::shared_ptr<const BattleWorldPrediction> result,std::size_t size) {
        Entry offered=std::make_shared<WorldEntry>(state,own,enemy,result,size);
        std::unique_lock<std::mutex> lock(mutex,std::try_to_lock);
        if(!lock){++contentions;return result;}
        auto& current=slots[slot];
        if(current && current->matches(state,own,enemy))return current->value;
        if(current){++evictions;bytes.fetch_sub(current->bytes,std::memory_order_relaxed);}else ++resident;
        current.swap(offered);bytes.fetch_add(size,std::memory_order_relaxed);++insertions;
        // Let a displaced prediction and its optional backend snapshots release
        // outside the publication lock; concurrent readers already own theirs.
        lock.unlock();return result;
    }
};

bool BattleWorldEvent::operator<(const BattleWorldEvent& rhs) const {
    if(visible_class(*this)!=visible_class(rhs))return visible_class(*this)<visible_class(rhs);
    return onset_key(onset)<onset_key(rhs.onset);
}
bool BattleWorldEvent::operator==(const BattleWorldEvent& rhs) const {
    return visible_class(*this)==visible_class(rhs) && onset_key(onset)==onset_key(rhs.onset);
}
BattleWorldEvent battle_world_event(const BattlePercept& b,const BattlePercept& a,bool terminal,BattleOnset onset) {
    constexpr auto relevant=static_cast<unsigned>(BattleField::character)|static_cast<unsigned>(BattleField::action)|
        static_cast<unsigned>(BattleField::phase)|static_cast<unsigned>(BattleField::position)|static_cast<unsigned>(BattleField::hp);
    const int own=battle_knows(b.self_known&a.self_known,BattleField::hp)?direction(a.self_hp-b.self_hp):2;
    const int foe=battle_knows(b.foe_known&a.foe_known,BattleField::hp)?direction(a.foe_hp-b.foe_hp):2;
    return {a.self_character,a.foe_character,a.self_action,a.foe_action,a.self_phase,a.foe_phase,
            own,foe,a.self_air,a.foe_air,a.self_corner,a.foe_corner,terminal,onset,
            std::uint16_t(a.self_known&relevant),std::uint16_t(a.foe_known&relevant)};
}
bool BattleWorldRemainder::allows(const BattleWorldEvent& event) const {
    // An unmeasured onset overlaps every concrete onset with the same visible endpoint.
    auto lower=event;lower.onset={};
    auto at=std::lower_bound(claimed.begin(),claimed.end(),lower);
    if(at==claimed.end() || visible_class(*at)!=visible_class(event))return true;
    if(!at->onset.observed || !event.onset.observed)return false;
    return !std::binary_search(at,claimed.end(),event);
}
RuleBattleWorld::RuleBattleWorld(std::string rule_name,BattleWorldRuleQuery rule,bool immutable)
    :name_(std::move(rule_name)),rule_(std::move(rule)),immutable_(immutable){
    require(name(name_) && bool(rule_),"a rule world requires a rule identity and transition function");
}
BattleWorldPrediction RuleBattleWorld::predict(const BattleWorldState& state,MoveId own,MoveId enemy,
                                             const BattleWorldRemainder& remainder,const BattleWorldCheckpoint& checkpoint) const {
    pulse(checkpoint);validate(state.percept);
    require(unit(remainder.mass) && std::is_sorted(remainder.claimed.begin(),remainder.claimed.end()),"invalid rule remainder");
    if(remainder.mass==0.)return {};
    auto distribution=rule_(state,own,enemy,checkpoint);
    require(unit(distribution.unknown_mass),"invalid unknown rule mass");
    BattleWorldPrediction conditional;
    long double all=distribution.unknown_mass,eligible=distribution.unknown_mass;
    for(auto& edge:distribution.outcomes){
        pulse(checkpoint);
        edge.evidence.source=BattleWorldSource::rule;edge.evidence.provider=name_;
        edge.event=battle_world_event(state.percept,edge.next.percept,edge.terminal,edge.onset);
        validate(state,edge,checkpoint);all+=edge.probability;
        if(!edge.probability || !remainder.allows(edge.event))continue;
        eligible+=edge.probability;conditional.outcomes.push_back(std::move(edge));
    }
    require(std::abs(all-1.L)<1e-8L,"unconditional rule outcomes and unknown mass must sum to one");
    if(eligible<=0.)return {};
    conditional.unknown_mass=double(distribution.unknown_mass/eligible);
    for(auto& e:conditional.outcomes){pulse(checkpoint);e.probability=double(e.probability/eligible);}
    return conditional;
}
BattleWorldModel::BattleWorldModel(std::vector<std::shared_ptr<const BattleWorldProvider>> providers,BattleWorldLegalQuery legal,
                                 BattleWorldSceneAdvance scene,BattleWorldCacheOptions cache)
    :providers_(std::move(providers)),legal_(std::move(legal)),scene_(std::move(scene)) {
    for(const auto& p:providers_)require(bool(p),"null world provider");
    const bool safe=(!legal_ && !scene_ || cache.immutable_callbacks) &&
        std::all_of(providers_.begin(),providers_.end(),[](const auto& p){return p->cacheable();});
    cache_=std::make_shared<Cache>(cache,safe);
}
std::shared_ptr<const BattleWorldModel> BattleWorldModel::with_fallback(std::shared_ptr<const BattleWorldProvider> extra) const {
    auto providers=providers_;
    providers.push_back(std::move(extra));
    return std::make_shared<const BattleWorldModel>(std::move(providers),legal_,scene_,cache_->options);
}
BattleWorldRemainder BattleWorldModel::remainder(const BattleWorldPrediction& prediction,const BattleWorldCheckpoint& checkpoint) {
    BattleWorldRemainder r;r.mass=prediction.unknown_mass;
    for(const auto& outcome:prediction.outcomes){pulse(checkpoint);if(outcome.probability>0.)r.claimed.push_back(outcome.event);}
    sorted_unique(r.claimed);return r;
}
BattleWorldPrediction BattleWorldModel::compute(const BattleWorldState& state,MoveId own,MoveId enemy,
                                               const BattleWorldCheckpoint& checkpoint) const {
    validate(state.percept);
    require(!state.view || state.view->stamp().tick==state.tick,"stale public world snapshot");
    BattleWorldPrediction result;
    for(const auto& provider:providers_) {
        pulse(checkpoint);
        if(result.unknown_mass<=0.)break;
        const auto left=remainder(result,checkpoint);
        auto conditional=provider->predict(state,own,enemy,left,checkpoint);
        require(unit(conditional.unknown_mass),"invalid provider unknown mass");
        long double sum=conditional.unknown_mass,accepted=0.;
        for(auto& branch:conditional.outcomes) {
            pulse(checkpoint);validate(state,branch,checkpoint);sum+=branch.probability;
            if(!branch.probability)continue;
            require(left.allows(branch.event),"world provider returned an already claimed event");
            if(scene_ && (!branch.next.view || !branch.next.rule_state)) {
                if(auto scene=scene_(state,own,enemy,branch,checkpoint)) {
                    if(!branch.next.view){
                        branch.next.view=std::move(scene->view);
                        branch.next.view_owner_extra_bytes=scene->view_owner_extra_bytes;
                    }
                    if(!branch.next.rule_state)branch.next.rule_state=std::move(scene->rule_state);
                    if(!scene->evidence.empty())branch.scene_evidence=std::move(scene->evidence);
                }
            }
            // An opaque rules state cannot be silently carried forward, dropped
            // or adapted to an unrelated numerical successor. Preserve unresolved mass.
            if(!branch.terminal && state.rule_state && !branch.next.rule_state)continue;
            if(state.view && !branch.next.view) {
                branch.next.view=projected_scene(*state.view,branch.next.tick,checkpoint);
                branch.next.view_owner_extra_bytes=0;
                if(branch.scene_evidence.empty())branch.scene_evidence="partial public constant-velocity projection";
            }
            branch.next.command_inputs={}; // A future decision supplies its own selected command.
            validate_lane(state,branch);
            if(!branch.terminal && legal_)if(auto menu=legal_(branch.next,checkpoint)) {
                auto merge=[](auto& known,bool& complete,auto& supplied,bool supplied_complete){
                    if(supplied_complete){known=std::move(supplied);complete=true;}
                    else if(!complete)known.insert(known.end(),supplied.begin(),supplied.end());
                };
                merge(branch.next_own,branch.own_legal_complete,menu->own,menu->own_complete);
                merge(branch.next_enemy,branch.enemy_legal_complete,menu->enemy,menu->enemy_complete);
            }
            sorted_unique(branch.next_own);sorted_unique(branch.next_enemy);
            if(branch.terminal){branch.own_legal_complete=true;branch.enemy_legal_complete=true;}
            if(branch.own_legal_complete || branch.enemy_legal_complete) {
                auto& joints=branch.witnessed_next_joints;
                auto excluded=[&](MoveId own,MoveId reply){
                    return (branch.own_legal_complete && !std::binary_search(branch.next_own.begin(),branch.next_own.end(),own)) ||
                           (branch.enemy_legal_complete && !std::binary_search(branch.next_enemy.begin(),branch.next_enemy.end(),reply));
                };
                joints.erase(std::remove_if(joints.begin(),joints.end(),[&](const auto& p){return excluded(p.first,p.second);}),joints.end());
                auto& replies=branch.followup_replies;
                replies.erase(std::remove_if(replies.begin(),replies.end(),[&](const auto& p){return excluded(p.command,p.reply);}),replies.end());
            }
            branch.probability*=left.mass;accepted+=branch.probability;
            result.outcomes.push_back(std::move(branch));
        }
        require(std::abs(sum-1.L)<1e-8L,"conditional world probabilities and unknown mass must sum to one");
        result.unknown_mass=std::clamp(left.mass-double(accepted),0.,1.);
    }
    return result;
}

std::shared_ptr<const BattleWorldPrediction> BattleWorldModel::predict_shared(const BattleWorldState& state,MoveId own,
    MoveId enemy,const BattleWorldCheckpoint& checkpoint) const {
    pulse(checkpoint);validate(state.percept);
    require(!state.view || state.view->stamp().tick==state.tick,"stale public world snapshot");
    if(cache_->slots.empty() || !measurable_identity(state)) {
        ++cache_->bypasses;
        auto result=std::make_shared<const BattleWorldPrediction>(compute(state,own,enemy,checkpoint));
        pulse(checkpoint);return result;
    }
    const auto slot=digest_key(state,own,enemy)%cache_->slots.size();
    if(auto hit=cache_->lookup(slot,state,own,enemy)){pulse(checkpoint);return hit;}
    // No mutex is held during model execution, scene projection or size admission.
    auto result=std::make_shared<const BattleWorldPrediction>(compute(state,own,enemy,checkpoint));
    const auto size=retained_bytes(*result,state,cache_->slot_limit,checkpoint);
    pulse(checkpoint); // Never publish a partial or cancelled cooperative evaluation.
    if(!size){++cache_->bypasses;return result;}
    return cache_->admit(slot,state,own,enemy,std::move(result),*size);
}
BattleWorldPrediction BattleWorldModel::predict(const BattleWorldState& state,MoveId own,MoveId enemy,
                                                const BattleWorldCheckpoint& checkpoint) const {
    if(cache_->slots.empty() || !measurable_identity(state)){
        ++cache_->bypasses;pulse(checkpoint);auto result=compute(state,own,enemy,checkpoint);pulse(checkpoint);return result;
    }
    auto frozen=predict_shared(state,own,enemy,checkpoint);
    BattleWorldPrediction result;result.unknown_mass=frozen->unknown_mass;result.outcomes.reserve(frozen->outcomes.size());
    for(const auto& outcome:frozen->outcomes){pulse(checkpoint);result.outcomes.push_back(outcome);}
    pulse(checkpoint);return result;
}
BattleWorldCacheStats BattleWorldModel::cache_stats() const noexcept {
    constexpr auto read=std::memory_order_relaxed;
    return {cache_->hits.load(read),cache_->misses.load(read),cache_->bypasses.load(read),cache_->contentions.load(read),
            cache_->insertions.load(read),cache_->evictions.load(read),cache_->resident.load(read),cache_->bytes.load(read)};
}

namespace {
struct WorldKey {
    unsigned level{};
    std::uint64_t coarse{},detail{},temporal{};
    MoveId self{},foe{},self_phase{},foe_phase{},self_action{},foe_action{},own{},enemy{};
    std::optional<std::uint32_t> foe_clock;
    std::vector<MoveId> inputs;
    auto fields() const{return std::tie(level,coarse,detail,temporal,self,foe,self_phase,foe_phase,self_action,foe_action,own,enemy,foe_clock,inputs);}
    bool operator<(const WorldKey& b) const{return fields()<b.fields();}
    bool operator==(const WorldKey& b) const{return fields()==b.fields();}
};
WorldKey world_key(const BattlePercept& p,MoveId own,MoveId enemy,unsigned level,const std::vector<MoveId>& inputs) {
    return {level,p.coarse,level>=3?p.detail:0,level==4?p.temporal_key.value_or(0):0,
            p.self_character,p.foe_character,p.self_phase,p.foe_phase,
            level>=2?p.self_action:0,level>=2?p.foe_action:0,own,enemy,(level==5 || level==7)?p.foe_action_frame:std::nullopt,
            level>=6?inputs:std::vector<MoveId>{}};
}
// Horizontal displacement is expressed towards the opponent, so opposite
// sides of the arena contribute consistently. Absent coordinates stay absent.
enum Feature:std::size_t {
    self_hp,foe_hp,self_resource,foe_resource,distance,height,self_dx,self_dy,foe_dx,foe_dy,
    self_landing_y,foe_landing_y,closing,utility_residual,raw_utility,feature_count
};
using Features=std::array<std::optional<double>,feature_count>;
int orientation(const BattlePercept& p) {return p.positions?direction((*p.positions)[2]-(*p.positions)[0]):0;}
Features measurements(const BattleExperience& row) {
    const auto& a=row.before;const auto& b=row.after;
    Features v{};
    v[self_hp]=b.self_hp-a.self_hp;v[foe_hp]=b.foe_hp-a.foe_hp;
    if(battle_knows(a.self_known,BattleField::resource) && battle_knows(b.self_known,BattleField::resource))
        v[self_resource]=b.self_resource-a.self_resource;
    if(battle_knows(a.foe_known,BattleField::resource) && battle_knows(b.foe_known,BattleField::resource))
        v[foe_resource]=b.foe_resource-a.foe_resource;
    v[distance]=b.distance-a.distance;v[height]=b.height-a.height;
    if(a.positions && b.positions) {
        const auto& first=*a.positions;const auto& last=*b.positions;const auto side=orientation(a);
        if(side){v[self_dx]=(last[0]-first[0])*side;v[foe_dx]=(last[2]-first[2])*side;}
        v[self_dy]=last[1]-first[1];v[foe_dy]=last[3]-first[3];
        if(!b.self_air)v[self_landing_y]=last[1];
        if(!b.foe_air)v[foe_landing_y]=last[3];
    }
    if(b.motion_known)v[closing]=b.closing;
    v[raw_utility]=row.utility;v[utility_residual]=row.utility-battle_exchange(a,b);
    return v;
}
struct Moment {
    std::size_t n{};long double sum{};
    double lo=std::numeric_limits<double>::infinity(),hi=-std::numeric_limits<double>::infinity();
    void add(double value){require(finite(value),"nonfinite observed world transition");++n;sum+=value;lo=std::min(lo,value);hi=std::max(hi,value);}
};
struct SourceEvent {
    std::size_t n{},bucket_samples{};
    std::array<Moment,feature_count> feature;
    Moment before_self_hp,before_foe_hp;
    // The unknown key pools all contacts. A measured contact also contributes to its own conditional law.
    std::map<ActionContact,std::map<MoveId,std::map<MoveId,std::size_t>>> followups;
};
struct Fit {
    BattleWorldEvent event;
    double probability{};
    Features mean,loo;
    std::array<std::size_t,feature_count> feature_matches{};
    std::size_t matches{},samples{},game{};
    unsigned lane{};
    std::uint64_t round{},tick{};
    std::vector<BattleFollowupReply> followups;
    std::map<ActionContact,std::vector<BattleFollowupReply>> contact_followups;
    std::array<std::optional<std::uint32_t>,2> before_clocks,after_clocks;
};
struct SourceReference {std::size_t game{},row{};std::optional<std::size_t> next;};
struct Indexed {WorldKey key;SourceReference source;};
struct Bin {std::vector<Fit> fits;double reserved{};std::optional<BattlePersistenceComparison> validation;};
struct Builder {
    std::map<std::size_t,SourceEvent> by_match;
    std::optional<SourceReference> witness;
    std::size_t samples{};
    std::array<std::optional<std::uint32_t>,2> before_clocks,after_clocks;
    void clocks(const BattleExperience& row){
        auto agree=[&](auto& stored,const auto& sample){
            if(!samples)stored=sample;
            else if(stored!=sample)stored.reset();
        };
        agree(before_clocks[0],row.before.self_action_frame);agree(before_clocks[1],row.before.foe_action_frame);
        agree(after_clocks[0],row.after.self_action_frame);agree(after_clocks[1],row.after.foe_action_frame);
    }
};
// The same source state can appear at an end and the next start only if their
// publicly represented values agree. No sequence joins across dropped rows.
bool same_observation(const BattlePercept& a,const BattlePercept& b) {
    return a.coarse==b.coarse && a.detail==b.detail && a.self_known==b.self_known && a.foe_known==b.foe_known &&
        a.self_character==b.self_character && a.foe_character==b.foe_character &&
        a.self_action==b.self_action && a.foe_action==b.foe_action && a.self_phase==b.self_phase && a.foe_phase==b.foe_phase &&
        a.distance==b.distance && a.height==b.height && a.self_hp==b.self_hp && a.foe_hp==b.foe_hp &&
        a.motion_known==b.motion_known && (!a.motion_known || a.closing==b.closing) &&
        a.self_air==b.self_air && a.foe_air==b.foe_air && a.self_corner==b.self_corner && a.foe_corner==b.foe_corner &&
        a.self_resource==b.self_resource && a.foe_resource==b.foe_resource && a.positions==b.positions &&
        a.self_action_frame==b.self_action_frame && a.foe_action_frame==b.foe_action_frame &&
        (!a.temporal_key || !b.temporal_key || a.temporal_key==b.temporal_key);
}
Fit fit(const BattleWorldEvent& event,const Builder& source,const std::vector<BattleMatch>& games,
        std::size_t population,std::size_t minimum,const BattleWorldCheckpoint& checkpoint) {
    Fit out;out.event=event;out.matches=source.by_match.size();out.samples=source.samples;
    out.before_clocks=source.before_clocks;out.after_clocks=source.after_clocks;
    const auto chosen=*source.witness;const auto& witness=games[chosen.game].rows[chosen.row];
    out.game=chosen.game;out.lane=games[chosen.game].lane(witness);out.round=witness.round;out.tick=witness.tick;
    std::map<std::pair<ActionContact,MoveId>,std::size_t> followup_matches;
    std::map<std::tuple<ActionContact,MoveId,MoveId>,double> followup_weights;
    std::array<long double,feature_count> weights{},sums{};
    std::array<std::size_t,feature_count> sources{};
    long double mass=0.;
    for(const auto& entry:source.by_match) {
        pulse(checkpoint);
        const auto& group=entry.second;
        for(const auto& [contact,commands]:group.followups)for(const auto& [command,counts]:commands){
            pulse(checkpoint);
            std::size_t total=0;
            for(const auto& [reply,count]:counts)total+=count;
            ++followup_matches[{contact,command}];
            for(const auto& [reply,count]:counts)followup_weights[{contact,command,reply}]+=double(count)/total;
        }
        const long double scale=1.L/group.bucket_samples;
        mass+=group.n*scale;
        for(std::size_t i=0;i<feature_count;++i) {
            const auto& m=group.feature[i];if(!m.n)continue;
            ++sources[i];weights[i]+=m.n*scale;sums[i]+=m.sum*scale;
        }
    }
    out.probability=double(mass/population);
    for(const auto& [joint,weight]:followup_weights){
        const auto& [contact,command,reply]=joint;
        const auto n=followup_matches.at({contact,command});
        if(contact!=ActionContact::unknown && n<minimum)continue;
        auto& replies=contact==ActionContact::unknown?out.followups:out.contact_followups[contact];
        replies.push_back({command,reply,weight,n});
    }
    out.feature_matches=sources;
    for(std::size_t i=0;i<feature_count;++i)
        if(sources[i]>=minimum)out.mean[i]=double(sums[i]/weights[i]);
    // Independent match leave-out residuals. Each historical match has total
    // weight one at this source bucket, even if it remained there for many updates.
    for(const auto& entry:source.by_match) {
        pulse(checkpoint);
        const auto& group=entry.second;const long double scale=1.L/group.bucket_samples;
        auto leave_out=[&](Feature i)->std::optional<double>{
            const auto& m=group.feature[i];const auto remaining=weights[i]-m.n*scale;
            if(sources[i]<2 || !m.n || remaining<=0.)return {};
            return double((sums[i]-m.sum*scale)/remaining);
        };
        for(std::size_t i=0;i<feature_count;++i) {
            const auto& m=group.feature[i];const auto held_mean=leave_out(Feature(i));
            if(!held_mean || !out.mean[i] || i==raw_utility)continue;
            const double error=std::max(std::abs(m.lo-*held_mean),std::abs(m.hi-*held_mean));
            out.loo[i]=std::max(out.loo[i].value_or(0.),error);
        }
        const auto own=leave_out(self_hp),foe=leave_out(foe_hp),residual=leave_out(utility_residual);
        if(own && foe && residual) {
            // Account for HP saturation at either boundary for every held-out
            // start, using monotonic clipped changes over its observed HP interval.
            auto change=[](double hp,double d){return std::clamp(hp+d,0.,1.)-hp;};
            const double lo=std::clamp(change(group.before_self_hp.hi,*own)-change(group.before_foe_hp.lo,*foe)+*residual,-1.,1.);
            const double hi=std::clamp(change(group.before_self_hp.lo,*own)-change(group.before_foe_hp.hi,*foe)+*residual,-1.,1.);
            const auto& utility=group.feature[raw_utility];
            out.loo[raw_utility]=std::max({out.loo[raw_utility].value_or(0.),std::abs(utility.lo-hi),std::abs(utility.hi-lo)});
        }
    }
    return out;
}
std::optional<double> largest(const Features& values,std::initializer_list<Feature> indices) {
    std::optional<double> max;
    for(auto i:indices) {
        if(!values[i])return {};
        if(!max || *values[i]>*max)max=values[i];
    }
    return max;
}
void predict_resource(double& result,std::uint16_t& known,const std::optional<double>& delta) {
    if(delta && battle_knows(known,BattleField::resource))result=std::clamp(result+*delta,0.,1.);
    else {result=0.;known&=~static_cast<std::uint16_t>(BattleField::resource);}
}
std::optional<BattlePercept> advance(const BattlePercept& start,const Fit& f) {
    const auto& e=f.event;const auto& v=f.mean;
    if(!v[self_hp] || !v[foe_hp] || !v[distance] || !v[height] || !v[utility_residual])return {};
    auto next=start;next.temporal_key.reset();next.positions.reset();
    next.self_action_frame=start.self_action_frame && start.self_action_frame==f.before_clocks[0]?f.after_clocks[0]:std::nullopt;
    next.foe_action_frame=start.foe_action_frame && start.foe_action_frame==f.before_clocks[1]?f.after_clocks[1]:std::nullopt;
    next.self_character=e.self_character;next.foe_character=e.foe_character;
    next.self_action=e.self_action;next.foe_action=e.foe_action;next.self_phase=e.self_phase;next.foe_phase=e.foe_phase;
    next.self_air=e.self_air;next.foe_air=e.foe_air;next.self_corner=e.self_corner;next.foe_corner=e.foe_corner;
    next.self_hp=std::clamp(start.self_hp+*v[self_hp],0.,1.);next.foe_hp=std::clamp(start.foe_hp+*v[foe_hp],0.,1.);
    predict_resource(next.self_resource,next.self_known,v[self_resource]);
    predict_resource(next.foe_resource,next.foe_known,v[foe_resource]);
    next.distance=std::max(0.,start.distance+*v[distance]);next.height=start.height+*v[height];
    next.motion_known=v[closing].has_value();next.closing=v[closing].value_or(0.);
    const int side=orientation(start);
    if(side && v[self_dx] && v[self_dy] && v[foe_dx] && v[foe_dy]) {
        auto positions=*start.positions;
        positions[0]+=side*(*v[self_dx]);positions[2]+=side*(*v[foe_dx]);
        positions[1]=e.self_air || !v[self_landing_y]?positions[1]+*v[self_dy]:*v[self_landing_y];
        positions[3]=e.foe_air || !v[foe_landing_y]?positions[3]+*v[foe_dy]:*v[foe_landing_y];
        if(!std::all_of(positions.begin(),positions.end(),finite))return {};
        if((positions[1]>.001)!=e.self_air || (positions[3]>.001)!=e.foe_air)return {};
        next.positions=positions;next.distance=std::abs(positions[2]-positions[0]);next.height=positions[3]-positions[1];
        next.self_corner=positions[0]<.10 || positions[0]>.90;next.foe_corner=positions[2]<.10 || positions[2]>.90;
    }
    if(!finite(next.distance) || !finite(next.height) || !(battle_world_event(start,next,e.terminal,e.onset)==e))return {};
    refresh_battle_keys(next);return next;
}

// Independent scores for the entire pre-action law: the actual held event is never
// used to choose a branch. Removing a source removes both of its seats and all its ticks.
BattlePersistenceComparison compare_persistence(const std::map<BattleWorldEvent,Builder>& classes,
    const std::map<std::size_t,std::size_t>& totals,const std::vector<Indexed>& ordered,
    std::size_t first,std::size_t end,const std::vector<BattleMatch>& games,std::size_t minimum,
    const BattleWorldCheckpoint& checkpoint){
    BattlePersistenceComparison result;
    if(totals.size()<std::max(std::size_t{3},minimum+1))return result;
    std::size_t cursor=first,scored_matches=0,non_regressing_matches=0;
    for(const auto& [held,count]:totals){
        pulse(checkpoint);
        std::vector<Fit> folds;
        for(const auto& [event,group]:classes){
            if(group.by_match.size()-group.by_match.count(held)<minimum)continue;
            Fit fold;fold.event=event;
            std::array<long double,feature_count> sums{},weights{};
            std::array<std::size_t,feature_count> support{};
            long double mass=0;
            for(const auto& [game,source]:group.by_match){
                if(game==held)continue;
                const long double w=1.L/source.bucket_samples;
                mass+=w*source.n;
                for(std::size_t j=0;j<feature_count;++j){
                    const auto& observed=source.feature[j];
                    if(!observed.n)continue;
                    sums[j]+=w*observed.sum;weights[j]+=w*observed.n;++support[j];
                }
            }
            // The fold has population N-1 and reserves 1/N unknown mass.
            fold.probability=double(mass/totals.size());
            for(std::size_t j=0;j<feature_count;++j)
                if(support[j]>=minimum)fold.mean[j]=double(sums[j]/weights[j]);
            folds.push_back(std::move(fold));
        }
        std::size_t rows=0,supported_rows=0;
        std::array<double,4> errors{};
        for(std::size_t i=0;i<count;++i,++cursor){
            if((i&31)==0)pulse(checkpoint);
            const auto ref=ordered.at(cursor).source;
            require(cursor<end && ref.game==held,"unordered persistence validation source");
            const auto& r=games[held].rows[ref.row];
            if(!r.before.positions || !r.after.positions)continue;
            const auto& a=r.before;const auto& b=r.after;
            auto xy=*a.positions;
            std::array<double,2> hp{a.self_hp,a.foe_hp};
            bool supported=false;
            for(const auto& fold:folds){
                auto future=advance(a,fold);
                if(!future || !future->positions)continue;
                supported=true;
                hp[0]+=fold.probability*(future->self_hp-a.self_hp);
                hp[1]+=fold.probability*(future->foe_hp-a.foe_hp);
                for(unsigned k=0;k<4;++k)xy[k]+=fold.probability*((*future->positions)[k]-(*a.positions)[k]);
            }
            errors[0]+=(std::abs(hp[0]-b.self_hp)+std::abs(hp[1]-b.foe_hp))/2;
            supported_rows+=supported;
            errors[1]+=(std::abs(a.self_hp-b.self_hp)+std::abs(a.foe_hp-b.foe_hp))/2;
            for(unsigned k=0;k<4;++k){
                errors[2]+=std::abs(xy[k]-(*b.positions)[k])/4;
                errors[3]+=std::abs((*a.positions)[k]-(*b.positions)[k])/4;
            }
            ++rows;
        }
        if(rows){
            result.matches+=supported_rows!=0;result.rows+=rows;++scored_matches;
            result.transferable_fraction+=double(supported_rows)/rows;
            result.predicted_hp_mae+=errors[0]/rows;result.persistence_hp_mae+=errors[1]/rows;
            result.predicted_xy_mae+=errors[2]/rows;result.persistence_xy_mae+=errors[3]/rows;
            if(errors[0]<=errors[1] && errors[2]<=errors[3])++non_regressing_matches;
        }
    }
    if(scored_matches){
        result.predicted_hp_mae/=scored_matches;result.persistence_hp_mae/=scored_matches;
        result.predicted_xy_mae/=scored_matches;result.persistence_xy_mae/=scored_matches;
        result.transferable_fraction=(result.transferable_fraction/scored_matches)*
            (double(non_regressing_matches)/scored_matches);
    }
    return result;
}
} // namespace

struct LearnedBattleWorld::Impl {
    unsigned window{};
    std::size_t useful_matches{};
    struct Source {std::string id;std::array<std::string,2> opponents;};
    std::vector<Source> ids;
    std::map<WorldKey,Bin> bins;
    const Bin* lookup(const BattlePercept& before,MoveId own,MoveId enemy,unsigned level,const std::vector<MoveId>& inputs) const {
        if((level==4 && !before.temporal_key) || ((level==5 || level==7) && !before.foe_action_frame) ||
           (level>=6 && inputs.empty()))return nullptr;
        const auto it=bins.find(world_key(before,own,enemy,level,inputs));
        return it==bins.end()?nullptr:&it->second;
    }
    static constexpr std::array<unsigned,7> levels{7,6,4,5,3,2,1};
};

LearnedBattleWorld::LearnedBattleWorld(const std::vector<BattleMatch>& games,unsigned window,std::size_t minimum,
                                       const BattleWorldCheckpoint& checkpoint,bool compare) {
    require(window && minimum,"world model requires positive window and match support");
    auto data=std::make_shared<Impl>();data->window=window;
    std::set<std::string> seen;
    std::vector<SourceReference> observed;
    for(std::size_t g=0;g<games.size();++g) {
        pulse(checkpoint);
        const auto& match=games[g];
        require(name(match.id) && seen.insert(match.id).second,"missing or duplicate world source match");
        require(match.valid_seats(),"inconsistent world source seats");
        data->ids.push_back({match.id,{match.opponent_id,match.self_player_id}});
        const auto initial=observed.size();
        std::array<std::map<std::uint64_t,std::size_t>,2> pending_by_lane;
        std::array<const BattleExperience*,2> previous{};
        for(std::size_t r=0;r<match.rows.size();++r) {
            if((r&255)==0)pulse(checkpoint);
            const auto& row=match.rows[r];validate(row.before);validate(row.after);validate(row.onset,window);
            require(factual_battle_origin(row.origin),
                    "a predicted or hypothetical world trajectory cannot train the observed-transition model");
            require(finite(row.utility) && std::abs(row.utility)<=1. && row.tick<=std::numeric_limits<std::uint64_t>::max()-window,
                    "invalid completed world experience");
            const auto lane=match.lane(row);auto& pending=pending_by_lane[lane];auto& last=previous[lane];
            if(last)require(row.round>last->round || (row.round==last->round && row.tick>last->tick),"unordered or repeated world observation");
            if(!last || row.sequence_start || row.round!=last->round)pending.clear();
            last=&row;
            while(!pending.empty() && pending.begin()->first<row.tick)pending.erase(pending.begin());
            if(auto prior=pending.find(row.tick);prior!=pending.end()){
                auto& ref=observed[prior->second];
                if(same_observation(match.rows[ref.row].after,row.before))ref.next=r;
                pending.erase(prior);
            }
            if(row.terminal)pending.clear();
            if(measurable(row.before) && measurable(row.after)){
                if(!row.terminal)pending.emplace(row.tick+window,observed.size());
                observed.push_back({g,r,{}});
            }
        }
        data->useful_matches+=observed.size()!=initial;
    }
    // Build one context level at a time. Singleton temporal contexts need not
    // leave any permanent table behind, even for a long public observation history.
    for(unsigned level=1;level<=7;++level) {
        std::vector<Indexed> ordered;ordered.reserve(observed.size());
        for(const auto ref:observed) {
            if((ordered.size()&255)==0)pulse(checkpoint);
            const auto& row=games[ref.game].rows[ref.row];
            if(level==4 && !row.before.temporal_key)continue;
            if((level==5 || level==7) && !row.before.foe_action_frame)continue;
            if(level>=6 && row.applied_inputs.empty())continue;
            ordered.push_back({world_key(row.before,row.command,row.reply,level,row.applied_inputs),ref});
        }
        std::size_t comparisons=0;
        std::sort(ordered.begin(),ordered.end(),[&](const Indexed& a,const Indexed& b){
            if((++comparisons&4095)==0)pulse(checkpoint);
            if(a.key==b.key)return std::tie(a.source.game,a.source.row)<std::tie(b.source.game,b.source.row);
            return a.key<b.key;
        });
        for(std::size_t first=0;first<ordered.size();) {
            pulse(checkpoint);std::size_t end=first+1;
            while(end<ordered.size() && ordered[end].key==ordered[first].key){if((end&255)==0)pulse(checkpoint);++end;}
            std::map<std::size_t,std::size_t> totals;
            for(auto i=first;i<end;++i){if((i&255)==0)pulse(checkpoint);++totals[ordered[i].source.game];}
            if(totals.size()>=minimum) {
                std::map<BattleWorldEvent,Builder> groups;
                for(auto i=first;i<end;++i) {
                    if((i&127)==0)pulse(checkpoint);
                    const auto ref=ordered[i].source;
                    const auto& rows=games[ref.game].rows;const auto& row=rows[ref.row];
                    auto& build=groups[battle_world_event(row.before,row.after,row.terminal,row.onset)];
                    if(!build.witness)build.witness=ref;
                    build.clocks(row);
                    auto& source=build.by_match[ref.game];source.bucket_samples=totals.at(ref.game);++source.n;++build.samples;
                    source.before_self_hp.add(row.before.self_hp);source.before_foe_hp.add(row.before.foe_hp);
                    const auto measured=measurements(row);
                    for(std::size_t j=0;j<feature_count;++j)if(measured[j])source.feature[j].add(*measured[j]);
                    if(ref.next){
                        const auto& next=rows[*ref.next];
                        ++source.followups[ActionContact::unknown][next.command][next.reply];
                        if(row.contact!=ActionContact::unknown)++source.followups[row.contact][next.command][next.reply];
                    }
                }
                Bin bin;
                for(const auto& group:groups) {
                    if(group.second.by_match.size()<minimum)continue;
                    bin.fits.push_back(fit(group.first,group.second,games,totals.size(),minimum,checkpoint));
                }
                // One additional unsampled match reserves uncertainty. Events
                // below independent support retain their share of the law.
                bin.reserved=1./(double(totals.size())+1.);
                if(compare && !bin.fits.empty())bin.validation=compare_persistence(groups,totals,ordered,first,end,games,minimum,checkpoint);
                if(!bin.fits.empty())data->bins.emplace(ordered[first].key,std::move(bin));
            }
            first=end;
        }
    }
    impl_=std::move(data);
}

std::size_t LearnedBattleWorld::match_count() const noexcept{return impl_->useful_matches;}
unsigned LearnedBattleWorld::window_updates() const noexcept{return impl_->window;}
BattleFollowupRecall LearnedBattleWorld::recall_followups(const BattleExperience& completed,const BattleWorldCheckpoint& checkpoint) const {
    pulse(checkpoint);
    require(factual_battle_origin(completed.origin),"follow-up recall requires a factual completed exchange");
    require(completed.applied_inputs.empty() || completed.applied_inputs.size()==impl_->window,"incomplete follow-up input window");
    validate(completed.before);validate(completed.after);validate(completed.onset,impl_->window);
    if(completed.terminal || !measurable(completed.before) || !measurable(completed.after))return {};
    const auto event=battle_world_event(completed.before,completed.after,false,completed.onset);
    const std::vector<BattleFollowupReply>* selected=nullptr;
    BattleFollowupRecall found;
    for(const auto level:Impl::levels){
        pulse(checkpoint);
        const auto* bin=impl_->lookup(completed.before,completed.command,completed.reply,level,completed.applied_inputs);
        if(!bin)continue;
        // Fits are inserted in BattleWorldEvent order. Search the measured endpoint without simulating it.
        const auto fit=std::lower_bound(bin->fits.begin(),bin->fits.end(),event,
                                       [](const Fit& f,const BattleWorldEvent& e){return f.event<e;});
        if(fit==bin->fits.end() || !(fit->event==event) || fit->followups.empty())continue;
        if(!selected){selected=&fit->followups;found.context_level=level;}
        if(completed.contact==ActionContact::unknown)break;
        auto contact=fit->contact_followups.find(completed.contact);
        if(contact!=fit->contact_followups.end()){
            selected=&contact->second;found.context_level=level;found.contact=completed.contact;break;
        }
    }
    if(selected){
        found.replies.reserve(selected->size());
        for(const auto& reply:*selected){pulse(checkpoint);found.replies.push_back(reply);}
    }
    return found;
}
BattleWorldPrediction LearnedBattleWorld::predict(const BattleWorldState& start,MoveId own,MoveId enemy,
    const BattleWorldRemainder& remainder,const BattleWorldCheckpoint& checkpoint) const {
    validate(start.percept);pulse(checkpoint);
    require(unit(remainder.mass) && std::is_sorted(remainder.claimed.begin(),remainder.claimed.end()),"invalid conditional world remainder");
    if(!measurable(start.percept) || !remainder.mass || start.tick>std::numeric_limits<std::uint64_t>::max()-impl_->window)return {};
    for(const auto level:Impl::levels) {
        pulse(checkpoint);
        const auto* matched=impl_->lookup(start.percept,own,enemy,level,start.command_inputs);
        if(!matched)continue;
        // A higher-priority rule may claim part of this law. No validation was
        // performed on that conditional residual; preserve its unknown mass.
        if(matched->validation && (!matched->validation->qualifies() || !remainder.claimed.empty()))return {};
        const auto& bin=*matched;long double eligible=1.L;
        // Remove higher-priority event classes from the local denominator.
        // Unsupported observations and the new-match reserve stay unresolved.
        for(const auto& f:bin.fits) {
            pulse(checkpoint);
            if(!remainder.allows(f.event))eligible-=(1.-bin.reserved)*f.probability;
        }
        if(eligible<=0.)return {};
        BattleWorldPrediction out;long double mass=0.;
        for(const auto& f:bin.fits) {
            pulse(checkpoint);
            if(!remainder.allows(f.event))continue;
            const auto next=advance(start.percept,f);if(!next)continue;
            BattleWorldOutcome branch;
            branch.next={*next,start.tick+impl_->window,{},{}};
            branch.probability=double((1.-bin.reserved)*f.probability/eligible);
            if(bin.validation)branch.probability*=bin.validation->transferable_fraction;
            if(branch.probability<=0.)continue;
            branch.utility=std::clamp(battle_exchange(start.percept,*next)+*f.mean[utility_residual],-1.,1.);
            branch.updates=impl_->window;branch.terminal=f.event.terminal;branch.event=f.event;branch.onset=f.event.onset;
            branch.followup_replies=f.followups;
            for(const auto& entry:f.followups){
                branch.witnessed_next_joints.emplace_back(entry.command,entry.reply);
                branch.next_own.push_back(entry.command);branch.next_enemy.push_back(entry.reply);
            }
            sorted_unique(branch.next_own);sorted_unique(branch.next_enemy);
            const auto& id=impl_->ids.at(f.game);
            branch.evidence={BattleWorldSource::learned,"match-balanced visible deltas",id.id,id.opponents[f.lane],
                             f.round,f.tick,f.matches,f.samples,level};
            branch.evidence.physical_sequence_matched=level>=6;
            branch.evidence.vs_persistence=bin.validation;
            branch.bounds.utility_absolute=1.+std::abs(branch.utility);
            branch.bounds.loo_health_max=largest(f.loo,{self_hp,foe_hp});
            branch.bounds.loo_resource_max=largest(f.loo,{self_resource,foe_resource});
            if(next->positions)branch.bounds.loo_position_max=largest(f.loo,{self_dx,
                !f.event.self_air && f.mean[self_landing_y]?self_landing_y:self_dy,foe_dx,
                !f.event.foe_air && f.mean[foe_landing_y]?foe_landing_y:foe_dy});
            branch.bounds.loo_utility_max=f.loo[raw_utility];
            branch.bounds.calibration_matches=f.matches>=2?f.matches:0;
            branch.bounds.loo_distance_max=f.loo[distance];branch.bounds.loo_height_max=f.loo[height];
            if(branch.bounds.loo_position_max)branch.bounds.position_calibration_matches=std::min({f.feature_matches[self_dx],f.feature_matches[self_dy],f.feature_matches[foe_dx],f.feature_matches[foe_dy]});
            if(branch.bounds.loo_resource_max)branch.bounds.resource_calibration_matches=std::min(f.feature_matches[self_resource],f.feature_matches[foe_resource]);
            mass+=branch.probability;out.outcomes.push_back(std::move(branch));
        }
        if(!out.outcomes.empty()){out.unknown_mass=std::clamp(1.-double(mass),0.,1.);return out;}
    }
    return {};
}
} // namespace fightlab::strategy
