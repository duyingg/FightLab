#pragma once
#include "model_family_v1.hpp"
#include "../../../framework/strategy/battle_model.hpp"

namespace competitive {
// Decoder of B's fightlab-cognition-heads-v1. It holds no mutable seat state.
// Both inference methods accept only the calling seat's last recurrent vector
// and explicit, hypothetical input tokens for the branch being evaluated.
class CognitionFamily {
    using Json=family_v1::Json;
    using Path=std::filesystem::path;
    struct Span {std::size_t first{};unsigned rows{},columns{};};
    Vec parameters_;
    std::map<std::string,Span> spans_;
    unsigned hidden_{};
    family_v1::Bundle native_;
    Json flags_,golden_;
    std::string abi_hash_;
    void append_embedding(Vec& out,unsigned token) const {
        family_v1::check(token<=576,"Invalid hypothetical control token");
        const auto first=spans_.at("cognition.controller.weight").first+token*12;
        out.insert(out.end(),parameters_.begin()+first,parameters_.begin()+first+12);
    }
    Vec linear(const std::string& name,const Vec& values) const {
        const auto& w=spans_.at(name+".weight");
        family_v1::check(values.size()==w.columns,"Invalid cognition head input width");
        const gru::Layer layer{w.rows,w.columns,parameters_.data()+w.first,parameters_.data()+spans_.at(name+".bias").first};
        Vec result(w.rows);layer.apply(values.data(),result.data());return result;
    }
    void check_hidden(const Vec& h) const {
        family_v1::check(h.size()==hidden_ && std::all_of(h.begin(),h.end(),[](float x){return std::isfinite(x);}),"Invalid seat recurrent state");
    }
public:
    struct Response {Vec onset_hazard_logits,public_action_logits,opponent_input_logits;};
    struct World {Vec mean_delta,log_scale;};
    static constexpr std::array<unsigned,3> horizons{1,4,8};
    CognitionFamily(const Path& root,const Json& measured_runtime){
        using namespace family_v1;
        const auto outer=read(root/"manifest.json",1u<<20);const auto m=Json::parse(outer.begin(),outer.end());
        abi_hash_=hex(sha(outer.data(),outer.size()));
        check(m.at("contract_version")=="fightlab-model-family-v2" && m.at("deployment_status")=="isolated","Unsupported cognition family version or mode");
        const auto nested=component(root,m.at("native_policy"),"native/manifest.json");
        const auto native_manifest=Json::parse(nested.begin(),nested.end());
        check(m.at("generation")==native_manifest.at("generation") && m.at("runtime")==measured_runtime &&
            m.at("runtime")==native_manifest.at("runtime"),"Nested actor and cognition bindings differ");
        native_=open_isolated(root/"native",measured_runtime);
        check(native_.manifest_sha==hex(sha(nested.data(),nested.size())),"Native family changed during cognition preflight");
        hidden_=native_.roles.begin()->second->spec.hidden;
        flags_=m.at("capabilities");check(flags_.size()==8,"Unknown cognition capabilities");
        for(auto name:{"temporal_encoding","policy","value","opponent_onset","opponent_action","world_model","tactical_options","adaptation"}){
            const std::string n=name;const bool present=n!="adaptation" && n!="tactical_options";
            check(flags_.at(n)==Json{{"present",present},{"runtime_enabled",false}},"Unsupported cognition activation or declared capability");
        }
        const auto& descriptor=m.at("cognition");
        check(descriptor.at("abi")=="fightlab-cognition-heads-v1" && descriptor.at("normalization")=="native-base26-explicit" &&
            descriptor.at("time_unit")=="logical_game_update" && descriptor.at("horizons")==horizons &&
            descriptor.at("units")==Json::array({"self_x","self_y","self_hp","self_spirit","opponent_x","opponent_y","opponent_hp","opponent_spirit"}),
            "Unsupported cognition coordinate system or time horizon");
        const auto bytes=component(root,descriptor.at("component"),"cognition.bin");
        const auto& dims=descriptor.at("tensors");std::size_t offset=0,index=0;
        auto tensor=[&](const std::string& name,unsigned rows,unsigned cols=0){
            const auto& entry=dims.at(index++);const auto shape=cols?Json::array({rows,cols}):Json::array({rows});
            const auto size=std::size_t(rows)*std::max(cols,1u)*sizeof(float);
            check(entry.at("tensor")==name && entry.at("shape")==shape && entry.at("offset")==offset &&
                entry.at("bytes")==size && offset+size<=bytes.size(),"Invalid cognition tensor name, shape or extent");
            spans_.emplace(name,Span{offset/4,rows,cols});offset+=size;
        };
        auto dense=[&](const std::string& name,unsigned rows,unsigned cols){tensor(name+".weight",rows,cols);tensor(name+".bias",rows);};
        tensor("cognition.controller.weight",577,12);
        dense("cognition.response_context",96,hidden_+12);dense("cognition.onset",4,96);dense("cognition.action",1024,96);
        dense("cognition.world_context",96,hidden_+195);dense("cognition.world_parameters",16,96);dense("opponent_head",73,hidden_);
        check(index==dims.size() && offset==bytes.size(),"Unexpected cognition tensors or trailing bytes");
        parameters_.resize(offset/4);std::memcpy(parameters_.data(),bytes.data(),offset);
        check(std::all_of(parameters_.begin(),parameters_.end(),[](float x){return std::isfinite(x);}),"Nonfinite cognition parameters");
        const auto vectors=component(root,m.at("golden"),"golden.json");golden_=Json::parse(vectors.begin(),vectors.end());
        check(golden_.at("contract_version")=="fightlab-cognition-golden-v1" && golden_.at("observation_profile")=="native-base26-explicit" &&
              golden_.at("checkpoint_sha256")==native_.id && golden_.at("policy_sha256")==actor(golden_.at("role").get<unsigned>())->file_sha256,
              "Wrong golden checkpoint, role or input profile");
    }
    const Json& golden() const noexcept {return golden_;}
    const std::string& manifest_sha() const noexcept {return abi_hash_;}
    const std::string& generation_id() const noexcept {return native_.id;}
    std::shared_ptr<const Model> actor(unsigned role) const {return native_.roles.at(role);}
    Response response(const Vec& hidden,unsigned own_token) const {
        check_hidden(hidden);family_v1::check(own_token<576,"Unknown candidate cannot condition an onset prediction");
        ActorPrecision precision;auto input=hidden;append_embedding(input,own_token);
        auto context=linear("cognition.response_context",input);gelu(context);
        return {linear("cognition.onset",context),linear("cognition.action",context),linear("opponent_head",hidden)};
    }
    World world(const Vec& hidden,const std::array<unsigned,16>& path,unsigned horizon) const {
        check_hidden(hidden);
        const auto which=std::find(horizons.begin(),horizons.end(),horizon);
        family_v1::check(which!=horizons.end(),"Unsupported world horizon");
        ActorPrecision precision;auto input=hidden;
        for(unsigned i=0;i<path.size();++i){
            family_v1::check(i<2*horizon?path[i]<576:path[i]==576,"Invalid or out-of-horizon hypothetical token");
            append_embedding(input,path[i]);
        }
        for(auto h:horizons)input.push_back(h==horizon?1.f:0.f);
        auto context=linear("cognition.world_context",input);gelu(context);
        const auto prediction=linear("cognition.world_parameters",context);
        World result{{prediction.begin(),prediction.begin()+8},{prediction.begin()+8,prediction.end()}};
        for(float& s:result.log_scale)s=std::clamp(s,-6.f,1.f);
        return result;
    }
    fightlab::strategy::BattleModelOutput planning_status() const {
        fightlab::strategy::BattleModelOutput out;out.provider="fightlab-model-family-v2/"+abi_hash_;out.generation=native_.id;
        auto status=[&](const std::string& name){
            const auto& f=flags_.at(name);return fightlab::strategy::BattleModelHead{f.at("present").get<bool>(),f.at("present").get<bool>(),{},f.at("runtime_enabled").get<bool>()};
        };
        out.policy_head=status("policy");out.value_head=status("value");out.onset_head=status("opponent_onset");
        // B exports realized action IDs and input logits. Neither declares
        // a distribution over the legal strategic reply phases in this query.
        out.reply_head={false,false,{},false};out.world_head=status("world_model");
        return out;
    }
};
}
