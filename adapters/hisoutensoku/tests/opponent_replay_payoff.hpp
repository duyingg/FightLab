#pragma once

// Optional evaluation within opponent_replay_check.cpp. Its Match and Window types
// carry the same audited timestamps, physical commands and support keys as the earlier checks.
namespace exchange_value {

constexpr std::size_t feature_count = 24;
constexpr double penalty = 1.;

std::vector<double> features(const PayoffContext& context, s::MoveId command, s::MoveId attack) {
    const double horizontal = int(bool(command & 8)) - int(bool(command & 4));
    const double vertical = int(bool(command & 1)) - int(bool(command & 2));
    const double melee = attack >= 300 && attack <= 332;
    std::vector<double> result;
    result.reserve(feature_count);
    result.insert(result.end(), context.begin(), context.end());
    result.insert(result.end(), {horizontal, vertical, double(bool(command & (16|32|64))), double(bool(command & 128)),
        melee, double(attack >= 400 && attack <= 432), double(attack >= 500 && attack <= 593),
        double(attack >= 600 && attack <= 619), context[0] * melee, horizontal * melee, double(command == 6) * melee});
    return result;
}

struct Group {
    std::size_t n{};
    std::array<double,3> absolute{}, squared{};
    void add(double observed, const std::array<double,3>& predicted) {
        ++n;
        for (std::size_t i=0; i<predicted.size(); ++i) {
            const double error = (predicted[i]-observed)*10000.;
            absolute[i] += std::abs(error);
            squared[i] += error*error;
        }
    }
    Json json() const {return {{"n", n},{"abs_sum_hp",absolute},{"squared_sum_hp2",squared}};}
};

double expected(const s::EmpiricalPrediction& p) {
    double value=0.;
    for (const auto& o:p.outcomes) value+=o.probability*o.value;
    return value;
}

void verify_support(const s::EmpiricalPrediction& mean,const s::EmpiricalPrediction& ridge) {
    if (mean.matches!=ridge.matches || mean.samples!=ridge.samples || mean.outcomes.size()!=ridge.outcomes.size())
        throw std::runtime_error("Revaluation changed the independent support or successor count");
    for (std::size_t i=0;i<mean.outcomes.size();++i) {
        const auto &a=mean.outcomes[i], &b=ridge.outcomes[i];
        if (a.next!=b.next || a.probability!=b.probability || a.terminal!=b.terminal ||
            (a.terminal && a.value!=b.value))
            throw std::runtime_error("Revaluation changed a transition or an observed terminal utility");
    }
}

struct PlanCounts {
    unsigned eligible{}, chosen{}, switched{}, supported_choice[2]{}, same_real_alternative[2]{};
    unsigned candidates_checked{}, branches_checked{};
    double chosen_mass[2]{};
    Json changed_example=nullptr;
    Json json() const {
        return {{"eligible",eligible},{"chosen",chosen},{"switched",switched},
            {"chosen_empirical_ridge",{supported_choice[0],supported_choice[1]}},
            {"mean_selected_coverage_sum",{chosen_mass[0],chosen_mass[1]}},
            {"chosen_with_second_command_on_same_nonempty_attack",{same_real_alternative[0],same_real_alternative[1]}},
            {"candidate_coverages_compared",candidates_checked},{"branch_coverages_compared",branches_checked},
            {"first_changed_command",changed_example}};
    }
};

const s::CounterCandidate& selected(const s::CounterPlan& plan) {
    return *std::find_if(plan.candidates.begin(),plan.candidates.end(),[&](const auto& c){return c.move==*plan.choice;});
}

bool has_alternative_on_attack(const s::CounterPlan& plan) {
    const auto &choice=selected(plan);
    for (const auto& other:plan.candidates) {
        if (other.move==choice.move) continue;
        for (std::size_t i=0;i<choice.branches.size();++i) {
            const auto &b=choice.branches[i], &a=other.branches[i];
            if (b.opponent.move!=a.opponent.move) throw std::runtime_error("Planner branch ordering mismatch");
            if (b.opponent.move && a.result.coverage>=1.-1e-12 && b.result.coverage>=1.-1e-12) return true;
        }
    }
    return false;
}

void compare_plans(PlanCounts& out,const s::CounterPlan& mean,const s::CounterPlan& ridge,const Match::Window& w) {
    ++out.eligible;
    if (mean.candidates.size()!=ridge.candidates.size() || bool(mean.choice)!=bool(ridge.choice))
        throw std::runtime_error("Revaluation changed the set of supported choices");
    for (std::size_t i=0;i<mean.candidates.size();++i) {
        const auto &a=mean.candidates[i], &b=ridge.candidates[i];
        if (a.move!=b.move || a.result.coverage!=b.result.coverage || a.branches.size()!=b.branches.size())
            throw std::runtime_error("Revaluation changed candidate support");
        ++out.candidates_checked;
        for (std::size_t j=0;j<a.branches.size();++j) {
            const auto &x=a.branches[j], &y=b.branches[j];
            if (x.opponent.move!=y.opponent.move || x.opponent.probability!=y.opponent.probability ||
                x.result.coverage!=y.result.coverage) throw std::runtime_error("Revaluation changed branch support");
            ++out.branches_checked;
        }
    }
    if (!mean.choice) return;
    ++out.chosen;
    const s::CounterPlan* plans[]{&mean,&ridge};
    for (std::size_t i=0;i<2;++i) {
        ++out.supported_choice[i];
        out.chosen_mass[i]+=selected(*plans[i]).result.coverage;
        out.same_real_alternative[i]+=has_alternative_on_attack(*plans[i]);
    }
    if (mean.choice!=ridge.choice) {
        ++out.switched;
        if (out.changed_example.is_null()) {
            out.changed_example={{"round",w.round},{"tick",w.tick},{"facing",w.facing},
                {"empirical_mask",*mean.choice},{"ridge_mask",*ridge.choice},{"observed_attack",w.label.move}};
            if (w.physical) {
                out.changed_example["actual_canonical_mask"]=w.physical->self_move;
                out.changed_example["actual_net_hp"]=w.physical->value*10000.;
            }
        }
    }
}

Json evaluate(const std::vector<Match>& matches) {
    s::EmpiricalForwardModel forward(feature_count,penalty);
    std::map<std::string,s::OpponentModel> opponents;
    Json games=Json::array();
    unsigned references=0,training_rows=0;
    for (const auto& match:matches) {
        const auto id=match.metadata.at("sha256").get<std::string>(), player=match.metadata.at("player").get<std::string>();
        auto& model=opponents.try_emplace(player,s::OpponentKey{"hisoutensoku","1.10a-first-attack-16-active-v1",player}).first->second;
        if (match.windows.size()!=match.payoff_contexts.size()) throw std::runtime_error("Missing anchor-time payoff features");
        if (match.metadata.at("split")=="reference") {
            std::vector<s::ObservedMove> labels;
            std::vector<s::EmpiricalTransition> transitions;
            for (std::size_t i=0;i<match.windows.size();++i) {
                const auto& window=match.windows[i];
                labels.push_back(window.label);
                if (window.physical) {
                    auto t=*window.physical;
                    t.payoff_features=features(match.payoff_contexts[i],t.self_move,t.opponent_move);
                    transitions.push_back(std::move(t));
                }
            }
            if (!model.commit_match(id,labels,true)) throw std::runtime_error("Duplicate reference");
            if (!transitions.empty() && !forward.observe_match(id,true,transitions)) throw std::runtime_error("Duplicate payoff reference");
            ++references;training_rows+=static_cast<unsigned>(transitions.size());
            continue;
        }
        const auto values=forward.freeze();
        const auto opponent=model.freeze();
        Menu legal=match.legal;legal.insert(legal.begin(),0);
        Menu recent;
        Group all,attack,changed,attack_changed;
        PlanCounts plans;
        for (std::size_t i=0;i<match.windows.size();++i) {
            const auto& w=match.windows[i];
            if (w.label.sequence_start) recent.clear();
            if (w.aligned && w.defender_neutral) {
                const auto forecast=opponent->predict(w.label.context,recent,legal);
                const auto& ctx=match.payoff_contexts[i];
                const auto estimate=[&](bool fit,std::uint64_t state,s::MoveId own,s::MoveId enemy) {
                    if (!fit) return values->predict(state,own,enemy,min_matches);
                    // No observed or inferred successor features in this predeclared schema.
                    return values->predict_payoff(state,own,enemy,[&](std::uint64_t){return features(ctx,own,enemy);},min_matches);
                };
                if (w.physical) {
                    const auto& t=*w.physical;
                    const auto raw=estimate(false,t.state,t.self_move,t.opponent_move);
                    const auto fit=estimate(true,t.state,t.self_move,t.opponent_move);
                    verify_support(raw,fit);
                    if (!raw.outcomes.empty()) {
                        const std::array<double,3> predictions{expected(raw),expected(fit),0.};
                        all.add(t.value,predictions);
                        if (t.opponent_move) attack.add(t.value,predictions);
                        if (t.value!=0.) changed.add(t.value,predictions);
                        if (t.opponent_move && t.value!=0.) attack_changed.add(t.value,predictions);
                    }
                }
                const auto plan=[&](bool fit) {
                    return s::plan_counters(w.state,[](auto){return replay_inputs::commands();},
                        [&](auto){return legal;},[&](auto,const auto&){return forecast;},
                        [&](auto state,auto own,auto enemy){return estimate(fit,state,own,enemy).outcomes;},
                        s::SearchLimits{1,4096,0,0.});
                };
                const auto baseline_plan=plan(false);
                compare_plans(plans,baseline_plan,plan(true),w);
            }
            recent.push_back(w.label.move);
            if (recent.size()>2) recent.erase(recent.begin());
        }
        games.push_back({{"sha256",id},{"player",player},{"when",match.metadata.at("when")},
            {"prior_reference_games",references},{"prior_forward_games",values->match_count()},{"prior_payoff_rows",training_rows},
            {"all",all.json()},{"attack",attack.json()},{"changed",changed.json()},{"attack_changed",attack_changed.json()},
            {"plans",plans.json()}});
    }
    return {{"lambda",penalty},{"features",feature_count},{"horizon",early_ticks},{"min_matches",min_matches},
        {"estimators",{"empirical","ridge","zero"}},{"complete_reference_games",references},{"training_rows",training_rows},{"heldout",games}};
}
} // namespace exchange_value
