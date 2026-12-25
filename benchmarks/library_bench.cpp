// Stage 21: ThreadPool and WorkStealingPool against established libraries:
// oneTBB, Taskflow, BS::thread_pool and Asio. Built only with
// -DTHREAD_POOL_BUILD_LIBRARY_BENCHMARK=ON (see docs/build.md).
//
//   BM_Outside/<workers>        one thread submits 10,000 empty tasks
//   BM_Futures/<workers>        the same, with a future per task
//   BM_TreePost/<workers>       tasks create two tasks each, nobody waits
//   BM_TreeWait/<workers>       tasks create one task, do the other half
//                               themselves and wait for the first
//   BM_Sort/<elements>/<workers>  merge sort written like BM_TreeWait
//
// Every library runs the same benchmark code and only an adapter differs. An
// adapter uses the calls that the library's documentation gives for the job:
//
//   post     from outside: post (ours), detach_task (BS), silent_async
//            (Taskflow), task_arena::enqueue (oneTBB), asio::post (Asio)
//   spawn    from a task: the same, but task_group::run for oneTBB, whose
//            enqueue does not use the worker's own queue. AsioDefer uses
//            asio::defer, which marks the task as a continuation
//   fork     run one function as a task, one here, wait for the task (not
//            offered by ThreadPool, BS::thread_pool and Asio)
//
// Each has <workers> threads that run tasks, besides the benchmark's thread,
// which only submits and waits. The exception is TbbMainHelps: a oneTBB
// task_group used from outside, where the waiting thread runs tasks too.
//
// BENCH_PIN=same or cross pins the threads (see pinning.hpp).
#include <asio/defer.hpp>  // before anything that includes windows.h
#include <asio/post.hpp>
#include <asio/thread_pool.hpp>
#include <asio/use_future.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <BS_thread_pool.hpp>
#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/task_arena.h>
#include <oneapi/tbb/task_group.h>
#include <taskflow/taskflow.hpp>

#include "pinning.hpp"
#include "thread_pool/thread_pool.hpp"
#include "thread_pool/work_stealing_pool.hpp"

