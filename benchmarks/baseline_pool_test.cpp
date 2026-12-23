// A broken baseline would silently invalidate the benchmark comparison, so
// the baselines get their own correctness test.
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

#include "baseline_pool.hpp"
#include "steal_pool.hpp"

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  "    \
                      << #cond << "\n";                                    \
            std::exit(1);                                                  \
        }                                                                  \
    } while (0)

template <typename Pool>
void check_pool(const char* name) {
    // Results come back through the future.
    {
        Pool p(2);
        CHECK(p.submit([] { return 42; }).get() == 42);
    }

    // Destruction drains: every accepted task runs before workers exit.
    std::atomic<int> n{0};
    {
        Pool p(4);
        for (int i = 0; i < 10000; ++i) p.submit([&n] { ++n; });
    }
    CHECK(n == 10000);

    // Construct and destroy immediately, many times. Workers may not have
    // reached their wait yet when stop is requested; a lost wakeup here would
    // hang the test (ctest enforces a timeout).
    for (int i = 0; i < 300; ++i) {
        Pool p(4);
    }

    // Destroy right after a single submit, with sleepers around.
    for (int i = 0; i < 200; ++i) {
        Pool p(2);
        p.submit([&n] { ++n; });
    }
    CHECK(n == 10200);

    // Round trips: submit one task and wait, many times. A pool that skips a
    // needed notify (or loses one) leaves a worker asleep with work queued,
    // and this loop hangs (ctest enforces a timeout).
    {
        Pool p(3);
        for (int i = 0; i < 5000; ++i) CHECK(p.submit([i] { return i; }).get() == i);
    }

    // Bursts with pauses, so workers alternate between spinning and sleeping.
    {
        Pool p(4);
        for (int round = 0; round < 200; ++round) {
            std::vector<std::future<int>> fs;
            for (int i = 0; i < 20; ++i) fs.push_back(p.submit([i] { return i; }));
            for (int i = 0; i < 20; ++i) CHECK(fs[static_cast<std::size_t>(i)].get() == i);
            if (round % 20 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    // post(): no future; destruction drains.
    std::atomic<int> posted{0};
    {
        Pool p(4);
        for (int i = 0; i < 10000; ++i) p.post([&posted] { ++posted; });
    }
    CHECK(posted == 10000);

    std::cout << name << ": ok\n";
}

// RingQueue directly: FIFO order across wrap-around and growth, and every
// element destroyed exactly once (popped or left in the queue).
struct Counted {
    static inline int alive = 0;
    int v;
    explicit Counted(int x) : v(x) { ++alive; }
    Counted(Counted&& o) noexcept : v(o.v) { ++alive; }
    Counted(const Counted&) = delete;
    Counted& operator=(const Counted&) = delete;
    ~Counted() { --alive; }
};

void check_ring_queue() {
    {
        bench::RingQueue<Counted> q;
        CHECK(q.empty());
        int next_in = 0, next_out = 0;
        // Push and pop unevenly so head moves around the ring and the queue
        // grows while its contents wrap past the end of the array.
        for (int round = 0; round < 50; ++round) {
            for (int i = 0; i < 37 + round * 3; ++i) q.push(Counted(next_in++));
            for (int i = 0; i < 29 + round * 2; ++i) {
                CHECK(!q.empty());
                CHECK(q.front().v == next_out);
                ++next_out;
                q.pop();
            }
            CHECK(static_cast<int>(q.size()) == next_in - next_out);
            CHECK(Counted::alive == next_in - next_out);
        }
        CHECK(q.capacity() >= q.size());
        CHECK((q.capacity() & (q.capacity() - 1)) == 0);
    }
    CHECK(Counted::alive == 0);  // the destructor destroyed what was left
    std::cout << "RingQueue: ok\n";
}

// Tasks that post tasks (Stage 18), which is where StealPool differs: they
// go to the worker's own queue. Posts a binary tree of tasks from one root.
template <typename Pool>
void spawn(Pool& p, std::atomic<int>& ran, int depth) {
    if (depth > 0) {
        for (int i = 0; i < 2; ++i) p.post([&p, &ran, depth] { spawn(p, ran, depth - 1); });
    }
    if (ran.fetch_sub(1) == 1) ran.notify_all();
}

template <typename Pool>
void check_spawning(const char* name) {
    constexpr int kDepth = 10, kTasks = (1 << (kDepth + 1)) - 1;
    // Small trees with sleeping workers in between, large ones, and pools of
    // one worker (nobody to steal from).
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        std::atomic<int> left{0};
        Pool p(workers);
        for (int round = 0; round < 300; ++round) {
            const int depth = round % (kDepth + 1);
            left = (1 << (depth + 1)) - 1;
            p.post([&] { spawn(p, left, depth); });
            for (int v; (v = left.load()) != 0;) left.wait(v);
        }
    }
    // Destruction drains, including tasks that are posted meanwhile.
    std::atomic<int> left{0};
    for (int round = 0; round < 50; ++round) {
        left = kTasks;
        {
            Pool p(4);
            p.post([&] { spawn(p, left, kDepth); });
        }
        CHECK(left == 0);
    }
    std::cout << name << ": spawning ok\n";
}

// A worker posts one task and then blocks until that task has run, so
// another worker must be woken to steal it: a missed wake-up hangs here.
template <typename Pool>
void check_stolen_while_blocked() {
    constexpr int kRounds = 20000;
    // Declared before the pool: a task may still be inside notify_one() when
    // the thread it wakes has gone on.
    std::vector<std::atomic<int>> inner(kRounds);
    std::atomic<int> finished{0};
    Pool p(2);
    for (int i = 0; i < kRounds; ++i) {
        std::atomic<int>& ran = inner[static_cast<std::size_t>(i)];
        p.post([&p, &ran, &finished] {
            p.post([&ran] {
                ran = 1;
                ran.notify_one();
            });
            ran.wait(0);
            ++finished;
            finished.notify_one();
        });
        finished.wait(i);
    }
    CHECK(finished == kRounds);
    std::cout << "stolen while blocked: ok\n";
}

int main() {
    check_ring_queue();
    check_pool<bench::CvPool>("CvPool");
    check_pool<bench::StopCbPool>("StopCbPool");
    check_pool<bench::SkipNotifyPool>("SkipNotifyPool");
    check_pool<bench::SpinPool>("SpinPool");
    check_pool<bench::AnyCbPool>("AnyCbPool");
    check_pool<bench::AnyTokenPool>("AnyTokenPool");
    check_pool<bench::AnyTokenGuardPool>("AnyTokenGuardPool");
    check_pool<bench::OutsidePool>("OutsidePool");
    check_pool<bench::CheckPool>("CheckPool");
    check_pool<bench::CallPool>("CallPool");
    check_pool<bench::ReplicaPool>("ReplicaPool");
    check_pool<bench::HeapTaskPool>("HeapTaskPool");
    check_pool<bench::HeapOutsidePool>("HeapOutsidePool");
    check_pool<bench::RingPool>("RingPool");
    check_pool<bench::HeapRingPool>("HeapRingPool");
    check_pool<bench::Small16Pool>("Small16Pool");
    check_pool<bench::Ring16Pool>("Ring16Pool");
    check_pool<bench::StealPool>("StealPool");
    check_spawning<bench::StopCbPool>("StopCbPool");
    check_spawning<bench::StealPool>("StealPool");
    check_stolen_while_blocked<bench::StealPool>();
    std::cout << "all baseline tests passed\n";
}