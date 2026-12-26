// Tests for what WorkStealingPool does differently from ThreadPool: tasks
// that submit tasks, stealing, and shutdown while tasks still create tasks.
// What both pools promise is tested by thread_pool_test, post_batch_test and
// post_terminate_test, which are built once for each pool. A lost wake-up
// hangs these tests; ctest enforces a timeout.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <functional>
#include <future>
#include <iostream>
#include <latch>
#include <memory>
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

using thread_pool::TaskGroup;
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

// Recursive tasks that need their children's results. With blocking get()
// this hangs as soon as every worker waits; with one worker, at once.
int fib(WorkStealingPool& pool, int n) {
    if (n < 2) return n;
    auto a = pool.submit([&pool, n] { return fib(pool, n - 1); });
    const int b = fib(pool, n - 2);
    pool.wait(a);
    return a.get() + b;
}

void waiting_tasks_do_not_deadlock() {
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        WorkStealingPool pool(workers);
        for (int round = 0; round < 5; ++round) {
            CHECK(pool.submit([&pool] { return fib(pool, 18); }).get() == 2584);
        }
        // Several trees at once, submitted from outside.
        std::vector<std::future<int>> trees;
        for (int i = 0; i < 20; ++i) trees.push_back(pool.submit([&pool] { return fib(pool, 12); }));
        for (auto& t : trees) CHECK(t.get() == 144);
    }
}

// The wake-up for a new task may reach a worker that is sleeping in wait()
// and whose result has just arrived. It goes on with its own task, so it has
// to pass the wake-up on, or the new task stays queued beside a sleeper. Here
// that task is needed for the waiting one to finish, so the test would hang.
void a_wake_up_is_passed_on() {
    constexpr int kRounds = 300;
    std::deque<std::atomic<int>> flags;  // before the pool
    WorkStealingPool pool(4);
    for (int i = 0; i < kRounds; ++i) {
        std::atomic<int>& waiting = flags.emplace_back(0);
        std::atomic<int>& ran = flags.emplace_back(0);
        std::promise<void> promise;
        const std::shared_future<void> result = promise.get_future().share();
        std::vector<std::future<void>> parents;
        for (int k = 0; k < 3; ++k) {  // the fourth worker stays idle
            parents.push_back(pool.submit([&] {
                ++waiting;
                waiting.notify_one();
                pool.wait(result);
                ran.wait(0);
            }));
        }
        for (int v; (v = waiting) != 3;) waiting.wait(v);
        // Vary who falls asleep last.
        std::this_thread::sleep_for(std::chrono::microseconds(100 * (i % 5)));
        promise.set_value();
        pool.post([&ran] {
            ran = 1;
            ran.notify_all();
        });
        for (auto& f : parents) f.get();
    }
}

using Clock = std::chrono::steady_clock;

void spin_for(std::chrono::microseconds d) {
    for (const auto end = Clock::now() + d; Clock::now() < end;) {
    }
}

double median_ms(std::vector<Clock::duration> v) {
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
    return std::chrono::duration<double, std::milli>(v[v.size() / 2]).count();
}

// The child runs on another worker and finishes around the time the parent
// goes to sleep in wait(), which it does after searching for about 0.1 ms.
void wait_wakes_when_the_result_is_ready() {
    constexpr int kRounds = 4000;
    std::deque<std::atomic<int>> flags;  // before the pool
    WorkStealingPool pool(2);
    for (int i = 0; i < kRounds; ++i) {
        std::atomic<int>& s = flags.emplace_back(0);
        CHECK(pool.submit([&pool, &s, i] {
                      auto child = pool.submit([&s, i] {
                          s = 1;
                          s.notify_one();
                          spin_for(std::chrono::microseconds(i % 400));
                          return i;
                      });
                      s.wait(0);  // stolen: the parent has nothing left to run
                      pool.wait(child);
                      return child.get();
                  }).get() == i);
    }
}

