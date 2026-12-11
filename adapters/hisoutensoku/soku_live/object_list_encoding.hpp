#pragma once
#include "object_list.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <istream>
#include <ostream>

namespace soku_list {
// Unbounded adapter list reduced for the fixed-width network. Each public
// projectile contributes exactly once, also when outside the four base slots.
// Buckets are owner x left/right x above/below x near/far, relative to the seat.
constexpr unsigned bins=16, channels=8, width=2+bins*channels;
using Encoding=std::array<float,width>;
inline Encoding encode(const Frame &f,const float *base,unsigned seat) {
    Encoding out{}; out[0]=float(f.header.available); out[1]=float(f.complete());
    const float x=base[1]*1280.f,y=base[2]*1000.f;
    for(const auto &r:f.entries) {
        const auto &e=r.object;
        if(r.status!=Status::measured || e.kind<1 || e.kind>3) continue;
        const float dx=e.x-x,dy=e.y-y,dist=std::hypot(dx,dy);
        const unsigned bin=8*(unsigned(e.owner)^seat)+4*unsigned(dx>=0)+2*unsigned(dy>=0)+unsigned(dist>192);
        float *p=out.data()+2+bin*channels;
        const float distance=dist/1280.f;
        if(!p[0] || distance<p[7]) p[7]=distance;
        p[0]+=1.f/32; p[1]+=float(e.kind==1 || e.kind==2)/32;
        p[2]+=float(e.grazable!=0)/32; p[3]+=float(e.unblockable!=0)/32;
        p[4]+=float(e.parked>=6)/32;
        p[5]+=float(e.age>1 && dx*e.vx+dy*e.vy<0)/32;
        p[6]+=float(e.age>1 && e.launched!=0)/32;
    }
    return out;
}
// Sparse word encoding keeps original instance IDs, flags and individual
// corners exactly. No game object count is used as a storage limit.
inline void write(std::ostream &out,const Frame &f) {
    out.write(reinterpret_cast<const char*>(&f.header),sizeof(Header));
    for(const auto &entry:f.entries) {
        std::array<std::uint32_t,sizeof(Entry)/4> words, values;
        std::array<std::uint8_t,(sizeof(Entry)/4+7)/8> mask{};
        std::memcpy(words.data(),&entry,sizeof(entry));
        unsigned n=0;
        for(unsigned i=0;i<words.size();++i) if(words[i]) {mask[i/8]|=std::uint8_t(1u<<(i%8));values[n++]=words[i];}
        out.write(reinterpret_cast<const char*>(mask.data()),mask.size());
        out.write(reinterpret_cast<const char*>(values.data()),n*4);
    }
    if(!out) throw std::runtime_error("Cannot write adapter object list");
}
inline Frame read(std::istream &in) {
    Frame f;
    if(!in.read(reinterpret_cast<char*>(&f.header),sizeof(Header))) throw std::runtime_error("Missing adapter list source header");
    const auto count=std::uint64_t(f.header.visited[0])+f.header.visited[1];
    for(std::uint64_t j=0;j<count;++j) {
        std::array<std::uint32_t,sizeof(Entry)/4> words{}, values;
        std::array<std::uint8_t,(sizeof(Entry)/4+7)/8> mask;
        if(!in.read(reinterpret_cast<char*>(mask.data()),mask.size()) || (mask.back()&0xf0))
            throw std::runtime_error("Invalid adapter list entry mask");
        unsigned n=0;
        for(auto b:mask) for(;b;b&=b-1) ++n;
        if(!in.read(reinterpret_cast<char*>(values.data()),n*4)) throw std::runtime_error("Truncated adapter list");
        n=0;
        for(unsigned i=0;i<words.size();++i) if(mask[i/8]&(1u<<(i%8))) words[i]=values[n++];
        Entry e; std::memcpy(&e,words.data(),sizeof(e)); f.entries.push_back(e);
    }
    if(!valid(f)) throw std::runtime_error("Invalid source counts in adapter object list");
    return f;
}
}
