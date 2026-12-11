// Offline rolling-origin evaluation of four physical key updates from original FLSREP9 captures.
#include "../native/adapter_replay_rows.hpp"
#include "opponent_replay_inputs.hpp"
#include "strategy/command_sequence.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <tuple>

namespace fs=std::filesystem;
namespace seq=fightlab::strategy;
namespace rep=fightlab::adapter_replay;
using Json=nlohmann::json;
using Keys=seq::CommandSequence;
constexpr unsigned steps=4, horizon=16;
constexpr char schema[]="hisoutensoku-1.10a:flsrep9-raw-held-v1:own-history8-anchor-facing:coarse3x2x2x5:detail5x5x16x16:four-inputs:net-hp16-div10000-v1";

namespace {
void require(bool condition,const char* message) { if (!condition) throw std::runtime_error(message); }
Json read_json(const fs::path& path) {
    std::ifstream input(path); if (!input) throw std::runtime_error("missing "+path.string());
    return Json::parse(input);
}
void write(const fs::path& p,const Json& j) {
    std::ofstream out(p);out<<j.dump(2)<<'\n';
    if (!out) throw std::runtime_error("cannot write evaluation file");
}
struct Fighter {
    int role,action,elapsed,hp,spirit,facing;
    double x,y;
};
Fighter fighter(const float* p) {
    return {int(std::lround(p[0])),int(std::lround(p[3]*1000)),int(std::lround(p[4]*1000)),
        int(std::lround(p[5]*10000)),int(std::lround(p[6]*1000)),int(std::lround(p[7])),p[1]*1280.,p[2]*1000.};
}
Json public_frame(const Fighter& f) {
    return {{"role",f.role},{"action",f.action},{"action_frame",f.elapsed},{"hp",f.hp},{"spirit",f.spirit},
            {"facing",f.facing},{"x",f.x},{"y",f.y}};
}
struct Frame { unsigned round,tick; Fighter named,defender; };
struct Segment { std::size_t first,end; std::optional<std::size_t> raw_first; };
struct Match {
    const Json& meta;
    replay_inputs::PairStream physical;
    std::vector<Frame> frames;
    std::vector<Segment> segments;
    explicit Match(const Json& m):meta(m),physical(fs::u8path(m.at("source").get<std::string>()),
                 m.at("rep_payload"),m.at("rep_input_pairs"),m.at("seat")) {
        std::ifstream in(fs::u8path(m.at("seat_file").get<std::string>()),std::ios::binary);
        char magic[8];
        require(bool(in.read(magic,8)) && !std::memcmp(magic,rep::fighter_magic,8),"expected FLSREP9");
        std::vector<replay_inputs::Label> labels;
        const int named=m.at("seat");
        while (in.peek()!=std::char_traits<char>::eof()) {
            const auto row=rep::read(in,true,true,false);
            Frame frame{row.round,row.tick,fighter(row.base.data()),fighter(row.base.data()+8)};
            require(frame.named.role==m.at("characters").at(named) && frame.defender.role==m.at("characters").at(1-named),
                    "public fighter order mismatch");
            frames.push_back(frame);
            unsigned held=0;
            for (unsigned bit=0;bit<10;++bit) {
                require(row.base[16+bit]==0 || row.base[16+bit]==1,"invalid capture held bit");
                held|=unsigned(row.base[16+bit])<<bit;
            }
            labels.push_back({held,replay_inputs::Controller::legal_masks().at(row.action),bool(row.valid)});
        }
        require(!in.bad() && frames.size()==m.at("rows") && m.at("terminal").get<bool>(),"incomplete capture");
        std::size_t prior_end=0;
        for (std::size_t first=0;first<frames.size();) {
            std::size_t end=first+1;
            while (end<frames.size() && frames[end].round==frames[end-1].round && frames[end].tick==frames[end-1].tick+1) ++end;
            const auto aligned=physical.align(labels,first,end);
            const bool valid=aligned.raw_start && *aligned.raw_start>=prior_end;
            const auto& archived=m.at("segments").at(segments.size());
            require(archived.at("round")==frames[first].round && archived.at("first_tick")==frames[first].tick &&
                    archived.at("rows")==end-first && archived.at("matched_occurrences_capped_at_two")==aligned.occurrences &&
                    archived.at("unique_and_ordered")==valid,"independent physical alignment disagrees");
            if (valid) {
                require(archived.at("raw_pair_at_first_held")==*aligned.raw_start,"wrong held index");
                prior_end=*aligned.raw_start+end-first;
            }
            segments.push_back({first,end,valid?aligned.raw_start:std::nullopt});
            first=end;
        }
        require(segments.size()==m.at("segments").size(),"missing alignment segment");
    }
    std::array<unsigned,2> pair(std::size_t raw) const {
        const unsigned named=meta.at("seat");
        std::array<unsigned,2> result{};
        result[named]=physical.named.at(raw);result[1-named]=physical.defender.at(raw);return result;
    }
};

unsigned distance_bin(const Frame& f) {
    const double d=std::abs(f.named.x-f.defender.x);
    return d<160?0u:d<400?1u:2u;
}
seq::CommandSituation situation(const Match& m,const Segment& segment,std::size_t row,std::size_t raw) {
    const auto& f=m.frames[row];
    const int a=f.named.action;
    const unsigned posture=a>=0 && a<50?0:a>=50 && a<200?1:a>=200 && a<300?2:a>=300 && a<700?3:4;
    std::uint64_t coarse=(((distance_bin(f)*2u+(f.defender.y>1.))*2u+(f.named.y>1.))*5u)+posture;
    std::uint64_t detail=(std::uint64_t(f.defender.role)<<37)|(std::uint64_t(f.named.role)<<32)|
                         (std::uint64_t(std::uint16_t(f.defender.action))<<16)|std::uint16_t(a);
    Keys history;
    const auto length=(std::min)(std::size_t(8),row-segment.first+1);
    for (std::size_t i=raw+1-length;i<=raw;++i) {
        const unsigned mask=m.physical.defender[i];
        if (replay_inputs::Controller::legal(mask)) history.push_back(replay_inputs::orient(mask,f.defender.facing));
        else history.clear();
    }
    return {coarse,detail,std::move(history)};
}
bool legal_sequence(const Keys& keys) {
    return keys.size()==steps && std::all_of(keys.begin(),keys.end(),[](auto m){return replay_inputs::Controller::legal(m);});
}
Keys absolute(const Keys& keys,int facing) {
    Keys result;
    for (auto k:keys) result.push_back(replay_inputs::orient(k,facing));
    return result;
}
struct Counts {
    std::uint64_t n{},top4{},behavior_changes{},value_changes{};
    std::array<std::uint64_t,3> exact{},per_update{};
    template<class Menu> void score(const Keys& held,const Keys& actual,const Menu& menu) {
        ++n;
        const std::array<const Keys*,3> policies{&held,&menu.behavioral().commands,&menu.by_value().commands};
        for (std::size_t a=0;a<policies.size();++a) {
            exact[a]+=*policies[a]==actual;
            for (std::size_t i=0;i<steps;++i) per_update[a]+=policies[a]->at(i)==actual[i];
        }
        top4+=std::any_of(menu.candidates.begin(),menu.candidates.end(),[&](const auto& c){return c.commands==actual;});
        behavior_changes+=*policies[1]!=held;value_changes+=*policies[2]!=held;
    }
    Json json() const {
        return {{"n",n},{"exact",exact},{"individual_updates",per_update},{"top4",top4},
                {"behavior_differs_from_hold",behavior_changes},{"value_differs_from_hold",value_changes}};
    }
};
struct Exclusions {
    std::uint64_t unaligned{},not_neutral{},unknown_facing{},invalid_current{},short_label{},invalid_label{},no_value{};
    Json json() const {return {{"unaligned_updates",unaligned},{"not_neutral",not_neutral},
        {"unknown_facing",unknown_facing},{"invalid_current_physical_key",invalid_current},{"four_update_tail",short_label},
        {"illegal_future_physical_key",invalid_label},{"valid_behavior_without_16_update_value",no_value}};}
};
struct Location {std::size_t row,raw,end;};
std::optional<Keys> label(const Match& m,const Location& at,int facing,Exclusions& x) {
    if (at.end-at.row<=steps) {++x.short_label;return {};}
    Keys keys;
    for (unsigned j=1;j<=steps;++j) {
        const auto k=m.physical.defender[at.raw+j];
        if (!replay_inputs::Controller::legal(k)) {++x.invalid_label;return {};}
        keys.push_back(replay_inputs::orient(k,facing));
    }
    if (at.end-at.row<=horizon) ++x.no_value;
    return keys;
}
template<class F> void queryable(const Match& m,Exclusions& x,F evaluate) {
    for (const auto& seg:m.segments) {
        if (!seg.raw_first) {x.unaligned+=seg.end-seg.first;continue;}
        for (std::size_t i=seg.first;i<seg.end;++i) {
            const auto& own=m.frames[i].defender;
            if (own.action<0 || own.action>10) {++x.not_neutral;continue;}
            if (own.facing!=1 && own.facing!=-1) {++x.unknown_facing;continue;}
            const std::size_t raw=*seg.raw_first+i-seg.first;
            if (!replay_inputs::Controller::legal(m.physical.defender[raw])) {++x.invalid_current;continue;}
            evaluate(Location{i,raw,seg.end},seg,situation(m,seg,i,raw));
        }
    }
}
std::optional<double> payoff(const Match& m,const Location& l) {
    if (l.end-l.row<=horizon) return {};
    const auto& a=m.frames[l.row];const auto& b=m.frames[l.row+horizon];
    const auto hp=(a.named.hp-b.named.hp)-(a.defender.hp-b.defender.hp);
    return std::clamp(hp/10000.,-1.,1.);
}
Json train(const Match& m,seq::CommandSequenceModel& model) {
    std::vector<seq::SequenceObservation> samples;Exclusions x;
    queryable(m,x,[&](Location at,const Segment&,seq::CommandSituation situation) {
        auto target=label(m,at,m.frames[at.row].defender.facing,x);
        if (target) samples.push_back({std::move(situation),std::move(*target),payoff(m,at)});
    });
    require(!samples.empty() && model.observe_match(m.meta.at("sha256").get<std::string>(),true,samples),
            "empty or duplicate source in complete reference data");
    return {{"sha256",m.meta.at("sha256")},{"when",m.meta.at("when")},{"samples",samples.size()},{"exclusions",x.json()}};
}

Json identity(const Json& m) {
    Json j;for (auto key:{"sha256","when","player","source","rep_payload","rep_input_pairs","characters","seat_file","seat_sha256"})
        j[key]=m.at(key);
    int seat=m.at("seat");j["named_seat"]=seat;j["defender_seat"]=1-seat;
    return j;
}
template<class Menu> Json freeze_choice(const Match& m,const Location& at,const seq::CommandSituation& state,
                                        const Keys& held,const Menu& menu,unsigned prior) {
    const auto& f=m.frames[at.row];const int facing=f.defender.facing;
    Json j=identity(m.meta);
    j.update({{"selected",true},{"prior_reference_matches",prior},{"round",f.round},{"tick",f.tick},{"facing",facing},
        {"source_raw_anchor",at.raw},{"flsrep9_row",at.row},{"coarse",state.coarse},{"detail",state.detail},
        {"history_absolute",absolute(state.recent,facing)},{"history_canonical",state.recent},
        {"current_inputs",m.pair(at.raw)},{"hold",absolute(held,facing)},{"behavior",absolute(menu.behavioral().commands,facing)},
        {"value",absolute(menu.by_value().commands,facing)},{"covered_probability",menu.covered_probability}});
    j["top4"]=Json::array();j["candidates"]=Json::array();
    for (const auto& c:menu.candidates) {
        const auto abs=absolute(c.commands,facing);
        j["top4"].push_back(abs);
        Json info={{"absolute",abs},{"canonical",c.commands},{"probability",c.probability},{"incumbent",c.incumbent},
            {"matches",c.matches},{"samples",c.samples},{"support_level",c.support_level},
            {"value_matches",c.value_matches},{"incumbent_value_matches",c.incumbent_value_matches},{"value_level",c.value_level}};
        info["advantage"]=c.advantage?Json(*c.advantage):Json(nullptr);j["candidates"].push_back(std::move(info));
    }
    // Future rows are attached only after the command choices have been captured.
    const auto limit=(std::min)(std::size_t(horizon),at.end-at.row-1);
    j["full_16_update_window"]=limit==horizon;j["frames"]=Json::array();
    const unsigned seat=m.meta.at("seat");
    for (std::size_t k=0;k<=limit;++k) {
        const auto& next=m.frames[at.row+k];const auto keys=m.pair(at.raw+k);
        const Fighter& p1=seat==0?next.named:next.defender;const Fighter& p2=seat==1?next.named:next.defender;
        j["frames"].push_back({{"offset",k},{"round",next.round},{"tick",next.tick},{"source_raw_index",at.raw+k},
            {"flsrep9_row",at.row+k},{"p1_input",keys[0]},{"p2_input",keys[1]},{"p1_hp",p1.hp},{"p2_hp",p2.hp},
            {"p1",public_frame(p1)},{"p2",public_frame(p2)}});
    }
    return j;
}
template<class Snapshot> Json test(const Match& m,const Snapshot& model,unsigned prior,Json& groups) {
    using Key=std::tuple<std::uint64_t,std::uint64_t,Keys>;
    using Menu=decltype(model.propose(std::declval<const seq::CommandSituation&>(),std::declval<const Keys&>(),4,legal_sequence));
    std::map<Key,Menu> cache;
    Counts all,changed;Exclusions x;Json previous=nullptr,threat=nullptr;
    const auto& old=m.meta.at("previous_anchor");
    queryable(m,x,[&](Location at,const Segment& seg,const seq::CommandSituation& state) {
        const auto& f=m.frames[at.row];
        const Keys held(steps,state.recent.back());
        const Key key{state.coarse,state.detail,state.recent};
        auto found=cache.find(key);
        if (found==cache.end()) found=cache.emplace(key,model.propose(state,held,4,legal_sequence)).first;
        const auto& menu=found->second;
        require(!menu.candidates.empty() && menu.candidates.size()<=4,"bad sequence menu size");
        if (!old.is_null() && old.at("round")==f.round && old.at("tick")==f.tick) {
            require(old.at("source_raw_anchor")==at.raw && previous.is_null(),"old raw clock changed");
            previous=freeze_choice(m,at,state,held,menu,prior);
        }
        const auto gap=old.is_null()?64LL:std::llabs(static_cast<long long>(at.raw)-old.at("source_raw_anchor").get<long long>());
        if (threat.is_null() && (at.row-seg.first)%16==0 && distance_bin(f)==0 && f.named.action>=300 && f.named.action<=699 && gap>=64)
            threat=freeze_choice(m,at,state,held,menu,prior);
        // The frozen prediction above has no access to this subsequent original input.
        const auto target=label(m,at,f.defender.facing,x);
        if (target) {
            all.score(held,*target,menu);
            if (*target!=held) changed.score(held,*target,menu);
        }
    });
    auto missing=[&](const std::string& reason) {auto j=identity(m.meta);j["selected"]=false;j["reason"]=reason;return j;};
    if (!old.is_null()) {
        if (previous.is_null()) {
            const auto raw=old.at("source_raw_anchor").get<std::size_t>();
            const auto keys=m.pair(raw);
            const unsigned defender=1-m.meta.at("seat").get<unsigned>();
            previous=missing(replay_inputs::Controller::legal(keys[defender]) ?
                             "old_anchor_not_queryable":"illegal_current_physical_input");
            const auto row=std::find_if(m.frames.begin(),m.frames.end(),[&](const Frame& f) {
                return old.at("round")==f.round && old.at("tick")==f.tick;
            });
            require(row!=m.frames.end(),"old anchor frame disappeared");
            previous.update({{"round",row->round},{"tick",row->tick},{"flsrep9_row",row-m.frames.begin()},
                {"source_raw_anchor",raw},{"facing",row->defender.facing},{"current_inputs",keys},
                {"prior_reference_matches",prior},{"hold",nullptr},{"behavior",nullptr},{"value",nullptr},{"top4",Json::array()}});
        }
        groups["previous"]["queries"].push_back(std::move(previous));
    }
    groups["threat"]["queries"].push_back(threat.is_null()?missing("no_queryable_grid_near_visible_attack_at_separation"):std::move(threat));
    return {{"sha256",m.meta.at("sha256")},{"player",m.meta.at("player")},{"when",m.meta.at("when")},
        {"prior_reference_matches",prior},{"all",all.json()},{"changed",changed.json()},{"exclusions",x.json()},
        {"distinct_situations",cache.size()}};
}
Json menu_signature(const seq::SequenceMenu& menu) {
    Json candidates=Json::array();
    for (const auto& c:menu.candidates) {
        candidates.push_back({c.commands,c.probability,c.incumbent,c.matches,c.samples,c.support_level,
            c.advantage?Json(*c.advantage):Json(nullptr),c.value_matches,c.incumbent_value_matches,c.value_level});
    }
    return {menu.covered_probability,menu.behavioral().commands,menu.by_value().commands,std::move(candidates)};
}
void export_inference(const Json& games,const fs::path& out,const std::string& checksum) {
    const auto frozen=read_json(out/"frozen-plans.json");
    require(frozen.at("inputs_sha256")==checksum,"cannot check final inference model against different source identities");
    seq::CommandSequenceModel model(steps,4.,2,schema);
    std::uint64_t samples=0;
    // The held-out rows and published choices do not enter this final training pass.
    for (const auto& game:games) if (game.at("split")=="reference") {
        samples+=train(Match(game),model).at("samples").get<std::uint64_t>();
    }
    const auto original=model.freeze();
    require(original->match_count()==190 && original->horizon()==steps && original->schema()==schema,
            "incomplete reference-only deployment snapshot");
    const auto staged=out/"sequence-model.bin.pending";
    {
        std::ofstream binary(staged,std::ios::binary|std::ios::trunc);
        original->write(binary);binary.close();
        require(bool(binary),"failed to stage the deployment model");
    }
    std::ifstream encoded(staged,std::ios::binary);
    const auto restored=seq::CommandSequenceModel::Snapshot::read(encoded,schema);
    require(restored->match_count()==original->match_count() && restored->horizon()==steps && restored->schema()==schema,
            "serialized model lost its contract");
    bool wrong_schema_rejected=false;
    try {
        std::ifstream second(staged,std::ios::binary);
        (void)seq::CommandSequenceModel::Snapshot::read(second,"different-input-clock");
    } catch (const std::exception&) { wrong_schema_rejected=true; }
    require(wrong_schema_rejected,"incompatible schema was accepted");
    std::size_t checked{},ranks{};
    for (auto group:{"previous","threat"}) for (const auto& q:frozen.at("groups").at(group).at("queries")) {
        if (!q.at("selected").get<bool>()) continue;
        seq::CommandSituation situation{q.at("coarse"),q.at("detail"),q.at("history_canonical").get<Keys>()};
        const Keys held(steps,situation.recent.back());
        const auto direct=original->propose(situation,held,4,legal_sequence);
        const auto deployed=restored->propose(situation,held,4,legal_sequence);
        require(menu_signature(direct)==menu_signature(deployed),"deployment changed ranking, probability, value or support");
        ++checked;ranks+=deployed.candidates.size();
    }
    write(out/"model-verification.pending.json",{{"schema",schema},{"horizon",steps},{"prior_matches",4.},
        {"minimum_value_matches",2},{"reference_matches",original->match_count()},{"reference_samples",samples},
        {"inputs_sha256",checksum},{"checked_query_states",checked},{"checked_ranked_candidates",ranks},
        {"wrong_schema_rejected",wrong_schema_rejected}});
    std::cout<<"Final reference-only model read back at "<<checked<<" states, "<<ranks<<" ranked candidates\n";
}
void benchmark_deployment(const fs::path& out,const std::string& checksum) {
    using Clock=std::chrono::steady_clock;
    struct Query { seq::CommandSituation situation;Keys held; };
    std::ifstream bytes(out/"sequence-model.bin",std::ios::binary);
    const auto model=seq::CommandSequenceModel::Snapshot::read(bytes,schema);
    require(model->match_count()==190 && model->horizon()==4,"incorrect deployment model");
    const auto frozen=read_json(out/"frozen-plans.json");
    require(frozen.at("inputs_sha256")==checksum,"deployment test queries are not the frozen records");
    std::vector<Query> query;Json records=Json::array();unsigned compared=0;
    for(auto group:{"previous","threat"}) for(const auto& q:frozen.at("groups").at(group).at("queries")) {
        if (!q.at("selected").get<bool>()) continue;
        seq::CommandSituation state{q.at("coarse"),q.at("detail"),q.at("history_canonical").get<Keys>()};
        Keys hold(steps,state.recent.back());
        const auto top=model->propose(state,hold,4,legal_sequence);
        auto exhaustive=model->propose(state,hold,0,legal_sequence);
        // Independently order the complete legal vocabulary and reserve one slot
        // for the executable incumbent. Retain the original (unconditioned) mass.
        auto& all=exhaustive.candidates;
        std::sort(all.begin(),all.end(),[](const auto& a,const auto& b) {
            if (a.probability!=b.probability) return a.probability>b.probability;
            if (a.incumbent!=b.incumbent) return a.incumbent;
            return a.commands<b.commands;
        });
        std::set<Keys> retained{hold};
        for (const auto& c:all) {
            if (retained.size()>=4) break;
            retained.insert(c.commands);
        }
        long double covered=0.;std::size_t rank=0;
        for (const auto& c:all) if (retained.count(c.commands)) {
            const auto& limited=top.candidates.at(rank++);
            require(c.commands==limited.commands && c.probability==limited.probability && c.incumbent==limited.incumbent,
                    "bounded query differs from exhaustive rank or raw probability");
            covered+=c.probability;++compared;
        }
        const auto reference_coverage=static_cast<double>((std::min)(1.L,covered));
        require(rank==top.candidates.size() && top.covered_probability==reference_coverage,
                "reported top-four mass differs from the selected exhaustive subset");
        records.push_back({{"index",query.size()},{"group",group},{"sha256",q.at("sha256")},{"tick",q.at("tick")},
            {"known_legal_sequences",all.size()},{"full_vocabulary_mass",exhaustive.covered_probability},
            {"top4_mass",top.covered_probability},{"independently_summed_top4_mass",reference_coverage}});
        query.push_back({std::move(state),std::move(hold)});
    }
    require(query.size()==189 && compared==4*query.size(),"deployment timing coverage changed");
    // Full enumeration and one warm-up invocation per state are outside the timer.
    std::size_t consumed=0;
    for (const auto& q:query) consumed+=model->propose(q.situation,q.held,4,legal_sequence).candidates.size();
    constexpr std::size_t repeats=128;
    std::vector<std::int64_t> timings;
    timings.reserve(query.size()*repeats);
    for (std::size_t pass=0;pass<repeats;++pass) {
        for (std::size_t i=0;i<query.size();++i) {
            const auto& q=query[(i+37*pass)%query.size()];
            const auto start=Clock::now();
            auto menu=model->propose(q.situation,q.held,4,legal_sequence);
            const auto stop=Clock::now();
            timings.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count());
            consumed+=menu.candidates.size();
        }
    }
    require(consumed==(1+repeats)*compared,"query count or legal candidate count changed during timing");
    std::ofstream csv(out/"query-timing-ns.csv");
    csv<<"pass,query_index,elapsed_ns\n";
    for (std::size_t n=0;n<timings.size();++n) {
        const auto pass=n/query.size(), index=n%query.size();
        csv<<pass<<','<<(index+37*pass)%query.size()<<','<<timings[n]<<'\n';
    }
    csv.close();require(bool(csv),"query timing log write failed");
    std::sort(timings.begin(),timings.end());
    const auto percentile=[&](std::size_t n){return timings[(timings.size()*n+99)/100-1]/1000.;};
    Json result={{"timer","std::chrono::steady_clock"},{"schema",schema},{"inputs_sha256",checksum},{"repeats",repeats},
        {"samples",timings.size()},{"logical_processors",std::thread::hardware_concurrency()},{"pointer_bits",sizeof(void*)*8},
        {"query_states",query.size()},{"exhaustive_candidates_compared",compared},{"queries",std::move(records)},
        {"top4_propose_us",{{"p50",percentile(50)},{"p95",percentile(95)},{"p99",percentile(99)},{"max",timings.back()/1000.}}}};
#ifdef _MSC_FULL_VER
    result["msvc_full_version"]=_MSC_FULL_VER;
#endif
    write(out/"query-benchmark.pending.json",result);
    std::cout<<"Timed "<<timings.size()<<" snapshot top-four queries and matched "<<compared<<" exhaustive ranks\n";
}
} // namespace

