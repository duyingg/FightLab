#pragma once
#include "frame_ponder.hpp"
#include "opponent_search.hpp"

namespace fightlab::strategy {
inline PonderKey with_opponent_history(PonderKey key,const std::vector<MoveId> &recent) {
    key.recent_opponent_moves=detail::recent_suffix(recent);
    return key;
}

// Take the profile and forward-model snapshots between matches, then share
// them across frame jobs. A parked job must never keep a live opponent read lock.
template<class State,class Profile,class Context,class OwnMoves,class OpponentMoves,class Advance,class KeyOf,
         class SameSequence=detail::SameSequence>
FramePonder::Ticket ponder_against_opponent(FramePonder &session,std::shared_ptr<const State> original,
        MoveId committed,std::shared_ptr<const Profile> profile,const std::vector<MoveId> &recent,
        Context context,OwnMoves own,OpponentMoves enemy,Advance advance,KeyOf key_of,PonderLimits limits={},
        SameSequence continues={},double context_weight=1.) {
    if (!original || !profile || !std::isfinite(context_weight) || context_weight<0 || context_weight>1)
        throw std::invalid_argument("invalid opponent ponder snapshot or forecast weight");
    struct Position {
        std::shared_ptr<const State> world;
        std::vector<MoveId> recent;
    };
    auto start=std::make_shared<const Position>(Position{std::move(original),detail::recent_suffix(recent)});
    auto predict=[profile=std::move(profile),context=std::move(context),context_weight]
        (const Position &p,const std::vector<MoveId> &legal,IdleWorker::Work &work) mutable {
        auto check=[&]{if (!work.checkpoint()) throw detail::PonderCancelled{};};
        return detail::profile_forecast(*profile,[&]{return context(*p.world);},p.recent,legal,context_weight,check);
    };
    auto step=[advance=std::move(advance),continues=std::move(continues)]
        (const Position &p,MoveId self,MoveId other,IdleWorker::Work &work) mutable {
        auto convert=[&](auto &&values) {
            std::vector<ForwardOutcome<Position>> next;
            next.reserve(values.size());
            unsigned n=0;
            for (auto &v:values) {
                if (++n==32) { n=0;if (!work.checkpoint()) throw detail::PonderCancelled{}; }
                auto history=!v.terminal && continues(*p.world,v.next) ? detail::after_move(p.recent,other) : std::vector<MoveId>{};
                std::shared_ptr<const State> state;
                if constexpr(std::is_rvalue_reference_v<decltype(values)>) state=std::make_shared<const State>(std::move(v.next));
                else state=std::make_shared<const State>(v.next);
                next.push_back({{std::move(state),std::move(history)},v.probability,v.value,v.terminal});
            }
            return next;
        };
        if constexpr(std::is_invocable_v<Advance&,const State&,MoveId,MoveId,IdleWorker::Work&>)
            return convert(advance(*p.world,self,other,work));
        else return convert(advance(*p.world,self,other));
    };
    auto identify=[key_of=std::move(key_of)](const Position &p) mutable {
        return with_opponent_history(key_of(*p.world),p.recent);
    };
    return session.after_submit(std::move(start),committed,
        [own=std::move(own)](const Position &p,IdleWorker::Work& work) mutable {
            if constexpr(std::is_invocable_v<OwnMoves&,const State&,IdleWorker::Work&>) return own(*p.world,work);
            else return own(*p.world);
        },
        [enemy=std::move(enemy)](const Position &p) mutable {return enemy(*p.world);},
        std::move(predict),std::move(step),std::move(identify),limits);
}
} // namespace fightlab::strategy
