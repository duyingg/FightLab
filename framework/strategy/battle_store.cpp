#include "battle_store.hpp"
#include "battle_reasoning.hpp"
#include "immutable_record.hpp"
#include <algorithm>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string_view>

namespace fightlab::strategy {
namespace fs=std::filesystem;
namespace {
void require(bool condition) {if (!condition) throw std::runtime_error("invalid or damaged battle journal record");}
bool text_id(const std::string& s) {return s.find_first_not_of(" \t\r\n")!=std::string::npos;}
struct Writer {
    std::string bytes;
    void u(std::uint64_t n,unsigned width) {
        for (unsigned i=0;i<width;++i) {bytes.push_back(static_cast<char>(n&255u));n>>=8;}
    }
    void real(double x) {
        require(std::isfinite(x));
        std::uint64_t bits;
        static_assert(sizeof(double)==sizeof(bits) && std::numeric_limits<double>::is_iec559);
        std::memcpy(&bits,&x,sizeof(bits));u(bits,8);
    }
    void string(const std::string& s) {u(s.size(),8);bytes+=s;}
    void percept(const BattlePercept& p) {
        u(p.coarse,8);u(p.detail,8);
        for (double x : {p.distance,p.closing,p.height,p.self_hp,p.foe_hp,p.self_resource,p.foe_resource}) real(x);
        for (MoveId n : {p.self_phase,p.foe_phase,p.self_character,p.foe_character,p.self_action,p.foe_action}) u(n,4);
        u(p.motion_known | p.self_air<<1 | p.foe_air<<2 | p.self_corner<<3 | p.foe_corner<<4,1);
    }
    void extension(const BattlePercept& p){
        u(p.self_known,2);u(p.foe_known,2);
        u(unsigned(p.positions.has_value())|(unsigned(p.temporal_key.has_value())<<1)|
          (unsigned(p.self_action_frame.has_value())<<2)|(unsigned(p.foe_action_frame.has_value())<<3),1);
        if(p.positions)for(double coordinate:*p.positions)real(coordinate);
        if(p.temporal_key)u(*p.temporal_key,8);
        if(p.self_action_frame)u(*p.self_action_frame,4);
        if(p.foe_action_frame)u(*p.foe_action_frame,4);
    }
    void finish() {u(detail::record_checksum(bytes),8);}
};
struct Reader {
    std::string_view bytes;
    std::uint64_t u(unsigned width) {
        require(width<=bytes.size());
        std::uint64_t n=0;
        for (unsigned i=0;i<width;++i) n|=std::uint64_t(static_cast<unsigned char>(bytes[i]))<<(8*i);
        bytes.remove_prefix(width);return n;
    }
    double real() {
        auto bits=u(8);double x;std::memcpy(&x,&bits,sizeof(x));require(std::isfinite(x));return x;
    }
    std::string string() {
        const auto len=u(8);require(len<=bytes.size());
        const auto size=static_cast<std::size_t>(len);
        std::string s(bytes.substr(0,size));bytes.remove_prefix(size);return s;
    }
    BattlePercept percept() {
        BattlePercept p;p.coarse=u(8);p.detail=u(8);
        p.distance=real();p.closing=real();p.height=real();p.self_hp=real();p.foe_hp=real();
        p.self_resource=real();p.foe_resource=real();
        p.self_phase=static_cast<MoveId>(u(4));p.foe_phase=static_cast<MoveId>(u(4));
        p.self_character=static_cast<MoveId>(u(4));p.foe_character=static_cast<MoveId>(u(4));
        p.self_action=static_cast<MoveId>(u(4));p.foe_action=static_cast<MoveId>(u(4));
        const auto flags=u(1);require(flags<32);
        p.motion_known=flags&1;p.self_air=flags&2;p.foe_air=flags&4;p.self_corner=flags&8;p.foe_corner=flags&16;
        return p;
    }
    void extension(BattlePercept& p,bool clocks){
        p.self_known=static_cast<std::uint16_t>(u(2));p.foe_known=static_cast<std::uint16_t>(u(2));
        require(!(p.self_known&~battle_base_known) && !(p.foe_known&~battle_base_known));
        const auto flags=u(1);require(flags<(clocks?16u:4u));
        if(flags&1){std::array<double,4> coords;for(auto& coordinate:coords)coordinate=real();p.positions=coords;}
        if(flags&2)p.temporal_key=u(8);
        if(flags&4)p.self_action_frame=static_cast<std::uint32_t>(u(4));
        if(flags&8)p.foe_action_frame=static_cast<std::uint32_t>(u(4));
    }
};
std::string filename(const std::string& id) {
    std::ostringstream out;
    out<<"match-"<<std::hex<<std::setfill('0')<<std::setw(16)<<detail::record_checksum(id)<<".flbm";
    return out.str();
}
std::string contract(const std::string& schema,std::size_t window) {
    Writer out;out.bytes="FLBCTR02";out.string(schema);out.u(window,8);out.finish();return std::move(out.bytes);
}
void validate_row(const BattleExperience& row) {
    require(std::isfinite(row.utility) && row.utility>=-1. && row.utility<=1.);
    require(factual_battle_origin(row.origin));
    require(static_cast<unsigned>(row.contact)<=static_cast<unsigned>(ActionContact::whiff));
    require(row.onset.action ? row.onset.observed && row.onset.offset>0 : row.onset.offset==0);
    for (const auto* p : {&row.before,&row.after}) {
        require((!p->self_action_frame || battle_knows(p->self_known,BattleField::action_frame)) &&
                (!p->foe_action_frame || battle_knows(p->foe_known,BattleField::action_frame)));
        require(!(p->self_known&~battle_base_known) && !(p->foe_known&~battle_base_known));
        if(p->positions){
            require(battle_knows(p->self_known&p->foe_known,BattleField::position));
            for(double coordinate:*p->positions)require(std::isfinite(coordinate));
        }
        require(std::isfinite(p->distance) && p->distance>=0 && std::isfinite(p->closing) && std::isfinite(p->height));
        for (double x : {p->self_hp,p->foe_hp,p->self_resource,p->foe_resource}) require(x>=0. && x<=1.);
    }
}
bool extended(const BattlePercept& p){
    return p.positions || p.temporal_key || p.self_known!=battle_base_known || p.foe_known!=battle_base_known;
}
unsigned optional_bit(std::optional<bool> value){return !value?0u:*value?2u:1u;}
std::optional<bool> decode_bit(std::uint64_t value){require(value<3);if(!value)return {};return value==2;}
BattleMatch decode(const std::string& bytes,const std::string& schema,std::size_t horizon,bool legacy=false) {
    require(bytes.size()>=16);
    const std::string_view data=bytes;
    const auto payload=data.substr(0,data.size()-8);
    Reader footer{data.substr(payload.size())};
    const auto magic=payload.substr(0,8);
    const bool seats=magic=="FLBEXP05",v1=magic=="FLBEXP01",clocks=seats||magic=="FLBEXP04";
    const bool has_extensions=clocks || magic=="FLBEXP03";
    require(detail::record_checksum(payload)==footer.u(8) && (magic=="FLBEXP02" || has_extensions || (legacy && v1)));
    Reader in{payload.substr(8)};
    require(in.string()==schema);
    BattleMatch match;match.id=in.string();match.opponent_id=in.string();
    if(seats){
        const auto side=in.u(1);require(side<=1);match.controlled_seat=static_cast<BattleSeat>(side);
        match.self_player_id=in.string();require(match.self_player_id.empty()||text_id(match.self_player_id));
    }
    const auto count=in.u(8);
    constexpr std::size_t base_bytes=16 + 2*(16+7*8+6*4+1) + 8 + 8 + 1;
    const auto row_bytes=base_bytes+(v1?0:9)+(has_extensions?16:0);
    require(text_id(match.id) && (match.opponent_id.empty() || text_id(match.opponent_id)) && count<=in.bytes.size()/row_bytes);
    match.rows.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i=0;i<count;++i) {
        BattleExperience row;row.round=in.u(8);row.tick=in.u(8);row.before=in.percept();row.after=in.percept();
        row.command=static_cast<MoveId>(in.u(4));row.reply=static_cast<MoveId>(in.u(4));row.utility=in.real();
        const auto flags=in.u(1);require(flags<4);row.terminal=flags&1;row.sequence_start=flags&2;
        if(!v1){
            const auto onset=in.u(1),move=in.u(4),offset=in.u(4);
            require((onset==0 || onset==1 || onset==3) && offset<=horizon);
            row.onset.observed=onset!=0;
            if(onset==3)row.onset.action=static_cast<MoveId>(move);else require(move==0);
            row.onset.offset=static_cast<unsigned>(offset);
        }
        if(has_extensions){
            in.extension(row.before,clocks);in.extension(row.after,clocks);
            const auto n=in.u(4);require((n==0 || n==horizon) && n<=in.bytes.size()/4);
            row.applied_inputs.reserve(static_cast<std::size_t>(n));
            for(std::uint64_t j=0;j<n;++j)row.applied_inputs.push_back(static_cast<MoveId>(in.u(4)));
            const auto contact=in.u(1),status=in.u(1);
            require(contact<=static_cast<unsigned>(ActionContact::whiff) && (status&127)<96);
            row.contact=static_cast<ActionContact>(contact);row.cancel_before=decode_bit(status&3);
            row.cancel_after=decode_bit((status>>2)&3);row.escaped=(status&16)!=0;
            const auto acquisition=(status>>5)&3;
            row.origin=acquisition==2?BattleEvidenceOrigin::recorded:acquisition==1?BattleEvidenceOrigin::replay:BattleEvidenceOrigin::live;
            if(status&128){
                const auto measured=in.u(1);require(measured>0 && measured<8);
                if(measured&1)row.startup_updates=static_cast<unsigned>(in.u(4));
                if(measured&2)row.active_updates=static_cast<unsigned>(in.u(4));
                if(measured&4)row.recovery_updates=static_cast<unsigned>(in.u(4));
            }
        }
        if(seats){const auto side=in.u(1);require(side<=1);row.seat=static_cast<BattleSeat>(side);}
        validate_row(row);match.rows.push_back(std::move(row));
    }
    require(in.bytes.empty() && match.valid_seats());return match;
}
}

