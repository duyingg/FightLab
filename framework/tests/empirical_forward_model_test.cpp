#include "strategy/empirical_forward_model.hpp"
#include "strategy/lookahead.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace fightlab::strategy;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Function>
void requires_invalid_input(Function call) {
    try {
        call();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("invalid complete-match evidence was accepted");
}

void check_outcome(const EmpiricalPrediction& prediction, std::uint64_t state, bool terminal,
                   double probability, double value) {
    for (const auto& outcome : prediction.outcomes) {
        if (outcome.next != state || outcome.terminal != terminal) continue;
        require(std::abs(outcome.probability - probability) < 1e-12, "wrong conditional frequency");
        require(std::abs(outcome.value - value) < 1e-12, "wrong conditional resulting value");
        return;
    }
    throw std::runtime_error("observed outcome not returned");
}

void independent_matches_and_evidence_threshold() {
    const EmpiricalTransition common{77, 4, 6, 9, 1.0, false};
    std::vector<EmpiricalTransition> long_match(8, common);
    long_match.insert(long_match.end(), 2, {77, 4, 6, 12, -1.0, true});
    long_match.push_back({123, 1, 2, 300, 0.2, false});
    const std::vector<EmpiricalTransition> short_match{
        {77, 4, 6, 9, -1.0, false}, {77, 4, 6, 9, 0.25, true}};

    EmpiricalForwardModel model;
    require(model.observe_match("long", true, long_match), "first match not accepted");
    const auto sparse = model.predict(77, 4, 6, 2);
    require(sparse.matches == 1 && sparse.samples == 10 && sparse.outcomes.empty(),
            "ten repeats in one match must not meet two-match support");
    require(model.observe_match("short", true, short_match), "second match not accepted");
    require(!model.observe_match("long", true, long_match), "duplicate match counted twice");
    const auto result = model.predict(77, 4, 6, 2);
    require(result.matches == 2 && result.samples == 12 && result.outcomes.size() == 3,
            "wrong joint support or unobserved outcomes");
    check_outcome(result, 9, false, 0.65, 3.0 / 13.0);
    check_outcome(result, 9, true, 0.25, 0.25);
    check_outcome(result, 12, true, 0.1, -1.0);
    const auto unknown = model.predict(77, 6, 4);
    require(unknown.matches == 0 && unknown.samples == 0 && unknown.outcomes.empty(),
            "unseen joint action acquired evidence");
    require(model.predict(123, 1, 2).samples == 1 && model.predict(9, 1, 2).outcomes.empty(),
            "disjoint observations created an unobserved transition");

    EmpiricalForwardModel restored;
    restored.observe_match("short", true, short_match);
    restored.observe_match("long", true, long_match);
    const auto recovered = restored.predict(77, 4, 6, 2);
    require(recovered.matches == result.matches && recovered.samples == result.samples,
            "replaying complete matches lost support");
    for (const auto& outcome : result.outcomes) {
        check_outcome(recovered, outcome.next, outcome.terminal, outcome.probability, outcome.value);
    }
}

void invalid_batches_and_conflicts_do_not_partially_commit() {
    const EmpiricalTransition first{12, 1, 7, 55, -0.25, false};
    const EmpiricalTransition second{31, 3, 2, 6, 0.75, false};
    const std::vector<EmpiricalTransition> valid{first, second};
    EmpiricalForwardModel model;
    requires_invalid_input([&] { model.observe_match("", true, valid); });
    requires_invalid_input([&] { model.observe_match("sample", false, valid); });
    requires_invalid_input([&] { model.observe_match("sample", true, {}); });
    requires_invalid_input([&] { model.predict(12, 1, 7, 0); });
    for (double value : {std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(), -1.01, 1.01}) {
        auto invalid = valid;
        invalid.back().value = value;
        requires_invalid_input([&] { model.observe_match("sample", true, invalid); });
        require(model.match_count() == 0 && model.predict(12, 1, 7).samples == 0,
                "invalid suffix retained evidence or consumed the ID");
    }
    require(model.observe_match("sample", true, valid), "corrected match could not be retried");
    requires_invalid_input([&] { model.observe_match("sample", true, {second, first}); });
    auto changed = valid;
    changed.front().terminal = true;
    requires_invalid_input([&] { model.observe_match("sample", true, changed); });
    changed.back().value = 2.0;
    requires_invalid_input([&] { model.observe_match("other", true, changed); });
    const auto existing = model.predict(12, 1, 7);
    require(model.match_count() == 1 && existing.samples == 1 && existing.outcomes.size() == 1,
            "conflicting or invalid input corrupted existing evidence");
    check_outcome(existing, 55, false, 1.0, -0.25);
}

void parallel_replay_publishes_whole_matches_once() {
    EmpiricalForwardModel model;
    const std::vector<EmpiricalTransition> rows{{3, 1, 2, 5, 0.4, false},
                                                {3, 1, 2, 6, -0.4, true}};
    std::atomic<unsigned> accepted{0};
    std::atomic<bool> partial{false};
    std::vector<std::thread> writers;
    for (unsigned lane = 0; lane < 4; ++lane) {
        writers.emplace_back([&] {
            for (unsigned match = 0; match < 40; ++match) {
                if (model.observe_match(std::to_string(match), true, rows)) ++accepted;
                const auto evidence = model.predict(3, 1, 2);
                if (evidence.samples != 2 * evidence.matches || evidence.outcomes.size() != 2)
                    partial = true;
            }
        });
    }
    for (auto& writer : writers) writer.join();
    require(!partial && accepted == 40 && model.match_count() == 40, "non-atomic concurrent replay");
    const auto evidence = model.predict(3, 1, 2, 40);
    check_outcome(evidence, 5, false, 0.5, 0.4);
    check_outcome(evidence, 6, true, 0.5, -0.4);
}

void immutable_query_snapshot() {
    std::shared_ptr<const EmpiricalForwardModel::Snapshot> retained;
    {
        EmpiricalForwardModel model;
        const auto empty=model.freeze();
        require(empty==model.freeze() && empty->match_count()==0 && empty->predict(1,2,3).outcomes.empty(),
                "empty empirical version should be reused");
        const std::vector<EmpiricalTransition> first{{1,2,3,8,0.5,true}};
        model.observe_match("one",true,first);
        std::future<bool> writer;
        retained=model.freeze();
        require(retained!=empty && retained==model.freeze() && retained->match_count()==1,
                "new empirical evidence should publish one version");
        check_outcome(retained->predict(1,2,3),8,true,1.,0.5);
        require(retained->predict(1,2,3,2).outcomes.empty(), "frozen model must preserve independent support thresholds");
        requires_invalid_input([&]{retained->predict(1,2,3,0);});
        require(!model.observe_match("one",true,first), "duplicate empirical match should be ignored");
        requires_invalid_input([&]{model.observe_match("one",true,{{1,2,3,9,-0.5,false}});});
        requires_invalid_input([&]{model.observe_match("incomplete",false,first);});
        require(model.freeze()==retained, "rejected empirical evidence should preserve its cached version");
        writer=std::async(std::launch::async,[&]{return model.observe_match("two",true,{{1,2,3,9,-0.5,false}});});
        const auto status=writer.wait_for(std::chrono::seconds(3));
        if (status!=std::future_status::ready) retained.reset();
        require(status==std::future_status::ready && writer.get(), "retaining a frozen forward model must not block commits");
        auto concurrent=std::async(std::launch::async,[&]{return model.freeze();});
        auto updated=model.freeze();
        require(updated==concurrent.get() && updated!=retained && updated->match_count()==2,
                "concurrent callers should reuse the new empirical version");
        const auto new_evidence=updated->predict(1,2,3,2);
        check_outcome(new_evidence,8,true,0.5,0.5);
        check_outcome(new_evidence,9,false,0.5,-0.5);
        require(new_evidence.samples==model.predict(1,2,3,2).samples &&
                retained->predict(1,2,3,2).outcomes.empty(), "independent match counts must remain versioned");
    }
    auto worker=std::async(std::launch::async,[retained]{
        check_outcome(retained->predict(1,2,3),8,true,1.,0.5);
        return retained->match_count();
    });
    require(worker.get()==1, "frozen forward evidence should be usable from another thread after model destruction");
}
void fitted_payoffs_respect_match_weight_and_fork_probabilities() {
    EmpiricalForwardModel model(1, 1.0);
    const EmpiricalTransition low{7, 3, 4, 10, -1.0, false, {-1.0}};
    const EmpiricalTransition high{7, 3, 4, 11, 1.0, false, {1.0}};
    const EmpiricalTransition terminal{8, 1, 2, 99, -0.8, true};
    std::vector<EmpiricalTransition> long_match(100, low);
    long_match.push_back(terminal);
    model.observe_match("long", true, long_match);
    const auto first = model.freeze();
    auto features = [](std::uint64_t next) { return std::vector<double>{next == 10 ? -1.0 : 1.0}; };
    require(first->predict_payoff(7, 3, 4, features, 2).outcomes.empty(), "fitting bypassed match threshold");
    model.observe_match("short", true, {high, terminal});
    const auto fitted = model.freeze();
    const auto result = fitted->predict_payoff(7, 3, 4, features, 2);
    require(result.samples == 101 && result.matches == 2, "changed factual support");
    check_outcome(result, 10, false, 0.5, -2.0 / 3.0);
    check_outcome(result, 11, false, 0.5, 2.0 / 3.0);
    check_outcome(fitted->predict(7, 3, 4, 2), 10, false, 0.5, -1.0);
    check_outcome(first->predict_payoff(7, 3, 4, features), 10, false, 1.0, -1.0);
    auto unexpected = [](std::uint64_t) -> std::vector<double> { throw std::logic_error("unnecessary feature evaluation"); };
    require(fitted->predict_payoff(7, 99, 4, unexpected).outcomes.empty(), "invented an unsupported joint action");
    check_outcome(fitted->predict_payoff(8, 1, 2, unexpected, 2), 99, true, 1.0, -0.8);
    require(!model.observe_match("long", true, long_match) && model.freeze() == fitted, "double-counted one match");
    long_match.front().payoff_features[0] = 0.25;
    requires_invalid_input([&] { model.observe_match("long", true, long_match); });
    const auto invalid_features = [](std::uint64_t) { return std::vector<double>{0.0, 0.0}; };
    requires_invalid_input([&] { fitted->predict_payoff(7, 3, 4, invalid_features); });
    auto invalid = high;
    invalid.payoff_features = {std::numeric_limits<double>::quiet_NaN()};
    requires_invalid_input([&] { model.observe_match("retry", true, {high, invalid}); });
    invalid.payoff_features.clear();
    requires_invalid_input([&] { model.observe_match("retry", true, {invalid}); });
    require(fitted == model.freeze() && model.match_count() == 2, "failed match changed fitted evidence");
    require(model.observe_match("retry", true, {low}), "repaired feature batch was not accepted");
    requires_invalid_input([] { EmpiricalForwardModel invalid_model(1, 0.0); });
    requires_invalid_input([] { EmpiricalForwardModel invalid_model(1, std::numeric_limits<double>::infinity()); });
}

void conditional_values_change_the_planned_counter() {
    EmpiricalForwardModel model(1, 1.0);
    // At this coarse position both commands have the same average. The visible
    // situation and candidate command jointly determine the sign of the exchange.
    std::vector<EmpiricalTransition> rows;
    for (MoveId own : {1u, 2u})
        for (double feature : {-1.0, 1.0}) rows.push_back({7, own, 8, 3, feature, false, {feature}});
    model.observe_match("one", true, rows);
    model.observe_match("two", true, rows);
    const auto frozen = model.freeze();
    const auto run = [&](double visible) {
        return plan_counters(7u, [](auto) { return std::vector<MoveId>{1,2}; },
            [](auto) { return std::vector<MoveId>{8}; },
            [](auto, const auto&) { return std::vector<MoveProbability>{{8,1.0}}; },
            [&](auto state, MoveId own, MoveId other) {
                return frozen->predict_payoff(state, own, other, [&](std::uint64_t) {
                    return std::vector<double>{own == 1 ? -visible : visible};
                }, 2).outcomes;
            }, SearchLimits{1, 16, 0, 0.0});
    };
    require(run(1.0).choice == 2 && run(-1.0).choice == 1, "planner ignored situation-dependent payoff");
}

void collinear_features_keep_a_finite_fit() {
    EmpiricalForwardModel constant(1, 1e-30);
    constant.observe_match("first", true, {{1,2,3,4,0.5,false,{1.0}}});
    check_outcome(constant.freeze()->predict_payoff(1,2,3,[](auto){ return std::vector<double>{-1.0}; }),
                  4, false, 1.0, 0.5);
    EmpiricalForwardModel duplicate(2, 1e-30);
    duplicate.observe_match("first", true, {{1,2,3,4,-1.0,false,{-1.0,-1.0}},
                                             {1,2,3,4,1.0,false,{1.0,1.0}}});
    const auto frozen = duplicate.freeze();
    // Ridge assigns identical coefficients to identical columns. An observation
    // off their training diagonal reveals an arbitrary asymmetric solution.
    check_outcome(frozen->predict_payoff(1,2,3,[](auto){ return std::vector<double>{1.0,0.0}; }),
                  4, false, 1.0, 0.5);
    check_outcome(frozen->predict_payoff(1,2,3,[](auto){ return std::vector<double>{0.0,1.0}; }),
                  4, false, 1.0, 0.5);

    EmpiricalForwardModel noisy(2, 1e-40);
    long double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int game = 0; game < 3; ++game) {
        std::vector<EmpiricalTransition> rows;
        for (int i = 0; i < 15; ++i) {
            const double x = std::sin(3*i + .1*game + 17), y = std::cos(5*i + .3*game);
            rows.push_back({1,2,3,4,y,false,{x,x}});
            sx += x; sy += y; sxx += x*x; sxy += x*y;
        }
        noisy.observe_match(std::to_string(game), true, rows);
    }
    // Reducing the duplicate columns to one halves the penalty on their
    // combined slope. Each row contributes 1/15 of a match.
    const auto slope = (sxy - sx*sy/45) / (sxx - sx*sx/45 + 15e-40L/2);
    const auto intercept = (sy - slope*sx)/45;
    for (auto x : {std::vector<double>{0.9,0.9}, std::vector<double>{-0.7,0.3}})
        check_outcome(noisy.freeze()->predict_payoff(1,2,3,[&](auto){return x;}), 4, false, 1.0,
                      static_cast<double>(intercept + slope*(x[0]+x[1])/2));

    // The strongest independent feature follows a duplicate. Pivoting needs
    // to preserve that column and restore the caller's feature order.
    EmpiricalForwardModel pivoted(3, 1e-40);
    std::vector<EmpiricalTransition> mixed;
    for (double a : {-1.0,1.0}) for (double b : {-1.0,1.0})
        for (double noise : {-0.1,0.1})
            mixed.push_back({1,2,3,4,0.1+0.2*a+0.3*b+noise,false,{0.25*a,0.25*a,b}});
    pivoted.observe_match("one", true, mixed);
    check_outcome(pivoted.freeze()->predict_payoff(1,2,3,[](auto){return std::vector<double>{-0.1,0.2,0.5};}),
                  4, false, 1.0, 0.29);
}
} // namespace

int main() try {
    independent_matches_and_evidence_threshold();
    invalid_batches_and_conflicts_do_not_partially_commit();
    parallel_replay_publishes_whole_matches_once();
    immutable_query_snapshot();
    fitted_payoffs_respect_match_weight_and_fork_probabilities();
    conditional_values_change_the_planned_counter();
    collinear_features_keep_a_finite_fit();
    std::cout << "Empirical forward model contracts passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
