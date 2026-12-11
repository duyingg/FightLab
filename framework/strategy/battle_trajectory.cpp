#include "battle_trajectory.hpp"
#include "immutable_record.hpp"
#include <iomanip>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <limits>
#include <locale>
#include <mutex>
#include <ostream>
#include <sstream>
#include <thread>
#include <utility>

namespace fightlab::strategy {
namespace {
bool valid_id(const std::string& id){return valid_battle_identity(id);}
unsigned physical(BattleSeat s){const auto i=static_cast<unsigned>(s);if(i>1)throw std::invalid_argument("invalid training seat");return i;}
template<class T> void reserve_one(std::vector<T>& rows){
    if(rows.size()!=rows.capacity())return;
    if(rows.size()==rows.max_size())throw std::length_error("trajectory exceeds representable size");
    rows.reserve(rows.empty()?1:rows.size()+std::min(rows.size(),rows.max_size()-rows.size()));
}
}
struct BattleTrajectoryRecorder::Impl {
    BattleTrajectories trajectory;
    std::array<BattleTemporalHistory,2> history;
    std::array<std::shared_ptr<const BattleTemporalState>,2> last;
    std::array<bool,2> boundary{};
    bool closed{},invalidated{};
    Impl(std::string id,std::array<std::optional<std::string>,2> actors,std::size_t retained)
        :history{BattleTemporalHistory(retained),BattleTemporalHistory(retained)}{
        if(!valid_id(id))throw std::invalid_argument("a true trajectory needs a stable source match ID");
        trajectory.match_id=std::move(id);
        for(unsigned i=0;i<2;++i){if(actors[i]&&!valid_id(*actors[i]))throw std::invalid_argument("use an absent identity for an unknown player");
            trajectory.seats[i].seat=static_cast<BattleSeat>(i);trajectory.seats[i].player_id=std::move(actors[i]);}
    }
};
BattleTrajectoryRecorder::BattleTrajectoryRecorder(std::string id,std::array<std::optional<std::string>,2> players,std::size_t retained)
    :impl_(std::make_unique<Impl>(std::move(id),std::move(players),retained)){}
BattleTrajectoryRecorder::~BattleTrajectoryRecorder()=default;

bool BattleTrajectoryRecorder::observe(BattleSeat seat,const BattleFrame& frame){
    auto& run=*impl_;const auto side=physical(seat);
    if(run.closed||run.invalidated)throw std::logic_error("trajectory is closed or its chronology was invalidated");
    if(!frame.public_view)throw std::invalid_argument("dual-seat learning requires an explicitly sourced seat observation");
    const auto& stamp=frame.public_view->stamp();
    if(stamp.observer!=seat || stamp.match_id!=run.trajectory.match_id || stamp.round!=frame.round || stamp.tick!=frame.tick ||
       (stamp.origin!=BattleEvidenceOrigin::live && stamp.origin!=BattleEvidenceOrigin::replay))
        throw std::invalid_argument("trajectory seat, clock, match or physical provenance differs");
    auto& lane=run.trajectory.seats[side];const auto& last=run.last[side];
    const auto& opposite=run.last[1-side];
    if(opposite&&opposite->observation->stamp().round==frame.round&&opposite->observation->stamp().tick==frame.tick){
        auto mismatch=[](const BattleFighter& a,const BattleFighter& b){return battle_knows(a.known,BattleField::character)&&
                  battle_knows(b.known,BattleField::character)&&a.character!=b.character;};
        if(mismatch(frame.self,opposite->foe)||mismatch(frame.foe,opposite->self)||frame.terminal!=opposite->terminal){
            run.invalidated=true;throw std::invalid_argument("independent seat views disagree on public roles or terminal clock");}
    }
    if(last){const auto& old=last->observation->stamp();
        if(stamp.origin!=old.origin || stamp.source!=old.source)throw std::invalid_argument("a lane cannot mix observation sources");
        if(frame.round<old.round || (frame.round==old.round && frame.tick<old.tick) ||
           (lane.terminal_seen && (frame.round!=old.round || frame.tick!=old.tick))){
            run.invalidated=true;throw std::invalid_argument("rollback or continuation past a recorded match terminal");}
        if(frame.round==old.round && frame.tick==old.tick){
            try{run.history[side].observe(frame);}catch(...){run.invalidated=true;throw;}
            return false;
        }
    }
    // Never copy an opponent lane to fill missed updates. Class/phase evidence
    // remains observable even when this seat's physical input was not acknowledged.
    reserve_one(lane.frames);if(last)reserve_one(lane.samples);
    if(run.boundary[side])run.history[side].reset();
    auto current=std::make_shared<const BattleTemporalState>(run.history[side].observe(frame));run.boundary[side]=false;
    if(last && current->continuous){
        BattleTrajectorySample sample;
        sample.actor.seat=seat;sample.actor.player_id=lane.player_id;sample.actor.opponent_id=run.trajectory.seats[1-side].player_id;
        if(battle_knows(frame.self.known,BattleField::character))sample.actor.character=frame.self.character;
        if(battle_knows(frame.foe.known,BattleField::character))sample.actor.opponent_character=frame.foe.character;
        sample.before=last;sample.after=current;sample.applied=current->own_readback.back().applied;
        if(battle_knows(frame.self.known,BattleField::action))sample.visible_action=frame.self.action;
        if(battle_knows(frame.foe.known,BattleField::action))sample.visible_opponent_action=frame.foe.action;
        sample.action_onset=observed_battle_onset(last->self,current->self);sample.opponent_onset=observed_battle_onset(last->foe,current->foe);
        sample.net_hp_exchange=measured_battle_exchange(last->percept,current->percept);
        if(!sample.applied)++lane.missing_commands;lane.samples.push_back(std::move(sample));++lane.transitions;
    }else if(last)++lane.discontinuities;
    lane.frames.push_back(current);++lane.observations;lane.terminal_seen|=frame.terminal;run.last[side]=std::move(current);return true;
}
void BattleTrajectoryRecorder::break_segment(BattleSeat seat){if(impl_->closed)throw std::logic_error("trajectory already closed");impl_->boundary[physical(seat)]=true;}
BattleTrajectoryChunk BattleTrajectoryRecorder::drain(BattleSeat seat){
    if(impl_->closed)throw std::logic_error("trajectory already closed");
    auto& lane=impl_->trajectory.seats[physical(seat)];lane.drained+=lane.samples.size();
    return {seat,std::exchange(lane.frames,{}),std::exchange(lane.samples,{})};
}
BattleTrajectories BattleTrajectoryRecorder::finish(bool complete){
    auto& run=*impl_;if(run.closed)throw std::logic_error("trajectory already closed");
    if(complete && (run.invalidated || (!run.trajectory.seats[0].terminal_seen && !run.trajectory.seats[1].terminal_seen)))
        throw std::invalid_argument("a completed learning match requires an observed terminal and valid chronology");
    run.closed=true;run.trajectory.complete=complete;return std::move(run.trajectory);
}
std::size_t visit_battle_samples(const BattleTrajectories& match,const BattleTrajectoryFilter& f,
                                 const std::function<void(const BattleTrajectorySample&)>& visitor){
    if(!visitor)throw std::invalid_argument("a trajectory visitor is required");
    std::size_t count=0;
    for(const auto& lane:match.seats)for(const auto& row:lane.samples){const auto& a=row.actor;
        if((f.seat && *f.seat!=a.seat)||(f.character&&*f.character!=a.character)||
           (f.opponent_character&&*f.opponent_character!=a.opponent_character)||(f.player_id&&f.player_id!=a.player_id)||
           (f.opponent_id&&f.opponent_id!=a.opponent_id)||(f.require_physical_input&&!row.applied))continue;
        visitor(row);++count;
    }
    return count;
}

namespace {
using WindowVisitor=std::function<void(const BattleObservedWindow&)>;
class WindowScan {
    struct Lane {
        std::deque<BattleTrajectorySample> ring;
        std::shared_ptr<const BattleTemporalState> last;
        std::size_t until{};
        bool first=true;
    };
    std::string id_;
    std::size_t width_,hop_;
    BattleFamilyDecoder decoder_;
    WindowVisitor emit_;
    std::array<Lane,2> lanes_;

