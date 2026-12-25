#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "thread_pool/detail/task.hpp"

namespace thread_pool {

class TaskGroup;

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // padded due to alignment specifier: intended
#endif

/**
 * @brief A fixed-size thread pool for tasks that create tasks.
 *
 * Same interface as ThreadPool, but every worker has a queue of its own:
 * - A task submitted by one of this pool's tasks goes to the queue of the
 *   worker it runs on. That worker takes its newest task first.
 * - A task submitted from anywhere else goes to a shared queue, oldest first.
 * - A worker with nothing in either steals the oldest task of another worker.
 *
 * Use it for divide-and-conquer work. If all tasks come from outside the
 * pool, ThreadPool is the simpler choice and at least as fast
 * (docs/findings.md, Stages 18 and 19).
 *
 * As in ThreadPool:
 * - N > 0 workers, else std::invalid_argument.
 * - submit() returns a future that delivers the result or the exception; an
 *   exception escaping a post() or post_batch() task calls std::terminate.
 * - shutdown() and the destructor drain: every accepted task runs.
 * - A task that blocks until another task of the pool has run can deadlock
 *   the pool, once every worker is blocked that way. For the tasks it has
 *   submitted itself, a task can use a TaskGroup (below) or call wait()
 *   instead of blocking.
 *
 * Different from ThreadPool:
 * - Tasks do not start in submission order. Tasks submitted from outside are
 *   taken in order, but not relative to tasks submitted by tasks.
 * - After shutdown has begun, only calls from outside throw
 *   std::runtime_error. Tasks may go on submitting, and those tasks run too.
 *   So shutdown() returns only once the tasks stop creating new ones.
 *
 * Aligned to a 64-byte cache line.
 */
class WorkStealingPool {
public:
    explicit WorkStealingPool(std::size_t thread_count);
    ~WorkStealingPool();

    // Worker threads hold `this`, so the pool can neither be copied nor moved.
    WorkStealingPool(const WorkStealingPool&) = delete;
    WorkStealingPool& operator=(const WorkStealingPool&) = delete;
    WorkStealingPool(WorkStealingPool&&) = delete;
    WorkStealingPool& operator=(WorkStealingPool&&) = delete;

    /**
     * @brief Reject tasks from outside, run all accepted tasks and those
     * they create, join the workers.
     *
     * Idempotent. Must not be called from a task of this pool and must not
     * race with another shutdown() call.
     */
    void shutdown();

    /// As ThreadPool::submit: arguments are decay-copied, the future delivers
    /// the result or the exception.
    template <typename F, typename... Args>
        requires std::invocable<std::decay_t<F>, std::decay_t<Args>...>
    auto submit(F&& f, Args&&... args)
        -> std::future<std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>> {
        using R = std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>;
        std::packaged_task<R()> pt(
            [fn = std::forward<F>(f),
             ... captured = std::forward<Args>(args)]() mutable -> R {
                return std::invoke(std::move(fn), std::move(captured)...);
            });
        std::future<R> result = pt.get_future();
        enqueue(std::move(pt));
        return result;
    }

    /**
     * @brief Wait until `future` is ready; a worker runs other tasks meanwhile.
     *
     * For a task that needs the results of tasks it submitted:
     *
     *     auto left = pool.submit(...);
     *     ...                           // do the other half here
     *     pool.wait(left);
     *     use(left.get());
     *
     * Called from anywhere but a task of this pool, it is future.wait().
     *
     * Rules for calls from a task:
     * - Wait only for tasks that this task, or a task it created, submitted
     *   to this pool. The worker may run any task on top of the waiting one.
     *   If that one in turn waited for the task underneath, neither could go
     *   on.
     * - Do not hold a mutex that other tasks lock: the worker may run one of
     *   them, on the same thread.
     * - Tasks run this way are nested on the worker's stack, so recursion
     *   needs a sensible cut-off.
     *
     * For many small subtasks a TaskGroup is faster: a std::future costs
     * more than the scheduling, above all with MinGW-w64
     * (docs/findings.md, Stage 22).
     *
     * A future that this pool's submit() did not create also works, but its
     * result may be noticed up to 10 ms late.
     */
    template <typename R>
    void wait(const std::future<R>& future) {
        wait_for(future);
    }
    template <typename R>
    void wait(const std::shared_future<R>& future) {
        wait_for(future);
    }

