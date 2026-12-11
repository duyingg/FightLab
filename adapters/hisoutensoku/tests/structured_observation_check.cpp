#include "../strategy/battle_observation.hpp"
#include "../native/adapter_replay_rows.hpp"
#include "strategy/battle_trajectory.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace s = fightlab::strategy;
namespace h = fightlab::hisoutensoku;
namespace f = fightlab_fusion;

static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static soku_list::Entry body(int id, int age, int owner, double x) {
    soku_list::Entry row{};
    row.status = soku_list::Status::measured;
    auto& e = row.object;
    e.id = id;
    e.age = age;
    e.owner = owner;
    e.action = 801;
    e.x = static_cast<float>(x);
    e.kind = int(soku_sure::CombatKind::active_grazable);
    return row;
}

static s::BattleFrame fixture(std::vector<soku_list::Entry> rows, unsigned tick = 10,
                              unsigned seat = 0, unsigned weather = 2, bool structured=true) {
    soku_list::Frame objects;
    objects.header.available = objects.header.camera_known = 1;
    objects.header.list_known = {1,1};
    for (const auto& row : rows) ++objects.header.visited.at(row.object.owner);
    objects.header.declared = objects.header.visited;
    objects.entries = std::move(rows);
    f::Features wire{};
    wire[weather] = 1;
    wire[f::hud + 22] = 1;
    std::array<float,26> base{};
    base[0] = base[8] = 5;
    base[5] = base[13] = base[7] = base[15] = 1;
    return h::make_public_observation(base,&wire,&objects,
        {"fixture","fixture",static_cast<s::BattleSeat>(seat),1,tick},0,tick,false,true,false,structured);
}

static void distinct_public_mechanics() {
    auto parent = body(3,3,1,80);
    auto child = body(5,2,1,110);
    child.object.parent = 3;
    auto first = fixture({parent,child});
    child.object.sequence = 2;
    auto second = fixture({parent,child});
    s::BattleTemporalHistory a,b;
    require(a.observe(first).context_key != b.observe(second).context_key,
            "different visible projectile stages collapsed to one decision context");
    require(second.public_view->entities().items[1].sample->parent==s::BattleTrack{3,8},"parent lifetime");
    auto hidden=parent;hidden.status=soku_list::Status::outside_view;
    require(!fixture({hidden,child}).public_view->entities().items[0].sample->parent,"hidden parent leaked");
    require(!fixture({child}).public_view->entities().items[0].sample->parent,"unobserved parent became factual");
    require(s::BattleTemporalHistory().observe(fixture({},10,0,1)).context_key!=
            s::BattleTemporalHistory().observe(fixture({},10,0,19)).context_key,"weather changed but input key did not");
    require(s::BattleTemporalHistory().observe(fixture({},10,0,1,false)).context_key==
            s::BattleTemporalHistory().observe(fixture({},10,0,19,false)).context_key,"legacy compatibility path changed");
}

static void timeline() {
    s::BattleTemporalHistory timeline(2);
    auto a=body(7,1,1,10), b=body(8,1,1,20);
    auto start=timeline.observe(fixture({a,b}));
    a.object.x=23;b.object.x=8;
    a.object.age=b.object.age=2;a.object.vx=13;b.object.vx=-12;
    auto crossed=timeline.observe(fixture({b,a},11));
    require(crossed.entities[0].track==start.entities[1].track && crossed.entities[1].track==start.entities[0].track &&
        crossed.entities[0].entered==false && crossed.entities[0].velocity->x==-12,"crossing matched by distance");
    a.object.age=1; // Same numeric public ID, new birth.
    auto reused=timeline.observe(fixture({a},12));
    require(reused.entities[0].entered==true && !reused.entities[0].velocity &&
        reused.disappeared.size()==2 && reused.acknowledged_updates==3 && reused.own_readback.size()==2,"ID reuse or long history");
    auto repeated=timeline.observe(fixture({a},12));
    require(repeated.acknowledged_updates==3,"duplicate updated counters");
    require(!timeline.observe(fixture({a},15)).continuous,"gap joined");
    require(!timeline.observe(fixture({a},16,1)).continuous,"opposite physical seat joined same-role duel");
}