BattleJournal::BattleJournal(fs::path directory,std::string schema,std::size_t window_updates)
    : directory_(std::move(directory)),schema_(std::move(schema)),window_updates_(window_updates) {
    if (directory_.empty() || !text_id(schema_) || !window_updates_)
        throw std::invalid_argument("battle journal needs a directory, schema and observation horizon");
}
bool BattleJournal::commit(const BattleMatch& match) const {
    if (!text_id(match.id) || (!match.opponent_id.empty() && !text_id(match.opponent_id)) ||
        (!match.self_player_id.empty() && !text_id(match.self_player_id)) || !match.valid_seats())throw std::invalid_argument("invalid battle identities");
    const bool seats=match.controlled_seat.has_value();
    const bool clocks=seats || std::any_of(match.rows.begin(),match.rows.end(),[](const BattleExperience& row){
        return row.before.self_action_frame || row.before.foe_action_frame || row.after.self_action_frame || row.after.foe_action_frame;
    });
    const bool has_extensions=clocks || std::any_of(match.rows.begin(),match.rows.end(),[](const BattleExperience& row){
        return extended(row.before) || extended(row.after) || !row.applied_inputs.empty() ||
               row.contact!=ActionContact::unknown || row.cancel_before || row.cancel_after || row.escaped || row.origin!=BattleEvidenceOrigin::recorded ||
               row.startup_updates || row.active_updates || row.recovery_updates;
    });
    Writer out;out.bytes=seats?"FLBEXP05":clocks?"FLBEXP04":has_extensions?"FLBEXP03":"FLBEXP02";
    out.string(schema_);out.string(match.id);out.string(match.opponent_id);
    if(seats){out.u(static_cast<unsigned>(*match.controlled_seat),1);out.string(match.self_player_id);}
    out.u(match.rows.size(),8);
    for (const auto& row : match.rows) {
        validate_row(row);require(row.onset.offset<=window_updates_);
        out.u(row.round,8);out.u(row.tick,8);out.percept(row.before);out.percept(row.after);
        out.u(row.command,4);out.u(row.reply,4);out.real(row.utility);out.u(row.terminal | row.sequence_start<<1,1);
        out.u(row.onset.observed | row.onset.action.has_value()<<1,1);
        out.u(row.onset.action.value_or(0),4);out.u(row.onset.offset,4);
        if(has_extensions){
            require((row.applied_inputs.empty() || row.applied_inputs.size()==window_updates_) &&
                    row.applied_inputs.size()<=(std::numeric_limits<std::uint32_t>::max)());
            out.extension(row.before);out.extension(row.after);out.u(row.applied_inputs.size(),4);
            for(auto input:row.applied_inputs)out.u(input,4);
            out.u(static_cast<unsigned>(row.contact),1);
            const unsigned durations=unsigned(row.startup_updates.has_value())|(unsigned(row.active_updates.has_value())<<1)|
                                     (unsigned(row.recovery_updates.has_value())<<2);
            out.u(optional_bit(row.cancel_before)|(optional_bit(row.cancel_after)<<2)|(unsigned(row.escaped)<<4)|
                  ((row.origin==BattleEvidenceOrigin::recorded?2u:unsigned(row.origin==BattleEvidenceOrigin::replay))<<5)|
                  (unsigned(durations!=0)<<7),1);
            if(durations){
                out.u(durations,1);
                for(auto duration:{row.startup_updates,row.active_updates,row.recovery_updates})if(duration)out.u(*duration,4);
            }
        }
        if(seats)out.u(static_cast<unsigned>(*row.seat),1);
    }
    out.finish();
    fs::create_directories(directory_);
    detail::publish_immutable_record(directory_/"battle-contract.bin",contract(schema_,window_updates_));
    return detail::publish_immutable_record(directory_/filename(match.id),out.bytes);
}
std::size_t BattleJournal::restore(BattleReasoner& reasoner) const {
    if (reasoner.window_updates()!=window_updates_) throw std::invalid_argument("battle journal and model horizons differ");
    reasoner.bind_schema(schema_);
    if (!fs::exists(directory_)) return 0;
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(directory_))
        if (entry.path().extension()==".flbm") files.push_back(entry.path());
    const auto header=directory_/"battle-contract.bin";
    if (files.empty() && !fs::exists(header)) return 0;
    require(detail::read_immutable_record(header)==contract(schema_,window_updates_));
    std::sort(files.begin(),files.end());
    auto read=[&](const fs::path& path){
        auto match=decode(detail::read_immutable_record(path),schema_,window_updates_);
        require(path.filename()==filename(match.id));return match;
    };
    // No partially imported disk snapshot if the final record has a corrupted checksum.
    for(const auto& path:files)read(path);
    std::size_t added=0;
    for (const auto& path : files) {
        if (reasoner.observe_match(read(path),true)) ++added;
    }
    return added;
}
std::size_t BattleJournal::import_legacy(const fs::path& source,const std::string& source_schema,std::size_t horizon,
                                        std::optional<BattleEvidenceOrigin> acquisition) const {
    if(!text_id(source_schema) || (acquisition && !factual_battle_origin(*acquisition)) ||
       horizon!=window_updates_ || fs::weakly_canonical(source)==fs::weakly_canonical(directory_))
        throw std::invalid_argument("legacy import needs a distinct destination and the original observation horizon");
    Writer header;header.bytes="FLBCTR01";header.string(source_schema);header.finish();
    require(detail::read_immutable_record(source/"battle-contract.bin")==header.bytes);
    std::vector<fs::path> files;
    for(const auto& entry:fs::directory_iterator(source))if(entry.path().extension()==".flbm")files.push_back(entry.path());
    std::sort(files.begin(),files.end());
    auto read=[&](const fs::path& path){
        auto match=decode(detail::read_immutable_record(path),source_schema,horizon,true);
        if(acquisition)for(auto& row:match.rows)if(row.origin==BattleEvidenceOrigin::recorded)row.origin=*acquisition;
        require(path.filename()==filename(match.id));return match;
    };
    for(const auto& path:files)read(path);
    std::size_t published=0;for(const auto& path:files)published+=commit(read(path));return published;
}
} // namespace fightlab::strategy
