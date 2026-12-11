#pragma once
#include "common.hpp"
#include "local_io.hpp"
#include <map>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <stdexcept>

namespace fightlab {
// One append-only stream per independent PPO update. Every attempt starts before
// simulation. Its terminal record carries all counters needed for crash recovery.
class RolloutJournal {
    std::ofstream output_;
    std::mutex mutex_;
    Sha256 digest_;
    uint64_t records_ = 0, journal_bytes_ = 0, games_ = 0, packed_bytes_ = 0;
    uint64_t archive_files_ = 0, archive_bytes_ = 0;
    uint64_t ledger_files_ = 0, ledger_bytes_ = 0;
public:
    static constexpr char filename[] = "receipts.jsonl";
    explicit RolloutJournal(const std::filesystem::path &dir)
        : output_(dir / filename, std::ios::binary) {
        if (!output_) throw std::runtime_error("Cannot create rollout journal");
    }
    void record(const std::string &slot, const nlohmann::json &evidence) {
        auto row = evidence.at("status") == "started"
            ? nlohmann::json{{"status", "started"}, {"seed", evidence.at("seed")}}
            : evidence;
        row["slot"] = slot;
        const auto line = row.dump() + "\n";
        std::lock_guard<std::mutex> guard(mutex_);
        if (!output_.write(line.data(), line.size()).flush())
            throw std::runtime_error("Cannot append rollout receipt");
        digest_.append(line.data(), line.size());
        ++records_;
        journal_bytes_ += line.size();
        if (row.at("status") == "complete") {
            ++games_;
            const uint64_t bytes = row.at("trajectory_bytes");
            packed_bytes_ += bytes;
            if (row.contains("trajectory")) {
                ++archive_files_;
                archive_bytes_ += bytes;
            } else if (row.contains("frame_ledger")) {
                ++ledger_files_;
                ledger_bytes_ += row.at("frame_ledger").at("bytes").get<uint64_t>();
            }
        }
    }
    nlohmann::json finish() {
        output_.close();
        if (!output_) throw std::runtime_error("Cannot close rollout journal");
        return {{"format", "fightlab-rollout-jsonl-v1"}, {"receipt_file", filename},
            {"receipt_sha256", digest_.finish()}, {"receipt_records_written", records_},
            {"receipt_files_written", 1}, {"receipt_bytes_written", journal_bytes_},
            {"complete_games", games_}, {"trajectory_source", "in_memory_game_rows"},
            {"trajectory_bytes_hashed", packed_bytes_}, {"trajectory_files_written", archive_files_},
            {"trajectory_bytes_written", archive_bytes_}, {"trajectory_files_omitted", games_ - archive_files_},
            {"trajectory_bytes_omitted", packed_bytes_ - archive_bytes_},
            {"compact_frame_ledgers", ledger_files_}, {"compact_frame_ledger_bytes", ledger_bytes_},
            {"rollout_files_written", 1 + archive_files_ + ledger_files_},
            {"rollout_bytes_written", journal_bytes_ + archive_bytes_ + ledger_bytes_}};
    }
};

struct RolloutSpend { uint64_t frames = 0, interrupted = 0, completed = 0; };
struct JournalSummary {
    std::string digest;
    RolloutSpend spend;
    bool closed;
};
using JournalCache = std::map<std::filesystem::path, JournalSummary>;
inline RolloutSpend read_rollout_spend(const std::filesystem::path &path, const std::string &expected,
                                       JournalCache *cache = nullptr) {
    const auto bytes = local::read_bytes(path);
    const auto digest = cache || !expected.empty() ? sha256(bytes) : std::string{};
    if (!expected.empty() && digest != expected) throw std::runtime_error("Committed rollout journal changed");
    if (cache) {
        auto found = cache->find(path);
        if (found != cache->end() && found->second.digest == digest) {
            if (!expected.empty() && !found->second.closed) throw std::runtime_error("Incomplete committed journal");
            return found->second.spend;
        }
    }
    RolloutSpend spend;
    std::set<std::string> running;
    size_t pos = 0;
    while (pos < bytes.size()) {
        const auto end = bytes.find('\n', pos);
        if (end == std::string::npos) break; // Unfinished append from an interrupted worker.
        auto row = nlohmann::json::parse(bytes.begin() + pos, bytes.begin() + end);
        pos = end + 1;
        const auto slot = row.at("slot").get<std::string>();
        if (row.at("status") == "started") {
            if (!running.insert(slot).second) throw std::runtime_error("Duplicate active rollout slot");
        } else {
            if (!running.erase(slot) || (row.at("status") != "quarantined" && row.at("status") != "complete"))
                throw std::runtime_error("Invalid rollout attempt transition");
            spend.frames += row.at("environment_frames").get<uint64_t>();
            if (row.at("status") == "quarantined") ++spend.interrupted;
            else ++spend.completed;
        }
    }
    const bool closed = pos == bytes.size() && running.empty();
    if (!expected.empty() && !closed) throw std::runtime_error("Incomplete committed journal");
    spend.interrupted += running.size();
    if (cache) (*cache)[path] = {digest, spend, closed};
    return spend;
}
} // namespace fightlab
