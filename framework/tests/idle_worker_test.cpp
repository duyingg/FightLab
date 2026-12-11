#include "strategy/idle_worker.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using Worker = fightlab::strategy::IdleWorker;
using Clock = Worker::Clock;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class F> bool eventually(F condition) {
    const auto limit = Clock::now() + 2s;
    while (!condition() && Clock::now() < limit) std::this_thread::sleep_for(1ms);
    return condition();
}

void slices_and_withdrawal() {
    Worker worker;
    std::promise<void> entered, at_next;
    auto entered_future = entered.get_future(), next_future = at_next.get_future();
    std::promise<void> allow_next;
    auto permission = allow_next.get_future();
    std::atomic<unsigned> progress{0};
    auto id = worker.start([&](Worker::Work& work) {
        int continuation = 73;
        require(work.ticket() != 0 && work.checkpoint(), "first slice");
        ++progress;
        entered.set_value();
        permission.wait();
        at_next.set_value();
        if (!work.checkpoint()) return;
        require(continuation == 73 && !work.cancelled(), "same stack on the second grant");
        ++progress;
    });
    bool awaiting = worker.status(id)->state == Worker::State::waiting;
    worker.grant(id, Clock::now() - 1s);
    worker.grant(id, Clock::now() + 50ms, 1s);
    worker.grant(id, Clock::now() + 1s, -1ms);
    worker.grant(id, Clock::time_point::min(), Clock::duration::max());
    bool gated = entered_future.wait_for(10ms) == std::future_status::timeout;
    worker.grant(id, Clock::now() + 1s, 25ms);
    worker.grant(id, Clock::now() - 1ms);
    bool started = entered_future.wait_for(1s) == std::future_status::ready;
    worker.withdraw(id);
    allow_next.set_value();
    bool at_checkpoint = next_future.wait_for(1s) == std::future_status::ready &&
        eventually([&] { return worker.status(id)->state == Worker::State::waiting; });
    auto paused = progress.load();
    worker.grant(id, Clock::now() - 1ms);
    std::this_thread::sleep_for(5ms);
    bool stayed = progress == paused && worker.status(id)->grants == 1;
    worker.grant(id, Clock::now() + 1s);
    require(eventually([&] { return worker.status(id)->state == Worker::State::completed; }), "continuation finished");
    auto status = worker.status(id).value();
    require(awaiting && gated && started && at_checkpoint && stayed && paused == 1 && progress == 2,
            "no progress without a useful grant or across withdrawal");
    require(status.grants == 2 && status.checkpoints == 2 && !status.error, "grant and checkpoint accounting");
}

void expired_slice_and_replacement() {
    Worker worker;
    std::promise<void> running, unblock;
    auto entered = running.get_future(), release = unblock.get_future();
    std::atomic<bool> cancelled{false};
    Clock::time_point observed_deadline;
    auto old = worker.start([&](Worker::Work& work) {
        observed_deadline = work.deadline();
        running.set_value();
        release.wait(); // Simulates one non-interruptible adapter call.
        cancelled = work.cancelled() && !work.checkpoint();
    });
    const auto end = Clock::now() + 35ms;
    worker.grant(old, end, 10ms);
    const bool entered_ok = entered.wait_for(1s) == std::future_status::ready;
    bool saw_overrun = entered_ok && eventually([&] { return worker.status(old)->overruns > 0; });
    std::atomic<int> new_calls{0};
    auto frontend = std::async(std::launch::async, [&] {
        auto next = worker.start([&](Worker::Work& w) { if (w.checkpoint()) ++new_calls; });
        worker.grant(old, Clock::now() + 1s);
        worker.withdraw(old);
        worker.cancel(old);
        return next;
    });
    const bool responsive = frontend.wait_for(300ms) == std::future_status::ready;
    unblock.set_value();
    const auto next = frontend.get();
    const bool stale_ignored = worker.status(next)->state == Worker::State::waiting && new_calls == 0;
    worker.grant(next, Clock::now() + 1s);
    require(eventually([&] { return worker.status(next)->state == Worker::State::completed; }), "new task finished");
    const auto old_status = worker.status(old).value();
    require(entered_ok && observed_deadline == end - 10ms && saw_overrun && responsive && cancelled && stale_ignored,
            "replacement is nonblocking and an expired ticket cannot wake another job");
    require(old_status.state == Worker::State::cancelled && old_status.max_overrun > Clock::duration::zero() &&
            new_calls == 1, "old status retained including budget overrun");
}

