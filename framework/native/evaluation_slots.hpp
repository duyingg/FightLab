#pragma once
#include <condition_variable>
#include <mutex>

namespace fightlab::local {
// Limit the combined arena matches and package probes for one local recipe.
// Each Engine independently enforces the machine-wide process limit.
class EvaluationSlots {
  public:
    explicit EvaluationSlots(int workers) : available(workers) {}

    class Reservation {
      public:
        explicit Reservation(EvaluationSlots *pool, int count = 1) : pool(pool), count(count) {
            if (!pool) return;
            std::unique_lock lock(pool->mutex);
            pool->changed.wait(lock, [&] { return pool->available >= count; });
            pool->available -= count;
        }
        Reservation(EvaluationSlots *pool, std::try_to_lock_t) : pool(pool), count(1) {
            if (!pool) return;
            std::lock_guard lock(pool->mutex);
            if (pool->available == 0) {
                count = 0;
                return;
            }
            --pool->available;
        }
        bool acquired() const { return count != 0; }
        Reservation(const Reservation &) = delete;
        Reservation &operator=(const Reservation &) = delete;
        ~Reservation() {
            if (!pool || !acquired()) return;
            {
                std::lock_guard lock(pool->mutex);
                pool->available += count;
            }
            pool->changed.notify_all();
        }

      private:
        EvaluationSlots *pool;
        int count;
    };

  private:
    std::mutex mutex;
    std::condition_variable changed;
    int available;
};
} // namespace fightlab::local
