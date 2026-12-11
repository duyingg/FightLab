#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "policy.hpp"
#include "../native/adapter_replay_rows.hpp"
#include "../soku_live/sure_v4/controllers.hpp"
#include <chrono>
#include <iostream>
#include <string>
#include <string_view>

int audit_skills(const wchar_t *path) {
    namespace rep=fightlab::adapter_replay;
    namespace f=fightlab_fusion;
    const auto file=std::filesystem::path(path);
    std::ifstream in(file,std::ios::binary);
    char magic[8];
    if(!in.read(magic,8) || std::memcmp(magic,rep::skill_magic,8)) return 4;
    unsigned seat=file.filename()==L"p2.bin",roles=0;
    std::array<int,10> last_id{},last_level{};
    unsigned last_round=UINT32_MAX;
    uint64_t rows=0,unsupported=0,unknown=0,level_zero=0,replacements=0,upgrades=0,effective_diff=0;
    uint64_t spell_rows=0,back_spell_rows=0,hidden_rows=0,empty_hands=0;
    while(in.peek()!=EOF) {
        const auto row=rep::read(in,true,true,true);
        const auto pair=soku_skills::perspective(row.objects.skills,seat);
        std::array<float,soku_skills::width> encoded;
        soku_skills::encode(encoded.data(),pair,row.base.data());
        for(unsigned side=0;side<2;++side) {
            const int role=pair[side].role;
            if(row.base[side*8]!=role) return 5;
            roles|=1u<<role;
            const auto &binding=soku_cards::skillCommands[role];
            for(unsigned j=0;j<soku_skills::commands.size();++j) {
                const int command=soku_skills::commands[j], at=5*side+j;
                const auto skill=soku_skills::selected(pair[side],command);
                const auto id=skill.id;
                if(id==-2) {
                    if(std::find(binding,binding+5,command)!=binding+5) return 6;
                    ++unsupported;
                } else if(id<0) ++unknown;
                else {
                    if(100+std::lround(encoded[3*at]*16)!=id || binding[(id-100)%(binding[4]?5:4)]!=command ||
                       std::lround(encoded[3*at+1]*4)!=skill.learned) return 7;
                    level_zero+=skill.learned==0;
                    unknown+=skill.effective<0;
                    effective_diff+=skill.effective>=0 && skill.effective!=skill.learned;
                    if(last_round==row.round && last_id[at]>=100) {
                        replacements+=last_id[at]!=id;
                        upgrades+=last_id[at]==id && last_level[at]<skill.learned;
                    }
                }
                last_id[at]=id;last_level[at]=skill.learned;
            }
        }
        const bool visible=row.extension[f::hud+34]>0;
        bool spell=false,back=false;
        for(unsigned pos=0;pos<5;++pos) {
            float v=row.extension[f::cards+5+pos];
            if(!visible && v!=-1.f) return 8;
            if(visible && v>=0 && std::lround(v*256)>=200) { spell=true; back|=pos>0; }
            if(visible && pos>=unsigned(std::lround(row.extension[f::hud+30]*5)) && v!=-2.f) return 9;
        }
        spell_rows+=spell; back_spell_rows+=back; hidden_rows+=!visible; empty_hands+=visible && row.extension[f::hud+30]==0;
        last_round=row.round; ++rows;
    }
    std::cout<<"rows="<<rows<<" roles="<<roles<<" unsupported="<<unsupported<<" unknown="<<unknown
             <<" learned_zero="<<level_zero<<" replacements="<<replacements<<" upgrades="<<upgrades
             <<" effective_diff="<<effective_diff<<" opponent_spell="<<spell_rows<<" back_spell="<<back_spell_rows
             <<" hidden_hand="<<hidden_rows<<" empty_hand="<<empty_hands<<'\n';
    return rows ? 0 : 10;
}

