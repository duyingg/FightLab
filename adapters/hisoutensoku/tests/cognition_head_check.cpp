#include "../soku_competitive/cognition_family.hpp"
#include "../../../framework/native/common.hpp"
#include <iostream>

int wmain(int argc,wchar_t** argv) try {
    namespace fs=std::filesystem;using namespace competitive;using Json=nlohmann::json;
    family_v1::check(argc==8 || argc==9,"PACKAGE ACTOR_BACKEND GAME_EXE HOST_EXE flduel1-shm|flgame4-worker-shm NEW_REPORT HEAD_TOLERANCE [LIVE_VECTORS]");
    const fs::path root=argv[1],report=argv[6];const auto proto=fs::path(argv[5]).u8string();
    const auto tolerance=std::stod(argv[7]);
    family_v1::check(!fs::exists(report) && (proto=="flduel1-shm" || proto=="flgame4-worker-shm") &&
        tolerance>0 && tolerance<=.0002,"Invalid output, protocol or head tolerance");
    Json runtime={{"game_id","hisoutensoku"},{"experience_schema","fightlab-dual-observed-v1"},{"host_protocol",proto},
        {"adapter_build_sha256",fightlab::sha256_file(argv[2])},{"game_build_sha256",fightlab::sha256_file(argv[3])},
        {"host_build_sha256",fightlab::sha256_file(argv[4])}};
    CognitionFamily family(root,runtime);
    const auto& g=family.golden();const auto role=g.at("role").get<unsigned>();
    auto owner=family.actor(role);auto actor=owner->fresh_session();
    family_v1::check(!actor.projectile_aware,"Cognition golden requires native-base26 actor profile");
    const auto& obs=g.at("observation");const auto& samples=g.at("native_samples");
    family_v1::check(obs.is_array() && !obs.empty() && obs.size()==samples.size(),"Golden temporal inputs and outputs differ");
    unsigned differences=0;
    for(std::size_t i=0;i<obs.size();++i){
        auto row=obs[i].get<Observation>();family_v1::check(row[0]==role,"Golden role mismatch");
        actor.begin_round(0);
        differences+=actor.step(row,samples[i].at("quantile").get<std::uint32_t>())!=samples[i].at("physical_mask").get<unsigned>();
    }
    Json errors;bool pass=!differences;
    auto compare=[&](const std::string& key,const Vec& computed,const Json& expected,double limit){
        auto target=expected.get<Vec>();family_v1::check(target.size()==computed.size(),"Golden output shape mismatch");
        double worst=0.;for(size_t i=0;i<target.size();++i){
            family_v1::check(std::isfinite(target[i]) && std::isfinite(computed[i]),"Invalid golden output");worst=std::max(worst,std::abs(double(target[i])-computed[i]));
        }
        errors[key]=worst;pass&=worst<=limit;
    };
    const auto native_tol=g.at("native_errors").at("tolerance").get<double>();
    family_v1::check(native_tol>0. && native_tol<=.0005,"Invalid native golden tolerance");
    const auto& hidden=actor.memory.back().h;
    compare("policy_logits",actor.logits,g.at("training_policy_logits"),native_tol);
    compare("value",{actor.value},Json::array({g.at("training_value")}),native_tol);
    compare("hidden",hidden,g.at("training_hidden"),native_tol);
    const auto response=family.response(hidden,g.at("own_candidate_token").get<unsigned>());
    compare("onset_hazard_logits",response.onset_hazard_logits,g.at("opponent_onset_logits"),tolerance);
    compare("public_action_logits",response.public_action_logits,g.at("opponent_action_logits"),tolerance);
    compare("opponent_input_logits",response.opponent_input_logits,g.at("opponent_input_logits"),tolerance);
    for(unsigned h:CognitionFamily::horizons){
        const auto name=std::to_string(h);const auto& row=g.at("world").at(name);
        const auto w=family.world(hidden,row.at("conditioning_tokens").get<std::array<unsigned,16>>(),h);
        compare("world_mean_"+name,w.mean_delta,row.at("mean_delta"),tolerance);
        compare("world_log_scale_"+name,w.log_scale,row.at("log_scale"),tolerance);
    }
    const auto status=family.planning_status();
    family_v1::check(!status.policy_head.enabled() && !status.value_head.enabled() && !status.reply_head.enabled() &&
        !status.onset_head.enabled() && !status.world_head.enabled(),"Isolated predictions cannot enter live selection");
    Json live=Json::array();
    if(argc==9){
        std::ifstream in{fs::path(argv[8])};family_v1::check(bool(in),"Missing observed actor trace");
        std::array<unsigned,1024> index{};unsigned count=0;
        for(unsigned i=0;i<1024;++i)if(gru::legal(i))index[i]=count++;
        for(std::string line;std::getline(in,line);){
            auto row=Json::parse(line);const auto mask=row.at("mask").get<unsigned>();
            const auto actual_role=row.at("character").get<unsigned>();
            family_v1::check(mask<1024 && gru::legal(mask) && row.at("weights_sha256")==family.actor(actual_role)->file_sha256,
                "Live capture belongs to a different role module or contains illegal input");
            const auto h=row.at("hidden").back().get<Vec>();const auto token=index[mask];
            const auto r=family.response(h,token);
            std::array<unsigned,16> path;path.fill(576);path[0]=token;path[1]=0;
            const auto w=family.world(h,path,1);
            live.push_back({{"seat",row.at("seat")},{"role",actual_role},{"update",row.at("update")},
                {"own_hypothesis_token",token},{"opponent_hypothesis_token",0},{"hazard_logits",r.onset_hazard_logits},
                {"world_mean_delta_1",w.mean_delta},{"world_log_scale_1",w.log_scale}});
        }
        family_v1::check(in.eof() && !live.empty(),"Empty or truncated live trace");
    }
    Json result={{"version","cognition-v2-native-shadow-check/1"},{"checkpoint_sha256",family.generation_id()},
        {"manifest_sha256",family.manifest_sha()},{"runtime",runtime},{"sample_role",role},{"updates",obs.size()},
        {"policy_sha256",actor.file_sha256},{"source_match_id",g.at("source_match_id")},{"maximum_absolute_errors",errors},
        {"native_tolerance",native_tol},{"head_tolerance",tolerance},{"sampled_mask_differences",differences},
        {"runtime_enabled",false},{"shadow_live_outputs",live},{"pass",pass}};
    std::ofstream out(report);out.exceptions(std::ios::badbit|std::ios::failbit);out<<result.dump(2)<<'\n';out.close();
    std::cout<<errors.dump()<<'\n';return pass?0:1;
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
