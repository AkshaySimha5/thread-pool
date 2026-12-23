// Stage 17: how long does a large post_batch make other threads wait?
//
// post_batch holds the queue's lock while it moves its tasks in. Here one
// thread (the "burst" thread) submits kBurst empty tasks, through post() or
// through post_batch in calls of 100 to kBurst tasks, while the main thread
// posts one small task about every kInterval and times each post() call.
// Every variant submits the same work, so calls of 1,000 also show what
// post_batch would do if it split large batches itself.
//
// Two times per single task, in microseconds:
//   post     how long the post() call took (waiting for the lock included)
//   start    from calling post() until the task began to run (the tasks
//            queued ahead of it included)
// "longest" is the longest one during a burst; the table shows the median
// and the maximum of that over the bursts. "submit" is how long the burst
// thread needed for its calls, "drain" until all of the burst had run.
// The row "none" has no burst: it shows the disturbance from the system.
//
// All variants share one pool and run in a new random order every round.
// Set BENCH_PIN as for micro_bench (pinning.hpp); the burst thread is pinned
// with the workers, so "same" and "cross" allow up to 4 workers here.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <random>
#include <thread>
#include <type_traits>
#include <vector>

#include "pinning.hpp"
#include "thread_pool/thread_pool.hpp"

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kBurst = 100'000;
constexpr int kRounds = 100;
constexpr std::size_t kMaxSamples = 100'000;  // per burst; far more than fit
constexpr auto kInterval = std::chrono::microseconds(5);
constexpr auto kQuietTime = std::chrono::milliseconds(5);  // for "none"

