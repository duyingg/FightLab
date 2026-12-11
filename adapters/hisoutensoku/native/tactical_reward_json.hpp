#pragma once
#include "tactical_reward.hpp"
#include <cmath>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>

namespace fightlab::tactical_reward {
using Json=nlohmann::json;
inline constexpr std::array<const char *,event_total> keys{
    "ring_out","charged_success","punished_charge","invulnerable_counter","clean_graze",
    "graze_conversion","projectile_opener_taken","guard_break_conversion","spell_thousands",
    "safe_border_escape","border_escape_caught","tech_caught","wakeup_hit_taken","recovery_punished",
    "projectile_cover_conversion"};
inline constexpr std::array<const char *,event_total> labels{
    u8"连段出圈",u8"蓄力择成功",u8"蓄力失败被反击",u8"被发动无敌招式打康",u8"擦弹后安全脱离",
    u8"擦弹后确认命中",u8"被弹幕起手",u8"破防后兑现",u8"符卡每千确认伤害",u8"回避结界脱困",
    u8"回避结界被抓",u8"受身被抓",u8"起身阶段被压中",u8"收招阶段被打",u8"弹幕压防后推进命中"};
inline constexpr std::array<const char *,5> mode_names{
    "legacy","tactical-v3","tactical-half-v3","outcome-v3","hp-potential-v3"};
inline constexpr char linear_version[]="soku-tactical-v4";
inline constexpr char linear_revision[]="linear-v4";
inline constexpr double health_per_10000=.12;
inline constexpr std::array<uint32_t,event_total> missing_bits{
    1u<<br::ring_out,1u<<br::charged_success,1u<<br::punished_charge,1u<<br::invulnerable_counter,
    0,0,1u<<br::projectile_opener,0,1u<<br::spell_damage,0,0,0,0,0,0};
inline bool measured(unsigned i,const Ledger &ledger) {
    return !((ledger.missing[0]|ledger.missing[1])&missing_bits[i]);
}

inline Mode read_mode(std::string_view name) {
    for (unsigned i=0;i<mode_names.size();++i)
        if (name==mode_names[i]) return static_cast<Mode>(i);
    throw std::runtime_error("Unknown battle reward mode: "+std::string(name));
}
using Weights=std::array<double,event_total>;
inline Weights default_weights() {
    Weights weights{};
    for (unsigned i=0;i<event_total;++i)
        weights[i]=std::round(std::abs(scoring[i].weight)*1000.)/1000.;
    return weights;
}
inline Weights read_weights(const Json &overrides) {
    if (!overrides.is_object()) throw std::runtime_error("Tactical weights must be an object");
    auto weights=default_weights();
    for (auto it=overrides.begin();it!=overrides.end();++it) {
        const auto key=std::find(keys.begin(),keys.end(),it.key());
        if (key==keys.end() || !it->is_number()) throw std::runtime_error("Invalid tactical weight: "+it.key());
        const auto weight=it->get<double>();
        if (!std::isfinite(weight) || weight<0)
            throw std::runtime_error("Tactical weights must be finite and nonnegative: "+it.key());
        weights[size_t(key-keys.begin())]=weight;
    }
    return weights;
}
inline Json write_weights(const Weights &weights) {
    auto result=Json::object();
    for (unsigned i=0;i<event_total;++i) result[keys[i]]=weights[i];
    return result;
}
constexpr double event_cap(unsigned i) { return int(scoring[i].limit*1000.+.5)/1000.; }
inline Json profile(Mode mode,const Weights &weights,bool linear=false) {
    if (linear)
        return {{"version",linear_version},{"mode",mode_names[unsigned(mode)]},{"weights",write_weights(weights)},
                {"scale",scale(mode)},{"gamma",1.0},{"health_per_10000",health_per_10000}};
    auto caps=Json::object();
    for (unsigned i=0;i<event_total;++i) caps[keys[i]]=event_cap(i);
    return {{"version",version},{"mode",mode_names[unsigned(mode)]},{"weights",write_weights(weights)},
            {"caps",std::move(caps)},{"scale",scale(mode)},{"gamma",1.0}};
}
inline double event_score(unsigned i,int count,const Weights &weights,bool linear=false) {
    const auto &rule=scoring[i];
    const double cap=event_cap(i);
    const auto raw=(rule.weight<0 ? -weights[i] : weights[i])*count;
    return linear?raw:std::clamp(raw,-cap,cap);
}
inline int count_for(const Ledger &ledger,unsigned i,int seat) {
    return seat ? ledger.totals[i] : -ledger.totals[i];
}
} // namespace fightlab::tactical_reward
