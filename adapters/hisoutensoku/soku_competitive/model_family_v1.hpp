#pragma once
#include "policy.hpp"
#include <nlohmann/json.hpp>
#include <map>
#include <memory>

namespace competitive::family_v1 {
using Json=nlohmann::json;
using Bytes=std::vector<unsigned char>;
namespace fs=std::filesystem;
inline void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
inline bool is_sha(const std::string& s){return s.size()==64 && s.find_first_not_of("0123456789abcdef")==std::string::npos;}
inline std::array<unsigned char,32> sha(const unsigned char* data,std::size_t length){
    BCRYPT_ALG_HANDLE algorithm{};
    check(length<=UINT32_MAX && BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"SHA-256 unavailable");
    std::array<unsigned char,32> result{};
    const auto status=BCryptHash(algorithm,nullptr,0,const_cast<unsigned char*>(data),static_cast<ULONG>(length),result.data(),32);
    BCryptCloseAlgorithmProvider(algorithm,0);check(status>=0,"SHA-256 failed");
    return result;
}
inline std::string hex(const std::array<unsigned char,32>& digest){
    constexpr char alphabet[]="0123456789abcdef";
    std::string text;text.reserve(64);for(auto byte:digest){text+=alphabet[byte>>4];text+=alphabet[byte&15];}return text;
}
inline Bytes read(const fs::path& path,std::size_t max_bytes){
    std::ifstream file(path,std::ios::binary|std::ios::ate);
    check(bool(file),"Cannot open model family component");const auto n=file.tellg();
    check(n>0 && n<=std::streamoff(max_bytes),"Invalid model family component size");
    Bytes data(static_cast<std::size_t>(n));file.seekg(0);
    check(bool(file.read(reinterpret_cast<char*>(data.data()),n)),"Incomplete model family component");
    return data;
}
inline Bytes component(const fs::path& root,const Json& spec,const std::string& name,std::size_t byte_limit=max_image_bytes){
    check(spec.at("path")==name,"Invalid role or backbone path");
    check(fs::is_regular_file(root/fs::u8path(name)),"Required model component is missing");
    const fs::path relative=fs::relative(fs::canonical(root/fs::u8path(name)),fs::canonical(root));
    check(!relative.empty() && *relative.begin()!="..","Model component escapes family directory");
    auto bytes=read(root/fs::u8path(name),byte_limit);
    check(spec.at("bytes")==bytes.size() && spec.at("sha256")==hex(sha(bytes.data(),bytes.size())),"Model component hash or size mismatch");
    return bytes;
}
struct Bundle {
    std::string id,manifest_sha;
    std::map<unsigned,std::shared_ptr<const Model>> roles;
    Json inference; // Also resolved for older manifests that omit the descriptor.
};
inline Json inference_descriptor(const Header& h,const std::string& format){
    Json inputs=Json::array({{{"name","base"},{"dtype","float32"},{"shape",{26}},{"dynamic_axes",Json::array()},
        {"layout","self8,opponent8,self_held10"},{"normalization","fightlab_fusion::fighter_base"},
        {"mask","both_fighter_ids_required; physical key bits"}}});
    if(format!="FLCV301")
        inputs.push_back({{"name","fusion"},{"dtype","float32"},{"shape",{640}},{"dynamic_axes",Json::array()},
            {"layout","fightlab-fusion-v7"},{"normalization","fusion_features.hpp"},{"mask","per-channel source/slot flags"}});
    if(format=="FLCV705")
        inputs.push_back({{"name","objects"},{"dtype","soku_list::Frame"},{"shape",{"entries"}},
            {"dynamic_axes",{0}},{"layout","physical owners + same-tick fighter and skill evidence"},
            {"normalization","focus_slots.hpp,object_list_encoding.hpp"},{"mask","available,status,enumeration,camera,fighter/skill source"}});
    return {{"backend","native-soku-dense"},{"device","cpu"},{"quantization","none"},{"weight_dtype","float32_le"},
        {"inputs",inputs},{"entity_tokens",{{"count",2},{"width",h.width},{"blocks",h.blocks},{"heads",h.heads},
            {"condition","self and opponent role IDs"}}},
        {"extension_projection_width",format=="FLCV705"?606:format=="FLCV701"?640:0},
        {"fighter_context_width",format=="FLCV705"?49:0},
        {"memory",{{"kind","lstm"},{"hidden_shape",{h.layers,h.hidden}},{"cell_shape",{h.layers,h.hidden}},
            {"initial","zero per new session"},{"time","one recurrence per decision"}}},
        {"role",{{"key","game_id + character_id"},{"missing","reject"},{"actor_rows",576},{"value_rows",1},{"columns",h.hidden}}},
        {"outputs",{{"policy","576 legal-mask logits; softmax over physical vocabulary"},{"value","float32 scalar"},
            {"opponent","absent"},{"world","absent"}}},{"predictive_horizons",Json::array()},
        {"confidence","no calibrated prediction head"},{"unsupported_heads","reported absent; no runtime activation"}};
}
inline Bundle open_isolated(const fs::path& root,const Json& measured_runtime){
    const auto manifest=read(root/"manifest.json",1u<<20);
    const auto m=Json::parse(manifest.begin(),manifest.end());
    check(m.at("contract_version")=="fightlab-model-family-v1" && m.at("deployment_status")=="isolated","Unsupported model family ABI or deployment mode");
    const auto& runtime=m.at("runtime");
    check(runtime==measured_runtime && runtime.at("game_id")=="hisoutensoku" &&
          runtime.at("experience_schema")=="fightlab-dual-observed-v1" && !runtime.at("host_protocol").get<std::string>().empty(),
          "Model runtime binding differs from actual game/adapter/host/protocol");
    for(auto key:{"game_build_sha256","adapter_build_sha256","host_build_sha256"})
        check(is_sha(runtime.at(key).get<std::string>()),"Invalid runtime dependency hash");
    const auto& generation=m.at("generation");
    for(auto key:{"checkpoint_sha256","training_metadata_sha256","training_configuration_sha256"})
        check(is_sha(generation.at(key).get<std::string>()),"Invalid generation digest");
    const auto id=m.at("family_id").get<std::string>();
    check(!id.empty() && id.size()<=96 && std::isalnum(static_cast<unsigned char>(id.front())) &&
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==std::string::npos &&
        !generation.at("id").get<std::string>().empty() && !generation.at("training_format").get<std::string>().empty(),"Invalid model identity");
    const auto& capabilities=m.at("capabilities");
    check(capabilities.size()==8,"Unknown model family capability");
    for(auto name:{"temporal_encoding","policy","value","opponent_onset","opponent_action","world_model","tactical_options","adaptation"}){
        const std::string n=name;const bool present=n=="temporal_encoding" || n=="policy" || n=="value";
        check(capabilities.at(n)==Json{{"present",present},{"runtime_enabled",false}},"Unsupported model head or runtime enablement");
    }
    const auto& p=m.at("policy");const auto fmt=p.at("format").get<std::string>();
    check(fmt=="FLCV301" || fmt=="FLCV701" || fmt=="FLCV705","Unsupported model family policy layout");
    const auto protocol=p.at("observation_protocol").get<std::string>();
    check(is_sha(protocol) && p.at("action_count")==576 && p.at("base_width")==26 &&
        p.at("action_vocabulary")=="hisoutensoku-physical-576-v1" && p.at("time_unit")=="logical_game_update" &&
        p.at("seat_state")=="separate_session_per_physical_seat","Incompatible policy observation, clock, seat or action contract");
    std::vector<std::uint16_t> vocab;for(unsigned i=0;i<1024;++i)if(gru::legal(i))vocab.push_back(static_cast<std::uint16_t>(i));
    check(p.at("action_sha256")==hex(sha(reinterpret_cast<const unsigned char*>(vocab.data()),vocab.size()*2)),"Action vocabulary digest mismatch");
    const auto& arch=p.at("architecture");Header header{};
    std::memcpy(header.magic,fmt.data(),fmt.size());
    const auto axis=[&](const char* name,unsigned limit){
        const auto& v=arch.at(name);
        check(v.is_number_unsigned() && v.get<std::uint64_t>()>0 && v.get<std::uint64_t>()<=limit,"Invalid tensor dimension");
        return v.get<unsigned>();
    };
    header.width=axis("width",max_backbone_width);header.blocks=axis("blocks",4);header.heads=axis("heads",header.width);
    header.hidden=axis("hidden",max_recurrent_width);header.layers=axis("layers",4);
    check(supported_shape(header),"Attention heads must exactly divide the backbone width");
    const auto inference=inference_descriptor(header,fmt);
    if(m.contains("inference"))check(m.at("inference")==inference,"Unsupported inference tensor, mask, head or backend contract");
    const auto layout=tensor_layout(header,fmt=="FLCV705"?fightlab_fusion::focus::skill_width:
        fmt=="FLCV701"?FusionFeatures{}.size():0,fmt=="FLCV705"?fightlab_fusion::focus::context_size:0);
    check(layout.image_bytes()<=max_image_bytes,"Model architecture exceeds the native weight budget");
    for(unsigned i=0;i<32;++i)header.protocol[i]=static_cast<unsigned char>(std::stoul(protocol.substr(i*2,2),nullptr,16));
    const auto& base_spec=m.at("components").at("backbone");
    check(base_spec.at("bytes")==layout.before_role+layout.after_role,"Backbone byte extent differs from architecture");
    const auto backbone=component(root,base_spec,"backbone.bin",std::size_t(layout.before_role+layout.after_role));
    check(p.at("before_role_bytes").is_number_unsigned(),"Invalid nonintegral backbone cut");
    const auto before=p.at("before_role_bytes").get<std::size_t>();
    check(before==layout.before_role && p.at("action_head_bytes")==4ull*576*(header.hidden+1) &&
          p.at("role_bytes")==layout.role,"Invalid backbone cut or per-role tensor extent");
    Bundle out;out.manifest_sha=hex(sha(manifest.data(),manifest.size()));out.id=generation.at("checkpoint_sha256").get<std::string>();
    out.inference=inference;
    const auto& roles=m.at("roles");check(roles.is_object() && !roles.empty() && roles.size()<=20,"Invalid role table");
    std::shared_ptr<const Model> shared;
    for(auto it=roles.begin();it!=roles.end();++it){
        const auto& entry=it.value();
        check(entry.at("character_id").is_number_unsigned() && entry.at("character_id").get<std::uint64_t>()<20,"Invalid role ID");
        const auto role=entry.at("character_id").get<unsigned>();
        check(role<20 && it.key()==std::to_string(role) && entry.at("game_id")=="hisoutensoku","Invalid model role route");
        const auto trained=component(root,entry.at("component"),"roles/"+it.key()+".bin",std::size_t(layout.role));
        check(layout.role==trained.size(),"Invalid role module length");
        header.character=role;
        Bytes image;image.reserve(std::size_t(layout.image_bytes()));image.resize(sizeof(header));std::memcpy(image.data(),&header,sizeof(header));
        image.insert(image.end(),backbone.begin(),backbone.begin()+before);
        image.insert(image.end(),trained.begin(),trained.end());
        image.insert(image.end(),backbone.begin()+before,backbone.end());
        const auto trailer=sha(image.data(),image.size());image.insert(image.end(),trailer.begin(),trailer.end());
        std::shared_ptr<Model> model;
        if(!shared){
            model=std::make_shared<Model>();
            check(model->load_bytes(image.data(),image.size()) && model->file_sha256==entry.at("policy_sha256") &&
                std::size_t(model->actor.weights-model->weights.data())*4==before,"Reassembled model tensor layout or full actor hash mismatch");
            shared=model;
        }
        else {
            const auto digest=hex(sha(image.data(),image.size()));
            check(digest==entry.at("policy_sha256"),"Reassembled role hash mismatch");
            model=std::make_shared<Model>(shared->fresh_session());
            model->backbone_owner=shared;model->spec=header;model->file_sha256=digest;
            model->weights.resize(trained.size()/4);std::memcpy(model->weights.data(),trained.data(),trained.size());
            check(std::all_of(model->weights.begin(),model->weights.end(),[](float v){return std::isfinite(v);}),"Nonfinite role parameters");
            Reader role{model->weights.data(),model->weights.data()+model->weights.size()};
            model->actor=role.linear(576,header.hidden);model->critic=role.linear(1,header.hidden);
            check(role.at==role.end,"Trailing role parameters");
        }
        out.roles.emplace(role,std::move(model));
    }
    return out;
}
}
