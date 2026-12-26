// Stage 23: how long do the slowest tasks take, not only the average one?
//
// Prints percentiles in microseconds: p50 is the typical case, p99 the
// slowest 1 in 100, p99.9 the slowest 1 in 1,000. Two kinds of rows:
//
// Round trip, one task at a time: from calling submit() until get() returns.
//   busy     the next submit() follows at once
//   pause    after 50 to 150 us without work, so that the workers sleep
//   The pool "(inline)" runs the packaged_task on the calling thread. It
//   shows what the clock, the future and the system contribute.
//
// Start delay under load: tasks of 100 us arrive at random times (a Poisson
// process) at 50% or 80% of what the workers can do. Measured from the
// PLANNED arrival until the task starts. If the submitting thread falls
// behind, its delay counts too; measuring from the actual submit() would hide
// just the worst moments ("coordinated omission"). All pools get the same
// arrival times. "(ideal)" is computed, not measured: the delays with these
// arrival times in a pool that costs nothing and starts tasks in order.
//
// The submitting thread never sleeps between tasks: it spins until the next
// one is due. Every row is split into blocks, and all blocks run in random
// order, each with a pool of its own. BENCH_PIN works as for micro_bench;
// "same" and "cross" leave out the 12 workers.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <future>
#include <functional>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#include "baseline_pool.hpp"
#include "pinning.hpp"
#include "thread_pool/thread_pool.hpp"
#include "thread_pool/work_stealing_pool.hpp"

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::microseconds;

constexpr auto kTaskTime = microseconds(100);

double us(Clock::duration d) { return std::chrono::duration<double, std::micro>(d).count(); }

void spin_until(Clock::time_point t) {
    while (Clock::now() < t) {
    }
}

struct Row {
    const char* pool;
    const char* mode;
    std::size_t workers;
    double load;      // 0: round trip
    bool pause;       // round trip only
    int blocks;
    std::size_t samples;  // per block
    bool (*run)(Row&);
    std::vector<double> times;
    double busy = 0, capacity = 0;  // under load: worker time used and available
    unsigned blocks_done = 0;
};

// Runs tasks on the calling thread.
struct Inline {
    explicit Inline(std::size_t) {}
    template <typename F>
    auto submit(F f) {
        std::packaged_task<std::invoke_result_t<F>()> task(std::move(f));
        auto future = task.get_future();
        task();
        return future;
    }
};

std::mt19937_64& rng() {
    static std::mt19937_64 r(std::random_device{}());
    return r;
}

// Planned arrivals of one block, in us. Depends on the row's load and workers
// and on the number of the block, not on the pool.
std::vector<double> arrivals(const Row& row) {
    static const unsigned process_seed = std::random_device{}();
    std::seed_seq seed{process_seed, row.blocks_done, static_cast<unsigned>(row.workers),
                       static_cast<unsigned>(100 * row.load)};
    std::mt19937_64 random(seed);
    std::exponential_distribution<double> gap(row.load * static_cast<double>(row.workers) / us(kTaskTime));
    std::vector<double> result(row.samples);
    double t = 100;
    for (double& r : result) r = t += gap(random);
    return result;
}

// The queue starts empty: leave out the first tenth.
std::size_t first_counted(const Row& row) { return row.samples / 10; }

bool run_ideal(Row& row) {
    const std::vector<double> planned = arrivals(row);
    std::priority_queue<double, std::vector<double>, std::greater<>> free_at;  // one per worker
    for (std::size_t i = 0; i < row.workers; ++i) free_at.push(0);
    for (std::size_t i = 0; i < planned.size(); ++i) {
        const double start = std::max(planned[i], free_at.top());
        free_at.pop();
        free_at.push(start + us(kTaskTime));
        if (i < first_counted(row)) continue;
        row.times.push_back(start - planned[i]);
        row.busy += us(kTaskTime);
    }
    row.capacity += (planned.back() - planned[first_counted(row)]) * static_cast<double>(row.workers);
    ++row.blocks_done;
    return true;
}

template <typename Pool>
void round_trips(Row& row, Pool& pool) {
    std::uniform_int_distribution<int> gap(50, 150);
    for (std::size_t i = 0; i < row.samples + 100; ++i) {  // the first 100 warm up
        if (row.pause) spin_until(Clock::now() + microseconds(gap(rng())));
        const auto t0 = Clock::now();
        pool.submit([] {}).get();
        const auto t1 = Clock::now();
        if (i >= 100) row.times.push_back(us(t1 - t0));
    }
}

