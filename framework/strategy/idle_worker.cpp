#include "idle_worker.hpp"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <limits>
#include <list>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace fightlab::strategy {

struct IdleWorker::Record {
    Ticket id = 0;
    Status report;
    Clock::time_point until = Clock::time_point::min();
    Clock::time_point working_until{};
    bool working = false;

    bool live() const { return report.state == State::waiting || report.state == State::running; }
    void revoke(Clock::time_point now) {
        until = Clock::time_point::min();
        if (working) working_until = std::min(working_until, now);
    }
    void measure(Status& target, Clock::time_point now) const {
        if (working && now > working_until) {
            ++target.overruns;
            target.max_overrun = std::max(target.max_overrun, now - working_until);
        }
    }
    void finish_step(Clock::time_point now) {
        measure(report, now);
        working = false;
    }
};

struct IdleWorker::StateData {
    struct Pending { std::shared_ptr<Record> record; Job job; };
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::condition_variable reclaim_changed;
    bool stopping = false;
    bool simulation_stopped = false;
    Ticket latest = 0;
    static constexpr std::size_t history_size = 64;
    std::array<std::shared_ptr<Record>, history_size> history{};
    std::shared_ptr<Record> current, executing;
    std::list<Pending> pending, retired;
    std::list<std::shared_ptr<const void>> retired_owners;

    static std::size_t slot(Ticket id) { return static_cast<std::size_t>((id - 1) % history_size); }
    bool matches(Ticket id) const { return current && current->id == id && current->live() && !stopping; }
    void cancel_current() {
        if (current && current->live()) {
            current->revoke(Clock::now());
            current->report.state = State::cancelled;
        }
        // Splicing transfers captures without invoking their destructors under the scheduler lock.
        retired.splice(retired.end(), pending);
    }
    bool admit(Record& record, bool explicit_checkpoint, Clock::duration minimum = {}) {
        std::unique_lock lock(mutex);
        record.finish_step(Clock::now());
        for (;;) {
            if (stopping || !record.live()) return false;
            const auto now = Clock::now();
            if (now < record.until && (minimum == Clock::duration::zero() ||
                (now <= Clock::time_point::max() - minimum && now + minimum <= record.until))) {
                record.report.state = State::running;
                record.working_until = record.until;
                record.working = true;
                if (explicit_checkpoint) ++record.report.checkpoints;
                return true;
            }
            record.report.state = State::waiting;
            changed.wait(lock);
        }
    }
    void run() {
        for (;;) {
            std::list<Pending> active;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] {
                    return stopping || (!pending.empty() && Clock::now() < current->until);
                });
                if (stopping) {
                    simulation_stopped = true;
                    lock.unlock();
                    reclaim_changed.notify_one();
                    return;
                }
                active.splice(active.end(), pending, pending.begin());
                executing = active.front().record;
            }
            auto& task = active.front();
            Work work(*this, *task.record);
            std::exception_ptr failure;
            try {
                if (admit(*task.record, false)) task.job(work);
            } catch (...) { failure = std::current_exception(); }
            {
                std::lock_guard lock(mutex);
                task.record->finish_step(Clock::now());
                if (failure) {
                    task.record->report.error = std::move(failure);
                    if (task.record->live()) task.record->report.state = State::failed;
                } else if (task.record->live()) {
                    task.record->report.state = State::completed;
                }
                executing.reset();
                retired.splice(retired.end(), active);
            }
            reclaim_changed.notify_one();
        }
    }

    void reclaim() {
        for (;;) {
            std::list<Pending> jobs;
            std::list<std::shared_ptr<const void>> owners;
            std::unique_lock lock(mutex);
            reclaim_changed.wait(lock, [&] { return simulation_stopped || !retired.empty() || !retired_owners.empty(); });
            if (simulation_stopped && retired.empty() && retired_owners.empty()) {
                if (!current) return;
                // History can own adapter exceptions with arbitrary destructors, including at shutdown.
                auto last = std::move(current);
                auto records = std::move(history);
                lock.unlock();
                continue;
            }
            jobs.splice(jobs.end(), retired);
            owners.splice(owners.end(), retired_owners);
            lock.unlock();
        }
    }
};

