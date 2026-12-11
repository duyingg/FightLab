#include "legacy_family.hpp"
#include <psapi.h>
#include <chrono>
#include <iostream>
#include <optional>
using namespace competitive;
using family_v1::Json;
using family_v1::check;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
static Json read_json(const fs::path& p){std::ifstream f(p);return Json::parse(f);}
static unsigned long long micros(FILETIME t){ULARGE_INTEGER x;x.LowPart=t.dwLowDateTime;x.HighPart=t.dwHighDateTime;return x.QuadPart/10;}
static unsigned long long cpu_us(){
    FILETIME start,end,kernel,user;
    check(GetProcessTimes(GetCurrentProcess(),&start,&end,&kernel,&user)!=0,"Cannot measure process CPU");
    return micros(kernel)+micros(user);
}
static Json resources(){
    PROCESS_MEMORY_COUNTERS_EX c{};
    check(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c),sizeof(c))!=0,"Cannot measure process memory");
    return {{"working_set_bytes",c.WorkingSetSize},{"peak_working_set_bytes",c.PeakWorkingSetSize},
        {"private_commit_bytes",c.PrivateUsage},{"peak_commit_bytes",c.PeakPagefileUsage}};
}
static double compare(const Vec& actual,const Json& expected){
    check(actual.size()==expected.size(),"Numerical reference width mismatch");
    double maximum=0;
    for(std::size_t i=0;i<actual.size();++i){
        check(std::isfinite(actual[i]),"Nonfinite inference output");
        maximum=std::max(maximum,std::abs(double(actual[i])-expected[i].get<double>()));
    }
    return maximum;
}
static void snapshot(Vec& dst,const Model& m){
    dst.insert(dst.end(),m.logits.begin(),m.logits.end());dst.push_back(m.value);
    for(auto& layer:m.memory){
        dst.insert(dst.end(),layer.h.begin(),layer.h.end());dst.insert(dst.end(),layer.c.begin(),layer.c.end());
    }
}
static std::string digest(const Vec& data){return family_v1::hex(family_v1::sha(reinterpret_cast<const unsigned char*>(data.data()),data.size()*4));}
static Json frozen(const fs::path& file){
    LegacyGeneration family(std::vector<fs::path>{file});
    const auto role=family.only_role();auto model=family.route("hisoutensoku",role);
    LegacySeat left(model,0,17),right(model,1,31);
    soku_list::Frame frame;frame.header.available=frame.header.camera_known=1;frame.header.list_known={1,1};
    for(unsigned i=0;i<2;++i){frame.fighters[i].source=soku_fighters::Source::no_pose;frame.skills[i].role=role;}
    Vec values;std::vector<unsigned> actions;
    for(unsigned t=0;t<16;++t){
        for(unsigned side=0;side<2;++side){
            Observation obs{};obs[0]=obs[8]=float(role);obs[1]=.3f+t*.004f+side*.2f;obs[9]=.61f;
            obs[5]=.83f;obs[13]=.98f;obs[16+(t+side)%10]=1;
            FusionFeatures features{};features[25]=float(t%4)*.2f;
            auto& seat=side?right:left;
            actions.push_back(seat.step({obs,int(t/8),&features,&frame}));snapshot(values,seat.actor());
        }
    }
    return {{"sha256",model->file_sha256},{"width",model->spec.width},{"hidden",model->spec.hidden},
        {"blocks",model->spec.blocks},{"layers",model->spec.layers},{"role",role},{"decisions",actions.size()},
        {"action_masks",actions},{"float_count",values.size()},{"output_sha256",digest(values)}};
}
static Json replay_family(const fs::path& root,const Json& runtime,const fs::path& vectors){
    LegacyGeneration family(root,runtime);std::array<std::optional<Model>,2> seats;
    std::array<unsigned,2> rows{};double max_error=0.;
    std::ifstream input(vectors);check(bool(input),"Cannot read archived vectors");
    for(std::string line;std::getline(input,line);){
        const auto row=Json::parse(line);const auto seat=row.at("seat").get<unsigned>();
        check(seat<2,"Invalid recorded seat");
        if(row.at("reset").get<bool>()){
            auto m=family.route("hisoutensoku",row.at("character").get<unsigned>());
            seats[seat]=m->fresh_session();
        }
        auto& m=seats[seat].value();
        check(m.file_sha256==row.at("weights_sha256"),"Recorded vector belongs to a different generation");
        m.begin_round(row.at("round").get<int>());
        const auto mask=m.step(row.at("observation").get<Observation>(),row.at("quantile").get<std::uint32_t>());
        check(mask==row.at("mask"),"Recorded action mask changed");
        max_error=std::max({max_error,compare(m.logits,row.at("logits")),std::abs(double(m.value)-row.at("value").get<double>())});
        for(std::size_t j=0;j<m.memory.size();++j){
            max_error=std::max({max_error,compare(m.memory[j].h,row.at("hidden").at(j)),compare(m.memory[j].c,row.at("cell").at(j))});
        }
        ++rows[seat];
    }
    check(input.eof() && rows[0] && rows[1] && max_error<=1e-5,"Old model failed numerical replay");
    return {{"rows_per_seat",rows},{"max_abs_logits_value_h_c",max_error},{"mask_mismatches",0},{"generation",family.id()}};
}
static Json mixed_generations(const fs::path& left_root,const fs::path& right_root,const Json& runtime){
    LegacyGeneration a(left_root,runtime),b(right_root,runtime);
    auto left=a.route("hisoutensoku",5),right=b.route("hisoutensoku",5);
    check(a.id()!=b.id() && left->encode.weights!=right->encode.weights,"Incorrect generation binding");
    LegacySeat s0(left,0,17),s1(right,1,17);
    const std::array<Json,2> gold{read_json(left_root/"golden.json"),read_json(right_root/"golden.json")};
    std::array<unsigned,2> count{};
    for(auto side:{1u,1u,0u,1u,0u,0u}){
        const auto& row=gold[side].at(2*count[side]++);auto& seat=side?s1:s0;
        check(seat.step({row.at("observation").get<Observation>(),0})==row.at("action_mask") &&
            compare(seat.actor().logits,row.at("logits"))<=2e-5,"Mixed-generation seat state changed");
    }
    return {{"generation_ids",{a.id(),b.id()}},{"rows_per_seat",count},{"status","PASS"}};
}
// Each case runs in a fresh process with one CPU affinity bit and independent seat state.
static Json measure(const fs::path& root,const Json& runtime){
    const auto golden=read_json(root/"golden.json");const auto m0=resources();const auto load_start=Clock::now();
    LegacyGeneration family(root,runtime);
    auto a=family.route("hisoutensoku",5),b=family.route("hisoutensoku",7);
    const auto load_ms=std::chrono::duration<double,std::milli>(Clock::now()-load_start).count();
    check(a->character==b->character && a->actor.weights!=b->actor.weights && b->backbone_owner==a,"Invalid shared or private role tensors");
    LegacySeat left(a,0,17),right(b,1,31),swapped_left(b,0,31),swapped_right(a,1,17);
    double max_logits=0,max_value=0,max_h=0,max_c=0;
    for(const auto& row:golden){
        const auto side=row.at("seat").get<unsigned>();auto obs=row.at("observation").get<Observation>();
        auto& seat=side?right:left;auto& mirror=side?swapped_left:swapped_right;
        const auto action=seat.step({obs,0});const auto alternate=mirror.step({obs,0});
        check(action==row.at("action_mask") && action==alternate && seat.actor().logits==mirror.actor().logits,"Wrong action, role route or state");
        max_logits=std::max(max_logits,compare(seat.actor().logits,row.at("logits")));
        max_value=std::max(max_value,compare({seat.actor().value},Json::array({row.at("value")})));
        for(std::size_t j=0;j<seat.actor().memory.size();++j){
            max_h=std::max(max_h,compare(seat.actor().memory[j].h,row.at("hidden").at(j)));
            max_c=std::max(max_c,compare(seat.actor().memory[j].c,row.at("cell").at(j)));
        }
    }
    check(std::max({max_logits,max_value,max_h,max_c})<=2e-5,"Reference tolerance exceeded");
    // On the same role/weights, advance one seat while the other remains at zero.
    {
        LegacySeat a0(a,0,17),a1(a,1,17);
        auto o=golden.at(0).at("observation").get<Observation>();a0.step({o,0});
        check(a0.actor().memory[0].h!=a1.actor().memory[0].h && a0.actor().actor.weights==a1.actor().actor.weights,
            "Shared-weight sessions leaked state");
        a1.step({o,0});check(a0.actor().logits==a1.actor().logits,"Same role/seed/input drifted between seats");
    }
    const auto after_load=resources();
    std::vector<double> sample;
    const std::array<Observation,2> observations{golden.at(0).at("observation").get<Observation>(),golden.at(1).at("observation").get<Observation>()};
    const auto advance=[&](unsigned i){(i%2?right:left).step({observations[i%2],0});};
    for(unsigned i=0;i<8;++i)advance(i);
    const auto cpu0=cpu_us();const auto start=Clock::now();
    for(unsigned i=0;i<128;++i){
        const auto tick=Clock::now();advance(i);
        sample.push_back(std::chrono::duration<double,std::micro>(Clock::now()-tick).count());
    }
    const double wall=std::chrono::duration<double>(Clock::now()-start).count();const auto cpu=cpu_us()-cpu0;
    const auto raw=sample;std::sort(sample.begin(),sample.end());
    const auto q=[&](double p){return sample[std::size_t(std::ceil(p*sample.size()))-1];};
    bool packed=false;
#if defined(_M_X64)
    packed=a->project.packed;
#endif
    return {{"width",a->spec.width},{"hidden",a->spec.hidden},{"heads",a->spec.heads},{"blocks",a->spec.blocks},{"layers",a->spec.layers},
        {"generation",family.id()},{"manifest_sha256",family.manifest_sha()},{"model_hashes",{a->file_sha256,b->file_sha256}},
        {"numerics",{{"rows",golden.size()},{"max_abs_logits",max_logits},{"max_abs_value",max_value},{"max_abs_h",max_h},{"max_abs_c",max_c},
            {"threshold",2e-5},{"mask_mismatches",0},{"swapped_roles",true},{"identical_role_isolation",true}}},
        {"backbone_bytes",fs::file_size(root/"backbone.bin")},{"one_role_bytes",fs::file_size(root/"roles/5.bin")},
        {"one_actor_bytes",a->weights.size()*4+96},{"two_role_resident_weights_bytes",(a->weights.size()+b->weights.size())*4},
        {"load_ms",load_ms},{"memory_before",m0},{"memory_loaded",after_load},{"memory_final",resources()},
        {"timing_us",{{"samples",raw},{"p50",q(.5)},{"p95",q(.95)},{"p99",q(.99)},{"max",sample.back()},
            {"over_4ms",sample.end()-std::upper_bound(sample.begin(),sample.end(),4000.)},
            {"over_16_67ms",sample.end()-std::upper_bound(sample.begin(),sample.end(),1.e6/60)}}},
        {"cpu_user_plus_kernel_us",cpu},{"wall_seconds",wall},{"decisions_per_second",sample.size()/wall},{"packed_dense",packed}};
}
int main(int argc,char** argv)try{
    DWORD_PTR proc_mask{},system_mask{};check(GetProcessAffinityMask(GetCurrentProcess(),&proc_mask,&system_mask)!=0 && proc_mask,"No available CPU");
    check(SetProcessAffinityMask(GetCurrentProcess(),proc_mask&(~proc_mask+1))!=0,"Cannot restrict CPU affinity");
    SetPriorityClass(GetCurrentProcess(),BELOW_NORMAL_PRIORITY_CLASS);check(argc>=3,"Missing operation or path");
    const std::string op=argv[1];const fs::path path=fs::u8path(argv[2]);Json report;
    if(op=="frozen") report=frozen(path);
    else if(op=="measure" && argc==4)report=measure(path,read_json(argv[3]));
    else if(op=="vectors" && argc==5)report=replay_family(path,read_json(argv[3]),fs::u8path(argv[4]));
    else if(op=="mixed" && argc==5)report=mixed_generations(path,fs::u8path(argv[3]),read_json(argv[4]));
    else if(op=="open" && argc==4){
        auto bundle=family_v1::open_isolated(path,read_json(argv[3]));
        report=bundle.inference;
    }else if(op=="route" && argc==5){
        LegacyGeneration g(path,read_json(argv[3]));report=g.route("hisoutensoku",std::stoul(argv[4]))->file_sha256;
    }else if(op=="reload" && argc==4){
        Model model;check(model.load(path),"Cannot load starting model");const auto old=model.file_sha256;
        check(!model.load(fs::u8path(argv[3])) && model.file_sha256==old,"Failed reload altered generation");
        auto reference=Model{};check(reference.load(path),"Cannot load reference");Observation obs{};obs[0]=5;obs[8]=7;
        check(model.step(obs,17)==reference.step(obs,17) && model.logits==reference.logits,"Failed reload damaged live actor");
        report="retained_original_and_outputs";
    }else throw std::runtime_error("Unknown command");
    std::cout<<report.dump()<<'\n';return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
