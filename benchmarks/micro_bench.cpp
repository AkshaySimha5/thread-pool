// Micro-benchmarks: scheduling overhead of the pool itself, using EMPTY tasks
// so the measured cost is queueing + wake-up + type erasure + future plumbing,
// not useful work.
//
// IMPORTANT: every benchmark uses UseRealTime(). Work happens on worker
// threads, so the default (CPU time of the benchmark thread) would be
// meaningless. Build with -DCMAKE_BUILD_TYPE=Release (or --config Release).
#include <benchmark/benchmark.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <mutex>
#include <memory>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <vector>

#include "baseline_pool.hpp"
#include "pinning.hpp"
#include "placement.hpp"
#include "steal_pool.hpp"
#include "thread_pool/thread_pool.hpp"
#include "thread_pool/work_stealing_pool.hpp"

namespace {

constexpr int kBatch = 10'000;  // tasks submitted per benchmark iteration

// 1, 2, 4, ... up to hardware_concurrency (always includes hw itself).
void ThreadArgs(benchmark::internal::Benchmark* b) {
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    for (unsigned t = 1; t < hw; t *= 2) b->Arg(t);
    b->Arg(hw);
}

// Throughput, completion tracked with a shared counter instead of futures.
//   kPost = false (BM_Throughput_Counter): submit() and discard the future, so
//           the packaged_task and its shared state are still built.
//   kPost = true  (BM_Throughput_Post):    post(), no future at all.
// Everything else is identical, so the gap between the two is the cost of
// the future. Reports submit_share (and notify_share where available), as
// BM_Throughput_Futures does.
//
// With BENCH_PIN=same or cross (Windows only, see pinning.hpp) the
// submitting thread and the pool's workers are pinned to fixed cores for
// the duration of the benchmark; the label then shows the layout.
//
// Since Stage 15 every benchmark builds its pool through Placed (see
// placement.hpp), at a fixed position within a cache line.
//
// kBurst > 0 (BM_Throughput_Post_AfterBurst): before the timed part the
// queue is filled once with kBurst tasks while the workers are blocked, then
// drained. This shows whether a queue that has grown stays slower.
template <typename Pool, bool kPost, int kBurst = 0>
void throughput_counter(benchmark::State& state) {
    using clock = std::chrono::steady_clock;
    // Declared BEFORE the pool, so it outlives the workers: the last task may
    // still be inside notify_one() after the benchmark thread has seen 0.
    std::atomic<int> remaining{0};
    const auto workers = static_cast<std::size_t>(state.range(0));
    const auto pin_mode = bench::pin::mode_from_env();
    const auto threads_before = bench::pin::thread_ids();
    bench::Placed<Pool> placed(workers);
    Pool& pool = placed.pool;
    // After the pool, so it is destroyed first: the submitting thread's own
    // affinity is restored before the next benchmark.
    bench::pin::Pinning pinning(pin_mode, threads_before, workers);
    if (!pinning.error().empty()) {
        state.SkipWithError(pinning.error());
        return;
    }
    if (pin_mode != bench::pin::Mode::none) state.SetLabel(bench::pin::name(pin_mode));
    const auto task = [&remaining] {
        if (remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) remaining.notify_one();
    };
    // post() wraps the task in a lambda of the same size; the 16-byte Task
    // of Stage 13 must store it inline, or it would measure a heap Task.
    static_assert(bench::Task16::stores_inline<decltype(task)>);
    if constexpr (kBurst > 0) {
        std::atomic<bool> open{false};
        const int blocked = static_cast<int>(workers);
        remaining.store(blocked + kBurst, std::memory_order_relaxed);
        for (int i = 0; i < blocked; ++i) {
            pool.post([&open, &task] {
                open.wait(false);
                task();
            });
        }
        for (int i = 0; i < kBurst; ++i) pool.post(task);
        open.store(true);
        open.notify_all();
        for (int v; (v = remaining.load(std::memory_order_acquire)) != 0;) remaining.wait(v);
    }
    clock::duration submit_time{}, total_time{};
    for (auto _ : state) {
        remaining.store(kBatch, std::memory_order_relaxed);
        const auto t0 = clock::now();
        for (int i = 0; i < kBatch; ++i) {
            if constexpr (kPost) {
                pool.post(task);
            } else {
                pool.submit(task);
            }
        }
        const auto t1 = clock::now();
        for (int v; (v = remaining.load(std::memory_order_acquire)) != 0;) remaining.wait(v);
        const auto t2 = clock::now();
        submit_time += t1 - t0;
        total_time += t2 - t0;
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
    if (total_time.count() > 0) {
        state.counters["submit_share"] =
            static_cast<double>(submit_time.count()) / static_cast<double>(total_time.count());
    }
    if constexpr (requires { pool.notify_count(); }) {
        if (pool.submit_count() > 0) {
            state.counters["notify_share"] =
                static_cast<double>(pool.notify_count()) / static_cast<double>(pool.submit_count());
        }
    }
}

template <typename Pool>
void BM_Throughput_Counter(benchmark::State& state) { throughput_counter<Pool, false>(state); }

template <typename Pool>
void BM_Throughput_Post(benchmark::State& state) { throughput_counter<Pool, true>(state); }

template <typename Pool>
void BM_Throughput_Post_AfterBurst(benchmark::State& state) { throughput_counter<Pool, true, 1'000'000>(state); }

// BM_Throughput_Post with the batch's kBatch tasks posted through
// post_batch, range(1) at a time (Stage 16). Each call copies the callables
// from a vector that is built once. Compare with BM_Throughput_Post, which
// calls post() for each task.
void BM_Throughput_PostBatch(benchmark::State& state) {
    using clock = std::chrono::steady_clock;
    std::atomic<int> remaining{0};
    const auto workers = static_cast<std::size_t>(state.range(0));
    const int size = static_cast<int>(state.range(1));
    const auto pin_mode = bench::pin::mode_from_env();
    const auto threads_before = bench::pin::thread_ids();
    thread_pool::ThreadPool pool(workers);
    bench::pin::Pinning pinning(pin_mode, threads_before, workers);
    if (!pinning.error().empty()) {
        state.SkipWithError(pinning.error());
        return;
    }
    if (pin_mode != bench::pin::Mode::none) state.SetLabel(bench::pin::name(pin_mode));
    const auto task = [&remaining] {
        if (remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) remaining.notify_one();
    };
    const std::vector<std::remove_const_t<decltype(task)>> tasks(static_cast<std::size_t>(size), task);
    clock::duration submit_time{}, total_time{};
    for (auto _ : state) {
        remaining.store(kBatch, std::memory_order_relaxed);
        const auto t0 = clock::now();
        for (int i = 0; i < kBatch; i += size) pool.post_batch(tasks);
        const auto t1 = clock::now();
        for (int v; (v = remaining.load(std::memory_order_acquire)) != 0;) remaining.wait(v);
        const auto t2 = clock::now();
        submit_time += t1 - t0;
        total_time += t2 - t0;
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
    if (total_time.count() > 0) {
        state.counters["submit_share"] =
            static_cast<double>(submit_time.count()) / static_cast<double>(total_time.count());
    }
}

// Tasks that create tasks (Stage 18): one task is posted from outside, every
// inner node of a binary tree posts its two children, and a node is complete
// when both children are (a fork-join tree without blocking, so that it runs
// on every pool). Empty nodes: only the scheduling is measured. The nodes'
// counters are allocated once; each task captures a pointer and an index.
constexpr std::uint32_t kTreeNodes = (1u << 14) - 1;

// kSubmit: the same with submit(), the futures discarded (Stage 20).
template <typename Pool, bool kSubmit = false>
struct ForkJoin {
    Pool* pool = nullptr;
    std::unique_ptr<std::atomic<int>[]> open{new std::atomic<int>[kTreeNodes]};  // children not complete
    std::atomic<bool> done{false};

    void run(std::uint32_t i) {
        const std::uint32_t left = 2 * i + 1;
        if (left < kTreeNodes) {
            open[i].store(2, std::memory_order_relaxed);
            if constexpr (kSubmit) {
                pool->submit([this, left] { run(left); });
                pool->submit([this, left] { run(left + 1); });
            } else {
                pool->post([this, left] { run(left); });
                pool->post([this, left] { run(left + 1); });
            }
            return;
        }
        // A leaf: report upwards while this was the last child.
        while (i != 0) {
            i = (i - 1) / 2;
            if (open[i].fetch_sub(1, std::memory_order_acq_rel) != 1) return;
        }
        done.store(true, std::memory_order_release);
        done.notify_one();
    }
};

template <typename Pool, bool kSubmit = false>
void fork_join(benchmark::State& state) {
    ForkJoin<Pool, kSubmit> tree;  // before the pool: it outlives the workers
    const auto workers = static_cast<std::size_t>(state.range(0));
    const auto pin_mode = bench::pin::mode_from_env();
    const auto threads_before = bench::pin::thread_ids();
    bench::Placed<Pool> placed(workers);
    tree.pool = &placed.pool;
    bench::pin::Pinning pinning(pin_mode, threads_before, workers);
    if (!pinning.error().empty()) {
        state.SkipWithError(pinning.error());
        return;
    }
    if (pin_mode != bench::pin::Mode::none) state.SetLabel(bench::pin::name(pin_mode));
    for (auto _ : state) {
        tree.done.store(false, std::memory_order_relaxed);
        placed.pool.post([&tree] { tree.run(0); });
        tree.done.wait(false, std::memory_order_acquire);
    }
    state.SetItemsProcessed(state.iterations() * kTreeNodes);
}

template <typename Pool>
void BM_ForkJoin(benchmark::State& state) {
    fork_join<Pool>(state);
}

template <typename Pool>
void BM_ForkJoin_Submit(benchmark::State& state) {
    fork_join<Pool, true>(state);
}

// The sizes divide kBatch.
void BatchArgs(benchmark::internal::Benchmark* b) {
    for (const int workers : {1, 2, 4, 8, 24}) {
        for (const int size : {1, 10, 100, 1000, 10000}) b->Args({workers, size});
    }
}

// Throughput, collecting and waiting on every future (what a typical user does).
//
// Extra counters (diagnostics, see README "Next experiments"):
//   submit_share  fraction of the wall time spent in the submit loop, versus
//                 waiting for the futures. Close to 1 means the producer is the
//                 bottleneck (the workers keep up with whatever it submits).
//   notify_share  pools that can skip notify only: fraction of submits that
//                 called notify_one().
template <typename Pool>
void BM_Throughput_Futures(benchmark::State& state) {
    using clock = std::chrono::steady_clock;
    bench::Placed<Pool> placed(static_cast<std::size_t>(state.range(0)));
    Pool& pool = placed.pool;
    std::vector<std::future<void>> futs;
    futs.reserve(kBatch);
    clock::duration submit_time{}, total_time{};
    for (auto _ : state) {
        futs.clear();
        const auto t0 = clock::now();
        for (int i = 0; i < kBatch; ++i) futs.push_back(pool.submit([] {}));
        const auto t1 = clock::now();
        for (auto& f : futs) f.get();
        const auto t2 = clock::now();
        submit_time += t1 - t0;
        total_time += t2 - t0;
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
    if (total_time.count() > 0) {
        state.counters["submit_share"] =
            static_cast<double>(submit_time.count()) / static_cast<double>(total_time.count());
    }
    if constexpr (requires { pool.notify_count(); }) {
        if (pool.submit_count() > 0) {
            state.counters["notify_share"] =
                static_cast<double>(pool.notify_count()) / static_cast<double>(pool.submit_count());
        }
    }
}

// Round trip on an otherwise IDLE pool: submit one empty task, wait for it.
// Dominated by waking a sleeping worker (OS wake-up + scheduler latency), so
// it is the number most sensitive to the condition-variable implementation.
template <typename Pool>
void BM_RoundTrip_Idle(benchmark::State& state) {
    bench::Placed<Pool> placed(static_cast<std::size_t>(state.range(0)));
    Pool& pool = placed.pool;
    for (auto _ : state) pool.submit([] {}).get();
}

// Why pools exist: cost of creating and joining an OS thread per task.
void BM_ThreadPerTask(benchmark::State& state) {
    for (auto _ : state) {
        std::thread t([] {});
        t.join();
    }
}

// Single condition-variable operations, one thread, no contention: what each
// call costs by itself. These are lower bounds; in a pool the same atomics and
// mutexes are shared between threads and cost more.

// notify_one() with nobody waiting: the producer's per-task notify when all
// workers are busy. condition_variable_any also locks its internal mutex here.
template <typename Cv>
void BM_Notify_NoWaiter(benchmark::State& state) {
    Cv cv;
    for (auto _ : state) cv.notify_one();
}

// wait(lock, pred) with pred already true: never sleeps, so this is what a
// worker pays per task when work is waiting (the queue mutex is held).
template <typename Cv>
void BM_Wait_Ready(benchmark::State& state) {
    std::mutex m;
    Cv cv;
    std::unique_lock<std::mutex> lock(m);
    bool ready = true;
    for (auto _ : state) {
        benchmark::DoNotOptimize(ready);
        cv.wait(lock, [&] { return ready; });
    }
}

// The same through condition_variable_any::wait(lock, stop_token, pred), as
// ThreadPool called it before Stage 7: the token is passed by value and the call
// registers and removes a stop_callback even though it never sleeps.
void BM_Wait_Ready_Token(benchmark::State& state) {
    std::mutex m;
    std::condition_variable_any cv;
    std::stop_source source;
    std::stop_token token = source.get_token();
    std::unique_lock<std::mutex> lock(m);
    bool ready = true;
    for (auto _ : state) {
        benchmark::DoNotOptimize(ready);
        benchmark::DoNotOptimize(cv.wait(lock, token, [&] { return ready; }));
    }
}

}  // namespace

using thread_pool::ThreadPool;
using thread_pool::WorkStealingPool;
using bench::CvPool;
using bench::StopCbPool;
using bench::SkipNotifyPool;
using bench::SpinPool;
using bench::AnyCbPool;
using bench::AnyTokenPool;
using bench::AnyTokenGuardPool;
using bench::OutsidePool;
using bench::CheckPool;
using bench::CallPool;
using bench::ReplicaPool;
using bench::HeapTaskPool;
using bench::HeapOutsidePool;
using bench::RingPool;
using bench::HeapRingPool;
using bench::Small16Pool;
using bench::Ring16Pool;
using bench::StealPool;
using Cv = std::condition_variable;
using CvAny = std::condition_variable_any;

BENCHMARK_TEMPLATE(BM_Throughput_Counter, ThreadPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, CvPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, StopCbPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, SkipNotifyPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, SpinPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, ThreadPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, CvPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, StopCbPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, SkipNotifyPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, SpinPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Futures, ThreadPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Futures, CvPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Futures, StopCbPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Futures, SkipNotifyPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Futures, SpinPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_RoundTrip_Idle, ThreadPool)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK_TEMPLATE(BM_RoundTrip_Idle, CvPool)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK_TEMPLATE(BM_RoundTrip_Idle, StopCbPool)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK_TEMPLATE(BM_RoundTrip_Idle, SkipNotifyPool)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK_TEMPLATE(BM_RoundTrip_Idle, SpinPool)->Arg(1)->Arg(4)->UseRealTime();
BENCHMARK(BM_ThreadPerTask)->UseRealTime();
// Stage 5: where ThreadPool's extra cost comes from (see AnyCvPool).
BENCHMARK_TEMPLATE(BM_Throughput_Post, AnyCbPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, AnyTokenPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Notify_NoWaiter, Cv)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Notify_NoWaiter, CvAny)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Wait_Ready, Cv)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Wait_Ready, CvAny)->UseRealTime();
BENCHMARK(BM_Wait_Ready_Token)->UseRealTime();
// Stage 6: the guarded stop-token wait, a candidate fix for ThreadPool.
BENCHMARK_TEMPLATE(BM_Throughput_Post, AnyTokenGuardPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 7: the old ThreadPool mechanism as a same-run reference for submit.
BENCHMARK_TEMPLATE(BM_Throughput_Counter, AnyTokenPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 8: ThreadPool's remaining differences from StopCbPool (see StepPool).
BENCHMARK_TEMPLATE(BM_Throughput_Post, OutsidePool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, CheckPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, CallPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, ReplicaPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 9: ReplicaPool (ThreadPool's submit path before Stage 9) as a
// same-run reference for submit.
BENCHMARK_TEMPLATE(BM_Throughput_Counter, ReplicaPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 10: the small-buffer Task against the heap-only Task (HeapTask), and
// whether building the Task outside the lock still costs without the heap.
BENCHMARK_TEMPLATE(BM_Throughput_Post, HeapTaskPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, HeapOutsidePool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, RingPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, HeapRingPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, Small16Pool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, Ring16Pool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, HeapTaskPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 15: the ring queue for submit, and both queues after a large burst.
BENCHMARK_TEMPLATE(BM_Throughput_Counter, RingPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post_AfterBurst, StopCbPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post_AfterBurst, RingPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 16: post_batch.
BENCHMARK(BM_Throughput_PostBatch)->Apply(BatchArgs)->UseRealTime();
// Stage 18: work stealing.
BENCHMARK_TEMPLATE(BM_ForkJoin, ThreadPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_ForkJoin, StopCbPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_ForkJoin, StealPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, StealPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, StealPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 19: the library's version of StealPool.
BENCHMARK_TEMPLATE(BM_ForkJoin, WorkStealingPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Post, WorkStealingPool)->Apply(ThreadArgs)->UseRealTime();
// Stage 20: what wait() adds to submit().
BENCHMARK_TEMPLATE(BM_ForkJoin_Submit, WorkStealingPool)->Apply(ThreadArgs)->UseRealTime();
BENCHMARK_TEMPLATE(BM_Throughput_Counter, WorkStealingPool)->Apply(ThreadArgs)->UseRealTime();

BENCHMARK_MAIN();