#include "battle_loop.hpp"
#include <random>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace fightlab::strategy {
namespace {
using Clock=IdleWorker::Clock;
struct SearchStopped {};
bool valid_id(const std::string& s) {return s.find_first_not_of(" \t\r\n")!=std::string::npos;}
double probability(const std::vector<MoveProbability>& moves,MoveId id) {
    for (auto m:moves) if (m.move==id) return m.probability;
    return 0.;
}
template<class T> void remember(std::vector<T>& items,T item,std::size_t limit) {
    if (!limit) return;
    if (items.size()==limit) items.erase(items.begin());
    items.push_back(std::move(item));
}
bool same_moves(const std::vector<MoveProbability>& a,const std::vector<MoveProbability>& b) {
    return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[](auto x,auto y){
        return x.move==y.move && x.probability==y.probability;
    });
}
bool same_innovation(const BattleInnovation& a,const BattleInnovation& b) {
    return a.actual==b.actual && a.coarse==b.coarse && a.opponent_id==b.opponent_id && a.command==b.command &&
           a.observed_window==b.observed_window && a.factual_onset==b.factual_onset &&
           a.observed_foe_character==b.observed_foe_character && a.state_error==b.state_error &&
           a.continuation_error==b.continuation_error &&
           a.utility_error==b.utility_error && same_moves(a.contextual,b.contextual) &&
           same_moves(a.marginal,b.marginal) && same_moves(a.predicted,b.predicted) &&
           a.before_foe_action==b.before_foe_action && a.before_foe_frame==b.before_foe_frame &&
           a.physical_inputs==b.physical_inputs && a.onset.observed==b.onset.observed &&
           a.onset.action==b.onset.action && a.onset.offset==b.onset.offset &&
           a.onset_forecast.size()==b.onset_forecast.size() &&
           std::equal(a.onset_forecast.begin(),a.onset_forecast.end(),b.onset_forecast.begin(),[](const auto& left,const auto& right) {
               return left.action==right.action && left.probability==right.probability && left.mean_offset==right.mean_offset &&
                      left.offset_probabilities==right.offset_probabilities;
           });
}
bool equivalent_query(const BattleQuery& a,const BattleQuery& b) {
    return battle_percept_fields(a.percept)==battle_percept_fields(b.percept) && a.opponent_id==b.opponent_id &&
           a.incumbent==b.incumbent && a.own==b.own && a.enemy==b.enemy && a.recent_replies==b.recent_replies &&
           a.personalize_opponent==b.personalize_opponent && a.strategic_play==b.strategic_play && a.selection_seed==b.selection_seed &&
           a.recent_own==b.recent_own && a.round==b.round && a.tick==b.tick &&
           a.opponent_forecasting==b.opponent_forecasting && a.world_rollouts==b.world_rollouts &&
           a.empirical_onset_prior==b.empirical_onset_prior &&
           a.world_confidence_gate==b.world_confidence_gate &&
           a.model==b.model && a.world==b.world && a.rule_state==b.rule_state && a.public_view==b.public_view && a.objectives==b.objectives &&
           a.censored_onsets==b.censored_onsets && a.physical_inputs==b.physical_inputs && a.followup_replies==b.followup_replies &&
           a.innovations.size()==b.innovations.size() &&
           std::equal(a.innovations.begin(),a.innovations.end(),b.innovations.begin(),same_innovation);
}
std::optional<double> conditional_value(const BattleReasoning& plan,MoveId own,MoveId reply) {
    for (const auto& j:plan.immediate) if (j.command==own && j.reply==reply) return j.mean;
    return {};
}
const BattleOnsetForecast* concrete_forecast(const BattleReasoning& plan,MoveId own) {
    for (const auto& item:plan.onsets) if (item.command==own) return &item;
    return nullptr;
}
const BattleResponsePolicy* override_response(const BattleReasoning& plan,MoveId own) {
    if(plan.depth && plan.choice!=own)
        for(const auto& action:plan.game_actions)if(action.command==own)return &action.response;
    return nullptr;
}
void report_reasoning(BattleDecision& decision,const BattleReasoning& plan) {
    decision.reasoning=plan;
    if(const auto* response=override_response(plan,decision.forecast_family())){
        decision.reasoning.forecast.moves=response->replies;
        decision.reasoning.forecast.unknown_mass=response->unknown_mass;
    }
}
BattleInnovation innovation(const BattleQuery& q,const BattleReasoning& plan,MoveId reply,MoveId own,
                             std::optional<double> residual,const BattleOnset& onset) {
    BattleInnovation update;
    const auto& forecast=plan.forecast;
    update.actual=reply;update.contextual=forecast.contextual;update.marginal=forecast.marginal;
    const auto* response=override_response(plan,own);
    update.coarse=q.percept.coarse;update.opponent_id=q.opponent_id;update.predicted=response?response->replies:forecast.moves;
    update.command=own;update.utility_error=residual;
    if(auto it=q.physical_inputs.find(own);it!=q.physical_inputs.end())update.physical_inputs=it->second;
    update.onset=onset;
    if(battle_knows(q.percept.foe_known,BattleField::action))update.before_foe_action=q.percept.foe_action;
    update.before_foe_frame=q.percept.foe_action_frame;
    if (auto guesses=concrete_forecast(plan,own)) update.onset_forecast=guesses->moves;
    return update;
}
struct Continuation {BattleQuery query;std::shared_ptr<const BattleReasoning> plan;MoveId reply{};BattleOnset onset;};
struct Thought {
    std::uint64_t round{},tick{};
    std::mutex mutex;
    std::shared_ptr<const BattleReasoning> committed_plan;
    std::vector<Continuation> continuations;
};
}

struct BattleLoop::Impl {
    Impl(BattleReasoner& r,BattleLoopConfig c,BattleJournal* j) : reasoner(r),config(c),journal(j),buttons(c.input_delay) {
        const auto slots=c.background.depth && c.background.joint_evaluations?c.future_positions:0;
        config.foreground.successors_per_command=slots;
        config.background.successors_per_command=slots;
    }
    BattleReasoner& reasoner;
    BattleLoopConfig config;
    BattleJournal* journal;
    DigitalInputDelay buttons;
    BattleMatch match;
    bool live{}, boundary=true, retry_before_submit{}, retry_reconsidered{};
    BattlePercept last_percept;
    BattleTemporalHistory timeline;
    std::shared_ptr<const BattleTemporalState> situation;
    std::shared_ptr<const ActionOptionModel::Snapshot> options;
    std::shared_ptr<const BattleWorldModel> world;
    std::shared_ptr<const LearnedBattleWorld> followup_memory;
    std::shared_ptr<const BattleOnsetPrior> onset_prior;
    ActionCommitment tactic;
    BattleStrategyController strategy;
    std::vector<MoveId> previous_commands;
    std::uint64_t match_seed{};
    bool recording{};
    std::unique_ptr<BattleExperienceRecorder> learning_capture;
    std::string learning_error;
    bool logging{};
    BattlePlanFeedbackTracker delayed;
    std::optional<Clock::time_point> input_deadline;
    Clock::time_point frame_received;
    std::uint64_t next_id{},last_reflection{};
    std::shared_ptr<const BattleReasoner::Snapshot> model;
    std::optional<BattleFrame> last;
    CommandSequence history;
    std::vector<MoveId> recent;
    std::vector<BattleInnovation> innovations;
    std::vector<BattleCensoredOnset> censored_onsets;
    struct Action {
        std::uint64_t id,round,tick;
        std::shared_ptr<const BattleQuery> query;
        BattleCommand chosen;
        std::shared_ptr<const BattleReasoning> initial;
        BattleReplyWindow reply;
        std::size_t acknowledged{};
        ActionStageFeedback feedback;
        CommandSequence applied;
        std::optional<BattlePrefixEvidence> prefix;
        bool requested_path=true;
        CommandSequence intent; // Present when the query modeled the post-delay command.
        const CommandSequence& requests() const {return intent.empty()?chosen.inputs:intent;}
    };
    std::optional<Action> action;
    std::optional<BattleExecution> awaiting;
    struct Unsubmitted {
        BattleStep evidence;
        std::shared_ptr<const BattleQuery> reflection_origin;
    };
    std::optional<Unsubmitted> unsubmitted;
    std::shared_ptr<Thought> thought;
    IdleWorker::Ticket ticket{};
    IdleWorker worker;

