#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include "policy.hpp"
#include "fusion_trajectory.hpp"
#include <iomanip>
#include <iostream>
#include <string_view>

namespace {
// Matched pairs use identical fighter state, quantile and reset history while
// changing the slot data. Other rows exercise recurrent history and slot order.
int write_fixture(const std::filesystem::path &file, bool dense, bool combat = false, bool fusion = false) {
    std::ofstream out(file,std::ios::binary);
    if(!out) return 4;
    for(unsigned t=0;t<48;++t) {
        const uint32_t reset=t%8==0 || t%8==1;
        const uint32_t q=0x2ec15a21u+(t/8*8+(t%8==1?0:t%8))*0x9e3779b9u;
        competitive::Observation obs{};
        obs[0]=5; obs[1]=.41f; obs[5]=.85f;
        obs[8]=float(t/8); obs[9]=.68f; obs[13]=.93f;
        competitive::ProjectileFeatures p{};
        if(t%8) {
            p={1,.8f,.21f,0,-.43f,0,1,1, 0,0,0,0,0,0,0,0};
            if(t%8>2) {
                p[8]=1; p[9]=.81f; p[10]=-.18f; p[11]=.09f; p[12]=.3f; p[14]=1;
            }
            if(t%8>4) std::swap_ranges(p.begin(),p.begin()+8,p.begin()+8);
        }
        out.write(reinterpret_cast<const char*>(&reset),sizeof(reset));
        out.write(reinterpret_cast<const char*>(&q),sizeof(q));
        out.write(reinterpret_cast<const char*>(obs.data()),sizeof(obs));
        if(fusion) {
            competitive::FusionFeatures features{};
            if(t%8) {
                for(size_t i=0; i<features.size(); ++i)
                    features[i]=float(int((i*17+t*3)%37)-18)/37.f;
            }
            out.write(reinterpret_cast<const char*>(features.data()),sizeof(features));
        } else if(combat) {
            namespace c = fightlab_combat;
            c::Features features{};
            std::copy(p.begin(),p.end(),features.begin());
            if(t%8) {
                features[2*8] = features[3*8] = 1;
                features[c::bullet_time] = .25f;
                features[c::timing_valid] = features[c::startup + t%4] = 1;
                features[c::phase_remaining] = float(t%9 + 1)/120;
                features[c::attack_count] = features[c::hurt_count] = .2f;
                features[c::attack_present] = 1;
                c::write_box(features,c::attack_boxes,{500, -100, 560, -80},500,0);
                c::write_box(features,c::hurt_boxes,{475, -130, 525, 0},500,0);
            }
            out.write(reinterpret_cast<const char*>(features.data()),sizeof(features));
        } else if(dense) {
            competitive::DenseProjectileFeatures features{};
            std::copy(p.begin(),p.end(),features.begin());
            for(size_t i=16;t%8 && i<features.size();++i)
                features[i]=float((i*17+t*3)%37)/37.f;
            out.write(reinterpret_cast<const char*>(features.data()),sizeof(features));
        } else out.write(reinterpret_cast<const char*>(p.data()),sizeof(p));
    }
    out.close();
    return out ? 0 : 6;
}

int dump_frames(const std::filesystem::path &input,const std::filesystem::path &output,bool all) {
    namespace ft=competitive::fusion_trace;
    if (std::filesystem::exists(output) && std::filesystem::equivalent(input,output)) return 4;
    std::ifstream in(input,std::ios::binary);
    char magic[8]{};
    uint32_t count{};
    if(!in.read(magic,8).read(reinterpret_cast<char*>(&count),4)) return 5;
    const bool full=std::memcmp(magic,"FLTRJ701",8)==0;
    if(!full && (all || std::memcmp(magic,"FLFRM701",8))) return 5;
    const unsigned stride=full ? ft::full_row_bytes : ft::compact_row_bytes;
    if(!count || std::filesystem::file_size(input)!=12+uint64_t(count)*stride) return 5;
    std::ofstream out(output);
    if(!out) return 4;
    out << "row,update,tick,round";
    for(auto side: {"self","opponent"})
        for(auto field: {"role","action","action_frame","phase_known","phase","phase_elapsed","phase_remaining"})
            out << ',' << side << '_' << field;
    if(all) {
        for(unsigned i=0;i<26;++i) out << ",base_" << i;
        for(unsigned i=0;i<fightlab_fusion::width;++i) out << ",extension_" << i;
        out << ",action_mask,p1_applied,p2_applied,elapsed_updates,old_log_probability,value,reward";
    }
    out << '\n' << std::setprecision(std::numeric_limits<float>::max_digits10);
    const auto read=[&](auto &v) {
        if(!in.read(reinterpret_cast<char*>(&v),sizeof(v))) throw std::runtime_error("Truncated fusion frame");
    };
    uint64_t previous=0;
    for(uint32_t row=0;row<count;++row) {
        ft::Stamp stamp{};
        std::array<ft::Fighter,2> fighters{};
        competitive::Observation base{};
        competitive::FusionFeatures extra{};
        std::array<uint16_t,3> actions{};
        int64_t elapsed{};
        std::array<float,3> pvr{};
        if(full) {
            read(base); read(extra); read(stamp); read(actions); read(elapsed); read(pvr);
            for(unsigned s=0;s<2;++s) fighters[s]=ft::decode(base.data(),extra.data(),s);
        } else {
            read(stamp); read(fighters);
        }
        if(row && stamp.update<=previous) return 5;
        previous=stamp.update;
        out << row << ',' << stamp.update << ',' << stamp.tick << ',' << stamp.round;
        for(const auto &s:fighters) {
            if(s.phase>4 || s.role>=20) return 5;
            out << ',' << unsigned(s.role) << ',' << s.action << ',' << s.action_frame << ',' << (s.phase!=0)
                << ',' << ft::phase_names[s.phase] << ',' << s.phase_elapsed << ',' << s.phase_remaining;
        }
        if(all) {
            for(float x:base) out << ',' << x;
            for(float x:extra) out << ',' << x;
            for(auto x:actions) out << ',' << x;
            out << ',' << elapsed;
            for(auto x:pvr) out << ',' << x;
        }
        out << '\n';
    }
    out.close();
    return out ? 0 : 6;
}

int compare_outputs(const competitive::Model &m,const std::filesystem::path &left,const std::filesystem::path &right) {
    std::ifstream a(left,std::ios::binary), b(right,std::ios::binary);
    if(!a || !b) return 4;
    std::vector<float> x(1+576+2*m.spec.hidden*m.spec.layers),y(x.size());
    unsigned rows=0, action_differences=0;
    float max_error=0.f;
    while(a.peek()!=EOF || b.peek()!=EOF) {
        uint32_t ax{},ay{};
        if(!a.read(reinterpret_cast<char*>(&ax),4) || !b.read(reinterpret_cast<char*>(&ay),4) ||
           !a.read(reinterpret_cast<char*>(x.data()),sizeof(float)*x.size()) ||
           !b.read(reinterpret_cast<char*>(y.data()),sizeof(float)*y.size())) return 5;
        ++rows;
        action_differences+=ax!=ay;
        for(size_t i=0;i<x.size();++i) {
            if(!std::isfinite(x[i]) || !std::isfinite(y[i])) return 5;
            max_error=std::max(max_error,std::abs(x[i]-y[i]));
        }
    }
    std::cout << "rows=" << rows << " action_differences=" << action_differences
              << " max_abs_value_logit_state_error=" << max_error << '\n';
    return rows && !action_differences && max_error<1e-5f ? 0 : 7;
}
}

