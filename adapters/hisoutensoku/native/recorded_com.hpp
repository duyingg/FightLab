#pragma once
#include "../../../framework/native/common.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace fightlab {
// Horizontal movement in the lookup table is relative to the opponent.
inline uint16_t orient_keys(uint16_t keys, bool mirror) {
    if (!mirror) return keys;
    return uint16_t((keys & ~12u) | ((keys & 4u) << 1) | ((keys & 8u) >> 1));
}
inline std::array<uint64_t,5> com_keys(const std::array<float,26> &view, uint16_t previous) {
    auto move = [&](int at) { return unsigned(std::clamp(int(std::lround(view[at]*1000)),0,1023)); };
    const bool mirror = view[9] < view[1];
    const unsigned distance = std::min(15u, unsigned(std::abs(view[9]-view[1])*16));
    const unsigned height = (view[2]>.01f) + 2u*(view[10]>.01f);
    const unsigned own = move(3), other = move(11);
    const uint64_t role = uint64_t(view[0]);
    const uint64_t base = role << 56;
    const uint64_t zone = (height << 4) | distance;
    const uint64_t state = zone | (uint64_t(own)<<6) | (uint64_t(other/10)<<16);
    const auto last=orient_keys(previous,mirror);
    return {base|(4ull<<48)|state|(uint64_t(last)<<24)|(uint64_t(std::clamp(int(view[4]*1000/4),0,63))<<34),
            base|(3ull<<48)|state|(uint64_t(last)<<24),
            base|(2ull<<48)|state, base|(1ull<<48)|zone|(uint64_t(own/10)<<6), base};
}
// One pre-action frame and its following original P2 input. Offsets are relative
// to the opposing fighter so a clip remains usable after switching stage sides.
struct ComSample {
    uint16_t own, opponent, age, distance, mask, previous;
    int16_t height_difference;
    uint8_t altitude, back_wall, spirit, previous_age, available, hp;
};
static_assert(sizeof(ComSample)==20);
inline constexpr unsigned com_clip_frames=16;
inline bool com_legal(unsigned k){ return k<1024 && (k&3)!=3 && (k&12)!=12; }
inline ComSample com_sample(const std::array<float,26> &v,uint16_t prev,unsigned age) {
    const bool reflected=v[9]<v[1];
    auto scaled=[](float x,float mul,long cap){return std::clamp(std::lround(x*mul),0L,cap);};
    ComSample s{};
    s.own=uint16_t(scaled(v[3],1000,1999)); s.opponent=uint16_t(scaled(v[11],1000,1999));
    s.age=uint16_t(scaled(v[4],1000,2000));
    s.distance=uint16_t(scaled(std::abs(v[1]-v[9]),1280,2000));
    s.height_difference=int16_t(std::clamp(std::lround((v[10]-v[2])*1000.f),-2000L,2000L));
    s.altitude=uint8_t(scaled(v[2],125,255));
    s.back_wall=uint8_t(scaled(reflected?1-v[1]:v[1],160,255));
    s.spirit=uint8_t(scaled(v[6],50,255)); s.hp=uint8_t(scaled(v[5],50,255));
    s.previous=orient_keys(prev,reflected); s.previous_age=uint8_t(std::min(age,255u));
    return s;
}
inline unsigned com_phase(unsigned action){
    if(action<50) return action<9 ? 0 : 1;
    if(action<150) return 2;
    if(action<180) return 3;
    if(action<300) return 4;
    if(action<400) return 5;
    if(action<500) return 6;
    return action<600?7:8;
}
inline unsigned com_zone(const ComSample &s){
    return unsigned(s.altitude>1)*16+std::min(15u,unsigned(s.distance)/80);
}
inline uint32_t com_bucket(const ComSample &s,unsigned level){
    const auto zone=com_zone(s);
    if(level==0) return (uint32_t(s.own)*9+com_phase(s.opponent))*32+zone;
    if(level==1) return (1u<<29) | ((com_phase(s.own)*9+com_phase(s.opponent))*32+zone);
    return (2u<<29) | (com_phase(s.own)*4+(zone%16)/4);
}
class RecordedCom {
    std::unordered_map<uint64_t,uint16_t> decisions;
    struct Role {
        std::vector<ComSample> frames;
        std::unordered_map<uint32_t,std::vector<uint32_t>> buckets;
    };
    std::array<Role,20> roster;
    bool temporal=false;
    std::string digest_;
    static unsigned distance(const ComSample &a,const ComSample &b) {
        const auto diff=[](int a,int b){return unsigned(std::abs(a-b));};
        return (a.own!=b.own?90u:0u)+(a.opponent!=b.opponent?32u:0u)+
               (com_phase(a.opponent)!=com_phase(b.opponent)?75u:0u)+
               diff(a.distance,b.distance)/3+diff(a.height_difference,b.height_difference)/4+
               diff(a.altitude,b.altitude)+diff(a.back_wall,b.back_wall)/2+
               std::min(35u,diff(a.age,b.age))+std::min(35u,diff(a.previous_age,b.previous_age))+
               diff(a.hp,b.hp)/4+diff(a.spirit,b.spirit)/3+
               ((a.previous&15)!=(b.previous&15)?10u:0u)+((a.previous>>4)!=(b.previous>>4)?8u:0u);
    }
public:
    struct Session {
        explicit Session(uint32_t seed):random(seed?seed:0x9e3779b9u){}
        void begin_round(int round) {
            if(round==current_round) return;
            current_round=round; left=held_age=0; last_mask=0;
        }
        uint32_t next_word(){random^=random<<13;random^=random>>17;random^=random<<5;return random;}
        uint32_t random, cursor=0, left=0, held_age=0;
        uint16_t last_mask=0;
        int current_round=-1;
        uint64_t selections=0,continued=0,attack_frames=0,frames=0;
    };
    explicit RecordedCom(const std::filesystem::path &path) {
        std::ifstream file(path,std::ios::binary);
        Sha256 digest;
        auto read_bytes = [&](void *dst, size_t size) {
            if(!file.read(static_cast<char*>(dst),size)) throw std::runtime_error("Truncated recorded opponent table");
            digest.append(dst,size);
        };
        auto read = [&](auto &v) { read_bytes(&v,sizeof(v)); };
        std::array<char,8> magic{}; uint32_t count{};
        read(magic);
        if(magic==std::array<char,8>{'F','L','C','O','M','0','0','2'}) {
            temporal=true;
            std::array<uint32_t,20> lengths{}; read(lengths);
            uint64_t total=0;
            for(auto n:lengths) total+=n;
            if(!file || !total || total>10000000 || std::filesystem::file_size(path)!=88+total*sizeof(ComSample))
                throw std::runtime_error("Invalid temporal COM table length");
            for(size_t id=0;id<roster.size();++id){
                auto &r=roster[id]; r.frames.resize(lengths[id]);
                read_bytes(r.frames.data(),lengths[id]*sizeof(ComSample));
                if(!file || r.frames.empty()) throw std::runtime_error("Incomplete temporal COM role");
                for(uint32_t i=0;i<r.frames.size();++i){
                    const auto &s=r.frames[i];
                    if(!s.available || s.available>com_clip_frames || s.available>r.frames.size()-i ||
                       !com_legal(s.mask) || !com_legal(s.previous))
                        throw std::runtime_error("Invalid temporal COM clip");
                    for(unsigned level=0;level<3;++level) r.buckets[com_bucket(s,level)].push_back(i);
                }
            }
            digest_=digest.finish();
            return;
        }
        read(count);
        if (!file || magic!=std::array<char,8>{'F','L','C','O','M','0','0','1'} ||
            count>5000000 || !count || std::filesystem::file_size(path)!=12ull+10ull*count)
            throw std::runtime_error("Invalid recorded opponent table");
        decisions.reserve(count);
        std::vector<char> contents(10ull*count);
        read_bytes(contents.data(),contents.size());
        for(uint32_t i=0;i<count;++i) {
            uint64_t key; uint16_t mask;
            std::memcpy(&key,contents.data()+10ull*i,8);
            std::memcpy(&mask,contents.data()+10ull*i+8,2);
            if(!file || key>>56>=20 || mask>=1024 || (mask&3)==3 || (mask&12)==12 ||
               !decisions.emplace(key,mask).second) throw std::runtime_error("Invalid recorded opponent entry");
        }
        digest_=digest.finish();
    }
    const std::string &image_sha256() const {return digest_;}
    bool supports(int role) const {
        return role>=0 && role<20 && (temporal?!roster[role].frames.empty():decisions.count(uint64_t(role)<<56)!=0);
    }
    const char *selection_method() const {return temporal?"state-conditioned original input sequences":"original input mode";}
    uint16_t action(const std::array<float,26> &view,uint16_t previous,Session &session) const {
        uint16_t mask{};
        if(temporal){
            const auto &role=roster.at(size_t(view[0]));
            const auto live=com_sample(view,previous,session.held_age);
            const auto *record=session.left ? &role.frames[session.cursor] : nullptr;
            // A hit, block, airborne transition or large spacing change invalidates the planned continuation.
            if(record && (com_phase(record->own)!=com_phase(live.own) ||
                    (record->altitude>1)!=(live.altitude>1) || std::abs(int(record->distance)-int(live.distance))>100))
                session.left=0;
            if(!session.left){
                const std::vector<uint32_t>* candidates=nullptr;
                for(unsigned level=0;level<3;++level){
                    auto it=role.buckets.find(com_bucket(live,level));
                    if(it!=role.buckets.end()){ candidates=&it->second; break; }
                }
                const uint32_t n=uint32_t(candidates?candidates->size():role.frames.size());
                const uint32_t work=std::min(24u,n);
                uint32_t best=0, cost=std::numeric_limits<unsigned>::max();
                // Randomness only breaks ties/selects among actual stock demonstrations.
                const uint32_t start=session.next_word()%n;
                for(uint32_t k=0;k<work;++k){
                    const uint32_t pos=(start+uint32_t(uint64_t(k)*n/work))%n;
                    const uint32_t i=candidates?(*candidates)[pos]:pos;
                    const auto score=distance(live,role.frames[i]);
                    if(score<cost){cost=score;best=i;}
                }
                session.cursor=best;session.left=role.frames[best].available;++session.selections;
            }else ++session.continued;
            mask=orient_keys(role.frames[session.cursor++].mask,view[9]<view[1]);
            --session.left;
        }else mask=legacy_action(view,previous);
        session.held_age=mask==session.last_mask?std::min(255u,session.held_age+1):1;
        session.last_mask=mask;++session.frames;
        if(mask&112) ++session.attack_frames;
        return mask;
    }
private:
    uint16_t legacy_action(const std::array<float,26> &view,uint16_t previous) const {
        for(auto key:com_keys(view,previous)) {
            auto it=decisions.find(key);
            if(it!=decisions.end()) return orient_keys(it->second,view[9]<view[1]);
        }
        throw std::runtime_error("Character missing from recorded opponent table");
    }
};
}
