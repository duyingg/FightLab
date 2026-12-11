#include "strategy/frame_ponder.hpp"
#include "strategy/empirical_forward_model.hpp"
#include "strategy/opponent_ponder.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace s=fightlab::strategy;
using namespace std::chrono_literals;
using Moves=std::vector<s::MoveId>;
struct Position { unsigned tick, last; };
using Steps=std::vector<s::ForwardOutcome<Position>>;

void require(bool condition,const char *message) {
    if (!condition) throw std::runtime_error(message);
}
template<class F> void await(F ready) {
    auto until=std::chrono::steady_clock::now()+3s;
    while (!ready()) {
        if (std::chrono::steady_clock::now()>=until) throw std::runtime_error("timed out waiting for ponder test");
        std::this_thread::sleep_for(1ms);
    }
}

void ponder_move_history() {
    s::OpponentModel profile({"fixture","moves-v1","opponent"});
    for (int i=0;i<20;++i)
        profile.commit_match(std::to_string(i),{{0,1},{3,3},{0,2},{3,4}},true);
    auto frozen=profile.freeze();
    s::FramePonder session;
    auto root=std::make_shared<const Position>(Position{0,0});
    auto key=[](const Position &p)->s::PonderKey {return {9,0,p.tick,1,20,1,"same-visible-pose"};};
    const auto ticket=s::ponder_against_opponent(session,root,77,frozen,{},
        [](const Position &p){return p.tick==0 ? 0u : 3u;},
        [](const Position &){return Moves{11,12};},
        [](const Position &p){return p.tick==0 ? Moves{1,2} : Moves{3,4};},
        [](const Position &p,s::MoveId ours,s::MoveId theirs)->Steps {
            if (!p.tick) return {{{1,0},1.,0.,false}};
            return {{{2,0},1.,((ours==11)==(theirs==3)) ? 1. : -1.,true}};
        },key,{{1,80,0,0.},2});
    // A real post-match commit must not wait for a background job parked without credit.
    require(profile.commit_match("new",{{3,4}},true) && frozen->match_count()==20,"immutable profile while pondering");
    session.grant(ticket,s::IdleWorker::Clock::now()+2s);
    auto first=key({1,0}), second=first;
    first.recent_opponent_moves={1}; second.recent_opponent_moves={2};
    await([&]{return session.poll(ticket,first) && session.poll(ticket,second);});
    require(session.poll(ticket,first)->plan.choice==11 && session.poll(ticket,second)->plan.choice==12,
            "same board with different observed opponent history needs distinct counters");
    require(!session.poll(ticket,key({1,0})), "a board-only key cannot consume a history-dependent plan");
}

void ponder_fitted_exchange() {
    s::EmpiricalForwardModel dynamics(1, 1.0);
    const std::vector<s::EmpiricalTransition> exchanges{
        {1,10,8,2,-1.0,false,{-1.0}}, {1,10,8,2,1.0,false,{1.0}},
        {1,20,8,2,-1.0,false,{-1.0}}, {1,20,8,2,1.0,false,{1.0}},
    };
    dynamics.observe_match("earlier", true, exchanges);
    dynamics.observe_match("later", true, exchanges);
    auto model = dynamics.freeze();
    s::FramePonder session;
    auto root = std::make_shared<const Position>(Position{0,0});
    auto key = [&](const Position& position) -> s::PonderKey {
        return {9,0,position.tick,1,1,model->match_count(),std::to_string(position.last)};
    };
    auto branch = [model](const Position& p, s::MoveId own, s::MoveId enemy) -> Steps {
        if (!p.tick) return {{{1,77}, 1.0, 0.0, false}};
        const auto forecast = model->predict_payoff(p.tick, own, enemy, [&](std::uint64_t) {
            return std::vector<double>{own == 20 && p.last == 77 ? 1.0 : -1.0};
        }, 2);
        Steps outcomes;
        for (const auto& o : forecast.outcomes)
            outcomes.push_back({{static_cast<unsigned>(o.next),own},o.probability,o.value,o.terminal});
        return outcomes;
    };
    const auto ticket = session.after_submit(root,77,[](const Position&){return Moves{10,20};},
        [](const Position&){return Moves{8};},
        [](const Position&, const Moves&){return std::vector<s::MoveProbability>{{8,1.0}};},
        branch,key,{{1,32,0,0.0},1});
    require(dynamics.observe_match("new",true,exchanges), "parked fitted snapshot blocked a completed match");
    require(!session.next_decision(ticket,key({1,77}),10,[](auto){return true;}).pondered,
            "fitted counter ran before spare time was granted");
    session.grant(ticket,s::IdleWorker::Clock::now()+2s);
    await([&]{return session.status(ticket)->state == s::IdleWorker::State::completed;});
    const auto hit = session.next_decision(ticket,key({1,77}),10,[](auto move){return move==20;});
    auto revised = key({1,77});
    revised.dynamics_revision = dynamics.match_count();
    require(hit.pondered && hit.move==20 && !session.next_decision(ticket,revised,10,[](auto){return true;}).pondered,
            "actual next decision did not respect the fitted generation");
}

