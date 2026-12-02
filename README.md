# thread-pool

A C++20 thread pool built from scratch, as a way to learn the language
features, concurrency model and memory model that real pools are built on,
and then to benchmark it honestly against established libraries.

> Status: work in progress. The core pool, tests and a first benchmark
> suite are done; work stealing and comparisons with other libraries are
> planned (see [Roadmap](#roadmap)). Everything has so far been built and
> run on one Windows 11 desktop only.

## Features

- Fixed-size pool of `std::jthread` workers
- `submit(f, args...)` returns a `std::future<R>`; arguments are
  decay-copied, so tasks never hold dangling references
- Exceptions thrown by a task are captured and rethrown from
  `future::get()`; a throwing task never kills a worker
- Move-only, type-erased `Task` wrapper (needed because `packaged_task`
  is move-only, and `std::function` is not until C++23)
- Cooperative shutdown with `std::stop_token` and
  `std::condition_variable_any`
- Explicit, idempotent `shutdown()` with **drain** semantics: all accepted
  tasks run before workers exit; `submit()` after shutdown throws

## Usage

```cpp
#include <iostream>
#include <stdexcept>
#include "thread_pool/thread_pool.hpp"

int main() {
    thread_pool::ThreadPool pool(4);

    auto sum = pool.submit([](int a, int b) { return a + b; }, 20, 22);
    std::cout << sum.get() << '\n';  // 42

    auto bad = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    try {
        bad.get();
    } catch (const std::exception& e) {
        std::cout << "caught: " << e.what() << '\n';
    }
}   // destructor drains queued tasks, then joins the workers
```

## Project layout

```
include/thread_pool/
    thread_pool.hpp        public API
    detail/task.hpp        move-only type-erased task
src/thread_pool.cpp
examples/main.cpp          small demo (target: rooster)
tests/                     dependency-free test runner (ctest)
benchmarks/                Google Benchmark suite + baseline pool
docs/build.md              build, test, sanitizer and benchmark commands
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

Everything below was built and run on one machine: Windows 11, AMD Ryzen 9
9900X. Linux and macOS have not been tried.

| Toolchain | Tests | Benchmarks |
|---|---|---|
| MSVC 19.51 (Visual Studio 2026 Build Tools) | pass | run |
| MinGW-w64 GCC 14.2.0 | pass | run |
| Clang 19.1.7 (installed alongside GCC in the same MinGW directory, using libstdc++) | pass | run |

Clang needs `-femulated-tls` to link anything that uses `std::future`;
CMake adds it automatically (see
[docs/build.md](docs/build.md#known-cross-toolchain-differences-not-bugs)).
The CMake options for sanitizer builds (`-DTHREAD_POOL_SANITIZE=...`) exist
but have not been run yet.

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
- **`condition_variable_any`** is used because it is the only condition
  variable with a `stop_token`-aware `wait()`, which removes the
  lost-wakeup race of a hand-rolled stop flag.
- **Cost per task** is at least two heap allocations (the `packaged_task`
  shared state and the `Task` model) plus one virtual call, by
  construction; this has not been profiled.

## Benchmarks

The suite measures the pool's own overhead using **empty tasks**, so it is
a worst case for scheduling cost, not a model of real workloads. Each
benchmark also runs against `CvPool`, an otherwise identical baseline built
on `std::thread` + `std::condition_variable`, so effects of the
`jthread`/`stop_token` design can be separated out. How to run: see
[docs/build.md](docs/build.md#benchmarks).

### Setup

- CPU: AMD Ryzen 9 9900X (12 cores / 24 threads, Zen 5); base clock 4.4 GHz,
  boost up to 5.6 GHz; 12 MiB L2 (1 MiB x12), 64 MiB L3 (reported by the
  benchmark as 2 x 32 MiB)
- OS: Windows 11
- Toolchains, all Release builds: MSVC 19.51 (MSVC STL); MinGW-w64 GCC
  14.2.0 (posix thread model, libstdc++ 14); Clang 19.1.7 (libstdc++ 14,
  built with `-femulated-tls`)
- Method: 5 repetitions, mean values; a single thread submits all tasks.
  A warning sign marks values whose coefficient of variation is 5% or
  more; treat those as unreliable.
- Not controlled: no thread pinning, and the benchmark does not fix CPU
  boost or power settings.
- Compare `ThreadPool` (TP) with `CvPool` (CV) *within* a toolchain.
  Absolute numbers across toolchains mostly reflect the platform's mutex
  and condition variable implementations.

### Results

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

**Idle round trip (submit one task to a sleeping pool and wait) and baseline**

| Benchmark | MSVC TP | MSVC CV | GCC TP | GCC CV | Clang TP | Clang CV |
|---|---|---|---|---|---|---|
| 1 worker | 0.98 µs | 0.90 µs ⚠ | 10.9 µs | 10.7 µs | 9.0 µs | 8.4 µs ⚠ |
| 4 workers | 11.1 µs ⚠ | 11.3 µs | 11.2 µs | 10.5 µs | 8.0 µs ⚠ | 9.2 µs ⚠ |
| One OS thread created and joined per task | 50.5 µs ⚠ | | 48.6 µs | | 65.5 µs | |

### What the numbers show

- **Throughput peaks with one worker and falls as workers are added, on all
  three toolchains.** In the futures benchmark (whose 1- and 24-worker rows
  are all stable), `ThreadPool` throughput drops from 1 to 24 workers by
  14.0x on MSVC (0.22 to 3.1 µs per task), 18.5x on GCC (0.59 to 10.9 µs)
  and 10.4x on Clang (0.58 to 6.1 µs).
- - **At 24 workers the cost per task is nearly the same for both pool
  variants within a toolchain** (futures: about 2.6 to 3.1 µs on MSVC, 10.9
  on GCC, 6.0 on Clang). The floor therefore does not depend on
  `condition_variable_any`, which points at something shared by both pools
  such as the single queue lock and worker wake-ups. This is a hypothesis;
  it has not been tested yet. GCC and Clang use the same libstdc++ and
  thread model yet differ (10.9 versus 6.0 µs), so compiler code generation
  or the `-femulated-tls` flag also appears to matter.
- **A cold wake-up costs about 8 to 11 µs** wherever a worker really sleeps.
  The MSVC 1-worker round trip is only about 1 µs; a plausible but untested
  explanation is that the worker has not fully gone to sleep when the next
  task arrives.
- **A pool is much cheaper than a thread per task:** a thread costs 48.6 to
  65.5 µs, against 7 to 11 µs for a cold round trip (4.6x to 7.2x) and well
  under 1 µs per task at one worker under sustained load.
- **`condition_variable_any` versus `condition_variable` depends on the
  standard library, and at times on the compiler.** Looking only at rows
  where both pools are stable:
  - libstdc++ (GCC and Clang): `ThreadPool` is about 1.7x to 1.8x faster on
    the counter benchmark at 16 to 24 workers; with futures at 16 to 24
    workers the two are equal.
  - MSVC: `CvPool` is 1.2x to 1.4x faster.
  - At 1 worker with futures, GCC favours `ThreadPool` (1.17x) while Clang
    favours `CvPool` (1.69x), even though both use the same libstdc++ and
    thread model. So the compiler, or the `-femulated-tls` flag, matters
    here as well as the library.
- **Rows at 2 to 4 workers vary a lot between repetitions** and should not
  be read. Possible cause, untested: thread placement across SMT siblings
  and the two L3 domains.

### Caveats

- One machine and one operating system. Results on other hardware or
  operating systems may differ.
- One submitting thread, so the producer itself may be the bottleneck;
  these results cannot separate producer cost from lock contention.
- 24 workers plus the submitting thread means 25 application threads
  competing for 24 logical CPUs. The actual degree of oversubscription
  depends on how many workers are runnable versus sleeping.
- Empty tasks only. Task granularity (how long a task must run before extra
  workers help) is not measured yet.
- Both MinGW-based toolchains use libstdc++ 14 with the posix thread model
  (in MinGW-w64 this goes through the pthread API, winpthreads), while MSVC
  uses its own STL. Differences between those two groups therefore mix the
  standard library and the synchronization layer; this has not been
  separated further.
- The Clang run was built with `-femulated-tls` on every target. It may add
  per-thread overhead (Clang's thread-per-task cost is higher than GCC's),
  so Clang's absolute numbers are less comparable than the others.

### Next experiments

- A third baseline using `jthread` + `stop_callback` + plain
  `condition_variable`, to test whether `condition_variable_any` is the
  cost.
- Task-granularity benchmark; notify only when a worker sleeps; spin before
  sleeping; batched submit.
- Thread pinning, to reduce the 2 to 4 worker noise.

## Roadmap

- [x] Fixed pool with mutex + condition variable
- [x] `std::future` results, move-only `Task`, exception propagation
- [x] `std::jthread` / `std::stop_token` shutdown, explicit `shutdown()`
- [x] Tests passing on MSVC, MinGW-w64 GCC and Clang (Windows)
- [x] Micro-benchmark harness with baseline pool
- [ ] Sanitizer runs (e.g. ThreadSanitizer via WSL); the build option exists
      but has not been run
- [ ] `jthread` + `stop_callback` + plain `condition_variable` baseline
- [ ] Task-granularity benchmark
- [ ] Wake-up cost experiments: notify only when a worker sleeps, spin
      before sleeping, batched submit
- [ ] Future-less `post()` and small-buffer storage in `Task`
- [ ] Per-worker deques with work stealing (Chase-Lev), benchmarked on
      recursive fork-join workloads
- [ ] Latency percentiles (p50 / p99 / p999)
- [ ] Comparison against oneTBB, Taskflow, BS::thread_pool and Boost.Asio
- [ ] C++20 coroutine integration