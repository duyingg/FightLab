#include "../tools/battle_live_game.hpp"
#include <iostream>

namespace {
using Json=nlohmann::json;
namespace fs=std::filesystem;
using competitive::LegacyGeneration;
using competitive::LegacySeat;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
Json binding(const fs::path& host,const fs::path& data,bool duel){
    std::wstring exe(32768,L'\0');const auto length=GetModuleFileNameW(nullptr,exe.data(),DWORD(exe.size()));
    check(length && length<exe.size(),"Cannot identify running model backend");exe.resize(length);
    return {{"game_id","hisoutensoku"},{"experience_schema","fightlab-dual-observed-v1"},
        {"host_protocol",duel?"flduel1-shm":"flgame4-worker-shm"},{"game_build_sha256",fightlab::sha256_file(data/"th123.exe")},
        {"host_build_sha256",fightlab::sha256_file(host)},{"adapter_build_sha256",fightlab::sha256_file(exe)}};
}
template<class F> void rejects(F&& f,const char* message){
    try {f();}catch(const std::exception&){return;}
    throw std::runtime_error(message);
}
}
// Same weights, independent controlled seats. A fusion-only stock transport can
// verify seat-two inference in shadow but its physical controller remains stock.
int wmain(int argc,wchar_t** argv) try {
    if(argc==6 && std::wstring_view(argv[1])==L"--write-binding"){
        const std::wstring mode=argv[4];check(mode==L"duel" || mode==L"fusion","Unknown match transport");
        const auto runtime=binding(argv[2],argv[3],mode==L"duel");
        check(!fs::exists(argv[5]),"Choose a new binding output");
        std::ofstream out{fs::path(argv[5])};out.exceptions(std::ios::failbit|std::ios::badbit);out<<runtime.dump(2)<<'\n';return 0;
    }
    if(argc<11)throw std::invalid_argument("HOST DATA CACHE NEW_REPORT duel|fusion P1 P2 SEED MAX_UPDATES POLICY [ADDITIONAL_ROLE_POLICY]");
    const fs::path host=argv[1],data=argv[2],cache=argv[3],report=argv[4];
    check(!fs::exists(report),"Choose a new report path");
    const std::wstring mode=argv[5];
    check(mode==L"duel" || mode==L"fusion","Unknown match transport");
    const bool duel=mode==L"duel";
    const unsigned role1=std::stoul(argv[6]),role2=std::stoul(argv[7]),seed=std::stoul(argv[8]),limit=std::stoul(argv[9]);
    check(seed && seed!=UINT32_MAX && limit,"Invalid seed or step limit");
    std::vector<fs::path> files;
    std::optional<fs::path> vector_path;
    for(int i=10;i<argc;++i){
        if(std::wstring_view(argv[i])==L"--capture-base-vectors"){
            check(++i<argc && !vector_path,"Missing or duplicate output vector path");vector_path=argv[i];
        }else files.emplace_back(argv[i]);
    }
    const auto runtime=binding(host,data,duel);
    const bool bundle=files.size()==1 && fs::is_directory(files.front()) && fs::exists(files.front()/"manifest.json");
    const auto family=bundle?LegacyGeneration(files.front(),runtime):LegacyGeneration(files);
    auto first=family.route("hisoutensoku",role1),second=family.route("hisoutensoku",role2);
    if(role1==role2)check(first==second,"Mirror subjects must share exact parameter owner");
    if(bundle)check(first->project.weights==second->project.weights,"Bundle role routes duplicated the verified common backbone");
    if(duel)check(!first->projectile_aware && !second->projectile_aware,"FLDUEL1 supplies base observations only");
    std::ofstream vectors;
    if(vector_path){
        check(!fs::exists(*vector_path) && !first->projectile_aware && !second->projectile_aware,"Choose new base-only vector output");
        vectors.open(*vector_path);vectors.exceptions(std::ios::failbit|std::ios::badbit);
    }
    LegacySeat p1(family,"hisoutensoku",role1,0,seed),p2(family,"hisoutensoku",role2,1,seed+1);
    check(p1.actor().actor.weights==first->actor.weights && p2.actor().actor.weights==second->actor.weights &&
        p1.actor().memory[0].h.data()!=p2.actor().memory[0].h.data(),"Mutable states overlap or parameters were copied");
    rejects([&]{family.route("other-game",role1);},"Incorrect game accepted");
    rejects([&]{family.route("hisoutensoku",99);},"Missing role accepted");
    fightlab::packaged::Config config{host,data,cache,fightlab::sha256_file(host),false,!duel,false,false,duel};
    fightlab::packaged::Match match(config,role1,role2,seed);
    unsigned updates=0,rounds=0;int previous_round=-1;
    std::array<unsigned,2> receipts{},mismatch{},different{};
    std::optional<std::array<unsigned,2>> sent;
    bool preflight=false;Json first_trace;std::array<std::uint32_t,2> draws{seed,seed+1};
    for(;;){
        const auto& f=match.frame();
        if(sent){
            ++receipts[0];mismatch[0]+=(*sent)[0]!=f.applied[0];
            if(duel){++receipts[1];mismatch[1]+=(*sent)[1]!=f.applied[1];}
        }
        if(f.terminal || updates==limit)break;
        if(f.round!=previous_round){++rounds;previous_round=f.round;}
        LegacySeat::Input a{f.obs[0],f.round,duel?nullptr:&f.fusion_features[0],duel?nullptr:&f.object_list};
        LegacySeat::Input b{f.obs[1],f.round,duel?nullptr:&f.fusion_features[1],duel?nullptr:&f.object_list};
        if(!updates){
            auto bad=f.obs[1];bad[0]=99;
            rejects([&]{LegacySeat::step_batch({{&p1,a},{&p2,{bad,f.round}}});},"Invalid second lane advanced batch");
            rejects([&]{LegacySeat::step_batch({{&p1,a},{&p1,a}});},"Aliased inference batch accepted");
            check(!p1.actor().previous_valid && p1.actor().memory[0].h==competitive::Vec(first->spec.hidden),"Rejected batch mutated first lane");
            if(first->fusion_aware)rejects([&]{p1.step({a.obs,a.round});},"Missing fused evidence accepted");
            preflight=true;
        }
        const auto actions=LegacySeat::step_batch({{&p1,a},{&p2,b}});
        if(vector_path && updates<16)for(unsigned seat=0;seat<2;++seat){
            const auto& current=seat?p2.actor():p1.actor();
            Json h=Json::array(),c=Json::array();for(const auto& layer:current.memory){h.push_back(layer.h);c.push_back(layer.c);}
            const auto word=gru::nextRandom(draws[seat]);
            Json row={{"seat",seat},{"round",f.round},{"update",f.update},{"character",current.spec.character},
                {"reset",updates==0},{"observation",f.obs[seat]},{"quantile",word},{"mask",actions[seat]},
                {"value",current.value},{"logits",current.logits},{"hidden",h},{"cell",c},{"weights_sha256",current.file_sha256}};
            vectors<<row.dump()<<'\n';
        }
        if(!updates){
            LegacySeat reconnect(family,"hisoutensoku",role1,0,seed);
            check(reconnect.step(a)==actions[0] && reconnect.actor().logits==p1.actor().logits &&
                reconnect.actor().memory[0].h==p1.actor().memory[0].h,"Freshly reconnected seat differs from batch");
            first_trace={{"actions",actions},{"state_values",{p1.actor().value,p2.actor().value}},
                {"first_logit",{p1.actor().logits.front(),p2.actor().logits.front()}}};
        }
        for(unsigned i=0;i<2;++i){check(gru::legal(actions[i]),"Illegal physical command");if(sent)different[i]+=actions[i]!=(*sent)[i];}
        sent=std::array<unsigned,2>{actions[0],actions[1]};
        match.step(static_cast<std::uint16_t>(actions[0]),duel?static_cast<std::uint16_t>(actions[1]):0,[]{});
        ++updates;
    }
    Json result={{"format","legacy-model-family-host-check-v1"},{"game_id","hisoutensoku"},{"seed",seed},{"roles",{role1,role2}},
        {"protocol",duel?"FLDUEL1":"FLGAME4"},{"control",duel?"both-model":"p1-model,p2-stock-shadow"},
        {"generation",family.id()},{"module_sha256",{first->file_sha256,second->file_sha256}},
        {"family_manifest_sha256",family.manifest_sha()},{"runtime",runtime},{"backbone_shared",first->project.weights==second->project.weights},
        {"actor_abi",{std::string(first->spec.magic,7),std::string(second->spec.magic,7)}},{"host_sha256",config.digest},
        {"same_parameter_owner",first==second},{"private_hidden_state",true},{"atomic_batch_preflight",preflight},
        {"fresh_seat_reproduced_first_step",preflight},{"first_step",first_trace},{"rounds",rounds},{"updates",updates},
        {"terminal",match.frame().terminal},{"score",match.frame().score},{"physical_readbacks",receipts},
        {"physical_mismatches",mismatch},{"action_changes",different}};
    std::ofstream out(report);out.exceptions(std::ios::failbit|std::ios::badbit);out<<result.dump(2)<<'\n';out.close();
    check(mismatch[0]==0 && mismatch[1]==0,"Actual physical readbacks differ from submissions");
    std::cout<<result.dump()<<'\n';return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