    void classify(Lane& lane,BattleWindowCounts& count){
        ++count.considered;
        const auto& before=*lane.ring.front().before;const auto& after=*lane.ring.back().after;
        const auto& stamp=before.observation->stamp();
        const bool first=lane.first;lane.first=true; // A rejected window breaks the sequence of evidence.
        if(!battle_knows(before.self.known,BattleField::facing) || (before.self.facing!=1 && before.self.facing!=-1)){
            ++count.missing_controls;return;}
        std::vector<MoveId> keys;keys.reserve(width_);
        BattleFrame start;start.foe=before.foe;BattleReplyWindow reply(start);
        for(const auto& step:lane.ring){
            if(!step.applied){++count.missing_controls;return;}keys.push_back(*step.applied);
            BattleFrame end;end.foe=step.after->foe;reply.add(end);
        }
        if(!reply.reply_known()){++count.missing_opponent;return;}
        const auto measured=measured_battle_exchange(before.percept,after.percept);
        if(!measured){++count.missing_payoff;return;}
        const auto family=decoder_(before,before.self.facing,keys);
        if(!family){++count.unclassified;return;}
        BattleObservedWindow row;row.source_match_id=id_;row.source=stamp.source;row.actor=lane.ring.front().actor;
        row.start_facing=before.self.facing;row.end_tick=after.observation->stamp().tick;
        auto& e=row.experience;e.round=stamp.round;e.tick=stamp.tick;e.before=before.percept;e.after=after.percept;
        e.command=*family;e.reply=reply.reply();e.utility=*measured;e.terminal=after.terminal;e.sequence_start=first;e.onset=reply.onset();e.origin=stamp.origin;
        e.applied_inputs=std::move(keys);e.cancel_before=battle_constraint(before.observation->self(),BattleConstraintKind::cancel,stamp.tick,stamp.tick,*family);
        e.cancel_after=battle_constraint(after.observation->self(),BattleConstraintKind::cancel,row.end_tick,row.end_tick,*family);
        emit_(row);++count.emitted;lane.first=false;
    }
public:
    std::array<BattleWindowCounts,2> counts{};
    WindowScan(std::string id,std::size_t width,std::size_t hop,BattleFamilyDecoder decoder,WindowVisitor emit)
        :id_(std::move(id)),width_(width),hop_(hop?hop:width),decoder_(std::move(decoder)),emit_(std::move(emit)){
        if(!width_||width_>(std::numeric_limits<unsigned>::max)()||!decoder_||!emit_)throw std::invalid_argument("invalid learning window or decoder");
    }
    void add(BattleSeat seat,const std::vector<BattleTrajectorySample>& rows){
        const auto side=physical(seat);auto& lane=lanes_[side];
        for(const auto& row:rows){
            if(!row.before || !row.after || !row.before->observation || !row.after->observation || row.actor.seat!=seat)
                throw std::invalid_argument("unattributed learning transition");
            const auto& a=row.before->observation->stamp();const auto& b=row.after->observation->stamp();
            if(a.match_id!=id_||b.match_id!=id_||a.observer!=seat||b.observer!=seat||a.source!=b.source||a.origin!=b.origin||
               (a.origin!=BattleEvidenceOrigin::live&&a.origin!=BattleEvidenceOrigin::replay)||!row.after->continuous||
               row.before->terminal||a.round!=b.round||b.tick<=a.tick||b.tick-a.tick!=1||row.after->own_readback.empty()||
               row.after->own_readback.back().tick!=b.tick||row.after->own_readback.back().applied!=row.applied)
                throw std::invalid_argument("learning transition lacks contiguous source or matching own input evidence");
            if(lane.last!=row.before){lane.ring.clear();lane.until=width_;lane.first=true;}
            lane.ring.push_back(row);if(lane.ring.size()>width_)lane.ring.pop_front();lane.last=row.after;
            if(--lane.until==0){classify(lane,counts[side]);lane.until=hop_;}
        }
    }
};
}
std::array<BattleWindowCounts,2> visit_battle_experience_windows(const BattleTrajectories& match,std::size_t width,
                   const BattleFamilyDecoder& decoder,const WindowVisitor& visitor,std::size_t hop){
    WindowScan scan(match.match_id,width,hop,decoder,visitor);
    if(!match.complete)return {};
    if(!match.seats[0].terminal_seen&&!match.seats[1].terminal_seen)throw std::invalid_argument("learning source lacks a real terminal");
    for(unsigned i=0;i<2;++i){const auto& lane=match.seats[i];if(lane.drained||lane.capture_dropped || lane.samples.size()!=lane.transitions)
            throw std::invalid_argument("partial lane passed as a full learning batch; use the streaming window consumer");}
    for(const auto& lane:match.seats)scan.add(lane.seat,lane.samples);
    return scan.counts;
}

struct BattleExperienceRecorder::Impl {
    BattleTrajectoryRecorder recorder;
    std::array<std::vector<BattleExperience>,2> rows;
    WindowScan scan;
    std::array<std::size_t,2> buffered{};
    Impl(std::string id,std::array<std::optional<std::string>,2> players,std::size_t width,BattleFamilyDecoder decoder)
        :recorder(id,std::move(players)),scan(std::move(id),width,width,std::move(decoder),[this](const BattleObservedWindow& w){
            auto& row=rows[physical(w.actor.seat)].emplace_back(w.experience);row.seat=w.actor.seat;
        }){}
};
BattleExperienceRecorder::BattleExperienceRecorder(std::string id,std::array<std::optional<std::string>,2> players,
        std::size_t width,BattleFamilyDecoder decoder):impl_(std::make_unique<Impl>(std::move(id),std::move(players),width,std::move(decoder))){}
BattleExperienceRecorder::~BattleExperienceRecorder()=default;
void BattleExperienceRecorder::observe(BattleSeat seat,const BattleFrame& frame){
    auto& s=*impl_;
    if(s.recorder.observe(seat,frame) && ++s.buffered[physical(seat)]>=8){
        s.scan.add(seat,s.recorder.drain(seat).samples);s.buffered[physical(seat)]=0;
    }
}
std::array<std::vector<BattleExperience>,2> BattleExperienceRecorder::finish(){
    auto& s=*impl_;auto match=s.recorder.finish(true);
    for(const auto& lane:match.seats)s.scan.add(lane.seat,lane.samples);
    return std::move(s.rows);
}

namespace {
using Json=std::ostream;
void quoted(Json& out,const std::string& text){
    constexpr char hex[]="0123456789abcdef";out<<'"';
    for(unsigned char c:text){if(c=='"'||c=='\\'){out<<'\\'<<char(c);}else if(c<32){out<<"\\u00"<<hex[c>>4]<<hex[c&15];}else out<<char(c);}
    out<<'"';
}
template<class T,class F> void optional(Json& o,const std::optional<T>& v,F emit){if(v)emit(*v);else o<<"null";}
template<class T> void number(Json& o,const std::optional<T>& v){optional(o,v,[&](auto n){o<<+n;});}
void text_or_null(Json& o,const std::optional<std::string>& x){optional(o,x,[&](const auto& s){quoted(o,s);});}
const char* boolean(bool v){return v?"true":"false";}
void truth(Json& o,const std::optional<bool>& v){optional(o,v,[&](bool k){o<<boolean(k);});}
template<class T,class F> void array(Json& o,const T& values,F emit){bool first=true;o<<'[';
    for(const auto& v:values){if(!first)o<<',';first=false;emit(v);}o<<']';}
void point(Json& o,double x,double y){o<<'['<<x<<','<<y<<']';}
void track(Json& o,BattleTrack id){o<<'['<<id.id<<','<<id.generation<<']';}
void win(Json& o,const BattleTickWindow& t){o<<'['<<t.first<<',';number(o,t.last);o<<']';}
void extent(Json& o,const BattleExtent& e){o<<"\"coverage\":\""<<(e.coverage==BattleCoverage::complete?"complete":e.coverage==BattleCoverage::partial?"partial":"missing")<<"\",\"visible_total\":";number(o,e.visible_total);}
void boxes(Json& o,const BattleInventory<perception::Quad>& value){o<<'{';extent(o,value.extent);o<<",\"items\":";
    array(o,value.items,[&](const auto& q){array(o,q,[&](const auto& xy){point(o,xy[0],xy[1]);});});o<<'}';}
void base(Json& o,const BattleFighter& f){
    auto field=[&](BattleField k,auto v){if(battle_knows(f.known,k))o<<v;else o<<"null";};
    o<<"{\"known\":"<<f.known<<",\"character\":";field(BattleField::character,f.character);
    o<<",\"action\":";field(BattleField::action,f.action);o<<",\"phase\":";field(BattleField::phase,f.phase);
    o<<",\"action_frame\":";field(BattleField::action_frame,f.action_frame);o<<",\"position\":";
    if(battle_knows(f.known,BattleField::position))point(o,f.x,f.y);else o<<"null";
    o<<",\"hp\":";field(BattleField::hp,f.hp);o<<",\"resource\":";field(BattleField::resource,f.resource);
    o<<",\"facing\":";field(BattleField::facing,f.facing);o<<'}';
}
void facts(Json& o,const BattleFighterFacts& f){o<<"{\"geometry_anchor\":";optional(o,f.geometry_anchor,[&](auto p){point(o,p.x,p.y);});
    o<<",\"attacks\":";boxes(o,f.attacks);o<<",\"hurts\":";boxes(o,f.hurts);o<<",\"constraints\":";
    array(o,f.constraints,[&](const BattleConstraint& c){o<<"{\"kind\":"<<static_cast<unsigned>(c.kind)<<",\"value\":"<<boolean(c.value)<<",\"command\":";
        number(o,c.command);o<<",\"window\":";optional(o,c.window,[&](auto w){win(o,w);});o<<'}';});o<<",\"resources\":";
    array(o,f.resources,[&](const BattleResource& r){o<<"{\"kind\":"<<r.kind<<",\"value\":"<<r.value<<",\"maximum\":";number(o,r.maximum);o<<'}';});
    o<<",\"nominal_timing\":";optional(o,f.nominal_timing,[&](const BattleNominalTiming& t){o<<"{\"stage\":"<<static_cast<unsigned>(t.stage)
        <<",\"sequence_elapsed\":";number(o,t.sequence_elapsed);o<<",\"stage_elapsed\":";number(o,t.stage_elapsed);
        o<<",\"stage_remaining\":";number(o,t.stage_remaining);o<<",\"startup_length\":";number(o,t.startup_length);
        o<<",\"active_length\":";number(o,t.active_length);o<<",\"recovery_length\":";number(o,t.recovery_length);o<<'}';});o<<'}';}
void owner(Json& o,const std::optional<BattleSeat>& s){optional(o,s,[&](auto side){o<<physical(side);});}
void geometry(Json& o,const BattleGeometryRisk& risk){o<<"{\"contact\":"<<static_cast<int>(risk.contact)<<",\"linear_first_contact\":";
    number(o,risk.first_contact);o<<",\"linear_coverage_complete\":"<<boolean(risk.forecast_complete)<<'}';}
void spans(Json& o,const std::vector<BattleActionSpan>& s){array(o,s,[&](const auto& v){o<<'[';
    if(battle_knows(v.known,BattleField::action))o<<v.action;else o<<"null";o<<',';
    if(battle_knows(v.known,BattleField::phase))o<<v.phase;else o<<"null";o<<','<<v.first<<','<<v.last<<','<<boolean(v.onset_known)<<']';});}
void observation(Json& o,const BattleTemporalState& t){
    const auto& v=*t.observation;const auto& stamp=v.stamp();
    o<<"{\"record\":\"observation\",\"seat\":"<<physical(stamp.observer)<<",\"round\":"<<stamp.round<<",\"tick\":"<<stamp.tick;
    o<<",\"source\":";quoted(o,stamp.source);o<<",\"origin\":\""<<(stamp.origin==BattleEvidenceOrigin::live?"live":"replay")<<"\",\"active\":"<<boolean(t.active)<<",\"terminal\":"<<boolean(t.terminal);
    o<<",\"continuous\":"<<boolean(t.continuous)<<",\"segment_first\":"<<t.segment_first<<",\"retained_from\":"<<t.oldest_tick<<",\"dropped\":"<<t.dropped_updates;
    o<<",\"coarse\":"<<t.percept.coarse<<",\"detail\":"<<t.percept.detail<<",\"temporal_key\":"<<t.context_key<<",\"self\":";base(o,t.self);o<<",\"opponent\":";base(o,t.foe);
    o<<",\"self_facts\":";facts(o,v.self());o<<",\"opponent_facts\":";facts(o,v.foe());
    auto velocity=[&](const auto& d){optional(o,d,[&](auto p){point(o,p.x,p.y);});};
    o<<",\"self_velocity\":";velocity(t.self_velocity);o<<",\"opponent_velocity\":";velocity(t.foe_velocity);
    o<<",\"self_actions\":";spans(o,t.self_actions);o<<",\"opponent_actions\":";spans(o,t.foe_actions);
    o<<",\"own_physical_history\":";array(o,t.own_readback,[&](auto r){o<<'['<<r.tick<<',';number(o,r.applied);o<<']';});
    o<<",\"entities\":{";extent(o,v.entities().extent);o<<",\"items\":[";
    for(std::size_t i=0;i<v.entities().items.size();++i){const auto& e=v.entities().items[i];const auto& m=t.entities.at(i);if(i)o<<',';
        o<<"{\"track\":";optional(o,e.track,[&](auto k){track(o,k);});o<<",\"kind\":"<<static_cast<unsigned>(e.kind)<<",\"type\":"<<e.type;
        o<<",\"owner\":";owner(o,e.owner);o<<",\"targets\":";number(o,e.target_seats);o<<",\"position\":";optional(o,e.position,[&](auto p){point(o,p.x,p.y);});
        o<<",\"velocity\":";velocity(m.velocity);o<<",\"velocity_from_source\":"<<boolean(e.velocity.has_value())<<",\"entered\":";truth(o,m.entered);
        o<<",\"attack_regions\":";boxes(o,e.attacks);o<<",\"active_window\":";optional(o,e.active,[&](auto w){win(o,w);});o<<'}';}
    o<<"]},\"disappeared\":";array(o,t.disappeared,[&](auto k){track(o,k);});o<<",\"disappearances_complete\":"<<boolean(t.disappearances_complete);
    o<<",\"telegraphs\":{";extent(o,v.events().extent);o<<",\"items\":";array(o,v.events().items,[&](const auto& e){o<<"{\"type\":"<<e.type<<",\"owner\":";owner(o,e.owner);
        o<<",\"track\":";optional(o,e.origin,[&](auto k){track(o,k);});o<<",\"possible_updates\":";win(o,e.possible_updates);o<<'}';});o<<'}';
    o<<",\"incoming\":";geometry(o,t.incoming);o<<",\"outgoing\":";geometry(o,t.outgoing);o<<",\"opportunity\":";truth(o,t.opportunity);
    o<<",\"health_lead\":";number(o,t.health_lead);o<<",\"resource_lead\":";number(o,t.resource_lead);
    o<<",\"self_rear_room\":";number(o,t.self_rear_room);o<<",\"opponent_rear_room\":";number(o,t.foe_rear_room);o<<'}';
}
void transition(Json& o,const BattleTrajectorySample& row){const auto& a=row.before->observation->stamp();const auto& b=row.after->observation->stamp();
    o<<"{\"record\":\"transition\",\"seat\":"<<physical(row.actor.seat)<<",\"round\":"<<a.round<<",\"from\":"<<a.tick<<",\"to\":"<<b.tick;
    o<<",\"actor_character\":";number(o,row.actor.character);o<<",\"opponent_character\":";number(o,row.actor.opponent_character);
    o<<",\"actor_id\":";text_or_null(o,row.actor.player_id);o<<",\"opponent_id\":";text_or_null(o,row.actor.opponent_id);
    o<<",\"own_applied\":";number(o,row.applied);o<<",\"self_action\":";number(o,row.visible_action);o<<",\"opponent_action\":";number(o,row.visible_opponent_action);
    o<<",\"self_onset\":";truth(o,row.action_onset);o<<",\"opponent_onset\":";truth(o,row.opponent_onset);o<<",\"net_hp_exchange\":";number(o,row.net_hp_exchange);o<<'}';}
template<class F>void line(Json& out,F emit){std::ostringstream buffer;buffer.imbue(std::locale::classic());buffer<<std::setprecision(std::numeric_limits<double>::max_digits10);
    emit(buffer);buffer<<'\n';const auto text=buffer.str();out.write(text.data(),static_cast<std::streamsize>(text.size()));if(!out)throw std::runtime_error("failed to write battle trajectory");}
}

void write_battle_structured_observation(std::ostream& output,const BattleTemporalState& state,std::size_t capacity){
    if(!state.observation || !factual_battle_origin(state.observation->stamp().origin))
        throw std::invalid_argument("structured recorded observation requires a factual snapshot");
    const auto& view=*state.observation;
    const auto batch=state.entity_batch(capacity);
    line(output,[&](auto& o){
        o<<"{\"schema\":\"fightlab.structured-observation.v2\",\"match_id\":";quoted(o,view.stamp().match_id);
        o<<",\"game_frame\":";number(o,view.stamp().game_frame);
        o<<",\"snapshot\":";observation(o,state);
        const auto& g=view.global();
        o<<",\"global\":{\"displayed_rule\":";number(o,g.displayed_rule);o<<",\"rule_active\":";truth(o,g.rule_active);
        o<<",\"meter\":";number(o,g.meter);o<<",\"known_rules\":"<<g.known_rules<<",\"enabled_rules\":"<<g.enabled_rules<<"}";
        o<<",\"segment_counts\":{\"self_onsets\":"<<state.self_onsets<<",\"foe_onsets\":"<<state.foe_onsets
            <<",\"acknowledged_updates\":"<<state.acknowledged_updates<<"}";
        o<<",\"entity_samples\":";array(o,view.entities().items,[&](const auto& e){optional(o,e.sample,[&](const auto& v){
            o<<"{\"sequence\":"<<v.sequence<<",\"pose\":"<<v.pose<<",\"parent\":";optional(o,v.parent,[&](auto p){track(o,p);});
            o<<",\"activation_edge\":";truth(o,v.activated);o<<'}';});});
        o<<",\"batch\":{\"rule_version\":"<<batch.rule_version<<",\"observed\":"<<batch.observed<<",\"processed\":"<<batch.processed
            <<",\"overflow\":"<<batch.overflow<<",\"omitted_touching\":"<<batch.omitted_touching<<",\"omitted_projected\":"<<batch.omitted_projected
            <<",\"omitted_unknown\":"<<batch.omitted_unknown<<",\"earliest_omitted_contact\":";number(o,batch.earliest_omitted_contact);
        o<<",\"individual_coverage\":";number(o,batch.individual_coverage);o<<",\"cautious\":"<<boolean(batch.cautious());
        const auto assessment=batch.assess();
        o<<",\"entity_response\":"<<unsigned(assessment.response)<<",\"response_evidence\":"<<unsigned(assessment.evidence)
            <<",\"permits_unprotected_commitment\":"<<boolean(assessment.permits_unprotected_commitment())
            <<",\"contact_by_updates\":";number(o,assessment.contact_by);
        auto integers=[&](const auto& values){array(o,values,[&](auto v){o<<+v;});};
        o<<",\"indices\":";integers(batch.indices);o<<",\"mask\":";integers(batch.mask);o<<",\"field_masks\":";integers(batch.field_masks);
        o<<"}}";
    });
}

BattleTrajectoryWriter::BattleTrajectoryWriter(std::ostream& output,std::string match):BattleTrajectoryWriter(output,output,output,std::move(match)){}
BattleTrajectoryWriter::BattleTrajectoryWriter(std::ostream& output,std::ostream& first,std::ostream& second,std::string match)
    :stream_(&output),lanes_{&first,&second},match_id_(std::move(match)){
    if(!valid_id(match_id_))throw std::invalid_argument("a trajectory export needs a stable match ID");
    line(*stream_,[&](Json& o){o<<"{\"record\":\"header\",\"schema\":\"fightlab-dual-observed-v1\",\"match_id\":";quoted(o,match_id_);o<<'}';});
}
void BattleTrajectoryWriter::append(BattleSeat seat,const std::vector<std::shared_ptr<const BattleTemporalState>>& observations,
                                   const std::vector<BattleTrajectorySample>& transitions){
    if(finished_||failed_)throw std::logic_error("trajectory writer is no longer available");const auto side=physical(seat);
    auto preceding=last_[side];std::size_t next=0;
    for(const auto& frame:observations){
        if(!frame||!frame->observation)throw std::invalid_argument("unstamped trajectory record");const auto& stamp=frame->observation->stamp();
        if(stamp.observer!=seat||stamp.match_id!=match_id_||(stamp.origin!=BattleEvidenceOrigin::live&&stamp.origin!=BattleEvidenceOrigin::replay))throw std::invalid_argument("wrong seat or source in export");
        if(preceding){const auto& old=preceding->observation->stamp();if(stamp.round<old.round || (old.round==stamp.round&&stamp.tick<=old.tick)||old.source!=stamp.source||old.origin!=stamp.origin)
            throw std::invalid_argument("repeated, out-of-order or mixed-source export chunk");}
        if(frame->continuous){if(!preceding||next>=transitions.size()||transitions[next].before!=preceding||transitions[next].after!=frame||transitions[next].actor.seat!=seat)
            throw std::invalid_argument("missing or conflicting trajectory transition");++next;}
        preceding=frame;
    }
    if(next!=transitions.size())throw std::invalid_argument("extra trajectory transition");
    try {next=0;for(const auto& frame:observations){line(*lanes_[side],[&](Json& o){observation(o,*frame);});
        if(frame->continuous)line(*lanes_[side],[&](Json& o){transition(o,transitions[next++]);});}}
    catch(...){failed_=true;throw;}
    last_[side]=std::move(preceding);frames_[side]+=observations.size();samples_[side]+=transitions.size();
}
void BattleTrajectoryWriter::write(const BattleTrajectoryChunk& chunk){append(chunk.seat,chunk.frames,chunk.samples);}
void BattleTrajectoryWriter::finish(const BattleTrajectories& match){
    if(finished_||failed_||match.match_id!=match_id_)throw std::invalid_argument("trajectory final record does not match its writer");
    for(unsigned i=0;i<2;++i){const auto& seat=match.seats[i];if(physical(seat.seat)!=i||frames_[i]+seat.frames.size()!=seat.observations||samples_[i]+seat.samples.size()!=seat.transitions)
        throw std::invalid_argument("a trajectory chunk was skipped");}
    for(const auto& seat:match.seats)append(seat.seat,seat.frames,seat.samples);
    try{line(*stream_,[&](Json& o){o<<"{\"record\":\"match_end\",\"complete\":"<<boolean(match.complete)<<",\"seats\":";
        array(o,match.seats,[&](const auto& lane){o<<"{\"seat\":"<<physical(lane.seat)<<",\"player_id\":";text_or_null(o,lane.player_id);
            o<<",\"observations\":"<<lane.observations<<",\"transitions\":"<<lane.transitions<<",\"breaks\":"<<lane.discontinuities
             <<",\"missing_inputs\":"<<lane.missing_commands<<",\"capture_dropped\":"<<lane.capture_dropped<<",\"terminal_seen\":"<<boolean(lane.terminal_seen)<<'}';});o<<'}';});
        for(auto* lane:lanes_)if(lane!=stream_){lane->flush();if(!*lane)throw std::runtime_error("failed to flush a battle trajectory lane");}
        stream_->flush();if(!*stream_)throw std::runtime_error("failed to flush battle trajectory");}
    catch(...){failed_=true;throw;}finished_=true;
}

namespace {
namespace fs=std::filesystem;
std::string hexadecimal(std::uint64_t value){std::ostringstream o;o<<std::hex<<std::setw(16)<<std::setfill('0')<<value;return o.str();}
fs::path private_stage(const fs::path& dir){
    static std::atomic<std::uint64_t> seq{};fs::create_directories(dir);
    for(;;){const auto time=std::chrono::steady_clock::now().time_since_epoch().count();
        auto staging=dir/(".pending-trajectory-"+hexadecimal(time)+"-"+hexadecimal(seq.fetch_add(1)));
        if(fs::create_directory(staging))return staging;}
}
void remove_stage(const fs::path& path) noexcept {
    if(path.empty())return;std::error_code ec;
    for(auto name:{"first.tmp","second.tmp","assembled.tmp"})fs::remove(path/name,ec);
    fs::remove(path,ec);
}
bool equal_files(const fs::path& a,const fs::path& b){
    if(fs::file_size(a)!=fs::file_size(b))return false;
    std::ifstream x(a,std::ios::binary),y(b,std::ios::binary);if(!x||!y)throw std::runtime_error("cannot compare an existing trajectory");
    std::array<char,32768> p,q;
    do{x.read(p.data(),p.size());y.read(q.data(),q.size());
        if(x.bad()||y.bad())throw std::runtime_error("failed during trajectory comparison");
        if(x.gcount()!=y.gcount()||!std::equal(p.begin(),p.begin()+x.gcount(),q.begin()))return false;
    }while(x.gcount());return x.eof()&&y.eof();
}
std::uint64_t assemble(const fs::path& stage,const std::string& envelope){
    const auto split=envelope.find('\n');if(split==std::string::npos)throw std::runtime_error("missing trajectory envelope");
    std::ofstream out(stage/"assembled.tmp",std::ios::binary);if(!out)throw std::runtime_error("cannot assemble trajectory");
    std::uint64_t hash=14695981039346656037ULL;
    auto write=[&](const char* data,std::size_t n){out.write(data,static_cast<std::streamsize>(n));
        for(std::size_t i=0;i<n;++i)hash=(hash^static_cast<unsigned char>(data[i]))*1099511628211ULL;};
    write(envelope.data(),split+1);std::array<char,32768> buffer;
    for(auto name:{"first.tmp","second.tmp"}){std::ifstream in(stage/name,std::ios::binary);if(!in)throw std::runtime_error("missing trajectory lane");
        while(in.read(buffer.data(),buffer.size())||in.gcount())write(buffer.data(),static_cast<std::size_t>(in.gcount()));
        if(!in.eof()||in.bad())throw std::runtime_error("cannot read trajectory lane");}
    write(envelope.data()+split+1,envelope.size()-split-1);out.close();if(!out)throw std::runtime_error("cannot finish trajectory file");return hash;
}
}

struct BattleTrajectoryFileSink::Impl {
    struct Pending {BattleSeat seat{};BattleFrame frame;bool boundary{};};
    fs::path directory,stage;std::size_t batch,capacity,retained;bool keep_partial;
    std::string id;std::array<std::optional<std::string>,2> players;
    std::mutex mutex;std::condition_variable wake;std::deque<Pending> queue;std::thread worker;
    std::array<bool,2> boundary{};std::array<std::size_t,2> lost{};
    bool active{},closing{},requested{},ended{};std::exception_ptr error;BattleSinkResult result;
    std::size_t window{},hop{};BattleFamilyDecoder decoder;BattleTrajectoryFileSink::WindowCommit commit;

