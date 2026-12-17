#pragma once
// Baselines for A/B/C comparison against thread_pool::ThreadPool. All three
// share the same design (single mutex + queue, detail::Task, packaged_task
// futures); only the thread / wake-up machinery differs:
//
//   ThreadPool   until Stage 7: std::jthread + stop_token-aware
//                condition_variable_any (kept as AnyTokenPool below); since
//                Stage 7 the StopCbPool design
//   CvPool       std::thread   + plain condition_variable + bool stop flag
//   StopCbPool   std::jthread  + stop_callback + plain condition_variable
//   SkipNotifyPool / SpinPool: wake-up experiments on top of StopCbPool (below)
//   AnyCbPool / AnyTokenPool: steps from StopCbPool towards ThreadPool's
//                wake-up mechanism, one change at a time (below)
//   AnyTokenGuardPool: AnyTokenPool, but the stop-token wait is called only
//                when the queue is empty (below)
//
// Reading the results:
//   (Stages 1 to 6, old ThreadPool)
//   StopCbPool ~ CvPool, both differ from ThreadPool  -> condition_variable_any is the cost
//   StopCbPool ~ ThreadPool, both differ from CvPool  -> jthread / stop_token machinery
//   all three similar                                 -> neither matters here
//
// These pools are benchmark baselines, not production code: they do not
// reject submit() or post() after shutdown, which the benchmarks never do.
// Note: their submit()/post() build the Task INSIDE the critical section,
// while ThreadPool builds it before taking the lock (kept as it was, so
// results stay comparable with earlier stages; see the README caveats).
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <future>
#include <mutex>
#include <queue>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <vector>

#include "thread_pool/detail/task.hpp"

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#define BENCH_CPU_RELAX() _mm_pause()
#elif defined(__x86_64__) || defined(__i386__)
#define BENCH_CPU_RELAX() __builtin_ia32_pause()
#else
#define BENCH_CPU_RELAX() ((void)0)
#endif

namespace bench {

using thread_pool::detail::Task;

class CvPool {
public:
    explicit CvPool(std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) workers_.emplace_back([this] { loop(); });
    }
    ~CvPool() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& w : workers_) w.join();
    }
    CvPool(const CvPool&) = delete;
    CvPool& operator=(const CvPool&) = delete;

    template <typename F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<std::decay_t<F>>> {
        using R = std::invoke_result_t<std::decay_t<F>>;
        std::packaged_task<R()> pt(std::forward<F>(f));
        auto fut = pt.get_future();
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(Task(std::move(pt)));
        }
        cv_.notify_one();
        return fut;
    }

    // No future. Built exactly like submit() (Task constructed under the
    // lock), so post vs submit differs only in the packaged_task.
    template <typename F>
    void post(F&& f) {
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(Task([fn = std::forward<F>(f)]() mutable noexcept { fn(); }));
        }
        cv_.notify_one();
    }

private:
    void loop() {
        while (true) {
            Task t;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [this] { return stop_ || !q_.empty(); });
                if (stop_ && q_.empty()) return;
                t = std::move(q_.front());
                q_.pop();
            }
            t();
        }
    }

    std::queue<Task> q_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stop_ = false;
    std::vector<std::thread> workers_;
};

class StopCbPool {
public:
    explicit StopCbPool(std::size_t n) {
        workers_.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            workers_.emplace_back([this](std::stop_token st) { loop(st); });
    }
    ~StopCbPool() {
        for (auto& w : workers_) w.request_stop();  // runs each worker's stop_callback
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
    }
    StopCbPool(const StopCbPool&) = delete;
    StopCbPool& operator=(const StopCbPool&) = delete;

    template <typename F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<std::decay_t<F>>> {
        using R = std::invoke_result_t<std::decay_t<F>>;
        std::packaged_task<R()> pt(std::forward<F>(f));
        auto fut = pt.get_future();
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(Task(std::move(pt)));
        }
        cv_.notify_one();
        return fut;
    }

    // No future; built like submit(), see CvPool::post.
    template <typename F>
    void post(F&& f) {
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(Task([fn = std::forward<F>(f)]() mutable noexcept { fn(); }));
        }
        cv_.notify_one();
    }