int main() try {
    ponder_fitted_exchange();
    ponder_move_history();
    {
        s::FramePonder batch;
        const auto ticket=batch.after_submit(std::make_shared<const int>(0),0,
            [](int){return Moves{0};},[](int){return Moves{0};},
            [](int,const Moves &){return std::vector<s::MoveProbability>{{0,1.}};},
            [](int,s::MoveId,s::MoveId) {
                return std::vector<s::ForwardOutcome<int>>(16384,{1,1./16384,1.,true});
            },[](int state)->s::PonderKey{return {1,0,unsigned(state),1,1,1,"full"};});
        batch.grant(ticket,s::IdleWorker::Clock::now()+2s);
        await([&]{return batch.status(ticket)->state==s::IdleWorker::State::completed;});
        require(batch.status(ticket)->checkpoints>=128,
                "large terminal outcome tables need time checkpoints inside framework-owned scans");
    }
    {
        s::FramePonder slow;
        std::atomic<int> simulate_calls{};
        std::atomic<bool> read_menu{};
        const auto ticket=slow.after_submit(std::make_shared<const int>(0),1,
            [](int){return Moves{1};},[&](int){read_menu=true;return Moves{1};},
            [](int,const Moves &){return std::vector<s::MoveProbability>{{1,1.}};},
            [&](int,s::MoveId,s::MoveId){++simulate_calls;return std::vector<s::ForwardOutcome<int>>{{1,1.,0.,true}};},
            [](int x)->s::PonderKey{return {2,0,unsigned(x),1,1,1,"state"};},
            s::PonderLimits{{1,8,1,0.},1,1s});
        slow.grant(ticket,s::IdleWorker::Clock::now()+100ms);
        await([&]{return read_menu && slow.status(ticket)->state!=s::IdleWorker::State::running;});
        require(simulate_calls==0,"a known long forward step cannot start in a short grant");
        slow.grant(ticket,s::IdleWorker::Clock::now()+2s);
        await([&]{return slow.status(ticket)->state==s::IdleWorker::State::completed;});
        require(simulate_calls==1,"a later grant can admit the same queued step");
    }
    s::FramePonder session;
    auto root=std::make_shared<const Position>(Position{0,0});
    auto key=[](const Position &p) -> s::PonderKey {return {41,2,p.tick,3,5,7,std::to_string(p.last)};};
    auto own=[](const Position &){return Moves{10,20};};
    auto enemy=[](const Position &){return Moves{1,2};};
    auto forecast=[](const Position &,const Moves &){return std::vector<s::MoveProbability>{{1,.75},{2,.25}};};
    std::atomic<unsigned> calls{}, wrong_committed{};
    auto advance=[&](const Position &p,s::MoveId self,s::MoveId rival)->Steps {
        ++calls;
        if (!p.tick) {
            if (self!=77) ++wrong_committed;
            return {{{1,rival},1.,0.,false}};
        }
        if (p.tick==1) return {{{2,self},1.,self==10 ? .8 : .1,false}};
        return {{{3,0},1.,p.last==20 ? .9 : -.8,true}};
    };
    const auto ticket=session.after_submit(root,77,own,enemy,forecast,advance,key,{{2,200,0,0.},2});
    require(calls==0 && !session.poll(ticket,key({1,1})), "submitting a move does not execute a rollout on the frame thread");
    session.grant(ticket,s::IdleWorker::Clock::now()+2s);
    await([&]{auto hit=session.poll(ticket,key({1,2})); return hit && hit->plan.depth==2;});
    auto hit=session.poll(ticket,key({1,1}));
    require(hit && hit->committed==77 && hit->reach_probability==.75 && hit->plan.choice==20 &&
            !wrong_committed,"future counters branch only from the already committed input");
    auto use=session.next_decision(ticket,key({1,1}),10,[](auto move){return move==20;});
    auto illegal=session.next_decision(ticket,key({1,1}),10,[](auto){return false;});
    auto miss=session.next_decision(ticket,key({1,99}),10,[](auto){return true;});
    require(use.pondered && use.move==20 && use.depth==2 && !illegal.pondered && illegal.move==10 &&
            !miss.pondered && miss.move==10, "next legal submission consumes the hit and falls back on a miss");
    require(!session.poll(ticket,key({0,0})) && !session.poll(ticket,key({1,99})),
            "current and unpredicted positions cannot claim a cached result");
    auto changed=key({1,1}); ++changed.opponent_revision;
    require(!session.poll(ticket,changed),"a different opponent model invalidates the match key");
    changed=key({1,1}); ++changed.round;
    require(!session.poll(ticket,changed),"a different round cannot match");
    const auto next=session.after_submit(root,78,own,enemy,forecast,advance,key);
    require(!session.poll(ticket,key({1,1})) && !session.poll(next,key({1,1})),
            "replacing a committed action invalidates its pending and completed targets");
    session.grant(ticket,s::IdleWorker::Clock::now()+1s);
    session.cancel(next);
    require(!session.poll(next,key({1,1})), "cancelled results cannot be consumed");
    std::cout<<"Frame ponder contracts passed\n";
    return 0;
} catch (const std::exception &e) { std::cerr<<e.what()<<'\n'; return 1; }
