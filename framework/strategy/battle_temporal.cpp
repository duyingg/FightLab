#include "battle_temporal.hpp"
#include "../perception/fighter_state.hpp"
#include <cstring>
#include <map>
#include <set>
#include <tuple>
#include <type_traits>

namespace fightlab::strategy {
namespace {
unsigned index(BattleSeat s){auto n=static_cast<unsigned>(s);if(n>1)throw std::invalid_argument("invalid physical seat");return n;}
template<class T> const T* exposed(const BattleDisclosure<T>& d,unsigned s){
    const auto& v=d.per_seat[s]?d.per_seat[s]:d.common;return v?&*v:nullptr;
}
void validate(const BattleExtent& e,std::size_t count){
    if(e.coverage==BattleCoverage::missing && (count || e.visible_total))throw std::invalid_argument("missing inventory cannot report observed items/counts");
    if(e.visible_total && (*e.visible_total<count || (e.coverage==BattleCoverage::complete && *e.visible_total!=count)))
        throw std::invalid_argument("inconsistent visible inventory count");
}
void validate(const BattleTickWindow& w){if(w.last && *w.last<w.first)throw std::invalid_argument("reversed public time window");}
void validate(BattlePoint v){if(!std::isfinite(v.x)||!std::isfinite(v.y))throw std::invalid_argument("nonfinite world coordinate");}
void validate(const BattleFighterFacts& f){
    if(f.geometry_anchor)validate(*f.geometry_anchor);
    validate(f.attacks.extent,f.attacks.items.size());validate(f.hurts.extent,f.hurts.items.size());
    for(const auto& c:f.constraints)if(c.window)validate(*c.window);
    std::set<std::uint32_t> resources;
    for(const auto& r:f.resources)if(!std::isfinite(r.value)||(r.maximum && (!std::isfinite(*r.maximum)||*r.maximum<r.value)) || !resources.insert(r.kind).second)
        throw std::invalid_argument("invalid resource observation");
    if(f.nominal_timing){const auto& t=*f.nominal_timing;
        if(static_cast<unsigned>(t.stage)>static_cast<unsigned>(BattleActionStage::inter_hit_gap) ||
           (t.stage_elapsed && t.sequence_elapsed && *t.stage_elapsed>*t.sequence_elapsed))
            throw std::invalid_argument("inconsistent public action stage timing");}
}
void validate(const BattleEntity& e){
    if(e.owner)index(*e.owner);if(e.position)validate(*e.position);
    if(e.target_seats && *e.target_seats>3)throw std::invalid_argument("invalid public entity target seats");
    if(e.velocity)validate(BattlePoint{e.velocity->x,e.velocity->y});
    validate(e.attacks.extent,e.attacks.items.size());if(e.active)validate(*e.active);
}

// Use the same unambiguous field stream for a fast context hash and for exact
// comparison when two independent publications claim to be the same update.
struct Encoder {
    std::uint64_t hash=14695981039346656037ULL;
    std::string* bytes{};
    void byte(unsigned char value){hash=(hash^value)*1099511628211ULL;if(bytes)bytes->push_back(static_cast<char>(value));}
    template<class I> void number(I n){auto u=static_cast<std::uint64_t>(n);for(unsigned i=0;i<8;++i){byte(static_cast<unsigned char>(u));u>>=8;}}
    void real(double d){if(d==0.)d=0.;std::uint64_t bits;std::memcpy(&bits,&d,sizeof(d));number(bits);}
    template<class T,class F> void opt(const std::optional<T>& v,F emit){byte(v?1:0);if(v)emit(*v);}
    template<class T> void integer(const std::optional<T>& v){opt(v,[&](auto n){number(n);});}
    void extent(const BattleExtent& e){number(e.coverage);integer(e.visible_total);}
    void point(BattlePoint p){real(p.x);real(p.y);}
    void window(const BattleTickWindow& w){number(w.first);integer(w.last);}
    void track(BattleTrack t){number(t.id);number(t.generation);}
    void boxes(const BattleInventory<perception::Quad>& v){extent(v.extent);number(v.items.size());for(const auto& q:v.items)for(auto p:q){number(p[0]);number(p[1]);}}
    void fighter(const BattleFighterFacts& f){
        opt(f.geometry_anchor,[&](auto p){point(p);});boxes(f.attacks);boxes(f.hurts);number(f.constraints.size());
        for(const auto& c:f.constraints){number(c.kind);byte(c.value);integer(c.command);opt(c.window,[&](const auto& w){window(w);});}
        number(f.resources.size());for(const auto& r:f.resources){number(r.kind);real(r.value);opt(r.maximum,[&](auto m){real(m);});}
        opt(f.nominal_timing,[&](const BattleNominalTiming& t){number(t.stage);integer(t.sequence_elapsed);integer(t.stage_elapsed);
            integer(t.stage_remaining);integer(t.startup_length);integer(t.active_length);integer(t.recovery_length);});
    }
    void view(const BattlePublicView& v){
        fighter(v.self());fighter(v.foe());extent(v.entities().extent);number(v.entities().items.size());
        for(const auto& e:v.entities().items){opt(e.track,[&](auto t){track(t);});number(e.kind);number(e.type);integer(e.owner);
            opt(e.position,[&](auto p){point(p);});opt(e.velocity,[&](auto u){real(u.x);real(u.y);});boxes(e.attacks);opt(e.active,[&](auto w){window(w);});integer(e.target_seats);}
        extent(v.events().extent);number(v.events().items.size());for(const auto& e:v.events().items){number(e.type);integer(e.owner);opt(e.origin,[&](auto t){track(t);});window(e.possible_updates);}
        // Old views keep their historical key when no new field was supplied.
        const auto& g=v.global();
        if(g.displayed_rule || g.meter || g.rule_active || g.known_rules){
            byte(0xb1);integer(g.displayed_rule);integer(g.meter);integer(g.rule_active);number(g.known_rules);number(g.enabled_rules);
        }
        for(std::size_t i=0;i<v.entities().items.size();++i)if(const auto& sample=v.entities().items[i].sample){
            byte(0xb2);number(i);number(sample->sequence);number(sample->pose);
            opt(sample->parent,[&](auto t){track(t);});integer(sample->activated);
        }
    }
};
bool same_source(const BattleFrame& a,const BattleFrame& b){
    if(!a.public_view || !b.public_view)return !a.public_view&&!b.public_view;
    const auto& x=a.public_view->stamp();const auto& y=b.public_view->stamp();
    return std::tie(x.match_id,x.source,x.observer,x.origin)==std::tie(y.match_id,y.source,y.observer,y.origin);
}
auto fields(const BattleFighter& f){return std::tie(f.character,f.action,f.phase,f.action_frame,f.x,f.y,f.hp,f.resource,f.facing,f.known);}
bool equal_frame(const BattleFrame& a,const BattleFrame& b){
    if(fields(a.self)!=fields(b.self)||fields(a.foe)!=fields(b.foe)||a.active!=b.active||a.terminal!=b.terminal||
       a.acknowledged!=b.acknowledged || (a.acknowledged && (a.applied!=b.applied || a.applied_at!=b.applied_at)))return false;
    if(a.public_view==b.public_view)return true;
    if(!same_source(a,b) || a.public_view->stamp().game_frame!=b.public_view->stamp().game_frame)return false;
    std::string x,y;Encoder left,right;left.bytes=&x;right.bytes=&y;left.view(*a.public_view);right.view(*b.public_view);return x==y;
}
std::optional<double> rear_room(const BattleFighter& f){
    if(!battle_knows(f.known,BattleField::position)||!battle_knows(f.known,BattleField::facing)||!f.facing)return {};
    return perception::rear_room(static_cast<float>(f.x),static_cast<float>(f.facing),0.f,1.f);
}
std::optional<perception::Velocity> motion(std::optional<BattlePoint> a,std::optional<BattlePoint> b,const BattleFrame* previous,const BattleFrame& current){
    if(!previous||!a||!b)return {};
    return perception::consecutive_velocity({{0,previous->round,previous->tick},0,a->x,a->y},{{0,current.round,current.tick},0,b->x,b->y});
}
bool known_empty(const BattleInventory<perception::Quad>& r){return r.extent.coverage==BattleCoverage::complete && r.items.empty();}
BattleGeometryRisk pair_risk(const BattleInventory<perception::Quad>& a,const BattleInventory<perception::Quad>& b,
        std::optional<perception::Velocity> v,std::optional<perception::Velocity> w,
        std::uint64_t tick,double horizon,const std::optional<BattleTickWindow>& active={}){
    using Contact=perception::RegionContact;
    if(known_empty(a)||known_empty(b))return {Contact::separated,{},true};
    double open=0.,close=horizon;
    if(active){if(active->last && *active->last<tick)return {Contact::separated,{},true};
        if(active->first>tick)open=static_cast<double>(active->first-tick);
        if(active->last)close=std::min(close,static_cast<double>(*active->last-tick));
        if(open>close)return {Contact::separated,{},true};}
    const bool complete=a.extent.coverage==BattleCoverage::complete && b.extent.coverage==BattleCoverage::complete;
    BattleGeometryRisk r{open>0 || complete?Contact::separated:Contact::unknown,{},complete&&(horizon==0 || (v&&w))};
    for(const auto& attack:a.items)for(const auto& hurt:b.items){
        double enter,exit;
        if(open==0 && perception::sweep_pair(attack,hurt,0.,0.,0.,enter,exit)){r.contact=Contact::touching;r.first_contact=0.;return r;}
        if(v&&w && perception::sweep_pair(attack,hurt,v->x-w->x,v->y-w->y,close,enter,exit) && exit>=open){
            const auto first=std::max(enter,open);if(!r.first_contact || first<*r.first_contact)r.first_contact=first;}
    }
    return r;
}
void combine(BattleGeometryRisk& r,const BattleGeometryRisk& b){
    using Contact=perception::RegionContact;
    if(b.contact==Contact::touching || (b.contact==Contact::unknown && r.contact==Contact::separated))r.contact=b.contact;
    if(b.first_contact && (!r.first_contact||*b.first_contact<*r.first_contact))r.first_contact=b.first_contact;
    r.forecast_complete&=b.forecast_complete;
}
}

bool valid_battle_identity(std::string_view s) noexcept {
    if(s.find_first_not_of(" \t\r\n\v\f")==std::string_view::npos)return false;
    for(std::size_t i=0;i<s.size();){
        const auto lead=static_cast<unsigned char>(s[i++]);if(lead<128)continue;
        const unsigned size=lead>=0xc2&&lead<=0xdf?2:lead>=0xe0&&lead<=0xef?3:lead>=0xf0&&lead<=0xf4?4:0;
        if(!size||s.size()-i<size-1)return false;
        const auto first=static_cast<unsigned char>(s[i]);
        if((lead==0xe0&&first<0xa0)||(lead==0xed&&first>0x9f)||(lead==0xf0&&first<0x90)||(lead==0xf4&&first>0x8f))return false;
        for(unsigned j=1;j<size;++j)if((static_cast<unsigned char>(s[i++])&0xc0)!=0x80)return false;
    }
    return true;
}

BattleEntityAssessment BattleEntityBatch::assess() const {
    const auto evidence=coverage!=BattleCoverage::complete?BattleEntityEvidence::incomplete_source:
        overflow?BattleEntityEvidence::aggregate:BattleEntityEvidence::individual;
    auto eta=retained_incoming.first_contact;
    if(earliest_omitted_contact && (!eta || *earliest_omitted_contact<*eta))eta=earliest_omitted_contact;
    if(omitted_touching || retained_incoming.contact==perception::RegionContact::touching)
        return {BattleEntityResponse::protect_now,evidence,0.};
    if(eta)return {BattleEntityResponse::reserve_defense,evidence,eta};
    if(cautious() || retained_uncertain || omitted_unknown || !retained_incoming.forecast_complete)
        return {BattleEntityResponse::withhold_clearance,evidence,{}};
    return {BattleEntityResponse::no_entity_alarm,evidence,{}};
}

BattleEntityBatch BattleTemporalState::entity_batch(std::size_t capacity) const {
    BattleEntityBatch batch;
    batch.mask.resize(capacity);
    batch.field_masks.resize(capacity);
    if(!observation)return batch;
    const auto& view=*observation;
    const auto& inventory=view.entities();
    if(inventory.items.size()!=entities.size())throw std::logic_error("entity motion and snapshot differ");
    batch.coverage=inventory.extent.coverage;
    batch.observed=entities.size();
    batch.processed=std::min(capacity,batch.observed);
    batch.overflow=batch.observed-batch.processed;
    batch.visible_total=inventory.extent.visible_total;
    if(batch.coverage==BattleCoverage::complete)batch.visible_total=batch.observed;
    if(batch.visible_total)batch.individual_coverage=*batch.visible_total?
        double(batch.processed)/double(*batch.visible_total):1.;
    std::fill_n(batch.mask.begin(),batch.processed,std::uint8_t{1});
    const double infinity=std::numeric_limits<double>::infinity();
    std::map<BattleTrack,double> telegraphs;
    for(const auto& event:view.events().items){
        if(!event.origin || (event.possible_updates.last && *event.possible_updates.last<view.stamp().tick))continue;
        const auto at=double(std::max(view.stamp().tick,event.possible_updates.first)-view.stamp().tick);
        auto entry=telegraphs.emplace(*event.origin,at);
        if(!entry.second)entry.first->second=std::min(entry.first->second,at);
    }
    struct Rank {std::size_t index;unsigned priority;double eta,distance;std::optional<BattleTrack> track;bool uncertain;};
    std::vector<Rank> ranks;
    ranks.reserve(batch.observed);
    for(std::size_t i=0;i<batch.observed;++i){
        const auto& entity=inventory.items[i];
        const auto& risk=entities[i].incoming;
        const bool may_target=entity.target_seats?((*entity.target_seats & (1u<<index(view.stamp().observer)))!=0):
            (!entity.owner || *entity.owner!=view.stamp().observer);
        auto warned=entity.track?telegraphs.find(*entity.track):telegraphs.end();
        double eta=risk.first_contact.value_or(infinity);
        if(may_target && warned!=telegraphs.end())eta=std::min(eta,warned->second);
        // A currently empty setup/trap can still activate. No future hit is inferred.
        const bool uncertain=may_target && (!risk.forecast_complete || !entity.target_seats || warned!=telegraphs.end());
        unsigned priority=4;
        if(risk.contact==perception::RegionContact::touching)priority=0;
        else if(risk.first_contact)priority=1;
        else if(may_target && warned!=telegraphs.end())priority=2;
        else if(uncertain)priority=3;
        double distance=infinity;
        if(view.self().geometry_anchor && entity.position)
            distance=std::hypot(view.self().geometry_anchor->x-entity.position->x,view.self().geometry_anchor->y-entity.position->y);
        ranks.push_back({i,priority,eta,distance,entity.track,uncertain});
    }
    std::partial_sort(ranks.begin(),ranks.begin()+batch.processed,ranks.end(),[](const Rank& a,const Rank& b){
        return std::tie(a.priority,a.eta,a.distance,a.track,a.index)<std::tie(b.priority,b.eta,b.distance,b.track,b.index);
    });
    for(std::size_t i=0;i<ranks.size();++i){
        const auto& rank=ranks[i];
        if(i<batch.processed){
            batch.indices.push_back(rank.index);
            combine(batch.retained_incoming,entities[rank.index].incoming);
            batch.retained_uncertain|=rank.uncertain;
            const auto& entity=inventory.items[rank.index];
            auto field=[&](BattleEntityField bit,bool known){if(known)batch.field_masks[i]|=static_cast<std::uint16_t>(bit);};
            field(BattleEntityField::track,entity.track.has_value());field(BattleEntityField::owner,entity.owner.has_value());
            field(BattleEntityField::position,entity.position.has_value());field(BattleEntityField::velocity,entities[rank.index].velocity.has_value());
            field(BattleEntityField::targets,entity.target_seats.has_value());
            field(BattleEntityField::complete_attacks,entity.attacks.extent.coverage==BattleCoverage::complete);
            field(BattleEntityField::stage,entity.sample.has_value());field(BattleEntityField::parent,entity.sample && entity.sample->parent);
            field(BattleEntityField::activation,entity.sample && entity.sample->activated.has_value());
            field(BattleEntityField::active_window,entity.active.has_value());
            continue;
        }
        const auto& risk=entities[rank.index].incoming;
        batch.omitted_touching+=risk.contact==perception::RegionContact::touching;
        batch.omitted_projected+=risk.first_contact.has_value();
        batch.omitted_unknown+=rank.uncertain;
        if(risk.first_contact && (!batch.earliest_omitted_contact || *risk.first_contact<*batch.earliest_omitted_contact))
            batch.earliest_omitted_contact=risk.first_contact;
    }
    return batch;
}

std::optional<bool> observed_battle_onset(const BattleFighter& a,const BattleFighter& b){
    const auto joint=static_cast<std::uint16_t>(a.known&b.known);
    const bool action=battle_knows(joint,BattleField::action),phase=battle_knows(joint,BattleField::phase),elapsed=battle_knows(joint,BattleField::action_frame);
    if((action&&a.action!=b.action)||(phase&&a.phase!=b.phase)||(elapsed&&b.action_frame<a.action_frame))return true;
    if(action&&phase&&elapsed)return false;
    return {};
}

BattlePublicView::BattlePublicView(BattleObservationStamp stamp,const BattleSensing& raw):stamp_(std::move(stamp)){
    const auto s=index(stamp_.observer);
    if(!valid_battle_identity(stamp_.match_id)||!valid_battle_identity(stamp_.source))throw std::invalid_argument("a public observation needs UTF-8 match and source identities");
    if(auto f=exposed(raw.fighters[s],s))self_=*f;
    if(auto f=exposed(raw.fighters[1-s],s))foe_=*f;
    validate(self_);validate(foe_);
    if(auto global=exposed(raw.global,s))global_=*global;
    if(global_.enabled_rules&~global_.known_rules)throw std::invalid_argument("enabled undisclosed global rule");
    entities_.extent=raw.entity_extent[s];events_.extent=raw.event_extent[s];
    std::set<BattleTrack> tracks;
    for(const auto& item:raw.entities)if(auto e=exposed(item,s)){
        validate(*e);if(e->track && !tracks.insert(*e->track).second)throw std::invalid_argument("duplicate visible entity track");
        entities_.items.push_back(*e);
    }
    for(const auto& e:entities_.items)if(e.sample && e.sample->parent &&
        (e.track==e.sample->parent || !tracks.count(*e.sample->parent)))
        throw std::invalid_argument("entity parent must be a different disclosed track");
    for(const auto& item:raw.events)if(auto e=exposed(item,s)){
        if(e->owner)index(*e->owner);validate(e->possible_updates);events_.items.push_back(*e);}
    validate(entities_.extent,entities_.items.size());validate(events_.extent,events_.items.size());
}
std::shared_ptr<const BattlePublicView> make_battle_public_view(BattleObservationStamp stamp,const BattleSensing& input){
    return std::shared_ptr<const BattlePublicView>(new BattlePublicView(std::move(stamp),input));
}
std::optional<bool> battle_constraint(const BattleFighterFacts& facts,BattleConstraintKind kind,std::uint64_t sample,
                                     std::uint64_t at,std::optional<MoveId> command){
    if(at<sample)return {}; // A later disclosure cannot backfill an earlier decision observation.
    int rank=-1;std::optional<bool> result;
    for(const auto& c:facts.constraints){
        if(c.kind!=kind || (c.command && c.command!=command) || !(c.window?c.window->contains(at):at==sample))continue;
        const int specificity=c.command?1:0;
        if(specificity>rank){rank=specificity;result=c.value;}
        else if(specificity==rank && result!=std::optional<bool>(c.value))result.reset();
    }
    return result;
}

bool same_battle_update(const BattleFrame& a,const BattleFrame& b){
    if(a.round!=b.round || a.tick!=b.tick || a.applied!=b.applied || a.applied_at!=b.applied_at)return false;
    if(b.public_view && (b.public_view->stamp().round!=b.round || b.public_view->stamp().tick!=b.tick))return false;
    return equal_frame(a,b);
}
BattleTemporalHistory::BattleTemporalHistory(std::size_t retained,double horizon):capacity_(retained),projection_updates_(horizon){
    if(!capacity_||!std::isfinite(horizon)||horizon<0.)throw std::invalid_argument("invalid temporal history or geometric horizon");
}
void BattleTemporalHistory::reset(){frames_.clear();previous_state_.reset();dropped_=0;segment_=0;}
BattleTemporalState BattleTemporalHistory::observe(const BattleFrame& f){
    validate_battle_frame(f);
    if(f.public_view){const auto& s=f.public_view->stamp();if(s.round!=f.round||s.tick!=f.tick ||
        (s.origin!=BattleEvidenceOrigin::live && s.origin!=BattleEvidenceOrigin::replay))throw std::invalid_argument("temporal history requires matching observed update clocks");}
    const auto* prev=frames_.empty()?nullptr:&frames_.back().frame;
    if(prev && same_source(*prev,f) && prev->round==f.round && prev->tick==f.tick){
        if(!equal_frame(*prev,f))throw std::invalid_argument("conflicting observations at one seat and update");
        return *previous_state_;
    }
    auto same_actor=[](const BattleFighter& a,const BattleFighter& b){return a.character==b.character &&
        battle_knows(a.known,BattleField::character)==battle_knows(b.known,BattleField::character);};
    const bool contiguous=prev && same_source(*prev,f) && consecutive_battle_frames(*prev,f) && (f.active||f.terminal) &&
                          same_actor(prev->self,f.self) && same_actor(prev->foe,f.foe);
    if(!contiguous)prev=nullptr;
    BattleTemporalState out;out.percept=perceive_battle(f,prev);out.self=f.self;out.foe=f.foe;out.continuous=contiguous;out.segment_first=contiguous?segment_:f.tick;
    out.active=f.active;out.terminal=f.terminal;out.observation=f.public_view;
    if(battle_knows(f.self.known,BattleField::hp)&&battle_knows(f.foe.known,BattleField::hp))out.health_lead=f.self.hp-f.foe.hp;
    if(battle_knows(f.self.known,BattleField::resource)&&battle_knows(f.foe.known,BattleField::resource))out.resource_lead=f.self.resource-f.foe.resource;
    out.self_rear_room=rear_room(f.self);out.foe_rear_room=rear_room(f.foe);
    if(prev && battle_knows(prev->self.known,BattleField::position)&&battle_knows(f.self.known,BattleField::position))
        out.self_velocity=motion(BattlePoint{prev->self.x,prev->self.y},BattlePoint{f.self.x,f.self.y},prev,f);
    if(prev && battle_knows(prev->foe.known,BattleField::position)&&battle_knows(f.foe.known,BattleField::position))
        out.foe_velocity=motion(BattlePoint{prev->foe.x,prev->foe.y},BattlePoint{f.foe.x,f.foe.y},prev,f);
    if(f.public_view){
        const auto& view=*f.public_view;const auto* old=prev?prev->public_view.get():nullptr;
        const auto sv=motion(old?old->self().geometry_anchor:std::nullopt,view.self().geometry_anchor,prev,f);
        const auto fv=motion(old?old->foe().geometry_anchor:std::nullopt,view.foe().geometry_anchor,prev,f);
        out.incoming=pair_risk(view.foe().attacks,view.self().hurts,fv,sv,f.tick,projection_updates_);
        out.outgoing=pair_risk(view.self().attacks,view.foe().hurts,sv,fv,f.tick,projection_updates_);
        if(view.entities().extent.coverage!=BattleCoverage::complete){combine(out.incoming,{});combine(out.outgoing,{});}
        auto all_tracked=[](const auto& inventory){return inventory.extent.coverage==BattleCoverage::complete &&
            std::all_of(inventory.items.begin(),inventory.items.end(),[](const BattleEntity& e){return e.track.has_value();});};
        const bool previous_ids_complete=old && all_tracked(old->entities()), current_ids_complete=all_tracked(view.entities());
        std::map<BattleTrack,const BattleEntity*> prior;
        if(old)for(const auto& e:old->entities().items)if(e.track)prior.emplace(*e.track,&e);
        for(const auto& e:view.entities().items){
            auto velocity=e.velocity;std::optional<bool> entered;
            if(e.track){const auto it=prior.find(*e.track);if(it!=prior.end()){
                if(!velocity)velocity=motion(it->second->position,e.position,prev,f);prior.erase(it);entered=false;
            }else if(previous_ids_complete)entered=true;}
            BattleGeometryRisk incoming{perception::RegionContact::separated,{},true};
            if(!e.target_seats && !known_empty(e.attacks))incoming={};
            const unsigned viewer=index(view.stamp().observer);
            if(e.target_seats && (*e.target_seats&(1u<<viewer)))
                incoming=pair_risk(e.attacks,view.self().hurts,velocity,sv,f.tick,projection_updates_,e.active);
            combine(out.incoming,incoming);
            if(!e.target_seats && !known_empty(e.attacks))combine(out.outgoing,{});
            if(e.target_seats && (*e.target_seats&(1u<<(1-viewer))))combine(out.outgoing,pair_risk(e.attacks,view.foe().hurts,velocity,fv,f.tick,projection_updates_,e.active));
            out.entities.push_back({e.track,velocity,entered,incoming});
        }
        if(current_ids_complete)for(const auto& item:prior)out.disappeared.push_back(item.first);
        out.disappearances_complete=previous_ids_complete && current_ids_complete;
        auto ready=battle_constraint(view.self(),BattleConstraintKind::can_act,f.tick,f.tick);
        auto foe_ready=battle_constraint(view.foe(),BattleConstraintKind::can_act,f.tick,f.tick);
        if(ready==false || foe_ready==true)out.opportunity=false;
        else if(ready && foe_ready)out.opportunity=*ready && !*foe_ready;
    }
    const bool self_onset=prev && observed_battle_onset(prev->self,f.self).value_or(false);
    const bool foe_onset=prev && observed_battle_onset(prev->foe,f.foe).value_or(false);
    out.self_onsets=(contiguous?previous_state_->self_onsets:0)+self_onset;
    out.foe_onsets=(contiguous?previous_state_->foe_onsets:0)+foe_onset;
    out.acknowledged_updates=(contiguous?previous_state_->acknowledged_updates:0)+
        (f.acknowledged && (!f.applied_at || *f.applied_at==f.tick));
    Entry next{f,self_onset,foe_onset};
    const std::size_t first=contiguous && frames_.size()==capacity_?1:0;
    out.dropped_updates=contiguous?dropped_+first:0;out.oldest_tick=contiguous&&first<frames_.size()?frames_[first].frame.tick:f.tick;
    Encoder signature;signature.number(out.percept.detail);signature.byte(contiguous);
    auto extend=[](auto& spans,const BattleFighter& actor,std::uint64_t tick,bool starts){
        const auto labels=static_cast<std::uint16_t>(actor.known&(static_cast<unsigned>(BattleField::action)|static_cast<unsigned>(BattleField::phase)));
        if(!labels)return;
        if(spans.empty()||starts||spans.back().known!=labels||tick<=spans.back().last||tick-spans.back().last!=1)
            spans.push_back({actor.action,actor.phase,tick,tick,starts,labels});
        else spans.back().last=tick;};
    auto incorporate=[&](const Entry& e){
        const auto& frame=e.frame;extend(out.self_actions,frame.self,frame.tick,e.self_onset);extend(out.foe_actions,frame.foe,frame.tick,e.foe_onset);
        const bool applied_now=frame.acknowledged && (!frame.applied_at || *frame.applied_at==frame.tick);
        out.own_readback.push_back({frame.tick,applied_now?std::optional<MoveId>(frame.applied):std::nullopt});
        signature.number(frame.self.action);signature.number(frame.self.phase);signature.number(frame.self.action_frame);
        signature.number(frame.foe.action);signature.number(frame.foe.phase);signature.number(frame.foe.action_frame);
        signature.number(frame.self.known);signature.number(frame.foe.known);
        signature.real(frame.self.x);signature.real(frame.self.y);signature.real(frame.foe.x);signature.real(frame.foe.y);
        signature.integer(out.own_readback.back().applied);
    };
    if(contiguous)for(std::size_t i=first;i<frames_.size();++i)incorporate(frames_[i]);
    incorporate(next);
    signature.byte(f.public_view?1:0);if(f.public_view)signature.view(*f.public_view);
    signature.number(out.entities.size());for(const auto& e:out.entities){signature.integer(e.entered);
        signature.opt(e.velocity,[&](auto v){signature.real(v.x);signature.real(v.y);});}
    signature.byte(out.disappearances_complete);signature.number(out.disappeared.size());for(auto track:out.disappeared)signature.track(track);
    out.context_key=signature.hash;out.percept.temporal_key=out.context_key;
    BattleTemporalState cached=out; // Finish fallible copies before publishing the new history or its retry receipt.
    if(contiguous){frames_.push_back(std::move(next));if(first)frames_.pop_front();}
    else {std::deque<Entry> replacement;replacement.push_back(std::move(next));frames_.swap(replacement);}
    segment_=out.segment_first;dropped_=out.dropped_updates;previous_state_=std::move(cached);return out;
}
} // namespace fightlab::strategy
