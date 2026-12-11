#pragma once

#include "command_sequence.hpp"
#include "opponent_ponder.hpp"

#include <limits>

namespace fightlab::strategy {

struct SequenceComparison {
    ValueRange candidate, incumbent;
    double lower_margin() const { return candidate.lower - incumbent.upper; }
    double upper_margin() const { return candidate.upper - incumbent.lower; }
};

struct SequenceDecision {
    CommandSequence commands;
    bool replaced = false;
    unsigned depth = 0;
    std::optional<SequenceComparison> comparison;
};

namespace detail {
// A search or match owns this append-only dictionary. The existing search engine
// receives short handles; only whole sequences cross the simulator boundary.
class SearchSequences {
public:
    static constexpr MoveId committed = (std::numeric_limits<MoveId>::max)();

    template<class Check=NoCheckpoint>
    std::vector<MoveId> encode(const SequenceMenu& menu,Check check={}) {
        std::vector<MoveId> ids;
        ids.reserve(menu.candidates.size());
        PeriodicCheckpoint<Check> pulse{check};
        for (const auto& candidate : menu.candidates) {
            pulse();
            const auto& commands = candidate.commands;
            if (commands.empty()) throw std::invalid_argument("empty command sequence in a search menu");
            std::lock_guard lock(mutex_);
            const auto existing = by_commands_.find(commands);
            if (existing != by_commands_.end()) { ids.push_back(existing->second); continue; }
            if (by_id_.size() >= committed) throw std::length_error("sequence search vocabulary exhausted");
            const auto id = static_cast<MoveId>(by_id_.size());
            auto inserted = by_commands_.emplace(commands, id).first;
            try { by_id_.push_back(&inserted->first); }
            catch (...) { by_commands_.erase(inserted); throw; }
            ids.push_back(id);
        }
        return ids;
    }

    const CommandSequence& decode(MoveId id) const {
        std::lock_guard lock(mutex_);
        return *by_id_.at(id); // map keys are immutable and stable across inserts.
    }

