// Tests for ThreadPool::post_batch: every task runs, copies against moves,
// block order, wake-ups, ranges that use the pool, and all-or-nothing when
// the pool is stopped, a copy throws or memory runs out. A program of its
// own because it replaces operator new to make allocations fail.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <latch>
#include <memory>
#include <mutex>
#include <new>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "thread_pool/thread_pool.hpp"
#include "thread_pool/work_stealing_pool.hpp"

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  "    \
                      << #cond << "\n";                                    \
            std::exit(1);                                                  \
        }                                                                  \
    } while (0)

// Clang's ThreadSanitizer runtime defines operator new itself, and a second
// definition does not link, so that build skips the failed-allocation test.
#define TEST_REPLACES_NEW 1
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#undef TEST_REPLACES_NEW
#define TEST_REPLACES_NEW 0
#endif
#endif

#if TEST_REPLACES_NEW
// Allocations left before the next one on this thread fails; < 0 = never.
// Per thread, so that the workers are not affected.
thread_local int allocations_left = -1;

// Not inlined: GCC otherwise sees only one half of the pair at some call
// sites and warns that new and free do not match.
#if defined(__GNUC__)
#define TEST_NOINLINE __attribute__((noinline))
#else
#define TEST_NOINLINE
#endif

TEST_NOINLINE void* operator new(std::size_t size) {
    if (allocations_left == 0) throw std::bad_alloc();
    if (allocations_left > 0) --allocations_left;
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
TEST_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
TEST_NOINLINE void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#endif  // TEST_REPLACES_NEW

// Built once per pool: CMake defines TEST_POOL for the second program.
#ifndef TEST_POOL
#define TEST_POOL ThreadPool
#endif
using ThreadPool = thread_pool::TEST_POOL;

namespace {

void every_task_runs() {
    for (std::size_t workers : {std::size_t{1}, std::size_t{4}}) {
        for (std::size_t size : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{4}, std::size_t{1000}}) {
            std::vector<std::atomic<int>> runs(size);
            {
                ThreadPool pool(workers);
                pool.post_batch(std::views::iota(std::size_t{0}, size) |
                                std::views::transform([&runs](std::size_t i) { return [&runs, i] { ++runs[i]; }; }));
            }  // the destructor drains
            for (const auto& r : runs) CHECK(r == 1);
        }
    }
}

void lvalue_range_is_copied() {
    std::atomic<int> sum{0};
    const auto owned = std::make_shared<int>(5);
    std::vector<std::function<void()>> jobs(10, [&sum, owned] { sum += *owned; });
    const auto& const_jobs = jobs;
    {
        ThreadPool pool(2);
        pool.post_batch(jobs);
        pool.post_batch(const_jobs);
        // A view does not own its elements, so even an rvalue one copies.
        pool.post_batch(std::views::all(jobs));
        pool.post_batch(jobs | std::views::take(2));
    }
    CHECK(sum == 5 * 32);
    for (const auto& j : jobs) CHECK(static_cast<bool>(j));  // still usable
}

void rvalue_range_is_moved() {
    std::atomic<int> sum{0};
    auto job = [&sum](int v) { return [&sum, p = std::make_unique<int>(v)] { sum += *p; }; };
    std::vector<decltype(job(0))> jobs;  // move-only
    for (int i = 1; i <= 100; ++i) jobs.push_back(job(i));
    {
        ThreadPool pool(2);
        pool.post_batch(std::move(jobs));
        // A view that produces move-only elements works too.
        pool.post_batch(std::views::iota(1, 11) | std::views::transform(job));
    }
    CHECK(sum == 5050 + 55);
}

// One worker, several producers: each batch must come out as one block, in
// order.
void a_batch_stays_together() {
    constexpr int kProducers = 4, kBatches = 50, kSize = 20;
    std::vector<int> order;  // written by the only worker
    order.reserve(kProducers * kBatches * kSize);
    {
        ThreadPool pool(1);
        std::vector<std::jthread> producers;
        for (int p = 0; p < kProducers; ++p) {
            producers.emplace_back([&pool, &order, p] {
                for (int b = 0; b < kBatches; ++b) {
                    const int first = (p * kBatches + b) * kSize;
                    pool.post_batch(std::views::iota(first, first + kSize) | std::views::transform([&order](int id) {
                                        return [&order, id] { order.push_back(id); };
                                    }));
                }
            });
        }
        producers.clear();  // join
    }
    CHECK(order.size() == static_cast<std::size_t>(kProducers * kBatches * kSize));
    for (std::size_t i = 0; i < order.size(); i += kSize) {
        CHECK(order[i] % kSize == 0);
        for (std::size_t k = 0; k < kSize; ++k) CHECK(order[i + k] == order[i] + static_cast<int>(k));
    }
}

// Each task waits until the whole batch is running, so this hangs (and ctest
// times out) unless one call wakes enough sleeping workers.
void wakes_one_worker_per_task() {
    ThreadPool pool(4);
    for (int round = 0; round < 300; ++round) {
        for (const std::ptrdiff_t size : {std::ptrdiff_t{2}, std::ptrdiff_t{4}}) {
            std::latch all_running(size);
            std::latch all_done(size);
            auto job = [&all_running, &all_done] {
                all_running.arrive_and_wait();
                all_done.count_down();
            };
            pool.post_batch(std::vector<decltype(job)>(static_cast<std::size_t>(size), job));
            all_done.wait();
            // Now and then let every worker go to sleep first.
            if (round % 30 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            pool.submit([] {}).get();
        }
    }
}

// The range is iterated outside the lock, so it may use the pool.
void range_may_use_the_pool() {
    std::atomic<int> n{0};
    {
        ThreadPool pool(1);
        pool.post_batch(std::views::iota(0, 10) | std::views::transform([&](int) {
                            pool.submit([&n] { ++n; }).get();
                            return [&n] { ++n; };
                        }));
    }
    CHECK(n == 20);
}

void rejected_after_shutdown() {
    std::atomic<int> n{0};
    ThreadPool pool(2);
    pool.shutdown();
    std::vector<std::function<void()>> jobs(3, [&n] { ++n; });
    for (int empty = 0; empty < 2; ++empty) {
        bool threw = false;
        try {
            pool.post_batch(jobs);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        jobs.clear();  // an empty batch is rejected as well
    }
    CHECK(n == 0);
}

struct ThrowsOnCopy {
    std::atomic<int>* runs;
    bool throws;
    ThrowsOnCopy(std::atomic<int>* r, bool t) : runs(r), throws(t) {}
    ThrowsOnCopy(const ThrowsOnCopy& o) : runs(o.runs), throws(o.throws) {
        if (throws) throw std::runtime_error("copy");
    }
    ThrowsOnCopy(ThrowsOnCopy&&) noexcept = default;
    ThrowsOnCopy& operator=(const ThrowsOnCopy&) = delete;
    ThrowsOnCopy& operator=(ThrowsOnCopy&&) = delete;
    void operator()() const { ++*runs; }
};

void throwing_copy_queues_nothing() {
    std::atomic<int> runs{0};
    ThreadPool pool(1);
    std::vector<ThrowsOnCopy> jobs;
    jobs.reserve(10);
    for (int i = 0; i < 10; ++i) jobs.emplace_back(&runs, i == 7);
    bool threw = false;
    try {
        pool.post_batch(jobs);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    pool.submit([] {}).get();  // one worker, in order: anything queued has run
    CHECK(runs == 0);
}

#if TEST_REPLACES_NEW
// Fail the 1st, 2nd, 3rd... allocation of a call until one call needs no
// more. Whichever allocation fails, nothing may be queued, tasks queued
// earlier must survive, and the pool must stay usable.
void failed_allocation_queues_nothing() {
    std::atomic<int> runs{0};
    int failures = 0;
    for (bool done = false; !done; ) {
        std::atomic<bool> open{false};
        std::atomic<int> before{0};
        ThreadPool pool(1);
        // Hold the worker, so the queue is not empty and does not drain.
        pool.post([&open] { open.wait(false); });
        for (int i = 0; i < 5; ++i) pool.post([&before] { ++before; });
        const std::vector<std::function<void()>> jobs(100, [&runs] { ++runs; });
        allocations_left = failures;
        try {
            pool.post_batch(jobs);
            done = true;
        } catch (const std::bad_alloc&) {
            ++failures;
        }
        allocations_left = -1;
        open = true;
        open.notify_all();
        pool.submit([] {}).get();
        CHECK(before == 5);
        CHECK(runs == (done ? 100 : 0));
    }
    // More than the batch's own vector: some failures were inside the queue.
    CHECK(failures > 2);
    std::cout << "allocation failures tried: " << failures << "\n";
}

// The same for a call made by a task, which WorkStealingPool queues elsewhere.
void failed_allocation_inside_a_task() {
    std::atomic<int> runs{0};
    const std::vector<std::function<void()>> jobs(100, [&runs] { ++runs; });
    int failures = 0;
    for (bool done = false; !done; ) {
        ThreadPool pool(1);
        done = pool.submit([&] {
                       allocations_left = failures;
                       bool ok = true;
                       try {
                           pool.post_batch(jobs);
                       } catch (const std::bad_alloc&) {
                           ok = false;
                       }
                       allocations_left = -1;
                       return ok;
                   }).get();
        pool.shutdown();
        CHECK(runs == (done ? 100 : 0));
        if (!done) ++failures;
    }
    CHECK(failures > 2);
}

// A constructor that fails part-way must send the started workers home.
void failed_allocation_in_the_constructor() {
    int failures = 0;
    for (bool done = false; !done; ) {
        allocations_left = failures;
        try {
            ThreadPool pool(4);
            allocations_left = -1;
            done = true;
            CHECK(pool.submit([] { return 3; }).get() == 3);
        } catch (const std::bad_alloc&) {
            ++failures;
        }
        allocations_left = -1;
    }
    CHECK(failures > 4);  // at least one per thread
}
#else
void failed_allocation_inside_a_task() {}
void failed_allocation_in_the_constructor() {}
void failed_allocation_queues_nothing() {
    std::cout << "failed-allocation test skipped (Clang ThreadSanitizer)\n";
}
#endif  // TEST_REPLACES_NEW

}  // namespace

int main() {
    every_task_runs();
    lvalue_range_is_copied();
    rvalue_range_is_moved();
    a_batch_stays_together();
    wakes_one_worker_per_task();
    range_may_use_the_pool();
    rejected_after_shutdown();
    throwing_copy_queues_nothing();
    failed_allocation_queues_nothing();
    failed_allocation_inside_a_task();
    failed_allocation_in_the_constructor();
    std::cout << "all tests passed\n";
}
