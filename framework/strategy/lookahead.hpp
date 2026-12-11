#pragma once
#include "move.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace fightlab::strategy {
struct SearchLimits {
    unsigned depth=2;
    std::size_t joint_evaluations=4096;
    std::size_t opponent_width=4; // 0 includes every forecast move
    double downside_weight=0.;    // 0: expectation; 1: worst opponent choice, including omitted mass
};
struct ValueRange {
    double lower=-1., upper=1., coverage=0.;
};
struct CounterBranch {
    MoveProbability opponent;
    ValueRange result;
};
struct CounterCandidate {
    MoveId move;
    ValueRange result;
    std::vector<CounterBranch> branches;
};
struct CounterPlan {
    unsigned depth{};
    std::size_t joint_evaluations{};
    bool budget_exhausted{};
    std::optional<MoveId> choice;
    std::vector<MoveProbability> opponent;
    std::vector<CounterCandidate> candidates;
};
struct ResponseComparison {
    double opponent_mass;
    double lower_margin, upper_margin; // relative utility on commonly supported opponent moves
};
inline std::optional<ResponseComparison> compare_responses(const CounterPlan &plan,MoveId move,MoveId alternative) {
    if (move==alternative) return std::nullopt;
    auto find=[&](MoveId id) {
        return std::find_if(plan.candidates.begin(),plan.candidates.end(),
                            [id](const auto &c){return c.move==id;});
    };
    const auto a=find(move), b=find(alternative);
    if (a==plan.candidates.end() || b==plan.candidates.end()) return std::nullopt;
    if (a->branches.size()!=b->branches.size()) throw std::invalid_argument("inconsistent counter plan branches");
    ResponseComparison shared{};
    for (std::size_t i=0;i<a->branches.size();++i) {
        const auto &first=a->branches[i], &second=b->branches[i];
        if (first.opponent.move!=second.opponent.move || first.opponent.probability!=second.opponent.probability)
            throw std::invalid_argument("different opponent forecasts in the same counter plan");
        if (first.result.coverage<1.-1e-12 || second.result.coverage<1.-1e-12) continue;
        const double p=first.opponent.probability;
        shared.opponent_mass+=p;
        shared.lower_margin+=p*(first.result.lower-second.result.upper);
        shared.upper_margin+=p*(first.result.upper-second.result.lower);
    }
    if (shared.opponent_mass==0) return std::nullopt;
    shared.lower_margin/=shared.opponent_mass;
    shared.upper_margin/=shared.opponent_mass;
    return shared;
}
namespace detail {
struct NoCheckpoint { void operator()() const noexcept {} };
// The synchronous planner compiles this out. A background comparison or
// validation pass must also yield when an adapter returns a very large table.
template<class Check> struct PeriodicCheckpoint {
    Check &check;
    unsigned since{};
    void operator()() {
        if constexpr(!std::is_same_v<std::decay_t<Check>,NoCheckpoint>)
            if (++since==32) { since=0; check(); }
    }
};
template<class Check=NoCheckpoint>
void order_moves(std::vector<MoveId> &moves,Check check={}) {
    PeriodicCheckpoint<Check> poll{check};
    std::sort(moves.begin(),moves.end(),[&](MoveId a,MoveId b){poll();return a<b;});
    for (std::size_t i=1;i<moves.size();++i) {
        poll();
        if (moves[i]==moves[i-1]) throw std::invalid_argument("duplicate legal move");
    }
}
template<class Distribution,class Check=NoCheckpoint>
double probability_mass(const Distribution &distribution,Check check={}) {
    double total=0;
    PeriodicCheckpoint<Check> poll{check};
    for (const auto &outcome:distribution) {
        poll();
        if (!std::isfinite(outcome.probability) || outcome.probability<0)
            throw std::invalid_argument("invalid outcome probability");
        total+=outcome.probability;
    }
    if (total>1.+1e-9) throw std::invalid_argument("probability mass exceeds one");
    return total;
}
template<class Check=NoCheckpoint>
std::vector<MoveProbability> ranked_forecast(const std::vector<MoveId> &sorted_legal,
                                             std::vector<MoveProbability> probabilities,Check check={}) {
    const double scale=std::max(1.,probability_mass(probabilities,check));
    std::vector<MoveId> seen;
    seen.reserve(probabilities.size());
    PeriodicCheckpoint<Check> poll{check};
    for (auto &p:probabilities) {
        poll();
        if (!std::binary_search(sorted_legal.begin(),sorted_legal.end(),p.move))
            throw std::invalid_argument("opponent forecast contains an illegal move");
        seen.push_back(p.move);
        p.probability/=scale;
    }
    order_moves(seen,check);
    std::sort(probabilities.begin(),probabilities.end(),[&](const auto &a,const auto &b) {
        poll();
        return a.probability!=b.probability ? a.probability>b.probability : a.move<b.move;
    });
    return probabilities;
}
// Missing probability retains the whole utility interval. The coverage field
// counts only the probability supported through the requested depth.
struct WeightedResults {
    double mass{}, lower{}, upper{}, coverage{}, worst_lower=1., worst_upper=1.;
    void add(double probability,ValueRange result) {
        if (probability==0) return;
        mass+=probability;
        lower+=probability*result.lower;
        upper+=probability*result.upper;
        coverage+=probability*result.coverage;
        worst_lower=std::min(worst_lower,result.lower);
        worst_upper=std::min(worst_upper,result.upper);
    }
    ValueRange finish(double downside=0.) const {
        const double missing=std::max(0.,1.-mass);
        // Absorb floating-point summation error only. An omitted move with
        // real mass must still contribute its bounds to both expectation and risk.
        const double worst=missing>1e-12 ? -1. : worst_lower;
        return {std::clamp((1.-downside)*(lower-missing)+downside*worst,-1.,1.),
                std::clamp((1.-downside)*(upper+missing)+downside*worst_upper,-1.,1.),
                std::clamp(coverage,0.,1.)};
    }
};
struct BudgetLimitReached {};
struct Decision {
    std::optional<MoveId> move;
    ValueRange value;
};
template<class State,class OwnMoves,class OpponentMoves,class Forecast,class Advance,class Check=NoCheckpoint>
struct CounterSearch {
    OwnMoves &own_moves;
    OpponentMoves &opponent_moves;
    Forecast &predict;
    Advance &advance;
    const SearchLimits &limits;
    std::size_t calls{};
    bool frontier{};
    Check check{};