int audit_fighters(const wchar_t *path) {
    namespace rep=fightlab::adapter_replay;
    namespace f=fightlab_fusion;
    std::ifstream in(std::filesystem::path(path),std::ios::binary);
    char magic[8];
    if(!in.read(magic,8)) return 4;
    const bool skills=!std::memcmp(magic,rep::skill_magic,8);
    if(!skills && std::memcmp(magic,rep::fighter_magic,8)) return 4;
    const unsigned seat=std::filesystem::path(path).filename()==L"p2.bin";
    std::array<uint64_t,5> sources{};
    std::array<uint64_t,soku_fighters::per_fighter> positive{},negative{},unknown{};
    uint64_t rows=0,converted=0;
    std::array<float,26> previous{};
    unsigned last_round=UINT32_MAX;
    float min_x=1280,max_x=0;
    while(in.peek()!=EOF) {
        const auto row=rep::read(in,true,true,skills);
        const auto &raw=row.extension;
        const auto pair=soku_fighters::perspective(row.objects.fighters,seat);
        if(!soku_fighters::acquired(pair)) return 5;
        const auto *prior=last_round==row.round ? previous.data() : nullptr;
        std::array<float,soku_fighters::width> states;
        soku_fighters::encode(states.data(),pair,row.base.data(),prior);
        const auto displayed=std::find(raw.begin(),raw.begin()+22,1.f);
        const int weather=displayed==raw.begin()+22 ? -1 : int(displayed-raw.begin());
        const int effect=raw[22]==0 ? 21 : raw[22]==1 && weather!=19 ? weather : -1;
        const int ids[]={0,1,2,3,5,8,9,10,13,2,7,11};
        for(int i=0;i<13;++i) if(i!=9) {
            const int expected=effect<0 ? -1 : i==12 ? (effect==2 || effect==11) : int(effect==ids[i]);
            if(raw[f::weather_rules+i]!=expected) return 6;
            ++converted;
        }
        for(unsigned side=0;side<2;++side) {
            const auto card=raw[f::cards+5*side], *play=raw.data()+f::card_play+4*side;
            const int id=int(std::lround(card*256));
            const float type=card<0 ? -1.f : id<100 ? 0.f : id<200 ? .5f : 1.f;
            const int cost=int(std::lround(play[1]*5));
            const int mask=play[2]<0 ? -1 : play[2]>0 && cost>=1 && cost<=5 ? (1<<cost)-1 : 0;
            const float encoded_payment=raw[f::payment+side];
            const int recorded_mask=encoded_payment<0 ? -1 : int(std::lround(encoded_payment*31));
            if(play[0]!=type || recorded_mask!=mask ||
               raw[f::phantom+11*side]!=float(row.base[8*side]==5)) {
                std::cerr<<"round "<<row.round<<" tick "<<row.tick<<" side "<<side<<" id "<<id
                         <<" type "<<type<<" stored "<<play[0]<<" payment bits "<<mask
                         <<" stored "<<raw[f::payment+side]<<" applicability "<<raw[f::phantom+11*side]
                         <<" character "<<row.base[8*side]<<"\n";
                return 7;
            }
            converted+=3;
            const auto &p=pair[side];
            ++sources.at(unsigned(p.source));
            if((p.source==soku_fighters::Source::measured)!=(p.pose.known==(1u<<soku_fighters::pose_count)-1)) return 8;
            const auto *b=row.base.data()+side*8;
            const auto *v=states.data()+side*soku_fighters::per_fighter;
            const auto x=b[1]*1280.f;
            min_x=std::min(min_x,x); max_x=std::max(max_x,x);
            for(unsigned k=0;k<soku_fighters::per_fighter;++k) {
                if(!std::isfinite(v[k])) return 9;
                if(k<=soku_fighters::pose_count && v[k]<0) ++unknown[k];
                else if(v[k]>0) ++positive[k];
                else if(v[k]<0) ++negative[k];
            }
            if(!prior && (v[soku_fighters::pose_count+3] || v[soku_fighters::pose_count+4])) return 10;
        }
        previous=row.base; last_round=row.round; ++rows;
    }
    std::cout<<"rows="<<rows<<" reconstructed="<<converted<<" min_x="<<min_x<<" max_x="<<max_x;
    auto counts=[](const char *name,const auto &values) {
        std::cout<<" "<<name<<"=";
        for(auto n:values) std::cout<<n<<",";
    };
    counts("sources",sources); counts("positive",positive); counts("negative",negative); counts("unknown",unknown);
    std::cout<<"\n";
    return rows && converted==18*rows ? 0 : 11;
}