struct Variant {
    const char* name;
    int size;  // tasks per call; 0 = post() in a loop, -1 = no burst
};
constexpr std::array<Variant, 6> kVariants{{{"none", -1},
                                            {"post", 0},
                                            {"batch 100", 100},
                                            {"batch 1000", 1'000},
                                            {"batch 10000", 10'000},
                                            {"batch 100000", kBurst}}};

struct Sample {
    Clock::time_point before, after, ran;
};

struct Collected {
    std::vector<double> post_us;  // every single post
    std::vector<double> longest_post_us, longest_start_us, submit_us, drain_us;  // per burst
};

double us(Clock::duration d) { return std::chrono::duration<double, std::micro>(d).count(); }

double quantile(std::vector<double> v, double q) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[static_cast<std::size_t>(q * static_cast<double>(v.size() - 1))];
}

void wait_for_zero(const std::atomic<int>& n) {
    for (int v; (v = n.load(std::memory_order_acquire)) != 0;) n.wait(v);
}

bool run(std::size_t workers) {
    const auto mode = bench::pin::mode_from_env();
    const auto threads_before = bench::pin::thread_ids();
    thread_pool::ThreadPool pool(workers);

    std::atomic<int> remaining{0};  // burst tasks not yet run
    const auto task = [&remaining] {
        if (remaining.fetch_sub(1, std::memory_order_acq_rel) == 1) remaining.notify_one();
    };
    std::array<std::vector<std::remove_const_t<decltype(task)>>, kVariants.size()> batches;
    for (std::size_t v = 0; v < kVariants.size(); ++v) {
        for (int i = 0; i < kVariants[v].size; ++i) batches[v].push_back(task);
    }

    std::atomic<int> singles{0};  // single tasks not yet run, plus one while posting
    std::atomic<int> go{0};  // 0 = wait, v + 1 = submit variant v, -1 = exit
    std::atomic<bool> submitted{false};
    Clock::duration submit_time{};  // handed over by `submitted`
    std::jthread burst_thread([&] {
        while (true) {
            go.wait(0);
            const int g = go.exchange(0);
            if (g < 0) return;
            const auto v = static_cast<std::size_t>(g - 1);
            const auto t0 = Clock::now();
            if (batches[v].empty()) {
                for (int i = 0; i < kBurst; ++i) pool.post(task);
            } else {
                for (int i = 0; i < kBurst; i += kVariants[v].size) pool.post_batch(batches[v]);
            }
            submit_time = Clock::now() - t0;
            submitted.store(true, std::memory_order_release);
        }
    });

    bool ok = true;
    std::array<Collected, kVariants.size()> collected;
    {
        bench::pin::Pinning pinning(mode, threads_before, workers + 1);
        if (!pinning.error().empty()) {
            std::printf("pinning failed: %s\n", pinning.error().c_str());
            ok = false;
        }
        std::vector<Sample> samples(kMaxSamples);
        std::array<std::size_t, kVariants.size()> order{};
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::mt19937 rng(std::random_device{}());

        for (int round = -2; ok && round < kRounds; ++round) {  // two warm-up rounds
            std::shuffle(order.begin(), order.end(), rng);
            for (const std::size_t v : order) {
                const bool burst = kVariants[v].size >= 0;
                singles.store(1, std::memory_order_relaxed);
                std::size_t n = 0;
                submitted.store(false, std::memory_order_relaxed);
                const auto start = Clock::now();
                if (burst) {
                    remaining.store(kBurst, std::memory_order_relaxed);
                    go.store(static_cast<int>(v) + 1);
                    go.notify_one();
                }
                auto next = start;
                while (n < kMaxSamples &&
                       (burst ? !submitted.load(std::memory_order_acquire) : Clock::now() - start < kQuietTime)) {
                    if (Clock::now() < next) continue;
                    Sample& s = samples[n++];
                    singles.fetch_add(1, std::memory_order_relaxed);
                    s.before = Clock::now();
                    pool.post([&s, &singles] {
                        s.ran = Clock::now();
                        if (singles.fetch_sub(1, std::memory_order_acq_rel) == 1) singles.notify_one();
                    });
                    s.after = Clock::now();
                    next = s.after + kInterval;
                }
                while (burst && !submitted.load(std::memory_order_acquire)) std::this_thread::yield();
                wait_for_zero(remaining);
                const auto drained = Clock::now();
                if (singles.fetch_sub(1, std::memory_order_acq_rel) != 1) wait_for_zero(singles);
                if (round < 0 || n == 0) continue;

                Collected& c = collected[v];
                double longest_post = 0, longest_start = 0;
                for (std::size_t i = 0; i < n; ++i) {
                    const double post = us(samples[i].after - samples[i].before);
                    c.post_us.push_back(post);
                    longest_post = std::max(longest_post, post);
                    longest_start = std::max(longest_start, us(samples[i].ran - samples[i].before));
                }
                c.longest_post_us.push_back(longest_post);
                c.longest_start_us.push_back(longest_start);
                if (burst) {
                    c.submit_us.push_back(us(submit_time));
                    c.drain_us.push_back(us(drained - start));
                }
            }
        }
    }  // pinning restored before the threads are joined
    go.store(-1);
    go.notify_one();
    burst_thread.join();
    if (!ok) return false;

    for (std::size_t v = 0; v < kVariants.size(); ++v) {
        const Collected& c = collected[v];
        std::printf("%7zu  %-12s %8zu %8.2f %8.2f %9.1f %9.1f %10.1f %10.1f %10.1f %10.1f\n", workers, kVariants[v].name,
                    c.post_us.size(), quantile(c.post_us, 0.5), quantile(c.post_us, 0.99),
                    quantile(c.longest_post_us, 0.5), quantile(c.longest_post_us, 1.0),
                    quantile(c.longest_start_us, 0.5), quantile(c.longest_start_us, 1.0),
                    quantile(c.submit_us, 0.5), quantile(c.drain_us, 0.5));
    }
    std::fflush(stdout);
    return true;
}

}  // namespace

int main() {
    std::printf("%s, %d tasks per burst, %d bursts per row, times in microseconds\n",
                bench::pin::name(bench::pin::mode_from_env()), kBurst, kRounds);
    std::printf("%7s  %-12s %8s %8s %8s %9s %9s %10s %10s %10s %10s\n", "", "", "", "post", "post", "longest", "post",
                "longest", "start", "submit", "drain");
    std::printf("%7s  %-12s %8s %8s %8s %9s %9s %10s %10s %10s %10s\n", "workers", "burst", "posts", "p50", "p99",
                "median", "max", "median", "max", "median", "median");
    for (const std::size_t workers : {std::size_t{1}, std::size_t{4}}) {
        if (!run(workers)) return 1;
    }
}