int wmain(int argc,wchar_t **argv) {
    if(argc==4 && (std::wstring_view(argv[1])==L"--dump-fusion-frames" ||
                   std::wstring_view(argv[1])==L"--dump-fusion-rows")) {
        try {return dump_frames(argv[2],argv[3],std::wstring_view(argv[1])==L"--dump-fusion-rows");}
        catch(const std::exception &e) {std::cerr << e.what() << '\n'; return 5;}
    }
    if(argc==3 && std::wstring_view(argv[1])==L"--write-fusion-fixture") return write_fixture(argv[2],false,false,true);
    if(argc==3 && std::wstring_view(argv[1])==L"--write-projectile-fixture") return write_fixture(argv[2],false);
    if(argc==3 && std::wstring_view(argv[1])==L"--write-dense-projectile-fixture") return write_fixture(argv[2],true);
    if(argc==3 && std::wstring_view(argv[1])==L"--write-combat-fixture") return write_fixture(argv[2],false,true);
    const bool measured=argc==5 && std::wstring_view(argv[1])==L"--projectiles";
    const bool dense=argc==5 && std::wstring_view(argv[1])==L"--dense-projectiles";
    const bool combat=argc==5 && std::wstring_view(argv[1])==L"--combat";
    const bool fusion=argc==5 && std::wstring_view(argv[1])==L"--fusion";
    const bool compare=argc==5 && std::wstring_view(argv[1])==L"--compare";
    if(argc!=4 && !measured && !dense && !combat && !fusion && !compare) return 2;
    const int base=measured || dense || combat || fusion || compare ? 2 : 1;
    competitive::Model m;
    if(!m.load(argv[base])) return 3;
    if(compare) return compare_outputs(m,argv[base+1],argv[base+2]);
    std::ifstream in(argv[base+1],std::ios::binary);
    std::ofstream out(argv[base+2],std::ios::binary);
    if(!in || !out) return 4;
    while(in.peek()!=EOF) {
        uint32_t reset, q;
        competitive::Observation obs;
        if(!in.read(reinterpret_cast<char*>(&reset),4) || reset>1 ||
           !in.read(reinterpret_cast<char*>(&q),4) || !in.read(reinterpret_cast<char*>(obs.data()),sizeof(obs))) return 5;
        if(reset) m.reset();
        competitive::ProjectileFeatures features{};
        if(measured && !in.read(reinterpret_cast<char*>(features.data()),sizeof(features))) return 5;
        competitive::DenseProjectileFeatures dense_features{};
        if(dense && !in.read(reinterpret_cast<char*>(dense_features.data()),sizeof(dense_features))) return 5;
        competitive::CombatFeatures combat_features{};
        if(combat && !in.read(reinterpret_cast<char*>(combat_features.data()),sizeof(combat_features))) return 5;
        competitive::FusionFeatures fusion_features{};
        if(fusion && !in.read(reinterpret_cast<char*>(fusion_features.data()),sizeof(fusion_features))) return 5;
        uint32_t action=fusion ? m.step(obs,q,fusion_features) : combat ? m.step(obs,q,combat_features) : dense ? m.step(obs,q,dense_features) :
                                measured ? m.step(obs,q,features) : m.step(obs,q);
        out.write(reinterpret_cast<const char*>(&action),4);
        out.write(reinterpret_cast<const char*>(&m.value),4);
        out.write(reinterpret_cast<const char*>(m.logits.data()),4*m.logits.size());
        for(const auto &layer:m.memory) {
            out.write(reinterpret_cast<const char*>(layer.h.data()),4*layer.h.size());
            out.write(reinterpret_cast<const char*>(layer.c.data()),4*layer.c.size());
        }
        if(!out) return 6;
    }
    return 0;
}
