// Dependency-free test runner (swap for GoogleTest/Catch2 later via FetchContent).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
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

// Built once per pool: CMake defines TEST_POOL for the second program.
#ifndef TEST_POOL
#define TEST_POOL ThreadPool
#endif
using ThreadPool = thread_pool::TEST_POOL;

static int add(int a, int b) { return a + b; }

void returns_value() {
    ThreadPool pool(2);
    CHECK(pool.submit([] { return 42; }).get() == 42);
    CHECK(pool.submit(add, 2, 3).get() == 5);               // free function + args
    CHECK(pool.submit([](std::string s) { return s + "!"; }, std::string("hi")).get() == "hi!");
}

void void_task() {
    ThreadPool pool(2);
    std::atomic<int> n{0};
    pool.submit([&n] { ++n; }).get();
    CHECK(n == 1);
}

void exception_propagates() {
    ThreadPool pool(2);
    auto f = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    bool caught = false;
    try { f.get(); } catch (const std::runtime_error& e) { caught = std::string(e.what()) == "boom"; }
    CHECK(caught);
    // Worker must have survived the throwing task.
    CHECK(pool.submit([] { return 1; }).get() == 1);
}

void move_only_args_and_callable() {
    ThreadPool pool(2);
    auto p = std::make_unique<int>(7);
    CHECK(pool.submit([](std::unique_ptr<int> q) { return *q; }, std::move(p)).get() == 7);
    auto cap = std::make_unique<int>(9);
    CHECK(pool.submit([c = std::move(cap)] { return *c; }).get() == 9);  // move-only callable
}

void many_tasks_all_run() {
    std::atomic<int> n{0};
    {
        ThreadPool pool(4);
        for (int i = 0; i < 10000; ++i) pool.submit([&n] { ++n; });
        // destructor must DRAIN the queue before returning
    }
    CHECK(n == 10000);
}

void concurrent_submitters() {
    ThreadPool pool(4);
    std::atomic<int> n{0};
    std::vector<std::thread> producers;
    for (int t = 0; t < 4; ++t)
        producers.emplace_back([&] { for (int i = 0; i < 1000; ++i) pool.submit([&n] { ++n; }); });
    for (auto& p : producers) p.join();
    // wait for completion via a final task per worker is racy; poll instead
    for (int spins = 0; n < 4000 && spins < 5000; ++spins)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(n == 4000);
}

void shutdown_drains_queued_tasks() {
    // One worker, blocked on a gate, so the other 200 tasks are provably
    // still QUEUED when shutdown() starts.
    std::atomic<int> n{0};
    std::promise<void> gate;
    std::shared_future<void> gate_f = gate.get_future().share();
    ThreadPool pool(1);
    pool.submit([gate_f] { gate_f.wait(); });
    for (int i = 0; i < 200; ++i) pool.submit([&n] { ++n; });

    std::thread opener([&gate] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        gate.set_value();
    });
    pool.shutdown();  // must wait for all 200 queued tasks
    opener.join();
    CHECK(n == 200);
}

