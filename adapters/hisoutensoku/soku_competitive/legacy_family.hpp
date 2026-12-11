#pragma once
#include "policy.hpp"
#include "model_family_v1.hpp"
#include <nlohmann/json.hpp>
#include <map>
#include <memory>
#include <set>

namespace competitive {
class LegacyGeneration {
    using Path=std::filesystem::path;
    std::map<unsigned,std::shared_ptr<const Model>> roles_;
    std::string id_;
    static bool digest(const std::string& text){
        return text.size()==64 && text.find_first_not_of("0123456789abcdef")==std::string::npos;
    }
    static std::string checkpoint(const Path& file,const Model& loaded){
        if(file.filename()!="policy.bin")return {};
        for(auto name:{"training.json","export.json"}){
            const auto path=file.parent_path()/name;
            if(!std::filesystem::exists(path))continue;
            std::ifstream input(path);
            const auto meta=nlohmann::json::parse(input);
            const bool role=meta.contains("shared_checkpoint_sha256");
            if(!role && !meta.contains("checkpoint_sha256"))continue;
            const auto expected=meta.value("actor_sha256",meta.value("policy_sha256",std::string{}));
            const auto generation=meta.at(role?"shared_checkpoint_sha256":"checkpoint_sha256").get<std::string>();
            if(meta.at("character").get<unsigned>()!=loaded.spec.character ||
               expected!=loaded.file_sha256 || !digest(generation))
                throw std::runtime_error("Legacy checkpoint metadata does not bind the exported character and weights");
            return generation;
        }
        return {};
    }
public:
    // v1 packages are explicitly isolated: only the evaluation host calls this constructor.
    LegacyGeneration(const Path& bundle,const nlohmann::json& measured_runtime){
        auto verified=family_v1::open_isolated(bundle,measured_runtime);
        id_=std::move(verified.id);roles_=std::move(verified.roles);manifest_sha_=std::move(verified.manifest_sha);
    }
    const std::string& manifest_sha() const noexcept {return manifest_sha_;}
    explicit LegacyGeneration(const std::vector<Path>& files){
        if(files.empty())throw std::invalid_argument("No legacy role export supplied");
        for(auto file:files){
            if(std::filesystem::is_directory(file)){
                if(std::filesystem::exists(file/"manifest.json"))throw std::runtime_error("Manifest packages require an explicit isolated backend and measured runtime binding");
                file/="policy.bin";
            }
            auto model=std::make_shared<Model>();
            if(!model->load(file))throw std::runtime_error("Invalid or unsupported legacy policy export: "+file.u8string());
            const auto checkpoint_id=checkpoint(file,*model);
            if(checkpoint_id.empty() && files.size()!=1)throw std::runtime_error("Unbound standalone actors cannot form a multi-role generation");
            const auto id=checkpoint_id.empty()?model->file_sha256:checkpoint_id;
            if(!id_.empty() && id_!=id)throw std::runtime_error("Legacy role exports come from different checkpoints");
            id_=id;
            if(!roles_.emplace(model->spec.character,model).second)throw std::runtime_error("Duplicate character in legacy generation");
        }
    }
    const std::string& id() const noexcept {return id_;}
    std::shared_ptr<const Model> route(std::string_view game,unsigned character) const {
        if(game!="hisoutensoku")throw std::invalid_argument("Unsupported game for legacy Soku weights");
        const auto found=roles_.find(character);
        if(found==roles_.end())throw std::invalid_argument("Missing character module in pinned legacy generation");
        return found->second;
    }
    unsigned only_role() const {
        if(roles_.size()!=1)throw std::logic_error("An explicit character route is required");
        return roles_.begin()->first;
    }
private:
    std::string manifest_sha_;
};

class LegacySeat {
    std::shared_ptr<const Model> owner_;
    Model actor_;
    unsigned seat_{};
    std::uint32_t rng_{};
public:
    LegacySeat(const LegacyGeneration& family,std::string_view game,unsigned role,unsigned seat,std::uint32_t seed)
        :LegacySeat(family.route(game,role),seat,seed){}
    LegacySeat(std::shared_ptr<const Model> verified,unsigned seat,std::uint32_t seed)
        :owner_(std::move(verified)),actor_(owner_?owner_->fresh_session():throw std::invalid_argument("Missing role module")),seat_(seat),rng_(seed){
        if(seat>1 || !seed)throw std::invalid_argument("Invalid inference seat or zero RNG seed");
    }
    LegacySeat(const LegacySeat&)=delete;
    LegacySeat& operator=(const LegacySeat&)=delete;
    const Model& actor() const noexcept {return actor_;}
    unsigned seat() const noexcept {return seat_;}
    struct Input {
        const Observation& obs;
        int round;
        const FusionFeatures* fusion{};
        const soku_list::Frame* objects{};
    };
    void preflight(const Input& in) const {
        if(in.obs[0]!=owner_->spec.character || in.obs[8]<0 || in.obs[8]>=20 || in.obs[8]!=std::floor(in.obs[8]) ||
           !std::all_of(in.obs.begin(),in.obs.end(),[](float v){return std::isfinite(v);}))
            throw std::invalid_argument("Missing or misrouted seat observation");
        if(actor_.fusion_aware && (!in.fusion || !std::all_of(in.fusion->begin(),in.fusion->end(),[](float v){return std::isfinite(v);}) ||
               (actor_.full_list && (!in.objects || !in.objects->header.available)) ||
               (actor_.fighter_states && !soku_fighters::acquired(in.objects->fighters)) ||
               (actor_.skill_context && !soku_skills::acquired(in.objects->skills))))
            throw std::invalid_argument("Incomplete fusion observation for selected legacy ABI");
        if(actor_.projectile_aware && !actor_.fusion_aware)throw std::invalid_argument("Use matching legacy projectile or combat input backend");
    }
    unsigned step(const Input& in){
        preflight(in);
        return advance(in);
    }
    using Batch=std::vector<std::pair<LegacySeat*,Input>>;
    static std::vector<unsigned> step_batch(const Batch& rows){
        std::set<LegacySeat*> contexts;
        for(auto& row:rows){
            if(!row.first || !contexts.insert(row.first).second)throw std::invalid_argument("Invalid or repeated context in inference batch");
            row.first->preflight(row.second);
        }
        std::vector<unsigned> out;out.reserve(rows.size());
        for(auto& row:rows)out.push_back(row.first->advance(row.second));
        return out;
    }
private:
    unsigned advance(const Input& in){
        actor_.begin_round(in.round);
        if(in.objects && actor_.full_list)actor_.observe_objects(*in.objects,in.obs.data(),seat_);
        const auto word=nextRandom(rng_);
        return actor_.fusion_aware?actor_.step(in.obs,word,*in.fusion):actor_.step(in.obs,word);
    }
};
}
