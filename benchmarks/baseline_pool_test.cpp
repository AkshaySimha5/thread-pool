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

int main() {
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
    std::cout << "all baseline tests passed\n";
}