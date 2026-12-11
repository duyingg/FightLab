#pragma once
#include "../soku_gru_release/policy.hpp" // Shared stock observation, legal masks, file checksum and RNG.
#include "../soku_live/combat_features.hpp"
#include "../soku_live/fusion_features.hpp"
#include "../soku_live/focus_slots.hpp"
#include "../soku_live/object_list_encoding.hpp"
#include <stdexcept>
#include <memory>
#include <float.h>
#include <xmmintrin.h>
#if defined(_M_X64)
#include "host_dense.hpp"
#endif

namespace competitive {
#if defined(_M_X64)
inline bool recurrent_lookahead_enabled() {
    static const bool enabled=[] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"FIGHTLAB_RECURRENT_LOOKAHEAD",value,2)!=1 || value[0]!=L'0';
    }();
    return enabled;
}
#endif
#if !defined(_M_X64)
using DenseLayer = gru::Layer;
#endif
// A D3D9 game thread can select single precision for x87 and a different
// rounding mode from a standalone model process. Restore the game's mode
// after every decision; the joint CDF is specified in double precision.
struct ActorPrecision {
    unsigned control{}, simd{};
    ActorPrecision() {
        simd=_mm_getcsr();
        _controlfp_s(&control,0,0);
        unsigned ignored;
#if defined(_M_IX86)
        _controlfp_s(&ignored,_PC_53|_RC_NEAR,_MCW_PC|_MCW_RC);
#else
        _controlfp_s(&ignored,_RC_NEAR,_MCW_RC);
#endif
        _mm_setcsr((_mm_getcsr() & ~0xe040u));
    }
    ~ActorPrecision() {
        unsigned ignored;
#if defined(_M_IX86)
        _controlfp_s(&ignored,control,_MCW_PC|_MCW_RC);
#else
        _controlfp_s(&ignored,control,_MCW_RC);
#endif
        _mm_setcsr(simd);
    }
};
using gru::Observation;
using gru::nextRandom;
using Vec = std::vector<float>;
using ProjectileFeatures = std::array<float,16>;
using DenseProjectileFeatures = std::array<float,112>;
using CombatFeatures = fightlab_combat::Features;
using FusionFeatures = fightlab_fusion::Features;
inline constexpr auto &fusion_protocol = fightlab_fusion::protocol;
inline constexpr unsigned object_embedding_width=32;
static_assert(FusionFeatures{}.size() == 640);
inline constexpr char legacy_protocol[] = "3b808df081a57ac296732a7e761874fc2c08b6b43e2c1a7f81e6476268bc480e";
// SHA256 of the base input contract plus the versioned 2x8 opponent slots,
// masked additive projection and unavailable-input bypass.
inline constexpr char projectile_protocol[] = "33210894817c23300d18ecc4e654d01551907aa8e3cc92ca820e6cffe7bec50a";
// SHA256 of this ASCII contract (no newline):
// fightlab-dense-projectiles-v5|base=26|seats=2|slot8x8=present,action/1000,dx/1280,dy/1000,vx/32,vy/32,threat24,outlived|time8x4=age120,parked60,delayed_launch,parked_trap|summary16=visible/32,overflow8/32,threat/16,linger_threat/16,delayed_threat/16,trap_threat/16,outlived/32,delayed/32,trap/32,near_left/16,near_right/16,near_low/16,near_high/16,soon6/16,mid12/16,late24/16|park<=1x6,launch>=3,near_rx144_ry160_center55|feedback=graze,block,hit:u32x2:cumulative
inline constexpr char dense_projectile_protocol[] = "50e9f31bdf8c68a35f9590488e416294a9dcd863ad8f8c9485bfc1288a5f85bf";
// SHA256 of the following ASCII contract with no newline:
// fightlab-combat-v6|base26|opponent-projectiles4x8|temporal4x4|self-phase14|self-attack5x4|self-hurt5x4|geometry-relative-world-v1
inline constexpr char combat_protocol[] = "0576d85a7c49ab1d54722d8e0a52b84a984f062bb1df89df4f247418e3b51ee8";
struct Header {
    char magic[8];
    uint32_t width, blocks, heads, hidden, layers, character;
    unsigned char protocol[32];
};
static_assert(sizeof(Header) == 64);

