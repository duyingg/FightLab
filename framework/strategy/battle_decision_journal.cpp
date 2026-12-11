#include "battle_decision_journal.hpp"
#include "battle_loop.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <limits>
#include <locale>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>

namespace fightlab::strategy {
namespace {
// In-process tokens avoid formatting doubles or touching the file from the
// submitting thread. Keys point only to literals in this translation unit.
enum Token : unsigned char { key_token=1,text_token,unsigned_token,signed_token,float_token,true_token,false_token,null_token };
struct FrameSlot {
    std::vector<char> buffer;
    std::size_t size{},session{},omitted{},cut_strings{};
    std::uint64_t ordinal{},round{},tick{};
    bool reduced{};
};
struct Tokens {
    FrameSlot& dst;const BattleDecisionJournalOptions& limits;
    bool first=true,failed=false;
    void bytes(const void* data,std::size_t n) noexcept {
        if(failed)return;
        if(n>dst.buffer.size()-dst.size){failed=true;return;}
        if(n)std::memcpy(dst.buffer.data()+dst.size,data,n);dst.size+=n;
    }
    template<class T>void pod(T value){bytes(&value,sizeof(value));}
    void mark(unsigned char c){pod(c);}
    void value(bool v){mark(v?true_token:false_token);}
    template<class T,std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T,bool>,int> =0>
    void value(T v){if constexpr(std::is_signed_v<T>){mark(signed_token);pod(std::int64_t(v));}else{mark(unsigned_token);pod(std::uint64_t(v));}}
    void value(double v){if(std::isfinite(v)){mark(float_token);pod(v);}else mark(null_token);}
    void value(std::string_view v){
        const auto n=std::min(limits.string_bytes,v.size());dst.cut_strings+=n!=v.size();
        mark(text_token);pod(std::uint32_t(n));bytes(v.data(),n);
    }
    void value(const std::string& v){value(std::string_view(v));}
    void value(const char* v){value(std::string_view(v));}
    template<class T>void value(const std::optional<T>& v){if(v)value(*v);else mark(null_token);}
    template<class F>void object(F fill){
        if(failed)return;
        mark('{');const bool outer=first;first=true;fill();first=outer;mark('}');
    }
    template<class F>void field(const char* key,F emit){
        if(failed)return;
        if(!first)mark(',');first=false;mark(key_token);pod(key);mark(':');emit();
    }
    template<class T>void item(const char* key,const T& v){field(key,[&]{value(v);});}
    template<class T,class F>void list(const T& list,F emit){
        if(failed)return;
        mark('[');const auto count=std::min<std::size_t>(limits.max_items,list.size());dst.omitted+=list.size()-count;
        for(std::size_t i=0;i<count && !failed;++i){
            const auto prior=dst.size;const bool outer=first;
            if(i)mark(',');emit(list[i]);
            if(failed || dst.size+256>dst.buffer.size()){
                dst.size=prior;first=outer;failed=false;dst.omitted+=count-i;break;
            }
        }
        mark(']');
    }
    template<class T>void numbers(const char* key,const T& list){field(key,[&]{this->list(list,[&](const auto& n){value(n);});});}
    template<class T,class F>void objects(const char* key,const T& list,F emit){
        field(key,[&]{this->list(list,[&](const auto& v){object([&]{emit(v);});});});
    }
};
const char* provider(BattleWorldSource s){
    switch(s){case BattleWorldSource::rule:return "rule";case BattleWorldSource::learned:return "learned";case BattleWorldSource::observation:return "observation";}
    return "unknown";
}
const char* tactic(OpponentTactic t){
    switch(t){case OpponentTactic::closing:return "closing";case OpponentTactic::spacing:return "spacing";
    case OpponentTactic::expenditure:return "expenditure";case OpponentTactic::holding:return "holding";case OpponentTactic::variation:return "variation";}
    return "unknown";
}
const char* reason(BattleFailureCause c){
    switch(c){case BattleFailureCause::opponent_prediction:return "opponent_prediction";case BattleFailureCause::world_prediction:return "world_prediction";
    case BattleFailureCause::tactical_choice:return "tactical_choice";case BattleFailureCause::risk_assessment:return "risk_assessment";
    case BattleFailureCause::input_timing:return "input_timing";case BattleFailureCause::execution_mismatch:return "execution_mismatch";
    case BattleFailureCause::unresolved:return "unresolved";}return "unknown";
}
const char* feedback_status(BattlePlanFeedbackStatus s){
    switch(s){case BattlePlanFeedbackStatus::evaluated:return "evaluated";case BattlePlanFeedbackStatus::no_supported_endpoint:return "no_supported_endpoint";
    case BattlePlanFeedbackStatus::different_own_path:return "different_own_path";case BattlePlanFeedbackStatus::unconfirmed_input:return "unconfirmed_input";
    case BattlePlanFeedbackStatus::discontinuity:return "discontinuity";case BattlePlanFeedbackStatus::round_changed:return "round_changed";
    case BattlePlanFeedbackStatus::terminal_before_horizon:return "terminal_before_horizon";case BattlePlanFeedbackStatus::missing_observation:return "missing_observation";}
    return "unknown";
}
void onset(Tokens& w,const char* key,const BattleOnset& v){
    w.field(key,[&]{w.object([&]{w.item("observed",v.observed);w.item("action",v.action);w.item("offset",v.offset);});});
}
void probability(Tokens& w,const char* key,const std::vector<MoveProbability>& values){
    w.objects(key,values,[&](const auto& v){w.item("id",v.move);w.item("p",v.probability);});
}
void seen_fighter(Tokens& w,const BattleFighter& f){
    w.item("known",f.known);
    auto known=[&](const char* label,BattleField bit,auto v){w.field(label,[&]{if(battle_knows(f.known,bit))w.value(v);else w.mark(null_token);});};
    known("character",BattleField::character,f.character);known("action",BattleField::action,f.action);known("phase",BattleField::phase,f.phase);
    known("action_frame",BattleField::action_frame,f.action_frame);known("x",BattleField::position,f.x);known("y",BattleField::position,f.y);
    known("hp",BattleField::hp,f.hp);known("resource",BattleField::resource,f.resource);known("facing",BattleField::facing,f.facing);
}
void percept(Tokens& w,const BattlePercept& p){
    w.item("coarse",p.coarse);w.item("detail",p.detail);w.item("temporal_key",p.temporal_key);
    w.item("self_action_frame",p.self_action_frame);w.item("foe_action_frame",p.foe_action_frame);
    w.item("self_known",p.self_known);w.item("foe_known",p.foe_known);
    const bool geometry=battle_knows(p.self_known,BattleField::position)&&battle_knows(p.foe_known,BattleField::position);
    auto known=[&](const char* key,bool present,auto value){w.field(key,[&]{if(present)w.value(value);else w.mark(null_token);});};
    known("distance",geometry,p.distance);known("closing",geometry&&p.motion_known,p.closing);known("height",geometry,p.height);
    known("self_action",battle_knows(p.self_known,BattleField::action),p.self_action);
    known("foe_action",battle_knows(p.foe_known,BattleField::action),p.foe_action);
    known("self_phase",battle_knows(p.self_known,BattleField::phase),p.self_phase);
    known("foe_phase",battle_knows(p.foe_known,BattleField::phase),p.foe_phase);
    known("self_hp",battle_knows(p.self_known,BattleField::hp),p.self_hp);known("foe_hp",battle_knows(p.foe_known,BattleField::hp),p.foe_hp);
    known("self_resource",battle_knows(p.self_known,BattleField::resource),p.self_resource);
    known("foe_resource",battle_knows(p.foe_known,BattleField::resource),p.foe_resource);
    if(geometry && p.positions)w.numbers("xy",*p.positions);
}
void path(Tokens& w,const BattleProjectedPath& p){
    w.item("p",p.probability);w.item("terminal",p.terminal);
    w.objects("steps",p.steps,[&](const auto& s){w.item("own",s.command);w.item("enemy",s.reply);w.item("updates",s.updates);
        w.item("source",provider(s.source));onset(w,"first_onset",s.onset);});
    if(p.endpoint)w.field("endpoint",[&]{w.object([&]{percept(w,*p.endpoint);});});
}
void submission_timing(Tokens& w,const BattleExecution& e){
    w.item("requested_input",e.requested_input);
    w.item("observation_to_submit_ns",e.observation_to_submit.count());
    w.item("transport_elapsed_ns",e.transport_elapsed.count());
    w.field("foreground_budget_ns",[&]{if(e.foreground_budget)w.value(e.foreground_budget->count());else w.mark(null_token);});
    w.field("submission_deadline_missed",[&]{if(e.foreground_budget)w.value(e.submission_deadline_missed);else w.mark(null_token);});
}
void physical(Tokens& w,const BattleFrame& f,const BattleStep& step){
    if(!step.fallback_reason.empty())w.item("fallback_reason",step.fallback_reason);
    w.item("finished",step.finished);w.item("experience_committed",step.committed);w.item("duplicate",step.duplicate);
    w.field("observed",[&]{w.object([&]{
        w.item("active",f.active);w.item("terminal",f.terminal);w.item("acknowledged",f.acknowledged);
        w.field("applied",[&]{if(f.acknowledged)w.value(f.applied);else w.mark(null_token);});w.item("applied_at",f.applied_at);
        w.field("self",[&]{w.object([&]{seen_fighter(w,f.self);});});w.field("foe",[&]{w.object([&]{seen_fighter(w,f.foe);});});
        if(f.public_view){const auto& stamp=f.public_view->stamp();w.item("source",stamp.source);w.item("physical_observer",static_cast<unsigned>(stamp.observer));
            const char* origin=stamp.origin==BattleEvidenceOrigin::live?"live":stamp.origin==BattleEvidenceOrigin::replay?"replay":
                               stamp.origin==BattleEvidenceOrigin::predicted?"predicted":"hypothetical";w.item("origin",origin);}
    });});
    if(step.execution){const auto& e=*step.execution;w.field("submission",[&]{w.object([&]{
        w.item("decision_id",e.decision_id);w.item("round",e.round);w.item("tick",e.tick);w.item("offset",e.offset);w.item("sent",e.input);
        submission_timing(w,e);});});}
    if(step.ack){const auto& a=*step.ack;w.field("readback",[&]{w.object([&]{
        w.item("decision_id",a.decision_id);w.item("round",a.round);w.item("tick",a.tick);w.item("offset",a.offset);w.item("expected",a.expected);
        w.item("known",a.known);w.item("matched",a.matched);w.field("actual",[&]{if(a.known)w.value(a.actual);else w.mark(null_token);});});});}
    if(step.uncertain_submission){const auto& e=*step.uncertain_submission;w.field("uncertain_submission",[&]{w.object([&]{
        w.item("decision_id",e.decision_id);w.item("round",e.round);w.item("tick",e.tick);w.item("offset",e.offset);
        w.item("requested",e.input);w.item("confirmed",false);submission_timing(w,e);});});}
}
void bounds(Tokens& w,const BattleWorldBounds& b){
    w.item("utility_absolute",b.utility_absolute);w.item("loo_utility_max",b.loo_utility_max);w.item("loo_health_max",b.loo_health_max);
    w.item("loo_resource_max",b.loo_resource_max);w.item("loo_position_max",b.loo_position_max);w.item("calibration_matches",b.calibration_matches);
}
void move_guess(Tokens& w,const BattleMoveGuess& m){
    w.item("action_id",m.action);w.item("p",m.probability);w.item("mean_offset",m.mean_offset);
    w.item("matches",m.matches);w.item("named_matches",m.named_matches);w.item("corrections",m.corrections);
    w.objects("onset_updates",m.offset_probabilities,[&](const auto& bin){w.item("offset",bin.first);w.item("joint_p",bin.second);});
}
void decision(Tokens& w,const BattleDecision& d){
    const auto& r=d.reasoning;const auto& f=r.forecast;
    w.item("decision_id",d.id);w.item("round",d.round);w.item("tick",d.tick);w.item("incumbent",d.incumbent);
    w.item("chosen",d.chosen);w.numbers("planned_inputs",d.inputs);w.item("last_reflection_id",d.last_reflection_id);
    if(d.expected_family){
        w.item("projected_family",*d.expected_family);w.numbers("expected_inputs",d.expected_inputs);
        w.numbers("base_expected_inputs",d.base_expected_inputs);
    }
    if(!d.model_fallback.empty())w.item("model_fallback",d.model_fallback);
    const auto& opt=d.tactical_option;
    w.field("option",[&]{w.object([&]{
        w.item("stage",opt.stage);w.item("continued",opt.continued);w.item("interrupted",opt.interrupted);
        w.item("reason",action_interruption_name(opt.reason));w.item("source_matches",opt.independent_matches);w.item("score",opt.score);
    });});
    w.field("attribution",[&]{w.object([&]{
        w.item("schema",decision_attribution_schema);w.item("base_family",d.incumbent);w.numbers("base_inputs",d.base_inputs);
        w.item("tactical_family",d.tactical_family);w.item("search_family",d.search_family);
        w.item("selected_family",d.chosen);w.numbers("selected_inputs",d.inputs);w.item("mode",d.selection_mode());
        w.item("behavior_probability",std::optional<double>{});w.item("behavior_probability_status",behavior_probability_unavailable);
        w.item("on_policy_eligible",false);
    });});
    w.item("prior_reflections",d.prior_reflections);w.item("from_ponder",d.from_ponder);w.item("reconsidered",d.reconsidered);
    w.item("ponder_challenger",d.ponder_challenger);
    if(d.query){w.item("opponent_id",d.query->opponent_id);w.item("selection_seed",d.query->selection_seed);}
    if(d.query && d.query->model){
        const auto& m=*d.query->model;
        w.field("model",[&]{w.object([&]{
            w.item("provider",m.provider);w.item("generation",m.generation);w.item("horizon_updates",m.horizon);
            w.item("raw_state_value",m.state_value);probability(w,"candidate_prior",m.policy);
            auto head=[&](const char* name,const BattleModelHead& h){w.field(name,[&]{w.object([&]{
                w.item("available",h.available);w.item("trained",h.trained);w.item("calibration",h.calibration);w.item("runtime_enabled",h.runtime_enabled);
            });});};
            head("policy",m.policy_head);head("value",m.value_head);head("reply",m.reply_head);head("onset",m.onset_head);head("world",m.world_head);
        });});
    }
    w.item("foreground_timed_out",d.foreground_timed_out);w.field("perception",[&]{w.object([&]{percept(w,d.perception);});});
    w.objects("legal_candidates",d.menu,[&](const auto& v){
        w.item("family",v.family);w.numbers("planned_inputs",v.inputs);
        if(v.comparison)w.field("physical_comparison",[&]{w.object([&]{
            const auto& c=*v.comparison;w.numbers("reference_inputs",c.reference);w.item("paired_matches",c.paired_matches);
            w.item("context_scope",static_cast<unsigned>(c.scope));w.item("mean_gain",c.mean_gain);w.item("conservative_gain",c.conservative_gain);
            w.item("includes_continuation",c.includes_continuation);w.item("match",c.witness_match);w.item("track",c.track);
            w.item("reference_round",c.reference_round);w.item("reference_tick",c.reference_tick);
            w.item("candidate_round",c.candidate_round);w.item("candidate_tick",c.candidate_tick);
        });});
    });
    w.objects("mixture",r.policy.mixture,[&](const auto& v){w.item("command",v.command);w.item("p",v.probability);
        w.item("expected",v.expected_value);w.item("worst",v.worst_value);w.item("coverage",v.coverage);});
    w.field("recall",[&]{w.object([&]{w.item("snapshot_matches",d.snapshot_matches);w.item("prior_matches",f.prior_matches);
        if(d.followup_context_level && d.query){
            w.item("followup_context_level",*d.followup_context_level);
            const auto contact=d.followup_contact;
            w.item("followup_contact",contact==ActionContact::hit?"hit":contact==ActionContact::blocked?"blocked":
                   contact==ActionContact::whiff?"whiff":"pooled");
            w.objects("historical_followups",d.query->followup_replies,[&](const auto& e){
                w.item("own",e.command);w.item("enemy",e.reply);w.item("match_weight",e.match_weight);w.item("matches",e.matches);});
        }
        w.item("named_matches",f.named_matches);w.numbers("recent_replies",d.recent_replies);
        w.objects("sources",f.sources,[&](const auto& s){w.item("match_id",s.match_id);w.item("opponent_id",s.opponent_id);
            w.item("context_level",s.context_level);w.item("samples",s.samples);w.item("history_samples",s.history_samples);w.item("same_opponent",s.same_opponent);});});});
    w.field("prediction",[&]{w.object([&]{
        for(const auto& c:r.onsets)if(c.command==d.forecast_family()){
            w.item("chosen_unknown_mass",c.unknown_mass);w.objects("chosen_first_actions",c.moves,[&](const auto& m){move_guess(w,m);});
            break;
        }
        probability(w,"enemy_phases",f.moves);w.item("phase_unknown",f.unknown_mass);
        w.objects("intents",r.intent.intents,[&](const auto& p){w.item("tactic",tactic(p.tactic));w.item("p",p.probability);});
        w.item("intent_unknown",r.intent.unknown_intent_mass);w.item("strategy_change_p",r.intent.change_probability);
        w.item("named_retention",r.intent.named_retention);
        w.objects("concrete_by_own",r.onsets,[&](const auto& c){w.item("own",c.command);w.item("unknown",c.unknown_mass);
            w.objects("first_actions",c.moves,[&](const auto& m){move_guess(w,m);});});
    });});
    w.field("simulation",[&]{w.object([&]{
        w.item("depth",r.depth);w.item("joint_evaluations",r.joint_evaluations);w.item("unknown_joints",r.unknown_joints);
        w.item("observed_branches",r.observed_branches);w.item("budget_exhausted",r.budget_exhausted);w.item("partial_root",r.partial_root);
        w.objects("candidates",r.candidates,[&](const auto& c){w.item("own",c.command);w.item("lower",c.lower);w.item("upper",c.upper);
            w.item("known_mass",c.coverage);w.item("immediate_known",c.immediate_coverage);});
        w.objects("horizons",r.states,[&](const auto& h){w.item("own",h.command);w.item("updates",h.updates);w.item("known_mass",h.support);
            w.item("unknown_mass",std::max(0.,1.-h.support));w.item("health_support",h.health_support);w.item("resource_support",h.resource_support);
            w.item("position_support",h.position_support);w.item("terminal_mass",h.terminal_probability);w.item("single_command",h.single_command);
            if(h.health_support>0.)w.numbers("predicted_hp",h.health);if(h.resource_support>0.)w.numbers("predicted_resources",h.resources);
            if(h.position_support>0.)w.numbers("predicted_xy",h.positions);w.objects("retained_paths",h.likely_paths,[&](const auto& q){path(w,q);});});
        w.objects("branches",r.branches,[&](const auto& b){w.item("ply",b.ply);w.item("parent",b.parent);w.item("own",b.command);w.item("enemy",b.reply);
            w.item("enemy_p",b.reply_probability);w.item("outcome_p",b.outcome_probability);w.item("utility",b.utility);w.item("terminal",b.terminal);
            w.item("source",provider(b.world_source));w.item("provider",b.world_provider);w.item("support_matches",b.matches);
            w.item("physical_sequence_matched",b.physical_sequence_matched);
            w.item("followup_matches",b.followup_matches);
            if(!b.continuation_mixture.empty())
                w.objects("continuation_mixture",b.continuation_mixture,[&](const auto& m){w.item("own",m.command);w.item("p",m.probability);});
            if(b.continuation_fallback)w.item("continuation_fallback",*b.continuation_fallback);
            w.item("witness_match",b.source_match);w.item("witness_tick",b.source_tick);onset(w,"first_onset",b.onset);
            w.field("uncertainty",[&]{w.object([&]{bounds(w,b.model_error);});});});
    });});
}

void reflection(Tokens& w,const BattleReflection& r){
    w.item("decision_id",r.decision_id);w.item("round",r.round);w.item("start",r.start_tick);w.item("end",r.end_tick);w.item("updates",r.updates);
    w.item("chosen",r.chosen);w.item("reason",r.end_reason);w.item("resolved",r.forecast_resolved);w.item("complete_window",r.complete_window);
    w.field("confirmed_stage_contact",[&]{if(r.confirmed_stage_contact)w.value(action_contact_name(*r.confirmed_stage_contact));else w.value(std::optional<double>{});});
    if(!r.public_changes.empty())w.objects("public_changes",r.public_changes,[&](const auto& c){
        w.item("tick",c.tick);w.item("seat",static_cast<unsigned>(c.seat));w.item("before",c.before);w.item("after",c.after);
        w.item("event",action_public_change_name(c.kind));w.item("source",c.source);});
    w.item("observed_utility_available",r.utility_observed);if(r.utility_observed)w.item("observed_utility",r.actual_utility);
    if(r.forecast_resolved)w.item("observed_phase",r.actual_reply);onset(w,"observed_onset",r.actual_onset);
    w.item("p_before",r.probability_before);w.item("revised_forecast_available",r.revised_forecast_available);
    if(r.revised_forecast_available)w.item("p_after",r.probability_after);
    w.item("predicted_lower",r.predicted_lower);w.item("predicted_upper",r.predicted_upper);w.item("predicted_coverage",r.predicted_coverage);
    w.item("predicted_given_reply",r.predicted_given_reply);w.item("utility_error",r.utility_error);w.item("log_loss",r.log_loss);
    w.item("predicted_first",r.most_likely_onset);w.item("actual_first_p",r.onset_probability);w.item("onset_unknown",r.onset_unknown_mass);
    w.item("onset_log_loss",r.onset_log_loss);w.item("predicted_offset_given_actual",r.expected_onset_offset);
    w.item("observed_action_and_offset_p",r.timed_onset_probability);w.item("timed_onset_log_loss",r.timed_onset_log_loss);
    if(r.censored_onset)w.field("right_censored_onset",[&]{w.object([&]{
        w.item("quiet_through_update",r.censored_onset->quiet_updates);w.item("contradicted_early_mass",r.censored_onset->premature_mass);
    });});
    if(r.onset_prefix)w.field("onset_prefix",[&]{w.object([&]{
        const auto& p=*r.onset_prefix;w.item("elapsed",p.update);w.item("observed_first_action",p.first_action);
        w.item("supported_mass_at_risk",p.supported_risk_mass);w.item("unknown_mass",p.unknown_mass);
        w.item("conditional_p_upper",p.probability_upper);w.item("conditional_rarity_upper",p.rarity_upper);
    });});
    w.item("updated",r.calibration_updated);w.item("recorded_experience",r.experience_recorded);w.item("surprise",r.surprise);
    w.item("idle_ready",r.ponder_ready);w.item("idle_depth",r.ponder_depth);w.item("idle_grants",r.idle_grants);
    w.item("idle_checkpoints",r.idle_checkpoints);w.item("idle_failed",r.ponder_failed);
    w.objects("causes",r.causes,[&](const auto& c){w.item("cause",reason(c.cause));w.item("magnitude",c.magnitude);w.item("evidence",c.evidence);});
}
void error_field(Tokens& w,const BattlePlanFieldError& f){
    w.item("support",f.support);w.item("predicted",f.predicted);w.item("observed",f.actual);w.item("observed_minus_predicted",f.error);
}
void matured(Tokens& w,const BattlePlanFeedback& f){
    w.item("decision_id",f.decision_id);w.item("round",f.round);w.item("start",f.start_tick);w.item("due",f.due_tick);
    w.item("observed_tick",f.observed_tick);w.item("updates",f.updates);w.item("chosen",f.chosen);w.item("status",feedback_status(f.status));
    w.item("forecast_support",f.forecast_support);w.item("unknown_mass",f.unknown_mass);w.item("retained_path_mass",f.retained_path_mass);
    w.item("matched_path_mass",f.matched_path_mass);w.item("unmatched_path_mass",f.unmatched_path_mass);w.item("unretained_support",f.unretained_support);
    w.item("full_root",f.used_full_root_forecast);w.numbers("source_mass_rule_learned_observation",f.source_mass);
    w.item("source_unassigned_mass",f.source_unassigned_mass);
    auto field=[&](const auto& v){error_field(w,v);};
    w.objects("health_self_foe",f.health,field);w.objects("resource_self_foe",f.resources,field);
    w.objects("xy_self_foe",f.positions,field);w.field("terminal",[&]{w.object([&]{field(f.terminal);});});
    w.objects("real_action_path",f.actual_own_path,[&](const auto& a){w.item("decision_id",a.decision_id);w.item("first_applied",a.first_applied_tick);
        w.item("family",a.family);w.numbers("confirmed_inputs",a.physical_inputs);});
    w.objects("matched_forecast_paths",f.matched_paths,[&](const auto& p){path(w,p);});
}
void capture(FrameSlot& row,const BattleDecisionJournalOptions& opt,const BattleFrame& f,const BattleStep& step){
    row.size=0;row.omitted=0;row.cut_strings=0;row.reduced=false;Tokens w{row,opt};
    w.object([&]{
        physical(w,f,step);
        if(step.decision){w.item("decision_id",step.decision->id);w.item("chosen",step.decision->chosen);}
        if(step.reflection)w.field("reflection",[&]{w.object([&]{reflection(w,*step.reflection);});});
        w.objects("delayed_feedback",step.matured_forecasts,[&](const auto& m){matured(w,m);});
        if(step.decision)w.field("decision",[&]{w.object([&]{decision(w,*step.decision);});});
    });
    if(!w.failed)return;
    row.size=0;row.reduced=true;Tokens fallback{row,opt};
    fallback.object([&]{
        physical(fallback,f,step);
        if(step.decision){fallback.item("decision_id",step.decision->id);fallback.item("chosen",step.decision->chosen);
            fallback.item("incumbent",step.decision->incumbent);}
        if(step.reflection)fallback.item("reflection_decision_id",step.reflection->decision_id);
        fallback.item("delayed_feedback_count",step.matured_forecasts.size());fallback.item("coverage","frame_detail_exceeded_byte_budget");
    });
    if(fallback.failed)throw std::length_error("minimal decision receipt exceeds the slot budget");
}

// Decode only on the writer thread. Illegal input UTF-8 is represented by a
// replacement escape, so a source string cannot invalidate or split the JSONL.
void quote(std::ostream& out,std::string_view s){
    static constexpr char hex[]="0123456789abcdef";out.put('"');
    for(std::size_t i=0;i<s.size();){
        const auto c=static_cast<unsigned char>(s[i]);
        if(c<0x80){++i;if(c=='"' || c=='\\'){out.put('\\');out.put(char(c));}
            else if(c<32){out<<"\\u00"<<hex[c>>4]<<hex[c&15];}else out.put(char(c));continue;}
        const unsigned n=c>=0xc2 && c<=0xdf?2:c>=0xe0 && c<=0xef?3:c>=0xf0 && c<=0xf4?4:0;
        bool valid=n && i+n<=s.size();
        if(valid){
            const auto b=static_cast<unsigned char>(s[i+1]);
            valid=!(c==0xe0 && b<0xa0) && !(c==0xed && b>=0xa0) && !(c==0xf0 && b<0x90) && !(c==0xf4 && b>=0x90);
            for(unsigned j=1;j<n && valid;++j)valid=(static_cast<unsigned char>(s[i+j])&0xc0)==0x80;
        }
        if(valid){out.write(s.data()+i,n);i+=n;}else{out<<"\\ufffd";++i;}
    }
    out.put('"');
}
template<class T>T take(const FrameSlot& s,std::size_t& at){
    if(at>s.size || sizeof(T)>s.size-at)throw std::runtime_error("short decision token");
    T n;std::memcpy(&n,s.buffer.data()+at,sizeof(n));at+=sizeof(n);return n;
}
void render(std::ostream& out,const FrameSlot& row){
    for(std::size_t at=0;at<row.size;){
        const auto tag=take<unsigned char>(row,at);
        switch(tag){
        case key_token:quote(out,take<const char*>(row,at));break;
        case text_token:{const auto n=take<std::uint32_t>(row,at);if(n>row.size-at)throw std::runtime_error("short decision text");
            quote(out,{row.buffer.data()+at,n});at+=n;break;}
        case unsigned_token:out<<take<std::uint64_t>(row,at);break;
        case signed_token:out<<take<std::int64_t>(row,at);break;
        case float_token:{char b[128];const auto n=take<double>(row,at);
            const auto res=std::to_chars(b,b+sizeof(b),n,std::chars_format::general,std::numeric_limits<double>::max_digits10);
            if(res.ec!=std::errc{})throw std::runtime_error("cannot encode decision scalar");out.write(b,res.ptr-b);break;}
        case true_token:out<<"true";break;case false_token:out<<"false";break;case null_token:out<<"null";break;
        case '{':case '}':case '[':case ']':case ',':case ':':out.put(char(tag));break;
        default:throw std::runtime_error("unknown decision token");
        }
    }
}

enum class State:unsigned char{free,open,ended};
struct Session {
    std::atomic<State> state{State::free};
    std::string match,opponent;
    std::uint64_t serial{},seen{},accepted{},lost{},reduced{},omitted{},cut{},last_tick{},last_round{};
    bool requested_complete{},terminal_seen{};
    // Only the worker writes the following fields while this slot is open or ended.
    bool header{};
    std::uint64_t written{},last_ordinal{};
};
struct Reservation {
    std::filesystem::path lock;
    explicit Reservation(const std::filesystem::path& file){
        if(!file.parent_path().empty())std::filesystem::create_directories(file.parent_path());
        auto claim=file;claim+=".writer";
        if(!std::filesystem::create_directory(claim))throw std::runtime_error("decision journal is already claimed");
        lock=std::move(claim);
    }
    ~Reservation(){std::error_code ec;std::filesystem::remove(lock,ec);}
};
void gap(std::ostream& out,Session& s,std::uint64_t next){
    if(next>s.last_ordinal+1)out<<"{\"event\":\"gap\",\"session\":"<<s.serial<<",\"first_ordinal\":"<<s.last_ordinal+1
        <<",\"last_ordinal\":"<<next-1<<",\"count\":"<<next-s.last_ordinal-1<<"}\n";
}
void header(std::ostream& out,Session& s){
    if(s.header)return;
    out<<"{\"event\":\"match_begin\",\"session\":"<<s.serial<<",\"match_id\":";quote(out,s.match);
    out<<",\"opponent_id\":";quote(out,s.opponent);out<<"}\n";s.header=true;
}
} // namespace

struct BattleDecisionJournal::Impl {
    std::filesystem::path file;
    BattleDecisionJournalOptions options;
    std::vector<FrameSlot> ring;
    std::unique_ptr<Session[]> sessions;
    std::size_t active=std::numeric_limits<std::size_t>::max();
    std::atomic<std::uint64_t> published{},consumed{},matches{},rejected{},observed{},enqueued{},written{},dropped{},
        reduced{},clipped{},strings{},finished{};
    std::atomic<bool> stopping{},failed{},closed{};
    std::array<char,512> failure{};
    std::mutex wait_mutex;
    std::condition_variable wake;
    std::thread worker;
    explicit Impl(std::filesystem::path p,BattleDecisionJournalOptions o):file(std::move(p)),options(o){
        if(file.empty() || !o.queue_frames || !o.pending_matches || !o.max_items || o.frame_bytes<4096 ||
           !o.string_bytes || o.string_bytes>UINT32_MAX || o.queue_frames>std::numeric_limits<std::size_t>::max()/o.frame_bytes)
            throw std::invalid_argument("invalid decision journal path or bounded queue configuration");
        ring.resize(o.queue_frames);for(auto& slot:ring)slot.buffer.resize(o.frame_bytes);
        sessions=std::make_unique<Session[]>(o.pending_matches);
        for(std::size_t i=0;i<o.pending_matches;++i){
            sessions[i].match.reserve(o.string_bytes);sessions[i].opponent.reserve(o.string_bytes);
        }
        worker=std::thread([this]{write_loop();});
    }
    bool current() const{return active<options.pending_matches;}
    void end(bool complete) noexcept {
        if(!current())return;
        auto& s=sessions[active];s.requested_complete=complete;
        active=std::numeric_limits<std::size_t>::max();s.state.store(State::ended,std::memory_order_release);wake.notify_one();
    }
    bool begin(const std::string& id,const std::string& opponent) noexcept {
        end(false);
        if(stopping.load() || failed.load() || id.empty() || id.size()>options.string_bytes || opponent.size()>options.string_bytes){++rejected;return false;}
        for(std::size_t i=0;i<options.pending_matches;++i){
            auto& s=sessions[i];if(s.state.load(std::memory_order_acquire)!=State::free)continue;
            // Only this lane claims free slots. The acquire above pairs with the
            // writer's release after flushing the previous match footer.
            try{s.match=id;s.opponent=opponent;}catch(...){++rejected;return false;}
            s.serial=++matches;s.seen=s.accepted=s.lost=s.reduced=s.omitted=s.cut=s.last_tick=s.last_round=0;
            s.header=s.terminal_seen=s.requested_complete=false;s.written=s.last_ordinal=0;active=i;
            s.state.store(State::open,std::memory_order_release);wake.notify_one();return true;
        }
        ++rejected;return false;
    }
    bool push(const BattleFrame& frame,const BattleStep& step) noexcept {
        ++observed;
        if(!current()){++dropped;return false;}
        auto& s=sessions[active];++s.seen;s.last_tick=frame.tick;s.last_round=frame.round;
        if(frame.public_view){
            const auto origin=frame.public_view->stamp().origin;
            if(origin!=BattleEvidenceOrigin::live && origin!=BattleEvidenceOrigin::replay){++s.lost;++dropped;return false;}
        }
        s.terminal_seen|=frame.terminal&&step.finished;
        const auto put=published.load(std::memory_order_relaxed),taken=consumed.load(std::memory_order_acquire);
        if(stopping.load() || failed.load() || put-taken>=ring.size()){++s.lost;++dropped;return false;}
        auto& record=ring[put%ring.size()];
        try{capture(record,options,frame,step);}catch(...){++s.lost;++dropped;return false;}
        record.session=active;record.ordinal=s.seen;record.tick=frame.tick;record.round=frame.round;
        const bool complete=!record.reduced && !record.omitted && !record.cut_strings;
        ++s.accepted;s.reduced+=record.reduced;s.omitted+=record.omitted;s.cut+=record.cut_strings;
        ++enqueued;reduced.fetch_add(record.reduced);clipped.fetch_add(record.omitted);strings.fetch_add(record.cut_strings);
        published.store(put+1,std::memory_order_release);if(put==taken)wake.notify_one();return complete;
    }
    void write_loop() noexcept {
        try{
            Reservation reservation(file);
            if(std::filesystem::exists(file))throw std::runtime_error("existing decision journal");
            std::ofstream out;out.exceptions(std::ios::badbit|std::ios::failbit);
            out.open(file,std::ios::binary|std::ios::out);
            out.imbue(std::locale::classic());
            out<<"{\"event\":\"journal_begin\",\"schema\":\"fightlab-battle-decisions-v1\",\"queue_frames\":"<<options.queue_frames
               <<",\"frame_bytes\":"<<options.frame_bytes<<",\"max_list_items\":"<<options.max_items<<",\"max_string_bytes\":"<<options.string_bytes<<"}\n";
            for(;;){
                auto read=consumed.load(std::memory_order_relaxed);
                const auto until=published.load(std::memory_order_acquire);
                while(read!=until){
                    const auto& row=ring[read%ring.size()];auto& s=sessions[row.session];header(out,s);gap(out,s,row.ordinal);
                    out<<"{\"event\":\"update\",\"session\":"<<s.serial<<",\"ordinal\":"<<row.ordinal<<",\"round\":"<<row.round<<",\"tick\":"<<row.tick
                       <<",\"reduced\":"<<(row.reduced?"true":"false")<<",\"omitted_items\":"<<row.omitted<<",\"clipped_strings\":"<<row.cut_strings
                       <<",\"data\":";render(out,row);out<<"}\n";s.last_ordinal=row.ordinal;++s.written;++written;
                    consumed.store(++read,std::memory_order_release);
                }
                bool any=false;
                for(std::size_t i=0;i<options.pending_matches;++i){
                    auto& s=sessions[i];const auto state=s.state.load(std::memory_order_acquire);
                    if(state==State::free)continue;
                    any=true;header(out,s);
                    if(state==State::ended && s.written==s.accepted){
                        gap(out,s,s.seen+1);
                        const bool complete=s.requested_complete&&s.terminal_seen;
                        const bool coverage=!s.lost&&!s.reduced&&!s.omitted&&!s.cut;
                        out<<"{\"event\":\"match_end\",\"session\":"<<s.serial<<",\"match_id\":";quote(out,s.match);
                        out<<",\"original_complete\":"<<(complete?"true":"false")<<",\"terminal_seen\":"<<(s.terminal_seen?"true":"false")
                           <<",\"owner_marked_complete\":"<<(s.requested_complete?"true":"false")<<",\"coverage_complete\":"<<(coverage?"true":"false")
                           <<",\"observations\":"<<s.seen<<",\"written\":"<<s.written<<",\"dropped\":"<<s.lost<<",\"reduced\":"<<s.reduced
                           <<",\"omitted_items\":"<<s.omitted<<",\"clipped_strings\":"<<s.cut<<",\"last_round\":"<<s.last_round
                           <<",\"last_update\":"<<s.last_tick<<"}\n";out.flush();++finished;
                        s.state.store(State::free,std::memory_order_release);
                    }
                }
                if(stopping.load(std::memory_order_acquire) && !any && read==published.load(std::memory_order_acquire))break;
                if(read!=published.load(std::memory_order_acquire))continue;
                std::unique_lock<std::mutex> lock(wait_mutex);
                wake.wait_for(lock,std::chrono::milliseconds(10),[&]{return stopping.load() || consumed.load()!=published.load();});
            }
            out<<"{\"event\":\"journal_end\",\"matches\":"<<matches.load()<<",\"rejected_matches\":"<<rejected.load()
               <<",\"written\":"<<written.load()<<",\"dropped\":"<<dropped.load()<<"}\n";out.flush();out.close();
        }catch(const std::exception& e){
            const auto size=std::min(failure.size()-1,std::strlen(e.what()));std::memcpy(failure.data(),e.what(),size);
            failed.store(true,std::memory_order_release);
        }catch(...){
            constexpr char message[]="unknown decision-journal write failure";std::memcpy(failure.data(),message,sizeof(message));
            failed.store(true,std::memory_order_release);
        }
    }
    void close() noexcept {
        if(closed.load())return;
        end(false);stopping.store(true,std::memory_order_release);wake.notify_one();
        if(worker.joinable())worker.join();closed.store(true,std::memory_order_release);
    }
};

BattleDecisionJournal::BattleDecisionJournal(std::filesystem::path file,BattleDecisionJournalOptions options)
    :impl_(std::make_unique<Impl>(std::move(file),options)){}
BattleDecisionJournal::~BattleDecisionJournal(){close();}
bool BattleDecisionJournal::begin_match(const std::string& id,const std::string& other) noexcept {return impl_->begin(id,other);}
bool BattleDecisionJournal::record(const BattleFrame& f,const BattleStep& s) noexcept {return impl_->push(f,s);}
void BattleDecisionJournal::end_match(bool complete) noexcept {impl_->end(complete);}
void BattleDecisionJournal::close() noexcept {impl_->close();}
std::string BattleDecisionJournal::failure_message() const {
    return impl_->failed.load(std::memory_order_acquire)?std::string(impl_->failure.data()):std::string{};
}
BattleDecisionJournalStats BattleDecisionJournal::stats() const noexcept {
    const auto& q=*impl_;return {q.matches.load(),q.rejected.load(),q.observed.load(),q.enqueued.load(),q.written.load(),q.dropped.load(),
        q.reduced.load(),q.clipped.load(),q.strings.load(),q.finished.load(),q.failed.load(),q.closed.load()};
}
} // namespace fightlab::strategy