private:
    void loop(std::stop_token st) {
        // A plain condition_variable cannot observe a stop_token, so wake the
        // sleepers ourselves when stop is requested. The empty critical
        // section is what prevents a lost wakeup: a worker that has already
        // evaluated its predicate (false) but not yet blocked still HOLDS
        // m_, so this callback cannot get past the lock - and therefore
        // cannot notify - until that worker is actually waiting.
        std::stop_callback wake(st, [this] {
            { std::lock_guard<std::mutex> lock(m_); }
            cv_.notify_all();
        });

        while (true) {
            Task t;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [&] { return st.stop_requested() || !q_.empty(); });
                if (q_.empty()) return;  // predicate true + empty => stop requested and drained
                t = std::move(q_.front());
                q_.pop();
            }  // lock released here, before `wake` is destroyed on return
            t();
        }
    }

    std::queue<Task> q_;
    std::mutex m_;
    std::condition_variable cv_;
    // Last member: jthreads are destroyed (stop + join) before the state they use.
    std::vector<std::jthread> workers_;
};

// Wake-up experiments, built on StopCbPool's design (jthread + stop_callback +
// plain condition_variable) so each change is measured against StopCbPool.
//
//   kSkipNotify  submit() calls notify_one() only if some worker is registered
//                as sleeping (sleepers_ > 0). Both sleepers_ and the queue are
//                guarded by m_, and submit() reads sleepers_ in the SAME
//                critical section as the push, so a worker that is about to
//                sleep either sees the new task or is already counted.
//                Over-notifying is possible (a notified worker stays counted
//                until it reacquires m_); under-notifying is not.
//   kSpin        before sleeping, a worker polls an atomic mirror of the queue
//                size for up to kSpin cpu-relax iterations without taking the
//                lock. Spinners are not counted in sleepers_, so submit()
//                skips the notify when everyone is busy or spinning.
template <bool kSkipNotify, unsigned kSpin>
class WakePool {
public:
    explicit WakePool(std::size_t n) {
        workers_.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            workers_.emplace_back([this](std::stop_token st) { loop(st); });
    }
    ~WakePool() {
        for (auto& w : workers_) w.request_stop();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
    }
    WakePool(const WakePool&) = delete;
    WakePool& operator=(const WakePool&) = delete;

    template <typename F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<std::decay_t<F>>> {
        using R = std::invoke_result_t<std::decay_t<F>>;
        std::packaged_task<R()> pt(std::forward<F>(f));
        auto fut = pt.get_future();
        push([&] { return Task(std::move(pt)); });
        return fut;
    }

    // No future; built like submit(), see CvPool::post.
    template <typename F>
    void post(F&& f) {
        push([&] { return Task([fn = std::forward<F>(f)]() mutable noexcept { fn(); }); });
    }

    // Diagnostics for the benchmark: how many submits (submit() and post()
    // calls) called notify_one(). Both counters are written only by push(),
    // i.e. by the submitting thread, so reading them from that (single)
    // thread is race-free; workers never touch them.
    std::size_t submit_count() const noexcept { return submits_; }
    std::size_t notify_count() const noexcept { return notifies_; }

private:
    // Shared by submit() and post(). make() builds the Task inside the
    // critical section, as the other baselines do.
    template <typename MakeTask>
    void push(MakeTask&& make) {
        bool wake;
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(make());
            qsize_.store(q_.size(), std::memory_order_relaxed);
            wake = !kSkipNotify || sleepers_ > 0;
            ++submits_;
            if (wake) ++notifies_;
        }
        if (wake) cv_.notify_one();
    }

    void loop(std::stop_token st) {
        std::stop_callback wake(st, [this] {
            { std::lock_guard<std::mutex> lock(m_); }
            cv_.notify_all();
        });

        while (true) {
            if constexpr (kSpin > 0) {
                for (unsigned i = 0; i < kSpin; ++i) {
                    if (qsize_.load(std::memory_order_relaxed) != 0 || st.stop_requested()) break;
                    BENCH_CPU_RELAX();
                }
            }
            Task t;
            {
                std::unique_lock<std::mutex> lock(m_);
                if (q_.empty()) {
                    ++sleepers_;
                    cv_.wait(lock, [&] { return st.stop_requested() || !q_.empty(); });
                    --sleepers_;
                    if (q_.empty()) return;  // stop requested and drained
                }
                t = std::move(q_.front());
                q_.pop();
                qsize_.store(q_.size(), std::memory_order_relaxed);
            }
            t();
        }
    }

    std::queue<Task> q_;
    std::mutex m_;
    std::condition_variable cv_;
    std::size_t sleepers_ = 0;               // guarded by m_
    std::size_t submits_ = 0;                // written under m_ by push()
    std::size_t notifies_ = 0;               // written under m_ by push()
    std::atomic<std::size_t> qsize_{0};      // mirror of q_.size() for spinning
    // Last member: jthreads are destroyed (stop + join) before the state they use.
    std::vector<std::jthread> workers_;
};