// wait() looks again every 10 ms by itself, which would hide a missing
// wake-up. So measure: a parent that has slept for about 2 ms must hear of
// its child's end, or of new work, long before the remaining 8 ms are over.
// The median, because a busy machine can delay single rounds.
void a_sleeping_waiter_is_woken() {
    constexpr int kRounds = 41;
    for (const bool new_work : {false, true}) {
        // Four workers: idle ones sleep too and must not take the only
        // wake-up. Two: only the waiting one can run the new work.
        const std::size_t workers = new_work ? 2 : 4;
        std::vector<Clock::duration> delays;
        std::deque<std::atomic<int>> flags;  // before the pool
        WorkStealingPool pool(workers);
        for (int i = 0; i < kRounds; ++i) {
            std::atomic<int>& stolen = flags.emplace_back(0);
            std::atomic<int>& ran = flags.emplace_back(0);
            delays.push_back(pool.submit([&, new_work] {
                                     auto child = pool.submit([&, new_work] {
                                         stolen = 1;
                                         stolen.notify_one();
                                         spin_for(std::chrono::microseconds(2000));
                                         const auto t0 = Clock::now();
                                         if (new_work) {
                                             pool.post([&ran] {
                                                 ran = 1;
                                                 ran.notify_one();
                                             });
                                             ran.wait(0);
                                             return Clock::now() - t0;
                                         }
                                         return t0.time_since_epoch();
                                     });
                                     stolen.wait(0);
                                     pool.wait(child);
                                     const auto t1 = Clock::now().time_since_epoch();
                                     return new_work ? child.get() : t1 - child.get();
                                 }).get());
        }
        const double ms = median_ms(delays);
        if (ms >= 4) std::cerr << "woken after " << ms << " ms\n";
        CHECK(ms < 4);
    }
}

// Worker B, in wait(), steals and runs the task that worker A waits for. Then
// B's own result is there and B goes on with a long task: A must hear of its
// result first.
void a_helper_announces_what_it_ran() {
    std::vector<Clock::duration> delays;
    std::deque<std::atomic<int>> flags;  // before the pool
    WorkStealingPool pool(2);
    for (int i = 0; i < 41; ++i) {
        std::atomic<int>& b_started = flags.emplace_back(0);
        std::atomic<int>& child_runs = flags.emplace_back(0);
        std::promise<void> b_result;
        auto b_future = b_result.get_future();
        auto a = pool.submit([&] {
            b_started.wait(0);
            auto child = pool.submit([&] {
                child_runs = 1;
                child_runs.notify_one();
                spin_for(std::chrono::microseconds(1000));  // A falls asleep
                b_result.set_value();
                return Clock::now();
            });
            child_runs.wait(0);  // stolen by B
            pool.wait(child);
            return Clock::now() - child.get();
        });
        auto b = pool.submit([&] {
            b_started = 1;
            b_started.notify_one();
            pool.wait(b_future);
            spin_for(std::chrono::microseconds(8000));
        });
        delays.push_back(a.get());
        b.get();
    }
    CHECK(median_ms(delays) < 4);
}

// The child leaves a long task in its worker's queue. That worker takes it
// next, but must announce the child's result first. If the parent still
// searches at that moment, it may take the long task itself, which is allowed
// but says nothing. How long it searches depends on the machine (much longer
// under ThreadSanitizer), so such a round is repeated with a longer child.
void a_result_is_announced_before_the_next_task() {
    std::vector<Clock::duration> delays;
    std::deque<std::atomic<int>> flags;  // before the pool
    WorkStealingPool pool(3);
    auto child_time = std::chrono::microseconds(1000);
    for (int i = 0; i < 100 && delays.size() < 41; ++i) {
        std::atomic<int>& stolen = flags.emplace_back(0);
        std::atomic<int>& ran = flags.emplace_back(0);
        std::thread::id parent_thread, long_thread;
        const auto delay = pool.submit([&] {
                                   parent_thread = std::this_thread::get_id();
                                   auto child = pool.submit([&] {
                                       stolen = 1;
                                       stolen.notify_one();
                                       spin_for(child_time);
                                       pool.post([&] {
                                           long_thread = std::this_thread::get_id();
                                           spin_for(std::chrono::microseconds(8000));
                                           ran = 1;
                                           ran.notify_one();
                                       });
                                       return Clock::now();
                                   });
                                   stolen.wait(0);
                                   pool.wait(child);
                                   return Clock::now() - child.get();
                               }).get();
        ran.wait(0);
        if (long_thread != parent_thread) {
            delays.push_back(delay);
        } else if (child_time < std::chrono::microseconds(8000)) {
            child_time *= 2;
        }
    }
    if (delays.size() < 21) return;  // too slow a machine for this test
    const double ms = median_ms(delays);
    if (ms >= 4) std::cerr << "announced after " << ms << " ms\n";
    CHECK(ms < 4);
}

