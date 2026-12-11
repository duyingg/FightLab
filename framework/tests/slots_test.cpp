#include "../native/slots.hpp"
#include "../native/evaluation_slots.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

bool evaluation_budget() {
    using fightlab::local::EvaluationSlots;
    using Reservation = EvaluationSlots::Reservation;
    EvaluationSlots slots(3);
    {
        Reservation probes(&slots, 2);
        Reservation game(&slots, std::try_to_lock);
        Reservation full(&slots, std::try_to_lock);
        if (!game.acquired() || full.acquired()) return false;
    }
    Reservation first(&slots, std::try_to_lock), second(&slots, std::try_to_lock), third(&slots, std::try_to_lock);
    Reservation excess(&slots, std::try_to_lock), standalone(nullptr, std::try_to_lock);
    return first.acquired() && second.acquired() && third.acquired() && !excess.acquired() && standalone.acquired();
}

int main() {
    if (!evaluation_budget()) {
        std::cerr << "Concurrent evaluations and package probes exceeded or leaked their recipe budget\n";
        return 1;
    }
    std::atomic<int> active{0}, peak{0}, entered{0}, errors{0};
    std::mutex gate;
    std::condition_variable changed;
    bool release = false;
    std::vector<std::thread> workers;
    for (int i = 0; i < 34; ++i) {
        workers.emplace_back([&] {
            try {
                fightlab::MachineSlot lease;
                int n = ++active, prev = peak.load();
                while (prev < n && !peak.compare_exchange_weak(prev, n)) {
                }
                std::unique_lock lock(gate);
                ++entered;
                changed.notify_all();
                changed.wait(lock, [&] { return release; });
                --active;
            } catch (const std::exception &e) {
                std::cerr << e.what() << '\n';
                ++errors;
            }
        });
    }
    bool full = false;
    {
        std::unique_lock lock(gate);
        full = changed.wait_for(lock, std::chrono::seconds(45), [&] { return entered.load() == 32; });
        if (full)
            full = !changed.wait_for(lock, std::chrono::milliseconds(180), [&] { return entered.load() > 32; });
        release = true;
    }
    changed.notify_all();
    for (auto &t : workers)
        t.join();
    std::cout << "requests=" << entered << " peak=" << peak << " errors=" << errors << '\n';
    return full && peak == 32 && entered == 34 && errors == 0 ? 0 : 1;
}