void time_expiry_without_withdrawal() {
    Worker worker;
    std::atomic<int> step{0};
    auto id = worker.start([&](Worker::Work& work) {
        ++step;
        std::this_thread::sleep_until(work.deadline() + 2ms);
        if (work.checkpoint()) ++step;
    });
    worker.grant(id, Clock::now() + 35ms);
    require(eventually([&] { auto s = worker.status(id); return step == 1 && s->state == Worker::State::waiting; }),
            "expired lease parks at the checkpoint");
    worker.grant(id, Clock::now() + 1s);
    require(eventually([&] { return worker.status(id)->state == Worker::State::completed; }) && step == 2,
            "later frame resumes after natural expiry");
}

void minimum_contiguous_slice() {
    std::promise<void> requesting;
    const auto entered = requesting.get_future();
    std::promise<int> result;
    auto finished = result.get_future();
    std::atomic<unsigned> entries{};
    std::atomic<bool> negative_rejected{};
    Worker worker;
    const auto id = worker.start([&](Worker::Work& work) {
        ++entries;
        int continuation = 73;
        try { work.checkpoint(-1ms); }
        catch (const std::invalid_argument&) { negative_rejected = true; }
        requesting.set_value();
        if (work.checkpoint(1s)) result.set_value(continuation);
    });
    worker.grant(id, Clock::now() + 2s, 1500ms);
    const bool parked = entered.wait_for(1s) == std::future_status::ready &&
        eventually([&] { return worker.status(id)->state == Worker::State::waiting; });
    worker.withdraw(id);
    worker.grant(id, Clock::now() + 600ms);
    const bool still_waiting = finished.wait_for(10ms) == std::future_status::timeout;
    worker.grant(id, Clock::now() + 3s, 500ms);
    require(finished.wait_for(1s) == std::future_status::ready && finished.get() == 73,
            "a sufficiently long grant resumes the same continuation");
    require(parked && still_waiting && negative_rejected && entries == 1 && worker.status(id)->checkpoints == 1,
            "a minimum slice excludes reserve, rejects negative lengths and cannot accumulate separate grants");
}

void cancel_minimum_slice() {
    for (bool replace : {false, true}) {
        std::promise<void> requesting;
        const auto entered = requesting.get_future();
        std::promise<bool> result;
        auto finished = result.get_future();
        Worker worker;
        const auto old = worker.start([&](Worker::Work& work) {
            requesting.set_value();
            result.set_value(!work.checkpoint(Clock::duration::max()) && work.cancelled());
        });
        worker.grant(old, Clock::now() + 2s);
        const bool parked = entered.wait_for(1s) == std::future_status::ready &&
            eventually([&] { return worker.status(old)->state == Worker::State::waiting; });
        if (replace) worker.start([](Worker::Work&) {});
        else worker.cancel(old);
        require(parked && finished.wait_for(1s) == std::future_status::ready && finished.get(),
                "cancellation and replacement interrupt a minimum that cannot fit in the deadline");
    }
}

