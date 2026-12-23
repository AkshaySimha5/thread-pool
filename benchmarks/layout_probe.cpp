// Stage 13: does a pool's throughput depend on where its members fall
// relative to 64-byte cache lines?
//
// Runs the BM_Throughput_Post loop (post an empty task kBatch times, wait for
// all of them) for StopCbPool, RingPool and (since Stage 14) ThreadPool at 2
// and 4 workers, with the pool constructed at each 8-byte offset 0..56
// within a cache line of one page-aligned buffer. The benchmark's `remaining` counter is placed either
// right before the pool ("adjacent", as on the stack in micro_bench) or on
// its own lines ("apart"). On Windows the threads are pinned as with
// BENCH_PIN=same (pinning.hpp); elsewhere they are not pinned.
//
// Output: one line per (workers, placement, offset) with the median items/s
// of five timed runs of 10 batches each, after 10 warm-up batches. "-" means
// the pool's alignment does not allow that offset.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <new>
#include <vector>

#include "baseline_pool.hpp"
#include "pinning.hpp"
#include "thread_pool/thread_pool.hpp"

namespace {

constexpr int kBatch = 10'000;
constexpr std::size_t kLine = 64;

template <typename Pool>
double median_rate(unsigned char* buf, std::size_t counter_at, std::size_t pool_at, std::size_t workers) {
    auto* remaining = ::new (buf + counter_at) std::atomic<int>(0);
    const auto threads_before = bench::pin::thread_ids();
    auto* pool = ::new (buf + pool_at) Pool(workers);
    std::vector<double> rates;
    {
        bench::pin::Pinning pinning(bench::pin::Mode::same, threads_before, workers);
        if (!pinning.error().empty()) std::printf("pinning failed: %s\n", pinning.error().c_str());
        const auto task = [remaining] {
            if (remaining->fetch_sub(1, std::memory_order_acq_rel) == 1) remaining->notify_one();
        };
        const auto batch = [&] {
            remaining->store(kBatch, std::memory_order_relaxed);
            for (int i = 0; i < kBatch; ++i) pool->post(task);
            for (int v; (v = remaining->load(std::memory_order_acquire)) != 0;) remaining->wait(v);
        };
        for (int i = 0; i < 10; ++i) batch();
        for (int run = 0; run < 5; ++run) {
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 10; ++i) batch();
            const std::chrono::duration<double> s = std::chrono::steady_clock::now() - t0;
            rates.push_back(10.0 * kBatch / s.count());
        }
    }  // pinning restored before the pool's workers are joined
    pool->~Pool();
    remaining->~atomic();
    std::sort(rates.begin(), rates.end());
    return rates[rates.size() / 2];
}

template <typename Pool>
void print_rate(const char* name, unsigned char* buf, std::size_t counter_at, std::size_t pool_at,
                std::size_t workers) {
    if (pool_at % alignof(Pool) != 0) {
        std::printf("  %s      -", name);
    } else {
        std::printf("  %s %6.2fM", name, median_rate<Pool>(buf, counter_at, pool_at, workers) / 1e6);
    }
}

}  // namespace

int main() {
    constexpr std::size_t kPage = 4096;
    auto* buf = static_cast<unsigned char*>(::operator new(2 * kPage, std::align_val_t{kPage}));
    std::printf("pool offset = the pool's start, in bytes past a cache-line boundary\n");
    for (const std::size_t workers : {std::size_t{2}, std::size_t{4}}) {
        for (const bool adjacent : {true, false}) {
            for (std::size_t offset = 0; offset < kLine; offset += 8) {
                // adjacent: counter in the 8 bytes before the pool
                const std::size_t pool_at = kLine + offset;
                const std::size_t counter_at = adjacent ? pool_at - 8 : kPage;
                std::printf("workers %zu  %-8s  pool offset %2zu", workers, adjacent ? "adjacent" : "apart", offset);
                print_rate<bench::StopCbPool>("StopCbPool", buf, counter_at, pool_at, workers);
                print_rate<bench::RingPool>("RingPool", buf, counter_at, pool_at, workers);
                print_rate<thread_pool::ThreadPool>("ThreadPool", buf, counter_at, pool_at, workers);
                std::printf("\n");
                std::fflush(stdout);
            }
        }
    }
    ::operator delete(buf, std::align_val_t{kPage});
}