IdleWorker::IdleWorker() : state_(std::make_shared<StateData>()), reclaimer_([state = state_] { state->reclaim(); }) {
    try {
        thread_ = std::thread([state = state_] { state->run(); });
    } catch (...) {
        {
            std::lock_guard lock(state_->mutex);
            state_->simulation_stopped = true;
        }
        state_->reclaim_changed.notify_one();
        reclaimer_.join();
        throw;
    }
}

IdleWorker::~IdleWorker() {
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        state_->cancel_current();
    }
    state_->changed.notify_all();
    state_->reclaim_changed.notify_one();
    const auto here = std::this_thread::get_id();
    if (thread_.get_id() == here || reclaimer_.get_id() == here) {
        // A callback or a retired owner's destructor can release the last IdleWorker owner.
        // Both loops retain StateData and finish the same cancel-and-drain protocol.
        thread_.detach();
        reclaimer_.detach();
    } else {
        thread_.join();
        reclaimer_.join();
    }
}

IdleWorker::Ticket IdleWorker::start(Job job) {
    if (!job) throw std::invalid_argument("Idle worker requires a job");
    auto record = std::make_shared<Record>();
    std::list<StateData::Pending> submitted;
    submitted.push_back({record, std::move(job)});
    {
        std::lock_guard lock(state_->mutex);
        if (state_->latest == std::numeric_limits<Ticket>::max()) throw std::overflow_error("Idle ticket range exhausted");
        record->id = state_->latest + 1;
        auto& history = state_->history[StateData::slot(record->id)];
        if (history) state_->retired_owners.emplace_back(std::move(history));
        state_->latest = record->id;
        state_->cancel_current();
        state_->current = record;
        history = record;
        state_->pending.splice(state_->pending.end(), submitted);
    }
    state_->changed.notify_all();
    state_->reclaim_changed.notify_one();
    return record->id;
}

void IdleWorker::grant(Ticket ticket, Clock::time_point until, Clock::duration reserve) {
    if (reserve < Clock::duration::zero() || until < Clock::time_point::min() + reserve) return;
    const auto effective = until - reserve;
    {
        std::lock_guard lock(state_->mutex);
        const auto now = Clock::now();
        if (!state_->matches(ticket) || effective <= now) return;
        auto& record = *state_->current;
        if (record.working) {
            record.measure(record.report, now);
            record.working_until = effective;
        }
        record.until = effective;
        ++record.report.grants;
    }
    state_->changed.notify_all();
}

void IdleWorker::withdraw(Ticket ticket) {
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->matches(ticket)) return;
        state_->current->revoke(Clock::now());
    }
    state_->changed.notify_all();
}

void IdleWorker::cancel(Ticket ticket) {
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->matches(ticket)) return;
        state_->cancel_current();
    }
    state_->changed.notify_all();
    state_->reclaim_changed.notify_one();
}

void IdleWorker::retire(std::shared_ptr<const void> owner) {
    // An alias with a null stored pointer can still own the last reference.
    if (owner.use_count() == 0) return;
    std::list<std::shared_ptr<const void>> transfer;
    transfer.push_back(std::move(owner));
    {
        std::lock_guard lock(state_->mutex);
        state_->retired_owners.splice(state_->retired_owners.end(), transfer);
    }
    state_->reclaim_changed.notify_one();
}

std::optional<IdleWorker::Status> IdleWorker::status(Ticket ticket) const {
    if (!ticket) return {};
    std::lock_guard lock(state_->mutex);
    const auto& active = state_->executing;
    const auto& record = active && active->id == ticket ? active : state_->history[StateData::slot(ticket)];
    if (!record || record->id != ticket) return {};
    auto result = record->report;
    record->measure(result, Clock::now()); // Includes an overrun inside a still-blocked adapter step.
    return result;
}

bool IdleWorker::Work::checkpoint(Clock::duration minimum) {
    if (minimum < Clock::duration::zero()) throw std::invalid_argument("minimum checkpoint duration must be nonnegative");
    return scheduler_.admit(record_, true, minimum);
}
bool IdleWorker::Work::cancelled() const {
    std::lock_guard lock(scheduler_.mutex);
    return scheduler_.stopping || !record_.live();
}
IdleWorker::Clock::time_point IdleWorker::Work::deadline() const {
    std::lock_guard lock(scheduler_.mutex);
    if (record_.live() && record_.until > Clock::now()) return record_.until;
    return Clock::time_point::min();
}
IdleWorker::Ticket IdleWorker::Work::ticket() const { return record_.id; }

} // namespace fightlab::strategy
