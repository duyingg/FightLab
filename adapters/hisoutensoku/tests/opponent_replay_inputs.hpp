#pragma once
#include "perception/digital_controller.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <vector>

namespace replay_inputs {
using Controller=fightlab::perception::DigitalController<6>;
struct Label {unsigned held,applied;bool valid;};
struct Aligned {
    std::optional<std::size_t> raw_start;
    unsigned occurrences{};
};
struct PairStream {
    std::vector<unsigned> named,defender;
    PairStream(const std::filesystem::path &file,std::uint64_t offset,std::size_t count,int named_seat) {
        std::ifstream in(file,std::ios::binary);
        in.seekg(std::streamoff(offset));
        std::vector<std::uint32_t> pairs(count);
        if (!in.read(reinterpret_cast<char*>(pairs.data()),std::streamsize(count*4)))
            throw std::runtime_error("Short original REP physical input stream");
        named.reserve(count);defender.reserve(count);
        for (auto p:pairs) {named.push_back((p>>(16*named_seat))&0xffffu);defender.push_back((p>>(16*(1-named_seat)))&0xffffu);}
    }
    Aligned align(const std::vector<Label> &labels,std::size_t first,std::size_t end) const {
        std::vector<unsigned> held;
        for (auto i=first;i<end;++i) held.push_back(labels[i].held);
        auto from=named.begin();
        Aligned result;
        while (from!=named.end()) {
            auto it=std::search(from,named.end(),held.begin(),held.end());
            if (it==named.end()) break;
            auto at=std::size_t(it-named.begin());
            bool matches=at+held.size()<named.size();
            for (auto i=first;matches && i<end;++i) {
                const auto applied=named[at+i-first+1];
                matches=labels[i].valid ? labels[i].applied==applied
                                        : applied<1024 && !Controller::legal(applied);
            }
            if (matches) {
                if (++result.occurrences>1) {result.raw_start.reset();break;}
                result.raw_start=at;
            }
            from=it+1;
        }
        return result;
    }
};

// Canonical physical masks face right. At the decision, reflect horizontal bits once
// if the responding fighter faces left; the resulting absolute command lasts 4 ticks.
inline const std::vector<std::uint32_t> &commands() {
    static const std::vector<std::uint32_t> menu{0,1,2,4,5,6,8,9,10,16,32,64,128};
    return menu;
}
inline unsigned orient(unsigned mask,int facing) {
    if (facing==1) return mask;
    if (facing!=-1) throw std::runtime_error("Unknown fighter facing");
    return (mask&~12u)|((mask&4u)<<1)|((mask&8u)>>1);
}
inline std::optional<unsigned> command4(const PairStream &stream,std::size_t anchor,int facing) {
    if (facing!=1 && facing!=-1) return {};
    auto begin=stream.defender.begin()+anchor+1;
    if (!std::all_of(begin,begin+4,[&](auto v){return v==*begin;}) || !Controller::legal(*begin)) return {};
    const unsigned canonical=orient(*begin,facing);
    if (!std::binary_search(commands().begin(),commands().end(),canonical)) return {};
    if (orient(canonical,facing)!=*begin) throw std::runtime_error("Physical command does not round-trip");
    return canonical;
}
} // namespace replay_inputs
