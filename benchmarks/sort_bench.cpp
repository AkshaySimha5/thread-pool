// Stage 20: a parallel merge sort with WorkStealingPool::wait(), the first
// benchmark here whose tasks do real work. Each task submits the left half,
// sorts the right half itself and waits for the left one.
//
//   BM_StdSort/<elements>                      std::sort, one thread
//   BM_ParallelSort/<elements>/<workers>       leaves of at most 16384 elements
//   BM_ParallelSort_Leaf/<leaf>/<workers>      4M elements, other leaf sizes
//
// The last merge runs on one thread, which limits the speed-up. max_nesting
// is the highest number of tasks on one worker's stack, over all iterations.
#include <benchmark/benchmark.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <random>
#include <thread>
#include <vector>

#include "thread_pool/work_stealing_pool.hpp"

namespace {

using thread_pool::WorkStealingPool;
using Value = std::uint32_t;

std::vector<Value> random_values(std::size_t n) {
    std::mt19937 rng(12345);
    std::vector<Value> v(n);
    for (auto& x : v) x = static_cast<Value>(rng());
    return v;
}

thread_local int nesting = 0;
std::atomic<int> max_nesting{0};

struct Nested {
    Nested() {
        const int now = ++nesting;
        int seen = max_nesting.load(std::memory_order_relaxed);
        while (now > seen && !max_nesting.compare_exchange_weak(seen, now, std::memory_order_relaxed)) {
        }
    }
    ~Nested() { --nesting; }
    Nested(const Nested&) = delete;
    Nested& operator=(const Nested&) = delete;
};

// Sorts data[0, n). The result ends up in `data`, or in `buffer` if to_buffer.
void merge_sort(WorkStealingPool& pool, Value* data, Value* buffer, std::size_t n,
                std::size_t leaf, bool to_buffer) {
    if (n <= leaf) {
        std::sort(data, data + n);
        if (to_buffer) std::copy(data, data + n, buffer);
        return;
    }
    const std::size_t mid = n / 2;
    auto left = pool.submit([&pool, data, buffer, mid, leaf, to_buffer] {
        const Nested nested;
        merge_sort(pool, data, buffer, mid, leaf, !to_buffer);
    });
    merge_sort(pool, data + mid, buffer + mid, n - mid, leaf, !to_buffer);
    pool.wait(left);
    left.get();
    const Value* from = to_buffer ? data : buffer;
    std::merge(from, from + mid, from + mid, from + n, to_buffer ? buffer : data);
}

void check_sorted(benchmark::State& state, const std::vector<Value>& v) {
    if (!std::is_sorted(v.begin(), v.end())) state.SkipWithError("not sorted");
}

void BM_StdSort(benchmark::State& state) {
    const auto input = random_values(static_cast<std::size_t>(state.range(0)));
    std::vector<Value> v;
    for (auto _ : state) {
        state.PauseTiming();
        v = input;
        state.ResumeTiming();
        std::sort(v.begin(), v.end());
    }
    check_sorted(state, v);
    state.SetItemsProcessed(state.iterations() * state.range(0));
}

void parallel_sort(benchmark::State& state, std::size_t n, std::size_t leaf, std::size_t workers) {
    const auto input = random_values(n);
    std::vector<Value> v, buffer(n);
    WorkStealingPool pool(workers);
    max_nesting = 0;
    for (auto _ : state) {
        state.PauseTiming();
        v = input;
        state.ResumeTiming();
        pool.submit([&] { merge_sort(pool, v.data(), buffer.data(), n, leaf, false); }).get();
    }
    check_sorted(state, v);
    state.SetItemsProcessed(state.iterations() * static_cast<std::int64_t>(n));
    state.counters["max_nesting"] = max_nesting.load();
}

void BM_ParallelSort(benchmark::State& state) {
    parallel_sort(state, static_cast<std::size_t>(state.range(0)), 16384,
                  static_cast<std::size_t>(state.range(1)));
}

void BM_ParallelSort_Leaf(benchmark::State& state) {
    parallel_sort(state, std::size_t{1} << 22, static_cast<std::size_t>(state.range(0)),
                  static_cast<std::size_t>(state.range(1)));
}

constexpr std::int64_t kSmall = 1 << 16, kMedium = 1 << 20, kLarge = 1 << 24;

}  // namespace

BENCHMARK(BM_StdSort)->Arg(kSmall)->Arg(kMedium)->Arg(1 << 22)->Arg(kLarge)->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ParallelSort)->ArgsProduct({{kSmall, kMedium, kLarge}, {1, 2, 4, 8, 12, 24}})->UseRealTime()->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ParallelSort_Leaf)->ArgsProduct({{64, 1024, 16384, 262144}, {12}})->UseRealTime()->Unit(benchmark::kMillisecond);

BENCHMARK_MAIN();
