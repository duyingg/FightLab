// Convert two independently measured lanes through the live game's public mapping.
#include "../strategy/battle_observation.hpp"
#include "../native/adapter_replay_rows.hpp"
#include "strategy/battle_trajectory.hpp"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstring>

namespace rep=fightlab::adapter_replay;
namespace s=fightlab::strategy;
namespace game=fightlab::hisoutensoku;
namespace f=fightlab_fusion;
using Json=nlohmann::json;
namespace fs=std::filesystem;
static_assert(sizeof(float)==4);

struct Lane {
    std::ifstream stream;
    bool rich;
    explicit Lane(const fs::path& path):stream(path,std::ios::binary) {
        char magic[8];
        if(!stream.read(magic,8))throw std::runtime_error("missing replay capture header");
        rich=!std::memcmp(magic,rep::skill_magic,8);
        if(!rich && std::memcmp(magic,"FLBASE26",8))throw std::runtime_error("unsupported replay capture layout");
    }
    rep::Row next(){
        if(rich)return rep::read(stream,true,true,true);
        rep::Row row;
        stream.read(reinterpret_cast<char*>(&row.round),sizeof(row.round));
        stream.read(reinterpret_cast<char*>(&row.tick),sizeof(row.tick));
        stream.read(reinterpret_cast<char*>(row.base.data()),sizeof(row.base));
        if(!stream)throw std::runtime_error("short base-only replay row");
        return row;
    }
};

struct Counts {
    std::uint64_t frames{},known_fields{},overflow_frames{},omitted_objects{},omitted_touching{},omitted_projected{};
    std::uint64_t touching_alarm_changes{},projected_alarm_changes{},incomplete_lists{},visible_entities{},tracked{},invalid_spirit{};
    std::uint64_t runtime_hurt_known{},exposed_shot_invulnerability{};
    unsigned peak{};
    void observe(const rep::Row& row,const s::BattleFrame& view,bool rich) {
        ++frames;
        if(!s::battle_knows(view.self.known,s::BattleField::resource))++invalid_spirit;
        if(!rich)return;
        const auto& inventory=view.public_view->entities();
        if(inventory.extent.coverage!=s::BattleCoverage::complete)++incomplete_lists;
        visible_entities+=inventory.items.size();
        for(const auto& e:inventory.items)tracked+=e.track.has_value();
        const auto& actor=view.public_view->self();
        runtime_hurt_known+=actor.hurts.extent.coverage==s::BattleCoverage::complete;
        for(const auto& flag:actor.constraints)exposed_shot_invulnerability+=flag.kind==s::BattleConstraintKind::projectile_invulnerable;
        const auto& raw=row.extension;
        if(raw[f::field_known]!=1)return;
        ++known_fields;
        const auto n=unsigned(std::lround(32*raw[f::enemy_projectiles]));
        peak=std::max(peak,n);
        if(n<=f::projectile_slots)return;
        ++overflow_frames;omitted_objects+=n-f::projectile_slots;
        // Same original quadrilateral/24-update geometric queries for every object and the selected four.
        if(raw[f::own_geometry_known]!=1)return;
        const auto touching=std::lround(32*raw[f::enemy_current]),projected=std::lround(32*raw[f::enemy_swept]);
        long kept_touching=0,kept_projected=0;
        for(unsigned i=0;i<f::projectile_slots;++i){
            const auto* slot=raw.data()+f::projectiles+i*f::projectile_stride;
            if(slot[f::present]==1){kept_touching+=slot[f::overlap]==1;kept_projected+=slot[f::swept]==1;}
        }
        if(touching<kept_touching || projected<kept_projected)throw std::runtime_error("inconsistent top-four threat counts");
        omitted_touching+=touching-kept_touching;omitted_projected+=projected-kept_projected;
        touching_alarm_changes+=touching>0 && !kept_touching;
        projected_alarm_changes+=projected>0 && !kept_projected;
    }
    Json json() const {
        return {{"observations",frames},{"known_field_frames",known_fields},{"overflow_frames",overflow_frames},
                {"omitted_projectile_instances",omitted_objects},{"peak_enemy_projectiles",peak},
                {"omitted_touching_instances",omitted_touching},{"omitted_24_update_sweep_instances",omitted_projected},
                {"touch_alarm_changed",touching_alarm_changes},{"sweep_alarm_changed",projected_alarm_changes},
                {"incomplete_public_entity_sets",incomplete_lists},{"public_entity_instances",visible_entities},
                {"public_entity_instances_with_track",tracked},{"invalid_spirit_observations",invalid_spirit},
                {"frames_with_known_hurt_regions",runtime_hurt_known},{"frames_with_projectile_invulnerability_readback",exposed_shot_invulnerability}};
    }
};