template <typename Pool>
void under_load(Row& row, Pool& pool) {
    struct Sample {
        Clock::time_point planned, started, ended;
    };
    std::vector<Sample> samples(row.samples);
    std::atomic<std::size_t> left{row.samples};
    const std::vector<double> planned = arrivals(row);
    const auto begin = Clock::now() + std::chrono::milliseconds(1);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i].planned =
            begin + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::micro>(planned[i]));
    }
    for (Sample& s : samples) {
        spin_until(s.planned);
        (void)pool.submit([&s, &left] {
            s.started = Clock::now();
            spin_until(s.started + kTaskTime);
            s.ended = Clock::now();
            left.fetch_sub(1, std::memory_order_release);
        });
    }
    while (left.load(std::memory_order_acquire) != 0) {
    }
    for (std::size_t i = first_counted(row); i < samples.size(); ++i) {
        const Sample& s = samples[i];
        row.times.push_back(us(s.started - s.planned));
        row.busy += us(s.ended - s.started);
    }
    row.capacity += us(samples.back().planned - samples[first_counted(row)].planned) *
                    static_cast<double>(row.workers);
    ++row.blocks_done;
}

template <typename Pool>
bool run(Row& row) {
    const auto mode = bench::pin::mode_from_env();
    const auto before = bench::pin::thread_ids();
    const auto pool = std::make_unique<Pool>(row.workers);
    const bool threads = std::string(row.pool) != "(inline)";
    bench::pin::Pinning pinning(threads ? mode : bench::pin::Mode::none, before, row.workers);
    if (!pinning.error().empty()) {
        std::printf("pinning failed: %s\n", pinning.error().c_str());
        return false;
    }
    if constexpr (!std::is_same_v<Pool, Inline>) {
        if (row.load > 0) {
            under_load(row, *pool);
            return true;
        }
    }
    round_trips(row, *pool);
    return true;
}

// Nearest rank; v is sorted.
double percentile(const std::vector<double>& v, double p) {
    const auto rank = static_cast<std::size_t>(std::ceil(p / 100 * static_cast<double>(v.size())));
    return v[std::clamp<std::size_t>(rank, 1, v.size()) - 1];
}

void add_load_rows(std::vector<Row>& rows, const char* name, std::size_t workers, bool (*run)(Row&)) {
    const std::size_t n = workers == 1 ? 5000 : 10000;
    rows.push_back({name, "load 50%", workers, 0.5, false, 4, n, run, {}});
    rows.push_back({name, "load 80%", workers, 0.8, false, 4, n, run, {}});
}

template <typename Pool>
void add_rows(std::vector<Row>& rows, const char* name, std::size_t workers) {
    rows.push_back({name, "busy", workers, 0, false, 10, 2000, run<Pool>, {}});
    rows.push_back({name, "pause", workers, 0, true, 10, 1000, run<Pool>, {}});
    if constexpr (!std::is_same_v<Pool, Inline>) {
        add_load_rows(rows, name, workers, run<Pool>);
    }
}

}  // namespace

int main() {
    const auto mode = bench::pin::mode_from_env();
    std::vector<Row> rows;
    add_rows<Inline>(rows, "(inline)", 1);
    for (const std::size_t workers : {std::size_t{1}, std::size_t{4}, std::size_t{12}}) {
        if (workers > 4 && mode != bench::pin::Mode::none) continue;
        add_load_rows(rows, "(ideal)", workers, run_ideal);
        add_rows<thread_pool::ThreadPool>(rows, "ThreadPool", workers);
        add_rows<thread_pool::WorkStealingPool>(rows, "WorkStealingPool", workers);
        add_rows<bench::SpinPool>(rows, "SpinPool", workers);
    }
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        order.insert(order.end(), static_cast<std::size_t>(rows[i].blocks), i);
    }
    std::shuffle(order.begin(), order.end(), rng());
    for (const std::size_t i : order) {
        if (!rows[i].run(rows[i])) return 1;
    }

    std::printf("%s, times in microseconds\n", bench::pin::name(mode));
    std::printf("%-17s %-9s %7s %8s %9s %9s %9s %9s %9s %6s\n", "pool", "mode", "workers", "samples", "mean", "p50",
                "p99", "p99.9", "max", "load");
    for (Row& row : rows) {
        std::vector<double>& v = row.times;
        std::sort(v.begin(), v.end());
        double sum = 0;
        for (const double x : v) sum += x;
        std::printf("%-17s %-9s %7zu %8zu %9.2f %9.2f %9.2f %9.2f %9.1f", row.pool, row.mode, row.workers, v.size(),
                    sum / static_cast<double>(v.size()), percentile(v, 50), percentile(v, 99), percentile(v, 99.9),
                    v.back());
        if (row.load > 0) std::printf(" %5.0f%%", 100 * row.busy / row.capacity);
        std::printf("\n");
    }
}