    /// As ThreadPool::post: no future; an escaping exception terminates.
    template <typename F, typename... Args>
        requires std::invocable<std::decay_t<F>, std::decay_t<Args>...>
    void post(F&& f, Args&&... args) {
        enqueue([fn = std::forward<F>(f),
                 ... captured = std::forward<Args>(args)]() mutable noexcept {
            std::invoke(std::move(fn), std::move(captured)...);
        });
    }

    /**
     * @brief post() every callable in a range, under a single lock.
     *
     * As ThreadPool::post_batch: all or nothing; elements of an rvalue
     * container are moved, all others copied. Called from a task, the block
     * goes to that worker's queue, which its owner empties from the back:
     * the last element of the range tends to start first.
     */
    template <std::ranges::input_range R>
        requires std::invocable<std::ranges::range_value_t<R>>
    void post_batch(R&& tasks) {
        using Fn = std::ranges::range_value_t<R>;
        constexpr bool kMoveElements =
            !std::is_lvalue_reference_v<R> && !std::ranges::view<std::remove_cvref_t<R>>;

        std::vector<detail::Task> batch;
        if constexpr (std::ranges::sized_range<R>) {
            batch.reserve(static_cast<std::size_t>(std::ranges::size(tasks)));
        }
        const auto add = [&batch](auto&& element) {
            batch.emplace_back([fn = Fn(std::forward<decltype(element)>(element))]() mutable noexcept {
                std::invoke(std::move(fn));
            });
        };
        const auto last = std::ranges::end(tasks);
        for (auto it = std::ranges::begin(tasks); it != last; ++it) {
            if constexpr (kMoveElements) {
                add(std::ranges::iter_move(it));
            } else {
                add(*it);
            }
        }
        enqueue_batch(batch);
    }

private:
    friend class TaskGroup;

    // A worker's own queue, on cache lines of its own.
    struct Local {
        alignas(64) std::atomic<std::size_t> size{0};  // tasks.size(), written under mutex
        alignas(16) std::deque<detail::Task> tasks;    // owner: back; thieves: front
        std::mutex mutex;
        // On a line of its own: how many threads sleep in wait(). Raised
        // under mutex.
        alignas(64) std::atomic<std::size_t> waiters{0};
        std::size_t victim = 0;  // used by the owner only, see steal()
    };

    // The pool and queue the calling thread works for, if any.
    struct Current {
        WorkStealingPool* pool = nullptr;
        Local* local = nullptr;
    };
    static Current& current() noexcept {
        thread_local Current c;
        return c;
    }

    template <typename Fn>
    void enqueue(Fn&& fn) {
        const Current c = current();
        if (c.pool == this) {
            {
                std::lock_guard<std::mutex> lock(c.local->mutex);
                c.local->tasks.emplace_back(std::forward<Fn>(fn));
                c.local->size.store(c.local->tasks.size(), std::memory_order_seq_cst);
            }
            // See "Sleeping" below.
            if (sleepers_.load(std::memory_order_seq_cst) == 0) return;
            { std::lock_guard<std::mutex> lock(mutex_); }
        } else {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                throw std::runtime_error("submit on stopped WorkStealingPool");
            }
            shared_.emplace_back(std::forward<Fn>(fn));
            shared_size_.store(shared_.size(), std::memory_order_relaxed);
        }
        condition_.notify_one();
    }

    /// Queue all of `batch`, or none of it.
    void enqueue_batch(std::vector<detail::Task>& batch);

    template <typename Future>
    void wait_for(const Future& future) {
        // A deferred future (std::async) never becomes ready by itself.
        if (current().pool != this ||
            future.wait_for(std::chrono::seconds(0)) == std::future_status::deferred) {
            future.wait();
            return;
        }
        help_until([](const void* f) {
            return static_cast<const Future*>(f)->wait_for(std::chrono::seconds(0)) ==
                   std::future_status::ready;
        }, &future);
    }

