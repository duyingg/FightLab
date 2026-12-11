#pragma once

#include "../native/battle_reward.hpp"
#include "../native/tactical_reward.hpp"
#include <windows.h>
#include <cstddef>
#include <string>
#include <type_traits>

namespace fightlab::battle_reward {

// The frame and command mailboxes keep the single writer and reader in lockstep.
// The sequence distinguishes an unpublished mapping from a valid zero snapshot.
inline constexpr char battle_mapping[] = "Local\\FightLabBattleRewards1-";
inline constexpr char tactical_mapping[] = "Local\\FightLabTacticalRewards3-";

template<class Payload, const char *Prefix>
class SnapshotMailbox {
    struct Layout {
        volatile LONG sequence;
        std::uint32_t reserved;
        Payload snapshot;
    };
    static_assert(std::is_trivially_copyable_v<Payload> && offsetof(Layout, snapshot) == 8);

    HANDLE mapping_{};
    Layout *data_{};

    void close() {
        if (data_) UnmapViewOfFile(data_);
        if (mapping_) CloseHandle(mapping_);
        data_ = nullptr;
        mapping_ = nullptr;
    }

public:
    SnapshotMailbox() = default;
    SnapshotMailbox(const SnapshotMailbox &) = delete;
    SnapshotMailbox &operator=(const SnapshotMailbox &) = delete;
    ~SnapshotMailbox() { close(); }

    bool open(std::string_view token, bool create) {
        close();
        std::string name = Prefix;
        name.append(token);
        constexpr DWORD access = FILE_MAP_READ | FILE_MAP_WRITE;
        if (create) {
            mapping_ = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Layout),
                                          name.c_str());
            if (mapping_ && GetLastError() == ERROR_ALREADY_EXISTS) {
                close();
                return false;
            }
        } else {
            mapping_ = OpenFileMappingA(access, FALSE, name.c_str());
        }
        if (!mapping_) return false;
        data_ = static_cast<Layout *>(MapViewOfFile(mapping_, access, 0, 0, sizeof(Layout)));
        if (!data_) close();
        return data_ != nullptr;
    }

    // Clear the previous publication after consuming its terminal frame and
    // before issuing a rematch request. The writer is idle at that boundary.
    void reset() {
        if (data_) InterlockedExchange(&data_->sequence, 0);
    }

    void publish(const Payload &snapshot) {
        if (!data_) return;
        InterlockedIncrement(&data_->sequence);
        data_->snapshot = snapshot;
        InterlockedIncrement(&data_->sequence);
    }

    bool read(Payload &snapshot) const {
        if (!data_) return false;
        const auto sequence = ReadAcquire(&data_->sequence);
        if (!sequence || (sequence & 1)) return false;
        const auto copy = data_->snapshot;
        MemoryBarrier();
        if (ReadAcquire(&data_->sequence) != sequence) return false;
        snapshot = copy;
        return true;
    }
};
using Mailbox = SnapshotMailbox<Snapshot,battle_mapping>;
using TacticalMailbox = SnapshotMailbox<tactical_reward::Snapshot,tactical_mapping>;

} // namespace fightlab::battle_reward
