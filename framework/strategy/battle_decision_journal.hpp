#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace fightlab::strategy {
struct BattleFrame;
struct BattleStep;

// A sink belongs to one game lane. Calls are ordered on that lane and must
// never throw into gameplay. A rejected frame is a capture gap, not a game failure.
class BattleDecisionSink {
public:
    virtual ~BattleDecisionSink()=default;
    virtual bool begin_match(const std::string& match_id,const std::string& opponent_id) noexcept=0;
    virtual bool record(const BattleFrame&,const BattleStep&) noexcept=0;
    virtual void end_match(bool original_complete) noexcept=0;
};
struct BattleDecisionJournalOptions {
    std::size_t queue_frames=128,frame_bytes=64u*1024u;
    std::size_t max_items=32,string_bytes=512,pending_matches=16;
};
struct BattleDecisionJournalStats {
    std::uint64_t matches{},rejected_matches{},observed{},enqueued{},written{},dropped{},reduced_frames{},
                  clipped_items{},clipped_strings{},finished_matches{};
    bool write_failed{},closed{};
};
class BattleDecisionJournal final:public BattleDecisionSink {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    // A new JSONL per run or lane. Existing evidence is never overwritten.
    explicit BattleDecisionJournal(std::filesystem::path new_jsonl_file,BattleDecisionJournalOptions options={});
    ~BattleDecisionJournal();
    bool begin_match(const std::string& match_id,const std::string& opponent_id) noexcept override;
    bool record(const BattleFrame&,const BattleStep&) noexcept override;
    void end_match(bool original_complete) noexcept override;
    BattleDecisionJournalStats stats() const noexcept;
    // Empty until the background writer has failed. Query outside the update path.
    std::string failure_message() const;
    // Waits for durable stream closure; call only after gameplay or from its owner thread.
    void close() noexcept;
};
} // namespace fightlab::strategy