    /// Run tasks on this worker until ready(what).
    void help_until(bool (*ready)(const void*), const void* what);
    /// Sleep until ready(what), on a thread that is not one of the workers.
    /// Only for something that a task of this pool makes ready.
    void sleep_until(bool (*ready)(const void*), const void* what);

    /// Raise or lower every worker's `waiters`; mutex_ held.
    void raise_waiters();
    void lower_waiters() noexcept;
    /// Wake the threads in wait(), if any; see "Waiting" below. take_own()
    /// and take_shared() do the same under the lock they need anyway.
    void announce_results(Local& own);
    void wake_waiters();
    void notify_waiters() noexcept;

    void worker_loop(Local& own);
    bool take_own(Local& own, detail::Task& task);
    bool take_shared(Local& own, detail::Task& task);
    void pop_shared(detail::Task& task);  // mutex_ held, shared_ not empty
    bool steal(Local& own, detail::Task& task);
    bool local_work() const noexcept;

    // Sleeping. mutex_ guards the shared queue, the flags and the waiting, so
    // a task from outside cannot be missed. A worker's queue has a mutex of
    // its own, so a task pushed there needs another argument:
    //   pusher:  writes the queue's size,  then reads sleepers_
    //   sleeper: increments sleepers_,     then reads every size
    // All of these are seq_cst, so at least one side sees the other: either
    // the sleeper finds the task, or the pusher sees a sleeper. It then locks
    // and unlocks mutex_ before notifying. The sleeper holds mutex_ from the
    // increment until it really waits, so the notify cannot come too early.
    //
    // Finishing. A worker with nothing to do must not leave while another
    // still runs a task, which may create more. So on shutdown the workers go
    // on sleeping and stealing until all of them are asleep: then no task
    // runs, no queue holds one, and the pool is finished. A worker sleeping in
    // wait() counts as a sleeper, but it is in the middle of a task.
    //
    // Waiting. A thread sleeping in wait() must also wake when its future or
    // TaskGroup gets ready. A future does that inside the standard library,
    // and a group may be gone right after, so the task cannot do the waking:
    //   finisher: makes the result ready,     then checks its own waiters
    //   waiter:   raises everyone's waiters,  then looks at the result
    // The waiter raises each count with a read-modify-write under that
    // queue's mutex, and waiting_, all while holding mutex_. The finisher
    // checks one of them in whichever way costs least: under its queue's
    // mutex when it takes its next task there, under mutex_ when it takes one
    // from the shared queue, else with a read-modify-write. In each case one
    // side comes first: if it is the finisher, the waiter sees the ready
    // result, else the finisher sees the waiter, and notifies as above. The
    // finisher must check after every task, before it runs anything else.
    // Threads that are not workers wait on a condition variable of their own,
    // so that they never receive the wake-up for a new task.
    std::unique_ptr<Local[]> local_;
    const std::size_t count_;
    alignas(64) std::atomic<std::size_t> shared_size_{0};  // hint, written under mutex_
    alignas(16) std::deque<detail::Task> shared_;
    std::mutex mutex_;
    std::condition_variable condition_;
    bool stopping_ = false;  // guarded by mutex_: reject tasks from outside
    bool finished_ = false;  // guarded by mutex_: workers return
    std::size_t waiting_ = 0;  // guarded by mutex_: workers asleep in wait()
    std::size_t outside_waiting_ = 0;  // guarded by mutex_: other threads
    // On a line of its own: every push by a task reads it.
    alignas(64) std::atomic<std::size_t> sleepers_{0};  // written under mutex_
    std::condition_variable outside_condition_;  // threads that are not workers