    void log(const BattleFrame& f,BattleStep& step) noexcept {
        if(!config.decision_sink)return;
        step.decision_log_gap=!logging || !config.decision_sink->record(f,step);
        if(f.terminal && logging){logging=false;config.decision_sink->end_match(true);}
    }

    void merge_observed_windows(std::array<std::vector<BattleExperience>,2> decoded) {
        const auto side=static_cast<unsigned>(config.controlled_seat);
        auto& control=decoded[side];auto& opponent=decoded[1-side];
        // Reflections retain richer contact receipts. Use independent readbacks for
        // uncovered intervals, never count an executed controlled window twice.
        auto observed=match.rows.cbegin();
        std::vector<BattleExperience> extra;
        for(auto& window:control){
            while(observed!=match.rows.cend() && (observed->round<window.round ||
                  (observed->round==window.round && observed->tick<=window.tick && window.tick-observed->tick>=config.command_updates)))++observed;
            if(observed!=match.rows.cend() && observed->round==window.round &&
               (observed->tick<=window.tick || observed->tick-window.tick<config.command_updates))continue;
            extra.push_back(std::move(window));
        }
        const auto split=match.rows.size();match.rows.reserve(split+extra.size()+opponent.size());
        match.rows.insert(match.rows.end(),std::make_move_iterator(extra.begin()),std::make_move_iterator(extra.end()));
        std::inplace_merge(match.rows.begin(),match.rows.begin()+split,match.rows.end(),[](const auto& a,const auto& b){
            return std::tie(a.round,a.tick)<std::tie(b.round,b.tick);
        });
        match.rows.insert(match.rows.end(),std::make_move_iterator(opponent.begin()),std::make_move_iterator(opponent.end()));
    }
    void capture(const BattleFrame& f,BattlePort& port,BattleStep& step){
        if(!recording && !learning_capture)return;
        const auto side=config.controlled_seat;
        const auto other=side==BattleSeat::first?BattleSeat::second:BattleSeat::first;
        std::optional<BattleFrame> second;
        try{
            second=port.other_training_view(f);
            if(second && (f.tick!=second->tick || f.round!=second->round || f.terminal!=second->terminal))
                throw std::invalid_argument("independent training views refer to different updates");
            if(learning_capture){
                learning_capture->observe(side,f);
                if(second)learning_capture->observe(other,*second);
                if(f.terminal){merge_observed_windows(learning_capture->finish());learning_capture.reset();}
            }
        }catch(const std::exception& failure){
            if(config.training_decoder){learning_error=failure.what();learning_capture.reset();}
            step.capture_error=failure.what();step.trajectory_status=BattleCaptureStatus::failed;
            if(recording){recording=false;try{step.trajectories=config.trajectory_sink->end_match(false);}catch(const std::exception&){}}
            return;
        }
        if(!recording)return;
        try{
            auto status=config.trajectory_sink->observe(side,f);
            if(second){
                auto next=config.trajectory_sink->observe(other,*second);
                if(next!=BattleCaptureStatus::queued)status=next;
            }
            step.trajectory_status=status;
            if(f.terminal){step.trajectories=config.trajectory_sink->end_match(true);recording=false;}
        }catch(const std::exception& failure){
            step.capture_error=failure.what();step.trajectory_status=BattleCaptureStatus::failed;recording=false;
            try{step.trajectories=config.trajectory_sink->end_match(false);}catch(const std::exception&){}
        }
    }

