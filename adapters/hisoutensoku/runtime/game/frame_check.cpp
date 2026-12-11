// A scripted mailbox peer exercises the production packaged client without loading Soku.
#include "packaged_game.hpp"
#include <iostream>
#include <future>
#include <limits>
#include <vector>

namespace {
using fightlab::packaged::check;
namespace wire=fightlab_game_wire;
using Mailbox=fightlab_ipc::FrameMailbox;

void duplex_capacity(bool fusion) {
    Mailbox owner, peer;
    const auto token="framecheck-"+std::to_string(GetCurrentProcessId());
    check(owner.open(token,true,true,true,fusion) && peer.open(token,false,true,true,fusion),"Mailbox open");
    owner.enableAdaptive(); peer.enableAdaptive();
    check(owner.usesAdaptive() && peer.usesAdaptive(),"Mailbox negotiation");
    const size_t size=fusion ? fightlab_ipc::fusion_capacity : 1080;
    std::vector<uint8_t> source(size),target(size);
    for (size_t i=0;i<size;++i) source[i]=uint8_t((i*7)%251);
    check(!peer.send(source.data(),size+1,true) && peer.send(source.data(),size,true),"Mailbox size guard");
    size_t bytes{};
    check(owner.receive(target.data(),target.size(),bytes,true,1000)==WAIT_OBJECT_0 &&
          bytes==size && source==target,"Mailbox payload round trip");
}

int scripted_peer(wchar_t **argv, bool reward_events) {
    namespace rewards = fightlab::battle_reward;
    const std::wstring name=argv[2],schema=argv[4];
    const bool fusion=schema.find(L"fusion")==0,combat=schema==L"combat";
    if (schema==L"fusion-exit") { std::cerr<<"fixture host startup error\n"; return 1; }
    std::string token(name.size(), '\0');
    std::transform(name.begin(),name.end(),token.begin(),[](wchar_t ch) { return static_cast<char>(ch); });
    Mailbox mailbox;
    check(mailbox.open(token,false,true,true,fusion),"Test peer open");
    mailbox.enableAdaptive();
    rewards::Mailbox reward_mailbox;
    if (reward_events) check(reward_mailbox.open(token,false),"Test reward mailbox open");
    int p1=std::stoi(argv[5]),p2=std::stoi(argv[6]);
    uint32_t seed=std::stoul(argv[7]);
    bool first=true, rematch=false;
    for (;;) {
        auto send=[&](bool terminal,uint16_t applied) {
            wire::Base base{};
            base.observations[0][0]=base.observations[1][8]=float(p1);
            base.observations[1][0]=base.observations[0][8]=float(p2);
            base.index=base.update=base.tick=base.terminal=terminal;
            base.score[0]=terminal ? 2 : 0;
            base.applied[0]=applied;
            const bool stale = schema==L"fusion-rewards-stale" && rematch;
            // A new match can reuse an update number from the previous match.
            if (stale) base.update=1;
            if (reward_events && !stale && schema!=L"fusion-rewards-missing") {
                rewards::Snapshot snapshot{};
                snapshot.update=base.update+(schema==L"fusion-rewards-mismatch");
                snapshot.seats[0].events[rewards::ring_out]=terminal;
                snapshot.seats[1].dealt_damage=terminal ? 321u+seed : 0u;
                reward_mailbox.publish(snapshot);
            }
            auto write=[&](const auto &frame) {
                if (!first) return mailbox.send(&frame,sizeof(frame),true);
                first=false;
                std::array<char,8+sizeof(frame)> buffer;
                std::memcpy(buffer.data(),schema==L"fusion-magic" ? "FLGAME3" :
                    fusion ? "FLGAME4" : combat ? "FLGAME3" : "FLGAME2",8);
                std::memcpy(buffer.data()+8,&frame,sizeof(frame));
                return mailbox.send(buffer.data(),buffer.size()-(schema==L"fusion-short"),true);
            };
            auto extended=[&](auto frame) {
                frame.base=base;
                frame.stock={1,3,1,uint8_t(fusion && !terminal)};
                if (schema==L"fusion-unmeasured") frame.stock[3]=0;
                if (!terminal) {
                    for (unsigned seat=0;seat<2;++seat)
                        for (size_t i=0;i<frame.features[seat].size();++i)
                            frame.features[seat][i]=float(seed+1000*seat+i);
                    if (schema==L"fusion-nan") frame.features[1].back()=std::numeric_limits<float>::quiet_NaN();
                }
                return write(frame);
            };
            check(fusion ? extended(wire::Fusion{}) : combat ? extended(wire::Combat{}) : write(base),"Test peer send");
        };
        auto read=[&](void *out,size_t expected) {
            size_t bytes{};
            check(mailbox.receive(out,expected,bytes,false,5000)==WAIT_OBJECT_0,"Test peer read");
            check(!bytes || bytes==expected,"Test peer command size");
            return bytes!=0;
        };
        send(false,0);
        uint16_t input{};
        if (!read(&input,sizeof(input))) return 0;
        send(true,input);
        std::array<uint8_t,6> command{};
        if (!read(command.data(),command.size())) return 0;
        rematch=true;
        p1=command[0]; p2=command[1]; std::memcpy(&seed,command.data()+2,4);
    }
}

void check_reward_frames(const std::filesystem::path &exe, const std::filesystem::path &cache) {
    using fightlab::battle_reward::ring_out;
    const fightlab::packaged::Config config{exe,"fusion-rewards",cache,"",false,true,true};
    DWORD first_pid{};
    for (uint32_t trial=0;trial<2;++trial) {
        fightlab::packaged::Match match(config,5,6,trial);
        check(match.hot_restart()==(trial!=0) && (!trial || first_pid==match.host_pid()),"Reward worker reuse");
        first_pid=match.host_pid();
        const auto &start=match.frame();
        check(start.combat_rewards_available && start.combat_rewards.update==0 &&
              start.combat_rewards.seats[0].events[ring_out]==0 && start.combat_rewards.seats[1].dealt_damage==0,
              "Reward snapshot did not reset at the start of the match");
        const auto &end=match.step(0,0,[]{});
        check(end.terminal && end.combat_rewards_available && end.combat_rewards.update==end.update &&
              end.combat_rewards.seats[0].events[ring_out]==1 && end.combat_rewards.seats[1].dealt_damage==321+trial,
              "Wrong reward snapshot at match end");
    }
    auto legacy=config;
    legacy.reward_events=false;
    {
        fightlab::packaged::Match match(legacy,5,6,0);
        check(!match.hot_restart() && !match.frame().combat_rewards_available,"Legacy worker reused a reward session");
    }
    for (auto schema:{"fusion-rewards-missing","fusion-rewards-mismatch","fusion-rewards-stale"}) {
        auto invalid=config;
        invalid.data=schema;
        if (invalid.data=="fusion-rewards-stale") {
            fightlab::packaged::Match match(invalid,5,6,0);
            match.step(0,0,[]{});
        }
        bool rejected=false;
        try { fightlab::packaged::Match match(invalid,5,6,0); }
        catch(const std::exception &e) {
            rejected=std::string(e.what()).find("Missing or mismatched packaged battle reward")!=std::string::npos;
        }
        check(rejected,"Invalid reward snapshot accepted");
    }
}
}

