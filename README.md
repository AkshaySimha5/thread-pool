# thread-pool

A C++20 thread pool built from scratch, as a way to learn the language
features, concurrency model and memory model that real pools are built on,
and then to benchmark it honestly against established libraries.

> Status: work in progress. The core pool, tests and a benchmark suite
> comparing many pool variants are done, as are a second pool with work
> stealing and a [comparison with oneTBB, Taskflow,
> BS::thread_pool and Asio](#results-stage-21-established-libraries). All benchmarks were run on one Windows 11 desktop;
> Linux is built and tested in CI only.

## Features

- Fixed-size pool of `std::jthread` workers
- `submit(f, args...)` returns a `std::future<R>`; arguments are
  decay-copied, so tasks never hold dangling references
- `post(f, args...)`: the same without a future (no `packaged_task`), for
  fire-and-forget work; like `std::thread`, an exception escaping a posted
  task calls `std::terminate`
- `post_batch(range)`: `post` for every callable in a range under a single
  lock; the tasks stay together and in order, and either all or none are
  queued
- Exceptions thrown by a task are captured and rethrown from
  `future::get()`; a throwing task never kills a worker
- Move-only, type-erased `Task` wrapper (needed because `packaged_task`
  is move-only, and `std::function` is not until C++23) with a 24-byte
  inline buffer: small callables, including every `packaged_task`, need
  no heap allocation of their own
- Cooperative shutdown with `std::jthread` / `std::stop_token`: workers
  sleep on a plain `std::condition_variable` and one `std::stop_callback`
  per worker wakes them on stop
- Explicit, idempotent `shutdown()` with **drain** semantics: all accepted
  tasks run before workers exit; `submit()` after shutdown throws
- `WorkStealingPool`: a second pool with the same interface, for tasks that
  create tasks (divide and conquer). Every worker has its own queue and
  idle workers steal from the others. `wait(future)` lets a task wait for
  its subtasks: the worker runs other tasks meanwhile, so nothing deadlocks

| | `ThreadPool` | `WorkStealingPool` |
|---|---|---|
| Use it when | tasks come from outside the pool | tasks create most of the tasks |
| Start order | submission order | no overall order |
| Tasks submitted by tasks during shutdown | throw | accepted and run |
| A task may wait for its own subtasks | no (can deadlock) | yes, with `wait()` |

## Usage

```cpp
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>
#include "thread_pool/thread_pool.hpp"

int main() {
    thread_pool::ThreadPool pool(4);

    auto sum = pool.submit([](int a, int b) { return a + b; }, 20, 22);
    std::cout << sum.get() << '\n';  // 42

    std::atomic<int> hits{0};
    pool.post([&hits] { ++hits; });  // no future; completion seen at shutdown

    auto hit = [&hits] { ++hits; };
    std::vector<decltype(hit)> batch(100, hit);
    pool.post_batch(batch);             // one lock for all; copies them
    pool.post_batch(std::move(batch));  // or moves them

    auto bad = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    try {
        bad.get();
    } catch (const std::exception& e) {
        std::cout << "caught: " << e.what() << '\n';
    }
}   // destructor drains queued tasks, then joins the workers
```

Tasks that create tasks, with `WorkStealingPool`:

```cpp
#include <atomic>
#include <iostream>
#include <numeric>
#include <vector>
#include "thread_pool/work_stealing_pool.hpp"

void add_up(thread_pool::WorkStealingPool& pool, const int* first, const int* last,
            std::atomic<long long>& total) {
    while (last - first > 10'000) {  // split off the right half as a task
        const int* mid = first + (last - first) / 2;
        pool.post([&pool, mid, last, &total] { add_up(pool, mid, last, total); });
        last = mid;
    }
    total += std::accumulate(first, last, 0LL);
}

int main() {
    std::vector<int> v(1'000'000, 1);
    std::atomic<long long> total{0};
    thread_pool::WorkStealingPool pool(4);
    pool.post([&] { add_up(pool, v.data(), v.data() + v.size(), total); });
    pool.shutdown();             // also runs the tasks that tasks create
    std::cout << total << '\n';  // 1000000
}
```

A task that needs results from its subtasks waits with `wait()`:

```cpp
#include <iostream>
#include "thread_pool/work_stealing_pool.hpp"

long fib(thread_pool::WorkStealingPool& pool, int n) {
    if (n < 20) return n < 2 ? n : fib(pool, n - 1) + fib(pool, n - 2);
    auto a = pool.submit([&pool, n] { return fib(pool, n - 1); });
    const long b = fib(pool, n - 2);
    pool.wait(a);  // runs other tasks until a is ready
    return a.get() + b;
}

int main() {
    thread_pool::WorkStealingPool pool(4);
    std::cout << pool.submit([&pool] { return fib(pool, 30); }).get() << '\n';  // 832040
}
```

Rules for `wait()` inside a task: wait only for tasks that this task, or
one it created, submitted to the same pool; do not hold a mutex that other
tasks lock; and stop splitting at a sensible size, since tasks run while
waiting are nested on the worker's stack. Without `wait()`, in either pool,
a task that blocks on another task's future can deadlock the pool once
every worker blocks that way.

For very small subtasks, oneTBB and Taskflow are much faster than `wait()`
(Stage 21); with 16,384-element leaves in a parallel sort the difference is
small.

## Project layout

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
    batch_latency.cpp      how long single posts wait while another thread
                           posts large batches (Stage 17)
docs/build.md              build, test, sanitizer and benchmark commands
docs/ci.md                 GitHub Actions: what runs, how to watch, trigger
                           and read a run
.github/workflows/ci.yml   CI: Linux sanitizers, Linux/Windows builds and tests
docs/results/              raw benchmark output behind the tables below
docs/figures/              charts drawn from docs/results by tools/plot_bench.py
tools/plot_bench.py        plots benchmark logs or JSON (Python, matplotlib)
tsan.supp                  ThreadSanitizer suppression file for the sanitizer
                           build option (not yet used by the author)
```

## Build and test

Requires CMake 3.20 or newer (the declared minimum) and a C++20 compiler.
Full per-toolchain commands, including benchmarks, are in
[docs/build.md](docs/build.md). The short version:

```powershell
# MSVC (multi-config generator: name the configuration)
cmake -S . -B build
cmake --build build --config Release -j
ctest --test-dir build -C Release --output-on-failure

# MinGW-w64 GCC
cmake -S . -B build-gcc -G Ninja -DCMAKE_CXX_COMPILER=g++
cmake --build build-gcc -j
ctest --test-dir build-gcc --output-on-failure
```

### Verified environment

The toolchains and all benchmark results below are from one machine:
Windows 11, AMD Ryzen 9 9900X. Linux builds and sanitizer runs happen only
on GitHub Actions (see "Continuous integration" below). macOS has not been
tried.

| Toolchain | Tests | Benchmarks |
|---|---|---|
| MSVC 19.51 (Visual Studio 2026 Build Tools) | pass | run |
| MinGW-w64 GCC 14.2.0 | pass | run |
| Clang 19.1.7 (installed alongside GCC in the same MinGW directory, using libstdc++) | pass | run |

Clang needs `-femulated-tls` to link anything that uses `std::future`;
CMake adds it automatically (see
[docs/build.md](docs/build.md#known-cross-toolchain-differences-not-bugs)).
The CMake option for sanitizer builds (`-DTHREAD_POOL_SANITIZE=...`) exists
but cannot be used on this machine: with these MinGW-w64 toolchains, GCC
fails to link `thread`, `address` and `undefined`, and Clang rejects
`thread` and fails to link `address` (only `undefined` links). With MSVC
the option is ignored. Sanitizers therefore run on Linux in CI.

### Continuous integration

A GitHub Actions workflow ([docs/ci.md](docs/ci.md)) builds and runs
`ctest` (`task_test`, `thread_pool_test`, `post_batch_test`,
`post_terminate_test`, `post_batch_terminate_test`, the same four pool
tests for `WorkStealingPool`, `work_stealing_pool_test`,
`baseline_pool_test`) on every push to `main`. Run #24 (commit `372d5f8`,
the first with `WorkStealingPool::wait`, Stage 20) passed all 11 jobs. Earlier
milestones: run #23 (commit `b55d886`), the first with `WorkStealingPool`
(Stage 19); run #22 (commit `24ccc47`, Stage 18); run #21 (commit `3a9f420`, Stage 17); run #20 (commit `6ed1bc8`), the first
passing run with `post_batch` (Stage 16); run #18 (commit `b4375a9`, Stage 15); run #17 (commit
`0a049f1`), the fixed `ThreadPool` layout of Stage 14;
run #16 (commit `16a3ecf`), `layout_probe` and the
`BasicTask` template (Stage 13); run #15 (commit `7261810`), `RingQueue` and
its test (Stage 12); run #14 (commit `2f696d1`), the benchmark thread pinning of
Stage 11; run #12 (commit `2ad39ed`), the
small-buffer `Task` of Stage 10 and `task_test`; run #10 (commit
`9420db8`), `Task` built under the lock (Stage 9); run #6 (commit `8b9b0a4`), the `stop_callback` design of
Stage 7; the first passing run, #2 (commit `9e5c405`), the earlier
`condition_variable_any` design:

| Platform | Compilers | Build | Result |
|---|---|---|---|
| Ubuntu 24.04 | GCC, Clang | Debug + ThreadSanitizer | pass |
| Ubuntu 24.04 | GCC, Clang | Debug + AddressSanitizer (leak checks on) | pass |
| Ubuntu 24.04 | GCC, Clang | Debug + UndefinedBehaviorSanitizer (halt on first finding) | pass |
| Ubuntu 24.04 | GCC, Clang | Release, plus a benchmark smoke run | pass |
| Windows Server 2022 | MSVC | Release, plus a benchmark smoke run | pass |
| Windows Server 2022 | MSYS2 UCRT64 GCC, Clang (libstdc++) | Release | pass |

What this does and does not show:

- The runners use their own compiler versions (Ubuntu 24.04's and MSYS2's
  defaults at the time of the run, the runner image's Visual Studio), not
  the versions in the table above.
- A sanitizer only checks what the tests execute, and ThreadSanitizer only
  sees interleavings that happen in that run. One clean run per
  configuration is evidence, not proof, of no data races.
- `tsan.supp` hides one known false positive in libstdc++'s exception
  handling (`std::__future_base::_Result`); nothing else is suppressed.
- Benchmark numbers from the runners are not used (shared virtual
  machines; the smoke run only checks that `micro_bench` runs).

## Design notes

- **Shutdown drains.** Workers exit only when stop is requested *and* the
  queue is empty, so every accepted task runs. Cancelling instead of
  draining is a possible later policy.
- **Order inside `shutdown()` matters.** The `stopping_` flag is set under
  the mutex *before* stop is requested, so no task can be enqueued after a
  worker has decided to exit.
- **`workers_` is the last member.** Members are destroyed in reverse
  order, so the jthreads (which request stop and join) are torn down
  before the queue, mutex and condition variable they use. This also makes
  a constructor that fails partway clean up correctly.
- **The pool starts at a cache line, with its members at fixed
  positions** (since Stage 14): `stopping_` at byte 0 (`alignas(64)`), the
  queue at byte 16, then the mutex and condition variable. On MSVC,
  throughput at 1 to 4 workers depends on that position, and it used to
  change with the pool's address. `alignof(ThreadPool)` is therefore 64.
- **A plain `condition_variable` plus one `stop_callback` per worker**
  (since Stage 7). The callback locks the queue mutex, releases it, then
  calls `notify_all()`. The brief lock is what prevents a lost wake-up: a
  worker that has checked the queue but not yet gone to sleep still holds
  the mutex, so the notify cannot slip in between. Until Stage 7,
  `ThreadPool` used `condition_variable_any::wait(lock, stop_token,
  pred)`, where the standard library provides that guarantee; Stages 5 and
  6 showed it registered a `stop_callback` on every call (once per task,
  under the queue mutex) and that `condition_variable_any::notify_one`
  locks a hidden mutex. The design was first tested as `StopCbPool`,
  including under ThreadSanitizer in CI.
- **Skipping notifies is safe only under the queue mutex.** `SkipNotifyPool`
  reads its sleeper count in the same critical section as the push. A
  worker about to sleep then either sees the new task or is already
  counted; extra notifies are possible, missing ones are not. Reading the
  count outside the lock would be a data race (the test suite does not
  detect it in plain runs). ThreadSanitizer in CI reports no race in the
  current version, which reads the count under the lock; the
  outside-the-lock variant has not been written or tested.
- **The `Task` is built under the queue mutex** (since Stage 9). The
  callable and its arguments are copied or moved into a closure before
  the lock is taken, so a large argument does not lengthen the critical
  section; only the `Task` (its heap allocation and a move of the
  closure) is built inside it. Building the whole `Task` before the lock
  made `ThreadPool` up to 2.6x slower with `post` on MSVC at 1 to 4
  workers (Stages 8 and 9). `enqueue` is therefore a template in the
  header; the rest of the pool is in `src/thread_pool.cpp`.
- **Small-buffer `Task`** (since Stage 10). A callable of at most 24
  bytes (three pointers), needing no more than pointer alignment and with
  a `noexcept` move constructor is built inside the `Task`; anything else
  goes to the heap and the `Task` keeps the pointer. Type erasure is a
  static table of three function pointers (invoke, relocate, destroy) per
  callable type and storage kind, instead of a virtual base class, which
  needed a heap object to carry its vtable pointer. The `noexcept`-move
  condition keeps the `Task`'s own moves `noexcept`. `sizeof(Task)` grew
  from 8 to 32 bytes. Since Stage 13 the buffer size is a template
  parameter (`detail::BasicTask<N>`, with `Task` the 24-byte one), so the
  benchmarks can measure other sizes.
- **Cost per task**: with `post` and a small callable, no heap
  allocation of its own (the queue's own block allocations aside); with
  `submit`, one (the `packaged_task` shared state; the `packaged_task`
  itself, 16 bytes in libstdc++ and 24 in MSVC's library, fits inline).
  Plus one indirect call to run it. This has not been profiled.
- **`post` terminates on an escaping exception.** It has no future to carry
  the exception, so the task is wrapped in a `noexcept` lambda and an
  exception calls `std::terminate`, as with `std::thread`. Catch inside the
  task if it can throw.
- **`post_batch` builds its tasks before taking the lock** (since Stage
  16), in a temporary vector, and only moves them into the queue under
  it. The range is user code: iterating it under the lock could deadlock
  if it uses the pool. The cost is the vector's allocation, which makes a
  batch of one slower than `post`. If the queue runs out of memory
  part-way, the tasks already added are taken back off, which is why the
  queue is a `std::deque` rather than a `std::queue`. A batch smaller
  than the worker count wakes one worker per task, a larger one all.
- **`WorkStealingPool`: sleeping with many queues** (Stage 19). Each
  worker's queue has its own mutex, so the shared mutex no longer rules out
  a missed wake-up. A push writes the queue's size and then reads the
  number of sleepers; a worker going to sleep raises that number and then
  reads every size. All four are sequentially consistent, so at least one
  side sees the other. A pusher that sees a sleeper locks and unlocks the
  shared mutex before notifying, for the reason given above.
- **`WorkStealingPool`: shutdown ends when every worker sleeps.** A worker
  without work must not leave while a task still runs, since that task may
  create more. When all are asleep, nothing runs and nothing is queued.
  Rejecting tasks submitted by tasks, as `ThreadPool` does, would call
  `std::terminate` in a half-finished divide-and-conquer task.
- **`WorkStealingPool::wait`: hearing about a result** (Stage 20). A future
  becomes ready inside the standard library, which cannot notify the pool.
  So after each task a worker checks whether someone waits, and wakes them.
  The check sits under a lock the worker takes anyway to get its next task;
  only a worker about to steal, or leaving `wait()`, pays for an atomic
  operation. A waiting worker takes from its own queue first, where its
  subtask most likely is. It also looks again every 10 ms, for futures that
  no task of this pool makes ready.
- **`WorkStealingPool::wait`: only for one's own subtasks.** If a worker
  waiting in task A picks up task B, and B waits for A, neither can go on:
  A lies underneath B on the same stack. That cannot happen while every
  task waits only for its descendants.
- **`WorkStealingPool`: every 64th task a worker looks at the shared queue
  first**, so tasks that keep creating tasks cannot hold up tasks from
  outside forever. The value was not tuned.

## Benchmarks

The suite measures the pool's own overhead using **empty tasks**, so it is
a worst case for scheduling cost, not a model of real workloads. The
benchmarks run against pools that share the same single-mutex queue,
`Task` type and `packaged_task` futures and differ only in thread and
wake-up machinery:

| Pool | Threads | Wake-up |
|---|---|---|
| `ThreadPool` (TP) | `std::jthread` | since Stage 7 as SCB; Stages 1 to 6 measured the old design, `condition_variable_any` with a stop token (now `AnyTokenPool`). Until Stage 9 it built the `Task` before taking the lock (as `ReplicaPool`) |
| `CvPool` (CV) | `std::thread` | `condition_variable` + `bool` stop flag |
| `StopCbPool` (SCB) | `std::jthread` | `condition_variable` + `stop_callback` |
| `SkipNotifyPool` (Skip) | as SCB | as SCB, but `submit` notifies only if a worker is registered as sleeping |
| `SpinPool` (Spin) | as SCB | as Skip, plus a worker polls the queue size for up to 1000 pause instructions before sleeping |
| `AnyCbPool` (AnyCb, Stages 5 and 6) | as SCB | as SCB, but with `condition_variable_any` |
| `AnyTokenPool` (AnyTok, Stages 5 to 7) | as SCB | `condition_variable_any::wait(lock, stop_token, pred)`, no `stop_callback` of its own: `ThreadPool`'s mechanism before Stage 7 |
| `AnyTokenGuardPool` (Guard, Stage 6 only) | as SCB | as AnyTok, but the stop-token `wait` is called only when the queue is empty |
| `HeapTaskPool`, `HeapOutsidePool` (Stage 10 only) | as SCB | SCB and `OutsidePool` with the heap-only `Task` of Stages 1 to 9 (`HeapTask`); every other pool uses the small-buffer `Task` since Stage 10 |
| `OutsidePool`, `CheckPool`, `CallPool`, `ReplicaPool` (Stage 8 only) | as SCB | as SCB; the submit path takes on `ThreadPool`'s remaining differences one at a time: `Task` built before the lock (Outside), `stopping_` check under the lock (Check), push through a non-inlined call (Call, plus Outside), all three (Replica) |
| `WorkStealingPool` (Stage 19) | `std::jthread` | `StealPool` as a library class, with `shutdown()`, rejection, `post_batch` and a regular look at the shared queue |
| `StealPool` (Stages 18 and 19) | as SCB | one queue and lock per worker plus a shared queue for posts from outside; idle workers steal, and a push by a worker notifies only if some worker sleeps |

Reading guide (Stages 1 to 6, old `ThreadPool`): if SCB matches CV and
both differ from TP, the cost is `condition_variable_any`. Skip against SCB isolates the notify call; Spin
against Skip isolates spinning. How to run: see
[docs/build.md](docs/build.md#benchmarks).

### Setup

- CPU: AMD Ryzen 9 9900X (12 cores / 24 threads, Zen 5); base clock 4.4 GHz,
  boost up to 5.6 GHz; 12 MiB L2 (1 MiB x12), 64 MiB L3 (reported by the
  benchmark as 2 x 32 MiB)
- OS: Windows 11
- Toolchains, all Release builds: MSVC 19.51 (MSVC STL); MinGW-w64 GCC
  14.2.0 (posix thread model, libstdc++ 14); Clang 19.1.7 (libstdc++ 14,
  built with `-femulated-tls`)
- Stages, in the order the project went through them:
  - **Stage 1, three pools** (TP, CV, SCB). Counter benchmark and
    thread-per-task baseline (one run each); futures and round trip on
    GCC and MSVC twice, on Clang once.
  - **Stage 2, wake-up experiments**: five pools, futures and round trip
    only. Each toolchain twice: invocation 1 as normal, invocation 2 with
    `--benchmark_enable_random_interleaving=true` (rows print in shuffled
    order). MSVC also had two earlier invocations in this stage from a
    stale build without Skip and Spin; they are used only for the TP, CV
    and SCB comparison.
  - **Stage 3, where the time goes**: five pools, futures benchmark only,
    with two new counters (`submit_share`, `notify_share`, see below).
    Fresh builds of the current code; each toolchain twice, strictly one
    process at a time, in the order GCC, Clang, MSVC, GCC, Clang, MSVC
    (about 13 minutes in all). Run from a Claude Code session on the same
    machine; the machine was not otherwise controlled.
  - **Stage 4, the cost of the future**: five pools, two benchmarks that
    differ only in `submit` (future built and discarded,
    `BM_Throughput_Counter`) versus `post` (no future,
    `BM_Throughput_Post`). Fresh builds of the current code; each
    toolchain twice, strictly one process at a time, in the order GCC,
    Clang, MSVC, GCC, Clang, MSVC (about 25 minutes in all). Run from a
    Claude Code session; the machine was not otherwise controlled.
  - **Stage 5, the cost of `condition_variable_any`**: `post` throughput
    for `StopCbPool`, `AnyCbPool`, `AnyTokenPool` and `ThreadPool`, plus
    five single-call benchmarks (one thread, no contention). Same
    procedure as Stage 4: fresh builds, each toolchain twice, strictly
    one process at a time, GCC, Clang, MSVC, GCC, Clang, MSVC (about 11
    minutes in all), from a Claude Code session on an otherwise
    uncontrolled machine.
  - **Stage 6, a guarded stop-token wait**: `post` throughput for
    `StopCbPool`, `AnyCbPool`, `AnyTokenPool`, `AnyTokenGuardPool` and
    `ThreadPool`. Same procedure (fresh builds, each toolchain twice, one
    process at a time, GCC, Clang, MSVC, GCC, Clang, MSVC, about 11
    minutes in all).
  - **Stage 7, `ThreadPool` after the switch**: `submit`
    (`BM_Throughput_Counter`) and `post` throughput for the new
    `ThreadPool`, with `AnyTokenPool` (the old mechanism) and `StopCbPool`
    in the same run. Same procedure (about 15 minutes in all).
  - **Stage 7 reproduction**: the same benchmarks, three more
    invocations per toolchain (invocations 3 to 5) in a later session,
    from fresh builds of the same library code. One process at a time,
    GCC, Clang, MSVC, three times over, about 21 minutes in all.
  - **Stage 8, `ThreadPool`'s remaining differences**: `post` throughput
    at 1, 2, 4 and 24 workers for `StopCbPool`, `ThreadPool` and the four
    Stage 8 pools. Fresh builds, three invocations per toolchain, one
    process at a time (GCC, Clang, MSVC, three times over), about 14
    minutes in all.
  - **Stage 9, `ThreadPool` with the `Task` built under the lock**: `post`
    and `submit` (`BM_Throughput_Counter`) throughput at 1, 2, 4 and 24
    workers for the new `ThreadPool`, `StopCbPool` and `ReplicaPool`
    (`ThreadPool`'s submit path before Stage 9, the same-run reference
    for the old version). Same procedure as Stage 8, about 14 minutes in
    all.
  - **Stage 10, the small-buffer `Task`**: `post` throughput at 1, 2, 4
    and 24 workers for `ThreadPool`, `StopCbPool`, `OutsidePool`,
    `HeapTaskPool` and `HeapOutsidePool`, and `submit` throughput for
    `ThreadPool`, `StopCbPool` and `HeapTaskPool`. Fresh builds, six
    invocations per toolchain in one session (two batches of three, one
    process at a time), about 40 minutes in all.
  - **Stage 11, thread placement**: `post` throughput at 1, 2 and 4
    workers for `ThreadPool`, `StopCbPool` and `HeapTaskPool` in three
    layouts, chosen with `BENCH_PIN` (see
    [docs/build.md](docs/build.md#pinning)): unpinned; `same`, the
    submitting thread and every worker pinned to separate cores of one
    six-core L3 group; `cross`, the submitting thread on one group and the
    workers on the other. One logical processor per core, so no two pinned
    threads share a core. Three invocations per toolchain, layout order
    rotated between invocations, one process at a time, about 17 minutes.
  - **Stage 12, the queue**: `post` throughput at 1, 2 and 4 workers for
    `StopCbPool` and `HeapTaskPool` (both `std::queue`, that is
    `std::deque`) and `RingPool` and `HeapRingPool` (the same pools with
    `RingQueue`), pinned `same` and `cross`. Three invocations per
    toolchain, layout order alternated, one process at a time, about 15
    minutes.
  - **Stage 13, `Task` size and the MSVC levels**, three runs, one
    process at a time:
    - `post` throughput at 1, 2 and 4 workers, pinned `same` and
      `cross`, for the 32-byte `Task` (`StopCbPool`, `RingPool`), a
      16-byte one with an 8-byte buffer (`Small16Pool`, `Ring16Pool`)
      and the heap-only one (`HeapTaskPool`, `HeapRingPool`); three
      invocations per toolchain, about 22 minutes (`stage13_size_*`).
    - MSVC only: `StopCbPool`, `RingPool` and `HeapTaskPool` at 2 and 4
      workers, pinned `same`, in 15 separate processes of 3 repetitions
      each (`stage13_levels_*`).
    - `layout_probe` (see [docs/build.md](docs/build.md)): the same loop
      with the pool built at each 8-byte offset within a cache line, the
      benchmark's counter either just before the pool or on its own
      lines, pinned to one group on Windows; 3 processes on MSVC, 2 on GCC
      and Clang (`stage13_layout_*`).
  - **Stage 14, `ThreadPool`'s layout**, one process at a time, pinned
    `same` unless stated:
    - `layout_probe` with the unchanged `ThreadPool`, 3 processes, and
      with the new one, 1 process, MSVC (`stage14_layout_*`).
    - Candidate layouts in a scratch copy of `ThreadPool`, `post` at 1, 2
      and 4 workers, `same` and `cross`, medians of 5 short runs per
      process; two runs of 3 to 5 alternating rounds
      (`stage14_variants_*`).
    - `micro_bench` built before and after the change, run alternately
      with 3 repetitions: `post` on MSVC in 12 processes each
      (`stage14_levels_*`); `post` on GCC and Clang and `submit` on all
      three, 5 invocations each (`stage14_check_*`); 24 workers, not
      pinned, 3 invocations each (`stage14_w24_*`).
  - **Stage 15, the queue at a fixed layout**: `StopCbPool`
    (`std::deque`) against `RingPool` (`RingQueue`), both built by
    `micro_bench` at a fixed position within a cache line
    (`benchmarks/placement.hpp`, used for every pool from this stage on).
    `post` and `submit` pinned `same` and `cross` at 1, 2 and 4 workers
    and not pinned at 8 and 24; `post` after a burst of 1,000,000 queued
    tasks (`BM_Throughput_Post_AfterBurst`), pinned `same`. Five
    invocations per toolchain of 3 repetitions, randomly interleaved, one
    process at a time.
  - **Stage 16, `post_batch`**: `BM_Throughput_PostBatch` posts the same
    10,000 tasks as `BM_Throughput_Post`, in calls of 1, 10, 100, 1,000 or
    10,000. Pinned `same` and `cross` at 1, 2 and 4 workers and not
    pinned at 8 and 24; `StopCbPool` with `post` in the same runs. Five
    invocations per toolchain as in Stage 15 (`stage16_batch_*`).
  - **Stage 17, waiting beside a batch**: `batch_latency` (see
    [docs/build.md](docs/build.md)). One thread submits a burst of
    100,000 empty tasks with `post` in a loop or with `post_batch` in
    calls of 100 to 100,000; meanwhile another posts one task about every
    5 µs and times it. 100 bursts per variant in random order, 1 and 4
    workers, pinned `same` and `cross`, 3 invocations per toolchain
    (`stage17_latency_*`).
  - **Stage 18, work stealing**: `BM_ForkJoin` posts one task from
    outside; it and every further task post two more until a binary tree
    of 16,383 empty tasks is complete. `BM_Throughput_Post` in the same
    runs. `ThreadPool`, `StopCbPool` and `StealPool`; pinned `same` and
    `cross` at 1, 2 and 4 workers, not pinned at 8 and 24. Five
    invocations per toolchain of 5 repetitions, randomly interleaved, one
    process at a time (`stage18_steal_*`).
  - **Stage 19, the library's `WorkStealingPool`**: as Stage 18, with
    `WorkStealingPool` in place of `StopCbPool` (`stage19_library_*`).
  - **Stage 20, `WorkStealingPool::wait`**: the cost for code that does not
    use it, by the same `micro_bench` built with the library of Stage 19
    ("before") and of Stage 20 ("after"), pinned, 5 invocations each in
    alternating order. A third set of runs repeats "before" as a control
    (`stage20_wait_*`; two earlier versions of `wait`: `stage20_first_*`,
    `stage20_second_*`; one row again, 12 invocations: `stage20_check_*`).
    `sort_bench`: a parallel merge sort of random 32-bit integers with
    leaves of at most 16,384 elements, against `std::sort`, not pinned, 3
    invocations of 5 repetitions (`stage20_sort_*`).
  - **Stage 21, established libraries**: `library_bench` with oneTBB
    2023.3.0, Taskflow 4.1.0, BS::thread_pool 5.1.0 and Asio 1.40.0 (the
    standalone version of Boost.Asio), all built by the
    same compiler with the libraries' default options. Every library has
    the given number of threads that run tasks; the benchmark's thread only
    submits and waits, except in "oneTBB, main helps". 3 invocations per
    toolchain of 5 repetitions, randomly interleaved, one process at a
    time: pinned to one L3 group at 1, 2 and 4 workers
    (`stage21_libraries_same_*`), not pinned at 4, 12 and 24
    (`stage21_libraries_none_*`), and the sort, not pinned
    (`stage21_libraries_sort_*`). The findings also use a first series,
    without Asio (`stage21_first_*`); ranges are over both.
- Raw output of every stage is in [docs/results/](docs/results/), one set
  of files per stage (`stage1_*` to `stage21_*`); the tables below were
  copied from those files.
- **Runs that overlapped with another benchmark run.** The timestamps in
  the raw output show two benchmark processes running at the same time on
  two occasions (a filtered run takes several minutes; for example GCC's
  five-pool run in Stage 2 took about 2.5 minutes):
  - Stage 1: Clang started at 12:16:57 and the full MSVC run at
    12:17:13. The **Stage 1 Clang results** are contaminated (†). The
    start of the **full MSVC run in Stage 1** (its counter table, and
    possibly its first futures invocation) overlapped too; the output does
    not show which rows, so that whole invocation is marked as possibly
    affected (‡).
  - Stage 2: Clang invocation 2 started at 14:28:39 and a stale-build
    MSVC run (stopped with Ctrl-C, no results) at 14:29:03. **Clang
    invocation 2 in Stage 2** is contaminated (†).

  These values are kept in the tables, but no conclusion below relies on
  a † value, and every conclusion that uses a ‡ value also holds without
  it. From now on only one benchmark process runs at a time.
- Method: 5 repetitions per invocation, mean values; a single thread
  submits all tasks (10,000 per iteration). A warning sign (⚠) marks values
  whose coefficient of variation (cv) is 5% or more; treat those as
  unreliable.
- **Reproducibility rule:** cv measures spread inside one process only. A
  result is stated as a finding below only if it held in more than one
  separate invocation with cv under 5% on the rows compared. Single
  invocations are observations.
- Not controlled: no thread pinning, and the benchmark does not fix CPU
  boost or power settings.
- Compare pools *within* an invocation. Absolute levels moved between runs
  (see below), and absolute numbers across toolchains mostly reflect the
  platform's mutex and condition variable implementations.

### Results: Stage 1, three pools

The counter benchmark and the thread-per-task baseline were run once and
have not been repeated. The MSVC values come from the run that partly
overlapped with a Clang run (‡, see [Setup](#setup)).

**Throughput, completion tracked by counter (tasks/sec)**

| Workers | MSVC TP ‡ | MSVC CV ‡ | MSVC SCB ‡ | GCC TP | GCC CV | GCC SCB |
|---|---|---|---|---|---|---|
| 1 | 3.65M | 3.67M ⚠ | 3.40M | 2.56M ⚠ | 3.24M ⚠ | 2.72M |
| 2 | 2.49M | 3.35M ⚠ | 2.26M ⚠ | 2.07M ⚠ | 2.67M ⚠ | 2.36M ⚠ |
| 4 | 1.11M ⚠ | 2.29M ⚠ | 1.52M ⚠ | 408k ⚠ | 891k ⚠ | 888k ⚠ |
| 8 | 429k | 398k ⚠ | 395k ⚠ | 92.4k ⚠ | 143k ⚠ | 202k ⚠ |
| 16 | 373k ⚠ | 368k | 376k | 87.8k ⚠ | 92.1k | 90.0k |
| 24 | 322k ⚠ | 361k | 368k | 100k ⚠ | 123k ⚠ | 90.7k |

Clang was not run for this benchmark.

**One OS thread created and joined per task:** MSVC 48.0 µs ‡, GCC 58.5 µs ⚠.
An earlier run on Clang measured 65.5 µs (not repeated).

<details>
<summary>Stage 1 futures and round-trip tables (three pools)</summary>

Latest of two invocations on MSVC and GCC; one invocation on Clang. The
Clang run overlapped with an MSVC benchmark run and is contaminated (†,
see [Setup](#setup)).

| Workers | MSVC TP | MSVC CV | MSVC SCB | GCC TP | GCC CV | GCC SCB | Clang TP † | Clang CV † | Clang SCB † |
|---|---|---|---|---|---|---|---|---|---|
| 1 | 2.68M ⚠ | 6.56M | 6.62M | 2.76M | 1.54M | 1.51M | 2.44M ⚠ | 1.98M | 1.65M ⚠ |
| 2 | 2.21M ⚠ | 3.01M ⚠ | 3.20M ⚠ | 2.18M | 2.43M ⚠ | 1.95M ⚠ | 2.06M ⚠ | 1.90M ⚠ | 1.93M ⚠ |
| 4 | 972k ⚠ | 1.36M ⚠ | 1.60M ⚠ | 689k | 1.28M ⚠ | 915k ⚠ | 455k ⚠ | 639k ⚠ | 432k ⚠ |
| 8 | 385k | 412k ⚠ | 398k ⚠ | 156k ⚠ | 380k ⚠ | 219k ⚠ | 142k ⚠ | 105k ⚠ | 112k ⚠ |
| 16 | 352k | 382k | 389k | 90.5k | 89.1k | 89.2k | 117k | 88.7k | 91.1k ⚠ |
| 24 | 305k | 384k | 386k | 89.3k | 87.3k | 88.4k | 104k ⚠ | 95.7k ⚠ | 89.4k |

Idle round trip, run 1 / run 2 (µs):

| Toolchain, workers | TP | CV | SCB |
|---|---|---|---|
| MSVC, 1 | 0.87 ‡ / 0.87 | 0.86 ‡ / 0.79 | 0.85 ‡ / 0.79 |
| MSVC, 4 | 9.9 ⚠ ‡ / 9.7 ⚠ | 9.6 ⚠ ‡ / 5.9 ⚠ | 9.4 ⚠ ‡ / 6.2 ⚠ |
| GCC, 1 | 9.2 ⚠ / 11.6 | 8.7 ⚠ / 12.0 | 12.1 / 8.1 ⚠ |
| GCC, 4 | 9.2 ⚠ / 12.0 | 10.5 ⚠ / 9.8 ⚠ | 13.5 ⚠ / 10.5 ⚠ |
| Clang, 1 (one run) † | 15.0 ⚠ | 16.6 | 13.0 ⚠ |
| Clang, 4 (one run) † | 16.7 | 15.4 ⚠ | 12.0 ⚠ |

</details>

<details>
<summary>Before Stage 1: earliest two-pool run (superseded)</summary>

Measured before `StopCbPool` existed. Several values differ substantially
from later runs (for example MSVC TP at 1 worker with futures: 4.51M here
versus 2.0M to 4.3M later), which is the run-to-run variation described in
the findings.

**Throughput, completion tracked by counter (tasks/sec)**

| Workers | MSVC TP | MSVC CV | GCC TP | GCC CV | Clang TP | Clang CV |
|---|---|---|---|---|---|---|
| 1 | 3.99M | 6.83M ⚠ | 2.54M ⚠ | 2.82M | 2.51M ⚠ | 3.29M |
| 2 | 2.58M ⚠ | 3.00M ⚠ | 2.71M | 2.36M ⚠ | 2.02M ⚠ | 3.17M |
| 4 | 867k ⚠ | 1.65M ⚠ | 497k ⚠ | 822k | 336k ⚠ | 1.10M ⚠ |
| 8 | 408k ⚠ | 398k ⚠ | 98.7k ⚠ | 148k ⚠ | 99.1k ⚠ | 286k ⚠ |
| 16 | 356k | 401k ⚠ | 170k | 94.5k | 148k ⚠ | 121k ⚠ |
| 24 | 314k | 393k | 142k ⚠ | 93.8k | 163k | 94.8k |

**Throughput, every future collected and waited on (tasks/sec)**

| Workers | MSVC TP | MSVC CV | GCC TP | GCC CV | Clang TP | Clang CV |
|---|---|---|---|---|---|---|
| 1 | 4.51M | 6.41M | 1.71M | 1.46M | 1.71M | 2.88M |
| 2 | 1.91M ⚠ | 3.32M ⚠ | 1.48M ⚠ | 2.01M ⚠ | 2.03M ⚠ | 3.47M |
| 4 | 737k ⚠ | 1.76M ⚠ | 377k ⚠ | 891k ⚠ | 685k ⚠ | 1.28M |
| 8 | 381k ⚠ | 404k ⚠ | 96.2k ⚠ | 211k ⚠ | 184k | 314k |
| 16 | 355k ⚠ | 402k | 91.3k | 96.6k ⚠ | 167k | 167k |
| 24 | 322k | 391k | 92.1k | 92.0k | 165k | 167k |

**Idle round trip and baseline**

| Benchmark | MSVC TP | MSVC CV | GCC TP | GCC CV | Clang TP | Clang CV |
|---|---|---|---|---|---|---|
| 1 worker | 0.98 µs | 0.90 µs ⚠ | 10.9 µs | 10.7 µs | 9.0 µs | 8.4 µs ⚠ |
| 4 workers | 11.1 µs ⚠ | 11.3 µs | 11.2 µs | 10.5 µs | 8.0 µs ⚠ | 9.2 µs ⚠ |
| Thread per task | 50.5 µs ⚠ | | 48.6 µs | | 65.5 µs | |

</details>

### Results: Stage 2, wake-up experiments (five pools)

Tasks per second, invocation 1 of each toolchain (higher is better).

**MSVC**

| Workers | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| 1 | 3.16M ⚠ | 6.37M | 6.19M | 6.37M | 6.27M |
| 2 | 2.50M ⚠ | 5.38M | 3.44M ⚠ | 2.88M ⚠ | 2.97M ⚠ |
| 4 | 923k ⚠ | 3.12M | 1.71M ⚠ | 1.40M ⚠ | 968k ⚠ |
| 8 | 417k ⚠ | 427k ⚠ | 404k ⚠ | 398k ⚠ | 535k ⚠ |
| 16 | 360k | 397k | 397k | 385k | 464k ⚠ |
| 24 | 314k | 390k | 388k | 379k | 436k |

**MinGW GCC**

| Workers | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| 1 | 2.73M ⚠ | 1.43M | 1.52M | 1.42M | 1.39M |
| 2 | 2.21M | 2.17M ⚠ | 2.19M ⚠ | 2.06M ⚠ | 1.91M ⚠ |
| 4 | 458k ⚠ | 1.11M ⚠ | 992k ⚠ | 690k | 666k ⚠ |
| 8 | 117k ⚠ | 175k ⚠ | 258k ⚠ | 154k ⚠ | 193k ⚠ |
| 16 | 164k | 87.1k | 91.7k ⚠ | 91.0k | 100k |
| 24 | 102k ⚠ | 87.0k | 91.1k | 91.4k | 101k |

**Clang**

| Workers | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| 1 | 2.78M | 2.26M ⚠ | 2.39M ⚠ | 2.72M | 2.64M |
| 2 | 2.26M | 3.00M ⚠ | 3.42M | 2.91M | 2.93M |
| 4 | 359k ⚠ | 1.44M ⚠ | 1.26M | 1.11M | 834k ⚠ |
| 8 | 99.0k ⚠ | 321k ⚠ | 302k ⚠ | 320k ⚠ | 231k ⚠ |
| 16 | 170k | 158k | 161k | 161k | 156k ⚠ |
| 24 | 165k | 163k | 162k | 159k | 158k |

**Idle round trip** (submit one task to a sleeping pool and wait), in µs,
invocation 1 / invocation 2. Clang invocation 2 is contaminated (†, see
[Setup](#setup)).

| Toolchain, workers | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| MSVC, 1 | 0.82 / 0.92 ⚠ | 0.82 / 0.87 | 0.83 / 0.85 | 1.04 ⚠ / 0.88 | 0.60 ⚠ / 0.49 ⚠ |
| MSVC, 4 | 8.66 ⚠ / 10.83 ⚠ | 10.11 ⚠ / 10.23 ⚠ | 9.32 ⚠ / 9.51 ⚠ | 11.79 ⚠ / 9.18 ⚠ | 1.61 ⚠ / 1.99 ⚠ |
| GCC, 1 | 11.45 / 11.27 | 11.28 / 10.33 ⚠ | 11.72 / 10.74 | 12.07 ⚠ / 9.70 ⚠ | 9.76 / 9.52 ⚠ |
| GCC, 4 | 11.29 ⚠ / 11.14 | 11.79 / 10.49 | 11.77 / 10.75 | 11.92 ⚠ / 10.73 ⚠ | 9.02 ⚠ / 8.09 ⚠ |
| Clang, 1 | 9.02 / 11.10 ⚠ † | 9.33 / 10.84 ⚠ † | 8.80 ⚠ / 10.40 ⚠ † | 8.26 ⚠ / 9.84 ⚠ † | 7.70 / 9.19 ⚠ † |
| Clang, 4 | 8.01 ⚠ / 10.32 ⚠ † | 9.09 ⚠ / 9.16 ⚠ † | 10.48 ⚠ / 11.01 ⚠ † | 6.73 ⚠ / 10.67 ⚠ † | 5.57 / 7.66 ⚠ † |

### Results: Stage 3, where the time goes

`BM_Throughput_Futures` now reports two extra counters:

- `submit_share`: the fraction of wall time spent in the submit loop, as
  opposed to waiting for the futures afterwards. Close to 1 means the
  workers finish almost as soon as the last `submit` returns, so the
  submitting thread sets the pace.
- `notify_share` (`SkipNotifyPool` and `SpinPool` only): the fraction of
  submits that called `notify_one()`.

**`submit_share`**, range over the five pools and both invocations:

| Workers | GCC | Clang | MSVC |
|---|---|---|---|
| 1 | 0.25 to 0.30 (TP 0.64 to 0.65 ⚠) | 0.26 to 0.37 (TP 0.63 to 0.68 ⚠) | 0.59 to 0.73 (TP 0.87) |
| 4 | 0.92 to 0.98 | 0.94 to 0.97 | 0.92 to 0.95 |
| 16 and 24 | 0.99 | 0.99 | 0.965 to 0.977 |

**`notify_share` of `SkipNotifyPool`**, both invocations:

| Workers | GCC | Clang | MSVC |
|---|---|---|---|
| 1 | about 0.2% | about 0.2% | 0.6% to 0.7% |
| 2 | about 0.3% | about 0.4% | 1.9% to 2.1% |
| 4 | 28% to 43% ⚠ | 44% | 75% to 76% |
| 8 | 84% to 87% | 92% to 94% | 99.9% |
| 16 | 100% | 99.9% to 100% | 100% |
| 24 | 100% | 100% | 100% |

**Futures throughput at 24 workers**, tasks per second, invocation 1 /
invocation 2:

| Toolchain | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| GCC | 93.1k / 90.3k | 93.9k / 91.7k | 94.1k / 92.5k | 93.8k / 93.1k | 159k / 153k |
| Clang | 90.3k / 111k ⚠ | 162k / 90.7k | 88.7k / 90.8k | 90.4k / 91.4k | 102k / 104k |
| MSVC | 320k / 313k | 408k / 551k | 405k / 384k | 399k / 382k | 411k / 402k |

**Charts of the same two invocations.** Each run is its own line (solid:
invocation 1, dashed: invocation 2), so the gaps between runs stay visible.
Hollow points have cv ≥ 5% (the ⚠ rows). Drawn by `tools/plot_bench.py`
from the logs in `docs/results/`; the tables above remain the reference
numbers.

![Futures throughput vs workers](docs/figures/throughput.svg)

Throughput (log scale). On GCC and Clang most pools converge on about 90k
tasks/s from 16 workers; Spin on GCC and single rows such as Clang CV in
invocation 1 sit well above that level.

![submit_share vs workers](docs/figures/submit_share.svg)

`submit_share`. From 4 workers up, every pool spends more than 90% of the
time in the submit loop, on every toolchain.

![notify_share vs workers](docs/figures/notify_share.svg)

`notify_share` of Skip and Spin. Near 0% at 1 to 2 workers, 100% from 16;
on this linear scale the 1 to 2 worker values (0.2% to 2%) are only
readable in the table above.

### Results: Stage 4, the cost of the future

`post(f)` enqueues a task without a `packaged_task` or future. The two
benchmarks run the same code (an atomic counter tracks completion) except
for `submit` versus `post`, so their ratio is the cost of the future.

**`post` ÷ `submit` throughput**, invocation 1 / invocation 2; ⚠ if either
of the two rows has cv ≥ 5%:

| Toolchain, workers | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| GCC, 1 | 1.21 ⚠ / 1.25 ⚠ | 2.07 ⚠ / 1.99 ⚠ | 1.79 / 2.02 | 2.87 / 2.58 ⚠ | 2.66 / 2.70 |
| Clang, 1 | 1.32 ⚠ / 1.21 ⚠ | 1.93 / 1.94 ⚠ | 1.85 ⚠ / 1.84 | 2.71 ⚠ / 2.22 | 2.63 ⚠ / 2.99 ⚠ |
| MSVC, 1 | 1.36 / 1.92 ⚠ | 2.69 ⚠ / 2.60 ⚠ | 2.67 / 2.46 | 2.72 / 2.51 | 2.29 / 2.71 ⚠ |
| GCC, 24 | 1.02 / 1.01 | 0.99 / 0.96 | 1.00 / 1.01 | 1.00 / 0.92 | 0.99 / 0.98 |
| Clang, 24 | 1.00 / 1.06 ⚠ | 0.96 / 0.99 | 0.96 / 1.05 ⚠ | 1.01 / 0.92 ⚠ | 0.77 / 1.23 ⚠ |
| MSVC, 24 | 0.99 / 0.92 | 1.42 / 1.08 | 1.35 / 1.10 | 1.11 ⚠ / 1.04 | 1.03 / 1.04 |

(Clang Spin at 24 workers: in invocation 1 its `submit` row sat at the
higher ~135k level and its `post` row at ~104k; in invocation 2 the
reverse. That is the run-level effect described in the findings, not
`post`.)

**`submit_share` with `post` at 1 worker**, invocation 1 / invocation 2
(all cv under 5%):

| Toolchain | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| GCC | 1.00 / 1.00 | 0.91 / 0.91 | 0.91 / 0.92 | 0.82 / 0.82 | 0.81 / 0.81 |
| Clang | 1.00 / 1.00 | 0.91 / 0.90 | 0.90 / 0.90 | 0.80 / 0.80 | 0.80 / 0.80 |
| MSVC | 1.00 / 1.00 | 0.56 / 0.56 | 0.53 / 0.57 | 0.50 / 0.55 | 0.55 / 0.55 |

`ThreadPool`'s `submit_share` with `post` was 0.997 to 1.00 at every
worker count, on every toolchain, in both invocations (cv at most 0.11%).

![post ÷ submit throughput vs workers](docs/figures/post_ratio.svg)

`post` ÷ `submit` throughput; 1x (the grey line) means no difference.
The large MSVC values at 2 to 4 workers come from ⚠ `submit` rows.

![submit_share with post vs workers](docs/figures/post_submit_share.svg)

`submit_share` with `post`: `ThreadPool` (blue) stays at 100% at every
worker count; the other pools drop below it at 1 to 2 workers (1 to 4 on
MSVC).

### Results: Stage 5, the cost of `condition_variable_any`

Stage 4 left `ThreadPool` 1.7x to 3.1x behind `StopCbPool` at 1 worker,
with `condition_variable_any` as the suspect. Both standard libraries
(libstdc++ 14.2 and MSVC 14.51 headers) show two costs in it:

- `notify_one()` locks a hidden internal mutex on every call.
- `wait(lock, stop_token, pred)`, which `ThreadPool`'s worker calls once
  per task, registers and removes a `stop_callback` on **every call**,
  even when a task is already waiting and it never sleeps (libstdc++ also
  copies a `shared_ptr<mutex>`). This happens while the worker holds the
  queue mutex.

Stage 5 measures each cost on its own, then walks from `StopCbPool` to
`ThreadPool` one change at a time.

**Single calls**, nanoseconds per call, invocation 1 / invocation 2 (one
thread, no contention; lower bounds for the cost inside a pool):

| Operation | GCC | Clang | MSVC |
|---|---|---|---|
| `notify_one`, nobody waiting, `condition_variable` | 2.02 / 2.16 | 2.06 ⚠ / 2.15 | 1.70 / 1.74 |
| `notify_one`, nobody waiting, `condition_variable_any` | 12.8 / 13.7 | 12.9 / 13.7 | 11.8 / 12.0 |
| `wait(lock, pred)`, pred already true, `condition_variable` | 0.18 / 0.19 | 0.18 / 0.19 | 0.97 / 0.95 |
| `wait(lock, pred)`, pred already true, `condition_variable_any` | 0.18 / 0.19 | 0.18 / 0.19 | 0.95 / 0.95 |
| `wait(lock, stop_token, pred)`, pred already true | 39.6 / 42.1 | 39.7 / 41.8 | 33.6 / 33.5 |

**`post` throughput relative to `StopCbPool`**, one change per column,
invocation 1 / invocation 2; ⚠ if either row has cv ≥ 5%:

| Toolchain, workers | AnyCb (cv type) | AnyTok (+ stop_token wait) | TP (+ its other differences) |
|---|---|---|---|
| GCC, 1 | 1.21 ⚠ / 0.96 ⚠ | 0.86 ⚠ / 0.61 ⚠ | 0.79 ⚠ / 0.74 ⚠ |
| Clang, 1 | 0.88 / 0.90 ⚠ | 0.52 / 0.60 ⚠ | 0.60 ⚠ / 0.79 ⚠ |
| MSVC, 1 | 0.80 / 0.80 | 0.39 / 0.39 ⚠ | 0.32 ⚠ / 0.33 |
| GCC, 24 | 1.03 / 1.04 | 1.03 / 1.07 | 0.57 / 1.05 |
| Clang, 24 | 0.98 / 1.04 | 0.95 ⚠ / 1.04 | 0.99 / 1.04 |
| MSVC, 24 | 0.78 / 0.74 | 0.48 / 0.75 | 0.75 / 0.69 |

`StopCbPool` itself at 1 worker: GCC 5.38M ⚠ and 5.70M ⚠, Clang 6.78M
and 5.54M ⚠, MSVC 17.7M and 17.2M items/s. Rows at 2 to 8 workers are
mostly ⚠ on GCC and Clang. (GCC TP at 24 workers, 0.57 then 1.05: in
invocation 1 the other three pools ran at the higher ~160k level and TP
at ~90k; in invocation 2 all four were at ~90k. That is the run-level
effect described in the findings.)

**`submit_share` at 1 worker** (all cv under 2%):

| Toolchain | SCB | AnyCb | AnyTok | TP |
|---|---|---|---|---|
| GCC | 0.91 / 0.92 | 0.99 / 0.95 | 0.99 / 1.00 | 1.00 / 1.00 |
| Clang | 0.95 / 0.91 | 0.94 / 0.95 | 1.00 / 1.00 | 1.00 / 1.00 |
| MSVC | 0.57 / 0.57 | 0.70 / 0.70 | 0.98 / 0.98 | 1.00 / 1.00 |

### Results: Stage 6, a guarded stop-token wait

Stage 5 left two candidate fixes. The small one keeps the stop-token
`wait` but calls it only when the queue is empty, so a busy worker takes
the next task without registering a `stop_callback`
(`AnyTokenGuardPool`). Stop handling is unchanged: with tasks queued the
worker keeps draining; with none, the library's `wait` wakes it on stop.
The full one is the `StopCbPool` design, which also drops
`condition_variable_any`.

**`post` throughput relative to `StopCbPool`**, invocation 1 /
invocation 2; ⚠ if either row has cv ≥ 5%:

| Toolchain, workers | AnyCb | AnyTok (today's mechanism) | Guard (small fix) | TP |
|---|---|---|---|---|
| GCC, 1 | 0.87 / 0.82 | 0.60 / 0.51 | 0.88 ⚠ / 0.82 | 0.87 ⚠ / 0.51 |
| GCC, 2 | 0.77 ⚠ / 0.83 | 0.56 ⚠ / 0.60 | 0.70 ⚠ / 0.78 | 0.45 ⚠ / 0.54 |
| Clang, 1 | 0.93 ⚠ / 0.77 | 0.60 / 0.53 | 0.85 ⚠ / 0.78 | 0.83 ⚠ / 0.50 |
| Clang, 2 | 0.65 ⚠ / 0.84 ⚠ | 0.51 ⚠ / 0.60 | 0.63 ⚠ / 0.82 | 0.40 ⚠ / 0.53 |
| MSVC, 1 | 0.82 ⚠ / 0.70 | 0.47 ⚠ / 0.40 | 0.76 ⚠ / 0.67 | 0.37 ⚠ / 0.30 |
| MSVC, 2 | 0.78 / 0.76 | 0.50 / 0.47 | 0.77 / 0.75 | 0.28 ⚠ / 0.38 |
| GCC, 24 | 1.01 / 1.02 | 1.04 / 1.02 | 1.03 / 1.03 | 1.05 / 1.02 |
| Clang, 24 | 0.96 / 1.01 | 0.93 / 1.01 | 0.98 / 1.02 | 0.91 / 1.02 |
| MSVC, 24 | 0.74 / 0.74 | 0.73 / 0.77 | 0.73 / 0.79 | 0.52 / 0.71 |

`StopCbPool` itself at 1 worker: GCC 5.08M and 8.99M, Clang 4.92M and
9.08M, MSVC 15.1M ⚠ and 17.5M items/s. The GCC and Clang pairs differ by
almost 2x between invocations while each invocation's ratios agree; that
is the run-level effect again, so compare ratios within an invocation.
Rows at 4 to 8 workers are ⚠ on GCC and Clang; at 16 workers they match
the 24-worker rows.

### Results: Stage 7, `ThreadPool` after the switch

`ThreadPool` now uses the `StopCbPool` design. Absolute levels move
between runs, so the old mechanism is measured in the same run through
`AnyTokenPool`, which waits exactly as the old `ThreadPool` did.

**New `ThreadPool` ÷ `AnyTokenPool` (the gain from the switch)**,
invocation 1 / invocation 2; ⚠ if either row has cv ≥ 5%:

| Toolchain, workers | `post` | `submit` |
|---|---|---|
| GCC, 1 | 2.15 / 2.02 ⚠ | 1.57 ⚠ / 1.74 ⚠ |
| Clang, 1 | 2.43 / 2.11 ⚠ | 1.61 / 1.82 ⚠ |
| MSVC, 1 | 1.62 / 1.68 ⚠ | 1.25 ⚠ / 1.34 ⚠ |
| GCC, 24 | 1.04 / 0.96 | 1.00 / 1.02 |
| Clang, 24 | 1.04 / 1.00 | 1.00 / 1.00 |
| MSVC, 24 | 1.88 ⚠ / 1.52 | 1.71 / 1.37 |

**New `ThreadPool` ÷ `StopCbPool`** (1.00 would mean the switch closed
the whole gap):

| Toolchain, workers | `post` | `submit` |
|---|---|---|
| GCC, 1 | 1.12 / 1.12 ⚠ | 1.16 ⚠ / 1.23 ⚠ |
| Clang, 1 | 1.19 / 1.14 ⚠ | 1.15 / 1.25 ⚠ |
| MSVC, 1 | 0.72 / 0.71 ⚠ | 0.86 ⚠ / 0.94 ⚠ |
| GCC, 24 | 1.01 / 0.97 | 0.99 / 1.00 |
| Clang, 24 | 1.00 / 0.97 | 1.00 / 0.99 |
| MSVC, 24 | 1.27 ⚠ / 1.08 | 0.98 / 1.06 |

New `ThreadPool` throughput at 1 worker with `post`: GCC 7.83M and
6.11M, Clang 8.47M and 6.18M, MSVC 12.4M and 12.0M items/s. Rows at 2 to
8 workers are mostly ⚠. One stable row stands out: Clang `submit` at 4
workers, invocation 1, where `ThreadPool` ran 2.39x faster than
`StopCbPool` (GCC agrees in direction, both invocations ⚠).

**Reproduction, invocations 1 to 5.** Invocations 1 and 2 are the tables
above; 3 to 5 ran in a later session. ⚠ if either row has cv ≥ 5%.

New `ThreadPool` ÷ `AnyTokenPool` (the gain from the switch):

| Toolchain, workers | `post` | `submit` |
|---|---|---|
| GCC, 1 | 2.15 / 2.02 ⚠ / 1.67 / 1.64 / 1.73 | 1.57 ⚠ / 1.74 ⚠ / 1.39 / 1.39 / 1.36 |
| Clang, 1 | 2.43 / 2.11 ⚠ / 1.81 / 1.85 / 1.88 | 1.61 / 1.82 ⚠ / 1.45 / 1.41 / 2.15 |
| MSVC, 1 | 1.62 / 1.68 ⚠ / 1.50 / 2.21 / 1.97 ⚠ | 1.25 ⚠ / 1.34 ⚠ / 1.18 / 1.33 / 1.35 |
| GCC, 24 | 1.04 / 0.96 / 0.98 / 0.96 / 0.99 | 1.00 / 1.02 / 0.96 / 0.96 / 0.98 |
| Clang, 24 | 1.04 / 1.00 / 0.99 / 0.99 / 0.96 | 1.00 / 1.00 / 0.97 / 0.97 / 0.96 |
| MSVC, 24 | 1.88 ⚠ / 1.52 / 1.35 / 1.42 / 1.43 | 1.71 / 1.37 / 1.30 / 1.34 / 1.32 |

New `ThreadPool` ÷ `StopCbPool`:

| Toolchain, workers | `post` | `submit` |
|---|---|---|
| GCC, 1 | 1.12 / 1.12 ⚠ / 0.87 / 0.84 / 0.88 | 1.16 ⚠ / 1.23 ⚠ / 1.10 / 1.09 / 1.08 |
| Clang, 1 | 1.19 / 1.14 ⚠ / 0.98 / 0.97 / 0.98 | 1.15 / 1.25 ⚠ / 1.09 / 1.09 / 1.11 |
| MSVC, 1 | 0.72 / 0.71 ⚠ / 0.69 / 0.77 / 0.76 | 0.86 ⚠ / 0.94 ⚠ / 0.86 ⚠ / 0.87 / 0.87 |
| MSVC, 2 | 0.80 ⚠ / 0.51 ⚠ / 0.57 / 0.61 / 0.61 | 0.82 / 0.79 ⚠ / 0.72 / 0.71 / 0.73 |
| MSVC, 4 | 0.67 ⚠ / 0.47 ⚠ / 0.41 / 0.42 / 0.42 | 0.82 / 0.78 ⚠ / 0.78 / 0.75 / 0.74 |
| Clang, 4 | 0.89 / 0.83 ⚠ / 1.02 ⚠ / 1.07 ⚠ / 1.08 | 2.39 / 2.04 ⚠ / 2.33 / 2.20 ⚠ / 2.17 ⚠ |

Throughput with `post` at 1 worker, items/s, invocation 1 then 3 to 5
(invocation 2 is lower for every pool):

| Toolchain | `ThreadPool` | `StopCbPool` | `AnyTokenPool` |
|---|---|---|---|
| GCC | 7.83M; 7.59M, 7.68M, 7.96M | 7.01M; 8.76M, 9.19M, 9.03M | 3.65M; 4.53M, 4.68M, 4.61M |
| Clang | 8.47M; 8.58M, 8.51M, 8.52M | 7.13M; 8.79M, 8.78M, 8.69M | 3.48M; 4.74M, 4.59M, 4.52M |
| MSVC | 12.4M; 12.6M, 14.0M, 13.9M | 17.3M; 18.2M, 18.2M, 18.4M | 7.67M; 8.41M, 6.33M, 7.07M |

On GCC and Clang `ThreadPool` held its level across both sessions; the
two comparison pools ran faster in the later one. That is why its ratios
fell between invocation 1 and invocations 3 to 5.

### Results: Stage 8, what still separates `ThreadPool` from `StopCbPool`

After Stage 7 the two wait and wake the same way. Each Stage 8 pool is
`StopCbPool` with one or more of `ThreadPool`'s remaining differences.
`post` throughput divided by `StopCbPool`'s in the same run; range over
the invocations with cv < 5% (count of 3 in brackets):

| Toolchain, workers | Outside | Check | Call | Replica | `ThreadPool` |
|---|---|---|---|---|---|
| MSVC, 1 | 0.67–0.77 (3) | 0.99–1.01 (3) | 0.66–0.79 (3) | 0.65–0.79 (3) | 0.64–0.76 (3) |
| MSVC, 2 | 0.54–0.62 (3) | 0.98–1.00 (3) | 0.54–0.64 (3) | 0.54–0.62 (3) | 0.55–0.60 (3) |
| MSVC, 4 | 0.41 (3) | 1.00–1.01 (3) | 0.40–0.42 (3) | 0.40–0.42 (3) | 0.40–0.41 (3) |
| MSVC, 24 | 0.99–1.01 (3) | 1.01–1.02 (3) | 0.99–1.01 (3) | 0.99–1.01 (3) | 0.99–1.01 (3) |
| Clang, 1 | 0.89–0.92 (3) | 1.02–1.05 (3) | 0.95–0.98 (3) | 0.94–0.97 (3) | 0.97–1.00 (3) |
| Clang, 2 | 0.89–0.92 (3) | 0.98–1.00 (2) | 0.93 (2) | 0.89–0.96 (3) | 0.94–0.98 (3) |
| Clang, 4 | 1.16 (1) | – (0) | 1.09 (1) | 1.03 (1) | 1.12 (1) |
| Clang, 24 | 1.00–1.01 (3) | 1.00–1.01 (3) | 0.99–1.00 (3) | 0.99 (3) | 0.99–1.01 (3) |
| GCC, 1 | 0.96–1.02 (2) | 0.96–1.04 (3) | 0.88–0.97 (3) | 0.86–0.97 (3) | 0.87–0.95 (2) |
| GCC, 2 | 0.88–0.95 (2) | 0.97 (1) | 0.92–0.95 (2) | 0.87–0.97 (2) | 0.89 (1) |
| GCC, 4 | 1.02 (1) | – (0) | 0.95 (1) | 0.96 (1) | – (0) |
| GCC, 24 | 1.00–1.01 (3) | 0.99–1.01 (3) | 0.98–0.99 (3) | 0.99 (3) | 0.97–1.00 (3) |

`ThreadPool` ÷ `ReplicaPool`: MSVC 0.97 to 1.02 at every worker count
(all 12 stable); Clang 1.01 to 1.06 at 1 and 2 workers and 1.00 to 1.02
at 24 (stable); GCC 0.89 to 1.10 at 1 worker (2 stable), 0.98 to 1.01 at
24.

MSVC `post` throughput, items/s: `StopCbPool` 17.9M to 18.3M at 1 worker
and 9.5M to 10.7M at 4; `ThreadPool` 11.4M to 13.9M and 3.9M to 4.3M.

On GCC and Clang (MinGW-w64) `BENCH_NOINLINE` was checked in the
binaries: `enqueue` is a separate function in `CallPool` and
`ReplicaPool`. The MSVC binary has no symbols, so there it was not
checked; `ThreadPool`'s own `enqueue` was in another translation unit
then, so the `ThreadPool` column measures a real call regardless.

### Results: Stage 9, `ThreadPool` with the `Task` built under the lock

`ThreadPool` now copies the callable and its arguments before taking the
lock and builds the `Task` (its heap allocation) under it, as
`StopCbPool` does. Range over the invocations with cv < 5% (count of 3
in brackets):

| Toolchain, workers | `post`: new TP ÷ old (Replica) | `post`: new TP ÷ SCB | `submit`: new TP ÷ old (Replica) | `submit`: new TP ÷ SCB |
|---|---|---|---|---|
| MSVC, 1 | 1.40–1.50 (3) | 0.99–1.01 (2) | – (0; 1.01 to 1.05 ⚠) | – (0; 0.90 to 0.91 ⚠) |
| MSVC, 2 | 1.80–1.87 (3) | 1.00–1.05 (3) | 1.32–1.35 (3) | 0.97–0.98 (3) |
| MSVC, 4 | 2.44–2.65 (3) | 1.00–1.03 (3) | 1.24–1.27 (3) | 0.94–0.99 (3) |
| MSVC, 24 | 1.00–1.02 (3) | 1.00–1.01 (3) | 0.98–1.00 (3) | 0.98–1.01 (3) |
| GCC, 1 | 1.10–1.14 (3) | 0.99–1.02 (3) | 0.91–0.94 (3) | 1.00 (3) |
| GCC, 2 | 1.13–1.16 (2) | 1.06 (1) | 0.84–0.91 (3) | 0.96–0.98 (3) |
| GCC, 24 | 1.01–1.02 (3) | 1.00–1.02 (3) | 0.99–1.00 (3) | 0.98–1.00 (3) |
| Clang, 1 | 1.03–1.06 (3) | 1.02–1.06 (3) | 0.86–0.89 (3) | 0.98–1.00 (3) |
| Clang, 2 | 1.00–1.02 (2) | 0.97–1.03 (2) | 0.82–0.91 (2) | 0.92–1.00 (3) |
| Clang, 24 | 0.99–1.02 (3) | 0.99–1.01 (3) | 0.99–1.00 (3) | 0.99–1.00 (3) |

At 4 workers GCC and Clang rows are ⚠ in every invocation except one
(`post`, Clang, new ÷ old 1.04), so they are left out.

MSVC `post` throughput, items/s: the new `ThreadPool` 17.9M to 18.3M at 1
worker and 9.7M to 10.0M at 4, against `ReplicaPool` 12.2M to 13.0M and
3.7M to 4.0M, and `StopCbPool` 16.6M to 18.1M and 9.7M to 9.8M.

### Results: Stage 10, the small-buffer `Task`

`HeapTaskPool` is `StopCbPool` with the heap-only `Task` of Stages 1 to 9,
so `StopCbPool` ÷ `HeapTaskPool` isolates the new `Task`. Range over the
invocations with cv < 5% (count of 6 in brackets):

| Toolchain, workers | `post`: SCB ÷ HeapTask | `post`: TP ÷ HeapTask | `post`: TP ÷ SCB | `submit`: SCB ÷ HeapTask |
|---|---|---|---|---|
| MSVC, 1 | 1.48–1.53 (6) | 1.65–1.67 (5) | 1.08–1.12 (5) | 1.21–1.28 (4) |
| MSVC, 24 | 1.13–1.29 (6) | 1.18–1.45 (6) | 1.02–1.12 (6) | 0.81–1.09 (5) |
| GCC, 1 | 1.17–1.21 (2) | 1.24–1.37 (3) | 1.06 (1) | 1.01–1.22 (5) |
| GCC, 24 | 0.98–1.06 (6) | 0.99–1.04 (5) | 0.98–1.01 (5) | 0.98–1.79 (6) |
| Clang, 1 | – (0; 1.09 to 1.37 ⚠) | – (0; 1.14 to 1.30 ⚠) | 1.05 (1) | 1.06–1.22 (5) |
| Clang, 24 | 0.97–1.04 (6) | 0.94–1.04 (6) | 0.97–1.04 (6) | 0.96–1.09 (6) |

The GCC `submit` maximum at 24 workers (1.79) is one of the two levels
that runs at 16 to 24 workers land on (see Stages 1 to 3); the other
four invocations are 0.98 to 1.03.

Building the `Task` before the lock, with and without the heap:

| Toolchain, workers | Outside ÷ SCB (small-buffer `Task`) | HeapOutside ÷ HeapTask (heap `Task`) |
|---|---|---|
| MSVC, 1 | 0.98–1.02 (6) | 0.75–0.76 (6) |
| MSVC, 24 | 0.97–1.11 (6) | 1.06–1.36 (6) |
| GCC, 24 | 0.99–1.33 (6) | 0.97–1.07 (5) |
| Clang, 24 | 0.99–1.05 (6) | 0.93–1.02 (6) |

MSVC `post` throughput at 1 worker, items/s: `ThreadPool` 27.3M to 28.3M,
`StopCbPool` 25.2M to 25.8M, `HeapTaskPool` 16.9M to 17.3M (Stage 9's
`StopCbPool`, the same code: 16.6M to 18.1M).

**2 and 4 workers: no usable results.** Every ratio there is
⚠ in all six invocations: most pools had cv of 15% to 60%, on MSVC
`HeapTaskPool` too (21% to 39%), and its throughput was lower than
`StopCbPool`'s in Stage 9 (MSVC `post`, 2 workers: 8.3M to 9.4M against
13.3M to 13.7M). A rebuilt Stage 9 binary (commit `9420db8`) gave the
same picture: its `StopCbPool` at 4 workers ran at 6.0M to 6.1M with cv
23% to 25% (Stage 9: 9.7M, stable), and at 2 workers it was stable in one
probe (12.8M to 13.0M, cv under 5%) and unstable in the next (8.5M to
9.5M, cv 23% to 26%).

**Cross-check against the Stage 9 binary.** The rebuilt Stage 9 binary
and the current one, run alternately (three rounds per toolchain, `post`,
`ThreadPool` and `StopCbPool`, 1 and 2 workers; `stage10_cross_*`
files):

| Toolchain, workers | current TP ÷ Stage 9 TP | current SCB ÷ Stage 9 SCB | HeapTask ÷ Stage 9 SCB |
|---|---|---|---|
| MSVC, 1 | 1.45–1.54 (2 of 3) | 1.49–1.60 (3 of 3) | 0.99–1.02 (3 of 3) |
| MSVC, 2 | – (1.40 to 1.68 ⚠) | – (1.46 to 2.12 ⚠) | – (0.88 to 1.10 ⚠) |
| GCC, 1 | – (1.30 to 1.36 ⚠) | – (1.27 to 1.65 ⚠) | – (0.94 to 1.26 ⚠) |
| GCC, 2 | – (0.81 to 0.88 ⚠) | – (0.85 to 0.94 ⚠) | – (0.97 to 1.03 ⚠) |
| Clang, 1 | – (1.22 to 1.36 ⚠) | – (1.08 to 1.44 ⚠) | 0.97 (1 of 3) |
| Clang, 2 | – (0.87 to 0.97 ⚠) | – (0.82 to 1.05 ⚠) | 1.01 (1 of 3) |

On MSVC at 1 worker this confirms the gain across binaries and shows
that `HeapTaskPool` stands in for the old design there. GCC and Clang
were unstable even at 1 worker in this run, so their 1-worker gain is
not reproduced.

**On GCC and Clang at 2 workers the small-buffer pools are unstable and
possibly slower.** In both the Stage 10 run and the cross-check, the
pools with the new `Task` had cv of 19% to 30% at 2 workers, while the
pools with the heap-only `Task` (`HeapTaskPool` and the Stage 9 binary)
had 2% to 8% in the same runs. Their means were mostly lower: 32 of the
36 ratios to the heap-only versions (`ThreadPool` and `StopCbPool`, both
runs, both toolchains) are 0.70x to 0.97x, the other four 1.05x to
1.88x, all ⚠. The cause is not measured. One guess: the
libstdc++ deque behind `std::queue` allocates a 512-byte block when it
fills one and frees it when it empties one; with a 32-byte `Task` that
happens every 16 tasks instead of every 64. MSVC's deque keeps its
blocks, and MSVC shows no such pattern.

### Results: Stage 11, thread placement

**Same group ÷ cross group** (each pool against itself; range over the
invocations where both rows have cv < 5%, count of 3 in brackets):

| Toolchain, workers | `ThreadPool` | `StopCbPool` | `HeapTaskPool` |
|---|---|---|---|
| MSVC, 1 | 1.53–1.69 (3) | 1.63–1.66 (3) | 1.60–1.67 (3) |
| MSVC, 2 | 1.61–1.72 (3) | – (0; 1.51 to 1.72 ⚠) | 1.74–1.82 (3) |
| MSVC, 4 | – (0; 3.03 to 3.94 ⚠) | – (0; 3.26 to 3.69 ⚠) | 2.72 (1) |
| GCC, 1 | 2.32 (1) | 1.99–2.19 (3) | 1.52–1.72 (3) |
| GCC, 2 | 1.76–1.91 (3) | 1.70 (1) | 1.44–1.50 (2) |
| GCC, 4 | – (0; 1.88 to 2.35 ⚠) | 2.06–2.10 (2) | – (0; 1.88 to 2.16 ⚠) |
| Clang, 1 | 2.09–2.22 (2) | 2.01–2.11 (2) | 1.50–1.57 (3) |
| Clang, 2 | 1.68–1.87 (2) | 1.87–1.98 (3) | 1.44 (1) |
| Clang, 4 | 2.26 (1) | 1.99–2.15 (2) | – (0; 1.56 to 2.07 ⚠) |

**Rows with cv < 5%**, of 27 per toolchain and layout (3 pools, 3 worker
counts, 3 invocations):

| Toolchain | Unpinned | Same group | Cross group |
|---|---|---|---|
| MSVC | 23 | 27 | 16 |
| GCC | 15 | 20 | 19 |
| Clang | 15 | 20 | 23 |

**The small-buffer `Task` by layout**, `StopCbPool` ÷ `HeapTaskPool` (and
`ThreadPool` ÷ `HeapTaskPool` where it differs in stability):

| Toolchain, workers | Unpinned | Same group | Cross group |
|---|---|---|---|
| MSVC, 1 | 1.30–1.61 (3) | 1.37–1.39 (3) | 1.35–1.40 (3) |
| MSVC, 2 | 1.09–1.61 (3) | 1.14–1.19 (3) | TP: 1.23–1.26 (3) |
| MSVC, 4 | 0.82–1.07 (2) | 0.81–0.82 (3) | – (0; 0.50 to 0.70 ⚠) |
| GCC, 1 | 1.23–1.34 (3) | 1.37–1.43 (3) | 1.05–1.14 (3) |
| GCC, 2 | 1.15–1.22 (2) | 1.01–1.04 (2) | TP: 0.81–0.89 (2) |
| GCC, 4 | – (0) | 1.02–1.05 (2) | – (0) |
| Clang, 1 | 1.26–1.65 (3) | 1.42–1.53 (2) | 1.06–1.11 (3) |
| Clang, 2 | 1.21 (1) | 1.05–1.08 (2) | 0.81–0.84 (2) |
| Clang, 4 | – (0) | 1.05 (1) | 1.05 (1) |

`post` throughput at 1 worker, items/s, unpinned against same group
(invocations 2 and 3; invocation 1 unpinned was lower on GCC and Clang):
GCC `StopCbPool` 11.7M to 12.0M against 9.0M; Clang 11.6M against 9.0M
to 9.1M. On MSVC the two are close (all invocations: 23.7M to 27.9M
unpinned, 24.8M to 25.3M pinned).

### Results: Stage 12, the queue

`RingPool` and `HeapRingPool` are `StopCbPool` and `HeapTaskPool` with
`RingQueue` in place of `std::queue`: one circular array that doubles
when full and never shrinks, so once grown it allocates nothing.
`std::deque` allocates and frees blocks as the queue fills and empties.

**Small-buffer ÷ heap-only `Task`, with each queue** (range over the
invocations where both rows have cv < 5%, count of 3 in brackets):

| Toolchain, workers, layout | deque: `StopCbPool` ÷ `HeapTaskPool` | ring: `RingPool` ÷ `HeapRingPool` |
|---|---|---|
| GCC, 2, cross | 0.80 (1) | 0.70–0.75 (2) |
| Clang, 2, cross | 0.79–0.91 (3) | 0.95 (1; 0.91 and 0.99 ⚠) |
| MSVC, 4, same | 0.79–1.11 (3) | 0.85–0.94 (3) |
| GCC, 1 / 2 / 4, same | 1.26–1.55 / 1.05–1.14 / 1.05–1.14 | 1.49–1.58 / 1.16–1.30 / 1.20–1.33 |
| Clang, 1 / 2 / 4, same | 1.41–1.50 / 1.04 / 1.08 | 1.62–1.75 / 1.19–1.22 / 1.12–1.28 |
| MSVC, 1 / 2, same | 1.27–1.53 / 1.10–1.44 | 1.36–1.46 / 1.22–1.27 |

**Ring ÷ deque, same `Task`**, pinned to one group:

| Toolchain | small-buffer `Task` (`RingPool` ÷ `StopCbPool`), 1 / 2 / 4 workers | heap-only `Task` (`HeapRingPool` ÷ `HeapTaskPool`), 1 / 2 / 4 workers |
|---|---|---|
| GCC | 1.12–1.17 (2) / 1.05–1.13 (2) / 1.13–1.20 (3) | 0.93–1.22 (3) / 0.97–1.03 (3) / 0.99–1.07 (3) |
| Clang | 1.11 (1) / 1.07–1.14 (2) / 1.14 (2) | 0.92–1.02 (3) / 0.98–1.01 (2) / 0.95–1.06 (3) |
| MSVC | 0.93–1.08 (3) / 0.85–1.13 (3) / 0.80–1.09 (3) | 1.00–1.01 (3) / 0.97–1.02 (3) / 0.95–1.01 (3) |

Across groups at 1 worker, ring ÷ deque on MSVC: small-buffer 1.47–1.57
(2), heap-only 1.24–1.33 (3); on Clang small-buffer 1.22–1.30 (2).

On MSVC, `StopCbPool` (pinned, one group) ran at two levels in different
invocations, each stable within its invocation: 2 workers 14.6M against
20.2M items/s, 4 workers 7.7M against 10.9M to 11.7M. `RingPool` stayed
at 16.5M to 17.4M and 8.4M to 9.3M here, but showed two levels as well
in Stage 13. The wide MSVC ranges above come from that; Stage 13 finds
the cause.

### Results: Stage 13, `Task` size

**16-byte ÷ 32-byte `Task`** (`Small16Pool` ÷ `StopCbPool` with the
deque, `Ring16Pool` ÷ `RingPool` with the ring; range over the
invocations where both rows have cv < 5%, count of 3 in brackets):

| Toolchain, layout | deque, 1 / 2 / 4 workers | ring, 1 / 2 / 4 workers |
|---|---|---|
| GCC, cross | 1.12–1.24 (3) / – (1.06 to 1.14 ⚠) / 1.18–1.26 (3) | – (0.92 to 1.06 ⚠) / – (1.14 to 1.21 ⚠) / 1.16–1.19 (3) |
| Clang, cross | 1.16–1.17 (3) / – (1.09 to 1.21 ⚠) / 1.20–1.24 (3) | 1.01–1.03 (2) / – (1.14 to 1.33 ⚠) / 1.16–1.19 (3) |
| GCC, same | 1.01–1.07 (3) / 1.00–1.05 (2) / 1.03–1.08 (3) | 0.97–1.01 (2) / 1.01–1.02 (2) / 0.99–1.00 (2) |
| Clang, same | 1.03–1.10 (3) / 1.06–1.07 (2) / 1.06–1.07 (2) | 0.99–1.04 (3) / 1.01 (2) / 1.02 (2) |

At 2 workers across groups, against the heap-only `Task`: the 32-byte
`Task` 0.78–0.80 (GCC, 2 stable) and 0.83–0.86 (Clang, 2 stable) with the
deque; the 16-byte one 0.83 (Clang, 1 stable), otherwise ⚠ (means 0.85
to 1.05 with either queue). MSVC rows are left out: their spread is the
layout effect below.

### Results: Stage 13, the MSVC levels

**15 separate processes**, MSVC, pinned to one group, items/s:

| Pool | 2 workers | 4 workers |
|---|---|---|
| `StopCbPool` | 14.4M–15.7M in 8 processes, 16.7M–17.3M in 2, 18.7M–20.2M in 5 | 7.8M–8.0M in 8, 8.9M–9.1M in 2, 10.5M–11.8M in 5 |
| `RingPool` | 16.3M–18.1M in 11, 18.9M–19.5M in 4 | 8.5M–9.4M in 11, 10.1M–10.3M in 4 |
| `HeapTaskPool` | 12.8M–14.3M | 9.4M–10.4M |

Each process stayed at one level for both worker counts, and the
`StopCbPool` and `RingPool` levels did not go together.

**`layout_probe`, MSVC**, the pool at each offset within a cache line
(millions of items/s, range over 3 processes and both counter
placements; an earlier run of the same loop in 4 processes had the same
fast offsets):

| Pool offset (bytes) | 0 | 8 | 16 | 24 | 32 | 40 | 48 | 56 |
|---|---|---|---|---|---|---|---|---|
| `StopCbPool`, 2 workers | 15.5–15.9 | 14.7–15.2 | **19.6–21.1** | **18.8–20.1** | 16.0–16.5 | 15.1–16.1 | 15.4–16.4 | 15.6–16.1 |
| `RingPool`, 2 workers | 16.5–17.6 | 15.8–17.1 | 15.1–17.1 | **19.2–21.7** | **17.6–20.2** | 15.9–16.2 | 16.8–17.9 | 16.6–17.9 |
| `StopCbPool`, 4 workers | 7.8–8.4 | 7.5–8.0 | **10.6–11.2** | **10.7–11.8** | 8.5–8.9 | 8.0–8.4 | 8.0–8.3 | 8.0–8.4 |
| `RingPool`, 4 workers | 8.7–8.8 | 8.1–8.3 | 7.7–8.3 | **10.3–11.2** | **10.1–11.1** | 8.2–8.6 | 8.4–8.8 | 8.4–8.8 |

Where the benchmark's counter sits (just before the pool or on its own
lines) made no difference. On MSVC the queue is the pool's first member,
then `std::mutex` (80 bytes), then `std::condition_variable` (72 bytes);
`std::queue` is 40 bytes and `RingQueue` 32, so the fast offsets put the
mutex at byte 56 or 0 of a cache line in both pools. On GCC and Clang the
offset made no difference (4 workers flat within 0.2M; 2 workers 6.2M to
8.7M with no pattern by offset).

### Results: Stage 14, `ThreadPool`'s layout

**The unchanged `ThreadPool` in `layout_probe`**, MSVC, millions of
items/s, range over 3 processes and both counter placements:

| Pool offset (bytes) | 0 | 8 | 16 | 24 | 32 | 40 | 48 | 56 |
|---|---|---|---|---|---|---|---|---|
| 2 workers | 12.2–13.9 | 11.7–13.4 | **16.0–23.0** | **14.0–16.4** | 12.6–13.7 | 11.9–13.7 | 13.2–13.8 | 12.9–14.0 |
| 4 workers | 6.6–7.0 | 6.3–6.8 | **7.5–8.8** | **7.3–8.2** | 6.6–7.2 | 6.7–7.1 | 6.5–7.2 | 6.8–7.3 |

**Two candidate layouts**, MSVC, median of 3 rounds, millions of items/s:

| Layout | `same`, 1 / 2 / 4 workers | `cross`, 1 / 2 / 4 workers |
|---|---|---|
| Before, average over the 8 offsets | 21.7 / 14.4 / 7.5 | 15.0 / 8.2 / 1.8 |
| `alignas(64)` on the mutex | 24.7 / 15.8 / 8.7 | 15.7 / 9.5 / 2.2 |
| Flag at byte 0, queue at byte 16 (chosen) | 26.2 / 18.1 / 8.7 | 15.9 / 10.5 / 2.6 |

On GCC and Clang both layouts were within 0.92x to 1.09x of the average
over the offsets.

**`ThreadPool` before and after**, MSVC, `post`, 12 processes each,
millions of items/s:

| Workers | Before | After |
|---|---|---|
| 1 | 17.7–26.1 | 22.3–26.3 |
| 2 | 12.4–13.9 in 9 processes, 16.1–16.5 in 3 | 15.0–16.7 |
| 4 | 6.7–7.4 in 9 processes, 8.4–8.6 in 3 | 7.7–8.5 |

**After ÷ before elsewhere** (range over the invocations where both rows
have cv < 5%, count of 5 in brackets, of 3 at 24 workers):

| Benchmark | 1 worker | 2 workers | 4 workers | 24 workers |
|---|---|---|---|---|
| GCC, `post` | 0.91–1.01 (4) | 1.04–1.06 (3) | 0.94–1.06 (5) | 0.99–1.01 (2) |
| Clang, `post` | 0.93–0.98 (3) | 1.02–1.03 (2) | 1.04–1.08 (3) | 0.98–1.05 (2) |
| GCC, `submit` | 0.93–0.98 (4) | 0.97–1.00 (4) | 0.99–1.03 (3) | 0.96–1.02 (3) |
| Clang, `submit` | 0.95–1.00 (5) | 1.00–1.05 (4) | 1.02 (2) | 0.95–1.06 (3) |
| MSVC, `submit` | 0.92–1.05 (5) | 0.93–1.08 (4) | 0.96–1.14 (5) | 1.01–1.04 (3) |
| MSVC, `post` | see above | see above | see above | 0.88–1.01 (3) |

### Results: Stage 15, the queue at a fixed layout

**Ring ÷ deque**, `RingPool` ÷ `StopCbPool`, small-buffer `Task` (range
over the invocations where both rows have cv < 5%, count of 5 in
brackets):

| Benchmark | Layout | Workers | MSVC | GCC | Clang |
|---|---|---|---|---|---|
| `post` | same | 1 | – (0.91 to 1.07 ⚠) | 1.06–1.11 (4) | 0.94–1.03 (2) |
| `post` | same | 2 | 1.06–1.09 (3) | 1.07–1.14 (2) | – (0.96 to 1.09 ⚠) |
| `post` | same | 4 | 1.02–1.05 (4) | 1.08–1.18 (3) | 1.12 (1) |
| `post` | cross | 1 | – (1.31 to 1.47 ⚠) | 0.85–1.06 (2) | 0.78–0.95 (4) |
| `post` | cross | 2 | – (0.97 to 1.21 ⚠) | – (0.89 to 1.02 ⚠) | – (0.79 to 0.94 ⚠) |
| `post` | cross | 4 | – (0.77 to 1.08 ⚠) | 1.01–1.02 (2) | 0.92–0.99 (3) |
| `post` | not pinned | 8 | 1.11 (1) | – (0.99 to 2.12 ⚠) | – (0.90 to 1.71 ⚠) |
| `post` | not pinned | 24 | 1.17–1.35 (4) | 0.99 (1) | – (0.71 to 1.19 ⚠) |
| `submit` | same | 1 | 1.02–1.06 (5) | 0.99–1.04 (4) | 0.98–1.00 (3) |
| `submit` | same | 2 | 1.01–1.04 (4) | 1.01–1.05 (2) | 0.96–1.04 (5) |
| `submit` | same | 4 | 0.97–1.00 (5) | – (0.65 to 1.36 ⚠) | – (0.64 to 1.65 ⚠) |
| `submit` | cross | 1 | – (1.08 to 1.31 ⚠) | 0.88–0.93 (4) | 0.82–0.84 (2) |
| `submit` | cross | 2 | 0.95–1.04 (3) | 0.79 (1) | 0.94 (1) |
| `submit` | cross | 4 | 0.98–1.06 (2) | – (0.78 to 1.02 ⚠) | – (0.86 to 1.05 ⚠) |
| `submit` | not pinned | 8 | 1.02 (2) | – (0.93 to 1.93 ⚠) | 1.56 (1) |
| `submit` | not pinned | 24 | 0.99–1.01 (2) | 1.02 (1) | – (0.92 to 1.65 ⚠) |
| `post` after a burst | same | 1 | 0.94 (1) | 0.90–1.06 (3) | 0.99–1.04 (2) |
| `post` after a burst | same | 2 | 1.02–1.08 (5) | 1.09 (1) | 1.06 (1) |
| `post` after a burst | same | 4 | 0.97–1.04 (5) | 1.12 (1) | 1.09–1.18 (2) |

### Results: Stage 16, `post_batch`

**`post_batch` ÷ `post`**, both on `ThreadPool`, by the number of tasks
per call (range over the invocations where both rows have cv < 5%, count
of 5 in brackets). The `post` column is the range of all five means, ⚠
rows included:

![post_batch ÷ post throughput vs tasks per call](docs/figures/post_batch_ratio.svg)

The chart shows the pinned runs, one line per invocation, on a
logarithmic scale; hollow points have cv ≥ 5%.

| Toolchain | Layout | Workers | `post`, M/s | 1 | 10 | 100 | 1,000 | 10,000 |
|---|---|---|---|---|---|---|---|---|
| MSVC | same | 1 | 22.31–25.31 | 0.41–0.47 (2) | 1.53 (1) | 1.77 (1) | 1.94 (1) | – (1.56 to 2.05 ⚠) |
| MSVC | same | 2 | 14.18–16.04 | 0.41–0.49 (5) | 1.63 (1) | 1.87–1.98 (2) | 1.88 (1) | 1.79–1.99 (2) |
| MSVC | same | 4 | 7.73–8.27 | 0.44–0.47 (5) | 1.96–2.12 (3) | 2.43–2.70 (2) | 2.34–2.60 (4) | 2.36–2.77 (3) |
| MSVC | cross | 1 | 14.31–15.61 | 0.35–0.42 (2) | 1.34–1.49 (3) | 1.66–1.85 (3) | 1.70–1.87 (3) | 1.73–1.89 (2) |
| MSVC | cross | 2 | 8.46–9.65 | – (0.28 to 0.32 ⚠) | – (1.44 to 1.73 ⚠) | – (2.14 to 2.52 ⚠) | – (2.29 to 2.59 ⚠) | – (2.38 to 2.74 ⚠) |
| MSVC | cross | 4 | 1.75–2.05 | – (0.41 to 0.46 ⚠) | 4.15 (1) | 6.72 (1) | 8.25 (1) | 8.70 (1) |
| MSVC | not pinned | 8 | 0.67–0.90 | – (0.66 to 0.92 ⚠) | – (2.47 to 3.03 ⚠) | – (7.09 to 9.57 ⚠) | – (7.02 to 9.96 ⚠) | – (7.34 to 10.32 ⚠) |
| MSVC | not pinned | 24 | 0.55–0.69 | 0.83–0.88 (2) | 1.94–2.24 (3) | 3.10–3.74 (3) | 3.70–3.81 (2) | 3.13–3.86 (3) |
| GCC | same | 1 | 8.52–9.42 | 0.69–0.73 (5) | 1.87–2.15 (4) | 3.02–3.39 (3) | 3.92–4.36 (2) | – (3.03 to 3.85 ⚠) |
| GCC | same | 2 | 6.74–7.63 | – (0.48 to 0.60 ⚠) | 1.97 (1) | 1.28 (1) | – (1.27 to 1.41 ⚠) | 1.36 (1) |
| GCC | same | 4 | 1.60–1.68 | 0.55–0.59 (2) | 8.13–9.08 (2) | 14.34–15.14 (4) | 15.44–17.17 (4) | 16.70–17.59 (4) |
| GCC | cross | 1 | 4.13–4.45 | 0.63–0.71 (2) | 3.08–3.31 (2) | 6.29 (1) | 7.61–7.74 (2) | 8.03–8.05 (2) |
| GCC | cross | 2 | 3.87–4.56 | – (0.41 to 0.53 ⚠) | 2.04–2.49 (2) | 1.67–1.96 (2) | 1.62–1.89 (2) | 1.88 (1) |
| GCC | cross | 4 | 0.70–0.78 | 0.61–0.65 (2) | 9.30–10.60 (3) | 23.58–25.44 (3) | 27.62–29.86 (2) | 29.61–32.21 (3) |
| GCC | not pinned | 8 | 0.13–0.42 | – (0.61 to 0.83 ⚠) | – (9.29 to 23.45 ⚠) | – (26.73 to 78.82 ⚠) | – (31.30 to 96.01 ⚠) | – (22.06 to 68.91 ⚠) |
| GCC | not pinned | 24 | 0.09–0.17 | 0.98 (1) | 1.11 (1) | – (10.55 to 18.11 ⚠) | 70.63–129.80 (2) | 34.07 (1) |
| Clang | same | 1 | 8.01–8.91 | 0.70–0.76 (3) | 2.03–2.18 (3) | 3.35–3.56 (3) | 4.24 (1) | – (3.74 to 4.25 ⚠) |
| Clang | same | 2 | 6.99–7.48 | – (0.45 to 0.60 ⚠) | 1.93 (1) | – (1.38 to 1.64 ⚠) | – (1.35 to 1.52 ⚠) | – (1.27 to 1.51 ⚠) |
| Clang | same | 4 | 1.58–1.68 | 0.57–0.60 (3) | 8.16–8.43 (2) | 14.76–15.04 (4) | 16.09–17.18 (3) | 16.81–17.53 (2) |
| Clang | cross | 1 | 4.07–4.39 | 0.60–0.66 (4) | 3.24–3.57 (3) | 6.32–7.02 (3) | 7.53–8.15 (2) | 7.74–8.85 (3) |
| Clang | cross | 2 | 3.72–4.34 | – (0.46 to 0.53 ⚠) | – (1.98 to 2.74 ⚠) | 1.89 (1) | 1.63 (1) | 1.63 (1) |
| Clang | cross | 4 | 0.73–0.80 | 0.60 (2) | 10.54–11.22 (4) | 23.40–24.69 (4) | 27.37–28.85 (2) | 28.69–32.27 (4) |
| Clang | not pinned | 8 | 0.12–0.35 | – (0.36 to 1.40 ⚠) | – (7.57 to 20.32 ⚠) | 69.20 (1) | 97.41 (1) | 50.64 (1) |
| Clang | not pinned | 24 | 0.11–0.17 | 0.97 (1) | 1.11 (1) | 17.44 (1) | – (82.09 to 115.48 ⚠) | 34.66 (1) |

### Results: Stage 17, waiting beside a batch

**Longest single `post` call during a burst**, in microseconds, by how
the other thread submits its 100,000 tasks (median over 100 bursts; range
over 3 invocations):

| Toolchain | Layout | Workers | No burst | `post` loop | 100 | 1,000 | 10,000 | 100,000 |
|---|---|---|---|---|---|---|---|---|
| MSVC | same | 1 | 2–2 | 30–34 | 35–146 | 69–310 | 46–55 | 189–338 |
| MSVC | same | 4 | 3–12 | 83–92 | 54–69 | 162–356 | 103–171 | 264–324 |
| MSVC | cross | 1 | 3–4 | 18–21 | 64–76 | 308–654 | 96–103 | 274–367 |
| MSVC | cross | 4 | 7–10 | 96–113 | 61–67 | 284–662 | 146–201 | 318–368 |
| GCC | same | 1 | 3–4 | 40–46 | 133–157 | 468–829 | 172–246 | 664–691 |
| GCC | same | 4 | 17–38 | 169–893 | 93–104 | 437–633 | 178–191 | 387–440 |
| GCC | cross | 1 | 8–13 | 66–84 | 136–174 | 370–704 | 393–549 | 687–709 |
| GCC | cross | 4 | 18–22 | 194–618 | 120–137 | 310–638 | 182–231 | 401–407 |
| Clang | same | 1 | 3–4 | 31–36 | 136–165 | 496–719 | 248–325 | 654–700 |
| Clang | same | 4 | 16–20 | 177–537 | 106–116 | 378–536 | 177–203 | 386–420 |
| Clang | cross | 1 | 6–10 | 51–70 | 165–181 | 285–551 | 419–522 | 670–712 |
| Clang | cross | 4 | 18–20 | 191–548 | 122–147 | 348–525 | 192–214 | 340–426 |

**Longest time from `post` until that task starts**, in milliseconds,
same runs:

| Toolchain | Layout | Workers | No burst | `post` loop | 100 | 1,000 | 10,000 | 100,000 |
|---|---|---|---|---|---|---|---|---|
| MSVC | same | 1 | 0.0–0.0 | 2.3–2.4 | 1.7–1.7 | 1.7–1.7 | 1.7–1.7 | 1.9–2.0 |
| MSVC | same | 4 | 0.0–0.0 | 0.1–0.1 | 3.9–4.1 | 4.3–4.4 | 4.3–4.3 | 4.5–4.6 |
| MSVC | cross | 1 | 0.0–0.0 | 3.4–3.9 | 1.7–1.7 | 1.8–2.3 | 1.7–1.8 | 2.1–2.2 |
| MSVC | cross | 4 | 0.0–0.0 | 0.2–0.2 | 4.3–4.4 | 4.7–5.1 | 4.5–4.7 | 4.8–5.0 |
| GCC | same | 1 | 0.0–0.0 | 1.6–2.5 | 2.0–2.1 | 2.6–2.9 | 2.3–2.4 | 3.1–3.1 |
| GCC | same | 4 | 0.0–0.0 | 0.2–0.9 | 2.8–2.9 | 3.4–3.6 | 3.1–3.2 | 3.5–3.6 |
| GCC | cross | 1 | 0.0–0.0 | 2.8–3.7 | 2.1–2.1 | 2.5–2.8 | 2.4–2.7 | 2.9–3.0 |
| GCC | cross | 4 | 0.0–0.0 | 0.2–0.6 | 2.9–3.0 | 3.5–3.9 | 3.4–3.4 | 3.8–3.8 |
| Clang | same | 1 | 0.0–0.0 | 0.1–0.1 | 2.0–2.0 | 2.6–2.8 | 2.2–2.4 | 3.0–3.0 |
| Clang | same | 4 | 0.0–0.0 | 0.2–0.5 | 2.6–2.7 | 3.3–3.4 | 3.0–3.1 | 3.4–3.5 |
| Clang | cross | 1 | 0.0–0.0 | 0.2–0.2 | 2.0–2.0 | 2.4–2.6 | 2.4–2.5 | 2.8–2.9 |
| Clang | cross | 4 | 0.0–0.0 | 0.2–0.6 | 2.7–2.8 | 3.4–3.6 | 3.2–3.3 | 3.6–3.7 |

### Results: Stage 18, work stealing

**Tasks that post tasks** (`BM_ForkJoin`): range of all five means, then
the ratios over the invocations where both rows have cv < 5% (count of 5
in brackets):

![Fork-join throughput, ThreadPool vs StealPool](docs/figures/fork_join_throughput.svg)

The chart shows the pinned runs, one line per invocation, on a
logarithmic scale; hollow points have cv ≥ 5%.

| Toolchain | Layout | Workers | `ThreadPool`, M/s | `StealPool`, M/s | `StealPool` ÷ `ThreadPool` | `StealPool` ÷ `StopCbPool` |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 31.69–32.74 | 28.42–28.74 | 0.87–0.88 (4) | 0.96–0.97 (4) |
| MSVC | same | 2 | 21.31–21.56 | 54.09–55.51 | 2.54–2.58 (5) | 2.64–2.70 (3) |
| MSVC | same | 4 | 13.01–13.49 | 94.16–99.28 | 7.27–7.56 (4) | 7.51–7.66 (4) |
| MSVC | cross | 1 | 30.92–31.24 | 26.94–27.33 | 0.87–0.88 (5) | 0.95–0.97 (4) |
| MSVC | cross | 2 | 19.46–20.87 | 49.79–52.37 | 2.47–2.51 (3) | 2.63–2.65 (3) |
| MSVC | cross | 4 | 12.18–13.07 | 90.15–93.22 | 7.05–7.62 (4) | 7.35–7.56 (4) |
| MSVC | not pinned | 8 | 3.66–8.17 | 99.44–116.68 | 14.28 (1) | – (16.69 to 28.61 ⚠) |
| MSVC | not pinned | 24 | 0.89–0.92 | 77.95–84.74 | 87.46–92.52 (5) | 87.81–94.01 (5) |
| GCC | same | 1 | 19.66–22.20 | 23.09–24.04 | 1.08 (1) | 1.13–1.18 (2) |
| GCC | same | 2 | 5.81–6.00 | 43.48–45.09 | 7.28–7.76 (5) | 7.89–7.92 (2) |
| GCC | same | 4 | 11.80–12.09 | 74.51–79.25 | 6.55–6.56 (3) | 6.88–6.98 (3) |
| GCC | cross | 1 | 20.77–21.09 | 22.36–23.06 | 1.09–1.11 (4) | 1.14–1.15 (3) |
| GCC | cross | 2 | 5.65–5.79 | 36.89–42.92 | 7.09–7.60 (4) | 8.04–8.06 (2) |
| GCC | cross | 4 | 10.96–11.32 | 70.68–75.55 | 6.56–6.82 (4) | 6.75–7.08 (4) |
| GCC | not pinned | 8 | 2.81–3.56 | 70.91–77.26 | – (20.39 to 27.45 ⚠) | – (22.49 to 28.39 ⚠) |
| GCC | not pinned | 24 | 1.92–2.27 | 35.56–38.63 | 18.56 (1) | 19.36 (1) |
| Clang | same | 1 | 21.66–22.44 | 23.41–24.23 | 1.08–1.09 (3) | 1.16–1.17 (4) |
| Clang | same | 2 | 5.78–6.15 | 44.41–45.80 | 7.41–7.82 (2) | 7.50 (1) |
| Clang | same | 4 | 10.55–11.42 | 64.83–79.78 | 6.84–7.45 (2) | 7.34–7.65 (2) |
| Clang | cross | 1 | 19.64–21.13 | 22.67–23.20 | 1.10–1.11 (3) | 1.15–1.17 (2) |
| Clang | cross | 2 | 5.43–5.79 | 38.19–43.10 | 7.45 (1) | 7.52 (1) |
| Clang | cross | 4 | 9.60–10.62 | 70.43–75.71 | 7.21–7.36 (3) | 7.33–7.70 (3) |
| Clang | not pinned | 8 | 2.82–3.80 | 65.44–79.11 | – (18.51 to 26.12 ⚠) | – (19.12 to 30.84 ⚠) |
| Clang | not pinned | 24 | 2.01–2.28 | 33.66–38.19 | – (14.76 to 19.03 ⚠) | – (16.49 to 19.77 ⚠) |

**Tasks posted from outside** (`BM_Throughput_Post`), same runs:

| Toolchain | Layout | Workers | `ThreadPool`, M/s | `StealPool`, M/s | `StealPool` ÷ `ThreadPool` | `StealPool` ÷ `StopCbPool` |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 23.76–25.00 | 23.67–25.92 | 1.00–1.08 (3) | 1.02–1.08 (3) |
| MSVC | same | 2 | 14.20–16.41 | 15.62–16.71 | 1.02–1.10 (5) | 0.98–1.06 (5) |
| MSVC | same | 4 | 7.65–8.53 | 7.67–8.52 | 0.97–1.01 (5) | 0.95–0.99 (5) |
| MSVC | cross | 1 | 14.05–15.77 | 14.76–15.57 | 0.94–0.99 (2) | 1.00 (1) |
| MSVC | cross | 2 | 8.63–8.92 | 8.50–9.44 | 0.98 (1) | – (0.94 to 1.06 ⚠) |
| MSVC | cross | 4 | 1.76–2.14 | 1.76–2.05 | – (0.86 to 1.08 ⚠) | – (0.78 to 1.02 ⚠) |
| MSVC | not pinned | 8 | 0.74–1.05 | 0.65–0.98 | – (0.77 to 1.04 ⚠) | 0.99 (1) |
| MSVC | not pinned | 24 | 0.56–0.70 | 0.58–0.70 | – (0.95 to 1.10 ⚠) | – (0.91 to 1.11 ⚠) |
| GCC | same | 1 | 8.15–9.11 | 8.23–8.52 | 0.93–1.05 (3) | 0.89–0.93 (3) |
| GCC | same | 2 | 7.12–7.64 | 5.77–7.45 | – (0.80 to 1.04 ⚠) | – (0.79 to 1.08 ⚠) |
| GCC | same | 4 | 1.59–1.70 | 1.57–1.65 | 0.96–0.99 (2) | 0.94 (1) |
| GCC | cross | 1 | 4.23–4.68 | 3.39–4.44 | – (0.76 to 1.00 ⚠) | – (0.79 to 0.99 ⚠) |
| GCC | cross | 2 | 4.30–4.48 | 4.08–4.51 | – (0.91 to 1.05 ⚠) | – (0.95 to 1.14 ⚠) |
| GCC | cross | 4 | 0.72–0.77 | 0.70–0.73 | 0.96 (1) | 0.90 (1) |
| GCC | not pinned | 8 | 0.13–0.22 | 0.13–0.18 | – (0.72 to 1.22 ⚠) | – (0.52 to 1.27 ⚠) |
| GCC | not pinned | 24 | 0.10–0.12 | 0.09–0.13 | 1.00 (1) | – (0.84 to 1.15 ⚠) |
| Clang | same | 1 | 8.05–8.63 | 7.83–8.46 | 0.98–1.02 (3) | 0.90–0.92 (4) |
| Clang | same | 2 | 6.21–7.57 | 6.79–7.24 | 0.99 (1) | – (0.88 to 0.98 ⚠) |
| Clang | same | 4 | 1.60–1.78 | 1.59–1.70 | 0.95–0.96 (3) | 0.92–0.98 (4) |
| Clang | cross | 1 | 4.23–4.64 | 3.58–4.58 | 1.07 (1) | 1.04 (1) |
| Clang | cross | 2 | 3.86–4.07 | 3.55–4.10 | – (0.90 to 1.03 ⚠) | – (0.87 to 1.01 ⚠) |
| Clang | cross | 4 | 0.71–0.83 | 0.66–0.72 | 0.87–0.90 (2) | 0.84–0.86 (3) |
| Clang | not pinned | 8 | 0.13–0.26 | 0.12–0.25 | – (0.52 to 1.48 ⚠) | – (0.83 to 1.91 ⚠) |
| Clang | not pinned | 24 | 0.09–0.13 | 0.09–0.12 | – (0.76 to 1.31 ⚠) | – (0.85 to 1.31 ⚠) |

### Results: Stage 19, `WorkStealingPool`

**Tasks that post tasks** (`BM_ForkJoin`), ranges as in Stage 18:

| Toolchain | Layout | Workers | `ThreadPool`, M/s | `WorkStealingPool`, M/s | ÷ `ThreadPool` | ÷ `StealPool` |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 26.98–32.77 | 26.79–28.62 | 0.87–0.88 (2) | 1.00–1.01 (2) |
| MSVC | same | 2 | 21.02–21.39 | 52.34–55.03 | 2.54–2.57 (4) | 1.00–1.01 (2) |
| MSVC | same | 4 | 12.57–13.86 | 87.73–99.71 | 7.00–7.42 (4) | 0.99–1.00 (2) |
| MSVC | cross | 1 | 29.88–31.11 | 25.55–27.44 | 0.87–0.89 (4) | 0.98–1.01 (3) |
| MSVC | cross | 2 | 19.21–20.94 | 51.12–51.89 | 2.48–2.53 (2) | 0.99–1.01 (5) |
| MSVC | cross | 4 | 12.66–13.04 | 89.70–92.92 | 6.88–7.31 (5) | 0.99–1.01 (5) |
| MSVC | not pinned | 8 | 3.86–4.64 | 96.89–105.03 | – (21.47 to 25.84 ⚠) | 0.98 (1) |
| MSVC | not pinned | 24 | 0.89–0.94 | 80.65–82.94 | 87.74–92.31 (4) | 1.00–1.02 (4) |
| GCC | same | 1 | 21.03–21.74 | 22.39–24.17 | 1.11–1.15 (3) | 1.00–1.02 (2) |
| GCC | same | 2 | 5.24–6.08 | 40.98–44.92 | 7.36–7.73 (2) | 0.97–1.00 (2) |
| GCC | same | 4 | 11.55–11.77 | 70.68–79.62 | 6.59–6.89 (3) | – (0.90 to 1.05 ⚠) |
| GCC | cross | 1 | 20.12–20.74 | 22.92–23.16 | 1.11–1.13 (4) | 1.00 (2) |
| GCC | cross | 2 | 5.20–5.54 | 41.81–42.95 | 7.69–7.74 (2) | 0.99–1.01 (3) |
| GCC | cross | 4 | 10.71–11.10 | 69.78–75.30 | 6.71–6.95 (4) | 1.00–1.02 (2) |
| GCC | not pinned | 8 | 2.86–3.49 | 67.04–74.92 | – (19.23 to 26.14 ⚠) | – (0.94 to 1.10 ⚠) |
| GCC | not pinned | 24 | 2.05–2.21 | 35.11–38.37 | – (16.15 to 18.29 ⚠) | – (0.97 to 1.05 ⚠) |
| Clang | same | 1 | 21.25–22.29 | 23.49–24.08 | 1.08–1.13 (5) | 0.99–1.02 (4) |
| Clang | same | 2 | 5.82–6.28 | 40.70–45.23 | 7.37–7.65 (2) | 0.97–0.99 (2) |
| Clang | same | 4 | 10.60–11.08 | 75.40–77.65 | 7.01–7.09 (2) | 1.00 (1) |
| Clang | cross | 1 | 17.96–20.82 | 21.13–22.98 | 1.10–1.12 (3) | 0.97–0.99 (4) |
| Clang | cross | 2 | 5.62–5.85 | 42.36–42.86 | 7.32–7.52 (3) | 0.98–1.01 (5) |
| Clang | cross | 4 | 10.18–10.41 | 69.48–75.33 | 7.34–7.36 (2) | 0.99–1.00 (2) |
| Clang | not pinned | 8 | 2.79–3.27 | 67.01–78.62 | – (21.88 to 28.19 ⚠) | – (0.91 to 1.12 ⚠) |
| Clang | not pinned | 24 | 1.90–2.38 | 36.28–37.18 | 19.38 (1) | 1.00 (1) |

**Tasks posted from outside** (`BM_Throughput_Post`), same runs:

| Toolchain | Layout | Workers | `ThreadPool`, M/s | `WorkStealingPool`, M/s | ÷ `ThreadPool` | ÷ `StealPool` |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 22.45–25.15 | 20.07–25.73 | 0.97 (1) | 1.00 (1) |
| MSVC | same | 2 | 14.97–16.32 | 15.32–16.74 | 0.96–1.03 (3) | 0.98–0.99 (3) |
| MSVC | same | 4 | 7.95–8.42 | 7.39–8.45 | 0.95–1.00 (4) | 0.98–1.01 (5) |
| MSVC | cross | 1 | 14.54–15.82 | 14.33–16.18 | 1.04 (1) | 1.09 (1) |
| MSVC | cross | 2 | 8.46–9.47 | 8.49–9.60 | – (0.91 to 1.10 ⚠) | – (0.94 to 1.06 ⚠) |
| MSVC | cross | 4 | 1.72–1.98 | 1.74–1.98 | – (0.88 to 1.10 ⚠) | – (1.02 to 1.18 ⚠) |
| MSVC | not pinned | 8 | 0.71–0.79 | 0.62–0.75 | – (0.80 to 1.05 ⚠) | – (0.75 to 1.13 ⚠) |
| MSVC | not pinned | 24 | 0.55–0.63 | 0.58–0.61 | – (0.97 to 1.09 ⚠) | – (0.93 to 1.02 ⚠) |
| GCC | same | 1 | 8.23–9.35 | 7.98–9.11 | 0.91 (1) | – (0.97 to 1.01 ⚠) |
| GCC | same | 2 | 6.91–7.39 | 6.66–7.21 | – (0.95 to 1.00 ⚠) | – (0.94 to 1.07 ⚠) |
| GCC | same | 4 | 1.58–1.70 | 1.60–1.67 | 0.99 (1) | 0.99–1.04 (3) |
| GCC | cross | 1 | 4.22–4.58 | 3.49–4.35 | – (0.78 to 0.96 ⚠) | – (0.83 to 1.08 ⚠) |
| GCC | cross | 2 | 4.03–4.35 | 3.98–4.58 | – (0.92 to 1.12 ⚠) | – (0.92 to 1.08 ⚠) |
| GCC | cross | 4 | 0.71–0.75 | 0.67–0.70 | 0.90–0.95 (3) | 1.00–1.01 (2) |
| GCC | not pinned | 8 | 0.14–0.20 | 0.13–0.26 | – (0.76 to 1.31 ⚠) | – (0.58 to 1.57 ⚠) |
| GCC | not pinned | 24 | 0.09–0.15 | 0.09–0.12 | – (0.77 to 1.14 ⚠) | – (0.76 to 1.16 ⚠) |
| Clang | same | 1 | 8.25–8.96 | 8.05–8.63 | 0.96–0.98 (2) | 0.97 (2) |
| Clang | same | 2 | 6.94–7.58 | 7.01–7.26 | 0.96–1.00 (2) | 1.02–1.08 (2) |
| Clang | same | 4 | 1.60–1.73 | 1.56–1.64 | 0.92–0.96 (4) | 0.98–1.00 (4) |
| Clang | cross | 1 | 4.34–4.65 | 3.74–4.40 | – (0.83 to 1.01 ⚠) | – (0.90 to 1.20 ⚠) |
| Clang | cross | 2 | 3.61–4.09 | 4.05–4.41 | – (0.99 to 1.18 ⚠) | – (1.05 to 1.18 ⚠) |
| Clang | cross | 4 | 0.72–0.78 | 0.65–0.75 | 0.88–0.96 (3) | 0.98–1.07 (3) |
| Clang | not pinned | 8 | 0.12–0.32 | 0.12–0.20 | – (0.52 to 1.16 ⚠) | – (0.63 to 1.43 ⚠) |
| Clang | not pinned | 24 | 0.09–0.11 | 0.09–0.12 | 1.00 (1) | 1.00 (1) |

### Results: Stage 20, `WorkStealingPool::wait`

**Parallel sort: speed-up over `std::sort`** by number of workers (range
over the invocations where both rows have cv < 5%, count of 3 in
brackets):

![Parallel sort speed-up over std::sort](docs/figures/sort_speedup.svg)

| Toolchain | Elements | `std::sort`, ms | 1 | 2 | 4 | 8 | 12 | 24 |
|---|---|---|---|---|---|---|---|---|
| MSVC | 65,536 | 2.39–2.40 | 0.82 (1) | 1.85 (3) | 3.02–3.06 (3) | 2.99–3.02 (3) | 2.98–3.02 (3) | 2.96–2.99 (3) |
| MSVC | 1,048,576 | 49.60–49.70 | 0.99–1.00 (3) | 1.84–1.85 (3) | 2.99–3.04 (3) | 4.24–4.28 (3) | 4.86–4.97 (3) | 5.91–5.98 (3) |
| MSVC | 16,777,216 | 944.00–949.00 | 0.98 (3) | 1.85–1.86 (3) | 3.12–3.17 (3) | 4.30–4.35 (3) | 5.31–5.52 (2) | 6.64–6.84 (3) |
| GCC | 65,536 | 2.21–2.21 | – (0.87 to 0.89 ⚠) | 1.81–1.83 (3) | 2.87–2.92 (3) | 2.84–2.86 (3) | 2.80–2.84 (3) | 2.54–2.56 (3) |
| GCC | 1,048,576 | 43.80–43.80 | 0.92 (3) | 1.71–1.72 (3) | 2.75 (3) | 3.84 (3) | 4.38–4.39 (3) | 4.97–5.03 (3) |
| GCC | 16,777,216 | 827.00–828.00 | 0.89 (3) | 1.67–1.68 (3) | 2.82–2.83 (3) | 3.92–4.00 (3) | 4.45–4.73 (2) | 5.75–5.82 (2) |
| Clang | 65,536 | 2.23–2.24 | – (0.94 to 0.98 ⚠) | 2.03–2.06 (3) | 3.44–3.46 (3) | 3.36–3.38 (3) | 3.29–3.31 (3) | 2.92–2.96 (3) |
| Clang | 1,048,576 | 43.90–44.10 | 1.12–1.13 (3) | 2.12–2.13 (3) | 3.66–3.69 (3) | 5.52–5.57 (3) | 6.55–6.64 (3) | 7.62–7.66 (3) |
| Clang | 16,777,216 | 825.00–828.00 | 1.16 (3) | 2.23–2.24 (3) | 3.97–4.02 (3) | 5.90–6.09 (3) | 7.64–7.79 (3) | 9.93–10.10 (3) |

**The same with 4,194,304 elements and 12 workers, by leaf size:**

| Toolchain | 64 | 1,024 | 16,384 | 262,144 |
|---|---|---|---|---|
| MSVC | 4.71–4.79 (3) | 4.81–4.86 (2) | 4.93–5.19 (3) | 4.83–4.88 (3) |
| GCC | 1.95–1.97 (3) | 4.21–4.35 (2) | 4.54–4.69 (3) | 4.53–4.58 (3) |
| Clang | 2.36–2.42 (3) | 7.04–7.19 (3) | 7.40–7.51 (3) | 6.15–6.18 (3) |

**Cost for code that does not call `wait`: throughput after ÷ before**
(count of 5 in brackets):

| Toolchain | Layout | Workers | `post`, outside | `post`, tree | `submit`, outside | `submit`, tree |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 0.89 (1) | 0.96–0.97 (5) | 0.97–1.01 (5) | 0.99 (1) |
| MSVC | same | 2 | 0.93–1.04 (5) | 0.96–0.98 (5) | 0.98–1.01 (5) | 0.97–1.05 (2) |
| MSVC | same | 4 | 0.91–1.05 (4) | 0.95–1.00 (5) | 0.98–1.01 (5) | 0.98 (2) |
| MSVC | cross | 1 | 0.91–0.99 (3) | 0.97–0.98 (5) | – (0.91 to 1.15 ⚠) | – (0.91 to 1.04 ⚠) |
| MSVC | cross | 2 | – (0.93 to 1.14 ⚠) | 0.96–0.97 (5) | 0.95–1.02 (5) | 0.92–1.07 (4) |
| MSVC | cross | 4 | – (0.87 to 1.08 ⚠) | 0.94–1.01 (5) | 0.98–1.03 (5) | 0.97–1.01 (4) |
| GCC | same | 1 | 0.98–1.06 (3) | 0.97–0.99 (5) | 0.99 (4) | 0.95–1.02 (5) |
| GCC | same | 2 | 1.03 (1) | 0.96–0.98 (5) | 0.95–1.07 (5) | 0.91–1.08 (3) |
| GCC | same | 4 | 0.97–1.02 (2) | 0.98–1.00 (4) | – (0.29 to 2.15 ⚠) | 0.95–1.12 (4) |
| GCC | cross | 1 | – (0.83 to 1.10 ⚠) | 0.98 (5) | 0.99–1.01 (2) | 0.96–1.00 (5) |
| GCC | cross | 2 | – (0.96 to 1.10 ⚠) | 0.98–1.00 (4) | – (0.83 to 1.17 ⚠) | 0.96–1.04 (4) |
| GCC | cross | 4 | 0.94–1.04 (2) | 0.98–0.99 (4) | – (0.95 to 1.04 ⚠) | 0.92–1.08 (4) |
| Clang | same | 1 | 0.92–1.05 (5) | 0.98–0.99 (4) | 0.99–1.00 (4) | 0.98–1.01 (5) |
| Clang | same | 2 | 1.02 (1) | 0.96–1.00 (5) | 0.96–1.06 (5) | 0.92–1.08 (5) |
| Clang | same | 4 | 0.95–1.00 (3) | 0.99 (2) | 1.08 (1) | 0.89 (1) |
| Clang | cross | 1 | – (0.85 to 1.20 ⚠) | 0.97–1.00 (5) | 0.97–1.04 (3) | 0.98–1.01 (4) |
| Clang | cross | 2 | – (0.92 to 1.06 ⚠) | 0.98–0.99 (4) | 1.03 (1) | 0.98–1.03 (3) |
| Clang | cross | 4 | 1.03–1.07 (2) | 0.98–1.01 (5) | – (0.94 to 1.07 ⚠) | 0.90–1.07 (5) |

**Control: the old library against itself**, same runs:

| Toolchain | Layout | Workers | `post`, outside | `post`, tree | `submit`, outside | `submit`, tree |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 1.01 (1) | 1.00–1.02 (5) | 0.98–1.08 (5) | 1.00–1.06 (2) |
| MSVC | same | 2 | 0.93–1.04 (5) | 0.98–1.01 (4) | 1.00–1.03 (5) | 0.96–1.08 (3) |
| MSVC | same | 4 | 0.93–1.04 (4) | 0.98–1.04 (5) | 0.99–1.01 (5) | – (0.96 to 1.03 ⚠) |
| MSVC | cross | 1 | 0.96–1.04 (4) | 1.00–1.01 (5) | 0.97 (1) | – (0.98 to 1.06 ⚠) |
| MSVC | cross | 2 | – (0.95 to 1.05 ⚠) | 0.99–1.00 (5) | 0.97–1.04 (5) | 1.00–1.04 (3) |
| MSVC | cross | 4 | 1.02 (1) | 1.00–1.02 (5) | 0.98–1.05 (5) | 0.99–1.02 (3) |
| GCC | same | 1 | 1.00–1.02 (2) | 0.99–1.01 (5) | 0.98–1.00 (3) | 0.98–1.04 (5) |
| GCC | same | 2 | – (0.95 to 1.04 ⚠) | 0.99–1.00 (5) | 0.98–1.01 (4) | 0.91–0.99 (3) |
| GCC | same | 4 | 0.99–1.06 (2) | 1.00–1.01 (5) | – (0.67 to 2.23 ⚠) | 0.98–1.02 (2) |
| GCC | cross | 1 | – (0.84 to 1.10 ⚠) | 0.99–1.00 (5) | 1.00–1.03 (3) | 0.96–1.03 (5) |
| GCC | cross | 2 | – (0.93 to 1.05 ⚠) | 0.99–1.03 (4) | 0.96 (1) | 0.94–1.09 (3) |
| GCC | cross | 4 | 1.00 (1) | 0.98–1.00 (5) | – (0.87 to 1.01 ⚠) | 0.94–1.11 (5) |
| Clang | same | 1 | 0.92–1.07 (4) | 0.98–1.00 (5) | 0.99–1.02 (5) | 0.98–1.01 (5) |
| Clang | same | 2 | – (0.96 to 1.01 ⚠) | 0.99–1.01 (5) | 0.98–1.04 (3) | 0.94–1.10 (4) |
| Clang | same | 4 | 0.99–1.01 (4) | 0.96–1.02 (4) | – (0.26 to 4.02 ⚠) | 0.89–1.00 (4) |
| Clang | cross | 1 | – (0.80 to 1.24 ⚠) | 1.00–1.01 (5) | 0.95–1.05 (3) | 0.98–1.01 (5) |
| Clang | cross | 2 | – (0.93 to 1.01 ⚠) | 0.97–1.01 (5) | 1.07 (1) | 0.89–0.97 (5) |
| Clang | cross | 4 | 0.98–1.02 (2) | 0.98–1.02 (5) | 1.01–1.02 (2) | 0.87–0.99 (5) |

### Results: Stage 21, established libraries

Millions of tasks per second, higher is better, unless stated otherwise:
range over the invocations with cv < 5%, count of 3 in brackets. The first
three benchmarks use empty tasks, so they show only the cost of scheduling.

![Throughput of both pools and four libraries](docs/figures/libraries_throughput.svg)

**Tasks from outside**: one thread submits 10,000 tasks. Pinned to one L3
group:

| Toolchain | Workers | `ThreadPool` | `WorkStealingPool` | BS::thread_pool | Asio | Taskflow | oneTBB | oneTBB, main helps |
|---|---|---|---|---|---|---|---|---|
| MSVC | 1 | 24.4–25.2 (2) | 24.2 (1) | – (6.7 to 7.7 ⚠) | 6.8–7.1 (2) | 6.7–7.0 (3) | 11.0–11.1 (3) | 12.5–12.9 (3) |
| MSVC | 2 | 15.6–16.4 (3) | 15.9–16.7 (3) | 5.4–5.6 (3) | 2.6–2.7 (3) | 6.1 (3) | 9.5–10.0 (2) | 21.9–22.7 (2) |
| MSVC | 4 | 8.1–8.5 (3) | 7.9–8.6 (3) | 3.2–3.4 (3) | 1.2 (1) | 5.6–5.7 (3) | 8.4–8.8 (3) | 24.2–24.5 (3) |
| GCC | 1 | 9.1–9.4 (2) | 8.6–9.1 (3) | 3.2 (2) | 5.9 (1) | 6.9–7.4 (3) | 11.1–11.3 (3) | 13.6–13.9 (3) |
| GCC | 2 | – (6.4 to 7.0 ⚠) | – (6.2 to 7.3 ⚠) | 3.4 (1) | 2.9 (1) | 6.3–6.6 (3) | 10.4–10.6 (3) | 25.9 (3) |
| GCC | 4 | 1.7 (1) | 1.6 (1) | 0.6–0.7 (2) | 1.2 (2) | 5.8–6.2 (3) | 8.9–9.0 (3) | 27.8 (3) |
| Clang | 1 | 8.9–9.1 (2) | 7.9–8.3 (2) | – (2.8 to 2.9 ⚠) | – (6.6 to 7.3 ⚠) | 7.4–7.5 (3) | 11.2–11.5 (3) | 12.9–13.1 (3) |
| Clang | 2 | – (7.0 to 7.2 ⚠) | – (7.0 to 7.2 ⚠) | 3.5–3.6 (2) | – (2.9 ⚠) | 6.7 (3) | 9.3 (3) | 24.6–25.0 (3) |
| Clang | 4 | 1.5 (1) | 1.6 (1) | 0.7 (2) | 1.2 (1) | 6.3–6.4 (2) | 8.7 (3) | 26.7–27.1 (3) |

Not pinned:

| Toolchain | Workers | `ThreadPool` | `WorkStealingPool` | BS::thread_pool | Asio | Taskflow | oneTBB | oneTBB, main helps |
|---|---|---|---|---|---|---|---|---|
| MSVC | 4 | 9.57 (1) | – (6.03 to 9.06 ⚠) | 3.48–3.52 (2) | 0.86 (1) | – (5.17 to 7.00 ⚠) | 8.81–9.09 (2) | 19.72–20.16 (2) |
| MSVC | 12 | 0.75–0.76 (2) | 0.73–0.74 (2) | 0.58–0.59 (2) | 0.51 (2) | 2.76 (1) | 3.33–3.41 (2) | 12.82–13.62 (2) |
| MSVC | 24 | 0.67 (2) | 0.64–0.66 (2) | 0.32–0.45 (3) | 0.52 (1) | – (2.23 to 2.32 ⚠) | 2.71–2.78 (3) | 11.58–12.42 (3) |
| GCC | 4 | – (1.10 to 1.59 ⚠) | 1.37 (1) | 0.47–0.48 (2) | 0.91 (1) | – (5.68 to 7.23 ⚠) | 9.10–9.26 (2) | 23.46–23.56 (2) |
| GCC | 12 | 0.13 (1) | 0.13 (1) | 0.13 (2) | 0.53 (1) | 2.19–2.29 (2) | 3.29–3.37 (3) | 16.02 (1) |
| GCC | 24 | 0.13 (1) | 0.13 (2) | 0.13 (1) | 0.51–0.53 (2) | – (0.01 to 0.03 ⚠) | 2.65–2.69 (3) | 14.37 (1) |
| Clang | 4 | 1.41–1.43 (3) | 1.45 (1) | 0.46–0.48 (2) | 0.88–0.89 (2) | 7.00–7.12 (2) | 9.14–9.18 (3) | 23.02–23.27 (3) |
| Clang | 12 | 0.13 (2) | 0.13 (2) | 0.13 (2) | 0.53 (1) | 1.75–1.80 (2) | 3.31–3.34 (3) | 15.10–15.35 (2) |
| Clang | 24 | 0.13 (2) | 0.13 (2) | 0.13 (3) | 0.53 (2) | – (0.01 to 0.03 ⚠) | 2.78 (3) | 13.81–13.99 (3) |

"oneTBB, main helps" is a `task_group` used from outside, where the
submitting thread also runs tasks; "oneTBB" is `task_arena::enqueue`.
Asio and BS::thread_pool have no way to wait for subtasks inside a task, so
they appear only in the benchmarks without waiting.

**Tree, nobody waits**: every task creates two more. "Asio, `defer`" adds
them with `asio::defer` instead of `asio::post`. Pinned:

| Toolchain | Workers | `ThreadPool` | `WorkStealingPool` | BS::thread_pool | Asio | Asio, `defer` | Taskflow | oneTBB |
|---|---|---|---|---|---|---|---|---|
| MSVC | 1 | 32.7 (3) | 27.9 (1) | 10.7 (3) | 26.3–27.2 (2) | 27.2 (1) | – (16.0 to 17.3 ⚠) | 29.7 (1) |
| MSVC | 2 | 20.9–21.6 (3) | 52.6–53.6 (3) | 8.3–8.8 (3) | 10.4–10.7 (3) | 14.5–14.6 (2) | 24.3–24.7 (2) | 57.5–58.4 (3) |
| MSVC | 4 | 13.5–13.6 (3) | 95.3–96.6 (3) | 6.0–6.2 (2) | 7.3 (2) | 10.3 (2) | 33.6–34.2 (2) | 108.9–111.6 (3) |
| GCC | 1 | 22.3–22.5 (3) | 23.5 (2) | 8.5–8.6 (3) | 29.9–30.5 (2) | 29.1–30.6 (3) | – (14.0 to 16.5 ⚠) | 31.3–32.0 (3) |
| GCC | 2 | – (5.7 to 6.0 ⚠) | 44.3 (2) | 2.7 (1) | 11.9 (2) | 15.2–15.4 (3) | 19.1 (1) | 62.1–62.7 (3) |
| GCC | 4 | 11.9–12.1 (3) | 77.2–77.7 (3) | 4.7–4.9 (3) | 7.6–7.7 (3) | 10.7–11.0 (3) | 31.3–33.3 (2) | 118.2–118.9 (2) |
| Clang | 1 | 22.4–22.5 (2) | 23.5–23.6 (3) | 8.5 (2) | 28.9 (1) | 29.4–29.6 (2) | 9.9–10.0 (2) | 31.4–31.6 (2) |
| Clang | 2 | 6.0–6.2 (2) | 44.4–44.6 (2) | 2.5–2.6 (3) | 11.7 (1) | 14.5–15.5 (3) | 16.1–16.5 (2) | 60.9–62.0 (3) |
| Clang | 4 | 11.3–11.5 (2) | 77.7 (1) | 4.7–4.9 (3) | 7.6–7.8 (3) | 11.0–11.2 (3) | 28.1–29.1 (3) | 118.1–118.2 (2) |

Not pinned:

| Toolchain | Workers | `ThreadPool` | `WorkStealingPool` | BS::thread_pool | Asio | Asio, `defer` | Taskflow | oneTBB |
|---|---|---|---|---|---|---|---|---|
| MSVC | 4 | 15.53 (1) | 68.69–77.49 (3) | 6.13–6.27 (2) | 7.34–7.65 (2) | 10.54–11.22 (2) | 35.14 (1) | 73.38–75.49 (2) |
| MSVC | 12 | – (1.51 to 2.45 ⚠) | 98.71–98.74 (2) | 0.72–0.78 (2) | 1.27 (2) | 1.89–1.93 (2) | 35.46 (1) | 137.11–137.76 (2) |
| MSVC | 24 | 0.90 (3) | 80.00–81.85 (3) | 0.57–0.62 (3) | 0.88–0.89 (3) | 1.45–1.47 (3) | 38.36–40.16 (3) | 153.93–154.54 (2) |
| GCC | 4 | 9.65 (1) | 61.11–61.54 (2) | 3.91–3.95 (2) | 8.11–8.16 (2) | 11.32–11.39 (2) | 30.70–32.89 (2) | 84.26–84.34 (2) |
| GCC | 12 | 2.55–2.65 (2) | 60.26–61.62 (3) | – (1.19 to 1.46 ⚠) | 1.35–1.37 (3) | 1.90–1.94 (2) | 29.31 (1) | 146.00–147.94 (3) |
| GCC | 24 | 1.98–2.01 (3) | 33.75 (1) | 1.27–1.29 (2) | 0.90–0.91 (3) | 1.44–1.46 (3) | 34.38–34.77 (3) | 141.97–144.54 (3) |
| Clang | 4 | 8.79–8.90 (2) | 62.27 (1) | 3.88–3.93 (3) | 7.98–8.03 (2) | 11.66 (1) | 27.60–28.78 (3) | 82.85–82.86 (2) |
| Clang | 12 | 2.54–2.56 (2) | 60.87–61.48 (2) | 1.34–1.36 (3) | 1.30–1.31 (3) | 1.89–1.94 (3) | 26.47–27.42 (2) | 145.52–147.36 (2) |
| Clang | 24 | 1.98 (1) | 34.83–35.46 (3) | 1.23–1.26 (3) | 0.88–0.90 (3) | 1.46–1.47 (3) | 31.40–31.94 (2) | 141.31–148.38 (3) |

**Tree, tasks wait**: every task creates one task, does the other half
itself and waits for the first, with `wait()`, `tf::TaskGroup::corun` and
`tbb::task_group::wait`. Pinned:

| Toolchain | Workers | `WorkStealingPool` | Taskflow | oneTBB |
|---|---|---|---|---|
| MSVC | 1 | 4.2 (2) | 16.8 (1) | 9.1 (2) |
| MSVC | 2 | 8.2–8.4 (3) | 32.6 (1) | 18.0–18.2 (3) |
| MSVC | 4 | 16.1 (1) | 58.8–61.4 (3) | 35.6–35.8 (2) |
| GCC | 1 | 2.3–2.5 (2) | 12.2–12.3 (2) | 9.8–10.0 (3) |
| GCC | 2 | 3.1–3.2 (3) | 23.2–24.2 (2) | 19.8 (1) |
| GCC | 4 | 2.7 (3) | – (37.5 to 44.9 ⚠) | 37.5–39.1 (2) |
| Clang | 1 | 2.4 (3) | 8.1–8.4 (3) | 9.0–9.1 (3) |
| Clang | 2 | 3.1–3.2 (3) | 16.1 (1) | 18.0–18.1 (3) |
| Clang | 4 | 2.6–2.7 (3) | 27.3 (1) | 35.3–35.6 (2) |

Not pinned:

| Toolchain | Workers | `WorkStealingPool` | Taskflow | oneTBB |
|---|---|---|---|---|
| MSVC | 4 | 11.84–12.74 (3) | – (43.51 to 51.33 ⚠) | 28.07 (1) |
| MSVC | 12 | 14.22–14.66 (2) | – (62.38 to 67.10 ⚠) | 74.09 (1) |
| MSVC | 24 | 8.98–9.11 (3) | – (62.29 to 93.13 ⚠) | 123.56–124.58 (3) |
| GCC | 4 | 2.90–2.94 (2) | 30.65 (1) | 31.38–31.45 (2) |
| GCC | 12 | 0.95–1.00 (3) | – (31.50 to 39.42 ⚠) | 78.23–78.65 (2) |
| GCC | 24 | 0.64–0.65 (2) | – (50.93 to 62.58 ⚠) | 118.00–119.28 (3) |
| Clang | 4 | 2.89–2.92 (2) | 25.09 (1) | 28.38–28.43 (3) |
| Clang | 12 | 0.98–1.00 (3) | – (31.44 to 31.79 ⚠) | 74.58–74.63 (3) |
| Clang | 24 | 0.62–0.63 (2) | – (46.43 to 54.45 ⚠) | 116.52–118.28 (3) |

**One future per task**, submitted from outside (oneTBB has no futures).
Pinned:

| Toolchain | Workers | `ThreadPool` | `WorkStealingPool` | BS::thread_pool | Asio | Taskflow |
|---|---|---|---|---|---|---|
| MSVC | 1 | 6.52 (1) | 5.99–6.01 (2) | 3.80 (1) | – (2.51 to 2.80 ⚠) | – (3.90 to 4.00 ⚠) |
| MSVC | 2 | 4.38 (1) | 4.10–4.30 (2) | 2.69–2.72 (2) | 1.67–1.75 (2) | 4.20 (1) |
| MSVC | 4 | 2.72–2.81 (3) | 2.47 (1) | 1.69–1.76 (3) | 0.91–0.97 (3) | – (3.73 to 3.94 ⚠) |
| GCC | 1 | 3.38 (1) | 3.12–3.21 (3) | 2.65–2.71 (3) | 3.16–3.23 (3) | 3.43–3.48 (3) |
| GCC | 2 | 3.57–3.58 (2) | 3.33–3.38 (2) | 2.23 (1) | 3.97–4.09 (2) | – (3.88 to 3.95 ⚠) |
| GCC | 4 | – (2.75 to 3.60 ⚠) | – (1.50 to 1.62 ⚠) | 0.57 (1) | – (1.31 to 1.68 ⚠) | 3.99–4.05 (2) |
| Clang | 1 | 3.29–3.37 (3) | 3.23–3.30 (3) | 2.66–2.72 (3) | 3.22 (1) | 2.89–3.05 (2) |
| Clang | 2 | 3.74–3.87 (2) | 3.34–3.39 (2) | 2.18–2.19 (2) | 3.98–4.00 (2) | 3.62–3.78 (2) |
| Clang | 4 | 3.61 (1) | – (1.45 to 1.79 ⚠) | – (0.48 to 0.54 ⚠) | 1.41 (1) | 3.40–3.51 (2) |

Not pinned:

| Toolchain | Workers | `ThreadPool` | `WorkStealingPool` | BS::thread_pool | Asio | Taskflow |
|---|---|---|---|---|---|---|
| MSVC | 4 | 2.80 (1) | – (1.48 to 2.46 ⚠) | 1.65–1.68 (2) | 0.69 (1) | – (2.16 to 3.70 ⚠) |
| MSVC | 12 | 0.62–0.64 (2) | 0.44–0.59 (2) | 0.39–0.53 (3) | 0.35–0.49 (3) | – (1.71 to 1.83 ⚠) |
| MSVC | 24 | 0.58 (2) | 0.55–0.56 (2) | 0.46–0.47 (2) | 0.33 (1) | – (0.79 to 0.82 ⚠) |
| GCC | 4 | – (0.71 to 1.23 ⚠) | – (0.67 to 1.46 ⚠) | – (0.38 to 0.56 ⚠) | – (1.44 to 2.33 ⚠) | 3.10 (1) |
| GCC | 12 | 0.13 (2) | 0.13 (2) | 0.13 (2) | – (0.42 to 0.49 ⚠) | 1.46–1.50 (3) |
| GCC | 24 | 0.13 (1) | 0.13 (1) | 0.12–0.13 (2) | 0.43 (2) | – (0.04 to 0.18 ⚠) |
| Clang | 4 | 1.05–1.15 (2) | 0.82 (1) | 0.44 (1) | – (1.65 to 2.35 ⚠) | 3.04–3.08 (2) |
| Clang | 12 | 0.13 (3) | 0.13 (2) | 0.13 (2) | 0.46 (1) | 1.49–1.50 (3) |
| Clang | 24 | 0.13 (3) | 0.13 (2) | 0.13 (1) | 0.43–0.44 (2) | – (0.10 to 0.42 ⚠) |

**Parallel sort** (the merge sort of Stage 20, same code for all three), in
milliseconds, lower is better. 1,048,576 elements:

| Toolchain | Workers | `WorkStealingPool` | Taskflow | oneTBB |
|---|---|---|---|---|
| MSVC | 1 | 50.50–53.10 (3) | 50.40–50.70 (2) | 50.50–53.20 (3) |
| MSVC | 4 | 19.10–19.50 (2) | – (18.30 ⚠) | 19.00 (1) |
| MSVC | 12 | 11.00–11.10 (3) | 11.00–11.10 (3) | 10.50–11.00 (2) |
| MSVC | 24 | 8.67–8.76 (3) | 8.50–8.67 (3) | 8.57–8.58 (3) |
| GCC | 1 | 48.20–49.10 (3) | 48.20–49.30 (3) | 47.30–49.30 (3) |
| GCC | 4 | 18.00–18.10 (2) | 18.00–18.30 (3) | 18.00–18.10 (2) |
| GCC | 12 | 11.20 (1) | 10.80 (2) | 10.60–10.90 (2) |
| GCC | 24 | 9.20–9.28 (3) | 8.33–8.69 (3) | 8.29–8.55 (3) |
| Clang | 1 | 41.90–42.70 (3) | 42.00–42.40 (3) | 41.90–42.50 (3) |
| Clang | 4 | 14.30 (2) | 14.30 (1) | 13.70–14.20 (2) |
| Clang | 12 | 7.78–7.90 (3) | 7.29–7.53 (3) | 7.24–7.49 (3) |
| Clang | 24 | 6.34–6.48 (3) | 5.75–5.78 (3) | 5.50–5.59 (3) |

16,777,216 elements:

| Toolchain | Workers | `WorkStealingPool` | Taskflow | oneTBB |
|---|---|---|---|---|
| MSVC | 1 | 995.0–1039.0 (3) | 980.0–1046.0 (3) | 977.0–1017.0 (3) |
| MSVC | 4 | 348.0–351.0 (3) | 340.0–351.0 (3) | 341.0–351.0 (2) |
| MSVC | 12 | 196.0 (1) | 186.0–188.0 (2) | 176.0–184.0 (2) |
| MSVC | 24 | – (152.0 to 160.0 ⚠) | 148.0 (1) | 141.0–142.0 (3) |
| GCC | 1 | 939.0–957.0 (3) | 940.0–945.0 (3) | 934.0–970.0 (3) |
| GCC | 4 | 332.0–339.0 (2) | 327.0–338.0 (3) | 327.0–329.0 (2) |
| GCC | 12 | 179.0–194.0 (2) | 182.0–188.0 (2) | 176.0–182.0 (2) |
| GCC | 24 | 156.0 (1) | 146.0–151.0 (2) | 140.0–142.0 (3) |
| Clang | 1 | 763.0–781.0 (3) | 762.0–775.0 (3) | 759.0–780.0 (3) |
| Clang | 4 | 239.0–252.0 (2) | 237.0–245.0 (2) | 240.0–246.0 (2) |
| Clang | 12 | 128.0 (1) | 119.0–124.0 (3) | 116.0–117.0 (3) |
| Clang | 24 | 95.9 (1) | 88.4–90.6 (3) | 87.3–87.8 (3) |

### Results: reproducibility of the key comparisons

Futures, tasks per second, every stage side by side. Stage 1 rows had
three pools only.

| Row | Stage, invocation | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|---|
| MSVC, 24 workers | 1, 1 ‡ | 304k | 384k | 384k | | |
| | 1, 2 | 305k | 384k | 386k | | |
| | 2, 1 | 314k | 390k | 388k | 379k | 436k |
| | 2, 2 | 330k ⚠ | 394k | 396k | 425k ⚠ | 424k |
| | 3, 1 | 320k | 408k | 405k | 399k | 411k |
| | 3, 2 | 313k | 551k | 384k | 382k | 402k |
| MSVC, 1 worker | 1, 1 ‡ | 2.02M ⚠ | 6.62M | 6.52M | | |
| | 1, 2 | 2.68M ⚠ | 6.56M | 6.62M | | |
| | 2, 1 | 3.16M ⚠ | 6.37M | 6.19M | 6.37M | 6.27M |
| | 2, 2 | 4.32M ⚠ | 6.18M ⚠ | 6.09M | 6.13M | 6.04M |
| | 3, 1 | 3.32M ⚠ | 6.63M | 6.71M | 6.21M | 6.18M |
| | 3, 2 | 3.21M ⚠ | 6.28M | 7.85M | 6.42M | 6.23M |
| GCC, 24 workers | 1, 2 | 89.3k | 87.3k | 88.4k | | |
| | 2, 1 | 102k ⚠ | 87.0k | 91.1k | 91.4k | 101k |
| | 2, 2 | 120k ⚠ | 136k ⚠ | 92.9k | 93.2k | 106k |
| | 3, 1 | 93.1k | 93.9k | 94.1k | 93.8k | 159k |
| | 3, 2 | 90.3k | 91.7k | 92.5k | 93.1k | 153k |
| Clang, 24 workers | 2, 1 | 165k | 163k | 162k | 159k | 158k |
| | 2, 2 † | 140k ⚠ | 120k ⚠ | 126k ⚠ | 123k ⚠ | 128k ⚠ |
| | 3, 1 | 90.3k | 162k | 88.7k | 90.4k | 102k |
| | 3, 2 | 111k ⚠ | 90.7k | 90.8k | 91.4k | 104k |

Two further MSVC invocations in Stage 2 (stale three-pool build) agree
in direction with the MSVC rows: TP was slower than CV and SCB at 24
workers (354k ⚠ and 326k ⚠ versus 401k and 421k, and 463k ⚠ and 507k ⚠).

### What the numbers show

Findings marked *reproduced* held in more than one invocation on rows with
cv under 5%.

- **Throughput falls as workers are added, for every pool on every
  toolchain.** In Stage 2, invocation 1, with stable rows, cost per task
  rose about 14x to 17x from 1 to 24 workers: MSVC about 0.16 to 2.3-2.6 µs,
  GCC about 0.7 to 9.9-11.5 µs, Clang about 0.36 to 6.1-6.3 µs. This is
  the main result and nothing tried so far changes it. With empty tasks and
  a single submitting thread this is the expected direction for a
  single-queue pool: more workers add contention and wake-ups, not useful
  work.
- **From 4 workers up, the submitting thread sets the pace**
  (*reproduced* in Stage 3: all five pools, all three toolchains, both
  invocations, `submit_share` cv under 1% at 16 to 24 workers). The submit
  loop takes 99% of the time on GCC and Clang and about 97% on MSVC at 16
  and 24 workers, and over 90% already at 4. The workers keep up with
  whatever one thread can submit, so adding workers cannot raise
  throughput in this benchmark; it only makes each submit more expensive.
  At these worker counts a worker is always asleep, so every submit also
  calls `notify` (`notify_share` 100%, see the next finding). What this
  does not yet show is how much of each submit is waiting for the mutex
  and how much is the wake-up call itself.
- **Skipping the notify only happens at low worker counts**
  (*reproduced* in Stage 3). `SkipNotifyPool` skipped almost every
  notify at 1 and 2 workers (it notified on 0.2% to 2% of submits), about
  a quarter to three quarters at 4, and none at 16 and 24, on every
  toolchain. Its throughput has only been compared with `StopCbPool` at
  high worker counts so far, where the two run the same code path.
- **At 1 worker, `ThreadPool`'s submit is relatively more expensive**
  (observation): its `submit_share` was 0.63 to 0.68 on GCC and Clang
  against 0.25 to 0.37 for the other pools, and 0.87 on MSVC against 0.59
  to 0.73. The MSVC values have cv under 1% in both invocations; the
  GCC and Clang `ThreadPool` values are ⚠. Consistent with
  `condition_variable_any` making `notify` dearer, but not tested. Stage 4
  makes this a reproduced finding; see the `post` findings below.
- **`post` is about 1.8x to 2.7x faster than `submit` at 1 worker** for
  the plain condition-variable pools (*reproduced* in Stage 4 on GCC: SCB
  1.79x and 2.02x, Spin 2.66x and 2.70x; on MSVC: SCB 2.67x and 2.46x,
  Skip 2.72x and 2.51x). Clang agrees on the rows that were stable in one
  invocation (1.84x to 2.22x). At one worker, building and completing the
  future is about half to two thirds of the cost of a task.
- **At 16 to 24 workers on GCC and Clang, `post` makes no difference**
  (*reproduced* on GCC: 0.92x to 1.02x for all five pools in both
  invocations; Clang the same on its stable rows). `submit_share` stays at
  1.00 with `post` too. So at those worker counts the future is not what
  limits the submitting thread; the mutex and the wake-up are, which
  `post_batch` tests (Stage 16).
- **On MSVC at 24 workers, `post` helps the plain condition-variable
  pools by 1.08x to 1.42x** (CV and SCB, both invocations stable). The
  direction holds; the size is not reproducible.
- **With `post`, `ThreadPool` is the slowest pool at 1 worker, and its
  submitting thread is the bottleneck at every worker count, on every
  toolchain** (*reproduced*). Its `submit_share` with `post` was 0.997 to
  1.00 everywhere (cv at most 0.11%), against 0.80 to 0.92 for the other
  pools at 1 worker on GCC and Clang and 0.50 to 0.57 on MSVC. Throughput
  with `post` at 1 worker, `ThreadPool` against `StopCbPool`: GCC 3.06M
  and 3.15M against 5.16M and 5.51M (1.7x), MSVC 5.73M and 6.16M
  against 17.9M and 16.7M (2.7x to 3.1x), all stable. At 24 workers on
  MSVC: 318k and 295k against 563k and 462k. `ThreadPool` differs from
  `StopCbPool` in `condition_variable_any` and in two details that should
  favour `ThreadPool` or cost little (see Caveats), so the likeliest cause
  is `condition_variable_any`, now on every toolchain at low worker
  counts, not only on MSVC. Stage 5 confirms this; see the next findings.
- **Each `condition_variable_any` cost exists on every toolchain**
  (*reproduced*, single-call benchmarks, both invocations, cv under 5%
  except one Clang row): `notify_one` with nobody waiting costs 11.8 to 13.7
  ns instead of 1.7 to 2.2 ns (the hidden mutex), and a `wait` with a
  stop token whose predicate is already true costs 34 to 42 ns instead of
  0.2 to 1 ns (the per-call `stop_callback`). The second is paid once per
  task by `ThreadPool`'s worker while it holds the queue mutex.
- **On MSVC at 1 worker, `condition_variable_any` explains most of
  `ThreadPool`'s gap to `StopCbPool`, and the stop-token wait is the
  larger part** (*reproduced*: every step is stable in at least one
  invocation and matches the other). Relative to `StopCbPool`: changing
  only the cv type gives 0.80x and 0.80x; adding the stop-token wait gives
  0.39x and 0.39x; `ThreadPool` is at 0.32x and 0.33x. In log terms, the
  cv type is about a fifth of the gap, the stop-token wait about two
  thirds, and `ThreadPool`'s remaining differences the rest. `submit_share`
  moves the same way: 0.57 (SCB), 0.70, 0.98, 1.00 (TP), so it is the
  stop-token wait that makes the submitting thread the bottleneck. Clang
  agrees in its stable invocation (0.88x, 0.52x); GCC's rows at 1 worker
  are all ⚠.
- **On MSVC at 24 workers, the cv type alone costs about a quarter**
  (*reproduced*: 0.78x and 0.74x, both stable), and `ThreadPool` is at
  0.75x and 0.69x. The stop-token step is not consistent (0.48x, then
  0.75x).
- **On GCC and Clang at 24 workers, none of the steps matters** (0.95x
  to 1.07x on stable rows), as in Stage 4: there the mutex and the
  wake-up dominate whatever the condition variable is.
- **The guarded wait removes the stop-token cost** (*reproduced*). On
  every stable pair at 1 and 2 workers, `AnyTokenGuardPool` is within
  0.05 of `AnyCbPool`, i.e. what is left is the condition-variable type.
  Gain over today's mechanism (`AnyTokenPool`): MSVC 1.54x and 1.59x at 2
  workers (both stable) and 1.67x at 1 worker (stable invocation); GCC
  1.62x and Clang 1.47x at 1 worker (stable invocation). No difference at
  16 to 24 workers on GCC and Clang.
- **What the guard leaves is the `condition_variable_any` type itself**:
  `AnyTokenGuardPool` reaches 0.67x to 0.82x of `StopCbPool` at 1 to 2
  workers on the stable rows of all three toolchains, and 0.73x to 0.79x
  on MSVC at 24 workers (both stable). So the full switch should be worth
  a further 1.2x to 1.5x at 1 to 2 workers on every toolchain and about
  1.3x on MSVC at 24 workers.
- **Stage 7: the switch makes `ThreadPool` 1.5x to 2.4x faster with
  `post` at 1 worker on every toolchain** (*reproduced*, stable
  invocations only: GCC 1.64x to 2.15x in 4 of 5, Clang 1.81x to 2.43x in
  4 of 5, MSVC 1.50x to 2.21x in 3 of 5). The size depends on the
  session: on GCC and Clang invocation 1 gave the highest values and
  invocations 3 to 5 agree with each other at 1.6x to 1.9x. `submit`
  gains 1.18x to 2.15x at 1 worker (*reproduced*, stable invocations:
  GCC 1.36x to 1.39x in 3, Clang 1.41x to 2.15x in 4, MSVC 1.18x to 1.35x
  in 3).
- **At 24 workers the switch changes nothing on GCC and Clang**
  (*reproduced*: 0.96x to 1.04x, all stable) **and helps on MSVC**
  (*reproduced*: `submit` 1.30x to 1.71x in all 5 invocations, `post`
  1.35x to 1.52x in 4 of 5). There the new `ThreadPool` matches
  `StopCbPool` (0.97x to 1.08x on stable rows).
- **After the switch `ThreadPool` is level with `StopCbPool` at 16 to 24
  workers on every toolchain and slower on MSVC at 1 to 4 workers.** On
  MSVC with `post` it reaches 0.69x to 0.77x at 1 worker (*reproduced*,
  4 of 5 stable), and 0.57x to 0.61x at 2 workers and 0.41x to 0.42x at
  4 workers (stable in invocations 3 to 5, one session); `submit` shows
  the same at 0.71x to 0.87x. So one of its remaining differences costs
  something on MSVC. This is the same gap the next bullet reported before
  the switch.
- **At 1 worker on GCC and Clang the comparison with `StopCbPool` is not
  settled.** With `post`, `ThreadPool` was 1.12x to 1.19x faster in
  invocation 1 and 0.84x to 0.98x of it in invocations 3 to 5 (all
  stable); `ThreadPool` itself held its level, the comparison pool moved.
  With `submit`, `ThreadPool` was faster in every stable invocation (GCC
  1.08x to 1.10x, Clang 1.09x to 1.15x), but GCC's stable rows all come
  from one session. Clang `submit` at 4 workers was 2.33x to 2.39x faster
  than `StopCbPool` (invocations 1 and 3, stable); the rest are ⚠ but
  agree (2.04x to 2.20x).
- **`ThreadPool` was slower than `AnyTokenPool` on MSVC**, although both
  wait the same way: 0.30x against 0.40x at 1 worker (stable invocation)
  and 0.52x and 0.71x against 0.73x and 0.77x at 24 workers (all stable),
  as in Stage 5 (0.33x against 0.39x). Its remaining differences
  (`stopping_` check, `Task` built outside the lock, `post`'s wrapper
  lambda) are therefore not free on MSVC. Stage 8 located it at 1 to 4
  workers (next bullet); the 24-worker part was measured before the
  switch and not since.
- **Stage 8: on MSVC, building the `Task` before taking the lock is the
  whole gap between `ThreadPool` and `StopCbPool` at 1 to 4 workers**
  (*reproduced*, all 3 invocations stable). `OutsidePool`, which differs
  from `StopCbPool` only in that, runs at 0.67x to 0.77x at 1 worker,
  0.54x to 0.62x at 2 and 0.41x at 4; `ThreadPool` runs at 0.64x to 0.76x,
  0.55x to 0.60x and 0.40x to 0.41x. The `stopping_` check costs nothing
  (0.98x to 1.02x), nor does the call into another function (`CallPool`
  matches `OutsidePool`), and `ReplicaPool`, with all three, matches
  `ThreadPool` (0.97x to 1.02x), so nothing else is left, including
  `post`'s `std::invoke` wrapper. At 24 workers none of the differences
  matters (0.99x to 1.02x).
- **On Clang the same change costs about 10% in `OutsidePool` at 1 and 2
  workers** (0.89x to 0.92x, all stable), but `ThreadPool` itself is at
  0.94x to 1.00x there. On GCC no difference stands out beyond the
  run-to-run spread.
- **Stage 9: with the `Task` built under the lock, `ThreadPool` matches
  `StopCbPool` on every toolchain** (*reproduced*: 0.92x to 1.06x on
  every stable row, `post` and `submit`, 1 to 24 workers). On MSVC with
  `post` this makes it 1.40x to 1.50x faster than before at 1 worker,
  1.80x to 1.87x at 2 and 2.44x to 2.65x at 4 (all stable); with `submit`
  1.32x to 1.35x at 2 workers and 1.24x to 1.27x at 4. GCC `post` gains
  1.10x to 1.16x at 1 and 2 workers. Nothing changes at 24 workers.
- **The fix costs `submit` about 10% on GCC and Clang at 1 and 2
  workers** (*reproduced*: new ÷ old 0.82x to 0.94x, all stable rows).
  There `ReplicaPool`, which builds the `Task` before the lock, was 1.06x
  to 1.16x faster than `StopCbPool`, so for `submit` the old order was
  the better one on libstdc++; the Stage 7 observation that `ThreadPool`
  beat `StopCbPool` with `submit` at 1 worker (1.08x to 1.15x) came from
  this. With `post` the new order is as fast or faster on every
  toolchain. The fix was kept because its gains (up to 2.6x) are much
  larger than this cost; building the `Task` outside the lock for
  `submit` only, on libstdc++, would recover it but is not done.
- **Stage 10: the small-buffer `Task` makes `post` about 1.5x faster on
  MSVC at 1 worker** (*reproduced*: `StopCbPool` 1.48x to 1.53x with it
  than with the heap-only `Task`, all 6 invocations stable; `ThreadPool`
  1.65x to 1.67x, 5 of 6), **and 1.13x to 1.45x at 24 workers** (all
  stable). On GCC at 1 worker `post` gains 1.17x to 1.37x (2 and 3
  stable invocations). With `submit`, which still allocates the
  `packaged_task`'s shared state, `StopCbPool` gains 1.01x to 1.28x at 1
  worker on every toolchain (4 to 5 stable each). At 24 workers GCC and
  Clang do not change. One stable row is a loss: MSVC `submit` at 24
  workers, 0.81x in one invocation (the other four 1.04x to 1.09x); every
  other stable row is 0.94x or higher. 2 and 4 workers could not be
  measured (see Stage 10 results). On MSVC at 1 worker the gain holds
  against a rebuilt Stage 9 binary too (`StopCbPool` 1.49x to 1.60x, all
  3 rounds stable).
- **Possible cost on GCC and Clang at 2 workers** (not a finding: every
  ratio is ⚠). The small-buffer pools were unstable there (cv 19% to
  30%) where the heap-`Task` pools were not (2% to 8%), in two separate
  runs, with mostly lower means (32 of 36 ratios 0.70x to 0.97x). Stage
  11 locates it in the placement: see below.
- **Stage 11: placing the workers on the other L3 group than the
  submitting thread halves throughput** (*reproduced*: same group ÷
  cross group 1.44x to 2.72x on every stable row, 1 to 4 workers, all
  three toolchains and all three pools; 3.0x to 3.9x on MSVC at 4
  workers for the small-buffer pools, ⚠). Pinned to one group, more rows
  were stable than unpinned: MSVC 27 of 27 (unpinned 23), GCC and Clang
  20 of 27 (unpinned 15).
- **The small-buffer `Task` gains at 1 worker in every layout**
  (*reproduced*: `StopCbPool` 1.37x to 1.53x pinned to one group, 1.05x
  to 1.40x across groups, all toolchains). **At 2 workers it depends on
  the placement on GCC and Clang**: 1.01x to 1.08x within one group, but
  0.81x to 0.89x across groups (*reproduced*: 2 stable invocations for
  `ThreadPool` on GCC and `StopCbPool` on Clang, 1 for the other pool).
  That explains the unstable, mostly lower Stage 10 rows at 2 workers.
  On MSVC it gains at 2 workers in both layouts (1.14x to 1.26x).
- **On MSVC at 4 workers within one group, the small-buffer `Task` was
  slower in Stage 11** (`StopCbPool` 0.81x to 0.82x and `ThreadPool`
  0.82x to 0.84x of `HeapTaskPool`, all 3 invocations stable). *Not
  reproduced in Stage 12*: 0.79x in one invocation, 1.08x and 1.11x in
  the other two, all stable, because `StopCbPool` there runs at two
  levels (7.7M or 10.9M to 11.7M items/s). Stage 11 saw only the lower
  one. Stage 13 traces the levels to the pool's position in memory (see
  below).
- **Stage 12: the deque does not explain the cross-group cost at 2
  workers on GCC.** With `RingQueue`, the small-buffer `Task` is still
  slower there (0.70x to 0.75x of the heap-only `Task`, 2 invocations
  stable). On Clang the ring version is 0.95x (1 stable; 0.91x and 0.99x
  ⚠), so not settled.
- **Stage 12: with the small-buffer `Task`, a ring buffer is faster than
  `std::deque` on GCC and Clang within one group** (*reproduced*: 1.05x
  to 1.20x at 1 to 4 workers, most rows 2 or 3 stable invocations). With
  the heap-only `Task` the two queues are level (0.92x to 1.07x, except
  GCC at 1 worker, 0.93x to 1.22x). On MSVC within one group, mixed
  (0.80x to 1.13x, see the two `StopCbPool` levels); across groups at 1
  worker the ring is faster with both `Task` types (1.24x to 1.57x).
  Stage 15 repeats this at a fixed layout and does not confirm all of it
  (next item).
- **Stage 15: `ThreadPool` keeps `std::deque`.** A ring buffer had to win
  or tie on all three toolchains with both `post` and `submit`, and it
  does not: with the workers on the other L3 group it is slower at 1
  worker with `submit` on GCC (*reproduced*: 0.88x to 0.93x, 4 of 5
  stable) and Clang (0.82x to 0.84x, 2 stable) and with `post` on Clang
  (*reproduced*: 0.78x to 0.95x, 4 stable). Its gains are small and only
  with `post`: within one group 1.02x to 1.09x on MSVC at 2 and 4 workers
  and 1.06x to 1.18x on GCC (*reproduced*), and 1.17x to 1.35x on MSVC at
  24 workers (*reproduced*). With `submit` within one group the two are
  level where stable (0.96x to 1.06x). A burst of a million tasks did not
  leave either queue visibly slower, but the ring then holds 32 MB until
  the pool is destroyed.
- **Stage 16: `post_batch` is faster than `post` in a loop from 10 tasks
  per call** in every stable row (*reproduced*). The gain grows with the
  cost of sharing the lock. With 1,000 tasks per call at 4 workers within
  one group: 2.34x to 2.60x on MSVC, 15.4x to 17.2x on GCC and 16.1x to
  17.2x on Clang; across groups 27x to 30x on GCC and Clang. At 1 worker
  within one group, 100 per call gives 3.0x to 3.6x on GCC and Clang.
  Most of it is there at 100 tasks per call. At 2 workers GCC and Clang
  gain less from 100 per call (1.28x to 1.96x) than at 1 or 4 workers;
  the cause was not investigated.
- **Stage 16: a batch of one is slower than `post`** at 1 to 4 workers
  (*reproduced*: 0.35x to 0.49x on MSVC, 0.55x to 0.76x on GCC and
  Clang), so use `post` for single tasks.
- **Stage 17: `post_batch` does not split large batches.** While a single
  call queues 100,000 tasks, the longest `post` from another thread
  typically takes 0.19 to 0.71 ms (*reproduced*, 3 invocations). At 4
  workers on GCC and Clang that is no more than beside a plain `post`
  loop (0.17 to 0.89 ms). Calls of 1,000 did not reliably shorten it
  (0.62x to 1.82x); calls of 10,000 (0.20x to 0.73x) and 100 (0.18x to
  0.39x) did. What delays the other thread's task more is the queue in
  front of it: beside any batch size it starts after 1.7 to 5.1 ms at
  worst in a typical burst, and splitting shortens that by at most
  about a third. A caller who needs the shorter lock times can split the batch;
  inside the library it would give up "all or nothing" and the
  unbroken block. The maxima over all bursts are not used: even without a
  burst they reach 17.5 ms.
- **Stage 18: work stealing is far faster when tasks post tasks**
  (*reproduced*). On a binary tree of empty tasks `StealPool` runs at
  2.47x to 2.58x `ThreadPool` at 2 workers on MSVC and 7.1x to 7.8x on
  GCC and Clang; at 4 workers 6.6x to 7.6x on all three, within one core
  group and across. `ThreadPool` gets slower from 1 to 4 workers here and
  `StealPool` faster. At 1 worker `StealPool` is slower on MSVC (0.87x to
  0.88x) and 1.08x to 1.11x faster on GCC and Clang. `StealPool` differs
  in three ways at once: a lock per worker, newest task first, and no
  notify while no worker sleeps. Their shares were not measured. The
  tasks do nothing, so real work will gain less.
- **Stage 18: `StealPool` does not replace `ThreadPool`.** The rule, set
  before measuring, was at least 1.2x on the tree at 4 workers and at
  most 5% slower with `post` from outside, on every toolchain. The second
  part fails: 0.87x to 0.90x on Clang across groups at 4 workers (two
  stable invocations). At 1 worker, single invocations were also lower on
  GCC (0.93x and 0.95x within one group, against 1.05x in a third) and on
  MSVC (0.94x across groups). Elsewhere the two are level where stable
  (0.95x to 1.10x). Stealing
  also gives up starting tasks in submission order. `ThreadPool`
  stays as it is.
- **Stage 19: `WorkStealingPool` is as fast as the prototype**
  (*reproduced*): 0.97x to 1.02x of `StealPool` with tasks that post tasks
  and 0.97x to 1.09x with `post` from outside, over all stable rows. The
  criterion, set before measuring, was at most 5% slower.
- **Stage 19: against `ThreadPool` the Stage 18 results hold**
  (*reproduced*). With tasks that post tasks at 4 workers it is 6.6x to
  7.4x faster on all three toolchains. With `post` from outside it is
  0.88x to 1.04x where stable, lowest on GCC and Clang across groups at 4
  workers (0.88x to 0.96x). So neither pool replaces the other.
- **Stage 20: with `wait()`, recursive tasks that need results no longer
  deadlock**, even with one worker, where a blocking wait hangs at once.
- **Stage 20: the parallel sort is 2.8x to 4.0x faster than `std::sort`
  with 4 workers and 5.8x to 10.1x with 24**, on 16.8 million elements
  (*reproduced*). It is the first result here with real work. The best
  case is Clang, whose sort is already 1.16x faster than `std::sort` with
  one worker, so part of its gain comes from the merging and not from the
  threads. 65,536 elements make only four leaves, so more than 4 workers do
  not help. The last merge runs on one thread, which limits all of them.
- **Stage 20: too small leaves waste the gain.** With leaves of at most 64
  elements the sort drops to 1.95x to 2.42x on GCC and Clang, against 4.5x
  to 7.5x with 16,384. MSVC hardly minds (4.7x to 4.8x against 4.9x to
  5.2x). Up to 55 tasks were nested on one stack then, against 9 to 12 with
  16,384 (means over the repetitions of the highest value per run).
- **Stage 20: the cost of `wait()` for code that does not use it is at or
  below about 5%.** The rule, set before measuring, was at most 5% slower.
  The first version signalled with an atomic operation after every
  `submit` task and failed: 0.84x to 0.91x for `submit` in a task tree on
  Clang at 1 and 2 workers. The second failed for `post` from outside on
  MSVC (0.92x to 0.96x at 1 worker). In the current one `submit` cannot be
  told apart from the control, and `post` in a task tree is about 2%
  slower (0.94x to 1.01x). One row is on the limit: `post` from outside on
  MSVC at 1 worker within one group, median 0.95x over 12 more
  invocations, against 1.02x for the control.
- **Stage 21: with real work, `WorkStealingPool` keeps up at low worker
  counts and is slightly behind at high ones.** The parallel sort takes the
  same time as with oneTBB and Taskflow, within the spread, at 1 and 4
  workers. At 24 workers and 1M elements it takes about 1% to 2% longer
  than oneTBB on MSVC, 8% to 12% on GCC and 14% to 18% on Clang
  (*reproduced*).
- **Stage 21: `wait()` is expensive for tiny tasks** (*reproduced*). In the
  tree of empty tasks that wait, oneTBB is 2.1x to 2.2x faster than
  `WorkStealingPool` on MSVC at 1 to 4 workers, and on GCC and Clang 3.7x
  to 4.4x at 1 worker and 13x to 15x at 4. From 4 workers up (2 on GCC and
  Clang) `WorkStealingPool` gets slower with more workers: at 24, oneTBB is
  13x to 14x faster on MSVC and 185x to 198x on GCC and Clang. At 1 to 4
  workers Taskflow is 1.6x to 1.8x faster than oneTBB on MSVC and 1.2x on
  GCC, and slower on Clang. Why `wait()` is slow has not been measured yet.
- **Stage 21: in the tree without waiting, oneTBB is the fastest from 2
  workers up and `WorkStealingPool` second up to 12 workers**
  (*reproduced*). Pinned at 4 workers, `WorkStealingPool` reaches 0.86x to
  0.88x of oneTBB on MSVC and 0.65x to 0.66x on GCC and Clang, and is 2.3x
  to 2.9x faster than Taskflow. At 24 workers it falls to 0.52x to 0.55x of
  oneTBB on MSVC and 0.23x to 0.25x on GCC and Clang, about level with
  Taskflow there.
- **Stage 21: for tasks from outside, the winner depends on the toolchain.**
  On MSVC at 1 and 2 workers `ThreadPool` and `WorkStealingPool` are the
  fastest of the pools whose submitting thread only submits: `ThreadPool`
  reaches 2.1x to 2.4x of oneTBB at 1 worker and 1.6x to 1.7x at 2. At 4
  they are level. On GCC and Clang oneTBB leads everywhere, by 1.2x to 1.4x
  at 1 worker and 5x to 6x at 4. At 24 workers it leads by 4x to 5x on MSVC
  and 21x to 30x on GCC and Clang. If the submitting thread may help, oneTBB
  is the fastest from 2 workers up on every toolchain (*reproduced*).
- **Stage 21: `ThreadPool` is 2.5x to 3.3x faster than BS::thread_pool** for
  tasks from outside on MSVC at 1 to 4 workers, and 2.0x to 2.9x where
  stable on GCC and Clang. At 12 and 24 workers on GCC and Clang the two are
  equally slow.
- **Stage 21: Asio's `thread_pool` is slower than `ThreadPool` at few
  workers and faster at many on GCC and Clang.** For tasks from outside on
  MSVC, `ThreadPool` is 5.8x to 6.2x faster at 2 workers. At 12 and 24
  workers Asio is about 4x faster than `ThreadPool` on GCC and Clang, and
  0.7x to 0.8x as fast on MSVC. With MinGW, Asio uses Windows' own
  synchronization and `ThreadPool` winpthreads (through libstdc++); whether
  that is the reason has not been tested. In the tree, `WorkStealingPool` is
  7x to 9x faster than Asio's better variant (`defer`) at 4 workers and 23x
  to 56x at 24; at 1 worker on GCC and Clang Asio is about 1.3x faster.
- **Stage 13: on MSVC the throughput level at 2 and 4 workers is set by
  where the pool sits relative to a cache line** (*reproduced*: 7
  processes, two probe builds, the same fast offsets in each). With the
  mutex at byte 56 or 0 of a line, `StopCbPool` runs at 18.8M to 21.1M
  items/s at 2 workers against 14.7M to 16.5M at the other offsets
  (medians 1.25x), and 10.6M to 11.8M at 4 workers against 7.5M to 8.9M
  (1.35x). `RingPool`, whose mutex sits 8 bytes earlier, has its fast
  offsets 8 bytes later (medians 1.17x and 1.25x). The pool's stack position changes from process to
  process, which is why `micro_bench` showed different levels in
  different processes (Stages 11 and 12). The probe cannot tell the
  mutex from the condition variable that follows it. `ThreadPool`
  behaved the same until Stage 14. No such effect on GCC or Clang.
- **Stage 14: fixing `ThreadPool`'s layout removes the slow level on
  MSVC** (*reproduced*: 12 processes each). `post` at 2 workers ran at
  12.4M to 13.9M items/s in 9 of 12 processes before, and at 15.0M to
  16.7M in all 12 after; at 4 workers 6.7M to 7.4M in 9 of 12 before, 7.7M
  to 8.5M in all 12 after. Processes that were already fast gained
  nothing. `submit` on MSVC did not change clearly. The cost: at 1 worker
  on GCC and Clang most ratios are slightly below 1 (0.91x to 1.01x for
  `post`, 0.93x to 1.00x for `submit`). The comparison pools keep their
  own layout; since Stage 15 `micro_bench` builds them at an equally fast
  position, so that pools are compared like for like.
- **Stage 13: across groups, a smaller `Task` is faster on GCC and
  Clang** (*reproduced*: 16-byte ÷ 32-byte 1.16x to 1.26x at 4 workers
  with either queue, 1.12x to 1.24x at 1 worker with the deque, all 3
  invocations stable). Within one group the difference is small (0.97x
  to 1.10x). At 2 workers across groups the 16-byte `Task` is between
  the 32-byte and the heap-only one, all ⚠, so that cost is smaller but
  not shown to be gone.
- **Unpinned is faster than pinned to one group at 1 worker on GCC and
  Clang** (`StopCbPool` 11.6M to 12.0M items/s against 9.0M to 9.1M,
  invocations 2 and 3). The pinned layouts put each thread on its own
  physical core.
- **Without the heap allocation, building the `Task` before the lock
  costs nothing on MSVC at 1 worker** (*reproduced*: `OutsidePool` 0.98x
  to 1.02x of `StopCbPool`, while in the same runs the heap-only pair
  showed 0.75x to 0.76x, all 6 stable). This supports the heap guess in
  the next bullet at 1 worker. At 2 and 4 workers it is not settled
  (all ⚠). At 24 workers the heap-only pair gave 1.06x to 1.36x, where
  Stage 8 found 0.99x to 1.01x, so that row does not reproduce across
  sessions.
- **After Stage 10 `ThreadPool` is 1.08x to 1.12x faster than
  `StopCbPool` with `post` on MSVC at 1 worker** (5 of 6 stable). The two
  now differ in where the callable is wrapped: `ThreadPool` builds
  `post`'s wrapper before the lock and moves it into the `Task` under
  it, `StopCbPool` does both under the lock. Not tested further.
- **Why building the `Task` outside the lock is slower is not measured.**
  The two versions run the same instructions; only the heap allocation
  (and the `Task`'s construction) move from inside the critical section
  to before it. One guess is that the allocation then runs at the same
  time as the workers freeing finished `Task`s, and the two contend in
  the Windows heap; another is that a shorter critical section changes
  how often workers and the submitting thread hand the mutex back and
  forth. Neither is tested.
- **Spinning before sleeping helps at 24 workers on GCC, by an amount
  that varies between stages** (`SpinPool` against `StopCbPool`, stable
  pairs only): GCC 1.11x to 1.14x in Stage 2 and 1.66x to 1.69x in Stage 3
  (both invocations in each stage). Clang: 1.14x to 1.15x in Stage 3, no
  gain in the one clean Stage 2 invocation. MSVC: 1.07x to 1.12x in Stage
  2, 1.02x to 1.05x in Stage 3. The direction holds;
  the size is not reproducible. `SpinPool` still calls `notify` on 100% of
  submits at 24 workers, so the gain does not come from skipping wake-ups.
- **Spinning shortens the idle round trip on every toolchain, most on
  MSVC.** `SpinPool` has the lowest value in all 10 uncontaminated
  round-trip rows (MSVC and GCC: 2 worker counts, 2 invocations; Clang: 2
  worker counts, 1 invocation), but most of those rows are ⚠, so the size
  is uncertain. On MSVC it was about 0.5 to 0.6 µs against 0.8 to 0.9 µs
  at 1 worker, and 1.6 to 2.0 µs against 8.7 to 11.8 µs at 4 workers; on
  GCC and Clang it is about 10% to 45% lower than `StopCbPool`. A plausible but
  untested explanation for the difference: on GCC and Clang the benchmark
  thread's own wait on the future takes so long that the worker's spin
  window has expired before the next submit. Spinning burns CPU while the
  queue is empty; that cost is not measured.
- **On MSVC, `condition_variable_any` costs throughput** (*reproduced*).
  `StopCbPool` matches `CvPool` at 1 and 24 workers in every invocation,
  and both differ from `ThreadPool`. At 24 workers `ThreadPool` was slower
  in all eight MSVC invocations; on the rows where its cv was under 5% the
  gap was about 1.23x to 1.26x (Stage 1 invocation 2, Stage 2 invocation
  1, and both Stage 3 invocations; the possibly affected ‡
  invocation agrees). A plausible but
  unverified explanation is extra internal locking in MSVC's
  `condition_variable_any`.
- **At 1 worker on MSVC, `ThreadPool` also looks slower, but this is an
  observation, not a reproduced finding**: every `ThreadPool` row there is
  ⚠. It managed 2.0M to 4.3M tasks per second against 6.0M to 7.8M for the
  plain condition-variable pools, a gap of about 1.4x to 3.3x (Stage 3:
  3.2M to 3.3M ⚠ against 6.2M to 7.8M).
- **On GCC the condition-variable type makes no stable difference, but
  the 16 to 24 worker level is not stable either.** Most GCC invocations
  sit at about 87k to 105k tasks per second (about 9.5 to 11.5 µs per
  task) for every pool. But `ThreadPool` at 16 workers measured 164k with
  cv under 5% in one invocation (the next, ⚠, measured 104k). A
  hypothesis, untested: where the producer and workers land across the
  CPU's two L3 domains. Clang behaves the same way: in Stage 2
  (invocation 1) all five pools sat at about 160k, in Stage 3 most
  sat at about 90k, while single rows jumped to the higher level inside
  an invocation (`CvPool` at 158k to 162k in invocation 1, `ThreadPool` at
  156k at 16 workers in invocation 2, cv under 5%). MSVC showed one such
  jump too (`CvPool` 551k against 384k to 408k). Since the level can
  change from one row to the next within one process, it belongs to the
  run of a pool, not to the compiler or the pool's design.
- **A cold wake-up costs about 8 to 12 µs** in the non-spinning pools
  (Stage 2). The MSVC 1-worker round
  trip is only about 0.8 to 0.9 µs; a plausible but untested explanation is
  that the worker has not fully gone to sleep when the next task arrives.
- **A pool is cheaper than a thread per task**, but less so with many
  workers. A thread costs 48 to 59 µs (Stage 1). At 24 workers a pooled
  task costs about 10 to 11 µs on GCC (about 5x cheaper), 6 µs on Clang and
  2.3 to 2.6 µs on MSVC (about 18x to 21x cheaper). At one worker under
  sustained load a task costs about 0.7 µs on GCC and 0.16 µs on MSVC
  (plain condition-variable pools).
- **Rows at 2 to 4 workers vary a lot and should not be read.** For example
  MSVC `CvPool` at 4 workers was 3.12M tasks per second (cv 4%) in one
  invocation and 1.73M ⚠ in the next. Same hypothesis as above, untested.

#### Claims from earlier runs that did not hold

- "Not calling `notify` when no worker sleeps changes nothing, so the
  notify call per submit is not the floor" (`SkipNotifyPool` against
  `StopCbPool`, previously listed as reproduced): withdrawn. The two were
  within about 3% at 16 to 24 workers, but at 16 and 24 workers a worker
  is always registered as sleeping, so `SkipNotifyPool` called `notify` on
  100% of submits (Stage 3 `notify_share`, all toolchains). The
  experiment never removed the notify in the range it was judged on, so
  it says nothing about the notify's cost there.
- "In Stage 2 all five Clang pools sat at about 160k, against 89k to
  117k in Stage 1, so the level changes from one stage to the next":
  withdrawn. The Stage 1 Clang run overlapped with an MSVC benchmark run (see
  [Setup](#setup)).
- "`ThreadPool` is about 1.7x to 1.8x faster than `CvPool` on libstdc++ at 16
  to 24 workers" (counter benchmark, earliest run): not seen in Stage 1,
  seen again for `ThreadPool` on GCC in Stage 2 (164k versus 87k) but not
  in the next invocation, and on Clang in Stage 2 every pool, not just
  `ThreadPool`, reached the higher level. It is a level that runs land on,
  not a pool difference.
- "At 1 worker with futures GCC favours `ThreadPool` while Clang favours
  `CvPool`": the sign changes between invocations. Noise.
- "GCC and Clang differ at 24 workers (10.9 versus 6.0 µs per task), so the
  compiler or `-femulated-tls` matters": this was withdrawn earlier
  because in Stage 1 both were about 10 to 11 µs. That Stage 1 Clang run
  turned out to be contaminated, so the withdrawal no longer had a basis.
  The Stage 3 runs settled it: there most Clang rows sat at about 90k tasks per second
  (about 11 µs per task), like GCC, while single rows jumped to about 160k
  inside the same invocation. The difference follows the run, not the
  compiler.
- "At least 2x faster at 1 worker on MSVC" (earlier wording): the later
  invocations show 1.4x to 3.3x.
- "Building the `Task` before taking the lock would favour `ThreadPool`"
  (Caveats, unmeasured): Stage 8 measured the opposite on MSVC (0.41x to
  0.77x at 1 to 4 workers) and on Clang in `OutsidePool` (about 0.9x at
  1 and 2 workers). Withdrawn.
- "After the switch `ThreadPool` is 1.12x to 1.19x faster than
  `StopCbPool` with `post` at 1 worker on GCC and Clang, plausibly because
  it builds the `Task` before taking the lock" (Stage 7, one stable
  invocation): invocations 3 to 5 gave 0.84x to 0.98x, all stable.
  Withdrawn.
- "A ring buffer is faster than `std::deque` on Clang" (Stage 12: 1.07x
  to 1.14x within one group, 1.22x to 1.30x across groups at 1 worker):
  Stage 15, at a fixed layout, gave 0.94x to 1.03x within one group at 1
  worker, no stable row at 2, and 0.78x to 0.95x across groups at 1.
  Withdrawn, except at 4 workers within one group (1.12x, 1 stable).

### Caveats

- One machine and one operating system. Results on other hardware or
  operating systems may differ.
- One submitting thread, and it is the bottleneck from 4 workers up (see
  above). The suite cannot yet separate waiting for the mutex from the
  cost of the wake-up call inside `submit`.
- `BM_Throughput_Counter` reports `submit_share` from Stage 4 on (three
  clock reads per iteration were added), so its Stage 4 numbers are not
  from exactly the same code as its Stage 1 numbers.
- `submit_share` adds three clock reads per 10,000 tasks and `notify_share`
  two counter increments per submit inside the existing critical section
  (`SkipNotifyPool` and `SpinPool` only); both are assumed negligible, not
  measured.
- `ThreadPool::submit` is not identical to the comparison pools' `submit`:
  it wraps the callable in one more lambda (for argument binding) and
  checks a `stopping_` flag under the mutex. The flag costs nothing
  measurable (Stage 8); the lambda was not measured on its own. The same
  holds for `post`.
- Until Stage 9 `ThreadPool` built the `Task` (one heap allocation)
  before taking the mutex; the comparison pools build it inside their
  critical section. Stage 8 measured it: on MSVC it made `ThreadPool`
  0.41x to 0.77x of `StopCbPool` at 1 to 4 workers, so every comparison
  of `ThreadPool` with a comparison pool at those worker counts on MSVC
  in Stages 1 to 8 includes this cost. Since Stage 9 `ThreadPool` builds
  it under the lock too. The comparison pools' `post` does the same as their `submit`, so
  within each pool `post` and `submit` differ only in the future.
- 24 workers plus the submitting thread means 25 application threads
  competing for 24 logical CPUs. The actual degree of oversubscription
  depends on how many workers are runnable versus sleeping.
- Empty tasks only. Task granularity (how long a task must run before extra
  workers help) is not measured yet.
- `SpinPool` spins up to 1000 pause instructions; that count was chosen
  without tuning, and the CPU cost of spinning while idle is not measured.
- Both MinGW-based toolchains use libstdc++ 14 with the posix thread model
  (in MinGW-w64 this goes through the pthread API, winpthreads), while MSVC
  uses its own STL. Differences between those two groups therefore mix the
  standard library and the synchronization layer; this has not been
  separated further.
- The published Clang runs were built with `-femulated-tls` on every
  target, Google Benchmark included (the build directory was configured
  with `-DCMAKE_CXX_FLAGS=-femulated-tls`). A fresh configure with the
  current CMakeLists applies the flag only to `thread_pool` and the targets
  that link it, so it does not reproduce that build exactly. The flag may
  add per-thread overhead (Clang's thread-per-task cost was higher than
  GCC's in the earlier run, 65.5 versus 48.6 µs, and was not repeated), so
  Clang's absolute numbers are less comparable than the others.
- The comparison pools in `benchmarks/baseline_pool.hpp` are benchmark
  baselines, not production code (for example they do not reject `submit`
  after shutdown). Their correctness is checked by `baseline_pool_test`,
  including loops of immediate construct/destroy cycles and of single
  submit-and-wait round trips that hang on a lost wakeup or a skipped
  needed notify.

- The library comparison (Stage 21) covers one way of using each library, on
  Windows. The calls are the ones their documentation gives for the job, but
  a library's authors might tune it further. With MinGW, oneTBB and Asio need
  small build adjustments ([docs/build.md](docs/build.md)). The rows without
  pinning are often unstable at 4 workers.
- Two of the four places where `WorkStealingPool` checks for waiting
  workers could be removed without a test noticing (under the shared lock,
  and before a waiting worker steals). They are kept as a precaution. The
  test for passing on a wake-up catches its absence only in some runs.
- `StealPool`'s wake-up needs a lock that the tests alone do not protect:
  without it, `baseline_pool_test` still passed 3 of 3 runs, and hung in 3
  of 3 once a delay widened the window. Removing the notify or the check
  of the other queues before sleeping hangs the unmodified test.

### Next experiments

- Why `WorkStealingPool::wait()` is slow for tiny tasks and gets slower with
  more workers (Stage 21), and a cheaper version of it.
- Whether winpthreads is what slows `ThreadPool` at 12 and more workers on
  GCC and Clang: Asio, which does not use it, is about 4x faster there
  (Stage 21).
- Which of `StealPool`'s three differences brings the gain, and whether a
  lock-free Chase-Lev queue adds to it.
- Whether `ThreadPool` should use a 16-byte `Task` (faster across
  groups on GCC and Clang, Stage 13). The cost: a `packaged_task` (16
  bytes in libstdc++, 24 in MSVC's library) no longer fits in an 8-byte
  buffer, so every `submit` would allocate one more time. Measure
  `submit` as well as `post`.
- An SMT layout for `BENCH_PIN`: the submitting thread and one worker on
  the two logical processors of one core, to test whether that explains
  the faster unpinned 1-worker runs on GCC and Clang (Stage 11).
- Building the `Task` outside the lock: Stage 10 points at the heap
  allocation on MSVC at 1 worker. Still open: 2 to 4 workers, and why
  `submit` on GCC and Clang preferred the outside order (Stage 9).
- `submit_batch`, returning one future per task: each future still needs
  its own allocation, so the gain should be smaller than `post_batch`'s.
- Priorities or a second queue, so that a single task does not have to
  wait behind a large batch (Stage 17).
- Compare `SkipNotifyPool` with `StopCbPool` at 1 and 2 workers, the only
  worker counts where it actually skips notifies.
- Task-granularity benchmark (on hold).

## Roadmap

- [x] Fixed pool with mutex + condition variable
- [x] `std::future` results, move-only `Task`, exception propagation
- [x] `std::jthread` / `std::stop_token` shutdown, explicit `shutdown()`
- [x] Tests passing on MSVC, MinGW-w64 GCC and Clang (Windows)
- [x] Micro-benchmark harness with baseline pools
- [x] `jthread` + `stop_callback` + plain `condition_variable` baseline
- [x] Wake-up experiments: spin before sleeping (helps on GCC, size
      varies); notify only when a worker sleeps (inconclusive: at high
      worker counts it never skipped a notify)
- [x] Producer-versus-worker diagnostic (`submit_share`, `notify_share`):
      the submitting thread is the bottleneck from 4 workers up
- [x] CI with sanitizers: GitHub Actions, Linux TSan, ASan and UBSan
      with GCC and Clang, plus Linux and Windows (MSVC, MinGW) builds;
      all 11 jobs pass
- [x] Batched `post_batch`: one lock per batch; at 4 workers and 1,000
      tasks per call 2.3x to 2.6x on MSVC and 15x to 17x on GCC and Clang
      within one group (Stage 16)
- [ ] Batched `submit`, with futures
- [x] Thread pinning and placement experiment: workers on the other L3
      group halve throughput at 1 to 4 workers; pinning to one group
      makes most runs stable (Stage 11)
- [ ] Task-granularity benchmark
- [x] Future-less `post()`: about 1.8x to 2.7x faster than `submit` at 1
      worker, no difference at 16 to 24 workers on GCC and Clang
- [x] Locate `ThreadPool`'s extra cost: `condition_variable_any`, mostly
      its per-call stop-token `wait` (Stage 5)
- [x] Measure the two fixes on baseline pools: the guarded wait removes
      the stop-token cost; the plain condition variable is worth a
      further 1.2x to 1.5x at low worker counts (Stage 6)
- [x] Switch `ThreadPool` to `stop_callback` plus a plain
      `condition_variable`: 1.5x to 2.4x with `post` at 1 worker on every
      toolchain, 1.3x to 1.7x on MSVC at 24 workers (Stage 7, reproduced
      in five invocations)
- [x] Locate the remaining MSVC gap: building the `Task` before taking
      the lock, 0.41x to 0.77x of `StopCbPool` at 1 to 4 workers (Stage 8)
- [x] Build the `Task` inside the lock in `ThreadPool`: matches
      `StopCbPool` on every toolchain; MSVC `post` 1.4x to 2.6x faster at
      1 to 4 workers, `submit` about 10% slower on GCC and Clang at 1 and
      2 workers (Stage 9)
- [x] Small-buffer storage in `Task`: 24-byte inline buffer; `post`
      about 1.5x on MSVC at 1 worker and 1.13x to 1.45x at 24; 2 to 4
      workers not yet measured cleanly (Stage 10)
- [x] Fix `ThreadPool`'s member layout: the slow level on MSVC at 2 and 4
      workers is gone (Stages 13 and 14)
- [x] Ring-buffer queue for `ThreadPool`: measured, not adopted (Stages
      12 and 15)
- [x] Per-worker queues with work stealing, one lock each, as a
      comparison pool: 6.6x to 7.6x on a fork-join tree of empty tasks at
      4 workers; `ThreadPool` unchanged (Stage 18)
- [x] `WorkStealingPool`, work stealing as a second pool class: as fast as
      the prototype (Stage 19)
- [x] `WorkStealingPool::wait()`: tasks can wait for their subtasks
      without deadlock; parallel sort 5.8x to 10.1x faster than `std::sort`
      with 24 workers (Stage 20)
- [ ] Lock-free (Chase-Lev) queues for it
- [x] `post` latency beside large batches: `post_batch` does not split
      them (Stage 17)
- [ ] Latency percentiles (p50 / p99 / p999) for `submit` round trips
- [x] Comparison with oneTBB, Taskflow, BS::thread_pool and Asio
      (Stage 21)
- [ ] Faster `WorkStealingPool::wait()` for tiny tasks
- [ ] C++20 coroutine integration