int audit_field(const wchar_t *path) {
    namespace rep=fightlab::adapter_replay;
    namespace f=fightlab_fusion;
    const auto file=std::filesystem::path(path);
    if(file.filename()!=L"p1.bin" && file.filename()!=L"p2.bin") return 2;
    const int seat=file.filename()==L"p2.bin";
    std::ifstream in(file,std::ios::binary);
    char magic[8];
    if(!in.read(magic,8)) return 4;
    const bool skills=!std::memcmp(magic,rep::skill_magic,8);
    const bool fighters=skills || !std::memcmp(magic,rep::fighter_magic,8);
    if(!fighters && std::memcmp(magic,rep::list_magic,8)) return 4;
    std::array<uint64_t,10> reasons{};
    uint64_t rows=0,partial=0,source_empty=0,filtered_empty=0,over4=0,over40=0;
    size_t peak=0,peak_source=0; unsigned peak_tick=0,peak_round=0;
    while(in.peek()!=EOF) {
        const auto row=rep::read(in,true,fighters,skills);
        const auto &field=row.objects;
        const auto &h=field.header;
        ++rows; partial+=!field.complete(); peak_source=std::max(peak_source,field.entries.size());
        size_t enemy=0;
        std::vector<int> ids;
        for(const auto &entry:field.entries) {
            ++reasons.at(unsigned(entry.status));
            const auto &e=entry.object;
            if(e.owner!=seat && entry.status==soku_list::Status::measured && e.kind>=1 && e.kind<=3) {
                ++enemy; ids.push_back(e.id);
            }
        }
        if(field.complete()) {
            source_empty+=h.visited[1-seat]==0;
            filtered_empty+=h.visited[1-seat]>0 && enemy==0;
            if(size_t(std::lround(row.extension[f::enemy_projectiles]*32))!=enemy) return 6;
            for(unsigned k=0;k<f::projectile_slots;++k) {
                const auto *p=row.extension.data()+f::projectiles+k*f::projectile_stride;
                if(bool(p[f::present])!=(k<enemy)) return 7;
                if(p[f::present] && std::find(ids.begin(),ids.end(),int(std::lround(p[f::entity_fields]*65536)))==ids.end()) return 8;
            }
        }
        const auto encoded=soku_list::encode(field,row.base.data(),seat);
        float count=0;
        for(unsigned bin=8;bin<16;++bin) count+=encoded[2+bin*soku_list::channels]*32;
        if(size_t(std::lround(count))!=enemy) return 9;
        over4+=enemy>4; over40+=enemy>40;
        if(enemy>peak) {peak=enemy; peak_tick=row.tick; peak_round=row.round;}
    }
    std::cout<<"rows="<<rows<<" partial="<<partial<<" source_empty="<<source_empty<<" filtered_empty="<<filtered_empty
             <<" peak_all_source_nodes="<<peak_source<<" peak_enemy_projectiles="<<peak<<" over4="<<over4<<" over40="<<over40
             <<" peak_round="<<peak_round<<" peak_tick="<<peak_tick<<" statuses=";
    for(auto count:reasons) std::cout<<count<<',';
    std::cout<<'\n';
    return rows ? 0 : 4;
}

// Each file is one complete, seat-relative replay. Keep recurrent history
// across decision rows, including rows whose physical input has no label.
int replay_bench(const wchar_t *policy, int count, wchar_t **files) {
    namespace replay = fightlab::adapter_replay;
    competitive::Model owner;
    if (!owner.load(policy) || !owner.fusion_aware) return 3;
    size_t rows=0, labeled=0, exact=0, switches=0, switch_hits=0;
    double seconds=0, nll=0;
    for (int i=0;i<count;++i) {
        std::ifstream file(std::filesystem::path(files[i]),std::ios::binary);
        char header[8]{};
        file.read(header,sizeof(header));
        const bool skills=!std::memcmp(header,replay::skill_magic,8);
        const bool fighters=skills || !std::memcmp(header,replay::fighter_magic,8);
        const bool with_list=fighters || !std::memcmp(header,replay::list_magic,8);
        if (!file || (!with_list && std::memcmp(header,replay::magic,8))) return 4;
        std::vector<replay::Row> frames;
        while (file.peek()!=EOF) frames.push_back(replay::read(file,with_list,fighters,skills));
        if (frames.empty()) return 4;
        auto model=owner.fresh_session();
        uint32_t rng=63251;
        const auto start=std::chrono::steady_clock::now();
        for (const auto &f:frames) {
            if (f.base[0]!=owner.spec.character) return 5;
            model.begin_round(int(f.round));
            model.observe_objects(f.objects,f.base.data(),std::filesystem::path(files[i]).filename()==L"p2.bin");
            model.step(f.base,gru::nextRandom(rng),f.extension);
            ++rows;
            if (!f.valid) continue;
            const auto best=std::max_element(model.logits.begin(),model.logits.end());
            const bool hit=size_t(best-model.logits.begin())==f.action;
            double mass=0;
            for(float logit:model.logits) mass+=std::exp(double(logit)-*best);
            nll+=std::log(mass) + *best - model.logits.at(f.action);
            ++labeled; exact+=hit;
            uint16_t held=0;
            for(unsigned bit=0;bit<10;++bit) if(f.base[16+bit]>.5f) held|=uint16_t(1u<<bit);
            if (soku_sure_stock::legal_masks()[f.action]!=held) { ++switches; switch_hits+=hit; }
        }
        seconds+=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    }
    if (!labeled) return 4;
    std::cout << "rows=" << rows << " labeled=" << labeled << " exact=" << exact
              << " switches=" << switches << " switch_hits=" << switch_hits
              << " mean_nll=" << nll/labeled << " seconds=" << seconds << '\n';
    return 0;
}