namespace {

// --- Adapters -------------------------------------------------------------

struct Ours {
    explicit Ours(std::size_t workers) : pool(workers) {}
    template <typename F> void post(F f) { pool.post(std::move(f)); }
    template <typename F> void spawn(F f) { pool.post(std::move(f)); }
    template <typename F> std::future<void> async(F f) { return pool.submit(std::move(f)); }
    thread_pool::ThreadPool pool;
};

struct OursStealing {
    explicit OursStealing(std::size_t workers) : pool(workers) {}
    template <typename F> void post(F f) { pool.post(std::move(f)); }
    template <typename F> void spawn(F f) { pool.post(std::move(f)); }
    template <typename F> std::future<void> async(F f) { return pool.submit(std::move(f)); }
    template <typename F, typename G>
    void fork(F as_task, G here) {
        auto done = pool.submit(std::move(as_task));
        here();
        pool.wait(done);
        done.get();
    }
    thread_pool::WorkStealingPool pool;
};

// The same with a TaskGroup instead of submit() and wait() (Stage 22).
struct OursGroup : OursStealing {
    using OursStealing::OursStealing;
    template <typename F, typename G>
    void fork(F as_task, G here) {
        thread_pool::TaskGroup group(pool);
        group.run(std::move(as_task));
        here();
        group.wait();
    }
};

struct Bs {
    explicit Bs(std::size_t workers) : pool(workers) {}
    template <typename F> void post(F f) { pool.detach_task(std::move(f)); }
    template <typename F> void spawn(F f) { pool.detach_task(std::move(f)); }
    template <typename F> std::future<void> async(F f) { return pool.submit_task(std::move(f)); }
    BS::light_thread_pool pool;
};

template <bool kDefer>
struct AsioBase {
    explicit AsioBase(std::size_t workers) : pool(workers) {}
    ~AsioBase() { pool.join(); }
    AsioBase(const AsioBase&) = delete;
    AsioBase& operator=(const AsioBase&) = delete;
    template <typename F> void post(F f) { asio::post(pool, std::move(f)); }
    template <typename F> void spawn(F f) {
        if constexpr (kDefer) {
            asio::defer(pool, std::move(f));
        } else {
            asio::post(pool, std::move(f));
        }
    }
    template <typename F> std::future<void> async(F f) { return asio::post(pool, asio::use_future(std::move(f))); }
    asio::thread_pool pool;
};
using Asio = AsioBase<false>;
using AsioDefer = AsioBase<true>;

struct Taskflow {
    explicit Taskflow(std::size_t workers) : executor(workers) {}
    ~Taskflow() { executor.wait_for_all(); }
    Taskflow(const Taskflow&) = delete;
    Taskflow& operator=(const Taskflow&) = delete;
    template <typename F> void post(F f) { executor.silent_async(std::move(f)); }
    template <typename F> void spawn(F f) { executor.silent_async(std::move(f)); }
    template <typename F> auto async(F f) { return executor.async(std::move(f)); }
    template <typename F, typename G>
    void fork(F as_task, G here) {
        tf::TaskGroup group = executor.task_group();
        group.silent_async(std::move(as_task));
        here();
        group.corun();
    }
    tf::Executor executor;
};

// oneTBB starts its threads when they are first needed and keeps them for the
// whole process. The constructor waits until all of them have run a task, and
// the destructor ends them, so that each benchmark has exactly its own.
template <bool kMainHelps>
struct TbbBase {
    explicit TbbBase(std::size_t workers)
        : limit(tbb::global_control::max_allowed_parallelism, workers + 1),
          arena(std::make_unique<tbb::task_arena>(static_cast<int>(workers) + (kMainHelps ? 1 : 0),
                                                  kMainHelps ? 1u : 0u)),
          group(std::make_unique<tbb::task_group>()) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        const auto all = static_cast<int>(workers);
        const auto here = std::make_shared<std::atomic<int>>(0);
        const auto left = std::make_shared<std::atomic<int>>(0);
        for (int i = 0; i < all; ++i) {
            arena->enqueue([=] {
                ++*here;
                while (*here < all && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                ++*left;
            });
        }
        while (*left < all) std::this_thread::yield();
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("oneTBB: too few workers");
    }
    ~TbbBase() {
        arena->execute([this] { group->wait(); });
        group.reset();
        arena.reset();
        if (!tbb::finalize(handle, std::nothrow)) std::fputs("oneTBB: workers not ended\n", stderr);
    }
    TbbBase(const TbbBase&) = delete;
    TbbBase& operator=(const TbbBase&) = delete;