void errors_and_shutdown() {
    Worker worker;
    bool rejected_empty = false;
    try { worker.start({}); } catch (const std::invalid_argument&) { rejected_empty = true; }
    require(rejected_empty, "empty job has no ticket");
    auto bad = worker.start([](Worker::Work&) { throw std::runtime_error("adapter step failed"); });
    worker.grant(bad, Clock::now() + 1s);
    require(eventually([&] { return worker.status(bad)->state == Worker::State::failed; }), "exception isolated");
    bool recorded = false;
    try { std::rethrow_exception(worker.status(bad)->error); }
    catch (const std::runtime_error& error) { recorded = std::string(error.what()) == "adapter step failed"; }
    require(recorded, "original exception is observable");
    auto ok = worker.start([](Worker::Work&) {});
    worker.grant(ok, Clock::now() + 1s);
    require(eventually([&] { return worker.status(ok)->state == Worker::State::completed; }), "usable after exception");
    require(!worker.status(0), "unknown ticket");
    auto cancelled = worker.start([](Worker::Work&) { throw std::logic_error("cancelled job must not enter"); });
    worker.cancel(cancelled);
    worker.grant(cancelled, Clock::now() + 1s);
    require(worker.status(cancelled)->state == Worker::State::cancelled, "queued cancellation");

    std::promise<void> inside;
    auto entered = inside.get_future();
    std::atomic<bool> left{false};
    {
        Worker closing;
        auto closing_id = closing.start([&](Worker::Work& work) {
            inside.set_value();
            while (work.checkpoint()) std::this_thread::yield();
            left = work.cancelled();
        });
        closing.grant(closing_id, Clock::now() + 100ms);
        require(entered.wait_for(1s) == std::future_status::ready, "closing job entered");
        closing.withdraw(closing_id);
        require(eventually([&] { return closing.status(closing_id)->state == Worker::State::waiting; }), "parked for shutdown");
    }
    require(left, "destruction wakes a parked checkpoint and joins the callback");
}

void retained_tickets() {
    Worker worker;
    std::promise<void> began, release;
    auto entered = began.get_future(), unblocked = release.get_future();
    auto old = worker.start([&](Worker::Work&) { began.set_value(); unblocked.wait(); });
    worker.grant(old, Clock::now() + 1s);
    const bool running = entered.wait_for(1s) == std::future_status::ready;
    Worker::Ticket current = old;
    std::atomic<int> calls{0};
    for (int i = 0; i < 70; ++i) current = worker.start([&](Worker::Work&) { ++calls; });
    auto still_visible = worker.status(old);
    const auto recent = worker.status(current - 1);
    const bool retained = still_visible && still_visible->state == Worker::State::cancelled &&
                          recent && recent->state == Worker::State::cancelled;
    worker.grant(old, Clock::now() + 1s);
    release.set_value();
    worker.grant(current, Clock::now() + 1s);
    require(eventually([&] { return worker.status(current)->state == Worker::State::completed; }), "latest task ran");
    require(running && retained && !worker.status(old) && calls == 1, "bounded idle history retains an old in-flight ticket");
}

struct DestructionNotice {
    std::promise<std::thread::id> destroyed;
    ~DestructionNotice() { destroyed.set_value(std::this_thread::get_id()); }
};

void reclaim_during_blocked_simulation() {
    Worker worker;
    std::promise<std::thread::id> entered;
    auto running = entered.get_future();
    std::promise<void> unblock;
    auto release = unblock.get_future();
    const auto old = worker.start([&](Worker::Work&) {
        entered.set_value(std::this_thread::get_id());
        release.wait();
    });
    worker.grant(old, Clock::now() + 2s);
    const bool began = running.wait_for(2s) == std::future_status::ready;
    const auto simulation = began ? running.get() : std::thread::id{};
    std::vector<std::future<std::thread::id>> destroyed;
    Worker::Ticket latest{};
    for (unsigned i = 0; i < 12; ++i) {
        auto snapshot = std::make_shared<DestructionNotice>();
        destroyed.push_back(snapshot->destroyed.get_future());
        latest = worker.start([snapshot = std::move(snapshot)](Worker::Work&) {});
    }
    worker.cancel(latest);
    auto completed = std::make_shared<DestructionNotice>();
    destroyed.push_back(completed->destroyed.get_future());
    worker.retire(std::move(completed));
    auto aliased = std::make_shared<DestructionNotice>();
    destroyed.push_back(aliased->destroyed.get_future());
    std::shared_ptr<const void> owner(aliased, nullptr);
    aliased.reset();
    worker.retire(std::move(owner));
    const auto limit = Clock::now() + 1s;
    bool reclaimed = true;
    for (auto& notice : destroyed) {
        if (notice.wait_until(limit) != std::future_status::ready) { reclaimed = false; break; }
        const auto thread = notice.get();
        reclaimed = reclaimed && thread != simulation && thread != std::this_thread::get_id();
    }
    unblock.set_value();
    require(began && reclaimed, "discarded captures must be reclaimed off the frame thread while simulation is blocked");
}

