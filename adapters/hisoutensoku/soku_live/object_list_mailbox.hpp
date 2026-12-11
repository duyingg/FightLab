#pragma once
#include "object_list.hpp"
#include "fusion_features.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

namespace soku_list {
// Keep the older raw-object transport available to game hosts that predate
// the variable-length policy. A separate page carries the exact policy rows.
class PolicyRowsMailbox {
    using Rows = fightlab_fusion::ObjectRow;
    struct Control {
        std::uint64_t update;
        std::uint32_t counts[2], generation, published;
    };
    HANDLE control_map{}, payload_map{};
    Control *control{};
    Rows *payload{};
    std::size_t capacity{};
    std::uint32_t generation{};
    std::string name;
    void release() {
        if (payload) UnmapViewOfFile(payload);
        if (payload_map) CloseHandle(payload_map);
        payload = nullptr;
        payload_map = nullptr;
        capacity = 0;
    }
    void map(std::uint32_t next, std::size_t bytes, bool write) {
        release();
        const auto path = name + "-" + std::to_string(next);
        const auto size = std::uint64_t(bytes);
        payload_map = write ? CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                 DWORD(size >> 32), DWORD(size), path.c_str()) : OpenFileMappingA(FILE_MAP_READ, FALSE, path.c_str());
        payload = payload_map ? static_cast<Rows *>(MapViewOfFile(payload_map, write ? FILE_MAP_WRITE : FILE_MAP_READ,
                                                                  0, 0, bytes)) : nullptr;
        if (!payload) throw std::runtime_error("Cannot map the policy projectile rows");
        capacity = bytes;
        generation = next;
    }
public:
    using Seats = std::array<fightlab_fusion::ObjectRows, 2>;
    ~PolicyRowsMailbox() {
        release();
        if (control) UnmapViewOfFile(control);
        if (control_map) CloseHandle(control_map);
    }
    void open(const std::string &token, bool create) {
        name = "Local\\FightLabPolicyRows1-" + token;
        control_map = create ? CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                         sizeof(Control), name.c_str()) : OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
        if (control_map) control = static_cast<Control *>(MapViewOfFile(control_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Control)));
        if ((create || control_map) && !control) throw std::runtime_error("Cannot map the policy projectile clock");
    }
    bool available() const { return control != nullptr; }
    void publish(std::uint64_t update, const Seats &seats) {
        if (!control) return;
        const auto left = seats[0].size(), right = seats[1].size();
        if (left > UINT32_MAX || right > UINT32_MAX || left > SIZE_MAX / sizeof(Rows) ||
            right > SIZE_MAX / sizeof(Rows) - left) throw std::runtime_error("Policy projectile rows exceed addressable memory");
        const auto bytes = (left + right) * sizeof(Rows);
        if (bytes > capacity) map(generation + 1, bytes, true);
        if (left) std::memcpy(payload, seats[0].data(), left * sizeof(Rows));
        if (right) std::memcpy(payload + left, seats[1].data(), right * sizeof(Rows));
        *control = {update, {std::uint32_t(left), std::uint32_t(right)}, generation, 1};
        MemoryBarrier();
    }
    bool read(std::uint64_t update, Seats &out) {
        if (!control || !control->published) return false;
        MemoryBarrier();
        const auto left = std::size_t(control->counts[0]), right = std::size_t(control->counts[1]);
        if (control->update != update || left > SIZE_MAX / sizeof(Rows) ||
            right > SIZE_MAX / sizeof(Rows) - left)
            throw std::runtime_error("Policy projectile rows disagree with the decision clock");
        const auto bytes = (left + right) * sizeof(Rows);
        if (bytes && (generation != control->generation || bytes > capacity))
            map(control->generation, bytes, false);
        out[0].clear();
        out[1].clear();
        if (left) out[0].assign(payload, payload + left);
        if (right) out[1].assign(payload + left, payload + left + right);
        return true;
    }
};