// The only worker waits for something that a task from outside provides.
void a_waiter_runs_tasks_from_outside() {
    WorkStealingPool pool(1);
    std::promise<int> promise;
    auto promised = promise.get_future();
    std::atomic<int> waiting{0};
    auto parent = pool.submit([&] {
        waiting = 1;
        waiting.notify_one();
        pool.wait(promised);
        return promised.get();
    });
    waiting.wait(0);
    pool.post([&promise] { promise.set_value(6); });
    CHECK(parent.get() == 6);
}

// All workers sleep, but one of them in wait(): the pool is not finished,
// and the task may still need every worker.
void shutdown_does_not_end_during_a_wait() {
    std::latch all_running(4);
    std::promise<void> promise;
    auto promised = promise.get_future();
    WorkStealingPool pool(4);
    pool.post([&] {
        pool.wait(promised);
        for (int i = 0; i < 3; ++i) pool.post([&] { all_running.arrive_and_wait(); });
        all_running.arrive_and_wait();
    });
    std::thread setter([&promise] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        promise.set_value();
    });
    pool.shutdown();
    setter.join();
}

void wait_in_other_places() {
    // Outside the pool, and from another pool's worker: a plain wait.
    WorkStealingPool pool(2), other(1);
    auto f = pool.submit([] { return 1; });
    pool.wait(f);
    CHECK(f.get() == 1);
    CHECK(other.submit([&pool] {
                   auto g = pool.submit([] { return 2; });
                   pool.wait(g);
                   return g.get();
               }).get() == 2);

    pool.submit([&pool] {
            // An exception stays in the future until get().
            auto bad = pool.submit([]() -> int { throw std::runtime_error("boom"); });
            pool.wait(bad);
            bool caught = false;
            try {
                bad.get();
            } catch (const std::runtime_error&) {
                caught = true;
            }
            CHECK(caught);
            // shared_future, an already finished one, and futures that no
            // submit() of this pool will announce.
            const std::shared_future<int> shared = pool.submit([] { return 3; }).share();
            pool.wait(shared);
            pool.wait(shared);
            CHECK(shared.get() == 3);
            auto promise = std::make_shared<std::promise<int>>();
            auto promised = promise->get_future();
            pool.post([promise] { promise->set_value(4); });
            pool.wait(promised);
            CHECK(promised.get() == 4);
            auto deferred = std::async(std::launch::deferred, [] { return 5; });
            pool.wait(deferred);
            CHECK(deferred.get() == 5);
        }).get();
}

// Shutdown begins while tasks sleep in wait(): the pool must not count them
// as finished.
void shutdown_while_waiting() {
    for (int round = 0; round < 200; ++round) {
        std::future<int> result;
        {
            WorkStealingPool pool(4);
            result = pool.submit([&pool, round] {
                auto child = pool.submit([&pool, round] {
                    if (round % 4 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    return fib(pool, 8);
                });
                pool.wait(child);
                return child.get();
            });
        }
        CHECK(result.get() == 21);
    }
}

int group_fib(WorkStealingPool& pool, int n) {
    if (n < 2) return n;
    int a = 0;
    TaskGroup group(pool);
    group.run([&pool, &a, n] { a = group_fib(pool, n - 1); });
    const int b = group_fib(pool, n - 2);
    group.wait();
    return a + b;
}

void groups_do_not_deadlock() {
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        WorkStealingPool pool(workers);
        for (int round = 0; round < 20; ++round) {
            CHECK(pool.submit([&pool] { return group_fib(pool, 18); }).get() == 2584);
        }
        CHECK(group_fib(pool, 14) == 377);  // the first group from outside
    }
}