    ValueRange joint_value(const State &state,MoveId own,MoveId enemy,unsigned depth) {
        if (calls==limits.joint_evaluations) throw BudgetLimitReached{};
        ++calls;
        decltype(auto) outcomes=advance(state,own,enemy);
        const double scale=std::max(1.,probability_mass(outcomes,check));
        WeightedResults result;
        PeriodicCheckpoint<Check> poll{check};
        for (const auto &outcome:outcomes) {
            poll();
            if (outcome.probability==0) continue;
            if (!std::isfinite(outcome.value) || outcome.value < -1. || outcome.value > 1.)
                throw std::invalid_argument("state utility must be finite and in [-1,1]");
            ValueRange branch{outcome.value,outcome.value,1.};
            if (!outcome.terminal) {
                if (depth==1) frontier=true;
                else branch=decide(outcome.next,depth-1).value;
            }
            result.add(outcome.probability/scale,branch);
        }
        return result.finish();
    }

    Decision decide(const State &state,unsigned depth,CounterPlan *report=nullptr) {
        auto own=own_moves(state), legal=opponent_moves(state);
        order_moves(own,check); order_moves(legal,check);
        if (own.empty() || legal.empty()) return {};
        auto probabilities=ranked_forecast(legal,predict(state,legal),check);
        PeriodicCheckpoint<Check> poll{check};
        if (report) {
            report->opponent.reserve(probabilities.size());
            for (const auto &p:probabilities) { poll();report->opponent.push_back(p); }
        }
        if (limits.opponent_width && probabilities.size()>limits.opponent_width)
            probabilities.resize(limits.opponent_width);
        Decision best;
        for (auto move:own) {
            poll();
            WeightedResults accumulated;
            CounterCandidate candidate{move,{},{}};
            for (auto p:probabilities) {
                poll();
                if (p.probability==0) continue;
                auto value=joint_value(state,move,p.move,depth);
                accumulated.add(p.probability,value);
                if (report) candidate.branches.push_back({p,value});
            }
            auto value=accumulated.finish(limits.downside_weight);
            if (value.coverage>0 && (!best.move || value.lower>best.value.lower ||
                (value.lower==best.value.lower && value.coverage>best.value.coverage)))
                best={move,value};
            if (report) {
                candidate.result=value;
                report->candidates.push_back(std::move(candidate));
            }
        }
        return best;
    }
};
} // namespace detail

// Each joint step starts from the same position. The callbacks must model a
// branch by value or fork it, and must not advance the live match or learn
// from the branch. An empty outcome list represents an unobserved joint move.
template<class State,class OwnMoves,class OpponentMoves,class Forecast,class Advance>
CounterPlan plan_counters(const State &state, OwnMoves &&own, OpponentMoves &&enemy, Forecast &&forecast,
                          Advance &&advance, const SearchLimits &limits = {}) {
    if (!limits.depth || !std::isfinite(limits.downside_weight) ||
        limits.downside_weight<0 || limits.downside_weight>1)
        throw std::invalid_argument("invalid counter search limits");
    detail::CounterSearch<State,OwnMoves,OpponentMoves,Forecast,Advance> search{own,enemy,forecast,advance,limits};
    CounterPlan result;
    for (unsigned d=1;;++d) {
        CounterPlan layer;
        search.frontier=false;
        try { layer.choice=search.decide(state,d,&layer).move; }
        catch (const detail::BudgetLimitReached &) { result.budget_exhausted=true; break; }
        layer.depth=d;
        bool supported=layer.choice.has_value();
        if (supported || !result.choice) result=std::move(layer);
        if (!supported || !search.frontier || d==limits.depth) break;
    }
    result.joint_evaluations=search.calls;
    return result;
}
} // namespace fightlab::strategy
