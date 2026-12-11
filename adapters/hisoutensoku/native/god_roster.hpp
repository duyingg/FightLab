#pragma once
#include "../../../framework/native/common.hpp"
#include <map>
#include <nlohmann/json.hpp>

namespace fightlab::god {
struct Package {
    std::filesystem::path scripts,bridge;
    std::string digest;
};
inline Package freeze(const std::filesystem::path &source, bool battle_rewards = false, bool tactical = false) {
    namespace fs=std::filesystem;
    const auto product=workspace_root()/"workspace/competitive-native";
    Package pack;
    const auto bridge=native_runtime_file(tactical ? "tactical-bridge/SokuGod.dll" :
                               battle_rewards ? "reward-bridge/SokuGod.dll" : "god-bridge/SokuGod.dll");
    const auto bridge_hash=sha256_file(bridge);
    std::map<std::string,std::string> files;
    for(const auto &e:fs::directory_iterator(source)){
        const auto ext=e.path().extension().string();
        if(e.is_regular_file() && (ext==".ai"||ext==".lua"||ext==".txt"||ext==".ini"))
            files.emplace(e.path().filename().u8string(),sha256_file(e.path()));
    }
    if(!files.count("all_stand_by.ai")) throw std::runtime_error("Missing God AI all_stand_by.ai in "+source.u8string());
    pack.digest=sha256(nlohmann::json::array({bridge_hash,files}).dump());
    const auto dest=product/"god-packages"/pack.digest;
    fs::create_directories(dest);
    auto pin=[&](const fs::path &from,const fs::path &to,const std::string &hash){
        if(!fs::exists(to)){
            auto tmp=to;tmp+=L".pending-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetCurrentThreadId());
            fs::copy_file(from,tmp,fs::copy_options::overwrite_existing);
            if(sha256_file(tmp)!=hash){fs::remove(tmp);throw std::runtime_error("God AI changed during snapshot");}
            std::error_code ec;fs::rename(tmp,to,ec);
            if(ec){fs::remove(tmp);if(!fs::exists(to))throw fs::filesystem_error("Cannot publish God AI package file",to,ec);}
        }
        if(sha256_file(to)!=hash)throw std::runtime_error("Frozen God AI file changed: "+to.u8string());
    };
    pack.scripts=dest/"script";fs::create_directories(pack.scripts);
    for(const auto &f:files){auto name=fs::u8path(f.first);pin(source/name,pack.scripts/name,f.second);}
    pack.bridge=dest/"SokuGod.dll";pin(bridge,pack.bridge,bridge_hash);
    return pack;
}
}
