#include "../strategy/input_delay.hpp"
#include "battle_live_game.hpp"
#include "battle_live_trace.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>

namespace fs=std::filesystem;
namespace live=fightlab::hisoutensoku::live;
namespace packaged=fightlab::packaged;
using Json=nlohmann::json;
using Clock=std::chrono::steady_clock;
using fightlab::Frame;
namespace s=fightlab::strategy;
namespace x=fightlab::hisoutensoku::exchange;

struct Options {
    fs::path host,data,cache,policy,family,out,prior,journal,sequences;
    std::wstring candidate_arm;bool require_heads=false;
    std::wstring mode=L"think";
    int opponent_role=5;
    std::string opponent;
    std::string capture_series;
    unsigned paced_frames=0;
    std::vector<std::uint32_t> seeds;
    bool persist=true,save_trajectories=false;
    bool public_feedback=false;
    bool onset_backoff=false;
    bool round3=false,execution_aware=true;
    bool adapt=true,opponent_forecast=true,world=true,world_gate=false;unsigned depth=2;
};

Options options(int argc,wchar_t **argv) {
    Options o;
    for(int i=1;i<argc;++i) {
        const std::wstring a=argv[i];
        if(a==L"--round3"){o.round3=true;continue;}
        if(a==L"--no-execution-aware-search"){o.execution_aware=false;continue;}
        if(a==L"--no-commit"){o.persist=false;continue;}
        if(a==L"--require-calibrated-heads"){o.require_heads=true;continue;}
        if(a==L"--save-trajectories"){o.save_trajectories=true;continue;}
        if(a==L"--public-contact-feedback"){o.public_feedback=true;continue;}
        if(a==L"--no-adaptation"){o.adapt=false;continue;}
        if(a==L"--no-opponent-model"){o.opponent_forecast=false;continue;}
        if(a==L"--empirical-onset-backoff"){o.onset_backoff=true;continue;}
        if(a==L"--no-world-model"){o.world=false;continue;}
        if(a==L"--world-confidence-gate"){o.world_gate=true;continue;}
        if(++i>=argc)throw std::invalid_argument("Missing argument value");
        const std::wstring v=argv[i];
        if(a==L"--host")o.host=v;
        else if(a==L"--data")o.data=v;
        else if(a==L"--cache")o.cache=v;
        else if(a==L"--policy")o.policy=v;
        else if(a==L"--family")o.family=v;
        else if(a==L"--candidate-arm")o.candidate_arm=v;
        else if(a==L"--out")o.out=v;
        else if(a==L"--prior")o.prior=v;
        else if(a==L"--memory")o.journal=v;
        else if(a==L"--sequences")o.sequences=v;
        else if(a==L"--mode")o.mode=v;
        else if(a==L"--opponent-role")o.opponent_role=std::stoi(v);
        else if(a==L"--paced-frames")o.paced_frames=std::stoul(v);
        else if(a==L"--search-depth"){
            if(v!=L"1" && v!=L"2")throw std::invalid_argument("expected --search-depth 1 or 2");
            o.depth=static_cast<unsigned>(std::stoul(v));
        }
        else if(a==L"--seeds"){
            std::wistringstream in(v);std::wstring s;
            while(std::getline(in,s,L',')){
                const auto n=std::stoull(s);
                if(!n || n>UINT32_MAX)throw std::invalid_argument("Seed must fit a nonzero uint32");
                if(std::find(o.seeds.begin(),o.seeds.end(),std::uint32_t(n))!=o.seeds.end())
                    throw std::invalid_argument("Duplicate seed in one capture series");
                o.seeds.push_back(std::uint32_t(n));
            }
        } else throw std::invalid_argument("Unknown argument");
    }
    if(!o.family.empty()){
        if(!o.policy.empty() || !fs::is_regular_file(o.family/"manifest.json"))throw std::invalid_argument("Choose one complete candidate family");
        if(o.candidate_arm==L"candidate_policy_only"){o.mode=L"hold-policy";o.adapt=false;}
        else if(o.candidate_arm==L"same_candidate_search"){o.mode=L"think";o.adapt=false;}
        else if(o.candidate_arm==L"same_candidate_search_with_adaptation"){o.mode=L"think";o.adapt=true;}
        else throw std::invalid_argument("Specify a registered --candidate-arm for the same isolated family");
        o.persist=false;
    }else if(!o.candidate_arm.empty() || o.require_heads)throw std::invalid_argument("Candidate arm or cognition gate requires --family");
    if(o.seeds.empty() || o.out.empty() || !fs::is_regular_file(o.host) || (o.family.empty() && !fs::is_regular_file(o.policy)) ||
       o.opponent_role<0 || o.opponent_role>19)
        throw std::invalid_argument("Expected --host --data --cache --policy --out --seeds");
    if(o.mode!=L"think" && o.mode!=L"hold-policy" && o.mode!=L"player")throw std::invalid_argument("Unknown driver mode");
    o.opponent="stock:1.10a:lunatic:"+std::to_string(o.opponent_role);
    return o;
}

