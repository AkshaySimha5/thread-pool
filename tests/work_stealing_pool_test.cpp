// Tests for what WorkStealingPool does differently from ThreadPool: tasks
// that submit tasks, stealing, and shutdown while tasks still create tasks.
// What both pools promise is tested by thread_pool_test, post_batch_test and
// post_terminate_test, which are built once for each pool. A lost wake-up
// hangs these tests; ctest enforces a timeout.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <functional>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

#include "thread_pool/work_stealing_pool.hpp"

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  "    \
                      << #cond << "\n";                                    \
            std::exit(1);                                                  \
        }                                                                  \
    } while (0)

using thread_pool::WorkStealingPool;

namespace {

// A binary tree of tasks; inner nodes post their children in one of three ways.
void spawn(WorkStealingPool& pool, std::atomic<int>& left, int depth) {
    if (depth > 0) {
        const auto child = [&pool, &left, depth] { spawn(pool, left, depth - 1); };
        if (depth % 3 == 0) {
            pool.post(child);
            pool.post(child);
        } else if (depth % 3 == 1) {
            pool.post_batch(std::vector<std::decay_t<decltype(child)>>(2, child));
        } else {
            pool.submit(child);
            pool.submit(child);
        }
    }
    if (left.fetch_sub(1) == 1) left.notify_all();
}

void trees_complete() {
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        std::atomic<int> left{0};
        WorkStealingPool pool(workers);
        for (int round = 0; round < 300; ++round) {
            const int depth = round % 11;
            left = (1 << (depth + 1)) - 1;
            pool.post([&] { spawn(pool, left, depth); });
            for (int v; (v = left.load()) != 0;) left.wait(v);
        }
    }
}

// The destructor starts while the tree is still growing.
void destructor_runs_tasks_created_meanwhile() {
    for (int round = 0; round < 200; ++round) {
        std::atomic<int> left{(1 << 9) - 1};
        {
            WorkStealingPool pool(4);
            pool.post([&] { spawn(pool, left, 8); });
        }
        CHECK(left == 0);
    }
}

// The posting task blocks until its child has run, so another worker must be
// woken to steal it.
void stolen_while_the_owner_is_blocked() {
    constexpr int kRounds = 20000;
    std::vector<std::atomic<int>> child_ran(kRounds);
    std::atomic<int> finished{0};
    WorkStealingPool pool(2);
    for (int i = 0; i < kRounds; ++i) {
        std::atomic<int>& ran = child_ran[static_cast<std::size_t>(i)];
        pool.post([&pool, &ran, &finished] {
            pool.post([&ran] {
                ran = 1;
                ran.notify_one();
            });
            ran.wait(0);
            ++finished;
            finished.notify_one();
        });
        finished.wait(i);
    }
}

// Same for a batch: the poster and its three tasks must all run at once.
void batch_from_a_task_wakes_enough_workers() {
    std::deque<std::latch> latches;  // before the pool: workers may still be leaving one
    WorkStealingPool pool(4);
    for (int round = 0; round < 500; ++round) {
        std::latch& all_running = latches.emplace_back(4);
        pool.submit([&] {
                const auto job = [&all_running] { all_running.arrive_and_wait(); };
                pool.post_batch(std::vector<std::decay_t<decltype(job)>>(3, job));
                all_running.arrive_and_wait();
            }).get();
    }
}

// While draining: outside calls throw, tasks may still submit, and all the
// workers are still there to run what they submit.
void shutdown_keeps_every_worker_until_the_end() {
    for (int round = 0; round < 20; ++round) {
        std::latch all_running(4);
        std::atomic<bool> stopped{false};
        std::atomic<int> value{0};
        WorkStealingPool pool(4);
        pool.post([&] {
            stopped.wait(false);
            // Time for idle workers to leave, if they (wrongly) would.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            for (int i = 0; i < 3; ++i) {
                pool.post([&] {
                    all_running.arrive_and_wait();
                    ++value;
                });
            }
            all_running.arrive_and_wait();
            auto f = pool.submit([] { return 1; });
            value += f.get();
        });
        std::thread observer([&] {
            // Outside calls are accepted until shutdown begins, then throw.
            for (;;) {
                try {
                    pool.post([] {});
                } catch (const std::runtime_error&) {
                    break;
                }
                std::this_thread::yield();
            }
            stopped = true;
            stopped.notify_all();
        });
        pool.shutdown();
        observer.join();
        CHECK(value == 4);
    }
}

// A task that keeps posting itself must not hold up tasks from outside.
void tasks_from_outside_are_not_starved() {
    std::atomic<bool> stop{false};
    std::function<void()> again;  // before the pool: outlives the workers
    WorkStealingPool pool(1);
    again = [&] {
        if (!stop) pool.post(std::ref(again));
    };
    pool.post(std::ref(again));
    for (int i = 0; i < 100; ++i) CHECK(pool.submit([i] { return i; }).get() == i);
    stop = true;
}

// A worker of one pool is an outside thread to another.
void pools_do_not_mix() {
    std::atomic<int> n{0};
    WorkStealingPool a(2), b(2);
    a.submit([&] {
         CHECK(b.submit([&] { return ++n; }).get() == 1);
         b.shutdown();
         bool threw = false;
         try {
             b.post([&n] { ++n; });
         } catch (const std::runtime_error&) {
             threw = true;
         }
         CHECK(threw);
     }).get();
    CHECK(n == 1);
}

}  // namespace

int main() {
    trees_complete();
    destructor_runs_tasks_created_meanwhile();
    stolen_while_the_owner_is_blocked();
    batch_from_a_task_wakes_enough_workers();
    shutdown_keeps_every_worker_until_the_end();
    tasks_from_outside_are_not_starved();
    pools_do_not_mix();
    std::cout << "all tests passed\n";
}