inline constexpr unsigned max_backbone_width=1024, max_recurrent_width=1024;
inline constexpr std::size_t max_image_bytes=192u<<20;
inline bool supported_shape(const Header& s) {
    return s.width && s.width<=max_backbone_width && s.heads && s.width%s.heads==0 &&
           s.blocks && s.blocks<=4 && s.hidden && s.hidden<=max_recurrent_width &&
           s.layers && s.layers<=4 && s.character<20;
}
struct TensorLayout {
    std::uint64_t before_role,role,after_role; // Little-endian float32 byte extents.
    std::uint64_t image_bytes() const {return sizeof(Header)+before_role+role+after_role+32;}
};
inline TensorLayout tensor_layout(const Header& s,unsigned extra_width,unsigned context_width,
                                  bool variable_objects=false) {
    // Only called after validating dimensions. Count the on-disk matrices including biases.
    const std::uint64_t w=s.width,h=s.hidden;
    const auto dense=[](std::uint64_t rows,std::uint64_t cols){return rows*(cols+1);};
    const auto attention=4*w+dense(3*w,w)+dense(w,w)+dense(2*w,w)+dense(w,2*w);
    const auto base=22*w+dense(w,7)+s.blocks*attention+dense(h,2*w+10)+2*h+s.layers*2*dense(4*h,h);
    const auto objects=variable_objects ? dense(object_embedding_width,fightlab_fusion::projectile_stride)
                                      + dense(h,2*object_embedding_width) : 0;
    const auto suffix=(extra_width?dense(h,extra_width):0)+(context_width?dense(w,context_width):0)+objects;
    return {4*base,4*dense(577,h),4*suffix};
}

