#pragma once
#include "idle_worker.hpp"
#include "lookahead.hpp"
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <type_traits>

namespace fightlab::strategy {
struct PonderKey {
    std::uint64_t match, round, tick, policy_revision, opponent_revision, dynamics_revision;
    // Exact canonical decision state, including acting seat, input buffers and
    // relevant move history. A coarse opponent-model context is insufficient.
    std::string state_identity;
    std::vector<MoveId> recent_opponent_moves{};
    auto fields() const {
        return std::tie(match,round,tick,policy_revision,opponent_revision,dynamics_revision,state_identity,recent_opponent_moves);
    }
    bool operator==(const PonderKey &other) const { return fields()==other.fields(); }
    bool operator<(const PonderKey &other) const { return fields()<other.fields(); }
};
struct PonderLimits {
    SearchLimits search{6,16384,4,0.};
    std::size_t target_count=4; // most probable distinct future decision states; zero includes all
    IdleWorker::Clock::duration minimum_advance_time{}; // required remaining time for a new simulator call
};
struct PonderedCounter {
    MoveId committed;
    PonderKey key;
    double reach_probability;
    CounterPlan plan;
};
struct FrameDecision {
    MoveId move;
    bool pondered;
    unsigned depth;
};
struct CounterChoiceBounds {
    MoveId choice;
    unsigned depth;
    ValueRange candidate, incumbent;
};
namespace detail {
inline std::optional<CounterChoiceBounds> counter_choice_bounds(const CounterPlan& plan,MoveId incumbent) {
    if (!plan.depth || !plan.choice) return {};
    // CounterSearch publishes candidates in sorted legal move order.
    auto find = [&](MoveId id) -> const CounterCandidate* {
        const auto it = std::lower_bound(plan.candidates.begin(),plan.candidates.end(),id,
            [](const CounterCandidate& c,MoveId move){ return c.move < move; });
        return it != plan.candidates.end() && it->move == id ? &*it : nullptr;
    };
    const auto chosen = find(*plan.choice), original = find(incumbent);
    if (!chosen || !original) return {};
    return CounterChoiceBounds{*plan.choice,plan.depth,chosen->result,original->result};
}
struct PonderCancelled {};
struct PonderGate {
    IdleWorker::Work *work;
    void operator()() const { if (!work->checkpoint()) throw PonderCancelled{}; }
};
}

class FramePonder {
    struct Generation {
        IdleWorker::Ticket ticket{};
        std::mutex results_mutex;
        std::map<PonderKey,std::shared_ptr<const PonderedCounter>> results;
    };
    // The worker is destroyed first, so an in-flight callback can wind down
    // before the session's synchronization and cached results are destroyed.
    mutable std::mutex commands_;
    std::shared_ptr<Generation> current_;
    IdleWorker worker_;