int main(int argc,char** argv) {
    try {
        if(argc!=6)throw std::runtime_error("usage: project-replay MATCH_SHA256 P1_FILE P2_FILE OUTPUT_JSONL COUNTS_JSON");
        std::string id=argv[1];
        if(id.size()!=64 || id.find_first_not_of("0123456789abcdef")!=std::string::npos)
            throw std::runtime_error("expected original REP SHA256");
        std::array<Lane,2> lanes{Lane(fs::u8path(argv[2])),Lane(fs::u8path(argv[3]))};
        if(lanes[0].rich!=lanes[1].rich)throw std::runtime_error("different acquisition layouts");
        const bool rich=lanes[0].rich;
        const std::string source=rich?"FLSREP10-stock-1.10a-public-v2":"parquet-26-stock-1.10a-hud-v2";
        std::ofstream output(fs::u8path(argv[4]),std::ios::binary);
        s::BattleTrajectoryWriter writer(output,id);
        s::BattleTrajectoryRecorder recorder(id);
        std::array<Counts,2> counts{};
        std::uint64_t updates=0;
        const auto hud=static_cast<std::uint16_t>(s::BattleField::hp)|static_cast<std::uint16_t>(s::BattleField::resource)|
            static_cast<std::uint16_t>(s::BattleField::character);
        while(lanes[0].stream.peek()!=std::char_traits<char>::eof()){
            const std::array<rep::Row,2> rows{lanes[0].next(),lanes[1].next()};
            if(rows[0].round!=rows[1].round || rows[0].tick!=rows[1].tick)throw std::runtime_error("seat clocks differ");
            for(unsigned i=0;i<16;++i)
                if(rows[0].base[i]!=rows[1].base[(i+8)%16])throw std::runtime_error("independent seats disagree on world fields");
            for(unsigned i=0;i<2;++i){
                const auto& row=rows[i];const auto seat=static_cast<s::BattleSeat>(i);
                s::MoveId held=0;
                for(unsigned j=0;j<10;++j){
                    const auto b=row.base[16+j];
                    if(b!=0 && b!=1)throw std::runtime_error("invalid physical readback");
                    if(b==1)held|=1u<<j;
                }
                // Schema 18 has no renderer visibility bit. HUD-only disclosure keeps an unverified
                // body/action out of public model inputs, while source bytes and original keys survive.
                auto view=game::make_public_observation(row.base,rich?&row.extension:nullptr,rich?&row.objects:nullptr,
                    {id,source,seat,row.round,row.tick,s::BattleEvidenceOrigin::replay},held,row.tick,false,true,true);
                if(!rich && ((view.self.known|view.foe.known)&~hud))throw std::runtime_error("base-only visibility leak");
                counts[i].observe(row,view,rich);
                recorder.observe(seat,view);
                if(updates%64==63)writer.write(recorder.drain(seat));
            }
            ++updates;
        }
        if(!updates || lanes[0].stream.bad() || lanes[1].stream.peek()!=std::char_traits<char>::eof() || lanes[1].stream.bad())
            throw std::runtime_error("unequal replay lengths or failed read");
        // Both acquisition formats end at the last actionable row. The separate original match receipt proves
        // the full game's result, not an observed terminal fighter state for this specific row.
        writer.finish(recorder.finish(false));
        std::ofstream summary(fs::u8path(argv[5]));
        summary<<Json{{"match_id",id},{"source",source},{"physical_updates",updates},{"seats",{counts[0].json(),counts[1].json()}}}.dump(2)<<'\n';
        summary.close();if(!summary)throw std::runtime_error("cannot commit projection counts");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
