#pragma once
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>

namespace fightlab::local {
class EvaluationSlots;
struct LunaticWarmup;
enum class StockEvaluation { timed, qualification, complete };
std::shared_ptr<LunaticWarmup> prewarm_lunatic(const nlohmann::json &recipe,
    const std::filesystem::path &directory, unsigned series, EvaluationSlots *slots = nullptr,
    const std::filesystem::path &stop_file = {});
// An empty rival requests seven matches against stock Lunatic COM.
nlohmann::json evaluate_opponent(const nlohmann::json &recipe, const std::filesystem::path &directory,
    const std::filesystem::path &actor, const std::filesystem::path &rival, unsigned series,
    EvaluationSlots *slots = nullptr, const std::filesystem::path &stop_file = {},
    LunaticWarmup *warmup = nullptr, StockEvaluation stock_evaluation = StockEvaluation::timed);
}