void cancelled_callback_error() {
    Worker worker;
    std::promise<void> began, unblock;
    const auto entered = began.get_future();
    auto release = unblock.get_future();
    const auto old = worker.start([&](Worker::Work&) {
        began.set_value();
        release.wait();
        throw std::runtime_error("adapter stopped");
    });
    worker.grant(old, Clock::now() + 2s);
    const bool running = entered.wait_for(1s) == std::future_status::ready;
    const auto next = worker.start([](Worker::Work&) {});
    worker.grant(next, Clock::now() + 2s);
    unblock.set_value();
    require(running && eventually([&] { return worker.status(next)->state == Worker::State::completed; }),
            "replacement finished after adapter exit");
    const auto status = worker.status(old);
    require(status && status->state == Worker::State::cancelled && status->error,
            "an error during cancellation stays observable without reviving the old task");
}

void simulation_during_blocked_reclamation() {
    Worker worker;
    auto destroying = std::make_shared<std::promise<void>>();
    const auto entered = destroying->get_future();
    std::promise<void> unblock;
    auto release = unblock.get_future().share();
    auto left = std::make_shared<std::atomic<bool>>(false);
    worker.retire(std::shared_ptr<const void>(nullptr, [destroying, release, left](const void*) {
        destroying->set_value();
        release.wait_for(3s);
        left->store(true);
    }));
    const bool blocked = entered.wait_for(1s) == std::future_status::ready && !left->load();
    auto run = std::async(std::launch::async, [&worker] {
        const auto ticket = worker.start([](Worker::Work&) {});
        worker.grant(ticket, Clock::now() + 2s);
        return eventually([&] { return worker.status(ticket)->state == Worker::State::completed; });
    });
    const bool responsive = run.wait_for(1s) == std::future_status::ready;
    unblock.set_value();
    require(blocked && responsive && run.get(), "retired destructors cannot hold up scheduling or simulation");
}

void reclamation_at_shutdown() {
    auto pending = std::make_shared<DestructionNotice>();
    auto destroyed = pending->destroyed.get_future();
    {
        Worker closing;
        closing.start([pending = std::move(pending)](Worker::Work&) {});
    }
    require(destroyed.wait_for(0s) == std::future_status::ready && destroyed.get() != std::this_thread::get_id(),
            "shutdown drains pending captures off the caller thread before returning");

    auto self = std::make_shared<Worker>();
    std::promise<void> unblock;
    auto release = unblock.get_future().share();
    auto notify = std::make_shared<std::promise<void>>();
    const auto finished = notify->get_future();
    self->retire(std::shared_ptr<const void>(nullptr, [held = self, release, notify](const void*) mutable {
        if (release.wait_for(3s) != std::future_status::ready) return;
        held.reset();
        notify->set_value();
    }));
    self.reset();
    unblock.set_value();
    require(finished.wait_for(2s) == std::future_status::ready, "the reclaimer can release the last worker owner");
}
}

int main() {
    try {
        slices_and_withdrawal();
        expired_slice_and_replacement();
        time_expiry_without_withdrawal();
        minimum_contiguous_slice();
        cancel_minimum_slice();
        errors_and_shutdown();
        retained_tickets();
        reclaim_during_blocked_simulation();
        cancelled_callback_error();
        simulation_during_blocked_reclamation();
        reclamation_at_shutdown();
        std::cout << "idle worker checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
