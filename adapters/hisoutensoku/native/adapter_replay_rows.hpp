#pragma once
#include <array>
#include <cstdint>
#include <istream>
#include <ostream>
#include <stdexcept>
#include "../soku_live/fusion_features.hpp"
#include "../soku_live/object_list_encoding.hpp"

namespace fightlab::adapter_replay {
inline constexpr char magic[8] = "FLSREP7";
inline constexpr char list_magic[8] = "FLSREP8";
inline constexpr char fighter_magic[8] = "FLSREP9";
inline constexpr char skill_magic[8] = {'F','L','S','R','E','P','1','0'};
struct Row {
    std::uint32_t round{}, tick{};
    std::uint16_t action{}; // SURE class index (0..575) when valid; decoded once at the learner boundary.
    std::uint8_t valid{};
    soku_sure::Base base{};
    fightlab_fusion::Features extension{};
    soku_list::Frame objects;
};
// Histories and whole-geometry masks frequently contain zeros in original replay captures.
// Store only present float values, retaining their exact IEEE representations.
using Presence = std::array<std::uint8_t, fightlab_fusion::width / 8>;
inline void write(std::ostream &out, const Row &row,bool with_list=false,bool with_fighters=false,bool with_skills=false) {
    auto emit = [&](const auto &value) { out.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
    emit(row.round); emit(row.tick); emit(row.action); emit(row.valid); emit(row.base);
    Presence present{};
    for (size_t i = 0; i < row.extension.size(); ++i)
        if (row.extension[i] != 0) present[i/8] |= std::uint8_t(1u << (i%8));
    emit(present);
    for (float value : row.extension) if (value != 0) emit(value);
    if(with_list) soku_list::write(out,row.objects);
    if(with_fighters) soku_fighters::write(out,row.objects.fighters);
    if(with_skills) soku_skills::write(out,row.objects.skills);
    if (!out) throw std::runtime_error("Cannot write adapter demonstration");
}
inline Row read(std::istream &in,bool with_list=false,bool with_fighters=false,bool with_skills=false) {
    auto get = [&](auto &value) { in.read(reinterpret_cast<char*>(&value), sizeof(value)); };
    Row row;
    get(row.round); get(row.tick); get(row.action); get(row.valid); get(row.base);
    Presence present{};
    get(present);
    // The wire payload already packs all present floats consecutively.
    // One stream read per row avoids a stream sentry for every nonzero feature.
    unsigned count=0;
    for(auto bits:present) for(;bits;bits &= bits-1) ++count;
    std::array<float, fightlab_fusion::width> packed;
    in.read(reinterpret_cast<char*>(packed.data()),count*sizeof(float));
    if (!in) throw std::runtime_error("Short adapter demonstration");
    unsigned cursor=0;
    for(size_t byte=0;byte<present.size();++byte){
        if(!present[byte])continue;
        for(unsigned bit=0;bit<8;++bit)
            if(present[byte] & (1u<<bit))row.extension[byte*8+bit]=packed[cursor++];
    }
    if (!in || row.valid > 1 || row.action >= 576) throw std::runtime_error("Invalid adapter demonstration");
    if(with_list) row.objects=soku_list::read(in);
    if(with_fighters) row.objects.fighters=soku_fighters::read(in);
    if(with_skills) row.objects.skills=soku_skills::read(in);
    return row;
}
}
