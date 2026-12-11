// Standalone C++17 contract fixture. With FIGHTLAB_EXTERNAL_SURE, link soku_sure.lib and
// pass the 00121b30 Sanae/Youmu REP and its sure_v5 full CSV to validate real import callbacks.
#include "../soku_live/fusion_features.hpp"
#include "../soku_live/focus_slots.hpp"
#include "../soku_live/object_list_encoding.hpp"
#include <sstream>
#include "../soku_live/combat_features.hpp"
#ifdef FIGHTLAB_EXTERNAL_SURE
#include <replay.hpp>
#else
#include "../soku_live/sure_v4/adapter_encode.hpp"
#endif
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace f=fightlab_fusion;
namespace s=soku_sure;
void require(bool result, const char *message) { if (!result) throw std::runtime_error(message); }
f::Quad rect(int x, int y, int w, int h) {
    return {{{x,y},{x+w,y},{x+w,y+h},{x,y+h}}};
}
struct Fighter {
    int characterIndex;
    struct Body { struct Position {float x,y;} position; int action,frameCount,hp,direction; } objectBase;
    int currentSpirit;
};
void fixture() {
    {
        namespace view=f::focus;
        s::Base base{}, previous{};
        base[1]=.30f; base[9]=.55f; base[7]=1; previous=base; previous[1]-=.025f;
        f::Features raw{};
        std::array<float,view::width> slots;
        view::encode(slots.data(),base.data(),raw.data(),nullptr);
        require(slots[3]==0 && slots[8]==0 && slots[view::reach]==0 && slots[view::reach+1]==-1,
                "First decision and unavailable geometry must remain distinguishable");
        view::encode(slots.data(),base.data(),raw.data(),previous.data());
        require(slots[3]==1 && std::abs(slots[8]-1.f)<1e-4f && slots[2]>0,"Measured approach in observer coordinates");
        const float attack[]{0,0,2,4, 10,10,12,12}, hurt[]{5,2,7,3};
        require(view::horizontal_gap(attack,2,hurt,1)==3 && view::horizontal_gap(attack+4,1,hurt,1)==-1,
                "Melee spacing must keep disjoint boxes and respect height");
        require(view::width==430,"Versioned compact model width");
        soku_list::Frame objects;
        objects.header={1,1,{0,93},{0,93},{1,1}};
        for(int i=0;i<93;++i) {
            soku_list::Entry e; e.handle=i+1; e.object.id=i+1; e.object.owner=1;
            e.object.kind=1; e.object.x=400.f+i; objects.entries.push_back(e);
        }
        auto encoded=soku_list::encode(objects,base.data(),0);
        float total=0; for(unsigned i=0;i<soku_list::bins;++i) total+=32*encoded[2+i*soku_list::channels];
        require(total==93,"Adapter list must include every projectile beyond common and 40 slots");
        std::stringstream wire; soku_list::write(wire,objects); auto recovered=soku_list::read(wire);
        require(recovered.entries.size()==93 && recovered.entries.back().object.id==93 && recovered.complete(),"Variable object list roundtrip");
        objects.header.visited[1]=92;
        require(!objects.complete(),"Unfinished engine enumeration must not report a measured empty field");
    }
    // Common measurements and an adapter patch describe the same seat and tick.
    namespace p = fightlab::perception;
    p::Fighter common{5,.5f,.1f,.32f,.041f,.95f,.75f,1};
    p::FighterPatch patch;
    patch.resource = 0.f;
    patch.move = p::Move{.601f,0.f};
    const auto resolved = p::merge(common,patch);
    require(resolved.health==.95f && resolved.x==.5f && resolved.resource==0 &&
            resolved.action==.601f && resolved.action_frame==0, "fieldwise common/adapter precedence");
    Fighter left{5,{{640,100},320,41,9500,1},750}, right{15,{{960,300},601,127,5000,-1},960};
    const auto [p1,p2]=f::seat_bases(left,right,17,34);
    const s::Base reference_p1{5,.5f,.1f,.32f,.041f,.95f,.75f,1,15,.75f,.3f,.601f,.127f,.5f,.96f,-1,
                              1,0,0,0,1,0,0,0,0,0};
    const s::Base reference_p2{15,.75f,.3f,.601f,.127f,.5f,.96f,-1,5,.5f,.1f,.32f,.041f,.95f,.75f,1,
                              0,1,0,0,0,1,0,0,0,0};
    require(!std::memcmp(p1.data(),reference_p1.data(),sizeof(p1)) &&
            !std::memcmp(p2.data(),reference_p2.data(),sizeof(p2)),"base26 and both action frame counters");
    int legal=0;
    for (uint16_t mask=0;mask<1024;++mask) {
        const int index=s::action_index(mask);
        if ((mask&3)==3 || (mask&12)==12) require(index==-1,"opposite directions excluded");
        else { require(index==legal++ && s::action_mask(index)==mask,"adapter mask table roundtrip"); }
    }
    require(legal==576,"physical action table size");
    s::Hud hud;
    hud.display=2; hud.active=1; hud.meter=430; hud.concealed=0;
    hud.players[0].count=3; hud.players[0].cost=3; hud.players[0].visible=1;
    hud.players[0].hand={205,0,7,-1,-1};
    s::GrazePair graze;
    graze[0]={0,1,1,0};
    s::PhantomPair phantoms;
    phantoms[0]={0,0,0,0,0}; // Known world origin with no entity join.
    auto encode=[&](int seat,const s::Field *field){
        return s::encode(seat?p2:p1,field,hud,seat,&phantoms,&graze);
    };
    const auto unknown=f::project(encode(0,nullptr));
    s::Field field;
    auto empty=encode(0,&field);
    require(!std::memcmp(empty.base.data(),reference_p1.data(),sizeof(p1)),"adapter base preserved");
    auto observed=f::project(empty);
    f::Bodies fallback{};
    fallback[0].attack_boxes=1;
    fallback[0].attacks[0]=rect(10,10,4,4);
    auto incomplete=f::project(encode(0,nullptr),fallback);
    require(incomplete[f::own_body+f::attack_known]==1 && incomplete[f::own_body+f::attack_count]==.2f,
            "missing adapter field retains a measured framework attack");
    const auto cleared=f::project(empty,fallback);
    require(cleared[f::own_body+f::attack_known]==1 && cleared[f::own_body+f::attack_count]==0 &&
            cleared[f::own_body+f::attack_regions]==0,"observed empty clears framework geometry");
    require(!unknown[f::field_known] && observed[f::field_known] && !observed[f::object_count],
            "unknown and observed-empty fields");
    require(observed[f::cards]==205.f/256 && !observed[f::cards+1] && observed[f::cards+3]==-2 &&
            observed[f::cards+5]==-1 && observed[f::payment]==3.f/31 && observed[f::weather_rules+9]==1 &&
            observed[f::graze+1]==1 && observed[f::graze+2]==1 && observed[f::phantom+1]==1 &&
            observed[f::phantom+2]==0 && observed[f::phantom+11]==0,"adapter fixed field semantics");
    f::Bodies bodies;
    bodies[0].hurt_boxes=1; bodies[0].hurts[0]=rect(636,96,8,8);
    bodies[1].hurt_boxes=1; bodies[1].hurts[0]=rect(956,296,8,8);
    for (int side=0;side<2;++side) {
        fightlab_combat::Features legacy{};
        const std::array<fightlab_combat::Pose,3> poses{{{4,false},{4,true},{6,false}}};
        const unsigned pose=side?2:0, frame=side?1:2, tick=side?9:2;
        fightlab_combat::write_timing(legacy,3,pose,frame,tick,[&](unsigned i){return poses[i];});
        std::copy_n(legacy.begin()+fightlab_combat::timing_valid,11,bodies[side].timing.begin());
    }
    auto entity=[&](int id, int owner, int kind, const f::Quad &q) -> s::Entity& {
        s::Entity e; e.id=id; e.owner=owner; e.kind=kind; e.age=2;
        e.regions[0]=q; e.runtime_boxes=1; e.x=float(q[0][0]); e.y=float(q[0][1]);
        field.push_back(e); return field.back();
    };
    entity(1,0,5,rect(956,296,8,8)); entity(2,1,5,rect(636,96,8,8));
    for (int i=0;i<4;++i) entity(100+i,1,1,rect(750+8*i,90,8,8));
    auto &threat=entity(104,1,1,rect(630,90,8,8));
    threat.regions[1]=threat.regions[0]; threat.runtime_boxes=2; // Union counts one, not two.
    auto &travels=entity(105,1,1,rect(604,96,4,4)); travels.vx=4;
    const f::Quad diamond{{{620,110},{630,100},{640,110},{630,120}}};
    auto box=rect(0,0,8,4);
    std::rotate(box.begin(),box.begin()+1,box.end());
    require(fightlab::perception::edge_distance2(box,rect(11,8,4,4))==25 &&
            fightlab::perception::edge_distance2(box,rect(8,0,4,4))==0 &&
            !fightlab::perception::axis_aligned(diamond),"Exact rectangle gap including rotated vertex order");
    auto &gap=entity(106,1,1,diamond); // AABB overlaps the target, polygon does not.
    gap.regions[1]=rect(645,96,4,8); gap.runtime_boxes=2; // Target also in the union's gap.
    require(!f::coverage(gap,bodies[0],true).now,"rotation and multi-box gap");
    require(f::coverage(gap,f::BodyEvidence{},true).known==false,"unknown joined hurt data");
    s::Entity fresh=field[field.size()-2]; fresh.age=1;
    require(!f::coverage(fresh,bodies[0],true).forecast_known,"first visible velocity unknown");
    observed=f::project(encode(0,&field),bodies);
    const auto slot=f::projectiles;
    require(observed[f::enemy_projectiles]==7.f/32 && observed[f::enemy_overflow]==3.f/32 &&
            observed[f::enemy_current]==1.f/32 && observed[f::enemy_swept]==2.f/32,
            "full-field counts before truncation and union geometry");
    require(observed[slot+f::entity_fields]==104.f/65536 && observed[slot+f::overlap]==1 &&
            observed[slot+80+f::swept]==1 && observed[slot+80+f::entry_time]==7.f/24,
            "fifth candidate wins rank, then approaching projectile t=7");
    require(observed[f::own_body_overlap]==1 && observed[f::opponent_body_overlap]==1 &&
            observed[f::own_body+f::attack_count]==.2f && observed[f::opponent_body+f::attack_count]==.2f &&
            observed[f::own_body+f::hurt_count]==.2f && observed[f::opponent_body+f::hurt_count]==.2f,
            "both fighters' body attacks versus opposing hurt regions");
    require(std::equal(bodies[0].timing.begin(),bodies[0].timing.end(),observed.begin()+f::own_body) &&
            std::equal(bodies[1].timing.begin(),bodies[1].timing.end(),observed.begin()+f::opponent_body),
            "both seats' nominal phase counters retain v6 units");
    std::reverse(field.begin(),field.end());
    require(f::project(encode(0,&field),bodies)==observed,"stable ranking under permutation");
    std::swap(bodies[0],bodies[1]);
    const auto reversed=f::project(encode(1,&field),bodies);
    require(!reversed[f::enemy_projectiles] && reversed[f::own_projectiles]==7.f/32 &&
            reversed[f::own_body_overlap]==1 && reversed[f::own_body+3]==1 &&
            reversed[f::opponent_body+1]==1 && reversed[f::phantom+12]==1,
            "seat-relative phase, object ownership and phantom");
    bodies[1].hurt_boxes=0;
    require(f::project(encode(1,&field),bodies)[f::own_body_overlap]==0,"known-empty body");
}
#ifdef FIGHTLAB_EXTERNAL_SURE
void replay_fixture(const char *rep, const char *csv) {
    unsigned rows=0,anchors=0;
    const auto receipt=s::import_rep(rep,csv,[&](const s::Example &sample) {
        const auto &o=sample.observation;
        const auto v=f::project(o);
        require(std::all_of(v.begin(),v.end(),[](float x){return std::isfinite(x);}),"nonfinite replay vector");
        require(v[f::field_known] && v[f::object_count]==o.objects.size()/32.f &&
                !v[f::own_body+f::hurt_known] && !v[f::opponent_body+f::hurt_known],
                "replay field known, no same-tick paired hurtbox source");
        if (sample.action>=0) require(s::action_mask(sample.action)==sample.applied,"real label roundtrip");
        if (sample.round==0 && sample.tick==767) {
            require(!v[f::graze] && v[f::graze+1]==1 && v[f::graze+2]==1,"real graze timers"); ++anchors;
        }
        if (sample.round==1 && sample.tick==2026) {
            require(v[f::cards]==205.f/256 && v[f::payment]==15.f/31,"real spell payment"); ++anchors;
        }
        if (sample.round==0 && (sample.tick==3387 || sample.tick==3401)) {
            const unsigned which=sample.tick==3387 ? 2 : 0;
            require(v[f::opponent_kinds+which]==20.f/32 && v[f::enemy_overflow]==16.f/32 &&
                    v[f::projectiles+3*f::projectile_stride]==1,"real 20-projectile field"); ++anchors;
        }
        ++rows;
    });
    require(receipt.rep_sha256=="00121b30c18a86164bf724701476a523b5587a8069c1c41f4b9eb03c3abf446d" &&
            rows==10406 && anchors==4,"Sanae replay receipt and anchor count");
    std::cout<<"Sanae/Youmu archive rows "<<rows<<", handoff anchors "<<anchors<<"\n";
}
#endif
int main(int argc, char **argv) try {
    fixture();
    for(int role=0;role<20;++role) {
        const auto &bindings=soku_cards::skillCommands[role];
        const int count=bindings[4] ? 5 : 4;
        for(int variant=0;variant<3;++variant) for(int rank=0;rank<=4;++rank) {
            soku_skills::Source source; source.role=role; source.learned.fill(255);
            for(int slot=0;slot<count;++slot) {
                const int i=variant*count+slot;
                source.learned[i]=uint8_t(rank); source.effective[i]=4;
            }
            for(int motion:soku_skills::commands) {
                const auto *where=std::find(bindings,bindings+count,motion);
                const auto active=soku_skills::selected(source,motion);
                if(where==bindings+count) require(active.id==-2 && active.learned==-2,"inapplicable motion");
                else require(active.id==100+(where-bindings)+variant*count && active.learned==rank && active.effective==4,
                             "same-frame command, card id, installed and effective ranks");
            }
        }
    }
    soku_skills::Source ambiguous;
    require(soku_skills::selected(ambiguous,623).id==-1,"missing skill source");
    ambiguous.role=5;
    require(soku_skills::selected(ambiguous,623).id==-1,"conflicting installed variants");
    for(unsigned side=0;side<2;++side) {
        auto cols=f::focus::context_index[side];
        require(cols[0]==f::focus::fighter_width+side*soku_skills::per_fighter &&
                cols[soku_skills::per_fighter]==f::focus::fixed+f::cards+side*5,
                "skills and five cards feed the same physical fighter token");
    }
    using fightlab::perception::Pose;
    Pose base_pose{},patch{};
    base_pose.set(0,true); base_pose.set(1,true); patch.set(1,false);
    const auto merged=base_pose.with_adapter(patch);
    require(merged.read(0)==1 && merged.read(1)==0 && merged.read(2)==-1,"fighter flag unknown, override and fallback");
    soku_fighters::Pair fighters{};
    fighters[1].source=soku_fighters::Source::measured;
    fighters[1].pose.set(soku_fighters::high_jump_cancel,true);
    fighters[1].hitstop=1;
    std::stringstream bytes;
    soku_fighters::write(bytes,fighters);
    const auto own=soku_fighters::perspective(soku_fighters::read(bytes),1);
    soku_sure::Base base{},old{};
    base[1]=40.f/1280; base[7]=1; base[3]=.150f; base[5]=.8f;
    old=base; old[5]=1.f;
    float values[soku_fighters::width]{};
    soku_fighters::encode(values,own,base.data(),old.data());
    const auto n=soku_fighters::pose_count;
    require(values[soku_fighters::high_jump_cancel]==1 && values[n]==1 && values[n+2]==1 &&
            values[n+3]<0 && values[n+5]==0 && values[soku_fighters::per_fighter]==-1,
            "fighter state seat, guard reaction, hitstop, health change, corner and unknown pose");
    soku_fighters::encode(values,own,base.data(),nullptr);
    require(values[n+3]==0 && values[n+4]==0,"round reset clears health and resource deltas");
    std::cout<<"Fusion contract passed: 2 seats, 576 masks, phase, coverage, rank and masks\n";
#ifdef FIGHTLAB_EXTERNAL_SURE
    if (argc==3) replay_fixture(argv[1],argv[2]);
    else if (argc!=1) throw std::runtime_error("expected REP and full CSV");
#endif
    return 0;
} catch (const std::exception &e) { std::cerr<<e.what()<<"\n"; return 1; }