    void retire() {
        if (ticket) worker.cancel(ticket);
        ticket=0;
        if (thought) worker.retire(std::move(thought));
    }
    void start_thought(const Action& sent) {
        retire();
        if (!config.background.depth || !config.background.joint_evaluations ||
            sent.tick>(std::numeric_limits<std::uint64_t>::max)()-config.command_updates) return;
        auto job=std::make_shared<Thought>();
        job->round=sent.round;job->tick=sent.tick+config.command_updates;
        const auto own=sent.chosen.family;
        ticket=worker.start([job,snapshot=model,origin=sent.query,initial=sent.initial,own,limits=config.background,
                             max_future=config.future_positions,seed=match_seed](IdleWorker::Work& work) {
            auto check=[&]{if (!work.checkpoint()) throw SearchStopped{};};
            try {
                const auto& query=*origin;
                // Complete a shallow response for each retained outcome before refining the old root.
                auto explore=[&](const BattleReasoning& root,BattleReasoningLimits budget){
                    budget.successors_per_command=0;
                    for(const auto& branch:root.likely_successors){
                        check();
                        if(branch.command!=own || !branch.continuation || !branch.successor)continue;
                        const auto& state=*branch.continuation;
                        if(state.tick!=job->tick || state.own.empty() || state.enemy.empty())continue;
                        auto future=query;
                        future.model.reset();
                        future.percept=*branch.successor;future.tick=state.tick;
                        future.public_view=state.view;future.rule_state=state.rule_state;
                        future.own=state.own;future.enemy=state.enemy;
                        future.followup_replies=state.followup_replies;
                        if(std::find(future.own.begin(),future.own.end(),future.incumbent)==future.own.end())
                            future.incumbent=future.own.front();
                        future.selection_seed=battle_draw_seed(seed,job->round,state.tick);
                        future.ordered_challenger.reset();future.physical_inputs.clear();
                        remember(future.recent_own,own,16);remember(future.recent_replies,branch.reply,2);
                        auto plan=snapshot->think(future,budget,check);
                        if(!plan.depth)continue;
                        auto ready=std::make_shared<const BattleReasoning>(std::move(plan));
                        std::lock_guard lock(job->mutex);
                        auto prior=std::find_if(job->continuations.begin(),job->continuations.end(),[&](const auto& c){
                            return c.reply==branch.reply && c.onset.observed==branch.onset.observed &&
                                c.onset.action==branch.onset.action && c.onset.offset==branch.onset.offset &&
                                equivalent_query(c.query,future);
                        });
                        if(prior!=job->continuations.end()){
                            if(ready->depth>=prior->plan->depth)prior->plan=std::move(ready);
                        }else job->continuations.push_back({std::move(future),std::move(ready),branch.reply,branch.onset});
                    }
                };
                bool shallow_ready=false;
                auto seed_replies=[&](const BattleReasoning& layer){
                    if(!max_future || shallow_ready || !layer.depth)return;
                    auto shallow=limits;shallow.depth=1;
                    explore(layer,shallow);
                    std::lock_guard lock(job->mutex);
                    shallow_ready=!job->continuations.empty();
                };
                seed_replies(*initial);
                auto publish=[&](const BattleReasoning& layer){
                    auto ready=std::make_shared<const BattleReasoning>(layer);
                    {
                        std::lock_guard lock(job->mutex);
                        ready.swap(job->committed_plan);
                    }
                    seed_replies(layer);
                };
                auto deep=snapshot->think(query,limits,check,publish);
                if(max_future && deep.depth && (limits.depth>1 || !shallow_ready))explore(deep,limits);
            } catch (const SearchStopped&) {}
        });
        thought=std::move(job);
    }
    std::shared_ptr<const BattleReasoning> prepared(BattleQuery& q,const BattleFrame& f,bool emergency,const BattleReflection* observed) const {
        if (!thought || thought->round!=f.round || thought->tick!=f.tick || !observed || !observed->complete_window || !observed->forecast_resolved) return {};
        std::unique_lock lock(thought->mutex,std::try_to_lock);
        if(!lock.owns_lock() || emergency)return {};
        std::optional<std::tuple<bool,bool,unsigned>> best_hint;
        for(const auto& cached:thought->continuations){
            if(cached.reply!=observed->actual_reply)continue;
            if(cached.onset.observed && observed->actual_onset.observed &&
               (cached.onset.action!=observed->actual_onset.action || cached.onset.offset!=observed->actual_onset.offset))continue;
            if(equivalent_query(q,cached.query))return cached.plan;
            const auto& old=cached.query.percept;
            if(cached.plan->choice==q.incumbent || old.coarse!=q.percept.coarse ||
               old.self_character!=q.percept.self_character || old.foe_character!=q.percept.foe_character ||
               old.self_phase!=q.percept.self_phase || old.foe_action!=q.percept.foe_action ||
               !std::binary_search(q.own.begin(),q.own.end(),cached.plan->choice))continue;
            const auto rank=std::make_tuple(cached.onset.observed && observed->actual_onset.observed,
                                            old.detail==q.percept.detail,cached.plan->depth);
            if(!best_hint || rank>*best_hint){best_hint=rank;q.ordered_challenger=cached.plan->choice;}
        }
        return {};
    }
    BattleReflection reflect(const BattleFrame& frame,const BattlePercept& observed,std::string why,bool trustworthy) {
        auto& a=*action;
        BattleReflection out;
        out.decision_id=a.id;out.round=a.round;out.start_tick=a.tick;out.end_tick=frame.tick;
        out.updates=a.acknowledged;out.chosen=a.chosen.family;out.actual_reply=a.reply.reply();out.end_reason=std::move(why);
        out.public_changes=a.feedback.public_changes;
        out.onset_prefix=a.prefix;
        if(a.prefix && a.prefix->rarity_upper<config.surprise_probability){
            out.surprise=true;
            out.causes.push_back({BattleFailureCause::opponent_prediction,1.-a.prefix->probability_upper,
                                  "observed first-action prefix contradicts issued timing distribution"});
        }
        if(trustworthy && !a.requested_path) {
            trustworthy=false;
            out.end_reason="delayed_input_path";
        }
        out.complete_window=trustworthy && out.updates==config.command_updates;
        out.utility_observed=trustworthy && out.updates>0;
        if (out.utility_observed) {
            auto payoff=measured_battle_exchange(a.query->percept,observed);
            out.utility_observed=payoff.has_value();if(payoff)out.actual_utility=*payoff;
        }
        out.forecast_resolved=trustworthy && a.reply.reply_known() && (out.complete_window || a.reply.has_onset());
        if (out.forecast_resolved) out.actual_onset=a.reply.onset();
        if(trustworthy && frame.active && !frame.terminal && out.updates && !out.complete_window &&
           !a.reply.has_onset() && a.reply.reply_known() && config.innovation_window){
            const auto& p=a.query->percept;
            if(const auto* issued=concrete_forecast(*a.initial,a.chosen.family);
               issued && battle_knows(p.self_known&p.foe_known,BattleField::character) && battle_knows(p.foe_known,BattleField::action)){
                double premature=0.;
                for(const auto& move:issued->moves)for(const auto& [offset,mass]:move.offset_probabilities){
                    if(offset>out.updates)break;
                    premature+=mass;
                }
                if(premature>0.){
                    out.censored_onset=BattleCensoredOnset{p.coarse,a.round,frame.tick,p.self_character,p.foe_character,
                        p.foe_action,a.chosen.family,p.foe_action_frame,static_cast<unsigned>(out.updates),std::min(1.,premature)};
                    out.censored_onset->physical_inputs=a.chosen.inputs;
                    remember(censored_onsets,*out.censored_onset,config.innovation_window);
                }
            }
        }
        if (ticket) if (auto status=worker.status(ticket)) {
            out.idle_grants=status->grants;out.idle_checkpoints=status->checkpoints;
            out.idle_max_overrun_us=std::chrono::duration<double,std::micro>(status->max_overrun).count();
            out.ponder_failed=status->state==IdleWorker::State::failed;
        }
        if (thought) {
            std::unique_lock lock(thought->mutex,std::try_to_lock);
            if (lock.owns_lock() && thought->committed_plan) {
                out.ponder_ready=true;out.ponder_depth=thought->committed_plan->depth;
            }
        }
        const auto* response=override_response(*a.initial,a.chosen.family);
        const auto& moves=response?response->replies:a.initial->forecast.moves;
        const double unknown=response?response->unknown_mass:a.initial->forecast.unknown_mass;
        double expected_hp=0.;
        for(const auto& joint:a.initial->immediate)if(joint.command==a.chosen.family){
            const double mass=joint.coverage*probability(moves,joint.reply);
            out.predicted_coverage+=mass;expected_hp+=mass*joint.mean;
        }
        out.predicted_coverage=std::clamp(out.predicted_coverage,0.,1.);
        out.predicted_lower=expected_hp-(1.-out.predicted_coverage);out.predicted_upper=expected_hp+(1.-out.predicted_coverage);
        // Score the probability actually available when the input was chosen.
        out.probability_before=probability(moves,out.actual_reply);
        out.probability_after=out.probability_before;
        if(out.complete_window && out.utility_observed && out.forecast_resolved) {
            out.predicted_given_reply=conditional_value(*a.initial,a.chosen.family,out.actual_reply);
            if (out.predicted_given_reply) out.utility_error=out.actual_utility-*out.predicted_given_reply;
            match.rows.push_back({a.round,a.tick,a.query->percept,observed,a.chosen.family,out.actual_reply,
                                  out.actual_utility,frame.terminal,boundary,out.actual_onset});
            auto& row=match.rows.back();
            row.seat=match.controlled_seat;
            row.origin=frame.public_view?frame.public_view->stamp().origin:BattleEvidenceOrigin::live;
            row.applied_inputs=std::move(a.applied);
            auto stage=option_stage(row,static_cast<unsigned>(out.updates),row.applied_inputs,a.feedback);
            if(stage.contact!=ActionContact::unknown)out.confirmed_stage_contact=stage.contact;
            row.contact=stage.contact;row.cancel_before=stage.before.cancel_open;row.cancel_after=stage.after.cancel_open;
            row.escaped=stage.escaped;
            row.startup_updates=stage.startup;row.active_updates=stage.active;row.recovery_updates=stage.recovery;
            tactic.resolved(stage);
            remember(previous_commands,a.chosen.family,16);
            out.experience_recorded=true;
            boundary=false;
        } else {boundary=true;tactic.interrupt();previous_commands.clear();}
        if(!trustworthy)
            out.causes.push_back({out.end_reason=="input_mismatch"?BattleFailureCause::execution_mismatch:
                                  out.end_reason=="input_timing"?BattleFailureCause::input_timing:BattleFailureCause::unresolved,
                                  1.,out.end_reason});
        if(out.forecast_resolved && out.probability_before<.5)
            out.causes.push_back({BattleFailureCause::opponent_prediction,1.-out.probability_before,"actual public reply probability"});
        if(out.complete_window){
            for(const auto& h:a.initial->states)if(h.command==a.chosen.family && h.updates==out.updates){
                if(h.health_support>0. && battle_knows(observed.self_known&observed.foe_known,BattleField::hp))
                    out.health_prediction_error=(std::abs(observed.self_hp-h.health[0])+std::abs(observed.foe_hp-h.health[1]))*.5;
                if(h.resource_support>0. && battle_knows(observed.self_known&observed.foe_known,BattleField::resource))
                    out.resource_prediction_error=(std::abs(observed.self_resource-h.resources[0])+std::abs(observed.foe_resource-h.resources[1]))*.5;
                if(h.position_support>0. && observed.positions){
                    double diff=0.;for(std::size_t i=0;i<4;++i)diff+=std::abs((*observed.positions)[i]-h.positions[i]);
                    out.position_prediction_error=diff*.25;
                }
                const double error=std::max({out.health_prediction_error.value_or(0.),out.resource_prediction_error.value_or(0.),
                                             out.position_prediction_error.value_or(0.)});
                if(error>0.)out.causes.push_back({BattleFailureCause::world_prediction,error,"maximum observed field-group mean absolute error"});
                break;
            }
            if(out.utility_observed)for(const auto& chosen:a.initial->immediate)
                if(chosen.command==a.chosen.family && chosen.reply==out.actual_reply && chosen.certified_minimum &&
                   out.actual_utility<*chosen.certified_minimum)
                    out.causes.push_back({BattleFailureCause::risk_assessment,*chosen.certified_minimum-out.actual_utility,
                                          "realized health exchange below the model's certified conditional lower bound"});
            // Alternative values are counterfactual. Attribute only certified same-state alternatives.
            if(out.utility_observed)for(const auto& other:a.initial->immediate)
                if(other.command!=a.chosen.family && other.reply==out.actual_reply && other.certified_minimum &&
                   *other.certified_minimum>out.actual_utility)
                    out.causes.push_back({BattleFailureCause::tactical_choice,*other.certified_minimum-out.actual_utility,
                                          "certified alternative conditional on the same opponent reply"});
        }
        if (out.forecast_resolved) {
            if(!moves.empty()){
                out.log_loss=-std::log(std::max(out.probability_before,1e-12));
                out.surprise|=a.reply.has_onset() && out.probability_before+unknown<config.surprise_probability;
            }
            if (const auto* guesses=concrete_forecast(*a.initial,a.chosen.family);guesses && !guesses->moves.empty()) {
                out.onset_unknown_mass=guesses->unknown_mass;
                double best=-1.,timed_probability=0.;
                for (const auto& g:guesses->moves) {
                    if(g.probability>best){best=g.probability;out.most_likely_onset=g.action;}
                    if(g.action==out.actual_onset.action){
                        out.onset_probability=g.probability;
                        if(g.action){
                            out.expected_onset_offset=g.mean_offset;
                            for(const auto& [offset,p]:g.offset_probabilities)if(offset==out.actual_onset.offset){timed_probability=p;break;}
                        }else timed_probability=g.probability;
                    }
                }
                out.onset_log_loss=-std::log(std::max(out.onset_probability,1e-12));
                out.timed_onset_probability=timed_probability;
                out.timed_onset_log_loss=-std::log(std::max(timed_probability,1e-12));
                if(out.actual_onset.action && out.expected_onset_offset && *out.expected_onset_offset!=out.actual_onset.offset)
                    out.causes.push_back({BattleFailureCause::opponent_prediction,std::abs(*out.expected_onset_offset-out.actual_onset.offset),
                                          "opponent onset forecast error in updates"});
            }
            auto update=innovation(*a.query,*a.initial,out.actual_reply,a.chosen.family,out.utility_error,out.actual_onset);
            update.observed_window=out.complete_window;update.decision_id=a.id;
            update.factual_onset=out.actual_onset.observed && out.actual_onset.action.has_value();
            double error=0.;unsigned groups=0;
            for(auto value:{out.health_prediction_error,out.resource_prediction_error,out.position_prediction_error})
                if(value){error+=*value;++groups;}
            if(groups)update.state_error=error/groups;
            if(battle_knows(a.query->percept.foe_known,BattleField::character))update.observed_foe_character=a.query->percept.foe_character;
            remember(innovations,std::move(update),config.innovation_window);
            out.calibration_updated=config.innovation_window!=0;
            remember(recent,out.actual_reply,2);
        } else if (!out.complete_window) recent.clear();
        if(out.utility_observed && out.actual_utility<0. && out.causes.empty())
            out.causes.push_back({BattleFailureCause::unresolved,-out.actual_utility,"loss with no supported causal comparison"});
        last_reflection=a.id;
        action.reset();
        return out;
    }
    BattleDecision decide(const BattleFrame& frame,const BattlePercept& p,BattlePort& port,bool reconsidered,const BattleReflection* observed) {
        auto menu=port.commands(frame,p,history);
        if (menu.empty()) throw std::invalid_argument("no incumbent command at an active game decision");
        BattleQuery q;
        q.percept=p;q.opponent_id=match.opponent_id;q.recent_replies=recent;q.innovations=innovations;
        q.censored_onsets=censored_onsets;
        q.personalize_opponent=config.personalize_opponent;q.strategic_play=config.strategic_play;
        q.opponent_forecasting=config.opponent_forecasting;q.world_rollouts=config.world_rollouts;
        q.empirical_onset_prior=onset_prior;
        q.world_confidence_gate=config.world_confidence_gate;
        q.round=frame.round;q.tick=frame.tick;q.public_view=frame.public_view;q.recent_own=previous_commands;
        q.world=world;q.rule_state=port.public_rule_state(frame);
        q.selection_seed=battle_draw_seed(match_seed,frame.round,frame.tick);
        q.incumbent=menu.front().family;q.enemy=port.enemy_phases(frame);
        std::sort(q.enemy.begin(),q.enemy.end());
        if (q.enemy.empty() || std::adjacent_find(q.enemy.begin(),q.enemy.end())!=q.enemy.end())
            throw std::invalid_argument("empty or duplicate opponent phase menu");
        for (const auto& c:menu) {
            if (c.inputs.size()!=config.command_updates ||
                !std::all_of(c.inputs.begin(),c.inputs.end(),[&](MoveId input){return port.legal(frame,input);}))
                throw std::invalid_argument("invalid command sequence at game decision");
            q.own.push_back(c.family);
        }
        std::sort(q.own.begin(),q.own.end());
        q.own.erase(std::unique(q.own.begin(),q.own.end()),q.own.end());
        BattleDecision decision;
        decision.situation=situation;
        decision.incumbent=q.incumbent;
        decision.base_inputs=menu.front().inputs;
        if(config.strategic_play){
            const double error=innovations.empty()?0.:1.-probability(innovations.back().predicted,innovations.back().actual);
            decision.strategy=strategy.observe(p,frame.round,frame.tick,static_cast<unsigned>(config.command_updates),error,reconsidered);
            q.objectives=decision.strategy.objectives;
        }
        auto check_time=[&]{if(input_deadline && Clock::now()>=*input_deadline)throw SearchStopped{};};
        if(config.strategic_play && options){
            auto context=option_context(p);
            if(frame.public_view)context.cancel_open=battle_constraint(frame.public_view->self(),BattleConstraintKind::cancel,frame.tick,frame.tick);
            q.own.erase(std::remove_if(q.own.begin(),q.own.end(),[&](MoveId m){return !options->allows(context,m);}),q.own.end());
            if(q.own.empty())throw std::invalid_argument("no current game command satisfies the character action rules");
            if(!std::binary_search(q.own.begin(),q.own.end(),q.incumbent))q.incumbent=q.own.front();
            const auto& goals=*q.objectives;
            ActionOptionGoals preferences;preferences.risk_aversion=goals.downside;preferences.resource_price=goals.resource_value;
            if(situation && situation->incoming.first_contact){
                const double urgency=1./(1.+std::max(0.,*situation->incoming.first_contact));
                preferences.startup_price=.01*goals.downside*urgency;
                preferences.recovery_price=.01*goals.robustness*urgency;
            }
            ActionOptionSignals signals;signals.emergency=reconsidered;
            signals.track=static_cast<unsigned>(match.controlled_seat.value_or(BattleSeat::first));signals.round=frame.round;signals.tick=frame.tick;
            try {
                {
                    std::vector<ActionPhysicalChoice> supplied;
                    for(const auto& entry:menu)supplied.push_back({entry.family,entry.inputs});
                    ActionInputClassifier classify;
                    if(port.input_family(frame,menu.front().inputs))
                        classify=[&](const CommandSequence& seq){return port.input_family(frame,seq);};
                    const auto expanded=options->physical_menu(context,q.own,supplied,classify,
                        [&](MoveId,const CommandSequence& sequence){return sequence.size()==config.command_updates &&
                            std::all_of(sequence.begin(),sequence.end(),[&](auto key){return port.legal(frame,key);});},
                        nullptr,tactic.predecessor(),check_time,preferences);
                    std::vector<BattleCommand> candidates;
                    for(const auto& entry:expanded)candidates.push_back({entry.family,entry.inputs,entry.comparison});
                    if(!candidates.empty())menu=std::move(candidates);
                    q.own.clear();for(const auto& entry:menu)q.own.push_back(entry.family);
                    std::sort(q.own.begin(),q.own.end());q.own.erase(std::unique(q.own.begin(),q.own.end()),q.own.end());
                }
                if(!std::binary_search(q.own.begin(),q.own.end(),q.incumbent))q.incumbent=q.own.front();
                decision.tactical_option=tactic.choose(*options,context,q.own,q.incumbent,preferences,signals,check_time);
                q.incumbent=decision.tactical_option.move;
            } catch(const SearchStopped&){tactic.interrupt();decision.foreground_timed_out=true;}
        }
        // Evaluate actions in the vocabulary of the game's real readbacks. Different
        // requests can presently produce the same physical family. Keep the tactical
        // request as its representative so an in-progress hold can still mature.
        std::map<MoveId,std::size_t> representatives;
        const auto tactical_request=q.incumbent;
        if(config.execution_aware_search){
            auto preview=[&](const CommandSequence& request){
                auto copy=buttons;
                CommandSequence keys;keys.reserve(request.size());
                auto tick=frame.tick;
                for(const auto input:request)
                    keys.push_back(config.neutral_input^copy.sample(frame.round,tick++,input^config.neutral_input));
                return keys;
            };
            std::optional<MoveId> physical_incumbent;
            std::map<MoveId,CommandSequence> physical;
            for(std::size_t i=0;i<menu.size();++i){
                const auto& entry=menu[i];
                if(!std::binary_search(q.own.begin(),q.own.end(),entry.family))continue;
                auto keys=preview(entry.inputs);
                const auto family=port.input_family(frame,keys);
                if(!family){representatives.clear();break;}
                const bool incumbent=!physical_incumbent && entry.family==tactical_request;
                if(incumbent)physical_incumbent=family;
                if(incumbent || !representatives.count(*family)){
                    representatives[*family]=i;physical[*family]=std::move(keys);
                }
            }
            if(physical_incumbent && !representatives.empty()){
                decision.base_expected_inputs=preview(decision.base_inputs);
                q.incumbent=*physical_incumbent;q.physical_inputs=std::move(physical);
                q.own.clear();
                for(const auto& [family,index]:representatives)q.own.push_back(family);
                decision.evaluated_input_families=q.own.size();
            }else representatives.clear();
        }
        if(representatives.empty() && config.strategic_play)for(const auto& entry:menu)
            if(std::binary_search(q.own.begin(),q.own.end(),entry.family))q.physical_inputs.try_emplace(entry.family,entry.inputs);
        if(followup_memory && observed && observed->experience_recorded){
            // Only the closed, acknowledged window from this step can condition the next command.
            try {
                auto recall=followup_memory->recall_followups(match.rows.back(),check_time);
                if(!recall.replies.empty()){
                    decision.followup_context_level=recall.context_level;
                    decision.followup_contact=recall.contact;
                    q.followup_replies=std::move(recall.replies);
                }
            }catch(const SearchStopped&){decision.foreground_timed_out=true;}
        }
        const auto model_start=Clock::now();
        try {
            q.model=port.model_predictions(frame,q.own);
            if(q.model)q.model->validate(q.own,q.enemy,static_cast<unsigned>(config.command_updates));
        }catch(const std::exception& error){
            if(!config.allow_model_fallback)throw;
            q.model.reset();decision.model_fallback=error.what();
        }
        const auto search_start=Clock::now();
        decision.model_time=std::chrono::duration_cast<std::chrono::nanoseconds>(search_start-model_start);
        auto ready=prepared(q,frame,reconsidered,observed);
        decision.ponder_challenger=q.ordered_challenger;
        decision.from_ponder=bool(ready);
        if (!ready) {
            BattleReasoning plan;
            if (config.foreground_time==Clock::duration::zero()) {
                plan=model->think(q,config.foreground);
            } else {
                try {
                    model->think_into(plan,q,config.foreground,check_time,true);
                } catch (const SearchStopped&) {decision.foreground_timed_out=true;}
            }
            ready=std::make_shared<const BattleReasoning>(std::move(plan));
        }
        decision.search_time=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-search_start);
        MoveId selected=ready->depth?ready->choice:q.incumbent;
        auto intent_for=[&](MoveId family) {
            if(!representatives.empty())return menu.begin()+representatives.at(family);
            return std::find_if(menu.begin(),menu.end(),[&](const auto& command){return command.family==family;});
        };
        const auto searched=selected;
        decision.tactical_family=tactical_request;
        decision.search_family=representatives.empty()?selected:intent_for(selected)->family;
        decision.search_unavailable=!ready->depth;
        if(decision.tactical_option.continued && selected!=q.incumbent && !reconsidered){
            const BattleCandidate* current=nullptr;const BattleCandidate* challenger=nullptr;
            for(const auto& c:ready->candidates){if(c.command==q.incumbent)current=&c;if(c.command==selected)challenger=&c;}
            if(!challenger || !current || challenger->lower<=current->upper)selected=q.incumbent;
        }
        auto chosen=intent_for(selected);
        decision.commitment_overrode_search=selected!=searched;
        if(chosen==menu.end())throw std::logic_error("planning chose a family outside the executable menu");
        decision.id=++next_id;decision.round=frame.round;decision.tick=frame.tick;
        decision.snapshot_matches=model->match_count();decision.perception=p;decision.recent_replies=recent;
        decision.prior_reflections=innovations.size();decision.last_reflection_id=last_reflection;
        decision.chosen=chosen->family;decision.inputs=chosen->inputs;
        decision.reconsidered=reconsidered;
        decision.query=std::make_shared<const BattleQuery>(std::move(q));
        action.emplace(Action{decision.id,frame.round,frame.tick,decision.query,*chosen,std::move(ready),BattleReplyWindow(frame)});
        if(!representatives.empty()){
            decision.expected_family=selected;
            decision.expected_inputs=decision.query->physical_inputs.at(selected);
            action->intent=chosen->inputs;
            action->chosen={selected,decision.expected_inputs,{}};
        }
        if(frame.public_view)action->feedback.cancel_before=battle_constraint(frame.public_view->self(),BattleConstraintKind::cancel,frame.tick,frame.tick);
        decision.menu=std::move(menu);
        return decision;
    }
    void revise(const std::shared_ptr<const BattleQuery>& origin,BattleStep& step,std::optional<Clock::time_point> until) const {
        if(!origin || !step.reflection || !step.reflection->calibration_updated)return;
        auto& reflection=*step.reflection;
        auto check=[&]{if(until && Clock::now()>=*until)throw SearchStopped{};};
        try{
            check();
            auto revised=*origin;revised.innovations=innovations;
            check();
            auto after=model->predict_command(revised,reflection.chosen,check);
            check();
            reflection.probability_after=probability(after.moves,reflection.actual_reply);
            reflection.revised_forecast_available=true;
        }catch(const SearchStopped&){}
    }
    void issue(const BattleFrame& frame,BattlePort& port,bool reconsidered,BattleStep& out) {
        BattleExecution send;
        send.round=frame.round;send.tick=frame.tick;
        if (frame.active) {
            if (!action) {
                try {out.decision=decide(frame,last_percept,port,reconsidered,out.reflection?&*out.reflection:nullptr);}
                catch (const std::exception& error) {
                    action.reset();
                    if(!config.allow_model_fallback || !port.legal(frame,config.neutral_input)){
                        retry_before_submit=true;retry_reconsidered=reconsidered;throw;
                    }
                    retire();buttons.reset();boundary=true;
                    out.fallback_reason=error.what();
                }
                catch (...) {
                    // Nothing has been sent. A repaired menu/model can retry
                    // this observation without applying its feedback twice.
                    action.reset();retry_before_submit=true;retry_reconsidered=reconsidered;throw;
                }
            }
            if(action){
                send.decision_id=action->id;send.offset=action->acknowledged;send.input=action->requests().at(send.offset);
            }else send.input=config.neutral_input;
        } else {
            send.input=config.neutral_input;retire();recent.clear();history.clear();boundary=true;
        }
        send.requested_input=send.input;
        if(frame.active) {
            // Delays operate on individual edges relative to the adapter's neutral mask.
            send.input=config.neutral_input^buttons.sample(frame.round,frame.tick,send.input^config.neutral_input);
            if(config.allow_model_fallback && !port.legal(frame,send.input)){
                // Independent release and press delays can temporarily overlap two
                // individually legal requests. Only a game-legal mask may reach apply().
                if(!port.legal(frame,config.neutral_input))throw std::invalid_argument("no legal neutral fallback at this update");
                out.fallback_reason="post-delay input is illegal";
                buttons.reset();send.input=config.neutral_input;
                if(action)action->requested_path=false;
            }
        } else buttons.reset();
        retry_before_submit=false;
        const auto start=Clock::now();
        send.observation_to_submit=std::chrono::duration_cast<std::chrono::nanoseconds>(start-frame_received);
        if(input_deadline)send.foreground_budget=std::chrono::duration_cast<std::chrono::nanoseconds>(*input_deadline-frame_received);
        send.submission_deadline_missed=input_deadline && start>=*input_deadline;
        try {port.apply(send.input);}
        catch (...) {
            // A transport can throw after actually sending the command.
            send.transport_elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start);
            const auto plan=action?action->initial:nullptr;
            out.uncertain_submission=send;
            buttons.reset();
            retire();action.reset();boundary=true;recent.clear();
            if(out.decision && plan)try{report_reasoning(*out.decision,*plan);}catch(...){}
            log(frame,out);throw;
        }
        send.transport_elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start);
        awaiting=send;out.execution=send;
        if (out.decision){
            tactic.submitted(action->chosen.family);
            delayed.expect(action->id,frame.round,frame.tick,action->chosen.family,action->chosen.inputs,action->initial->states);
            start_thought(*action);
        }
    }
    void deliver(const BattleFrame& frame,BattlePort& port,bool reconsidered,BattleStep& out,
                 std::shared_ptr<const BattleQuery> origin){
        try{issue(frame,port,reconsidered,out);}
        catch(...){
            if(retry_before_submit)unsubmitted.emplace(Unsubmitted{std::move(out),std::move(origin)});
            throw;
        }
        auto revision_deadline=input_deadline;
        if(auto until=port.idle_deadline()){
            if(ticket)worker.grant(ticket,*until,config.reserve);
            const auto safe=*until<Clock::time_point::min()+config.reserve?Clock::time_point::min():*until-config.reserve;
            if(!revision_deadline || safe<*revision_deadline)revision_deadline=safe;
        }
        if(out.decision)report_reasoning(*out.decision,*action->initial);
        revise(origin,out,revision_deadline);
        capture(frame,port,out);log(frame,out);
    }
    void finish(BattleStep& step) {
        retire();
        if(!learning_error.empty())step.capture_error=learning_error;
        else if (config.learn_completed_matches && !match.rows.empty()) {
            // A retry of the same terminal frame can finish an interrupted durable publication.
            if (journal) journal->commit(match);
            reasoner.observe_match(match,true);
            step.committed=true;
        }
        step.finished=true;live=false;
    }
};

