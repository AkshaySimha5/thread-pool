#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "thread_pool/detail/task.hpp"

namespace thread_pool {

/**
 * @brief A fixed-size thread pool for executing tasks asynchronously.
 *
 * Guarantees:
 * - Starts N worker threads on construction (N > 0, else invalid_argument).
 * - submit() is thread-safe and returns a std::future for the result;
 *   post() is the same without a future (an escaping exception terminates).
 * - Exceptions thrown by a task are captured and rethrown from future::get();
 *   they never escape into (and kill) a worker thread.
 * - Shutdown DRAINS: shutdown() (and the destructor, which calls it) lets
 *   workers finish every task already accepted, then joins them. Accepted
 *   tasks are never discarded.
 * - submit() or post() after shutdown has begun throws std::runtime_error.
 * - Workers are std::jthread and sleep on a plain std::condition_variable.
 *   Each worker registers one std::stop_callback, so a stop request (from
 *   shutdown() or the jthread destructor) wakes them without a hand-rolled
 *   flag.
 * 
 * Non-goals (for now): task dependencies, work stealing, priorities.
 *
 * The object is aligned to a 64-byte cache line (see the data members), so
 * alignof(ThreadPool) is 64.
 */
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // padded due to alignment specifier: intended
#endif
class ThreadPool {
public:
    explicit ThreadPool(std::size_t thread_count);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    // Not movable either: worker threads hold `this`, so moving the pool
    // would leave them pointing at the moved-from object.
    ThreadPool(ThreadPool&&) = delete;
    ThreadPool& operator=(ThreadPool&&) = delete;
    /**
     * @brief Stop accepting tasks, finish all accepted tasks, join workers.
     *
     * Idempotent: later calls (including the destructor's) are no-ops.
     * Must not be called from a worker thread (a thread cannot join itself)
     * and must not race with another shutdown() call.
     */
    void shutdown();

    /**
     * @brief Submit a callable (plus arguments) for execution.
     *
     * Arguments are decay-copied/moved into the task (like std::thread and
     * std::async), so the task never holds dangling references. Use
     * std::ref explicitly if you really want reference semantics.
     *
     * @return future for the callable's result (std::future<void> for void).
     */
    template <typename F, typename... Args>
        requires std::invocable<std::decay_t<F>, std::decay_t<Args>...>
    auto submit(F&& f, Args&&... args)
        -> std::future<std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>> {
        using R = std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>;

        // packaged_task = callable + promise. Running it stores the return
        // value OR the thrown exception into the shared state behind the future.
        std::packaged_task<R()> pt(
            [fn = std::forward<F>(f),
             ... captured = std::forward<Args>(args)]() mutable -> R {
                return std::invoke(std::move(fn), std::move(captured)...);
            });

        std::future<R> result = pt.get_future();
        enqueue(std::move(pt));  // packaged_task is move-only: fine for Task
        return result;
    }

    /**
     * @brief Submit a callable (plus arguments) without a future.
     *
     * Cheaper than submit(): no packaged_task and no shared state, so a
     * small callable needs no heap allocation of its own.
     * Arguments are decay-copied/moved exactly as in submit(). A return
     * value, if any, is discarded.
     *
     * Errors: like std::thread, an exception escaping the callable calls
     * std::terminate (the wrapper below is noexcept), so catch inside the
     * task if it can throw. Throws std::runtime_error, like submit(), if
     * shutdown has begun.
     */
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
     * Cheaper than calling post() in a loop, which locks the queue and
     * notifies a worker once per task. The tasks enter the queue as one
     * block, in range order, with no other thread's tasks in between.
     *
     * Elements are copied into the tasks; pass the container itself as an
     * rvalue, post_batch(std::move(v)), to move them instead (needed for
     * move-only callables). Elements a range produces as rvalues, such as
     * the results of views::transform, are moved. Views are never emptied:
     * they may refer to elements owned by someone else.
     *
     * All or nothing: if shutdown has begun (std::runtime_error, also for
     * an empty range), or if iterating, copying or allocating throws, no
     * task is queued. Elements of an rvalue container may have been moved
     * from by then.
     *
     * The range is iterated outside the lock, so it may itself use the
     * pool. Workers cannot take tasks while the block is being moved into
     * the queue, nor other threads post: typically up to 0.7 ms for
     * 100,000 small tasks (docs/findings.md, Stage 17).
     *
     * Exceptions escaping a task call std::terminate, as in post().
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
    /**
     * Queue a callable and wake one worker. The callable (with its
     * arguments) is already built, outside the lock, so copying the
     * caller's arguments never extends the critical section. Only the
     * Task, i.e. its heap allocation and a move of the callable into it,
     * is built under the lock: building it before taking the lock made
     * ThreadPool 0.41x to 0.77x of StopCbPool on MSVC at 1 to 4 workers
     * (docs/findings.md, Stage 8). A header template for that reason; the
     * rest of the pool lives in src/thread_pool.cpp.
     */
    template <typename Fn>
    void enqueue(Fn&& fn) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) {
                throw std::runtime_error("submit on stopped ThreadPool");
            }
            tasks_.emplace_back(std::forward<Fn>(fn));
        }
        condition_.notify_one();
    }

    /// Move all of `batch` into the queue, or none of it, and wake up to one
    /// worker per task.
    void enqueue_batch(std::vector<detail::Task>& batch);

    void worker_loop(std::stop_token st);

    // These two alignments fix where the members fall within a cache line:
    // the flag at byte 0, the queue at byte 16, the rest right behind it.
    // On MSVC, throughput at 1 to 4 workers depends on that position, and
    // without them it changed with the address the pool happened to get.
    // Byte 16 for the queue was the fastest position measured there; GCC
    // and Clang showed no clear preference (docs/findings.md,
    // Stages 13 and 14).
    // Reordering or adding members before condition_ moves them: rerun
    // benchmarks/layout_probe.
    alignas(64) bool stopping_ = false;  // guarded by mutex_
    // A deque rather than a std::queue (same storage) so that enqueue_batch
    // can take tasks back off the end.
    alignas(16) std::deque<detail::Task> tasks_;

    std::mutex mutex_;
    // A plain condition_variable; each worker's stop_callback wakes it on
    // stop (see worker_loop). condition_variable_any's stop_token wait was
    // replaced because it cost a stop_callback registration per task.
    std::condition_variable condition_;

    // MUST stay the last member. Members are destroyed in reverse order, so
    // the jthreads (whose destructors request stop and join) are torn down
    // BEFORE the queue/mutex/condvar the workers use. This also makes a
    // constructor that throws part-way clean up correctly, with no try/catch.
    std::vector<std::jthread> workers_;
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

}  // namespace thread_pool