// Weights are serialized in forward order, each matrix followed by its bias.
struct Reader {
    float *at, *end;
    float *take(size_t n) {
        if (n > size_t(end-at)) throw std::runtime_error("Truncated model");
        float *result = at; at += n; return result;
    }
    DenseLayer linear(unsigned rows, unsigned cols) {
        float *matrix = take(size_t(rows)*cols);
        DenseLayer layer{rows, cols, matrix, take(rows)};
#if defined(_M_X64)
        layer.prepare(matrix);
#endif
        return layer;
    }
};
struct Norm {
    const float *weight{}, *bias{};
    static Norm load(Reader &r, unsigned d) { return {r.take(d),r.take(d)}; }
    void apply(const Vec &x, float *y) const {
        double mean=0., variance=0.;
        for (float a:x) mean+=a;
        mean/=x.size();
        for (float a:x) variance+=(a-mean)*(a-mean);
        double scale=1./std::sqrt(variance/x.size()+1e-5);
        for (size_t i=0;i<x.size();++i) y[i]=float((x[i]-mean)*scale)*weight[i]+bias[i];
    }
};
inline void gelu(Vec &x) {
    for (float &v:x) v=.5f*v*(1.f+std::erf(v*.7071067811865475f));
}
using Pair=std::array<Vec,2>;
struct ActorScratch {
    Pair entities, packed, attended;
    Vec temp, middle, joined, projected, gates;
    void resize(unsigned w, unsigned h) {
        for (auto &v:entities) v.resize(w);
        for (auto &v:packed) v.resize(3*w);
        for (auto &v:attended) v.resize(w);
        temp.resize(w); middle.resize(2*w); joined.resize(2*w+10);
        projected.resize(h); gates.resize(4*h);
    }
};
struct Interaction {
    Norm norm, mlpNorm;
    DenseLayer qkv, out, expand, reduce;
    void forward(ActorScratch &scratch,unsigned w,unsigned heads) const {
        auto &fighters=scratch.entities, &packed=scratch.packed, &attended=scratch.attended;
        auto &temp=scratch.temp, &middle=scratch.middle;
        for (int s=0;s<2;++s) {
            norm.apply(fighters[s],temp.data());
            qkv.apply(temp.data(),packed[s].data());
        }
        const unsigned d=w/heads;
        for (int s=0;s<2;++s) for (unsigned h=0;h<w;h+=d) {
            double difference=0.;
            for (unsigned i=h;i<h+d;++i)
                difference+=packed[s][i]*(packed[1][w+i]-packed[0][w+i]);
            const float p=float(1./(1.+std::exp(difference/std::sqrt(double(d)))));
            for (unsigned i=h;i<h+d;++i)
                attended[s][i]=p*packed[0][2*w+i]+(1-p)*packed[1][2*w+i];
        }
        for (int s=0;s<2;++s) {
            auto &x=fighters[s];
            out.apply(attended[s].data(),temp.data());
            for(unsigned i=0;i<w;++i) x[i]+=temp[i];
            mlpNorm.apply(x,temp.data());
            expand.apply(temp.data(),middle.data()); gelu(middle);
            reduce.apply(middle.data(),temp.data());
            for(unsigned i=0;i<w;++i) x[i]+=temp[i];
        }
    }
};
struct Recurrent {
    DenseLayer input, state;
    Vec h,c;
    Vec nextRecurrent;
    bool prepared{};
    void prepare_state() {
        if (prepared) return;
        state.apply(h.data(),nextRecurrent.data());
        prepared=true;
    }
    void forward(const Vec &x, Vec &gates) {
        input.apply(x.data(),gates.data());
        prepare_state();
        for(size_t i=0;i<gates.size();++i) gates[i]+=nextRecurrent[i];
        prepared=false;
        const size_t n=h.size();
        const auto sigmoid=[](float x){return 1.f/(1.f+std::exp(-x));};
        for(size_t i=0;i<n;++i) {
            c[i]=sigmoid(gates[i+n])*c[i]+sigmoid(gates[i])*std::tanh(gates[i+2*n]);
            h[i]=sigmoid(gates[i+3*n])*std::tanh(c[i]);
        }
    }
};
struct Model {
    Header spec{};
    std::string file_sha256;
    std::shared_ptr<const Model> backbone_owner;
    Vec weights,logits;
    ActorScratch scratch;
    const float *character{}, *slot{};
    DenseLayer encode,project,actor,critic,projectile;
    DenseLayer object_encoder,object_projection;
    bool projectile_aware{}, dense_aware{}, combat_aware{}, fusion_aware{};
    bool variable_object_aware{};
    bool focused{}, previous_valid{};
    bool full_list{}, fighter_states{}, skill_context{};
    DenseLayer context;
    soku_skills::Pair next_skills{};
    soku_fighters::Pair next_fighters{};
    soku_list::Encoding next_list{};
    void observe_objects(const soku_list::Frame &field,const float *base,unsigned seat) {
        if(full_list) {
            ActorPrecision guard;
            next_list=soku_list::encode(field,base,seat);
            if(skill_context) next_skills=soku_skills::perspective(field.skills,seat);
            if(fighter_states) next_fighters=soku_fighters::perspective(field.fighters,seat);
        }
    }
    int observation_round=-1;
    Observation previous_observation{};
    void begin_round(int round) {
        if(round!=observation_round) previous_valid=false;
        observation_round=round;
    }
    Norm projectionNorm;
    std::vector<Interaction> blocks;
    std::vector<Recurrent> memory;
    float value{};
    double intervalLow{}, intervalHigh{};