    static void permit(IdleWorker::Work &work) {
        if (!work.checkpoint()) throw detail::PonderCancelled{};
    }
    static bool future_of(const PonderKey &origin,const PonderKey &next) {
        return origin.match==next.match && origin.policy_revision==next.policy_revision &&
               origin.opponent_revision==next.opponent_revision && origin.dynamics_revision==next.dynamics_revision &&
               (next.round>origin.round || (next.round==origin.round && next.tick>origin.tick));
    }
    template<class Extract>
    auto inspect(IdleWorker::Ticket ticket,const PonderKey &key,Extract extract) const
        -> decltype(extract(std::declval<const std::shared_ptr<const PonderedCounter>&>())) {
        std::unique_lock generation(commands_,std::try_to_lock);
        if (!generation.owns_lock() || !current_ || current_->ticket!=ticket) return {};
        std::unique_lock results(current_->results_mutex,std::try_to_lock);
        if (!results.owns_lock()) return {};
        const auto it=current_->results.find(key);
        if (it==current_->results.end()) return {};
        return extract(it->second);
    }
public:
    using Ticket=IdleWorker::Ticket;
    using Clock=IdleWorker::Clock;
    // Call after the action is already submitted. Inference, key derivation,
    // branching and scoring run on the worker after grant(), never here.
    template<class State,class OwnMoves,class OpponentMoves,class Forecast,class Advance,class KeyOf>
    Ticket after_submit(std::shared_ptr<const State> snapshot,MoveId committed,OwnMoves own,
                        OpponentMoves enemy,Forecast predict,Advance advance,KeyOf key_of,PonderLimits limits={}) {
        if (!snapshot || !limits.search.depth || limits.minimum_advance_time<Clock::duration::zero() ||
            !std::isfinite(limits.search.downside_weight) ||
            limits.search.downside_weight<0 || limits.search.downside_weight>1)
            throw std::invalid_argument("invalid ponder snapshot or limits");
        auto run=std::make_shared<Generation>();
        auto job=[run,snapshot=std::move(snapshot),committed,own=std::move(own),enemy=std::move(enemy),
                  predict=std::move(predict),advance=std::move(advance),key_of=std::move(key_of),
                  limits](IdleWorker::Work &work) mutable {
            using Steps=std::vector<ForwardOutcome<State>>;
            using JointKey=std::tuple<PonderKey,MoveId,MoveId>;
            std::map<JointKey,Steps> cached_steps;
            std::size_t visits=0;
            detail::PonderGate check{&work};
            detail::PeriodicCheckpoint<detail::PonderGate> pulse{check};
            auto read_key=[&](const State &state) {
                permit(work);
                auto key=key_of(state);
                if (key.state_identity.empty()) throw std::invalid_argument("a complete ponder state key is required");
                return key;
            };
            auto own_checked=[&](const State &state){
                permit(work);
                if constexpr(std::is_invocable_v<OwnMoves&,const State&,IdleWorker::Work&>) return own(state,work);
                else return own(state);
            };
            auto enemy_checked=[&](const State &state){permit(work);return enemy(state);};
            auto forecast_checked=[&](const State &state,const std::vector<MoveId> &menu){
                permit(work);
                if constexpr(std::is_invocable_v<Forecast&,const State&,const std::vector<MoveId>&,IdleWorker::Work&>)
                    return predict(state,menu,work);
                else return predict(state,menu);
            };
            auto step=[&](const State &state,MoveId ours,MoveId theirs)->const Steps& {
                if (visits==limits.search.joint_evaluations) throw detail::BudgetLimitReached{};
                ++visits;
                JointKey key{read_key(state),ours,theirs};
                auto found=cached_steps.find(key);
                if (found!=cached_steps.end()) return found->second;
                if (!work.checkpoint(limits.minimum_advance_time)) throw detail::PonderCancelled{};
                Steps outcomes;
                auto take=[&](auto &&source) {
                    if constexpr(std::is_rvalue_reference_v<decltype(source)> &&
                                 !std::is_const_v<std::remove_reference_t<decltype(source)>>)
                        outcomes=std::move(source);
                    else {
                        outcomes.reserve(source.size());
                        for (const auto &outcome:source) {pulse();outcomes.push_back(outcome);}
                    }
                };
                if constexpr(std::is_invocable_v<Advance&,const State&,MoveId,MoveId,IdleWorker::Work&>)
                    take(advance(state,ours,theirs,work));
                else take(advance(state,ours,theirs));
                if (work.cancelled()) throw detail::PonderCancelled{};
                return cached_steps.emplace(std::move(key),std::move(outcomes)).first->second;
            };
            // Nodes of cached_steps own these positions until this job retires.
            struct Target { PonderKey key; const State *state; double probability; bool deepen=true; };
            try {
                const auto origin=read_key(*snapshot);
                auto legal=enemy_checked(*snapshot);
                detail::order_moves(legal,check);
                auto forecast=detail::ranked_forecast(legal,forecast_checked(*snapshot,legal),check);
                if (limits.search.opponent_width && forecast.size()>limits.search.opponent_width)
                    forecast.resize(limits.search.opponent_width);
                std::vector<Target> targets;
                std::map<PonderKey,std::size_t> indices;
                for (auto p:forecast) {
                    pulse();
                    if (p.probability==0) continue;
                    const auto &outcomes=step(*snapshot,committed,p.move);
                    const double scale=std::max(1.,detail::probability_mass(outcomes,check));
                    for (const auto &outcome:outcomes) {
                        pulse();
                        if (outcome.terminal || outcome.probability==0) continue;
                        auto key=read_key(outcome.next);
                        if (!future_of(origin,key)) continue;
                        double mass=p.probability*outcome.probability/scale;
                        auto [index,fresh]=indices.emplace(key,targets.size());
                        if (fresh) targets.push_back({std::move(key),&outcome.next,mass});
                        else targets[index->second].probability+=mass;
                    }
                }
                std::sort(targets.begin(),targets.end(),[&](const Target &a,const Target &b) {
                    pulse();
                    return a.probability!=b.probability ? a.probability>b.probability : a.key<b.key;
                });
                const auto selected=limits.target_count ? std::min(limits.target_count,targets.size()) : targets.size();
                for (unsigned depth=1;;++depth) {
                    bool more=false;
                    for (std::size_t i=0;i<selected;++i) {
                        pulse();
                        auto &target=targets[i];
                        if (!target.deepen) continue;
                        permit(work);
                        detail::CounterSearch<State,decltype(own_checked),decltype(enemy_checked),
                            decltype(forecast_checked),decltype(step),detail::PonderGate> search{
                                own_checked,enemy_checked,forecast_checked,step,limits.search,0,false,check};
                        CounterPlan plan;
                        plan.choice=search.decide(*target.state,depth,&plan).move;
                        plan.depth=depth;
                        plan.joint_evaluations=search.calls;
                        target.deepen=plan.choice.has_value() && search.frontier;
                        more|=target.deepen;
                        if (!plan.choice) continue;
                        permit(work);
                        auto ready=std::make_shared<const PonderedCounter>(
                            PonderedCounter{committed,target.key,target.probability,std::move(plan)});
                        {
                            std::lock_guard lock(run->results_mutex);
                            std::swap(run->results[target.key],ready);
                        }
                    }
                    if (!more || depth==limits.search.depth) break;
                }
            } catch (const detail::PonderCancelled &) {
                return;
            } catch (const detail::BudgetLimitReached &) {
                // A previous complete depth remains available for each target.
                return;
            }
        };
        auto task=std::make_shared<decltype(job)>(std::move(job));
        std::lock_guard lock(commands_);
        run->ticket=worker_.start([task](IdleWorker::Work &work){(*task)(work);});
        worker_.retire(std::exchange(current_,run));
        return run->ticket;
    }
    void grant(Ticket ticket,Clock::time_point until,Clock::duration reserve={}) {
        worker_.grant(ticket,until,reserve);
    }
    void withdraw(Ticket ticket) { worker_.withdraw(ticket); }
    void cancel(Ticket ticket) {
        std::lock_guard lock(commands_);
        if (current_ && current_->ticket==ticket) worker_.retire(std::move(current_));
        worker_.cancel(ticket);
    }
    auto status(Ticket ticket) const { return worker_.status(ticket); }
    std::shared_ptr<const PonderedCounter> poll(Ticket ticket,const PonderKey &actual) const {
        return inspect(ticket,actual,[](const auto &ready){return ready;});
    }
    // Extract only two fixed-size value intervals. The caller never owns the cached plan.
    std::optional<CounterChoiceBounds> choice_bounds(Ticket ticket,const PonderKey& actual,MoveId incumbent) const {
        return inspect(ticket,actual,[incumbent](const auto& ready){return detail::counter_choice_bounds(ready->plan,incumbent);});
    }
    // Copy only the command and depth on the frame thread. The user-provided
    // legality check runs after releasing both try-locks.
    template<class IsLegal>
    FrameDecision next_decision(Ticket ticket,const PonderKey &actual,MoveId baseline,IsLegal is_legal) const {
        const auto hit=inspect(ticket,actual,[](const auto &ready)->std::optional<FrameDecision> {
            return FrameDecision{*ready->plan.choice,true,ready->plan.depth};
        });
        if (hit && is_legal(hit->move)) return *hit;
        return {baseline,false,0};
    }
};
} // namespace fightlab::strategy
