#include "strategy/sequence_search.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace fightlab::strategy;
using namespace std::chrono_literals;
struct Position { unsigned tick, route; };
using Steps = std::vector<ForwardOutcome<Position>>;
struct FrozenMoves { unsigned label = 11; };
const CommandSequence original{767,8,2,0}, left{1023,8,2,0}, right{1023,2,8,0};
const CommandSequence follow{0}, issued{8,0,1023,512};

void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

void await(SequencePonder& session,const SequencePonder::Ticket& ticket) {
    const auto deadline = IdleWorker::Clock::now()+3s;
    while (true) {
        auto report = session.status(ticket);
        if (report && report->error) std::rethrow_exception(report->error);
        if (report && report->state == IdleWorker::State::completed) return;
        require(IdleWorker::Clock::now() < deadline,"timed out waiting for sequence ponder");
        std::this_thread::sleep_for(1ms);
    }
}

SequenceMenu candidates(std::vector<CommandSequence> commands) {
    SequenceMenu menu;
    for (auto& sequence : commands) {
        menu.candidates.emplace_back();
        menu.candidates.back().commands = std::move(sequence);
    }
    return menu;
}

SequenceMenu menus(const FrozenMoves&, const Position& p) {
    if (p.tick == 1) return candidates({original,left,right});
    return candidates({follow});
}
auto enemies = [](const Position&) { return std::vector<MoveId>{9}; };
auto forecast = [](const Position&, const auto&) { return std::vector<MoveProbability>{{9,1}}; };
auto legal = [](const CommandSequence&) { return true; };
PonderKey key(const Position& p) { return {3,1,p.tick,4,5,6,std::to_string(p.route)}; }

Steps advance(const Position& p, const CommandSequence& commands, MoveId enemy) {
    require(enemy == 9, "opponent command changed");
    if (p.tick == 0) {
        require(commands == issued, "ponder must run the entire committed command first");
        return {{{1,0},1,0,false}};
    }
    if (p.tick == 1) {
        if (commands == original) return {{{2,0},1,0,false}};
        if (commands == left) return {{{2,1},1,.6,false}};
        if (commands == right) return {{{2,2},1,.1,false}};
        throw std::runtime_error("truncated or misdecoded search command");
    }
    require(commands == follow, "incorrect command on a deeper branch");
    return {{{3,0},1,p.route == 1 ? -.8 : p.route == 2 ? .9 : 0.,true}};
}

void direct_search() {
    auto model = std::make_shared<const FrozenMoves>();
    auto shallow = plan_sequence_counters(Position{1,0}, model, original, menus, enemies, forecast, advance, legal,
                                          SearchLimits{1,100,0,0});
    require(shallow.replaced && shallow.commands == left && shallow.depth == 1, "high bits of a four-frame command must survive");
    auto deep = plan_sequence_counters(Position{1,0}, model, original, menus, enemies, forecast, advance, legal,
                                       SearchLimits{2,100,0,0});
    require(deep.replaced && deep.commands == right && deep.depth == 2 && deep.comparison &&
            deep.comparison->lower_margin() > .89, "later inputs must change the decision and expose its margin");
    auto threshold = plan_sequence_counters(Position{1,0},model,original,menus,enemies,forecast,advance,legal,
                                            SearchLimits{2,100,0,0},.95);
    require(!threshold.replaced && threshold.comparison && threshold.commands == original,"respect the requested gain threshold");
    const auto illegal = [](const CommandSequence& commands){ return commands != right; };
    auto blocked = plan_sequence_counters(Position{1,0}, model, original, menus, enemies, forecast, advance, illegal,
                                          SearchLimits{2,100,0,0});
    require(!blocked.replaced && blocked.commands == original, "live legality applies to the entire sequence");
    auto absent = plan_sequence_counters(Position{1,0}, model, issued, menus, enemies, forecast, advance, legal);
    require(!absent.replaced && absent.commands == issued, "an unscored original command survives intact");
}