void submit_after_shutdown_throws() {
    ThreadPool pool(2);
    pool.shutdown();
    bool threw = false;
    try { pool.submit([] {}); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
}

void shutdown_is_idempotent() {
    std::atomic<int> n{0};
    {
        ThreadPool pool(2);
        pool.submit([&n] { ++n; });
        pool.shutdown();
        pool.shutdown();  // second call is a no-op
    }                     // destructor calls it a third time
    CHECK(n == 1);
}

void futures_valid_after_shutdown() {
    ThreadPool pool(2);
    auto f = pool.submit([] { return 5; });
    pool.shutdown();
    CHECK(f.get() == 5);  // accepted task ran before workers exited
}

// The three stress loops below mirror benchmarks/baseline_pool_test.cpp, so
// ThreadPool is checked at least as hard as the comparison pools. A lost
// wakeup or a missed stop request hangs them; ctest enforces a timeout.

void construct_destroy_loop() {
    // Workers may not have reached their wait yet when stop is requested.
    for (int i = 0; i < 300; ++i) {
        ThreadPool pool(4);
    }
    // Destroy right after a single submit, with sleepers around.
    std::atomic<int> n{0};
    for (int i = 0; i < 200; ++i) {
        ThreadPool pool(2);
        pool.submit([&n] { ++n; });
    }
    CHECK(n == 200);
}

void round_trip_loop() {
    // Submit one task and wait, many times: every task must wake a worker.
    ThreadPool pool(3);
    for (int i = 0; i < 5000; ++i) CHECK(pool.submit([i] { return i; }).get() == i);
}

void bursts_with_pauses() {
    // Workers alternate between busy and asleep.
    ThreadPool pool(4);
    for (int round = 0; round < 200; ++round) {
        std::vector<std::future<int>> fs;
        for (int i = 0; i < 20; ++i) fs.push_back(pool.submit([i] { return i; }));
        for (int i = 0; i < 20; ++i) CHECK(fs[static_cast<std::size_t>(i)].get() == i);
        if (round % 20 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// post(): the same queue and workers as submit(), but no future. Completion
// is observed through shutdown()/the destructor, which drain.

void post_runs_all_tasks() {
    std::atomic<int> n{0};
    {
        ThreadPool pool(4);
        for (int i = 0; i < 10000; ++i) pool.post([&n] { ++n; });
    }  // destructor drains
    CHECK(n == 10000);
}

void post_with_args_and_move_only() {
    std::atomic<int> sum{0};
    ThreadPool pool(2);
    pool.post([&sum](int a, int b) { sum += a + b; }, 2, 3);                      // arguments
    pool.post([&sum](std::unique_ptr<int> p) { sum += *p; }, std::make_unique<int>(7));  // move-only argument
    auto cap = std::make_unique<int>(9);
    pool.post([&sum, c = std::move(cap)] { sum += *c; });                         // move-only callable
    pool.post([] { return 42; });                                                 // result discarded
    pool.shutdown();
    CHECK(sum == 2 + 3 + 7 + 9);
}

void post_one_worker_runs_in_order() {
    // One worker, one FIFO queue: tasks run in submission order.
    std::vector<int> order;
    {
        ThreadPool pool(1);
        for (int i = 0; i < 1000; ++i) pool.post([&order, i] { order.push_back(i); });
    }
    CHECK(order.size() == 1000);
    for (int i = 0; i < 1000; ++i) CHECK(order[static_cast<std::size_t>(i)] == i);
}

void post_after_shutdown_throws() {
    ThreadPool pool(2);
    pool.shutdown();
    bool threw = false;
    try { pool.post([] {}); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
}

void zero_threads_rejected() {
    bool threw = false;
    try { ThreadPool pool(0); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
}

// The pool relies on starting at a cache line (see its data members), so
// the alignment must hold wherever it is created.
void starts_at_a_cache_line() {
    static_assert(alignof(ThreadPool) == 64);
    const auto aligned = [](const ThreadPool& p) {
        return reinterpret_cast<std::uintptr_t>(&p) % 64 == 0;
    };
    ThreadPool on_stack(1);
    CHECK(aligned(on_stack));
    std::vector<std::unique_ptr<ThreadPool>> on_heap;
    for (int i = 0; i < 8; ++i) {
        on_heap.push_back(std::make_unique<ThreadPool>(1));
        CHECK(aligned(*on_heap.back()));
    }
    CHECK(on_heap.back()->submit([] { return 7; }).get() == 7);
}

int main() {
    returns_value();
    starts_at_a_cache_line();
    void_task();
    exception_propagates();
    move_only_args_and_callable();
    many_tasks_all_run();
    concurrent_submitters();
    zero_threads_rejected();
    shutdown_drains_queued_tasks();
    submit_after_shutdown_throws();
    shutdown_is_idempotent();
    futures_valid_after_shutdown();
    construct_destroy_loop();
    round_trip_loop();
    bursts_with_pauses();
    post_runs_all_tasks();
    post_with_args_and_move_only();
    post_one_worker_runs_in_order();
    post_after_shutdown_throws();
    std::cout << "all tests passed\n";
}