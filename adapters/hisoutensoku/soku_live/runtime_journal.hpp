#pragma once
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace fightlab_ipc {
// Append-only, pagefile-backed diagnostics. Only complete lines are published.
class RuntimeJournal {
    struct Shared {
        LONG committed;
        char text[8192];
        LONG fault_ready;
        DWORD fault_instruction, fault_address, fault_operation;
    };
    Shared *shared_{};
    HANDLE mapping_{};
    SRWLOCK writer_ = SRWLOCK_INIT;

  public:
    RuntimeJournal() = default;
    RuntimeJournal(const RuntimeJournal &) = delete;
    RuntimeJournal &operator=(const RuntimeJournal &) = delete;
    ~RuntimeJournal() {
        if (shared_) UnmapViewOfFile(shared_);
        if (mapping_) CloseHandle(mapping_);
    }

    bool open(const std::string &token, bool owner) {
        const auto name = "Local\\FightLabJournal-" + token;
        if (shared_) return false;
        const auto access = owner ? FILE_MAP_READ : FILE_MAP_WRITE;
        const auto mapping = owner ? CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                                         sizeof(Shared), name.c_str())
                                   : OpenFileMappingA(access, FALSE, name.c_str());
        if (!mapping) return false;
        if (!owner || GetLastError() != ERROR_ALREADY_EXISTS)
            shared_ = static_cast<Shared *>(MapViewOfFile(mapping, access, 0, 0, sizeof(Shared)));
        if (shared_) mapping_ = mapping;
        else CloseHandle(mapping);
        return shared_ != nullptr;
    }

    void append(const char *line) noexcept {
        if (!shared_) return;
        const auto bytes = std::strlen(line);
        AcquireSRWLockExclusive(&writer_);
        const auto used = static_cast<size_t>(shared_->committed);
        if (used < sizeof(shared_->text) && bytes < sizeof(shared_->text) - used) {
            std::memcpy(shared_->text + used, line, bytes);
            shared_->text[used + bytes] = '\n';
            WriteRelease(&shared_->committed, static_cast<LONG>(used + bytes + 1));
        }
        ReleaseSRWLockExclusive(&writer_);
    }

    void note_access_violation(const EXCEPTION_RECORD &fault) noexcept {
        if (!shared_ || InterlockedCompareExchange(&shared_->fault_ready, -1, 0) != 0) return;
        shared_->fault_instruction = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(fault.ExceptionAddress));
        shared_->fault_operation = static_cast<DWORD>(fault.ExceptionInformation[0]);
        shared_->fault_address = static_cast<DWORD>(fault.ExceptionInformation[1]);
        WriteRelease(&shared_->fault_ready, 1);
    }

    std::string text() const {
        if (!shared_) return {};
        const auto bytes = static_cast<size_t>(ReadAcquire(&shared_->committed));
        auto result = bytes <= sizeof(shared_->text) ? std::string(shared_->text, bytes) : std::string{};
        if (ReadAcquire(&shared_->fault_ready) == 1) {
            char line[128]{};
            std::snprintf(line, sizeof(line), "stock_access_violation,instruction=0x%08lx,address=0x%08lx,operation=%lu\n",
                          shared_->fault_instruction, shared_->fault_address, shared_->fault_operation);
            result += line;
        }
        return result;
    }
};
}
