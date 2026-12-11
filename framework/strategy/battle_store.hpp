#pragma once
#include "battle_state.hpp"
#include <filesystem>

namespace fightlab::strategy {
class BattleReasoner;

// One checksummed, schema-bound immutable record per completed original game.
// A writer uses a private file and publishes without replacing an existing ID.
class BattleJournal {
    std::filesystem::path directory_;
    std::string schema_;
    std::size_t window_updates_;
public:
    BattleJournal(std::filesystem::path directory,std::string schema,std::size_t window_updates=4);
    bool commit(const BattleMatch& match) const;
    std::size_t restore(BattleReasoner& reasoner) const;
    // A legacy directory has no horizon field. Its original acquisition horizon must be supplied.
    // Import into a distinct destination; existing immutable matches are idempotent.
    std::size_t import_legacy(const std::filesystem::path& source,const std::string& source_schema,
                              std::size_t source_window_updates,std::optional<BattleEvidenceOrigin> acquisition={}) const;
    const std::filesystem::path& directory() const noexcept {return directory_;}
    const std::string& schema() const noexcept {return schema_;}
    std::size_t window_updates() const noexcept {return window_updates_;}
};
} // namespace fightlab::strategy