void incomplete_evidence() {
    auto model = std::make_shared<const FrozenMoves>();
    auto choice = plan_sequence_counters(Position{1,0}, model, original,
        [](const FrozenMoves&,const Position&){return candidates({right,original});},
        [](const Position&){return std::vector<MoveId>{1,2};},
        [](const Position&,const auto&){return std::vector<MoveProbability>{{1,.75},{2,.25}};},
        [](const Position&,const CommandSequence& cmd,MoveId enemy)->Steps {
            if (enemy == 2) return {};
            return {{{2,0},1,cmd == original ? .1 : .45,true}};
        }, legal, SearchLimits{1,20,0,0});
    require(!choice.replaced && choice.commands == original && choice.comparison &&
            choice.comparison->candidate.coverage == .75 && choice.comparison->lower_margin() < 0,
            "favorable shared evidence cannot assume missing outcomes have zero relative value");
}

void learned_proposals() {
    const CommandSituation observed{2,7,{1,4}};
    CommandSequenceModel repertoire(4);
    const std::vector<SequenceObservation> examples{{observed,left,.2},{observed,right,.3}};
    repertoire.observe_match("match-a",true,examples);
    repertoire.observe_match("match-b",true,examples);
    auto proposal = [&](const CommandSequenceModel::Snapshot& frozen,const Position&) {
        return frozen.propose(observed,original,0,[](const CommandSequence& cmd){return cmd==original || cmd==left || cmd==right;});
    };
    auto choice = plan_sequence_counters(Position{1,0},repertoire.freeze(),original,proposal,enemies,forecast,
                                         advance,legal,SearchLimits{1,100,0,0});
    require(choice.replaced && choice.commands == left && choice.comparison && choice.comparison->lower_margin() > .59,
            "the learned menu and the external unobserved incumbent must be scored together");
}

void frame_search() {
    auto model = std::make_shared<const FrozenMoves>();
    std::atomic<unsigned> menu_calls{}, advances{};
    auto reorder = [&](const FrozenMoves& m,const Position& p,IdleWorker::Work& work) {
        sequence_checkpoint(work)();
        if (p.tick == 1 && ++menu_calls % 2 == 0) return candidates({right,original,left});
        return menus(m,p);
    };
    auto simulate = [&](const Position& p,const CommandSequence& cmd,MoveId foe,IdleWorker::Work& work) {
        ++advances;
        if (!work.checkpoint()) return Steps{};
        return advance(p,cmd,foe);
    };
    SequencePonder session;
    auto start = std::make_shared<const Position>(Position{0,0});
    auto ticket = session.after_submit(start,issued,model,reorder,enemies,forecast,simulate,key,{{2,100,0,0},1});
    const auto actual = key({1,0});
    const auto waiting = session.next_decision(ticket,actual,model,original,legal);
    require(!waiting.replaced && waiting.commands == original && advances == 0, "front frame cannot advance an ungranted task");
    session.grant(ticket,IdleWorker::Clock::now()+2s);
    await(session,ticket);
    const auto hit = session.next_decision(ticket,actual,model,original,legal);
    require(hit.replaced && hit.commands == right && hit.depth == 2 && menu_calls >= 2,
            "iterative deepening must decode correctly when menu ordering changes");
    auto other_model = std::make_shared<const FrozenMoves>();
    require(!session.next_decision(ticket,actual,other_model,original,legal).replaced,"equal counters are not snapshot identity");
    auto stale = actual; ++stale.policy_revision;
    require(!session.next_decision(ticket,stale,model,original,legal).replaced,"a different base policy invalidates the decision");
    SequencePonder other_session;
    require(!other_session.next_decision(ticket,actual,model,original,legal).replaced,"ticket must not decode in another session");
    auto next = session.after_submit(start,issued,model,reorder,enemies,forecast,simulate,key);
    require(!session.next_decision(ticket,actual,model,original,legal).replaced,"a replacement invalidates the old search");
    session.cancel(next);
}