// Locating ThreadPool's extra cost, one change at a time:
//
//   StopCbPool    plain condition_variable, one stop_callback per worker
//   AnyCbPool     the same with condition_variable_any (its notify_one and
//                 wait also lock a hidden internal mutex)
//   AnyTokenPool  condition_variable_any::wait(lock, stop_token, pred) and no
//                 stop_callback of its own: ThreadPool's mechanism before
//                 Stage 7 (the same-run reference for it since). That wait
//                 registers and removes a stop_callback on EVERY call (once
//                 per task, under m_), not once per worker.
//   ThreadPool    AnyTokenPool plus its remaining differences (stopping_
//                 check, Task built outside the lock, wrapper lambda in post)
//
// And one candidate fix (Stage 6):
//
//   AnyTokenGuardPool  AnyTokenPool, but a worker calls the stop-token wait
//                 only when the queue is empty, so its stop_callback cost is
//                 paid per sleep, not per task. Stop handling is unchanged:
//                 with tasks queued the worker keeps draining; with none, the
//                 library's wait wakes it on stop and returns false.
//
// Each step is a separate pool so StopCbPool's code, and therefore its
// earlier results, stay unchanged.
template <bool kTokenWait, bool kGuardWait = false>
class AnyCvPool {
    static_assert(kTokenWait || !kGuardWait, "the guard applies to the stop-token wait");

public:
    explicit AnyCvPool(std::size_t n) {
        workers_.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            workers_.emplace_back([this](std::stop_token st) { loop(st); });
    }
    ~AnyCvPool() {
        for (auto& w : workers_) w.request_stop();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
    }
    AnyCvPool(const AnyCvPool&) = delete;
    AnyCvPool& operator=(const AnyCvPool&) = delete;

    template <typename F>
    auto submit(F&& f) -> std::future<std::invoke_result_t<std::decay_t<F>>> {
        using R = std::invoke_result_t<std::decay_t<F>>;
        std::packaged_task<R()> pt(std::forward<F>(f));
        auto fut = pt.get_future();
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(Task(std::move(pt)));
        }
        cv_.notify_one();
        return fut;
    }

    // No future; built like submit(), see CvPool::post.
    template <typename F>
    void post(F&& f) {
        {
            std::lock_guard<std::mutex> lock(m_);
            q_.push(Task([fn = std::forward<F>(f)]() mutable noexcept { fn(); }));
        }
        cv_.notify_one();
    }

private:
    void loop(std::stop_token st) {
        if constexpr (kTokenWait) {
            // As ThreadPool: the library wakes the waiter on stop. wait()
            // returns false only if stop was requested and the queue is empty.
            while (true) {
                Task t;
                {
                    std::unique_lock<std::mutex> lock(m_);
                    if constexpr (kGuardWait) {
                        if (q_.empty() && !cv_.wait(lock, st, [&] { return !q_.empty(); }))
                            return;
                    } else {
                        if (!cv_.wait(lock, st, [&] { return !q_.empty(); })) return;
                    }
                    t = std::move(q_.front());
                    q_.pop();
                }
                t();
            }
        } else {
            // As StopCbPool (see the comment there on the empty critical section).
            std::stop_callback wake(st, [this] {
                { std::lock_guard<std::mutex> lock(m_); }
                cv_.notify_all();
            });
            while (true) {
                Task t;
                {
                    std::unique_lock<std::mutex> lock(m_);
                    cv_.wait(lock, [&] { return st.stop_requested() || !q_.empty(); });
                    if (q_.empty()) return;
                    t = std::move(q_.front());
                    q_.pop();
                }
                t();
            }
        }
    }

    std::queue<Task> q_;
    std::mutex m_;
    std::condition_variable_any cv_;
    // Last member: jthreads are destroyed (stop + join) before the state they use.
    std::vector<std::jthread> workers_;
};

using AnyCbPool = AnyCvPool<false>;           // StopCbPool with condition_variable_any
using AnyTokenPool = AnyCvPool<true>;         // ... + stop_token wait, ThreadPool's old mechanism
using AnyTokenGuardPool = AnyCvPool<true, true>;  // ... but that wait only when the queue is empty

using SkipNotifyPool = WakePool<true, 0>;     // StopCbPool + notify only if a worker sleeps
using SpinPool = WakePool<true, 1000>;        // ... + spin up to 1000 pauses before sleeping

}  // namespace bench