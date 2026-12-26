# Project layout

```
include/thread_pool/
    thread_pool.hpp        ThreadPool, public API
    work_stealing_pool.hpp WorkStealingPool, public API (Stage 19)
    detail/task.hpp        move-only type-erased task, small callables
                           stored inline (no heap allocation)
src/thread_pool.cpp
src/work_stealing_pool.cpp
examples/main.cpp          small demo (target: rooster)
tests/                     dependency-free test runners (ctest); one of them,
                           post_terminate_test, checks that an exception
                           escaping post() or post_batch() calls
                           std::terminate. Most are built for both pools
benchmarks/
    micro_bench.cpp        Google Benchmark suite
    baseline_pool.hpp      comparison pools: CvPool, StopCbPool and the
                           wake-up experiments SkipNotifyPool, SpinPool
    baseline_pool_test.cpp correctness test for the comparison pools (ctest)
    heap_task.hpp          the heap-only Task of Stages 1 to 9, for
                           comparison
    pinning.hpp            optional thread pinning (BENCH_PIN, Windows)
    ring_queue.hpp         RingQueue, a growable ring buffer that never
                           frees, for the queue comparison of Stage 12
    steal_pool.hpp         StealPool, a work-stealing pool with one lock per
                           worker (Stage 18)
    placement.hpp          builds each pool at a fixed position within a
                           cache line (Stage 15)
    layout_probe.cpp       throughput by the pool's position within a
                           cache line (Stage 13)
    sort_bench.cpp         parallel merge sort against std::sort (Stage 20)
    library_bench.cpp      both pools against oneTBB, Taskflow,
                           BS::thread_pool and Asio (Stage 21, off by
                           default)
    latency_bench.cpp      percentiles of round trips and of start delays
                           under load (Stage 23)
    batch_latency.cpp      how long single posts wait while another thread
                           posts large batches (Stage 17)
docs/build.md              build, test, sanitizer and benchmark commands
docs/usage.md              which pool to use, examples, rules for waiting
docs/design.md             why the pools are built the way they are
docs/benchmark-setup.md    pools compared, machine and method
docs/benchmark-results.md  every result table and chart
docs/findings.md           conclusions, withdrawn claims, caveats
docs/roadmap.md            done, planned, next experiments
docs/ci.md                 GitHub Actions: what runs, how to watch, trigger
                           and read a run
.github/workflows/ci.yml   CI: Linux sanitizers, Linux/Windows builds and tests
docs/results/              raw benchmark output behind the tables
docs/figures/              charts drawn from docs/results by tools/plot_bench.py
tools/plot_bench.py        plots benchmark logs or JSON (Python, matplotlib)
tsan.supp                  ThreadSanitizer suppression file for the sanitizer
                           build option (not yet used by the author)
```