void json_file(const fs::path &path,const Json &data) {
    std::ofstream out(path);out.exceptions(std::ios::failbit|std::ios::badbit);out<<data.dump(2);
}
std::string hash(const fs::path &p) {return fightlab::sha256_file(p);}

// A folder basename is often just "game" in multiple independent benchmark arms.
// Keep a durable recording namespace across retries and moves of this output.
std::string capture_series(const fs::path& directory) {
    const auto file=directory/"capture-series.txt";
    if(!fs::exists(file)){
        std::random_device entropy;
        std::ostringstream value;
        value<<std::hex<<std::setfill('0');
        for(int i=0;i<4;++i)value<<std::setw(8)<<static_cast<std::uint32_t>(entropy());
        const auto temp=directory/(value.str()+".pending");
        {std::ofstream out(temp);out.exceptions(std::ios::badbit|std::ios::failbit);out<<value.str()<<'\n';out.close();}
        std::error_code error;
        fs::rename(temp,file,error);
        if(error){
            fs::remove(temp);
            if(!fs::exists(file))throw fs::filesystem_error("Could not register capture series",file,error);
        }
    }
    std::ifstream in(file);std::string id,extra;
    if(!(in>>id) || id.size()!=32 || id.find_first_not_of("0123456789abcdef")!=std::string::npos || in>>extra)
        throw std::invalid_argument("Invalid capture source namespace");
    return id;
}

std::string source_id(const Options& opt,std::uint32_t seed){
    return "game:"+opt.capture_series+":"+std::to_string(seed)+":"+opt.opponent;
}

Json trajectory_receipt(const s::BattleSinkResult& result) {
    return {{"complete",result.complete},{"published",result.published},{"reused",result.reused},
            {"overflowed",result.overflowed},{"path",result.path.u8string()},{"observations",result.observations},
            {"transitions",result.transitions},{"duplicates",result.duplicates},{"dropped",result.dropped}};
}

Json play_player(packaged::Match &game,const fs::path &folder,live::PlayerPolicy &player,const Options& opt,
                 const std::string& match_id) {
    live::FrameFile frames(folder/"frames.bin");
    std::unique_ptr<s::BattleTrajectoryFileSink> sink;
    if(opt.save_trajectories){
        sink=std::make_unique<s::BattleTrajectoryFileSink>(folder/"trajectories");
        sink->begin_match(match_id,{std::nullopt,opt.opponent});
    }
    auto capture=[&](const Frame& frame){
        if(sink)for(auto seat:{s::BattleSeat::first,s::BattleSeat::second})
            sink->observe(seat,fightlab::hisoutensoku::packaged_observation(frame,seat,match_id,"FLGAME4"));
    };
    std::uint64_t samples=0;
    s::DigitalInputDelay buttons(fightlab::hisoutensoku::ai_input_delay);
    while(!game.frame().terminal){
        const auto &f=game.frame();
        const auto mask=player.action(f);
        const auto submitted=static_cast<std::uint16_t>(buttons.sample(f.round,f.update,mask));
        frames.write(f,mask,submitted);
        game.step(submitted,0,[]{});
        capture(f);
        ++samples;
    }
    const auto& final=game.frame();
    frames.write(final,UINT16_MAX,UINT16_MAX);
    capture(final);
    Json result={{"physical_submissions",samples},{"updates_including_hidden_round_transitions",final.update},
            {"score",final.score},{"damage_received",final.hp_lost},{"terminal",final.terminal},{"match_id",match_id}};
    if(sink)result["trajectories"]=trajectory_receipt(sink->end_match(true));
    return result;
}