static void roundtrip(){
    auto parent=body(3,3,1,80),child=body(5,2,1,110);
    child.object.parent=3;child.object.sequence=6;child.object.pose=9;child.object.armed_edge=1;
    auto view=fixture({parent,child});
    auto state=s::BattleTemporalHistory().observe(view);
    std::ostringstream output;
    s::write_battle_structured_observation(output,state,4);
    const auto j=nlohmann::json::parse(output.str());
    require(j.at("schema")=="fightlab.structured-observation.v2" && j.at("match_id")=="fixture" &&
        j["snapshot"]["tick"]==10 && j["snapshot"]["seat"]==0 && j["game_frame"].is_null(),"snapshot clock");
    const auto& sample=j["entity_samples"][1];
    require(sample["sequence"]==6 && sample["pose"]==9 && sample["activation_edge"]==true &&
        sample["parent"]==nlohmann::json::array({3,8}),"structured fields failed JSON roundtrip");
    require(j["global"]["displayed_rule"]==2 && j["batch"]["mask"]==nlohmann::json::array({1,1,0,0}) &&
        j["batch"]["field_masks"][3]==0 && j["batch"]["overflow"]==0,"structured masks failed JSON roundtrip");
}

static auto quad(int x){return fightlab::perception::Quad{{{x,0},{x+2,0},{x+2,2},{x,2}}};}

static void risk_selection(){
    s::BattleSensing sensing;
    s::BattleFighterFacts fighter;
    fighter.geometry_anchor=s::BattlePoint{0,0};
    fighter.hurts={ {s::BattleCoverage::complete,1},{quad(0)} };
    sensing.fighters[0].common=fighter;
    for(unsigned i=0;i<6;++i){
        s::BattleEntity e;e.track=s::BattleTrack{i+1,2};e.owner=s::BattleSeat::second;
        e.position=s::BattlePoint{double(3+i),0};e.velocity=fightlab::perception::Velocity{0,0};e.target_seats=1;
        e.attacks={{s::BattleCoverage::complete,1},{quad(i==5?20:i==4?0:3+i)}};
        if(i==5)e.velocity->x=-5;
        s::BattleDisclosure<s::BattleEntity> row;row.common=e;sensing.entities.push_back(row);
    }
    s::BattleDelayedEvent telegraph{1,s::BattleSeat::second,s::BattleTrack{4,2},{15,{}}};
    s::BattleDisclosure<s::BattleDelayedEvent> event;event.common=telegraph;sensing.events.push_back(event);
    sensing.entity_extent[0]={s::BattleCoverage::complete,6};
    sensing.event_extent[0]={s::BattleCoverage::complete,1};
    s::BattleTemporalHistory history;
    s::BattleTemporalState state;
    for(unsigned t:{10,11}){
        s::BattleFrame frame;frame.tick=t;frame.public_view=s::make_battle_public_view({"risk","fixture",s::BattleSeat::first,0,t},sensing);
        state=history.observe(frame);
    }
    auto batch=state.entity_batch(3);
    require(batch.indices==std::vector<std::size_t>({4,5,3}) && batch.overflow==3 && batch.cautious(),"urgent, swept and delayed threat ordering");
    auto empty=state.entity_batch(0);
    require(empty.omitted_touching==1 && empty.omitted_projected==2 && empty.earliest_omitted_contact==0. &&
        empty.individual_coverage==0.,"omitted threat aggregate");
    require(empty.assess().response==s::BattleEntityResponse::protect_now && empty.assess().evidence==s::BattleEntityEvidence::aggregate &&
        !empty.assess().permits_unprotected_commitment() && empty.assess().contact_by==0.,"omitted contact failed to trigger a defensive response");
    auto padded=state.entity_batch(8);
    require(padded.processed==6 && padded.mask[5] && !padded.mask[6] && !padded.field_masks[6] &&
        (padded.field_masks[0]&unsigned(s::BattleEntityField::position)),"row/field padding");
    sensing.entity_extent[0]={s::BattleCoverage::partial,{}};
    s::BattleFrame partial;partial.public_view=s::make_battle_public_view({"partial","fixture",s::BattleSeat::first},sensing);
    batch=history.observe(partial).entity_batch(8);
    require(batch.cautious() && !batch.visible_total && !batch.individual_coverage && !batch.overflow,"partial source extended to fake total");
    s::BattleSensing quiet;
    quiet.entity_extent[0]={s::BattleCoverage::complete,1};
    s::BattleEntity harmless;harmless.target_seats=0;
    s::BattleDisclosure<s::BattleEntity> safe;safe.common=harmless;quiet.entities.push_back(safe);
    partial.public_view=s::make_battle_public_view({"quiet","fixture",s::BattleSeat::first},quiet);
    auto calm=history.observe(partial);
    require(calm.entity_batch(1).assess().permits_unprotected_commitment() && !calm.entity_batch(0).assess().permits_unprotected_commitment(),
        "individual evidence and aggregate evidence gave the same unprotected clearance");
    empty.omitted_touching=0;empty.earliest_omitted_contact=3.5;
    require(empty.assess().response==s::BattleEntityResponse::reserve_defense && empty.assess().contact_by==3.5,"omitted imminent forecast lost");
}