    std::optional<MoveId> find(const CommandSequence& commands) const {
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return {};
        const auto found = by_commands_.find(commands);
        if (found == by_commands_.end()) return {};
        return found->second;
    }
    const CommandSequence* try_decode(MoveId id) const {
        std::unique_lock lock(mutex_, std::try_to_lock);
        return lock.owns_lock() && id < by_id_.size() ? by_id_[id] : nullptr;
    }

private:
    mutable std::mutex mutex_;
    std::map<CommandSequence,MoveId> by_commands_;
    std::vector<const CommandSequence*> by_id_;
};

inline void validate_sequence_margin(double minimum) {
    if (!std::isfinite(minimum) || minimum < 0) throw std::invalid_argument("invalid minimum sequence gain");
}

template<class Read,class IsLegal>
SequenceDecision sequence_decision(const SearchSequences& dictionary,const CommandSequence& incumbent,
                                   Read read,IsLegal& legal,double minimum) {
    SequenceDecision result{incumbent,false,0,{}};
    const auto original = dictionary.find(incumbent);
    if (!original) return result;
    const auto bounds = read(*original);
    if (!bounds) return result;
    result.depth = bounds->depth;
    if (bounds->choice == *original || bounds->candidate.coverage <= 0 || bounds->incumbent.coverage <= 0) return result;
    result.comparison = SequenceComparison{bounds->candidate,bounds->incumbent};
    if (result.comparison->lower_margin() <= minimum) return result;
    const auto* proposed = dictionary.try_decode(bounds->choice);
    if (!proposed || !legal(*proposed)) return result;
    // The legality callback may overlap cancellation or a deeper publication.
    const auto current = read(*original);
    if (!current || current->choice != bounds->choice) return {incumbent,false,0,{}};
    result.depth = current->depth;
    result.comparison = SequenceComparison{current->candidate,current->incumbent};
    if (current->candidate.coverage > 0 && current->incumbent.coverage > 0 && result.comparison->lower_margin() > minimum) {
        result.commands = *proposed;
        result.replaced = true;
    }
    return result;
}

template<class State,class Model,class Menus,class Advance,class IsLegal,class Planner>
SequenceDecision run_sequence_plan(const std::shared_ptr<const Model>& model,const CommandSequence& incumbent,
        Menus& menus,Advance& advance,IsLegal& legal,double minimum_gain,Planner planner) {
    validate_sequence_margin(minimum_gain);
    if (!model) throw std::invalid_argument("a frozen sequence model is required");
    SearchSequences dictionary;
    auto own = [&](const State& s){ return dictionary.encode(menus(*model,s)); };
    auto step = [&](const State& s,MoveId id,MoveId foe)->decltype(auto) {
        return advance(s,dictionary.decode(id),foe);
    };
    auto plan = planner(own,step);
    return sequence_decision(dictionary,incumbent,[&](MoveId id){return counter_choice_bounds(plan,id);},legal,minimum_gain);
}

struct SequenceSnapshotIdentity {
    std::weak_ptr<const void> owner;
    const void* address{};
    template<class T> void bind(const std::shared_ptr<const T>& snapshot) { owner=snapshot; address=snapshot.get(); }
    template<class T> bool matches(const std::shared_ptr<const T>& snapshot) const {
        return snapshot && address==snapshot.get() && !owner.owner_before(snapshot) && !snapshot.owner_before(owner);
    }
};

template<class State,class Model,class Menus>
auto background_sequence_menu(std::shared_ptr<SearchSequences> dictionary,std::shared_ptr<const Model> model,Menus menus) {
    return [dictionary=std::move(dictionary),model=std::move(model),menus=std::move(menus)]
        (const State& state,IdleWorker::Work& work) mutable {
        PonderGate check{&work};
        if constexpr (std::is_invocable_v<Menus&,const Model&,const State&,IdleWorker::Work&>)
            return dictionary->encode(menus(*model,state,work),check);
        else return dictionary->encode(menus(*model,state),check);
    };
}

template<class State,class Advance>
auto background_sequence_step(std::shared_ptr<SearchSequences> dictionary,CommandSequence sent,Advance advance) {
    return [dictionary=std::move(dictionary),sent=std::move(sent),advance=std::move(advance)]
        (const State& state,MoveId id,MoveId foe,IdleWorker::Work& work) mutable -> decltype(auto) {
        const auto& commands = id == SearchSequences::committed ? sent : dictionary->decode(id);
        if constexpr (std::is_invocable_v<Advance&,const State&,const CommandSequence&,MoveId,IdleWorker::Work&>)
            return advance(state,commands,foe,work);
        else return advance(state,commands,foe);
    };
}
} // namespace detail

// Pass this callback to a frozen proposal model when it ranks a large menu on the worker.
inline auto sequence_checkpoint(IdleWorker::Work& work) { return detail::PonderGate{&work}; }

// menus(frozen_model, state) returns the SequenceMenu for that hypothetical decision,
// including the normal policy's proposal. advance receives every physical frame of the command.
template<class State,class Model,class Menus,class Opponents,class Forecast,class Advance,class IsLegal>
SequenceDecision plan_sequence_counters(const State& state,std::shared_ptr<const Model> model,
        const CommandSequence& incumbent,Menus menus,Opponents opponents,Forecast forecast,
        Advance advance,IsLegal legal,SearchLimits limits={},double minimum_gain=0.) {
    return detail::run_sequence_plan<State>(model,incumbent,menus,advance,legal,minimum_gain,[&](auto& own,auto& step) {
        return plan_counters(state,own,opponents,forecast,step,limits);
    });
}

// Pass the match's frozen ForecastBlend::context_weight() to use its calibrated forecast.
template<class State,class Model,class Context,class Menus,class Opponents,class Advance,class IsLegal,
         class Continues=detail::SameSequence>
SequenceDecision plan_sequence_against_opponent(const State& state,std::shared_ptr<const Model> model,const CommandSequence& incumbent,
        const OpponentModel& opponent,const std::vector<MoveId>& recent,Context context,Menus menus,Opponents opponents,
        Advance advance,IsLegal legal,SearchLimits limits={},Continues continues={},double context_weight=1.,double minimum_gain=0.) {
    return detail::run_sequence_plan<State>(model,incumbent,menus,advance,legal,minimum_gain,[&](auto& own,auto& step) {
        return plan_against_opponent(state,opponent,recent,context,own,opponents,step,limits,continues,context_weight);
    });
}

// Keep one session for a match. A ticket binds both its dictionary and its frozen
// proposal model. Existing PonderKey rules still apply to the game, policy, opponent and dynamics.
class SequencePonder {
    std::shared_ptr<detail::SearchSequences> dictionary_ = std::make_shared<detail::SearchSequences>();
    FramePonder session_;
public:
    using Clock = FramePonder::Clock;
    class Ticket {
        friend class SequencePonder;
        FramePonder::Ticket id_{};
        std::weak_ptr<detail::SearchSequences> dictionary_;
        detail::SequenceSnapshotIdentity model_,opponent_;
    public:
        Ticket() = default;
    };