BattleLoop::BattleLoop(BattleReasoner& reasoner,BattleLoopConfig config,BattleJournal* learned)
    :impl_(std::make_unique<Impl>(reasoner,config,learned)) {
    if (config.command_updates!=reasoner.window_updates() || (learned && learned->window_updates()!=config.command_updates) ||
        !config.command_updates || !config.foreground.depth || !config.foreground.joint_evaluations ||
        !std::isfinite(config.surprise_probability) || config.surprise_probability<0 || config.surprise_probability>1 ||
        config.reserve<Clock::duration::zero() || config.foreground_time<Clock::duration::zero())
        throw std::invalid_argument("invalid game deliberation budget or horizon");
    if(learned)reasoner.bind_schema(learned->schema());
}
BattleLoop::~BattleLoop(){
    if(impl_ && (impl_->live||impl_->recording))try{abort_match();}catch(...){}
}
std::shared_ptr<const BattleReasoner::Snapshot> BattleLoop::match_snapshot() const {return impl_->model;}
std::optional<IdleWorker::Status> BattleLoop::idle_status() const {
    return impl_->ticket ? impl_->worker.status(impl_->ticket) : std::nullopt;
}
void BattleLoop::begin_match(std::string id,std::string opponent) {
    auto& s=*impl_;
    if (s.live || !valid_id(id) || (!opponent.empty() && !valid_id(opponent))) throw std::logic_error("invalid identities for a new battle");
    auto snapshot=s.reasoner.freeze_for_match(id);
    s.onset_prior=s.config.opponent_forecasting && s.config.empirical_onset_backoff?snapshot->empirical_onset_prior():nullptr;
    s.options=s.config.strategic_play?(s.config.learned_options?s.config.learned_options:snapshot->action_options()):nullptr;
    s.world=s.config.world_model?s.config.world_model:(s.config.strategic_play?snapshot->world_model(s.config.world_confidence_gate):nullptr);
    s.followup_memory=s.config.strategic_play && s.config.opponent_forecasting && s.config.innovation_window?snapshot->learned_world():nullptr;
    std::uint64_t seed=14695981039346656037ULL;
    for(unsigned char c:id)seed=(seed^c)*1099511628211ULL;
    if(s.config.sampling_seed)s.match_seed=*s.config.sampling_seed;
    else{
        seed^=static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
        try{std::random_device policy_entropy;seed^=std::uint64_t(policy_entropy())<<32;seed^=policy_entropy();}
        catch(const std::exception&){} // Local sampling still works on hosts without a random device.
        s.match_seed=seed;
    }
    s.timeline.reset();s.situation.reset();s.tactic.interrupt(ActionInterruption::none);s.previous_commands.clear();
    s.buttons.reset();
    s.delayed.begin(id);s.unsubmitted.reset();
    s.strategy.reset();
    s.learning_error.clear();
    if(s.config.trajectory_sink || (s.config.learn_completed_matches && s.config.training_decoder)){
        std::array<std::optional<std::string>,2> ids;
        auto seat=static_cast<std::size_t>(s.config.controlled_seat);ids.at(seat)=s.config.self_player_id;
        if(!opponent.empty())ids[1-seat]=opponent;
        if(s.config.learn_completed_matches && s.config.training_decoder)
            s.learning_capture=std::make_unique<BattleExperienceRecorder>(id,ids,s.config.command_updates,s.config.training_decoder);
        if(s.config.trajectory_sink){s.config.trajectory_sink->begin_match(id,std::move(ids));s.recording=true;}
    }
    if(s.config.decision_sink)s.logging=s.config.decision_sink->begin_match(id,opponent);
    s.match={std::move(id),std::move(opponent),{}};s.model=std::move(snapshot);
    if(s.config.training_decoder){s.match.controlled_seat=s.config.controlled_seat;s.match.self_player_id=s.config.self_player_id.value_or("");}
    s.history.clear();s.recent.clear();s.innovations.clear();s.censored_onsets.clear();s.last.reset();s.awaiting.reset();s.action.reset();
    s.next_id=0;s.last_reflection=0;s.boundary=true;s.live=true;s.retry_before_submit=false;
}
void BattleLoop::withdraw_idle() {auto& s=*impl_;if (s.ticket) s.worker.withdraw(s.ticket);}
void BattleLoop::grant_idle(IdleWorker::Clock::time_point deadline) {
    auto& s=*impl_;if (s.ticket) s.worker.grant(s.ticket,deadline,s.config.reserve);
}
void BattleLoop::abort_match() {
    auto& s=*impl_;
    if(s.last && s.unsubmitted)s.log(*s.last,s.unsubmitted->evidence);
    s.retire();s.action.reset();s.awaiting.reset();s.match.rows.clear();s.live=false;s.last.reset();
    s.delayed.reset();s.unsubmitted.reset();s.learning_capture.reset();s.learning_error.clear();
    s.buttons.reset();
    if(s.logging){s.logging=false;s.config.decision_sink->end_match(false);}
    if(s.recording){s.recording=false;s.config.trajectory_sink->end_match(false);}
}

