#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace fightlab_ipc {
// Private FLT7 maximum includes both seats' fusion and historical duel observations.
inline constexpr size_t fusion_capacity = 160 + 2 * 640 * sizeof(float) + 816 + 920;
// The game and trainer alternate strictly: one observation, then one command.
class FrameMailbox {
    enum : LONG { idle, parked, ready };
    static constexpr LONG adaptiveOffer = 0x324d4c46; // FLM2
    struct Control {
        LONG offer, frame, command;
    };
    static constexpr size_t legacy_capacity = 1080;
    static_assert(sizeof(Control) == 12 && fusion_capacity == 7016);
    HANDLE mapping{}, frame_ready{}, command_ready{};
    uint32_t *message{};
    size_t payloadCapacity{};
    Control *control{};
    bool adaptive{};
    unsigned spinBudget = 128, receiveCount = 0;

    void close() {
        if (message) UnmapViewOfFile(message);
        if (command_ready) CloseHandle(command_ready);
        if (frame_ready) CloseHandle(frame_ready);
        if (mapping) CloseHandle(mapping);
        message = nullptr;
        mapping = frame_ready = command_ready = nullptr;
        control = nullptr;
        adaptive = false;
    }
    DWORD awaitReady(LONG *state, HANDLE event, HANDLE peer, DWORD timeout) {
        if (ReadAcquire(state) == ready) return WAIT_OBJECT_0;
        const auto start = timeout == INFINITE ? 0 : GetTickCount64();
        constexpr unsigned minSpins = 16, maxSpins = 1024;
        // Occasionally probe a longer handoff after descheduling or a slow battle update.
        const auto limit = (++receiveCount % 64 == 0) ? maxSpins : spinBudget;
        for (unsigned i = 0; timeout && i < limit; ++i) {
            YieldProcessor();
            if (ReadAcquire(state) == ready) {
                const auto target = minSpins + 2 * i;
                spinBudget = target < maxSpins ? target : maxSpins;
                return WAIT_OBJECT_0;
            }
        }
        spinBudget = spinBudget / 2 > minSpins ? spinBudget / 2 : minSpins;
        // Publishing and announcing a wait compete on the same word. If the
        // sender wins it need not signal; if we win it must set the event.
        if (InterlockedCompareExchange(state, parked, idle) == ready) return WAIT_OBJECT_0;
        HANDLE signals[]{event, peer};
        for (;;) {
            DWORD remaining = timeout;
            if (timeout != INFINITE) {
                const auto elapsed = GetTickCount64() - start;
                remaining = elapsed < timeout ? static_cast<DWORD>(timeout - elapsed) : 0;
            }
            const DWORD status = peer ? WaitForMultipleObjects(2, signals, FALSE, remaining)
                                      : WaitForSingleObject(event, remaining);
            if (ReadAcquire(state) == ready) return WAIT_OBJECT_0;
            // An event from an earlier publication can arrive after its payload
            // was consumed. Only the shared state authorizes a payload read.
            if (status == WAIT_OBJECT_0 && remaining != 0) continue;
            if (InterlockedCompareExchange(state, idle, parked) == ready) return WAIT_OBJECT_0;
            return status == WAIT_OBJECT_0 ? WAIT_TIMEOUT : status;
        }
    }

  public:
    FrameMailbox() = default;
    FrameMailbox(const FrameMailbox &) = delete;
    FrameMailbox &operator=(const FrameMailbox &) = delete;
    ~FrameMailbox() { close(); }
    bool adaptiveAvailable() const { return control != nullptr; }
    bool usesAdaptive() const { return adaptive; }
    void enableAdaptive() { adaptive = adaptiveAvailable(); }
    bool open(const std::string &token, bool owner, bool extended = false, bool dense = false, bool fusion = false) {
        const auto wireCapacity = fusion ? fusion_capacity : legacy_capacity;
        const auto mapBytes = sizeof(uint32_t) + wireCapacity + sizeof(Control);
        const std::string name = (fusion ? "Local\\FightLabFrame7-" : "Local\\FightLabFrame-") + token;
        payloadCapacity = fusion || owner || dense ? wireCapacity : extended ? 288 : 160;
        auto event = [&](const std::string &id) -> HANDLE {
            if (!owner) return OpenEventA(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, id.c_str());
            HANDLE h = CreateEventA(nullptr, FALSE, FALSE, id.c_str());
            if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
                CloseHandle(h);
                return nullptr;
            }
            return h;
        };
        if (owner) {
            mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(mapBytes), name.c_str());
            if (!mapping || GetLastError() == ERROR_ALREADY_EXISTS) {
                close();
                return false;
            }
        } else {
            mapping = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
            if (!mapping) return false;
        }
        frame_ready = event(name + "-frame");
        command_ready = event(name + "-command");
        if (frame_ready && command_ready) {
            const DWORD access = FILE_MAP_READ | FILE_MAP_WRITE;
            message = static_cast<uint32_t *>(MapViewOfFile(mapping, access, 0, 0, mapBytes));
            if (message) {
                auto offer = reinterpret_cast<Control *>(reinterpret_cast<char *>(message + 1) + wireCapacity);
                if (owner) WriteRelease(&offer->offer, adaptiveOffer);
                if (ReadAcquire(&offer->offer) == adaptiveOffer) control = offer;
            } else if (!owner && !fusion) {
                // Older hosts map just the original size/data prefix.
                message = static_cast<uint32_t *>(MapViewOfFile(mapping, access, 0, 0,
                                                               sizeof(uint32_t) + payloadCapacity));
            }
        }
        if (message) return true;
        close();
        return false;
    }
    bool send(const void *data, size_t bytes, bool frame) {
        if (bytes > payloadCapacity) return false;
        if (bytes) std::memcpy(message + 1, data, bytes);
        *message = static_cast<uint32_t>(bytes);
        if (adaptive) {
            const auto previous = InterlockedExchange(frame ? &control->frame : &control->command, ready);
            if (previous != parked) return previous == idle;
        }
        return SetEvent(frame ? frame_ready : command_ready) != FALSE;
    }
    DWORD receive(void *data, size_t capacity, size_t &bytes, bool frame, DWORD timeout, HANDLE peer = nullptr) {
        HANDLE signals[]{frame ? frame_ready : command_ready, peer};
        LONG *state = adaptive ? (frame ? &control->frame : &control->command) : nullptr;
        DWORD result = state ? awaitReady(state, signals[0], peer, timeout)
                             : WaitForMultipleObjects(peer ? 2 : 1, signals, FALSE, timeout);
        if (result != WAIT_OBJECT_0) return result;
        bytes = *message;
        const bool fits = bytes <= capacity && bytes <= payloadCapacity;
        if (fits && bytes) std::memcpy(data, message + 1, bytes);
        if (state) WriteRelease(state, idle);
        return fits ? WAIT_OBJECT_0 : WAIT_FAILED;
    }
};
}