Json play_loop(const Options &opt,const packaged::Config &cfg,const fs::path& folder,std::uint32_t seed,
               live::PlayerPolicy &player,s::BattleReasoner &reasoner,s::BattleJournal *learned,
               const s::CommandSequenceModel::Snapshot *sequences) {
    live::InteractiveGame game(cfg,opt.opponent_role,seed);
    live::GamePort port(game,sequences,opt.mode==L"hold-policy",opt.mode==L"think"?&player:nullptr,opt.public_feedback,opt.round3);
    live::FrameFile raw(folder/"frames.bin");
    std::ofstream events(folder/"decisions.jsonl");events.exceptions(std::ios::badbit|std::ios::failbit);
    std::ofstream structured;
    std::array<s::BattleTemporalHistory,2> structured_histories;
    const auto structured_path=folder/"structured-observations-v2.jsonl";
    const auto structured_partial=folder/"structured-observations-v2.partial";
    if(opt.round3 && opt.save_trajectories){
        structured.exceptions(std::ios::badbit|std::ios::failbit);
        structured.open(structured_partial,std::ios::binary);
    }
    s::BattleLoopConfig config;
    config.input_delay=fightlab::hisoutensoku::ai_input_delay;
    config.learn_completed_matches=opt.persist;
    if(opt.candidate_arm==L"candidate_policy_only")config.strategic_play=false;
    config.training_decoder=live::training_family;
    if(opt.save_trajectories)config.trajectory_sink=std::make_shared<s::BattleTrajectoryFileSink>(folder/"trajectories");
    config.interrupt_on_surprise=false; // Empirical reference and evaluation windows are four real updates.
    config.foreground={opt.depth,512,2,1,10};config.background={opt.depth==1?1u:3u,1024,2,1,12};
    config.future_positions=opt.depth==1?0:1;
    config.innovation_window=opt.adapt?24:0;config.sampling_seed=seed;
    config.opponent_forecasting=opt.opponent_forecast;config.world_rollouts=opt.world;
    config.empirical_onset_backoff=opt.onset_backoff || opt.round3;
    config.world_confidence_gate=opt.world_gate || opt.round3;
    config.execution_aware_search=opt.round3 && opt.execution_aware;
    config.allow_model_fallback=opt.round3;
    s::BattleLoop loop(reasoner,config,learned);
    const auto match_id=source_id(opt,seed);
    loop.begin_match(match_id,opt.opponent);
    const auto frozen=loop.match_snapshot();
    std::uint64_t decisions=0,forecasts_resolved=0,switched=0,committed_windows=0,calibrations=0,acks=0,unconfirmed=0,
                  changed_by_reflection=0,controlled=0,raw_actions=0,evaluated=0,supported=0,unknown=0,
                  measured_errors=0,pondered=0,deep=0,game_updates=0,elapsed_jumps=0;
    double loss=0,absolute_error=0,loop_us=0,actor_us=0,receipt_us=0;
    std::uint64_t previous_update=0,first_update=0;
    std::vector<double> decision_us;
    double peak_submission_us=0.;
    unsigned above_frame=0;
    Json last;
    for(;;) {
        const Frame f=game.observe(); // The engine thread already read the true two-seat input and observations.
        loop.withdraw_idle();
        if(!f.index)first_update=f.update;
        if(f.index && (f.update!=previous_update+1))++elapsed_jumps;
        previous_update=f.update;
        const auto t0=Clock::now();
        const auto player_input=f.terminal?UINT16_MAX:player.action(f);
        const auto t1=Clock::now();actor_us+=std::chrono::duration<double,std::micro>(t1-t0).count();
        const auto view=port.observe(f,match_id,std::uint16_t(player_input),f.index<opt.paced_frames);
        const auto view_ready=Clock::now();
        const auto callback=loop.step(view,port);
        const auto t2=Clock::now();loop_us+=std::chrono::duration<double,std::micro>(t2-t1).count();
        const auto active_us=std::chrono::duration<double,std::micro>(t2-t0).count();
        if(!f.terminal) {peak_submission_us=std::max(peak_submission_us,active_us);above_frame+=active_us>16666.667;}
        if(callback.decision)decision_us.push_back(active_us);
        if(f.terminal!=callback.finished || f.terminal==bool(port.submitted))throw std::logic_error("Missing or unexpected original-game submission");
        if(callback.execution && (!port.submitted || *port.submitted!=callback.execution->input))
            throw std::logic_error("Framework execution differs from the actual submitted input");
        raw.write(f,std::uint16_t(player_input),std::uint16_t(port.submitted.value_or(UINT16_MAX)));
        if(structured.is_open()){
            const auto second=port.other_training_view(view);
            if(!second)throw std::runtime_error("Missing independently acquired second view for structured capture");
            s::write_battle_structured_observation(structured,structured_histories[0].observe(view),4);
            s::write_battle_structured_observation(structured,structured_histories[1].observe(*second),4);
        }
        Json line={{"tick",f.update},{"round",f.round},{"index",f.index}};
        if(!callback.capture_error.empty())line["capture_error"]=callback.capture_error;
        if(!callback.fallback_reason.empty())line["fallback_reason"]=callback.fallback_reason;
        if(opt.round3 && !f.terminal){
            line["stage_us"]={{"actor",std::chrono::duration<double,std::micro>(t1-t0).count()},
                {"encode_both_seats",std::chrono::duration<double,std::micro>(view_ready-t1).count()},
                {"host_update_and_delivery",game.current_native_us},
                {"port_and_loop",std::chrono::duration<double,std::micro>(t2-t1).count()}};
            if(callback.decision){
                line["stage_us"]["model_heads"]=callback.decision->model_time.count()/1000.;
                line["stage_us"]["search"]=callback.decision->search_time.count()/1000.;
            }
            if(callback.execution){
                const auto& e=*callback.execution;
                line["stage_us"]["observe_to_apply"]=e.observation_to_submit.count()/1000.;
                line["stage_us"]["transport"]=e.transport_elapsed.count()/1000.;
                line["stage_us"]["deadline_missed"]=e.submission_deadline_missed;
            }
        }
        if(opt.paced_frames)line["timing_us"]={game.current_native_us,game.current_interval_us,game.current_pacing_wait_us,active_us};
        if(const auto &e=callback.execution){
            line["execution"]={e->decision_id,e->offset,e->input};
            line["requested_input"]=e->requested_input;
        }
        if(const auto &a=callback.ack){
            line["ack"]={a->decision_id,a->offset,a->expected,a->actual,a->known,a->matched};
            if(a->known && (!a->matched || a->actual!=f.applied[0]))throw std::runtime_error("Observed P1 acknowledgment mismatch");
            acks+=a->known;unconfirmed+=!a->known;
        }
        if(const auto &r=callback.reflection){
            line["reflection"]=live::reflect_trace(*r);committed_windows+=r->experience_recorded;
            calibrations+=r->calibration_updated;forecasts_resolved+=r->forecast_resolved;
            if(r->log_loss)loss+=*r->log_loss;
            if(r->utility_error){++measured_errors;absolute_error+=std::abs(*r->utility_error);}
        }
        for(const auto& fcast:callback.matured_forecasts){
            auto fields=[](const auto& values){
                Json values_out=Json::array();
                for(const auto& v:values)values_out.push_back({v.support,live::optional_number(v.predicted),live::optional_number(v.actual)});
                return values_out;
            };
            line["matured"].push_back({{"id",fcast.decision_id},{"updates",fcast.updates},{"evaluated",fcast.status==s::BattlePlanFeedbackStatus::evaluated},
                {"support",fcast.forecast_support},{"retained_path_mass",fcast.retained_path_mass},{"matched_path_mass",fcast.matched_path_mass},
                {"hp",fields(fcast.health)},{"xy",fields(fcast.positions)},{"resource",fields(fcast.resources)}});
        }
        if(const auto &d=callback.decision){
            line["decision"]=live::decision_trace(*d,*frozen,config.foreground,false);
            if(d->expected_family)line["decision"]["physical_projection"]={{"family",*d->expected_family},
                {"selected",d->expected_inputs},{"base",d->base_expected_inputs},{"family_count",d->evaluated_input_families}};
            if(!d->model_fallback.empty())line["decision"]["model_fallback"]=d->model_fallback;
            for(const auto& forecast:d->reasoning.states)if(forecast.command==d->forecast_family() && forecast.updates==8){
                Json paths=Json::array();
                for(const auto& path:forecast.likely_paths)if(path.endpoint && path.endpoint->positions &&
                   s::battle_knows(path.endpoint->self_known & path.endpoint->foe_known,s::BattleField::hp))
                    paths.push_back({{"mass",path.probability},{"hp",{path.endpoint->self_hp,path.endpoint->foe_hp}},
                                     {"xy",*path.endpoint->positions}});
                line["decision"]["pre_action_world8"]={{"hp_support",forecast.health_support},{"xy_support",forecast.position_support},
                    {"hp",forecast.health},{"xy",forecast.positions},{"retained_paths",std::move(paths)}};
            }
            if(opt.save_trajectories)
                line["decision"]["base_policy"]=live::base_policy_trace(player.actor(),player_input,player.generation_id());
            const auto &control=line["decision"]["forecast"]["reflection_control"];
            if(!control.is_null()){++controlled;changed_by_reflection+=control["total_variation"].get<double>()>1e-10;}
            ++decisions;switched+=d->chosen!=d->incumbent;evaluated+=d->reasoning.joint_evaluations;
            supported+=d->reasoning.observed_branches+d->reasoning.modeled_branches;unknown+=d->reasoning.unknown_joints;
            pondered+=d->from_ponder;deep+=d->reasoning.depth>=2;
        }
        events<<line.dump()<<'\n';receipt_us+=std::chrono::duration<double,std::micro>(Clock::now()-t2).count();
        ++game_updates;raw_actions+=port.submitted.has_value();
        if(f.terminal){
            last={{"score",f.score},{"damage_received",f.hp_lost},{"terminal",true},{"committed",callback.committed},
                  {"first_update",first_update},{"last_update",f.update},{"transport_frames",game_updates},
                  {"clock_gaps",elapsed_jumps},{"physical_submissions",raw_actions},{"known_acks",acks},{"unknown_acks",unconfirmed},
                  {"decisions",decisions},{"changed_from_player",switched},{"complete_experiences",committed_windows},
                  {"forecast_resolved",forecasts_resolved},{"calibration_updates",calibrations},{"sum_nll",loss},
                  {"predicted_utility_count",measured_errors},{"conditional_absolute_error_hp",absolute_error*10000.},
                  {"reflection_controls",controlled},{"reflection_changed_distribution",changed_by_reflection},
                  {"joint_evaluations",evaluated},{"supported_branches",supported},{"unknown_joints",unknown},{"two_ply_decisions",deep},
                  {"ponder_decisions",pondered},{"human_menu_queries",port.command_menu().sequence_queries},{"human_menu_added",port.command_menu().sequence_menu_commands},
                  {"native_response_us",game.native_total_us},{"max_native_response_us",game.native_max_us},
                  {"paced_idle_offers",game.paced_grants},{"accelerated_idle_offers",game.fast_grants},
                  {"paced_updates",game.paced_samples},{"artificial_pacing_wait_us",game.paced_wait_us},
                  {"loop_us",loop_us},{"actor_us",actor_us},{"observer_reporting_us",receipt_us},
                  {"snapshot_matches",frozen->match_count()},{"match_id",match_id},{"host_pid",game.host_pid}};
            if(callback.trajectories)last["trajectories"]=trajectory_receipt(*callback.trajectories);
            if(!callback.capture_error.empty())last["capture_error"]=callback.capture_error;
            if(!decision_us.empty()) {
                std::sort(decision_us.begin(),decision_us.end());
                last["submission_latency_ms"]={{"decision_median",decision_us[decision_us.size()/2]/1000.},
                    {"decision_p95",decision_us[(decision_us.size()-1)*95/100]/1000.},{"max",peak_submission_us/1000.},
                    {"updates_over_16_67ms",above_frame}};
            }
            if(!game.paced_intervals_us.empty()) {
                auto intervals=game.paced_intervals_us;
                std::sort(intervals.begin(),intervals.end());
                double elapsed=0.;for(double interval:intervals)elapsed+=interval;
                last["paced_effective_hz"]=intervals.size()*1e6/elapsed;
                last["paced_interval_ms"]={{"median",intervals[intervals.size()/2]/1000.},
                    {"p95",intervals[(intervals.size()-1)*95/100]/1000.},{"max",intervals.back()/1000.}};
            }
            break;
        }
    }
    if(structured.is_open()){
        structured.close();fs::rename(structured_partial,structured_path);
        last["structured_observations"]={{"path",structured_path.u8string()},{"schema","fightlab.structured-observation.v2"},
            {"observations_per_seat",game_updates},{"batch_capacity",4}};
    }
    return last;
}