    // Last member: joined before the state the workers use is destroyed.
    std::vector<std::jthread> workers_;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/**
 * @brief Tasks of a WorkStealingPool that are waited for together.
 *
 * The way to split work inside a task (since Stage 22):
 *
 *     thread_pool::TaskGroup group(pool);
 *     group.run([&] { left = solve(first_half); });
 *     right = solve(second_half);
 *     group.wait();                 // runs other tasks until left is there
 *
 * run() is post() plus counting: no future and, for a callable of up to two
 * pointers, no allocation of its own.
 *
 * - wait() returns when every task given to run() has finished, and rethrows
 *   the first exception that escaped one of them. The others still run.
 *   After wait() the group can be used again.
 * - The destructor waits too, but drops the exception. So the tasks may refer
 *   to local variables declared before the group, even if an exception skips
 *   the call to wait().
 * - A task's callable is destroyed before wait() returns.
 * - Tasks of the group may call run() on it. One thread at a time may wait.
 * - wait() works anywhere. On a worker of the pool it runs other tasks, with
 *   the rules of WorkStealingPool::wait(): wait only for groups whose tasks
 *   were created by this task or its descendants, and hold no mutex that
 *   tasks lock. On any other thread it blocks.
 * - The pool must outlive the group.
 */
class TaskGroup {
public:
    explicit TaskGroup(WorkStealingPool& pool) noexcept : pool_(pool) {}
    ~TaskGroup() { wait_for_tasks(); }
    TaskGroup(const TaskGroup&) = delete;
    TaskGroup& operator=(const TaskGroup&) = delete;

    /// Queue f. Throws as WorkStealingPool::post(); then f does not run.
    template <typename F>
        requires std::invocable<std::decay_t<F>>
    void run(F&& f) {
        // A task from outside may finish before enqueue() returns.
        pending_.fetch_add(1, std::memory_order_relaxed);
        try {
            pool_.enqueue(Job<std::decay_t<F>>(*this, std::forward<F>(f)));
        } catch (...) {
            pending_.fetch_sub(1, std::memory_order_acq_rel);
            throw;
        }
    }

    /// Wait for all tasks; rethrow the first exception, if any.
    void wait() {
        wait_for_tasks();
        if (failed_.load(std::memory_order_relaxed)) {
            failed_.store(false, std::memory_order_relaxed);
            std::rethrow_exception(std::exchange(error_, nullptr));
        }
    }

private:
    // What run() queues. It destroys the callable itself, right after the
    // call: the queue's Task, which holds the Job, lives on for a moment.
    template <typename Fn>
    class Job {
    public:
        template <typename F>
        Job(TaskGroup& group, F&& f) : group_(&group), fn_(std::forward<F>(f)) {}
        Job(Job&& other) noexcept(std::is_nothrow_move_constructible_v<Fn>)
            : group_(other.group_), fn_(std::move(other.fn_)) {
            other.destroy();
        }
        Job& operator=(Job&&) = delete;
        ~Job() {
            if (group_ != nullptr) destroy();
        }

        void operator()() noexcept {
            TaskGroup& group = *group_;
            try {
                std::invoke(std::move(fn_));
            } catch (...) {
                group.fail(std::current_exception());
            }
            destroy();
            // The group may be gone after this, so nothing may follow. The
            // worker wakes the waiting thread: see "Waiting" above.
            group.pending_.fetch_sub(1, std::memory_order_acq_rel);
        }

    private:
        void destroy() noexcept {
            fn_.~Fn();
            group_ = nullptr;
        }

        TaskGroup* group_;  // null: fn_ is destroyed
        union {
            Fn fn_;
        };
    };

    void fail(std::exception_ptr error) noexcept {
        if (!failed_.exchange(true, std::memory_order_relaxed)) error_ = std::move(error);
    }

    void wait_for_tasks() {
        const auto ready = [](const void* pending) {
            return static_cast<const std::atomic<std::size_t>*>(pending)->load(
                       std::memory_order_acquire) == 0;
        };
        if (ready(&pending_)) return;
        if (WorkStealingPool::current().pool == &pool_) {
            pool_.help_until(ready, &pending_);
        } else {
            pool_.sleep_until(ready, &pending_);
        }
    }

    WorkStealingPool& pool_;
    std::atomic<std::size_t> pending_{0};  // tasks not finished
    std::atomic<bool> failed_{false};
    std::exception_ptr error_;  // written by the task that set failed_
};

}  // namespace thread_pool
