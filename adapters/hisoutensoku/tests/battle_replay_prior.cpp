// Build portable population journals and evaluate the next public opponent phase on original FLSREP9.
#include "../native/adapter_replay_rows.hpp"
#include "../strategy/exchange_observation.hpp"
#include "opponent_replay_inputs.hpp"
#include "strategy/battle_reasoning.hpp"
#include "strategy/battle_store.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace fs=std::filesystem;
namespace s=fightlab::strategy;
namespace game=fightlab::hisoutensoku::exchange;
namespace rep=fightlab::adapter_replay;
using Json=nlohmann::json;
constexpr unsigned length=4;
namespace {
void require(bool ok,const char* message) { if (!ok) throw std::runtime_error(message); }
Json read(const fs::path& path) { std::ifstream in(path);if(!in) throw std::runtime_error("missing "+path.string());return Json::parse(in); }
void write(const fs::path& path,const Json& value) {
    std::ofstream out(path);out<<value.dump(2)<<'\n';out.close();require(bool(out),"could not write benchmark evidence");
}
game::PublicFighter decode(const float* p) {
    return {int(std::lround(p[0])),int(std::lround(p[3]*1000)),int(std::lround(p[4]*1000)),p[1]*1280.,p[2]*1000.,
            int(std::lround(p[5]*10000)),int(std::lround(p[6]*1000)),int(std::lround(p[7]))};
}
struct Capture {std::uint32_t round,tick; game::PublicFighter self,foe;};
struct Segment {std::size_t begin,end;std::optional<std::size_t> raw;};
struct Source {
    const Json& meta;
    replay_inputs::PairStream inputs;
    std::vector<Capture> rows;
    std::vector<Segment> segments;
    explicit Source(const Json& m):meta(m),inputs(fs::u8path(m.at("source").get<std::string>()),m.at("rep_payload"),
            m.at("rep_input_pairs"),m.at("seat")) {
        std::ifstream in(fs::u8path(m.at("seat_file").get<std::string>()),std::ios::binary);
        char magic[8];require(bool(in.read(magic,8))&&!std::memcmp(magic,rep::fighter_magic,8),"expected FLSREP9");
        std::vector<replay_inputs::Label> labels;
        const int foe=m.at("seat");
        while(in.peek()!=std::char_traits<char>::eof()) {
            const auto r=rep::read(in,true,true,false);
            Capture frame{r.round,r.tick,decode(r.base.data()+8),decode(r.base.data())};
            require(frame.self.character==m.at("characters").at(1-foe) && frame.foe.character==m.at("characters").at(foe)
                    && frame.foe.character==5,"source role/seat scope mismatch");
            rows.push_back(frame);
            unsigned held=0;
            for(unsigned bit=0;bit<10;++bit){
                require(r.base[16+bit]==0 || r.base[16+bit]==1,"malformed visible input receipt");
                held|=unsigned(r.base[16+bit])<<bit;
            }
            labels.push_back({held,replay_inputs::Controller::legal_masks().at(r.action),bool(r.valid)});
        }
        require(!in.bad() && rows.size()==m.at("rows") && m.at("terminal").get<bool>(),"source match incomplete");
        std::size_t prior_end=0;
        for(std::size_t a=0;a<rows.size();) {
            std::size_t end=a+1;
            while(end<rows.size() && rows[end].round==rows[end-1].round && rows[end].tick==rows[end-1].tick+1)++end;
            const auto found=inputs.align(labels,a,end);
            const bool usable=found.raw_start && *found.raw_start>=prior_end;
            const auto& old=m.at("segments").at(segments.size());
            require(old.at("round")==rows[a].round && old.at("first_tick")==rows[a].tick && old.at("rows")==end-a &&
                    old.at("matched_occurrences_capped_at_two")==found.occurrences && old.at("unique_and_ordered")==usable,
                    "original physical alignment differs");
            if(usable){require(*found.raw_start==old.at("raw_pair_at_first_held"),"original source update differs"); prior_end=*found.raw_start+end-a;}
            segments.push_back({a,end,usable?found.raw_start:std::nullopt});a=end;
        }
        require(segments.size()==m.at("segments").size(),"missing source segments");
    }
    s::BattleFrame frame(std::size_t row,std::size_t raw) const {
        const auto& a=rows[row];
        return game::battle_frame(a.tick,a.round,a.self,a.foe,inputs.defender.at(raw),game::legal_physical(inputs.defender.at(raw)));
    }
};
bool known(const Capture& r) {return (r.self.facing==1||r.self.facing==-1) && (r.foe.facing==1||r.foe.facing==-1);}
bool mirror(const Json& m) { return m.at("characters")==Json::array({5,5}); }
std::string scope(const Json& m) {return mirror(m)?"youmu-mirror":"other-responders";}
std::string player_id(const Json& m) {return "human:"+m.at("player").get<std::string>();}

struct Coverage {
    std::size_t raw_windows{},unaligned{},invalid_current{},invalid_execution{},missing_public{},tail_updates{},segments{},steps{};
    Json json() const {return {{"full_grid_windows",raw_windows},{"unaligned",unaligned},{"invalid_current",invalid_current},
        {"invalid_four_inputs",invalid_execution},{"missing_public",missing_public},{"unscored_tail_updates",tail_updates},
        {"segments",segments},{"accepted",steps}};}
};
struct Window {
    s::BattleExperience record;
    std::size_t row, raw;
    bool onset_query{};
    std::array<s::MoveId,4> absolute{};
    std::vector<s::MoveId> recent_own;
    s::MoveId endpoint_phase{};
};
template<class Visitor> Coverage visit(const Source& m, Visitor audit) {
    Coverage c;
    for(const auto& segment:m.segments) {
        ++c.segments;bool reset=true;
        const auto advances=segment.end-segment.begin-1;
        c.tail_updates+=advances%length;
        for(std::size_t i=segment.begin;i+length<segment.end;i+=length) {
            ++c.raw_windows;
            if(!segment.raw){++c.unaligned;reset=true;continue;}
            const auto raw=*segment.raw+i-segment.begin;
            bool public_ok=true;for(unsigned t=0;t<=length;++t)public_ok&=known(m.rows[i+t]);
            if(!public_ok){++c.missing_public;reset=true;continue;}
            if(!game::legal_physical(m.inputs.defender[raw])){++c.invalid_current;reset=true;continue;}
            Window w{};w.row=i;w.raw=raw;w.onset_query=(i-segment.begin)%64==0;
            for(unsigned t=0;t<length;++t)w.absolute[t]=m.inputs.defender[raw+t+1];
            if(!std::all_of(w.absolute.begin(),w.absolute.end(),game::legal_physical)){++c.invalid_execution;reset=true;continue;}
            const auto history_start=(std::max)(*segment.raw,raw>=7?raw-7:std::size_t(0));
            for(std::size_t j=history_start;j<=raw;++j){
                const auto key=m.inputs.defender[j];
                if(game::legal_physical(key))w.recent_own.push_back(key);else w.recent_own.clear();
            }
            auto last=m.frame(i,raw);std::optional<s::BattleFrame> previous;
            if(i>segment.begin && known(m.rows[i-1]))previous=m.frame(i-1,raw-1);
            const auto before=s::perceive_battle(last,previous?&*previous:nullptr);
            s::BattleReplyWindow reply(last);s::BattlePercept after{};
            for(unsigned t=1;t<=length;++t){
                auto current=m.frame(i+t,raw+t);reply.add(current);
                if(t==length)after=s::perceive_battle(current,&last);
                last=current;
            }
            w.endpoint_phase=last.foe.phase;
            w.record={m.rows[i].round,m.rows[i].tick,before,after,game::command_family(w.absolute,m.rows[i].self.facing),
                      reply.reply(),s::battle_exchange(before,after),false,reset};
            w.record.onset=reply.onset();
            w.record.applied_inputs.assign(w.absolute.begin(),w.absolute.end());
            w.record.origin=s::BattleEvidenceOrigin::replay;
            require(w.record.onset.observed,"complete original window lost its onset observation");
            audit(w);++c.steps;reset=false;
        }
    }
    return c;
}
Json metadata(const Json& g) {
    Json j;for(auto k:{"sha256","player","when","source","seat_file","seat_sha256","characters","seat","rows","rep_payload","rep_input_pairs","split"})
        j[k]=g.at(k);
    j["scope"]=scope(g);j["opponent_id"]=player_id(g);return j;
}
void audit_line(std::ostream& out,std::size_t index,const Source& src,const Window& w) {
    const auto& a=src.rows[w.row];const auto& e=src.rows[w.row+length];const auto& r=w.record;
    out<<index<<'\t'<<r.round<<'\t'<<r.tick<<'\t'<<w.row<<'\t'<<w.raw<<'\t'<<r.before.coarse<<'\t'<<r.before.detail
       <<'\t'<<r.after.coarse<<'\t'<<r.after.detail<<'\t'<<a.self.facing<<'\t';
    for(std::size_t i=0;i<w.recent_own.size();++i){if(i)out<<',';out<<w.recent_own[i];}
    for(auto k:w.absolute)out<<'\t'<<k;
    for(auto k:w.absolute)out<<'\t'<<game::canonical_input(k,a.self.facing);
    out<<'\t'<<r.command<<'\t'<<r.reply<<'\t'<<w.endpoint_phase<<'\t'<<r.sequence_start<<'\t'<<r.terminal
       <<'\t'<<a.self.action<<'\t'<<a.self.action_frame<<'\t'<<a.foe.action<<'\t'<<a.foe.action_frame<<'\t'<<e.self.action<<'\t'<<e.foe.action
       <<'\t'<<a.self.hp<<'\t'<<e.self.hp<<'\t'<<a.foe.hp<<'\t'<<e.foe.hp<<'\t'<<a.self.spirit<<'\t'<<e.self.spirit
       <<'\t'<<a.foe.spirit<<'\t'<<e.foe.spirit<<'\t'<<r.utility
       <<'\t'<<a.self.x<<'\t'<<a.self.y<<'\t'<<a.foe.x<<'\t'<<a.foe.y
       <<'\t'<<e.self.x<<'\t'<<e.self.y<<'\t'<<e.foe.x<<'\t'<<e.foe.y
       <<'\t'<<e.self.action_frame<<'\t'<<e.foe.action_frame<<'\t'<<a.foe.facing<<'\t'<<e.self.facing<<'\t'<<e.foe.facing
       <<'\t'<<r.onset.observed<<'\t';
    if(r.onset.action)out<<*r.onset.action;
    out<<'\t'<<r.onset.offset<<'\n';
}
void export_journal(const Json& games,const fs::path& out,const std::string& input_sha,const fs::path& audit_path,bool mirror_only) {
    s::BattleJournal exact(out/"memory/youmu-mirror",game::schema),other(out/"memory/other-responders",game::schema);
    std::ofstream audit(audit_path);
    audit<<"source_index\tround\ttick\tseat_row\traw_held\tbefore_coarse\tbefore_detail\tafter_coarse\tafter_detail\tfacing"
          "\town_history\town1\town2\town3\town4\tcanonical1\tcanonical2\tcanonical3\tcanonical4\tfamily\treply\tfinal_foe_phase\tsequence_start\tterminal\tself_action\tself_action_frame"
          "\tfoe_action\tfoe_action_frame\tend_self_action\tend_foe_action\tself_hp\tend_self_hp\tfoe_hp\tend_foe_hp"
          "\tself_spirit\tend_self_spirit\tfoe_spirit\tend_foe_spirit\tutility"
          "\tself_x\tself_y\tfoe_x\tfoe_y\tend_self_x\tend_self_y\tend_foe_x\tend_foe_y"
          "\tend_self_action_frame\tend_foe_action_frame\tfoe_facing\tend_self_facing\tend_foe_facing"
          "\tonset_observed\tonset_action\tonset_offset\n";
    audit<<std::setprecision(17);
    Json index={{"format","fightlab-human-battle-reference-v3"},{"schema",game::schema},{"source_manifest_sha256",input_sha},
                {"sources",Json::array()}};
    std::size_t count=0,mirrors=0;
    for(const auto& g:games) if(g.at("split")=="reference" && (!mirror_only || mirror(g))) {
        const Source source(g);s::BattleMatch match{g.at("sha256").get<std::string>(),player_id(g),{}};
        const auto ordinal=index["sources"].size();std::map<s::MoveId,std::size_t> replies,commands;
        auto coverage=visit(source,[&](const Window& w){
            match.rows.push_back(w.record);++replies[w.record.reply];++commands[w.record.command];audit_line(audit,ordinal,source,w);
        });
        require(!match.rows.empty(),"complete reference supplied no factual windows");
        (mirror(g)?exact:other).commit(match);
        auto info=metadata(g);info["source_index"]=ordinal;info["coverage"]=coverage.json();info["reply_counts"]=replies;
        info["command_counts"]=commands;index["sources"].push_back(std::move(info));
        count+=match.rows.size();mirrors+=mirror(g);
        if((ordinal+1)%25==0)std::cerr<<"journals "<<ordinal+1<<"/190\n";
    }
    require(index["sources"].size()==(mirror_only?13u:190u) && mirrors==13,"reference cohort changed");
    audit.close();require(bool(audit),"source ledger write failed");
    index["reference_matches"]=index["sources"].size();index["mirror_matches"]=mirrors;index["reference_windows"]=count;
    write(out/"source-index.json",index);
    std::cout<<"Exported "<<count<<" factual windows from "<<index["reference_matches"]<<" games\n";
}

struct Score {
    std::uint64_t count{},hold{},top{},top3{},marginal{},no_named{},no_prior{},no_actual_evidence{};
    long double loss{},unknown_mass{},sources{};
    std::array<std::uint64_t,3> levels{};
    std::array<std::uint64_t,12> classes{},correct{};
    void add(const s::BattleForecast& f,s::MoveId before,s::MoveId actual) {
        auto ranked=f.moves;auto m=f.marginal;
        const auto order=[](const auto& a,const auto& b){return a.probability==b.probability?a.move<b.move:a.probability>b.probability;};
        std::sort(ranked.begin(),ranked.end(),order);std::sort(m.begin(),m.end(),order);
        require(!ranked.empty() && ranked.size()==game::legal_replies().size() && !m.empty(),"incomplete visible phase distribution");
        const auto found=std::find_if(ranked.begin(),ranked.end(),[&](const auto& item){return item.move==actual;});
        require(found!=ranked.end() && found->probability>=0 && std::isfinite(found->probability),"invalid observed class probability");
        ++count;hold+=before==actual;top+=ranked.front().move==actual;top3+=std::distance(ranked.begin(),found)<3;
        marginal+=m.front().move==actual;loss-=std::log((std::max)(1e-15,found->probability));
        ++classes.at(actual);correct.at(actual)+=ranked.front().move==actual;levels.at(f.context_level)++;
        no_named+=f.named_matches==0;no_prior+=f.prior_matches+f.named_matches==0;unknown_mass+=f.unknown_mass;
        sources+=f.sources.size();
        auto support=std::find_if(f.support.begin(),f.support.end(),[&](const auto& a){return a.reply==actual;});
        no_actual_evidence+=support==f.support.end() || (support->named_matches+support->prior_matches==0);
    }
    Json json() const {return {{"n",count},{"persist_hits",hold},{"model_hits",top},{"model_top3",top3},{"marginal_hits",marginal},
        {"nll_sum",double(loss)},{"context_levels_0_1_2",levels},{"no_named_matches",no_named},{"no_recalled_source",no_prior},
        {"actual_class_no_independent_support",no_actual_evidence},{"unknown_mass_sum",double(unknown_mass)},
        {"source_count_sum",double(sources)},{"class_counts",classes},{"class_hits",correct}};}
};

Json move_id(std::optional<s::MoveId> id) {
    return id ? Json(*id) : Json(nullptr);
}

Json guess_json(const s::BattleMoveGuess& m) {
    return {{"action",move_id(m.action)},{"probability",m.probability},{"mean_offset",m.mean_offset},
            {"matches",m.matches},{"named_matches",m.named_matches},{"corrections",m.corrections}};
}

void score_onset(std::ostream& out,const s::BattleReasoner::Snapshot& snap,s::BattleQuery q,
                 const Source& source,const Window& w,const Json& game_info) {
    const auto held=w.recent_own.back();
    const auto command=game::command_family({held,held,held,held},source.rows[w.row].self.facing);
    q.own={command};q.incumbent=command;
    const auto calculated=snap.think(q,{1,12,12,1,0});
    const auto fit=std::find_if(calculated.onsets.begin(),calculated.onsets.end(),[&](const auto& f){return f.command==command;});
    std::vector<s::BattleMoveGuess> options;double unknown=1.;
    if(fit!=calculated.onsets.end()){options=fit->moves;unknown=fit->unknown_mass;}
    require(std::isfinite(unknown) && unknown>=-1e-10 && unknown<=1.+1e-10,"invalid onset unknown probability");
    std::sort(options.begin(),options.end(),[](const auto& a,const auto& b){
        return a.probability==b.probability ? a.action<b.action : a.probability>b.probability;
    });
    // Open the subsequent four original updates only after returning the prediction.
    const auto& actual=w.record.onset;Json top=Json::array(),concrete=Json::array(),actual_support=nullptr;
    double mass=unknown;std::set<std::optional<s::MoveId>> distinct;
    for(const auto& guess:options){
        require(std::isfinite(guess.probability) && guess.probability>=0. && guess.probability<=1.+1e-10
                && std::isfinite(guess.mean_offset) && distinct.insert(guess.action).second,"invalid concrete onset candidate");
        mass+=guess.probability;
        if(!guess.matches || !guess.probability)continue;
        if(guess.action)require(guess.mean_offset>=1.-1e-8 && guess.mean_offset<=4.+1e-8,"invalid concrete onset offset");
        if(guess.action==actual.action)actual_support=guess_json(guess);
        if(top.size()<3)top.push_back(guess_json(guess));
        if(guess.action && concrete.size()<3)concrete.push_back(guess_json(guess));
    }
    require(std::abs(mass-1.)<1e-7,"conditional onset forecast did not account for its total mass");
    Json row={{"source",game_info.at("sha256")},{"round",w.record.round},{"tick",w.record.tick},{"seat_row",w.row},
              {"raw_held",w.raw},{"own_held",held},{"held_family",command},{"actual_family",w.record.command},
              {"actual_action",move_id(actual.action)},{"actual_offset",actual.offset},{"unknown_mass",unknown},
              {"top",std::move(top)},{"concrete",std::move(concrete)},{"actual_support",std::move(actual_support)}};
    out<<row.dump()<<'\n';
}

void evaluate(const Json& games,const fs::path& out,const std::string& manifest_sha) {
    s::BattleReasoner reasoner;unsigned prior=0;
    std::ofstream onset_log(out/"onset-predictions.jsonl",std::ios::binary);
    require(bool(onset_log),"cannot write held-out concrete onset receipts");
    Json result={{"schema",game::schema},{"source_manifest_sha256",manifest_sha},{"heldout",Json::array()}};
    for(std::size_t begin=0;begin<games.size();) {
        const auto minute=games[begin].at("when").get<std::string>().substr(0,16);std::size_t end=begin+1;
        while(end<games.size() && games[end].at("when").get<std::string>().substr(0,16)==minute)++end;
        for(std::size_t i=begin;i<end;++i)if(games[i].at("split")=="holdout") {
            const Source source(games[i]);auto snap=reasoner.freeze();require(snap->match_count()==prior,"future match entered snapshot");
            Score all,changed;std::vector<s::MoveId> past;
            auto coverage=visit(source,[&](const Window& w){
                if(w.record.sequence_start)past.clear();
                s::BattleQuery q{};q.percept=w.record.before;q.opponent_id=player_id(games[i]);q.enemy=game::legal_replies();
                q.recent_replies=past; // Both command and reply in this new window are still sealed.
                const auto forecast=snap->predict(q);
                all.add(forecast,q.percept.foe_phase,w.record.reply);
                if(q.percept.foe_phase!=w.record.reply)changed.add(forecast,q.percept.foe_phase,w.record.reply);
                if(w.onset_query)score_onset(onset_log,*snap,q,source,w,games[i]);
                if(past.size()==8)past.erase(past.begin());past.push_back(w.record.reply);
            });
            auto j=metadata(games[i]);j["prior_reference_matches"]=prior;j["coverage"]=coverage.json();j["all"]=all.json();
            j["changed"]=changed.json();result["heldout"].push_back(std::move(j));
        }
        for(std::size_t i=begin;i<end;++i)if(games[i].at("split")=="reference") {
            const Source source(games[i]);std::vector<s::BattleExperience> rows;
            visit(source,[&](const Window& w){rows.push_back(w.record);});
            require(reasoner.observe_match(games[i].at("sha256"),player_id(games[i]),true,rows),"duplicate reference");
            ++prior;
        }
        if(end%20==0)std::cerr<<"scored chronology "<<end<<'/'<<games.size()<<'\n';
        begin=end;
    }
    require(prior==190 && result["heldout"].size()==97,"chronology incomplete");
    onset_log.close();require(bool(onset_log),"incomplete held-out concrete onset receipts");
    write(out/"heldout.json",result);
}
void reload(const Json& games,const fs::path& out) {
    s::BattleReasoner loaded;
    s::BattleJournal exact(out/"memory/youmu-mirror",game::schema),other(out/"memory/other-responders",game::schema);
    const auto first=std::find_if(games.begin(),games.end(),[](const Json& g){return g.at("split")=="holdout" && mirror(g);});
    require(first!=games.end(),"missing heldout mirror");
    const Source source(*first);std::optional<Window> sample;
    visit(source,[&](const Window& w){if(!sample)sample=w;});
    s::BattleQuery query{};query.percept=sample->record.before;query.opponent_id="stock:lunatic:unseen";
    query.own={game::no_key,game::forward_key,game::back_key,game::crouch_key,game::jump_key,game::button_a,game::button_b,game::button_c,game::button_d};
    query.incumbent=game::no_key;query.enemy=game::legal_replies();Json result={{"schema",game::schema},{"demonstration_source",first->at("sha256")},
        {"round",sample->record.round},{"tick",sample->record.tick},{"opponent_id",query.opponent_id}};
    const auto inspect=[&] {
        const auto snap=loaded.freeze();auto f=snap->predict(query);
        require(f.named_matches==0 && f.prior_matches>0 && !f.sources.empty(),"human sources were attributed to COM or no memory was recalled");
        Json support=Json::array();
        for(const auto& src:f.sources) {
            require(!src.same_opponent && src.opponent_id.rfind("human:",0)==0,"unexpected COM-personal support");
            support.push_back({{"match_id",src.match_id},{"opponent_id",src.opponent_id},{"samples",src.samples},{"context_level",src.context_level}});
        }
        const auto reasoning=snap->think(query,{2,512,4,1,12});
        Json predictions=Json::array(), branches=Json::array();
        for(const auto& m:f.moves)predictions.push_back({{"phase",m.move},{"label",game::phase_name(m.move)},
            {"visible_intent",game::visible_intent(m.move)},{"probability",m.probability}});
        for(const auto& b:reasoning.branches)branches.push_back({{"ply",b.ply},{"command",game::command_name(b.command)},
            {"reply",game::phase_name(b.reply)},{"origin_coarse",b.coarse},{"origin_detail",b.detail},{"next_coarse",b.next_coarse},
            {"next_detail",b.next_detail},{"independent_matches",b.matches},{"named_matches",b.named_matches},{"utility",b.utility},
            {"source_match",b.source_match},{"source_opponent",b.source_opponent}});
        return Json{{"loaded_matches",snap->match_count()},{"named_com_matches",f.named_matches},{"population_matches",f.prior_matches},
                    {"representative_sources",support},{"unknown_mass",f.unknown_mass},{"prediction",predictions},
                    {"branch_probe",{{"depth",reasoning.depth},{"joint_evaluations",reasoning.joint_evaluations},
                        {"observed_branches",reasoning.observed_branches},{"unknown_joints",reasoning.unknown_joints},
                        {"default_command",query.incumbent},{"chosen_family",reasoning.choice},{"factual_witnesses",branches}}}};
    };
    exact.restore(loaded);result["mirror_only"]=inspect();other.restore(loaded);result["expanded_population"]=inspect();
    require(result["mirror_only"]["loaded_matches"]==13 && result["expanded_population"]["loaded_matches"]==190,"journal restore count mismatch");
    write(out/(sizeof(void*)==4?"journal-restore-x86.json":"journal-restore-x64.json"),result);
    if(sizeof(void*)==8)write(out/"journal-restore.json",result);
}
} // namespace
int main(int argc,char** argv) try {
    if(argc<5)throw std::invalid_argument("battle-replay-prior export|export-mirror|score|restore INPUTS.json OUTPUT_DIR INPUTS_SHA [TEMP_AUDIT.tsv]");
    const std::string mode=argv[1];const auto manifest=read(fs::u8path(argv[2]));const auto out=fs::u8path(argv[3]);
    const auto& games=manifest.at("games");
    if((mode=="export" || mode=="export-mirror") && argc==6)export_journal(games,out,argv[4],fs::u8path(argv[5]),mode=="export-mirror");
    else if(mode=="score" && argc==5)evaluate(games,out,argv[4]);
    else if(mode=="restore" && argc==5)reload(games,out);
    else throw std::invalid_argument("unsupported mode or arguments");
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