    Impl(fs::path dir,std::size_t b,std::size_t c,std::size_t keep,bool partial)
        :directory(std::move(dir)),batch(b),capacity(c),retained(keep),keep_partial(partial){
        if(directory.empty()||!batch||!capacity||!retained)throw std::invalid_argument("trajectory sink requires a directory and positive bounds");
    }
    void run(){
        try{
            BattleTrajectoryRecorder recorder(id,players,retained);
            std::array<std::ofstream,2> spool;spool[0].open(stage/"first.tmp",std::ios::binary);spool[1].open(stage/"second.tmp",std::ios::binary);
            if(!spool[0]||!spool[1])throw std::runtime_error("cannot open private trajectory lanes");
            std::ostringstream envelope;BattleTrajectoryWriter writer(envelope,spool[0],spool[1],id);
            std::array<std::size_t,2> buffered{};BattleSinkResult saved;
            std::array<std::vector<BattleObservedWindow>,2> windows;std::unique_ptr<WindowScan> scan;
            if(commit)scan=std::make_unique<WindowScan>(id,window,hop,decoder,[&](const BattleObservedWindow& w){windows[physical(w.actor.seat)].push_back(w);});
            for(;;){
                Pending job;
                {std::unique_lock lock(mutex);wake.wait(lock,[&]{return closing||!queue.empty();});
                    if(queue.empty()){saved.dropped=lost;break;}job=std::move(queue.front());queue.pop_front();}
                const auto i=physical(job.seat);if(job.boundary)recorder.break_segment(job.seat);
                if(!recorder.observe(job.seat,job.frame)){++saved.duplicates[i];continue;}
                if(++buffered[i]>=batch){auto chunk=recorder.drain(job.seat);writer.write(chunk);
                    if(scan)scan->add(job.seat,chunk.samples);buffered[i]=0;}
            }
            saved.overflowed=saved.dropped[0]!=0||saved.dropped[1]!=0;
            auto match=recorder.finish(requested && !saved.overflowed);saved.complete=match.complete;
            for(unsigned i=0;i<2;++i){saved.observations[i]=match.seats[i].observations;saved.transitions[i]=match.seats[i].transitions;
                match.seats[i].capture_dropped=saved.dropped[i];if(scan&&saved.complete)scan->add(match.seats[i].seat,match.seats[i].samples);}
            if(saved.complete||keep_partial){
                writer.finish(match);for(auto& lane:spool){lane.close();if(!lane)throw std::runtime_error("failed closing trajectory spool");}
                const auto hash=assemble(stage,envelope.str());
                const auto stem=hexadecimal(detail::record_checksum(id));
                saved.path=directory/(saved.complete?"match-"+stem+".jsonl":"partial-"+stem+"-"+hexadecimal(hash)+".jsonl");
                std::error_code ec;fs::create_hard_link(stage/"assembled.tmp",saved.path,ec);
                if(!ec)saved.published=true;
                else if(fs::is_regular_file(saved.path) && equal_files(stage/"assembled.tmp",saved.path))saved.reused=true;
                else if(fs::exists(saved.path))throw std::runtime_error("conflicting immutable trajectory for this match ID");
                else throw fs::filesystem_error("cannot publish immutable trajectory",saved.path,ec);
                if(scan&&saved.complete)commit(id,windows,scan->counts);
            }
            {std::lock_guard lock(mutex);result=std::move(saved);}
        }catch(...){std::deque<Pending> discarded;{std::lock_guard lock(mutex);error=std::current_exception();discarded.swap(queue);}}
        remove_stage(stage);
    }
};

BattleTrajectoryFileSink::BattleTrajectoryFileSink(std::filesystem::path output,std::size_t batch,std::size_t cap,std::size_t retained,bool partial)
    :impl_(std::make_unique<Impl>(std::move(output),batch,cap,retained,partial)){}
BattleTrajectoryFileSink::~BattleTrajectoryFileSink(){if(impl_->worker.joinable()){try{end_match(false);}catch(...) {}}}
void BattleTrajectoryFileSink::learn_windows(std::size_t width,BattleFamilyDecoder decoder,WindowCommit commit,std::size_t hop){
    if(!width||width>(std::numeric_limits<unsigned>::max)()||!decoder||!commit)throw std::invalid_argument("invalid streaming window configuration");
    auto& s=*impl_;std::lock_guard lock(s.mutex);if(s.active)throw std::logic_error("configure a learning consumer between matches");
    s.window=width;s.hop=hop;s.decoder=std::move(decoder);s.commit=std::move(commit);
}
void BattleTrajectoryFileSink::begin_match(std::string id,std::array<std::optional<std::string>,2> players){
    if(!valid_id(id))throw std::invalid_argument("a trajectory sink needs a stable match ID");
    for(const auto& p:players)if(p&&!valid_id(*p))throw std::invalid_argument("use null for an unknown player ID");
    auto& s=*impl_;std::lock_guard lock(s.mutex);if(s.active)throw std::logic_error("a trajectory match is already open");
    s.id=std::move(id);s.players=std::move(players);s.stage=private_stage(s.directory);
    s.boundary={};s.lost={};s.error={};s.result={};s.closing=false;s.ended=false;s.requested=false;s.active=true;
    try{s.worker=std::thread([&s]{s.run();});}catch(...){s.active=false;remove_stage(s.stage);throw;}
}
BattleCaptureStatus BattleTrajectoryFileSink::observe(BattleSeat seat,const BattleFrame& frame){
    const auto i=physical(seat);if(!frame.public_view)throw std::invalid_argument("a queued trajectory needs an observed seat stamp");
    const auto& stamp=frame.public_view->stamp();auto& s=*impl_;
    {std::lock_guard lock(s.mutex);
        if(!s.active||s.closing)throw std::logic_error("no open trajectory match");
        if(stamp.observer!=seat||stamp.match_id!=s.id||stamp.tick!=frame.tick||stamp.round!=frame.round||
           (stamp.origin!=BattleEvidenceOrigin::live&&stamp.origin!=BattleEvidenceOrigin::replay))throw std::invalid_argument("mismatched or hypothetical trajectory input");
        if(s.error)return BattleCaptureStatus::failed;
        if(s.queue.size()>=s.capacity){++s.lost[i];s.boundary[i]=true;return BattleCaptureStatus::over_capacity;}
        s.queue.push_back({seat,frame,s.boundary[i]});s.boundary[i]=false;}
    s.wake.notify_one();return BattleCaptureStatus::queued;
}
void BattleTrajectoryFileSink::break_segment(BattleSeat seat){auto& s=*impl_;std::lock_guard lock(s.mutex);
    if(!s.active||s.closing)throw std::logic_error("no open trajectory match");s.boundary[physical(seat)]=true;}
BattleSinkResult BattleTrajectoryFileSink::end_match(bool complete){auto& s=*impl_;
    {std::lock_guard lock(s.mutex);
        if(!s.active){if(!s.ended||s.requested!=complete)throw std::logic_error("no matching trajectory completion");
            if(s.error)std::rethrow_exception(s.error);return s.result;}
        if(s.closing)throw std::logic_error("trajectory completion is already in progress");s.closing=true;s.requested=complete;}
    s.wake.notify_one();s.worker.join();
    std::lock_guard lock(s.mutex);s.active=false;s.ended=true;if(s.error)std::rethrow_exception(s.error);return s.result;
}
} // namespace fightlab::strategy