// Single writer, one published frame per synchronised game decision. The
// ordinary frame handshake prevents overwriting a frame before consumption.
class Mailbox {
    struct Control {
        std::uint64_t update;
        Header header;
        std::uint32_t count, generation;
    };
    template<class States> struct Packet { std::uint64_t update; std::uint32_t published; States states; };
    using FighterPacket=Packet<soku_fighters::Pair>;
    using SkillPacket=Packet<soku_skills::Pair>;
    SkillPacket *skills{};
    HANDLE skill_map{};
    template<class T> static T *open_packet(const std::string &name,bool create,HANDLE &handle) {
        handle=create ? CreateFileMappingA(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(T),name.c_str()) :
                        OpenFileMappingA(FILE_MAP_ALL_ACCESS,FALSE,name.c_str());
        auto *packet=handle ? static_cast<T*>(MapViewOfFile(handle,FILE_MAP_ALL_ACCESS,0,0,sizeof(T))) : nullptr;
        if((create || handle) && !packet) throw std::runtime_error("Cannot map actor observations");
        return packet;
    }
    HANDLE fighter_map{}, control_map{}, payload_map{};
    FighterPacket *fighters{};
    Control *control{};
    Entry *payload{};
    std::size_t capacity{};
    std::uint32_t generation{};
    std::string name;
    void release_payload() {
        if(payload) UnmapViewOfFile(payload);
        if(payload_map) CloseHandle(payload_map);
        payload=nullptr; payload_map=nullptr; capacity=0;
    }
    void page(std::uint32_t gen,std::size_t bytes,bool create) {
        release_payload();
        auto path=name+"-"+std::to_string(gen);
        const auto n=std::uint64_t(bytes);
        payload_map=create ? CreateFileMappingA(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,DWORD(n>>32),DWORD(n),path.c_str()) :
            OpenFileMappingA(FILE_MAP_READ,FALSE,path.c_str());
        if(!payload_map || !(payload=static_cast<Entry*>(MapViewOfFile(payload_map,create?FILE_MAP_WRITE:FILE_MAP_READ,0,0,0))))
            throw std::runtime_error("Cannot map the adapter object list");
        generation=gen; capacity=bytes;
    }
public:
    Mailbox()=default;
    Mailbox(const Mailbox &)=delete;
    Mailbox &operator=(const Mailbox &)=delete;
    ~Mailbox() {
        release_payload();
        if(skills) UnmapViewOfFile(skills);
        if(skill_map) CloseHandle(skill_map);
        if(fighters) UnmapViewOfFile(fighters);
        if(fighter_map) CloseHandle(fighter_map);
        if(control) UnmapViewOfFile(control);
        if(control_map) CloseHandle(control_map);
    }
    bool open(const std::string &token,bool create) {
        name="Local\\FightLabObjectList1-"+token;
        control_map=create ? CreateFileMappingA(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Control),name.c_str()) :
            OpenFileMappingA(FILE_MAP_ALL_ACCESS,FALSE,name.c_str());
        if (!control_map) return false;
        control=static_cast<Control*>(MapViewOfFile(control_map,FILE_MAP_ALL_ACCESS,0,0,sizeof(Control)));
        const auto fighter_name="Local\\FightLabFighters1-"+token;
        fighters=open_packet<FighterPacket>(fighter_name,create,fighter_map);
        skills=open_packet<SkillPacket>("Local\\FightLabSkills1-"+token,create,skill_map);
        return control!=nullptr;
    }
    void publish(std::uint64_t update,const Frame &f) {
        if(!control) return; // Older host did not request the extension.
        const auto count=f.entries.size();
        if(count>UINT32_MAX || count>SIZE_MAX/sizeof(Entry)) throw std::runtime_error("Object list exceeds addressable memory");
        const auto bytes=count*sizeof(Entry);
        if(bytes>capacity) page(generation+1,std::max(bytes,capacity<=SIZE_MAX/2 ? capacity*2 : capacity),true);
        if(bytes) std::memcpy(payload,f.entries.data(),bytes);
        if(skills) { skills->states=f.skills; skills->update=update; skills->published=1; }
        if(fighters) { fighters->states=f.fighters; fighters->update=update; fighters->published=1; }
        control->header=f.header; control->count=std::uint32_t(count); control->generation=generation;
        control->update=update;
        MemoryBarrier();
    }
    void read(std::uint64_t update,Frame &out) {
        out.header={}; out.entries.clear(); out.fighters={}; out.skills={};
        if(!control || !control->header.available) return;
        MemoryBarrier();
        if(control->update!=update || control->count>SIZE_MAX/sizeof(Entry))
            throw std::runtime_error("Adapter object list clock or length mismatch");
        const auto bytes=size_t(control->count)*sizeof(Entry);
        if(bytes && generation!=control->generation) page(control->generation,bytes,false);
        if(skills && skills->published) {
            if(skills->update!=update) throw std::runtime_error("Skill map clock mismatch");
            out.skills=skills->states;
        }
        if(fighters && fighters->published) {
            if(fighters->update!=update) throw std::runtime_error("Fighter state frame clock mismatch");
            out.fighters=fighters->states;
        }
        out.header=control->header;
        if(bytes) out.entries.assign(payload,payload+control->count);
        if(!valid(out)) throw std::runtime_error("Incomplete adapter object list packet");
    }
};
}