    template <typename F> void post(F f) { arena->enqueue(std::move(f)); }
    template <typename F> void spawn(F f) { group->run(std::move(f)); }
    template <typename F, typename G>
    void fork(F as_task, G here) {
        tbb::task_group forked;
        forked.run(std::move(as_task));
        here();
        forked.wait();
    }
    tbb::task_scheduler_handle handle{tbb::attach{}};
    tbb::global_control limit;
    std::unique_ptr<tbb::task_arena> arena;
    std::unique_ptr<tbb::task_group> group;
};
using Tbb = TbbBase<false>;
using TbbMainHelps = TbbBase<true>;

// --- Benchmarks -----------------------------------------------------------

// The pool and, with BENCH_PIN, its pinned threads. The benchmark thread gets
// its affinity back before the pool is destroyed.
template <typename Lib>
struct Setup {
    Setup(benchmark::State& state, std::size_t workers)
        : mode(bench::pin::mode_from_env()), before(bench::pin::thread_ids()), lib(workers),
          pinning(mode, before, workers) {
        ok = pinning.error().empty();
        if (!ok) state.SkipWithError(pinning.error());
        if (ok && mode != bench::pin::Mode::none) state.SetLabel(bench::pin::name(mode));
    }
    bench::pin::Mode mode;
    decltype(bench::pin::thread_ids()) before;
    Lib lib;
    bench::pin::Pinning pinning;
    bool ok = false;
};

constexpr int kBatch = 10'000;

template <typename Lib>
void BM_Outside(benchmark::State& state) {
    std::atomic<int> remaining{0};  // before the pool: it outlives the workers
    Setup<Lib> setup(state, static_cast<std::size_t>(state.range(0)));
    if (!setup.ok) return;
    const auto task = [&remaining] {
        if (remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) remaining.notify_one();
    };
    for (auto _ : state) {
        remaining.store(kBatch, std::memory_order_relaxed);
        if constexpr (std::is_same_v<Lib, TbbMainHelps>) {
            setup.lib.arena->execute([&] {
                for (int i = 0; i < kBatch; ++i) setup.lib.group->run(task);
                setup.lib.group->wait();
            });
        } else {
            for (int i = 0; i < kBatch; ++i) setup.lib.post(task);
        }
        for (int v; (v = remaining.load(std::memory_order_acquire)) != 0;) remaining.wait(v);
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}

template <typename Lib>
void BM_Futures(benchmark::State& state) {
    Setup<Lib> setup(state, static_cast<std::size_t>(state.range(0)));
    if (!setup.ok) return;
    std::vector<decltype(setup.lib.async([] {}))> futures;
    futures.reserve(kBatch);
    for (auto _ : state) {
        futures.clear();
        for (int i = 0; i < kBatch; ++i) futures.push_back(setup.lib.async([] {}));
        for (auto& f : futures) f.get();
    }
    state.SetItemsProcessed(state.iterations() * kBatch);
}

// As BM_ForkJoin in micro_bench: a node is complete when its children are.
constexpr std::uint32_t kTreeNodes = (1u << 14) - 1;

template <typename Lib>
struct Tree {
    Lib* lib = nullptr;
    std::unique_ptr<std::atomic<int>[]> open{new std::atomic<int>[kTreeNodes]};
    std::atomic<bool> done{false};

    void run(std::uint32_t i) {
        const std::uint32_t left = 2 * i + 1;
        if (left < kTreeNodes) {
            open[i].store(2, std::memory_order_relaxed);
            lib->spawn([this, left] { run(left); });
            lib->spawn([this, left] { run(left + 1); });
            return;
        }
        while (i != 0) {
            i = (i - 1) / 2;
            if (open[i].fetch_sub(1, std::memory_order_acq_rel) != 1) return;
        }
        done.store(true, std::memory_order_release);
        done.notify_one();
    }
};

template <typename Lib>
void BM_TreePost(benchmark::State& state) {
    Tree<Lib> tree;
    Setup<Lib> setup(state, static_cast<std::size_t>(state.range(0)));
    if (!setup.ok) return;
    tree.lib = &setup.lib;
    for (auto _ : state) {
        tree.done.store(false, std::memory_order_relaxed);
        setup.lib.post([&tree] { tree.run(0); });
        tree.done.wait(false, std::memory_order_acquire);
    }
    state.SetItemsProcessed(state.iterations() * kTreeNodes);
}

// Runs f as a task and blocks the benchmark's thread until it has returned.
template <typename Lib, typename F>
void run_root(Lib& lib, std::atomic<bool>& done, F f) {
    done.store(false, std::memory_order_relaxed);
    lib.post([&done, f] {
        f();
        done.store(true, std::memory_order_release);
        done.notify_one();
    });
    done.wait(false, std::memory_order_acquire);
}

constexpr int kDepth = 14;  // creates 2^14 - 1 tasks

template <typename Lib>
int leaves(Lib& lib, int depth) {
    if (depth == 0) return 1;
    int left = 0, right = 0;
    lib.fork([&lib, &left, depth] { left = leaves(lib, depth - 1); },
             [&lib, &right, depth] { right = leaves(lib, depth - 1); });
    return left + right;
}

template <typename Lib>
void BM_TreeWait(benchmark::State& state) {
    std::atomic<bool> done{false};
    int counted = 0;
    Setup<Lib> setup(state, static_cast<std::size_t>(state.range(0)));
    if (!setup.ok) return;
    for (auto _ : state) {
        run_root(setup.lib, done, [&] { counted = leaves(setup.lib, kDepth); });
        if (counted != 1 << kDepth) state.SkipWithError("wrong result");
    }
    state.SetItemsProcessed(state.iterations() * ((1 << kDepth) - 1));
}

using Value = std::uint32_t;
constexpr std::size_t kLeaf = 16384;

std::vector<Value> random_values(std::size_t n) {
    std::mt19937 rng(12345);
    std::vector<Value> v(n);
    for (auto& x : v) x = static_cast<Value>(rng());
    return v;
}

// As in sort_bench: the result is in `data`, or in `buffer` if to_buffer.
template <typename Lib>
void merge_sort(Lib& lib, Value* data, Value* buffer, std::size_t n, bool to_buffer) {
    if (n <= kLeaf) {
        std::sort(data, data + n);
        if (to_buffer) std::copy(data, data + n, buffer);
        return;
    }
    const std::size_t mid = n / 2;
    lib.fork([&lib, data, buffer, mid, to_buffer] { merge_sort(lib, data, buffer, mid, !to_buffer); },
             [&lib, data, buffer, mid, n, to_buffer] {
                 merge_sort(lib, data + mid, buffer + mid, n - mid, !to_buffer);
             });
    const Value* from = to_buffer ? data : buffer;
    std::merge(from, from + mid, from + mid, from + n, to_buffer ? buffer : data);
}

template <typename Lib>
void BM_Sort(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto input = random_values(n);
    std::vector<Value> v, buffer(n);
    std::atomic<bool> done{false};
    Setup<Lib> setup(state, static_cast<std::size_t>(state.range(1)));
    if (!setup.ok) return;
    for (auto _ : state) {
        state.PauseTiming();
        v = input;
        state.ResumeTiming();
        run_root(setup.lib, done, [&] { merge_sort(setup.lib, v.data(), buffer.data(), n, false); });
    }
    if (!std::is_sorted(v.begin(), v.end())) state.SkipWithError("not sorted");
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

void Workers(benchmark::internal::Benchmark* b) {
    b->Arg(1)->Arg(2)->Arg(4)->Arg(12)->Arg(24)->UseRealTime();
}
void SortArgs(benchmark::internal::Benchmark* b) {
    b->ArgsProduct({{1 << 20, 1 << 24}, {1, 4, 12, 24}})->UseRealTime()->Unit(benchmark::kMillisecond);
}

}  // namespace

BENCHMARK_TEMPLATE(BM_Outside, Ours)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Outside, OursStealing)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Outside, Bs)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Outside, Asio)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Outside, Taskflow)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Outside, Tbb)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Outside, TbbMainHelps)->Apply(Workers);

BENCHMARK_TEMPLATE(BM_Futures, Ours)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Futures, OursStealing)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Futures, Bs)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Futures, Asio)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_Futures, Taskflow)->Apply(Workers);

BENCHMARK_TEMPLATE(BM_TreePost, Ours)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreePost, OursStealing)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreePost, Bs)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreePost, Asio)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreePost, AsioDefer)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreePost, Taskflow)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreePost, Tbb)->Apply(Workers);

BENCHMARK_TEMPLATE(BM_TreeWait, OursStealing)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreeWait, OursGroup)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreeWait, Taskflow)->Apply(Workers);
BENCHMARK_TEMPLATE(BM_TreeWait, Tbb)->Apply(Workers);

BENCHMARK_TEMPLATE(BM_Sort, OursStealing)->Apply(SortArgs);
BENCHMARK_TEMPLATE(BM_Sort, OursGroup)->Apply(SortArgs);
BENCHMARK_TEMPLATE(BM_Sort, Taskflow)->Apply(SortArgs);
BENCHMARK_TEMPLATE(BM_Sort, Tbb)->Apply(SortArgs);

BENCHMARK_MAIN();