int main(int argc,char** argv) try {
    if (argc!=4 && !(argc==5 && (std::string(argv[4])=="--export" || std::string(argv[4])=="--benchmark")))
        throw std::invalid_argument("usage: command-sequence-check INPUTS.json OUT_DIR INPUTS_SHA256 [--export|--benchmark]");
    const auto input=read_json(fs::u8path(argv[1]));const auto out=fs::u8path(argv[2]);const auto& games=input.at("games");
    if (argc==5) {
        if (std::string(argv[4])=="--export") export_inference(games,out,argv[3]); else benchmark_deployment(out,argv[3]);
        return 0;
    }
    seq::CommandSequenceModel model(steps,4.,2,schema);
    Json results={{"methods",{"hold","behavior","value"}},{"reference",Json::array()},{"heldout",Json::array()}};
    Json plans={{"format","fightlab-frozen-four-update-plans-v1"},{"inputs_sha256",argv[3]},{"source_files",input.at("files")}};
    auto& groups=plans["groups"];
    for(auto name:{"previous","threat"}) groups[name]["queries"]=Json::array();
    unsigned prior=0;
    for (std::size_t begin=0;begin<games.size();) {
        const auto moment=games[begin].at("when").get<std::string>().substr(0,16);
        std::size_t end=begin+1;
        while(end<games.size() && games[end].at("when").get<std::string>().substr(0,16)==moment)++end;
        for (std::size_t i=begin;i<end;++i) if (games[i].at("split")=="holdout") {
            const auto snapshot=model.freeze();results["heldout"].push_back(test(Match(games[i]),*snapshot,prior,groups));
        }
        for (std::size_t i=begin;i<end;++i) if (games[i].at("split")=="reference") {
            results["reference"].push_back(train(Match(games[i]),model));++prior;
        }
        if (end%25==0) std::cerr<<"verified chronology "<<end<<'/'<<games.size()<<'\n';
        begin=end;
    }
    require(prior==190 && results["heldout"].size()==97 && groups["previous"]["queries"].size()==93 &&
            groups["threat"]["queries"].size()==97,"frozen cohort incomplete");
    results["inputs_sha256"]=argv[3];
    write(out/"frozen-plans.json",plans);write(out/"evaluation.json",results);
    std::cout<<"190 references, 97 heldouts and both blind plan groups completed\n";
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