static void audit(const std::filesystem::path& path,unsigned seat,const std::string& game,const char* examples){
    namespace rep=fightlab::adapter_replay;
    std::ifstream input(path,std::ios::binary);
    char magic[8];
    require(bool(input.read(magic,8)) && !std::memcmp(magic,rep::skill_magic,8),"expected an original FLSREP10 lane");
    s::BattleTemporalHistory timeline;
    std::map<std::string,std::uint64_t> n;
    std::array<std::uint64_t,5> kinds{};
    std::map<s::BattleTrack,std::pair<int,double>> preceding;
    std::map<std::pair<int,int>,s::BattleTrack> handles;
    std::optional<s::BattleFrame> previous;
    std::ofstream example;
    if(examples){example.exceptions(std::ios::failbit|std::ios::badbit);example.open(examples,std::ios::binary);}
    bool sampled_dense=false;
    using Clock=std::chrono::steady_clock;
    std::array<std::vector<std::uint64_t>,3> duration_ns;
    while(input.peek()!=EOF){
        const auto t0=Clock::now();
        auto row=rep::read(input,true,true,true);
        const auto t1=Clock::now();
        s::MoveId held=0;
        for(unsigned bit=0;bit<10;++bit){
            const float value=row.base[16+bit];
            require(value==0 || value==1,"nonbinary original control readback");
            if(value==1)held|=1u<<bit;
        }
        auto view=h::make_public_observation(row.base,&row.extension,&row.objects,
            {game,"FLSREP10",static_cast<s::BattleSeat>(seat),row.round,row.tick,s::BattleEvidenceOrigin::replay,row.tick},
            held,row.tick,false,true,true,true);
        auto state=timeline.observe(view);
        const auto t2=Clock::now();
        auto batch=state.entity_batch(4);
        const auto t3=Clock::now();
        const std::array<Clock::time_point,4> times{t0,t1,t2,t3};
        for(unsigned i=0;i<3;++i)duration_ns[i].push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(times[i+1]-times[i]).count());
        if(!state.continuous){preceding.clear();handles.clear();}
        std::map<s::BattleTrack,std::pair<int,double>> current;
        const auto& visible=view.public_view->entities().items;
        std::size_t count=0,enemy=0,touching=0,forecast=0;
        for(const auto& r:row.objects.entries){
            const bool measured=r.status==soku_list::Status::measured;
            if(!measured && r.status!=soku_list::Status::other_visual){++n["private_or_unresolved_rows"];continue;}
            if(measured && r.object.kind==int(soku_sure::CombatKind::fighter_attack))continue;
            if(!row.objects.header.camera_known || !row.objects.header.available)continue;
            const auto& item=visible.at(count++);
            require(item.owner==static_cast<s::BattleSeat>(r.object.owner) && item.type==unsigned(r.object.action) &&
                item.position && item.position->x==r.object.x && item.position->y==r.object.y,"source/public entity mismatch");
            if(measured){
                require(item.sample && item.sample->sequence==unsigned(r.object.sequence) && item.sample->pose==unsigned(r.object.pose),"lost public stage");
                if(item.track){
                    require(item.track->id==unsigned(r.object.id) &&
                        item.track->generation==row.tick-unsigned(r.object.age-1),"identity birth mismatch");
                    current.emplace(*item.track,std::make_pair((r.object.owner<<16)|r.object.action,r.object.x));
                    auto inserted=handles.emplace(std::make_pair(r.object.owner,r.handle),*item.track);
                    if(!inserted.second && !(inserted.first->second==*item.track)){
                        ++n["observed_handle_new_track"];inserted.first->second=*item.track;
                    }
                }
                enemy+=r.object.owner!=int(seat) && r.object.kind>=1 && r.object.kind<=int(soku_sure::CombatKind::inactive_attack);
            }
            ++kinds.at(unsigned(item.kind));n["tracked"]+=item.track.has_value();
            n["stage_rows"]+=item.sample.has_value();n["parent_rows"]+=item.sample && item.sample->parent;
            n["activated_edges"]+=item.sample && item.sample->activated==true;
        }
        require(count==visible.size() && batch.processed+batch.overflow==count && std::count(batch.mask.begin(),batch.mask.end(),1)==batch.processed,"entity conservation");
        if(examples && (!n["updates"] || (!sampled_dense && enemy>4))){
            s::write_battle_structured_observation(example,state,4);
            sampled_dense=sampled_dense || enemy>4;
        }
        std::set<std::size_t> kept(batch.indices.begin(),batch.indices.end());
        for(std::size_t i=0;i<count;++i)if(!kept.count(i)){
            touching+=state.entities[i].incoming.contact==fightlab::perception::RegionContact::touching;
            forecast+=state.entities[i].incoming.first_contact.has_value();
        }
        require(touching==batch.omitted_touching && forecast==batch.omitted_projected,"omitted geometry aggregate mismatch");
        const auto bounded=batch.assess();
        const auto full=state.entity_batch(count).assess();
        require(!(bounded.permits_unprotected_commitment() && !full.permits_unprotected_commitment()),"omission relaxed defense");
        if(full.response==s::BattleEntityResponse::protect_now || full.response==s::BattleEntityResponse::reserve_defense)
            require(bounded.response==full.response && bounded.contact_by==full.contact_by,"bounded path lost full incoming alarm or ETA");
        n["bounded_protect_now"]+=bounded.response==s::BattleEntityResponse::protect_now;
        n["bounded_reserve_defense"]+=bounded.response==s::BattleEntityResponse::reserve_defense;
        n["bounded_withhold_clearance"]+=bounded.response==s::BattleEntityResponse::withhold_clearance;
        n["bounded_evidence_aggregate"]+=bounded.evidence==s::BattleEntityEvidence::aggregate;
        n["bounded_withheld_after_dropping_detail"]+=full.permits_unprotected_commitment() && !bounded.permits_unprotected_commitment();
        for(auto first=current.begin();first!=current.end();++first){
            auto a=preceding.find(first->first);if(a==preceding.end() || a->second.first!=first->second.first)continue;
            for(auto second=std::next(first);second!=current.end();++second){
                if(first->second.first!=second->second.first)continue;
                auto b=preceding.find(second->first);if(b==preceding.end() || b->second.first!=second->second.first)continue;
                if((a->second.second-b->second.second)*(first->second.second-second->second.second)<0)
                    ++n["same_owner_type_crossing_pairs"];
            }
        }
        preceding.swap(current);
        n["current_swept_touching"]+=state.incoming.contact==fightlab::perception::RegionContact::touching;
        n["unidentified_rows"]+=count-preceding.size();
        n["visible_spawn_events"]+=std::count_if(state.entities.begin(),state.entities.end(),[](const auto& e){return e.entered==true;});
        n["visible_disappear_events"]+=state.disappeared.size();
        if(previous && state.continuous){
            n["foe_hp_decrease_updates"]+=previous->foe.hp>view.foe.hp;
            if(s::battle_knows(previous->self.known,s::BattleField::resource) && s::battle_knows(view.self.known,s::BattleField::resource))
                n["self_spirit_gain_updates"]+=view.self.resource>previous->self.resource;
        }
        previous=view;
        ++n["updates"];n["public_rows"]+=count;n["batch_rows"]+=batch.processed;n["overflow_rows"]+=batch.overflow;
        n["overflow_updates"]+=batch.overflow!=0;n["enemy_over_four_updates"]+=enemy>4;
        n["legacy_enemy_projectiles"]+=enemy;n["legacy_enemy_omitted"]+=enemy>4?enemy-4:0;
        n["maximum_enemy_projectiles"]=std::max<std::uint64_t>(n["maximum_enemy_projectiles"],enemy);
        n["maximum_public_rows"]=std::max<std::uint64_t>(n["maximum_public_rows"],count);
        n["omitted_touching"]+=touching;n["omitted_projected"]+=forecast;n["omitted_unknown"]+=batch.omitted_unknown;
        n["incomplete_updates"]+=batch.coverage!=s::BattleCoverage::complete;
        n["rule_active_updates"]+=view.public_view->global().rule_active==true;
        n["visible_weather_updates"]+=view.public_view->global().displayed_rule.has_value();
        n["unknown_effect_updates"]+=view.public_view->global().known_rules==0;
        n["visible_card_cost_updates"]+=std::any_of(view.public_view->self().resources.begin(),view.public_view->self().resources.end(),
            [](const auto& resource){return resource.kind==3;});
        n["visible_pose_graze_updates"]+=row.objects.fighters[seat].source==soku_fighters::Source::measured && row.extension[f::graze]==1;
        n["self_hitstop_updates"]+=s::battle_constraint(view.public_view->self(),s::BattleConstraintKind::hitstop,row.tick,row.tick)==true;
        n["foe_flight_action_updates"]+=view.foe.action==214;
        n["foe_air_updates"]+=state.percept.foe_air;n["foe_blockstun_updates"]+=s::battle_constraint(view.public_view->foe(),s::BattleConstraintKind::blockstun,row.tick,row.tick)==true;
        n["self_cancel_updates"]+=s::battle_constraint(view.public_view->self(),s::BattleConstraintKind::cancel,row.tick,row.tick)==true;
    }
    require(input.eof() && n["updates"],"replay not completely read");
    if(examples)example.close();
    const std::array<std::string,3> stages{"capture_decode","public_temporal","batch4"};
    for(unsigned i=0;i<stages.size();++i){
        auto& samples=duration_ns[i];std::sort(samples.begin(),samples.end());
        for(unsigned percentile:{50,95,99,100})n["latency_ns_"+stages[i]+"_p"+std::to_string(percentile)]=samples[((samples.size()-1)*percentile)/100];
    }
    for(unsigned i=0;i<kinds.size();++i)n["kind_"+std::to_string(i)]=kinds[i];
    for(const auto& p:n)std::cout<<p.first<<" "<<p.second<<'\n';
}

int main(int argc,char** argv) try {
    if(argc==4 || argc==5){audit(argv[1],static_cast<unsigned>(std::stoul(argv[2])),argv[3],argc==5?argv[4]:nullptr);return 0;}
    require(argc==1,"expected no arguments or FLSREP10_PATH SEAT SOURCE_ID");
    distinct_public_mechanics();
    timeline();
    risk_selection();
    roundtrip();
    std::cout << "structured observation checks passed\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
