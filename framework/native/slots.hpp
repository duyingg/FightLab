#pragma once
#include <windows.h>
#include <array>
#include <stdexcept>
#include <string>

namespace fightlab {
// Each worker owns a distinct kernel object. Windows abandons it on thread or
// process death, unlike a semaphore whose consumed count would leak on a crash.
class MachineSlot {
  public:
    static constexpr DWORD maximum = 32;
    MachineSlot(const MachineSlot &) = delete;
    MachineSlot &operator=(const MachineSlot &) = delete;
    MachineSlot() {
        const auto &locks = pool().locks;
        DWORD wait = WaitForMultipleObjects(maximum, locks.data(), FALSE, INFINITE);
        if (wait >= WAIT_ABANDONED_0 && wait < WAIT_ABANDONED_0 + maximum)
            wait -= WAIT_ABANDONED_0;
        if (wait >= maximum)
            throw std::runtime_error("Cannot reserve a native engine slot");
        selected = wait;
    }
    ~MachineSlot() {
        ReleaseMutex(pool().locks[selected]);
    }

  private:
    struct SlotPool {
        std::array<HANDLE, maximum> locks{};

        SlotPool() {
            try {
                for (DWORD i = 0; i < maximum; ++i) {
                    const auto name = L"Global\\FightLab.Soku.Native.EngineSlot.v1." + std::to_wstring(i);
                    locks[i] = CreateMutexW(nullptr, FALSE, name.c_str());
                    if (!locks[i])
                        throw std::runtime_error("Cannot open the machine-wide engine slot pool");
                }
            } catch (...) {
                close();
                throw;
            }
        }

        ~SlotPool() { close(); }

        void close() const {
            for (auto handle : locks)
                if (handle) CloseHandle(handle);
        }
    };

    static const SlotPool &pool() {
        // Separate worker threads own their mutexes even though the host shares the handles.
        static const SlotPool slots;
        return slots;
    }

    DWORD selected = maximum;
};
} // namespace fightlab