void release_plan_during_legality() {
    detail::SearchSequences dictionary;
    auto wide = candidates({original,right});
    for (unsigned i=0;i<256;++i) wide.candidates.push_back({{i,0,7}});
    const auto ids = dictionary.encode(wide);
    const auto winning = *dictionary.find(right);
    FramePonder frame;
    auto id = frame.after_submit(std::make_shared<const Position>(Position{0,0}),3000,
        [&](const Position&){return ids;},enemies,forecast,
        [&](const Position& p,MoveId cmd,MoveId)->Steps {
            if (!p.tick) return {{{1,0},1,0,false}};
            return {{{2,0},1,cmd==winning ? 1.0 : 0.,true}};
        },key,{{1,1000,0,0},1});
    frame.grant(id,FramePonder::Clock::now()+3s);
    const auto actual=key({1,0});
    const auto until=FramePonder::Clock::now()+3s;
    while (frame.status(id)->state != IdleWorker::State::completed) {
        require(FramePonder::Clock::now()<until,"timed out waiting for large plan");
        std::this_thread::sleep_for(1ms);
    }
    auto observed=frame.poll(id,actual);
    require(observed && observed->plan.candidates.size()==258,"large plan was not available");
    std::weak_ptr<const PonderedCounter> old=observed;
    observed.reset();

    std::promise<void> inside;
    auto entered=inside.get_future();
    auto cancel=std::async(std::launch::async,[&] {
        if (entered.wait_for(2s)!=std::future_status::ready) return false;
        frame.cancel(id);
        return true;
    });
    bool released_before_return=false;
    auto legality=[&](const CommandSequence&) {
        inside.set_value();
        const auto limit=FramePonder::Clock::now()+2s;
        while (!old.expired() && FramePonder::Clock::now()<limit) std::this_thread::sleep_for(1ms);
        released_before_return=old.expired();
        return true;
    };
    const auto result=detail::sequence_decision(dictionary,original,
        [&](MoveId incumbent){return frame.choice_bounds(id,actual,incumbent);},legality,0.);
    require(cancel.get() && released_before_return && !result.replaced && result.commands==original && !result.comparison,
            "frame legality must hold neither the complete plan nor cache locks across cancellation");
}

void encoding_checks_large_menus() {
    detail::SearchSequences dictionary;
    SequenceMenu many;
    for (unsigned i=0;i<140;++i) many.candidates.push_back({{9,i,7}});
    unsigned checks=0;
    struct Interrupted {};
    try { dictionary.encode(many,[&]{++checks;throw Interrupted{};}); }
    catch (const Interrupted&) {}
    require(checks==1 && dictionary.find({9,0,7}) && !dictionary.find({9,139,7}),
            "long sequence menus must yield before decoding every candidate");
}

