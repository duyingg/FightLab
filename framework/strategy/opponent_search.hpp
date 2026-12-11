#pragma once
#include "lookahead.hpp"
#include "opponent_model.hpp"

namespace fightlab::strategy {
namespace detail {
struct SameSequence {
    template<class State>
    bool operator()(const State &,const State &) const { return true; }
};
inline std::vector<MoveId> recent_suffix(const std::vector<MoveId> &recent) {
    return {recent.end()-std::min<std::size_t>(recent.size(),2),recent.end()};
}
inline std::vector<MoveId> after_move(const std::vector<MoveId> &recent,MoveId move) {
    if (recent.empty()) return {move};
    return {recent.back(),move};
}
template<class Profile,class ReadContext,class Check=NoCheckpoint>
std::vector<MoveProbability> profile_forecast(const Profile &profile,ReadContext read_context,
                                              const std::vector<MoveId> &recent,const std::vector<MoveId> &legal,
                                              double context_weight,Check check={}) {
    if (context_weight==0) return profile.marginal(legal);
    auto contextual=profile.predict(read_context(),recent,legal);
    if (context_weight==1) return contextual;
    std::vector<MoveProbability> result;
    result.reserve(legal.size());
    PeriodicCheckpoint<Check> poll{check};
    for (MoveId move:legal) {poll();result.push_back({move,0.});}
    auto combine=[&](const auto &source,double weight) {
        const double scale=std::max(1.,probability_mass(source,check));
        std::vector<bool> seen(legal.size());
        for (auto p:source) {
            poll();
            const auto it=std::lower_bound(legal.begin(),legal.end(),p.move);
            if (it==legal.end() || *it!=p.move) throw std::invalid_argument("illegal move in profile distribution");
            const auto index=std::size_t(it-legal.begin());
            if (seen[index]) throw std::invalid_argument("duplicate move in profile distribution");
            seen[index]=true;
            result[index].probability+=weight*p.probability/scale;
        }
    };
    combine(contextual,context_weight);
    combine(profile.marginal(legal),1.-context_weight);
    return result;
}
} // namespace detail

// The adapter supplies public state, legal moves, and a forkable simulator or
// empirical joint outcomes. The framework carries the opponent's predicted
// history separately on each branch; it never commits imaginary matches.
template<class State,class Context,class OwnMoves,class OpponentMoves,class Advance,
         class SameSequence=detail::SameSequence>
CounterPlan plan_against_opponent(const State &state,const OpponentModel &opponent,
                                  const std::vector<MoveId> &recent,Context &&context,
                                  OwnMoves &&own,OpponentMoves &&enemy,Advance &&advance,
                                  const SearchLimits &limits={},SameSequence continues={},
                                  double context_weight=1.) {
    if (!std::isfinite(context_weight) || context_weight<0 || context_weight>1)
        throw std::invalid_argument("context forecast weight must be in [0,1]");
    struct Position {
        State world;
        std::vector<MoveId> recent;
    };
    Position start{state,detail::recent_suffix(recent)};
    const auto profile=opponent.read();
    auto predict=[&](const Position &p,const std::vector<MoveId> &legal) {
        return detail::profile_forecast(profile,[&]{return context(p.world);},p.recent,legal,context_weight);
    };
    auto step=[&](const Position &p,MoveId self,MoveId other) {
        auto outcomes=advance(p.world,self,other);
        std::vector<ForwardOutcome<Position>> branches;
        branches.reserve(outcomes.size());
        for (auto &outcome:outcomes) {
            std::vector<MoveId> history;
            if (!outcome.terminal && continues(p.world,outcome.next)) history=detail::after_move(p.recent,other);
            branches.push_back({{std::move(outcome.next),std::move(history)},outcome.probability,
                                outcome.value,outcome.terminal});
        }
        return branches;
    };
    return plan_counters(start,[&](const Position &p){return own(p.world);},
                         [&](const Position &p){return enemy(p.world);},predict,step,limits);
}
} // namespace fightlab::strategy