BattleStep BattleLoop::step(const BattleFrame& frame,BattlePort& port) {
    auto& s=*impl_;
    const auto received=Clock::now();
    validate_battle_frame(frame);
    BattleStep out;
    if (s.last && s.last->round==frame.round && s.last->tick==frame.tick) {
        if (!same_battle_update(*s.last,frame)) throw std::invalid_argument("conflicting observations at one game update");
        if (s.live && s.retry_before_submit && s.unsubmitted) {
            auto pending=std::move(*s.unsubmitted);s.unsubmitted.reset();
            out=std::move(pending.evidence);
            s.deliver(frame,port,s.retry_reconsidered,out,std::move(pending.reflection_origin));
            return out;
        }
        out.duplicate=true;
        if (frame.terminal && s.live) s.finish(out); else out.finished=!s.live;
        return out;
    }
    if (!s.live) throw std::logic_error("start the battle before stepping");
    if (s.last && (frame.round<s.last->round || (frame.round==s.last->round && frame.tick<s.last->tick)))
        throw std::invalid_argument("out-of-order live game frame");
    withdraw_idle();
    const bool continuous=s.last && consecutive_battle_frames(*s.last,frame);
    if(frame.public_view && (frame.public_view->stamp().match_id!=s.match.id ||
                             frame.public_view->stamp().observer!=s.config.controlled_seat))
        throw std::invalid_argument("observation belongs to a different match or controlled seat");
    auto situation=std::make_shared<const BattleTemporalState>(s.timeline.observe(frame));
    const bool skipped=s.unsubmitted.has_value();
    if(skipped){
        s.log(*s.last,s.unsubmitted->evidence);s.unsubmitted.reset();s.retry_before_submit=false;
    }
    s.frame_received=received;
    s.input_deadline=s.config.foreground_time==Clock::duration::zero()?std::nullopt:
        std::optional<Clock::time_point>(received+s.config.foreground_time);
    const auto& percept=situation->percept;
    bool trustworthy=continuous && !skipped && (frame.active || frame.terminal);
    bool mistimed=false;
    if (s.awaiting) {
        const auto& sent=*s.awaiting;
        const bool known=trustworthy && frame.acknowledged;
        out.ack=BattleAck{sent.decision_id,frame.round,frame.tick,sent.offset,sent.input,frame.applied,known,
                          known && sent.input==frame.applied};
        mistimed=frame.acknowledged && frame.applied_at && *frame.applied_at!=sent.tick+1;
        trustworthy=known && out.ack->matched && !mistimed;
        const bool requested_applied=s.action && sent.decision_id==s.action->id &&
            s.action->chosen.inputs.at(sent.offset)==frame.applied;
        if(s.action && sent.decision_id==s.action->id)s.action->requested_path &= requested_applied;
        if(sent.decision_id)s.delayed.acknowledge(frame.round,frame.tick,sent.decision_id,sent.offset,frame.applied,trustworthy && requested_applied);
        s.awaiting.reset();
    }
    const bool gap=!continuous || !trustworthy;
    out.matured_forecasts=s.delayed.observe(frame.round,frame.tick,percept,!gap && (frame.active||frame.terminal),frame.terminal,
                                            frame.public_view?frame.public_view->stamp().origin:BattleEvidenceOrigin::live);
    for(const auto& result:out.matured_forecasts){
        if(result.status!=BattlePlanFeedbackStatus::evaluated || result.updates<=s.config.command_updates)continue;
        auto old=std::find_if(s.innovations.begin(),s.innovations.end(),[&](const auto& v){return v.decision_id==result.decision_id;});
        if(old==s.innovations.end() || !old->observed_window)continue;
        double error=0.,support=0.;
        auto add=[&](const auto& fields){for(const auto& item:fields)if(item.error){
            error+=item.support*std::abs(*item.error);support+=item.support;
        }};
        add(result.health);add(result.resources);add(result.positions);
        if(support>0.)old->continuation_error=error/support;
    }
    if (gap) s.history.clear();
    if (frame.acknowledged && (frame.active || frame.terminal)) remember(s.history,frame.applied,s.config.recent_inputs);
    bool reconsidered=false;
    std::shared_ptr<const BattleQuery> reflection_origin;
    if (s.action) {
        auto& a=*s.action;
        if (trustworthy) {
            ++a.acknowledged;a.reply.add(frame);a.applied.push_back(frame.applied);
            auto feedback=port.action_feedback(*s.last,frame,a.chosen.family);
            a.feedback.contacts.insert(a.feedback.contacts.end(),feedback.contacts.begin(),feedback.contacts.end());
            for(const auto& change:feedback.public_changes){
                if(change.tick!=frame.tick || static_cast<unsigned>(change.seat)>1 || change.source.empty())
                    throw std::invalid_argument("public stage change lacks matching clock, seat or source");
                a.feedback.public_changes.push_back(change);
            }
            if(a.acknowledged==1 && feedback.cancel_before)a.feedback.cancel_before=feedback.cancel_before;
            if(feedback.startup)a.feedback.startup=feedback.startup;
            if(feedback.active)a.feedback.active=feedback.active;
            if(feedback.recovery)a.feedback.recovery=feedback.recovery;
            if(feedback.escaped.value_or(false))a.feedback.escaped=true;
            if(frame.public_view)a.feedback.cancel_after=battle_constraint(frame.public_view->self(),BattleConstraintKind::cancel,frame.tick,frame.tick);
            if(feedback.cancel_after)a.feedback.cancel_after=feedback.cancel_after;
        }
        const bool done=a.acknowledged==s.config.command_updates;
        std::optional<BattlePrefixEvidence> current_prefix;
        if(trustworthy && a.requested_path && s.config.strategic_play){
            if(const auto* forecast=concrete_forecast(*a.initial,a.chosen.family))
                current_prefix=forecast->assess_prefix(a.reply.onset(),static_cast<unsigned>(a.acknowledged));
        }
        if(current_prefix)a.prefix=current_prefix;
        else if(!trustworthy || !a.requested_path || !a.reply.has_onset())a.prefix.reset();
        const bool timing_surprise=current_prefix && current_prefix->rarity_upper<s.config.surprise_probability;
        const auto* response=override_response(*a.initial,a.chosen.family);
        const auto& moves=response?response->replies:a.initial->forecast.moves;
        const double unknown=response?response->unknown_mass:a.initial->forecast.unknown_mass;
        const bool phase_surprise=a.reply.has_onset() && !moves.empty() &&
            probability(moves,a.reply.reply())+unknown<s.config.surprise_probability;
        const bool surprise=s.config.interrupt_on_surprise && trustworthy && a.requested_path && !done && (timing_surprise || phase_surprise);
        const bool illegal=trustworthy && !frame.terminal && !done &&
            (!port.legal(frame,a.requests()[a.acknowledged]) || !port.legal(frame,a.chosen.inputs[a.acknowledged]));
        const bool imminent=trustworthy && s.config.strategic_play && !done && s.situation &&
            situation->incoming.first_contact && *situation->incoming.first_contact<=1. &&
            (!s.situation->incoming.first_contact || *s.situation->incoming.first_contact>1.);
        const bool escape=a.feedback.escaped.value_or(false);
        const bool public_change=trustworthy && !a.feedback.public_changes.empty();
        if (gap || !frame.active || done || surprise || illegal || imminent || escape || public_change || frame.terminal) {
            const char* why=gap ? (mistimed?"input_timing":out.ack && out.ack->known && !out.ack->matched ? "input_mismatch" : "discontinuity_or_input") :
                            frame.terminal ? "terminal" : !frame.active ? "inactive" :
                            done ? "window_complete" : escape ? "opponent_escaped" : public_change ? "public_action_change" : imminent ? "incoming_contact" :
                            surprise && timing_surprise ? (a.prefix->first_action ? "unexpected_onset_at_update" : "expected_onset_not_seen") :
                            surprise ? "unexpected_opponent_action" : "command_unavailable";
            reflection_origin=a.query;
            out.reflection=s.reflect(frame,percept,why,trustworthy);
            if(public_change)s.tactic.interrupt(ActionInterruption::public_action_change);
            reconsidered=surprise || illegal || imminent || escape || public_change;
            if (!done || gap) s.retire();
        }
    }
    if (gap) {s.recent.clear();s.previous_commands.clear();s.tactic.interrupt();s.strategy.reset();s.boundary=true;s.retire();}
    s.situation=std::move(situation);
    s.last=frame;s.last_percept=percept;s.retry_before_submit=false;
    if (frame.terminal) {
        s.buttons.reset();
        s.revise(reflection_origin,out,s.input_deadline);
        s.capture(frame,port,out);
        try{s.finish(out);}catch(...){s.log(frame,out);throw;}
        s.log(frame,out);return out;
    }
    s.deliver(frame,port,reconsidered,out,std::move(reflection_origin));
    return out;
}
} // namespace fightlab::strategy