    template<class State,class Model,class Menus,class Opponents,class Forecast,class Advance,class KeyOf>
    Ticket after_submit(std::shared_ptr<const State> state,CommandSequence committed,std::shared_ptr<const Model> model,
            Menus menus,Opponents opponents,Forecast forecast,Advance advance,KeyOf key_of,PonderLimits limits={}) {
        if (!model || committed.empty()) throw std::invalid_argument("a frozen model and committed sequence are required");
        Ticket ticket;
        ticket.dictionary_ = dictionary_;
        ticket.model_.bind(model);
        auto own = detail::background_sequence_menu<State>(dictionary_,std::move(model),std::move(menus));
        auto step = detail::background_sequence_step<State>(dictionary_,std::move(committed),std::move(advance));
        ticket.id_ = session_.after_submit(std::move(state),detail::SearchSequences::committed,std::move(own),
            std::move(opponents),std::move(forecast),std::move(step),std::move(key_of),limits);
        return ticket;
    }

    template<class State,class Model,class Context,class Menus,class Opponents,class Advance,class KeyOf,
             class Continues=detail::SameSequence>
    Ticket after_submit_against_opponent(std::shared_ptr<const State> state,CommandSequence committed,std::shared_ptr<const Model> model,
            std::shared_ptr<const OpponentModel::Snapshot> opponent,const std::vector<MoveId>& recent,Context context,
            Menus menus,Opponents opponents,Advance advance,KeyOf key_of,PonderLimits limits={},
            Continues continues={},double context_weight=1.) {
        if (!model || !opponent || committed.empty()) throw std::invalid_argument("opponent pondering requires both frozen models and the committed sequence");
        Ticket ticket;
        ticket.dictionary_=dictionary_;
        ticket.model_.bind(model);
        ticket.opponent_.bind(opponent);
        auto own = detail::background_sequence_menu<State>(dictionary_,std::move(model),std::move(menus));
        auto step = detail::background_sequence_step<State>(dictionary_,std::move(committed),std::move(advance));
        ticket.id_=ponder_against_opponent(session_,std::move(state),detail::SearchSequences::committed,
            std::move(opponent),recent,std::move(context),std::move(own),std::move(opponents),std::move(step),
            std::move(key_of),limits,std::move(continues),context_weight);
        return ticket;
    }

    void grant(const Ticket& ticket,Clock::time_point until,Clock::duration reserve={}) {
        if (owns(ticket)) session_.grant(ticket.id_,until,reserve);
    }
    void withdraw(const Ticket& ticket) {
        if (owns(ticket)) session_.withdraw(ticket.id_);
    }
    void cancel(const Ticket& ticket) {
        if (owns(ticket)) session_.cancel(ticket.id_);
    }
    std::optional<IdleWorker::Status> status(const Ticket& ticket) const {
        if (!owns(ticket)) return {};
        return session_.status(ticket.id_);
    }

    template<class Model,class IsLegal>
    SequenceDecision next_decision(const Ticket& ticket,const PonderKey& actual,const std::shared_ptr<const Model>& model,
            const CommandSequence& incumbent,IsLegal legal,double minimum_gain=0.) const {
        detail::validate_sequence_margin(minimum_gain);
        if (owns(ticket) && !ticket.opponent_.address && ticket.model_.matches(model))
            return prepared(ticket,actual,incumbent,legal,minimum_gain);
        return {incumbent,false,0,{}};
    }

    template<class Model,class IsLegal>
    SequenceDecision next_decision(const Ticket& ticket,const PonderKey& actual,const std::shared_ptr<const Model>& model,
            const std::shared_ptr<const OpponentModel::Snapshot>& opponent,const std::vector<MoveId>& observed_recent,
            const CommandSequence& incumbent,IsLegal legal,double minimum_gain=0.) const {
        detail::validate_sequence_margin(minimum_gain);
        if (owns(ticket) && ticket.model_.matches(model) && ticket.opponent_.matches(opponent))
            return prepared(ticket,with_opponent_history(actual,observed_recent),incumbent,legal,minimum_gain);
        return {incumbent,false,0,{}};
    }
private:
    template<class IsLegal>
    SequenceDecision prepared(const Ticket& ticket,const PonderKey& actual,const CommandSequence& incumbent,
                              IsLegal& legal,double minimum_gain) const {
        return detail::sequence_decision(*dictionary_,incumbent,
            [&](MoveId id){return session_.choice_bounds(ticket.id_,actual,id);},legal,minimum_gain);
    }
    bool owns(const Ticket& ticket) const {
        return !ticket.dictionary_.owner_before(dictionary_) && !dictionary_.owner_before(ticket.dictionary_);
    }
};
} // namespace fightlab::strategy