void opponent_conditioned_sequences() {
    CommandSequenceModel repertoire(4);
    const CommandSituation situation{1,2,{}};
    repertoire.observe_match("observed",true,{{situation,left,{}},{situation,right,{}}});
    auto model=repertoire.freeze();
    OpponentModel opponent({"fixture","moves-v1","sparring"});
    for (int i=0;i<24;++i)
        opponent.commit_match(std::to_string(i),{{0,1},{3,3},{0,2},{3,4}},true);
    auto profile=opponent.freeze();
    auto context=[](const Position& p){return p.tick ? 3u : 0u;};
    auto enemy=[](const Position& p){return p.tick ? std::vector<MoveId>{3,4} : std::vector<MoveId>{1,2};};
    auto attack=[&](const CommandSequenceModel::Snapshot& m,const Position&){return m.propose(situation,original,0);};
    auto step=[](const Position& p,const CommandSequence& seq,MoveId foe)->Steps {
        if (!p.tick) {
            require(seq==issued,"opponent pondering changed the already submitted sequence");
            return {{{1,0},1.,0.,false}};
        }
        const double value=seq==original ? .2 : (seq==left)==(foe==3) ? 1. : -1.;
        return {{{2,0},1.,value,true}};
    };
    const SearchLimits limits{1,100,0,0.};
    for (MoveId previous : {1u,2u}) {
        auto decision=plan_sequence_against_opponent(Position{1,0},model,original,opponent,{previous},context,
                                                     attack,enemy,step,legal,limits);
        require(decision.replaced && decision.commands==(previous==1 ? left : right),"opponent history must select the full switch pattern");
    }
    const auto continuous=[](const Position&,const Position&){return true;};
    auto marginal=plan_sequence_against_opponent(Position{1,0},model,original,opponent,{1},context,
                                                 attack,enemy,step,legal,limits,continuous,0.);
    require(!marginal.replaced && marginal.commands==original,"zero contextual blend must use the opponent marginal");

    std::atomic<unsigned> background_menus{};
    auto interruptible=[&](const CommandSequenceModel::Snapshot& m,const Position&,IdleWorker::Work& work) {
        ++background_menus;
        return m.propose(situation,original,0,legal,sequence_checkpoint(work));
    };
    SequencePonder session;
    auto root=std::make_shared<const Position>(Position{0,0});
    auto ticket=session.after_submit_against_opponent(root,issued,model,profile,{},context,interruptible,enemy,step,key,
                                                       PonderLimits{limits,2},continuous,1.);
    session.grant(ticket,SequencePonder::Clock::now()+2s);
    await(session,ticket);
    const auto actual=key({1,0});
    auto query=[&](const std::vector<MoveId>& observed){ return session.next_decision(ticket,actual,model,profile,observed,original,legal); };
    require(background_menus>=2 && query({1}).commands==left && query({2}).commands==right,
            "two histories at the same visible decision must decode to different full sequences");
    require(!query({99}).replaced && !session.next_decision(ticket,actual,model,original,legal).replaced,
            "wrong observed history or absent opponent snapshot must fall back");
    opponent.commit_match("new",{{3,4}},true);
    auto newer_opponent=opponent.freeze();
    require(!session.next_decision(ticket,actual,model,newer_opponent,{1},original,legal).replaced,
            "a ticket must not reuse the old opponent profile");
    repertoire.observe_match("new",true,{{situation,left,{}}});
    auto newer_model=repertoire.freeze();
    require(!session.next_decision(ticket,actual,newer_model,profile,{1},original,legal).replaced,
            "a ticket must not reuse an older proposal snapshot");

    auto round_key=[](const Position& p){auto k=key(p);if (p.tick) ++k.round;return k;};
    auto continued=[](const Position& p,const Position&){return p.tick!=0;};
    auto reset=session.after_submit_against_opponent(root,issued,model,profile,{},context,attack,enemy,step,round_key,
                                                     PonderLimits{limits,2},continued);
    session.grant(reset,SequencePonder::Clock::now()+2s); await(session,reset);
    auto next_round=round_key({1,0});
    auto clean=session.next_decision(reset,next_round,model,profile,{},original,legal);
    auto stale=session.next_decision(reset,next_round,model,profile,{1},original,legal);
    require(clean.depth==1 && !clean.replaced && clean.commands==original && stale.depth==0,
            "a round discontinuity must publish a plan with cleared opponent history");
}

void observed_return_alone_does_not_override_the_policy() {
    CommandSequenceModel learned(4,4.,2);
    const CommandSituation state{0,0,{7}};
    const CommandSequence base(4,7), alternative{7,3,7,0};
    for (int i=0; i<2; ++i) {
        learned.observe_match("winning"+std::to_string(i),true,{{state,alternative,0.8}});
        learned.observe_match("losing"+std::to_string(i),true,{{state,base,-0.8}});
    }
    const auto model=learned.freeze();
    auto menus=[&](const auto& snapshot,int){return snapshot.propose(state,base,4);};
    auto observed=menus(*model,0);
    require(observed.by_value().commands==alternative && *observed.by_value().advantage>0.5,
            "fixture requires contrasting returns from disjoint groups of matches");
    const auto decision=plan_sequence_counters(0,model,base,menus,
        [](int){return std::vector<MoveId>{1};},
        [](int,const auto&){return std::vector<MoveProbability>{{1,1.0}};},
        [](int,const CommandSequence&,MoveId){return std::vector<ForwardOutcome<int>>{{0,1.0,0.0,true}};},
        [](const auto&){return true;},SearchLimits{1,8,0,0.0});
    require(!decision.replaced && decision.commands==base,
            "a historical return gap must not overturn a tie in matched forward branches");
}
}

int main() try {
    direct_search(); incomplete_evidence(); learned_proposals(); frame_search();
    release_plan_during_legality(); encoding_checks_large_menus(); opponent_conditioned_sequences();
    observed_return_alone_does_not_override_the_policy();
    std::cout << "Sequence search contracts passed\n";
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
