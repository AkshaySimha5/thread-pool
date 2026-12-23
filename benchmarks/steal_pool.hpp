#pragma once
// Stage 18: a work-stealing pool with one lock per worker, to compare with
// ThreadPool, which stays a single shared queue.
//
//   - A task posted by one of the pool's own workers goes to that worker's
//     queue. The worker takes its newest task first (its data is likely
//     still in the core's cache).
//   - A task posted from outside goes to the shared queue (oldest first).
//   - A worker looks in its own queue, then the shared one, then takes the
//     oldest task of another worker (steals).
//
// So, unlike ThreadPool, tasks do not start in submission order, and a
// worker that keeps creating tasks can keep the shared queue waiting.
//
// Sleeping. The shared queue's mutex m_ also guards sleeping, so a post from
// outside costs one lock, as in ThreadPool. A worker's queue has its own
// mutex, so a push there needs another way not to be missed: each queue
// publishes its size in an atomic.
//   pusher:  size = n        then reads sleepers_
//   sleeper: ++sleepers_     then reads every size (while holding m_)
// All four are seq_cst, so at least one side sees the other: either the
// worker finds the task and does not sleep, or the pusher sees a sleeper. It
// then locks and unlocks m_ before notifying, so the worker is really
// waiting by then (the same idea as StopCbPool's stop callback).
//
// Like the pools in baseline_pool.hpp this is not production code: it does
// not reject posts after shutdown. The destructor drains: every task runs,
// including those that running tasks still post.
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "thread_pool/detail/task.hpp"

namespace bench {

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // padded due to alignment specifier: intended
#endif

class StealPool {
    using Task = thread_pool::detail::Task;

public:
    explicit StealPool(std::size_t n) : local_(std::make_unique<Local[]>(n)), count_(n) {
        workers_.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            workers_.emplace_back([this, i](std::stop_token st) { loop(st, i); });
    }
    ~StealPool() {
        for (auto& w : workers_) w.request_stop();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
    }
    StealPool(const StealPool&) = delete;
    StealPool& operator=(const StealPool&) = delete;

    template <typename F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<std::decay_t<F>>> {
        using R = std::invoke_result_t<std::decay_t<F>>;
        std::packaged_task<R()> pt(std::forward<F>(f));
        auto fut = pt.get_future();
        push(std::move(pt));
        return fut;
    }

    template <typename F>
    void post(F&& f) {
        push([fn = std::forward<F>(f)]() mutable noexcept { fn(); });
    }

private:
    // One per worker, on cache lines of its own. The queue starts at byte 16
    // as in ThreadPool (Stage 14).
    struct Local {
        alignas(64) std::atomic<std::size_t> size{0};  // q.size(), written under m
        alignas(16) std::deque<Task> q;                // owner: back; thieves: front
        std::mutex m;
    };

    // Which pool and queue the current thread works for, if any.
    struct Current {
        const StealPool* pool = nullptr;
        std::size_t index = 0;
    };
    static Current& current() noexcept {
        thread_local Current c;
        return c;
    }

    template <typename Fn>
    void push(Fn&& fn) {
        const Current& c = current();
        if (c.pool == this) {
            Local& own = local_[c.index];
            {
                std::lock_guard<std::mutex> lock(own.m);
                own.q.emplace_back(std::forward<Fn>(fn));
                own.size.store(own.q.size(), std::memory_order_seq_cst);
            }
            if (sleepers_.load(std::memory_order_seq_cst) == 0) return;
            { std::lock_guard<std::mutex> lock(m_); }
        } else {
            std::lock_guard<std::mutex> lock(m_);
            shared_.emplace_back(std::forward<Fn>(fn));
            shared_size_.store(shared_.size(), std::memory_order_relaxed);
        }
        cv_.notify_one();
    }

    bool take_own(Local& own, Task& t) {
        // Only the owner adds, so 0 here means empty.
        if (own.size.load(std::memory_order_relaxed) == 0) return false;
        std::lock_guard<std::mutex> lock(own.m);
        if (own.q.empty()) return false;  // stolen meanwhile
        t = std::move(own.q.back());
        own.q.pop_back();
        own.size.store(own.q.size(), std::memory_order_relaxed);
        return true;
    }

    // Precondition: m_ is held and shared_ is not empty.
    void pop_shared(Task& t) {
        t = std::move(shared_.front());
        shared_.pop_front();
        shared_size_.store(shared_.size(), std::memory_order_relaxed);
    }

    bool take_shared(Task& t) {
        // Only a hint; the check before sleeping is made under m_.
        if (shared_size_.load(std::memory_order_relaxed) == 0) return false;
        std::lock_guard<std::mutex> lock(m_);
        if (shared_.empty()) return false;
        pop_shared(t);
        return true;
    }

    // Starts at `victim`, the queue the last theft succeeded at.
    bool steal(std::size_t& victim, Task& t) {
        for (std::size_t k = 0; k < count_; ++k) {
            Local& other = local_[victim];
            if (other.size.load(std::memory_order_relaxed) != 0) {
                std::lock_guard<std::mutex> lock(other.m);
                if (!other.q.empty()) {
                    t = std::move(other.q.front());
                    other.q.pop_front();
                    other.size.store(other.q.size(), std::memory_order_relaxed);
                    return true;
                }
            }
            victim = victim + 1 == count_ ? 0 : victim + 1;
        }
        return false;
    }

    bool local_work() const noexcept {
        for (std::size_t i = 0; i < count_; ++i) {
            if (local_[i].size.load(std::memory_order_seq_cst) != 0) return true;
        }
        return false;
    }

    void loop(std::stop_token st, std::size_t index) {
        current() = {this, index};
        Local& own = local_[index];
        std::size_t victim = index;
        // As in StopCbPool: wakes the sleepers when stop is requested.
        std::stop_callback wake(st, [this] {
            { std::lock_guard<std::mutex> lock(m_); }
            cv_.notify_all();
        });

        while (true) {
            Task t;
            if (!take_own(own, t) && !take_shared(t) && !steal(victim, t)) {
                std::unique_lock<std::mutex> lock(m_);
                sleepers_.fetch_add(1, std::memory_order_seq_cst);
                cv_.wait(lock, [&] { return !shared_.empty() || local_work() || st.stop_requested(); });
                sleepers_.fetch_sub(1, std::memory_order_seq_cst);
                if (!shared_.empty()) {
                    pop_shared(t);
                } else if (local_work()) {
                    continue;  // try to steal it
                } else if (st.stop_requested()) {
                    // Tasks still running may post more; their own workers run those.
                    return;
                } else {
                    continue;  // the work was taken before this check
                }
            }
            t();
        }
    }

    std::unique_ptr<Local[]> local_;
    const std::size_t count_;
    // The shared queue, laid out as in ThreadPool.
    alignas(64) std::atomic<std::size_t> shared_size_{0};  // hint, written under m_
    alignas(16) std::deque<Task> shared_;
    std::mutex m_;
    std::condition_variable cv_;
    // On its own line: every push by a worker reads it, only sleeping and
    // waking write it.
    alignas(64) std::atomic<std::size_t> sleepers_{0};
    // Last member: jthreads are destroyed (stop + join) before the state they use.
    std::vector<std::jthread> workers_;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

}  // namespace bench
