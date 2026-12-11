#pragma once

#include "battle_state.hpp"
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fightlab::strategy {
struct BattleQuery;

// Observable patterns of an exchange. The labels make no assertion about a player's private intention.
enum class OpponentTactic { closing, spacing, expenditure, holding, variation };
struct OpponentTacticProbability {OpponentTactic tactic{};double probability{};};
struct IntentTacticResponse {
    OpponentTactic tactic{};
    std::vector<MoveProbability> replies;
    double unknown_mass=1.;
};

struct IntentCommandForecast {
    MoveId command{};
    std::vector<MoveProbability> replies;  // Factual mass, in legal order. Its sum plus unknown_mass is one.
    std::vector<IntentTacticResponse> by_tactic; // The same legal response space conditional on each hypothesis.
    double unknown_mass=1., information_gain{}; // Supported expected information about tactic, in nats.
    std::size_t role_matches{},named_matches{},local_observations{};
    unsigned context_level{};             // Role, spacing, foe action, recent reply, own matchup/action, then temporal context.
};
struct OpponentIntentForecast {
    std::vector<OpponentTacticProbability> intents;
    std::vector<IntentCommandForecast> commands;
    double change_probability{},last_change_probability{},prequential_log_loss{},unknown_intent_mass=1.;
    double named_retention=1.;            // Fraction of the supported identity contribution surviving current-match change evidence.
    std::size_t scored_windows{},role_matches{},named_matches{};
    std::size_t issued_forecast_windows{};
    double issued_forecast_log_loss{};     // Original probability recorded before the same real window, separately scored.
};
struct OpponentIntentConfig {
    unsigned window_updates=4;
    std::size_t min_context_matches=2;
    double prior_matches=4., change_hazard=.05, local_retention=.85;
    double distance_scale=.05, resource_scale=.1;
};

class OpponentIntentModel {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    explicit OpponentIntentModel(OpponentIntentConfig config={});
    ~OpponentIntentModel();
    bool observe_match(const BattleMatch& source,bool complete);
    bool observe_match(const std::string& match_id,const std::string& opponent_id,bool complete,
                       const std::vector<BattleExperience>& rows);
    class Snapshot {
        struct Data;
        std::shared_ptr<const Data> data_;
        explicit Snapshot(std::shared_ptr<const Data>);
        friend class OpponentIntentModel;
    public:
        std::size_t match_count() const noexcept;
        OpponentIntentForecast predict(const BattleQuery&,const std::function<void()>& checkpoint={}) const;
    };
    std::shared_ptr<const Snapshot> freeze() const;
};

// Add unknown_mass * fallback[legal move]. A partially supported fallback keeps its
// own unresolved mass. An empty fallback leaves the witnessed subdistribution unchanged.
std::vector<MoveProbability> intent_response(const IntentCommandForecast&,const std::vector<MoveProbability>& fallback,
                                            const std::function<void()>& checkpoint={});
} // namespace fightlab::strategy
