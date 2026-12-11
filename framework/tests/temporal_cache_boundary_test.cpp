#include "strategy/battle_loop.hpp"
#include <iostream>
namespace s=fightlab::strategy;
void check(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}
template<class F> bool refused(F fn){try{fn();}catch(const std::invalid_argument&){return true;}return false;}
s::BattleFrame frame(unsigned tick,std::string match="cache-test",s::BattleSeat seat=s::BattleSeat::first,
                     std::string source="stock",unsigned round=0){
    s::BattleFrame f;f.round=round;f.tick=tick;
    f.self={5,0,0,0,.3+tick*.01,0,.8,.5,1};f.foe={6,0,0,0,.7,0,.8,.5,-1};
    f.public_view=s::make_battle_public_view({std::move(match),std::move(source),seat,round,tick,s::BattleEvidenceOrigin::live,1000+tick},{});
    return f;
}
struct Port final:s::BattlePort{
    unsigned sent{};
    std::vector<s::BattleCommand> commands(const s::BattleFrame&,const s::BattlePercept&,const s::CommandSequence&)override{return {{0,{0}}};}
    std::vector<s::MoveId> enemy_phases(const s::BattleFrame&)override{return {0};}
    void apply(s::MoveId m)override{check(m==0,"Illegal submission");++sent;}
};
void repeated(){
    s::BattleReasoner bank(1);s::BattleLoopConfig cfg;cfg.command_updates=1;cfg.background.depth=0;cfg.learn_completed_matches=false;
    s::BattleLoop loop(bank,cfg);Port port;loop.begin_match("cache-test","");
    auto start=frame(10);loop.step(start,port);
    bool refused_rebind=false;
    try{loop.begin_match("different-match","different-controller");}catch(const std::logic_error&){refused_rebind=true;}
    check(refused_rebind,"Active match silently rebound to another controller");
    check(loop.step(frame(10),port).duplicate && port.sent==1,"Equivalent repeated observation advanced the executor");
    auto candidate=frame(10,"other-match");
    check(refused([&]{loop.step(candidate,port);}),"Different match accepted at same serial number");
    candidate=frame(10,"cache-test",s::BattleSeat::second);
    check(refused([&]{loop.step(candidate,port);}),"Wrong seat accepted on repeated update");
    candidate=frame(10,"cache-test",s::BattleSeat::first,"another-source");
    check(refused([&]{loop.step(candidate,port);}),"Different acquisition source accepted on repeated update");
    candidate=start;candidate.public_view.reset();
    check(refused([&]{loop.step(candidate,port);}),"Missing evidence accepted on repeated update");
    candidate=start;candidate.self.hp=.25;
    check(refused([&]{loop.step(candidate,port);}),"Conflicting fighter accepted at same tick");
    s::BattleSensing changed;changed.global.common=s::BattleGlobalFacts{};changed.global.common->meter=400;
    candidate=start;candidate.public_view=s::make_battle_public_view(start.public_view->stamp(),changed);
    check(refused([&]{loop.step(candidate,port);}),"Conflicting public world accepted at same tick");
    candidate=start;candidate.public_view=frame(9).public_view;
    check(refused([&]{loop.step(candidate,port);}),"Stale disclosure accepted on repeated update");
    auto next=frame(11);next.acknowledged=true;auto d=loop.step(next,port);
    check(d.decision && d.decision->situation->continuous && d.decision->situation->oldest_tick==10 && port.sent==2,
        "Rejected duplicate changed original history or submitted an input");
    check(refused([&]{loop.step(start,port);}),"Out-of-order live tick accepted");
    std::cout<<"duplicate_idempotent=true conflicting_match_seat_source_field_clock_rejected=true physical_submissions=2\n";
}
struct CounterProvider final:s::BattleWorldProvider{
    mutable unsigned calls{};bool immutable;
    explicit CounterProvider(bool value=true):immutable(value){}
    bool cacheable()const noexcept override{return immutable;}
    s::BattleWorldPrediction predict(const s::BattleWorldState&,s::MoveId,s::MoveId,const s::BattleWorldRemainder&,
                                      const s::BattleWorldCheckpoint&)const override{++calls;return {};}
};
void retention(){
    auto p=std::make_shared<CounterProvider>();s::BattleWorldCacheOptions disabled;disabled.max_entries=0;
    s::BattleWorldModel initial({p},{},{},disabled);
    auto extended=initial.with_fallback(std::make_shared<CounterProvider>());
    auto f=frame(1);s::BattleWorldState q{s::perceive_battle(f),1,f.public_view,{},0};
    extended->predict_shared(q,1,2);extended->predict_shared(q,1,2);
    const auto st=extended->cache_stats();
    check(st.bypasses==2 && !st.hits && st.resident_entries==0,"Adding fallback silently enabled disabled cache");
    auto cap=disabled;cap.max_entries=1;cap.max_bytes=65536;
    s::BattleWorldModel bounded({p},{},{},cap);
    auto limited=bounded.with_fallback(std::make_shared<CounterProvider>());
    limited->predict_shared(q,1,2);limited->predict_shared(q,2,2);
    const auto bounded_stats=limited->cache_stats();
    check(bounded_stats.resident_entries==1 && bounded_stats.evictions==1 && bounded_stats.estimated_bytes<=cap.max_bytes,
        "Fallback lost configured eviction and byte limit");
    std::cout<<"disabled_bypasses="<<st.bypasses<<" bounded_resident="<<bounded_stats.resident_entries<<" evictions="<<bounded_stats.evictions<<"\n";
}
void cache_context(){
    auto p=std::make_shared<CounterProvider>();s::BattleWorldModel world({p});
    auto f=frame(1);s::BattleWorldState q{s::perceive_battle(f),1,f.public_view,{},0};
    auto baseline=world.predict_shared(q,1,2);check(world.predict_shared(q,1,2)==baseline && p->calls==1,"Immutable repeat missed");
    auto other=q;other.percept.foe_character=7;world.predict_shared(other,1,2);
    other=q;other.percept.self_character=0;world.predict_shared(other,1,2);
    other=q;other.percept.temporal_key=728;world.predict_shared(other,1,2);
    other=q;other.command_inputs={2,0};world.predict_shared(other,1,2);
    other=q;other.view=frame(1,"other").public_view;world.predict_shared(other,1,2);
    other=q;other.view=frame(1,"cache-test",s::BattleSeat::second).public_view;world.predict_shared(other,1,2);
    world.predict_shared(q,2,1);
    struct Rules final:s::BattleWorldRuleState{std::optional<std::size_t> cache_bytes()const noexcept override{return sizeof(Rules);}};
    other=q;other.rule_state=std::make_shared<Rules>();world.predict_shared(other,1,2);
    other.rule_state=std::make_shared<Rules>();world.predict_shared(other,1,2);
    check(p->calls==10 && world.cache_stats().hits==1,"Different actor, history, rules, seat, match or command reused stale result");
    auto new_gen=std::make_shared<CounterProvider>();s::BattleWorldModel generation({new_gen});
    check(generation.predict_shared(q,1,2)!=baseline && new_gen->calls==1 && !generation.cache_stats().hits,"Different generation reused prior cache");
    auto fallback=world.with_fallback(new_gen);fallback->predict_shared(q,1,2);
    check(new_gen->calls==2 && !fallback->cache_stats().hits,"Changed providers reused prior cache");
    auto mutable_backend=std::make_shared<CounterProvider>(false);s::BattleWorldModel dynamic({mutable_backend});
    dynamic.predict_shared(q,1,2);dynamic.predict_shared(q,1,2);
    check(dynamic.cache_stats().bypasses==2 && mutable_backend->calls==2,"Mutable backend cached");
    std::cout<<"immutable_hits=1 distinct_context_misses=10 fresh_generation_misses=1 changed_provider_misses=1 mutable_bypasses=2\n";
}
void causal(){
    s::BattleTemporalHistory history(3);auto f=frame(0);history.observe(f);
    for(unsigned tick=1;tick<5;++tick)history.observe(frame(tick));
    auto short_window=history.observe(frame(5));
    check(short_window.continuous && short_window.segment_first==0 && short_window.dropped_updates>0,"Short history lost contiguous segment identity");
    auto after_gap=history.observe(frame(7));check(!after_gap.continuous && !after_gap.self_velocity,"Jump bridged unknown updates");
    auto next=history.observe(frame(0,"cache-test",s::BattleSeat::first,"stock",1));
    check(!next.continuous && !next.self_velocity && !next.dropped_updates,"Round carried old velocity");
    auto role=frame(1,"cache-test",s::BattleSeat::first,"stock",1);role.foe.character=12;
    check(!history.observe(role).continuous,"Role change carried temporal state");
    s::BattleReasoner bank;const auto before=bank.freeze();
    const auto journal_path=std::filesystem::temp_directory_path()/("fightlab-reject-branch-"+std::to_string(s::IdleWorker::Clock::now().time_since_epoch().count()));
    s::BattleJournal journal(journal_path,"observed-only");
    for(const auto origin:{s::BattleEvidenceOrigin::predicted,s::BattleEvidenceOrigin::hypothetical}){
        auto simulated=f;simulated.public_view=s::make_battle_public_view({"cache-test","branch",s::BattleSeat::first,0,0,origin,{}},{});
        check(refused([&]{history.observe(simulated);}),"Simulated input altered factual history");
        s::BattleExperience row;row.before=row.after=s::perceive_battle(f);row.origin=origin;
        check(refused([&]{bank.observe_match("simulated","",true,{row});}) && bank.freeze()==before,"Simulated branch entered real memory");
        s::BattleMatch match;match.id="branch";match.rows={row};
        bool rejected=false;try{journal.commit(match);}catch(const std::exception&){rejected=true;}
        check(rejected && !std::filesystem::exists(journal_path),"Simulated branch published on disk");
    }
    check(bank.freeze()->match_count()==0,"Simulation published a match");
    std::cout<<"oldest_tick="<<short_window.oldest_tick<<" dropped_updates="<<short_window.dropped_updates
        <<" gap_and_round_discontinuous=true role_reset=true rejected_origins=2 real_match_count=0\n";
}
int main(){
    bool ok=true;
    for(const auto& c:std::vector<std::pair<const char*,void(*)()>>{{"duplicate",repeated},{"fallback_cache_limits",retention},
        {"cache_identity",cache_context},{"causal_history",causal}}){
        try{c.second();std::cout<<"PASS "<<c.first<<"\n";}catch(const std::exception& e){ok=false;std::cout<<"FAIL "<<c.first<<" "<<e.what()<<"\n";}
    }
    return ok?0:1;
}