// Build with the competitive policy header under test on the include path.
// Passing an output file records complete decision and recurrent-state traces.
int wmain(int argc, wchar_t **argv) {
    if(argc==3 && std::wstring_view(argv[1])==L"--audit-skills") return audit_skills(argv[2]);
    if(argc==3 && std::wstring_view(argv[1])==L"--audit-fighters") return audit_fighters(argv[2]);
    if(argc==3 && std::wstring_view(argv[1])==L"--audit-field") return audit_field(argv[2]);
    if (argc>=4 && std::wstring_view(argv[2])==L"--replay") return replay_bench(argv[1],argc-3,argv+3);
#if defined(_M_X64)
    const bool lookahead = argc > 3 && std::wstring_view(argv[argc - 1]) == L"--lookahead";
    if (lookahead) --argc;
#endif
    if (argc < 3 || argc > 4) return 2;
    const unsigned steps = std::stoul(argv[2]);
    if (!steps) return 2;
    competitive::Model owner;
    if (!owner.load(argv[1])) return 3;
    auto model = owner.fresh_session();
    std::ofstream trace;
    if (argc == 4) {
        trace.open(argv[3], std::ios::binary);
        if (!trace) return 4;
    }
    std::vector<gru::Observation> histories(steps);
    std::vector<uint32_t> quantiles(steps);
    uint32_t rng = 0x0c35dd9au;
    for (unsigned i = 0; i < steps; ++i) {
        auto &obs = histories[i];
        for (float &v : obs) v = float(int(gru::nextRandom(rng) % 2049u) - 1024) / 1024.f;
        obs[0] = float(owner.spec.character);
        obs[8] = float((i / 19) % 20);
        quantiles[i] = gru::nextRandom(rng);
        if (i % 31 == 0) quantiles[i] = 0;
        if (i % 31 == 1) quantiles[i] = UINT32_MAX;
    }
    using Clock = std::chrono::steady_clock;
    const auto run = [&] {
        model.reset();
        uint64_t hash = 14695981039346656037ull;
        const auto start = Clock::now();
        for (unsigned i = 0; i < steps; ++i) {
            if (i % 57 == 56) model.reset();
            const auto mask = model.step(histories[i], quantiles[i]);
            hash = (hash ^ mask) * 1099511628211ull;
#if defined(_M_X64)
            if (lookahead) model.prepare_next_step();
#endif
            if (trace.is_open()) {
                const auto write = [&](const void *data, size_t size) {
                    trace.write(static_cast<const char *>(data), size);
                };
                write(&mask, sizeof(mask));
                write(&model.value, sizeof(model.value));
                write(&model.intervalLow, sizeof(model.intervalLow));
                write(&model.intervalHigh, sizeof(model.intervalHigh));
                write(model.logits.data(), model.logits.size() * sizeof(float));
                for (const auto &layer : model.memory) {
                    write(layer.h.data(), layer.h.size() * sizeof(float));
                    write(layer.c.data(), layer.c.size() * sizeof(float));
                }
            }
        }
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        std::cout << "steps=" << steps << " ms=" << ms << " steps/s=" << steps * 1000. / ms
                  << " mask_hash=" << std::hex << hash << std::dec << '\n';
    };
    if (trace.is_open()) {
        run();
        trace.close();
        if (!trace) return 4;
    } else {
        for (unsigned repetition = 0; repetition < 5; ++repetition) run();
    }
    return 0;
}