    bool load(const std::filesystem::path &path) {
        std::ifstream file(path,std::ios::binary|std::ios::ate);
        if(!file) return false;
        auto end=file.tellg();
        if(end<std::streamoff(sizeof(Header)+32) || end>std::streamoff(max_image_bytes)) return false;
        std::vector<unsigned char> data(static_cast<size_t>(end));
        file.seekg(0);
        return bool(file.read(reinterpret_cast<char*>(data.data()),data.size())) && load_bytes(data.data(),data.size());
    }
    bool load_bytes(const unsigned char *data, size_t size) {
        // Preserve the entire previously bound actor on a failed load.
        Model candidate;
        if(!candidate.decode(data,size)) return false;
        *this=std::move(candidate);
        return true;
    }
private:
    bool decode(const unsigned char *data, size_t size) {
        if(!data || size < sizeof(Header)+32 || size > max_image_bytes || !gru::digestMatches(data,size)) return false;
        std::memcpy(&spec,data,sizeof(spec));
        const unsigned w=spec.width,h=spec.hidden;
        // The deployment contract includes feature order/scales and clock semantics.
        skill_context=!std::memcmp(spec.magic,"FLCV705",8);
        fighter_states=skill_context || !std::memcmp(spec.magic,"FLCV704",8);
        full_list=fighter_states || !std::memcmp(spec.magic,"FLCV703",8);
        focused=full_list || !std::memcmp(spec.magic,"FLCV702",8);
        variable_object_aware=!std::memcmp(spec.magic,"FLCV706",8);
        fusion_aware=focused || variable_object_aware || !std::memcmp(spec.magic,"FLCV701",8);
        combat_aware=!std::memcmp(spec.magic,"FLCV601",8);
        dense_aware=!std::memcmp(spec.magic,"FLCV501",8);
        projectile_aware=fusion_aware || combat_aware || dense_aware || !std::memcmp(spec.magic,"FLCV401",8);
        const char *contract=fusion_aware ? fusion_protocol : combat_aware ? combat_protocol : dense_aware ? dense_projectile_protocol :
                             projectile_aware ? projectile_protocol : legacy_protocol;
        constexpr char hex[]="0123456789abcdef";
        for (size_t i=0;i<32;++i)
            if (hex[spec.protocol[i]>>4]!=contract[i*2] || hex[spec.protocol[i]&15]!=contract[i*2+1])
                return false;
        if((!projectile_aware && std::memcmp(spec.magic,"FLCV301",8)) || !supported_shape(spec)) return false;
        const unsigned extension=skill_context ? fightlab_fusion::focus::skill_width :
            fighter_states ? fightlab_fusion::focus::fighter_width :
            focused ? fightlab_fusion::focus::width+(full_list?soku_list::width:0) :
            fusion_aware ? FusionFeatures{}.size() : combat_aware ? CombatFeatures{}.size() :
            dense_aware ? DenseProjectileFeatures{}.size() : projectile_aware ? ProjectileFeatures{}.size() : 0;
        if(tensor_layout(spec,extension,skill_context?fightlab_fusion::focus::context_size:0,
                         variable_object_aware).image_bytes()!=size) return false;
        size_t bytes=size-sizeof(spec)-32;
        weights.resize(bytes/4); std::memcpy(weights.data(),data+sizeof(spec),bytes);
        for(float v:weights) if(!std::isfinite(v)) return false;
        Reader r{weights.data(),weights.data()+weights.size()};
        try {
            character=r.take(20*w); slot=r.take(2*w); encode=r.linear(w,7);
            blocks.clear(); memory.clear();
            for(unsigned k=0;k<spec.blocks;++k) {
                Interaction b;
                b.norm=Norm::load(r,w); b.qkv=r.linear(3*w,w); b.out=r.linear(w,w);
                b.mlpNorm=Norm::load(r,w); b.expand=r.linear(2*w,w); b.reduce=r.linear(w,2*w);
                blocks.push_back(b);
            }
            project=r.linear(h,2*w+10); projectionNorm=Norm::load(r,h);
            for(unsigned k=0;k<spec.layers;++k) memory.push_back({r.linear(4*h,h),r.linear(4*h,h),Vec(h),Vec(h),Vec(4*h)});
            actor=r.linear(576,h); critic=r.linear(1,h);
            if(projectile_aware) projectile=r.linear(h,extension);
            if(skill_context) context=r.linear(w,fightlab_fusion::focus::context_size);
            if(variable_object_aware) {
                object_encoder=r.linear(object_embedding_width,fightlab_fusion::projectile_stride);
                object_projection=r.linear(h,2*object_embedding_width);
            }
        } catch(const std::runtime_error &) { return false; }
        if (r.at!=r.end) return false;
        BCRYPT_ALG_HANDLE algorithm{};
        if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
        unsigned char digest[32];
        const auto status=BCryptHash(algorithm,nullptr,0,const_cast<unsigned char*>(data),static_cast<ULONG>(size),digest,sizeof(digest));
        BCryptCloseAlgorithmProvider(algorithm,0);
        if(status<0)return false;
        file_sha256.clear();
        for(auto v:digest){file_sha256+=hex[v>>4];file_sha256+=hex[v&15];}
        scratch.resize(w,h);
        logits.resize(576);
        return true;
    }
public:
    // The loaded owner must outlive this session. Only recurrent state and
    // per-decision outputs belong to the session, while layers read shared weights.
    Model fresh_session() const {
        Model session;
        session.spec=spec;
        session.file_sha256=file_sha256;
        session.projectile_aware=projectile_aware;
        session.dense_aware=dense_aware;
        session.combat_aware=combat_aware;
        session.fusion_aware=fusion_aware;
        session.variable_object_aware=variable_object_aware;
        if(variable_object_aware) {
            session.object_encoder=object_encoder;
            session.object_projection=object_projection;
        }
        session.focused=focused;
        session.full_list=full_list;
        session.fighter_states=fighter_states;
        session.skill_context=skill_context;
        if(skill_context) session.context=context;
        if(projectile_aware) session.projectile=projectile;
        session.character=character; session.slot=slot;
        session.encode=encode; session.project=project; session.actor=actor; session.critic=critic;
        session.projectionNorm=projectionNorm;
        session.blocks=blocks;
        session.memory=memory;
        session.scratch.resize(spec.width,spec.hidden);
        session.logits.resize(576);
        session.reset();
        return session;
    }
    void reset() {
        previous_valid=false;
        next_list={};
        next_skills={};next_fighters={};
        observation_round=-1;
        for(auto &m:memory) {
            std::fill(m.h.begin(),m.h.end(),0.f);
            std::fill(m.c.begin(),m.c.end(),0.f);
            m.prepared=false;
        }
    }
#if defined(_M_X64)
    // The recurrent projection depends only on the current hidden state, so a
    // host can compute it while the game is advancing to the next observation.
    void prepare_next_step() {
        ActorPrecision precision;
        for(auto &m:memory) m.prepare_state();
    }
#endif
    unsigned step(const Observation &obs,uint32_t quantile) {
        return decide(obs,quantile,nullptr);
    }
    unsigned step(const Observation &obs,uint32_t quantile,const ProjectileFeatures &features) {
        return decide(obs,quantile,dense_aware || combat_aware || fusion_aware ? nullptr : features.data());
    }
    unsigned step(const Observation &obs,uint32_t quantile,const DenseProjectileFeatures &features) {
        return decide(obs,quantile,combat_aware || fusion_aware ? nullptr : features.data());
    }
    unsigned step(const Observation &obs,uint32_t quantile,const CombatFeatures &features) {
        // v4 consumes the first two ranked slots. v5 additionally requires
        // slots 5..8 and global counts that the combat observation does not carry.
        return decide(obs,quantile,dense_aware || fusion_aware ? nullptr : features.data());
    }
    unsigned step(const Observation &obs,uint32_t quantile,const FusionFeatures &features) {
        return decide(obs,quantile,fusion_aware ? features.data() : nullptr);
    }
    unsigned step(const Observation &obs,uint32_t quantile,const FusionFeatures &features,
                  const fightlab_fusion::ObjectRows &objects) {
        return decide(obs,quantile,fusion_aware ? features.data() : nullptr,&objects);
    }
private:
    void add_object_projection(const fightlab_fusion::ObjectRows &objects,Vec &projected) {
        std::array<float,2*object_embedding_width> pooled{};
        auto maximum=pooled.begin()+object_embedding_width;
        std::fill(maximum,pooled.end(),-std::numeric_limits<float>::infinity());
        std::array<float,object_embedding_width> encoded;
        for(const auto &object:objects) {
            object_encoder.apply(object.data(),encoded.data());
            for(unsigned i=0;i<encoded.size();++i) {
                const float v=std::tanh(encoded[i]);
                pooled[i]+=v;
                maximum[i]=std::max(maximum[i],v);
            }
        }
        const float count=static_cast<float>(objects.size());
        for(auto mean=pooled.begin();mean!=maximum;++mean) *mean/=count;
        auto &extra=scratch.gates;
        object_projection.apply(pooled.data(),extra.data());
        for(size_t i=0;i<projected.size();++i) projected[i]+=extra[i];
    }