int wmain(int argc,wchar_t **argv) try {
    std::array<wchar_t,32768> executable{};
    const DWORD path_size=GetModuleFileNameW(nullptr,executable.data(),DWORD(executable.size()));
    if(!path_size || path_size>=executable.size())throw std::runtime_error("Cannot identify running battle client");
    auto binding=[&](const fs::path& host,const fs::path& data){
        return Json{{"game_id","hisoutensoku"},{"experience_schema","fightlab-dual-observed-v1"},{"host_protocol","flgame4-worker-shm"},
            {"adapter_build_sha256",hash(executable.data())},{"game_build_sha256",hash(data/"th123.exe")},{"host_build_sha256",hash(host)}};
    };
    if(argc==5 && std::wstring_view(argv[1])==L"--write-family-binding"){
        if(fs::exists(argv[4]))throw std::invalid_argument("Choose a new runtime binding output");
        json_file(argv[4],binding(argv[2],argv[3]));return 0;
    }
    auto opt=options(argc,argv);
    std::shared_ptr<const competitive::CognitionFamily> family;
    if(!opt.family.empty()){
        family=std::make_shared<const competitive::CognitionFamily>(opt.family,binding(opt.host,opt.data));
        family->actor(5);
        const auto heads=family->planning_status();
        if(opt.require_heads && (!heads.value_head.calibrated() || !heads.reply_head.calibrated() ||
            !heads.onset_head.calibrated() || !heads.world_head.calibrated()))
            throw std::invalid_argument("Candidate has no runtime-enabled calibrated action value, reply, onset and world heads; qualified comparison refused before match start");
        if(fs::exists(opt.out))throw std::invalid_argument("Candidate arms require a fresh output directory");
    }
    for(const auto seed:opt.seeds)if(fs::is_regular_file(opt.out/std::to_string(seed)/"match.json"))
        throw std::invalid_argument("This seed already has a completed recording in this output; reuse its receipt or choose a new directory");
    fs::create_directories(opt.out);
    opt.capture_series=capture_series(opt.out);
    packaged::Config cfg{opt.host,opt.data,opt.cache,hash(opt.host),false,true,false,false};
    Json session={{"mode",fs::path(opt.mode).u8string()},{"seeds",opt.seeds},{"opponent_id",opt.opponent},
                  {"host",opt.host.u8string()},{"host_sha256",cfg.digest},{"policy",opt.policy.u8string()},
                  {"policy_sha256",family?family->actor(5)->file_sha256:hash(opt.policy)},{"matches",Json::array()}};
    if(family){
        session["candidate_arm"]=fs::path(opt.candidate_arm).u8string();session["family"]=opt.family.u8string();
        session["family_manifest_sha256"]=family->manifest_sha();session["generation_sha256"]=family->generation_id();
        session["candidate_policy_usage"]="isolated actor proposal";
        const auto h=family->planning_status();
        session["runtime_cognition_heads_enabled"]=h.value_head.calibrated() || h.reply_head.calibrated() ||
            h.onset_head.calibrated() || h.world_head.calibrated();
        session["qualified_head_status"]={{"value",h.value_head.calibrated()},{"reply",h.reply_head.calibrated()},
            {"onset",h.onset_head.calibrated()},{"world",h.world_head.calibrated()}};
        session["search_evidence"]=opt.mode!=L"think"?"incumbent family only":
            session["runtime_cognition_heads_enabled"].get<bool>()?"public evidence and calibrated model predictions":"public rules and match evidence";
    }
    auto series=std::make_unique<s::BattleReasoner>();
    std::unique_ptr<s::BattleJournal> personal;
    if(!opt.journal.empty())personal=std::make_unique<s::BattleJournal>(opt.journal,x::schema);
    auto restore=[&](s::BattleReasoner &r){
        if(!opt.prior.empty()){
            if(!fs::is_regular_file(opt.prior/"battle-contract.bin"))throw std::runtime_error("Missing human match archive");
            s::BattleJournal(opt.prior,x::schema).restore(r);
        }
        if(personal)personal->restore(r);
    };
    if(opt.mode!=L"player" && opt.persist)restore(*series);
    const auto sequences=opt.mode==L"player"?nullptr:live::load_sequences(opt.sequences);
    session["human_prior"]=opt.prior.u8string();session["personal_memory"]=opt.journal.u8string();
    session["commits_to_disk"]=opt.persist && personal!=nullptr;
    session["human_command_model"]=opt.sequences.u8string();
    session["human_command_model_sha256"]=sequences?Json(hash(opt.sequences)):Json(nullptr);
    session["opponent_role"]=opt.opponent_role;session["paced_first_updates"]=opt.paced_frames;
    session["client_sha256"]=hash(executable.data());session["source_stock_sha256"]=hash(opt.data/"th123.exe");
    session["perception_schema"]=x::schema;
    session["save_trajectories"]=opt.save_trajectories;
    session["public_contact_feedback"]=opt.public_feedback;
    session["execution_aware_search"]=opt.round3 && opt.execution_aware;
    session["limits"]={{"command_updates",4},{"foreground_depth",opt.depth},{"foreground_joint_budget",512},{"opponent_width",2},
        {"background_depth",opt.depth==1?1:3},{"background_joint_budget",1024},{"inline_counterfactual_search",false},
        {"innovation_window",opt.adapt?24:0},{"opponent_forecasting",opt.opponent_forecast},{"world_rollouts",opt.world},{"world_confidence_gate",opt.world_gate || opt.round3},
        {"empirical_onset_backoff",opt.onset_backoff || opt.round3},{"sampling_seed","game_seed"}};
    for(const auto seed:opt.seeds){
        const auto folder=opt.out/std::to_string(seed);
        fs::create_directories(folder);
        const auto t0=Clock::now();
        auto seat=family?std::make_unique<live::PlayerPolicy>(family,5,0,seed):std::make_unique<live::PlayerPolicy>(opt.policy,seed);
        auto& player=*seat;
        Json match;
        if(opt.mode==L"player"){
            packaged::Match game(cfg,5,opt.opponent_role,seed);
            const auto match_id=source_id(opt,seed);
            match=play_player(game,folder,player,opt,match_id);match["host_pid"]=game.host_pid();match["warm_restart"]=game.hot_restart();
        } else {
            if(!opt.persist){series=std::make_unique<s::BattleReasoner>();restore(*series);}
            match=play_loop(opt,cfg,folder,seed,player,*series,opt.persist?personal.get():nullptr,sequences.get());
            match["warm_restart"]=false;
        }
        match["seed"]=seed;match["protocol"]="flgame4-worker-shm";
        match["seconds"]=std::chrono::duration<double>(Clock::now()-t0).count();
        match["frames_sha256"]=hash(folder/"frames.bin");
        json_file(folder/"match.json",match);
        session["matches"].push_back(match);
        json_file(opt.out/"run.json",session);
        if(match.contains("capture_error"))throw std::runtime_error(match.at("capture_error").get<std::string>());
        if(opt.save_trajectories && (!match.contains("trajectories") || !match["trajectories"]["complete"].get<bool>() ||
           !(match["trajectories"]["published"].get<bool>() || match["trajectories"]["reused"].get<bool>())))
            throw std::runtime_error("Incomplete dual-seat trajectory export; inspect match.json");
        std::cout<<seed<<" "<<match["score"]<<" "<<match["seconds"]<<"s"<<std::endl;
    }
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}