int wmain(int argc,wchar_t **argv) {
    try {
        if ((argc==9 || argc==10) && !std::wcscmp(argv[1],L"--worker-shm")) {
            check(argc==9 || std::wcscmp(argv[9],L"--reward-events")==0,"Unexpected worker option");
            return scripted_peer(argv,argc==10);
        }
        if (argc==6 && !std::wcscmp(argv[1],L"--cold-starts")) {
            // Each future holds its host at the first actionable frame until every lane has returned.
            fightlab::packaged::Config config{argv[2],argv[3],argv[4],"",false,true};
            std::ifstream seeds{std::filesystem::path(argv[5])};
            std::vector<std::future<std::unique_ptr<fightlab::packaged::Worker>>> starts;
            int role; uint32_t seed;
            while (seeds>>role>>seed) {
                check(starts.size()<32 && role>=0 && role<=19,"Invalid cold-start slot");
                starts.push_back(std::async(std::launch::async,[&,role,seed]{
                    auto worker=std::make_unique<fightlab::packaged::Worker>(config,5,role,seed);
                    const auto first=worker->begin(5,role,seed,false);
                    check(first.base.index==0 && first.base.observations[0][8]==role,"Bad first frame");
                    return worker;
                }));
            }
            check(seeds.eof() && !starts.empty(),"Invalid role and seed file");
            std::vector<std::unique_ptr<fightlab::packaged::Worker>> held;
            for (size_t i=0;i<starts.size();++i) {
                try { held.push_back(starts[i].get()); }
                catch(const std::exception &e){ std::cerr<<"slot "<<i<<" "<<e.what()<<'\n'; }
            }
            std::cout<<"First-frame hosts held concurrently "<<held.size()<<"/"<<starts.size()<<", zero actions submitted\n";
            return held.size()!=starts.size();
        }
        if (argc!=1) return 2;
        duplex_capacity(false); duplex_capacity(true);
        auto executable=std::filesystem::absolute(argv[0]);
        const auto fixture_cache=std::filesystem::temp_directory_path()/("FightLabFrameCheck-"+std::to_string(GetCurrentProcessId()));
        check(std::filesystem::create_directory(fixture_cache),"Test cache already exists");
        for (auto schema : {"basic","combat","fusion"}) {
            fightlab::packaged::Config config{executable,schema,fixture_cache,"",std::string(schema)=="combat",
                                             std::string(schema)=="fusion"};
            DWORD first_pid{};
            for (uint32_t trial=0;trial<2;++trial) {
                fightlab::packaged::Match match(config,5,1+trial,81+trial);
                const auto &f=match.frame();
                check(match.hot_restart()==(trial!=0) && (!trial || first_pid==match.host_pid()),"Worker reuse");
                first_pid=match.host_pid();
                check(f.fusion_features_available==config.fusion && f.fusion_measured==config.fusion &&
                      f.combat_features_available==config.combat && f.obs[0][8]==1+trial,"Decoded channel");
                if (config.fusion || config.combat)
                    for (unsigned seat=0;seat<2;++seat) {
                        const auto test=[&](const auto &features) {
                            for (size_t i=0;i<features.size();++i)
                                check(features[i]==float(81+trial+1000*seat+i),"Decoded feature order");
                        };
                        if (config.fusion) test(f.fusion_features[seat]);
                        else test(f.combat_features[seat]);
                    }
                const auto &end=match.step(16,0,[]{});
                check(end.terminal && end.applied[0]==16 && !end.fusion_measured,"Terminal measurement/readback");
            }
        }
        for (auto malformed : {"fusion-short","fusion-magic","fusion-nan","fusion-unmeasured"}) {
            bool rejected=false;
            try {
                fightlab::packaged::Match match({executable,malformed,fixture_cache,"",false,true},5,0,1);
            } catch(const std::exception &) { rejected=true; }
            check(rejected,"Malformed fusion packet accepted");
        }
        bool captured=false;
        try { fightlab::packaged::Match m({executable,"fusion-exit",fixture_cache,"",false,true},5,0,1); }
        catch(const fightlab::packaged::PackagedStartupExit &e) {
            captured=std::string(e.what()).find("fixture host startup error")!=std::string::npos;
        }
        check(captured,"Missing typed pre-action failure or game stderr");
        check_reward_frames(executable,fixture_cache);
        std::filesystem::remove_all(fixture_cache);
        std::cout<<"FLGAME2/3/4 cold and warm frames, both seat orders, terminal, four invalid packets and both mailbox capacities passed\n";
        std::cout<<"Battle reward cold and warm frames, legacy worker isolation, missing, mismatched and stale snapshots passed\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
}