    unsigned decide(const Observation &obs,uint32_t quantile,const float *features,
                    const fightlab_fusion::ObjectRows *objects=nullptr) {
        ActorPrecision precision;
        const auto w=spec.width;
        namespace f=fightlab_fusion::focus;
        std::array<float,f::skill_width> view;
        if(focused && features) {
            const auto *previous=previous_valid ? previous_observation.data() : nullptr;
            f::encode(view.data(),obs.data(),features,previous,fighter_states);
            if(fighter_states) {
                soku_fighters::encode(view.data()+f::fighter_state_offset,next_fighters,obs.data(),previous);
                next_fighters={};
            }
            if(skill_context) {
                soku_skills::encode(view.data()+f::fighter_width,next_skills,obs.data());
                next_skills={};
            }
            if(full_list) {
                std::copy(next_list.begin(),next_list.end(),view.begin()+(fighter_states ? f::fighter_fixed_width : f::width));
                next_list={};
            }
            previous_observation=obs; previous_valid=true; features=view.data();
        }
        auto &entities=scratch.entities;
        for(unsigned s=0;s<2;++s) {
            const auto start=s*fightlab_fusion::fighter_width;
            const float id=obs[start+fightlab::perception::identity];
            if(!(id>=0 && id<20) || id!=std::floor(id)) return 0;
            encode.apply(obs.data()+start+1,entities[s].data());
            for(unsigned i=0;i<w;++i) entities[s][i]+=character[unsigned(id)*w+i]+slot[s*w+i];
            if(skill_context && features) {
                std::array<float,f::context_size> inputs;
                for(unsigned i=0;i<inputs.size();++i) inputs[i]=view[f::context_index[s][i]];
                context.apply(inputs.data(),scratch.joined.data());
                for(unsigned i=0;i<w;++i) entities[s][i]+=scratch.joined[i];
            }
        }
        for(auto &b:blocks) b.forward(scratch,w,spec.heads);
        auto &joined=scratch.joined, &projected=scratch.projected;
        std::copy(entities[0].begin(),entities[0].end(),joined.begin());
        std::copy(entities[1].begin(),entities[1].end(),joined.begin()+w);
        std::copy(obs.begin()+fightlab_fusion::held_offset,obs.end(),joined.begin()+2*w);
        project.apply(joined.data(),projected.data());
        if(projectile_aware && features) {
            auto &extra=scratch.gates;
            unsigned used=projectile.cols;
            if (fusion_aware) while (used && features[used-1]==0.f) --used;
            projectile.apply_prefix(features,extra.data(),used);
            for(size_t i=0;i<projected.size();++i) projected[i]+=extra[i];
        }
        // An empty field bypasses both the object projection matrix and its bias.
        if(variable_object_aware && objects && !objects->empty()) add_object_projection(*objects,projected);
        projectionNorm.apply(projected,projected.data()); gelu(projected);
        const Vec *input=&projected;
        for(auto &m:memory) {m.forward(*input,scratch.gates); input=&m.h;}
        actor.apply(input->data(),logits.data()); critic.apply(input->data(),&value);
        const float maximum=*std::max_element(logits.begin(),logits.end());
        std::array<double,576> cdf;
        double total=0.;
        for(size_t i=0;i<cdf.size();++i) cdf[i]=total+=std::exp(double(logits[i])-maximum);
        auto selected=std::upper_bound(cdf.begin(),cdf.end(),quantile*(total/4294967296.))-cdf.begin();
        intervalLow=selected ? cdf[selected-1]/total : 0.;
        intervalHigh=cdf[std::min<size_t>(selected,cdf.size()-1)]/total;
        static constexpr auto masks=[] {
            std::array<unsigned,576> result{};
            size_t index=0;
            for(unsigned i=0;i<1024;++i) if(gru::legal(i)) result[index++]=i;
            return result;
        }();
        return size_t(selected)<masks.size() ? masks[selected] : 0;
    }
};
}
