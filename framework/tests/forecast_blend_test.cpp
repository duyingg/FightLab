#include "strategy/forecast_blend.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace fightlab::strategy;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void near(double actual, double expected, const char* message) {
    require(std::isfinite(actual) && std::abs(actual - expected) < 1e-12, message);
}

template<class F> void invalid(F operation) {
    try { operation(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid forecast evidence was accepted");
}

void untrained_and_masked_components() {
    ForecastBlend blend;
    near(blend.context_weight(), 0.5, "initial weight");
    const std::vector<MoveId> legal{9, 4, 9, 6};
    auto forecast = blend.predict(legal, {{9, 0.2}, {9, 0.2}, {99, 0.6}}, {{4, 0.8}, {6, 0.2}});
    require(forecast.size() == 3 && forecast[0].move == 9 && forecast[1].move == 4 &&
            forecast[2].move == 6, "legal set or caller order changed");
    near(forecast[0].probability, 0.5, "masked context not normalized before mixing");
    near(forecast[1].probability, 0.4, "wrong marginal contribution");
    near(forecast[2].probability, 0.1, "wrong residual probability");
    forecast = blend.predict(legal, {{99, 1}}, {{4, 1}});
    near(forecast[1].probability, 1., "only marginal has legal mass");
    forecast = blend.predict(legal, {{6, 1}}, {{99, 1}});
    near(forecast[2].probability, 1., "only context has legal mass");
    forecast = blend.predict(legal, {}, {{6, 0}});
    for (const auto& move : forecast) near(move.probability, 1./3., "both components lack legal mass");
    require(blend.predict({}, {{9, 1}}, {}).empty(), "empty legal set yielded a move");
    invalid([&] { blend.predict(legal, {{9, -0.1}}, {}); });
    invalid([&] { blend.predict(legal, {}, {{4, std::numeric_limits<double>::quiet_NaN()}}); });
}

void fixed_prequential_score_and_equal_match_weight() {
    ForecastBlend one, repeated;
    const BlendObservation right{1., 0.};
    require(one.observe_match("a", true, {right}), "complete match not admitted");
    repeated.observe_match("long", true, std::vector<BlendObservation>(512, right));
    double mass = 0., mean = 0.;
    for (double lambda : {0., .25, .5, .75, 1.}) {
        const double weight = std::pow(lambda == 0 ? 1e-15 : lambda, 8.);
        mass += weight;
        mean += lambda * weight;
    }
    near(one.context_weight(), mean / mass, "wrong prior, lambda grid, floor or eight-decision scale");
    near(repeated.context_weight(), one.context_weight(), "one long match dominated the posterior");
    const auto chosen = one.predict({3, 7}, {{3, 1}}, {{7, 1}});
    near(chosen[0].probability, mean / mass, "lambda must multiply the contextual component");
    near(chosen[1].probability, 1. - mean / mass, "wrong complementary marginal mass");
}

void held_out_queries_and_exact_replay() {
    const std::vector<BlendObservation> sample{{.12, .6}, {.34, .25}};
    ForecastBlend blend, restored;
    require(!blend.observe_match("round", false, sample) && blend.match_count() == 0,
            "partial match updated the forecast");
    require(blend.observe_match("round", true, sample), "complete retry not accepted");
    const auto weight = blend.context_weight();
    require(weight < .5, "lower contextual likelihood did not reduce its weight");
    for (unsigned i = 0; i < 50; ++i) blend.predict({3,7}, {{7, 1}}, {{3, 1}});
    require(!blend.observe_match("round", true, sample), "identical log replay double counted");
    invalid([&] { blend.observe_match("round", true, {{.12, .6}, {.34, .26}}); });
    invalid([&] { blend.observe_match("other", true, {{.99, .01}, {0, 1.01}}); });
    invalid([&] { blend.observe_match("other", true, {{std::numeric_limits<double>::infinity(), .01}}); });
    invalid([&] { blend.observe_match("", true, sample); });
    invalid([&] { blend.observe_match("other", true, {}); });
    near(blend.context_weight(), weight, "held-out queries or rejected log changed calibration");
    require(blend.match_count() == 1, "invalid evidence consumed an ID");
    restored.observe_match("round", true, sample);
    const std::vector<BlendObservation> better{{.95,.01}, {.85,.1}};
    blend.observe_match("other", true, better);
    restored.observe_match("other", true, better);
    require(blend.context_weight() > weight, "helpful contextual evidence failed to raise weight");
    near(blend.context_weight(), restored.context_weight(), "journal replay did not restore calibration");
}

void extreme_probabilities_remain_recoverable() {
    ForecastBlend blend;
    for (int n = 0; n < 400; ++n) blend.observe_match("m" + std::to_string(n), true, {{0., 1.}});
    require(blend.context_weight() < 1e-10, "adverse evidence did not concentrate on marginal");
    for (int n = 0; n < 400; ++n) blend.observe_match("c" + std::to_string(n), true, {{1., 0.}});
    near(blend.context_weight(), .5, "underflow permanently eliminated the better mixture");
    const auto weight = blend.context_weight();
    blend.observe_match("zero", true, {{0.,0.}, {1.,1.}, {1e-300,0.}});
    near(blend.context_weight(), weight, "shared zero probability introduced information");
}
} // namespace

int main() try {
    untrained_and_masked_components();
    fixed_prequential_score_and_equal_match_weight();
    held_out_queries_and_exact_replay();
    extreme_probabilities_remain_recoverable();
    std::cout << "Forecast blend contracts passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
