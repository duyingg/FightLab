#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <thread>

namespace fightlab::strategy {

// Runs one cooperative job on a dedicated thread. Grant time only after committing the
// current game action. A new snapshot replaces the old ticket without waiting for its callback.
class IdleWorker {
    struct StateData;
    struct Record;
public:
    using Clock = std::chrono::steady_clock;
    using Ticket = std::uint64_t;
    enum class State { waiting, running, completed, cancelled, failed };
    struct Status {
        State state = State::waiting;
        std::uint64_t grants = 0;
        std::uint64_t checkpoints = 0; // Successful explicit checkpoints inside the job.
        std::uint64_t overruns = 0;    // Working intervals that crossed their effective cutoff.
        Clock::duration max_overrun{};
        std::exception_ptr error;
    };
    class Work {
    public:
        Work(const Work&) = delete;
        Work& operator=(const Work&) = delete;
        // Park until one live grant has at least minimum time left after reserve. A negative minimum is invalid.
        // Cancellation returns false. A successful check admits the step at the time it is made.
        bool checkpoint(Clock::duration minimum = {});
        bool cancelled() const;
        // Effective absolute deadline after reserving the requested headroom; min() means no live grant.
        Clock::time_point deadline() const;
        Ticket ticket() const;
    private:
        friend struct StateData;
        Work(StateData& scheduler, Record& record) : scheduler_(scheduler), record_(record) {}
        StateData& scheduler_;
        Record& record_;
    };
    using Job = std::function<void(Work&)>;
    IdleWorker();
    // External destruction cancels and joins. An adapter call that blocks must return cooperatively;
    // a wall-clock deadline cannot preempt that call. Keep Work on the callback's thread and stack.
    ~IdleWorker();
    IdleWorker(const IdleWorker&) = delete;
    IdleWorker& operator=(const IdleWorker&) = delete;

    Ticket start(Job job);
    // A valid grant replaces the current cutoff. Expired grants, negative reserves, and stale tickets are ignored.
    void grant(Ticket ticket, Clock::time_point until, Clock::duration reserve = {});
    void withdraw(Ticket ticket);
    void cancel(Ticket ticket);
    // Release this ownership on the reclamation thread, even while simulation is parked or blocked.
    void retire(std::shared_ptr<const void> owner);
    // The last 64 tickets and any older callback still in flight are queryable. Unknown tickets return nullopt.
    std::optional<Status> status(Ticket ticket) const;
private:
    std::shared_ptr<StateData> state_;
    std::thread thread_;
    std::thread reclaimer_;
};

} // namespace fightlab::strategy