// The waiting thread is not a worker. It has no regular second look, so a
// missed wake-up hangs. The tasks end around the time it falls asleep, or
// long after.
void groups_from_outside() {
    WorkStealingPool pool(3);
    WorkStealingPool other(1);
    int done = 0;  // not atomic: wait() must also make the writes visible
    for (int i = 0; i < 20000; ++i) {
        TaskGroup group(pool);
        group.run([&done, i] {
            if (i % 100 == 0) spin_for(std::chrono::microseconds(i % 1000));
            ++done;
        });
        group.wait();
        CHECK(done == i + 1);
    }
    // Two threads wait at the same time, each for its own group; one of them
    // is a worker of another pool.
    const auto wait_often = [&pool] {
        std::atomic<int> count{0};
        for (int i = 0; i < 2000; ++i) {
            TaskGroup group(pool);
            for (int k = 0; k < 4; ++k) group.run([&count] { ++count; });
            group.wait();
            CHECK(count == 4 * (i + 1));
        }
    };
    auto there = other.submit(wait_often);
    wait_often();
    there.get();
}

// Work that arrives while threads from outside sleep in wait() must wake a
// worker, not one of them. Four such threads and one idle worker, so that a
// wake-up sent to the wrong place most likely misses the worker.
void outside_waiters_take_no_wake_ups() {
    constexpr int kWaiting = 4;
    std::deque<std::atomic<int>> flags;  // before the pool
    WorkStealingPool pool(kWaiting + 1);
    for (int i = 0; i < 50; ++i) {
        std::atomic<int>& go = flags.emplace_back(0);
        std::vector<std::thread> threads;
        for (int k = 0; k < kWaiting; ++k) {
            threads.emplace_back([&pool, &go] {
                TaskGroup group(pool);
                group.run([&go] { go.wait(0); });  // blocks a worker
                group.wait();
            });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        pool.post([&go] {
            go = 1;
            go.notify_all();
        });
        for (auto& t : threads) t.join();
    }
}

// The worker must announce the group's end before it goes on with a long task
// from the shared queue.
void an_outside_waiter_is_told_at_once() {
    std::vector<Clock::duration> delays;
    WorkStealingPool pool(1);
    for (int i = 0; i < 41; ++i) {
        Clock::time_point end;
        TaskGroup group(pool);
        group.run([&end] {
            spin_for(std::chrono::microseconds(1000));
            end = Clock::now();
        });
        pool.post([] { spin_for(std::chrono::microseconds(8000)); });
        group.wait();
        delays.push_back(Clock::now() - end);
    }
    const double ms = median_ms(delays);
    if (ms >= 4) std::cerr << "told after " << ms << " ms\n";
    CHECK(ms < 4);
}

void group_exceptions() {
    WorkStealingPool pool(2);
    const auto check = [&pool] {
        std::atomic<int> ran{0};
        TaskGroup group(pool);
        for (int round = 0; round < 2; ++round) {  // usable again after wait()
            for (int i = 0; i < 10; ++i) {
                group.run([&ran, i] {
                    ++ran;
                    if (i % 2 == 1) throw std::runtime_error("boom");
                });
            }
            bool caught = false;
            try {
                group.wait();
            } catch (const std::runtime_error&) {
                caught = true;
            }
            CHECK(caught);
            CHECK(ran == 10 * (round + 1));
            group.wait();  // reported once
        }
        // The destructor waits when an exception skips wait(), and drops the
        // task's own exception.
        std::atomic<bool> finished{false};
        try {
            TaskGroup skipped(pool);
            skipped.run([&finished] {
                spin_for(std::chrono::microseconds(500));
                finished = true;
                throw std::logic_error("dropped");
            });
            throw std::runtime_error("own half failed");
        } catch (const std::runtime_error&) {
            CHECK(finished);
        }
    };
    check();
    pool.submit(check).get();
}

void group_callables() {
    WorkStealingPool pool(2);
    const auto check = [&pool] {
        for (int i = 0; i < 2000; ++i) {
            // Destroyed before wait() returns. `held` is const, so the
            // lambda's copy of it cannot be moved, only copied.
            const auto held = std::make_shared<int>(i);
            auto moved = std::make_unique<int>(i);
            std::atomic<int> sum{0};
            TaskGroup group(pool);
            group.run([held, &sum] { sum += *held; });
            group.run([m = std::move(moved), &sum] { sum += *m; });  // move-only
            group.wait();
            CHECK(sum == 2 * i);
            CHECK(held.use_count() == 1);
        }
        // The same for a callable that takes long to destroy.
        struct Slow {
            explicit Slow(std::atomic<int>& a) : alive(&a) { ++a; }
            Slow(const Slow& other) : alive(other.alive) { ++*alive; }
            Slow& operator=(const Slow&) = delete;
            ~Slow() {
                spin_for(std::chrono::microseconds(200));
                --*alive;
            }
            void operator()() const {}
            std::atomic<int>* alive;
        };
        for (int i = 0; i < 20; ++i) {
            std::atomic<int> alive{0};
            TaskGroup slow(pool);
            slow.run(Slow(alive));
            slow.wait();
            CHECK(alive == 0);
        }
        // Tasks add to the group they belong to.
        std::atomic<int> count{0};
        TaskGroup group(pool);
        for (int i = 0; i < 50; ++i) {
            group.run([&group, &count] {
                for (int k = 0; k < 20; ++k) group.run([&count] { ++count; });
            });
        }
        group.wait();
        CHECK(count == 1000);
    };
    check();
    pool.submit(check).get();
}

void group_after_shutdown() {
    WorkStealingPool pool(1);
    TaskGroup group(pool);
    pool.shutdown();
    bool threw = false;
    try {
        group.run([] {});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    group.wait();  // nothing was queued
}

// Shutdown begins while a thread waits for a group whose tasks create more.
void shutdown_while_a_group_waits() {
    for (int round = 0; round < 200; ++round) {
        int result = 0;
        WorkStealingPool pool(4);
        TaskGroup group(pool);
        group.run([&] {
            if (round % 4 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            result = group_fib(pool, 8);
        });
        std::thread waiter([&] {
            group.wait();
            CHECK(result == 21);
        });
        pool.shutdown();
        waiter.join();
    }
}

}  // namespace

int main() {
    groups_do_not_deadlock();
    groups_from_outside();
    outside_waiters_take_no_wake_ups();
    an_outside_waiter_is_told_at_once();
    group_exceptions();
    group_callables();
    group_after_shutdown();
    shutdown_while_a_group_waits();
    waiting_tasks_do_not_deadlock();
    wait_wakes_when_the_result_is_ready();
    a_wake_up_is_passed_on();
    a_sleeping_waiter_is_woken();
    a_helper_announces_what_it_ran();
    a_result_is_announced_before_the_next_task();
    a_waiter_runs_tasks_from_outside();
    shutdown_does_not_end_during_a_wait();
    wait_in_other_places();
    shutdown_while_waiting();
    trees_complete();
    destructor_runs_tasks_created_meanwhile();
    stolen_while_the_owner_is_blocked();
    batch_from_a_task_wakes_enough_workers();
    shutdown_keeps_every_worker_until_the_end();
    tasks_from_outside_are_not_starved();
    pools_do_not_mix();
    std::cout << "all tests passed\n";
}
