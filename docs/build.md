# Build

Three toolchains are used deliberately, so that any warning-level or
behavioral difference (thread-id formatting, `pthread` detection path,
etc.) surfaces early rather than at benchmark time. Each toolchain gets
its own build directory — CMake caches the generator + compiler choice
in `CMakeCache.txt`, and reusing one directory across toolchains errors
out rather than switching.

Run all commands from the project root (where `CMakeLists.txt` lives).

## Verified environment

The toolchains and all benchmark results are from one machine:
Windows 11, AMD Ryzen 9 9900X. Linux builds and sanitizer runs happen only
on GitHub Actions (see [ci.md](ci.md)). macOS has not been
tried.

| Toolchain | Tests | Benchmarks |
|---|---|---|
| MSVC 19.51 (Visual Studio 2026 Build Tools) | pass | run |
| MinGW-w64 GCC 14.2.0 | pass | run |
| Clang 19.1.7 (installed alongside GCC in the same MinGW directory, using libstdc++) | pass | run |

Clang needs `-femulated-tls` to link anything that uses `std::future`;
CMake adds it automatically (see
[below](#known-cross-toolchain-differences-not-bugs)).
The CMake option for sanitizer builds (`-DTHREAD_POOL_SANITIZE=...`) exists
but cannot be used on this machine: with these MinGW-w64 toolchains, GCC
fails to link `thread`, `address` and `undefined`, and Clang rejects
`thread` and fails to link `address` (only `undefined` links). With MSVC
the option is ignored. Sanitizers therefore run on Linux in CI.

## Requirements

- CMake >= 3.20
- A C++20 compiler with `<stop_token>` / `std::jthread` support: MSVC
  (VS Build Tools), or mingw64 g++ / clang++ with `bin/` on `PATH`
- Ninja on `PATH` for the GCC/Clang builds (`-G Ninja`)
- `git` on `PATH` and network access, only if you build the benchmarks
  (CMake downloads Google Benchmark)
- Python 3.12+ with matplotlib, only if you draw the benchmark charts
  (see "Charts" below)

## MSVC (Visual Studio Build Tools)

```powershell
cmake -S . -B build
cmake --build build --config Release -j
.\build\Release\rooster.exe
```

- No `-G` needed — CMake defaults to the installed Visual Studio
  generator on Windows.
- Multi-config generator: binaries land under `build\Debug\` or
  `build\Release\` depending on `--config` (defaults to `Debug` if
  omitted).

## GCC (mingw64 g++)

```powershell
cmake -S . -B build-gcc -G Ninja -DCMAKE_CXX_COMPILER=g++
cmake --build build-gcc -j
.\build-gcc\rooster.exe
```

## Clang (mingw64 clang++)

```powershell
cmake -S . -B build-clang -G Ninja -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang -j
.\build-clang\rooster.exe
```

This Clang uses MinGW's GCC-built libstdc++. Anything that uses
`std::future` then fails to link unless Clang is given `-femulated-tls`
(see [Known cross-toolchain differences](#known-cross-toolchain-differences-not-bugs)).
CMake adds the flag automatically; pass
`-DTHREAD_POOL_CLANG_EMULATED_TLS=OFF` to disable it, for example when
using Clang with libc++.

## Tests

Tests are built by default (`-DTHREAD_POOL_BUILD_TESTS=OFF` to skip).

| ctest name | What it checks | Built when |
|---|---|---|
| `task_test` | `detail::Task`, the small-buffer task type: which callables are stored inline and which on the heap, every object constructed is destroyed once through moves and move assignments (both storage kinds), move-only callables, a `packaged_task` result, empty Tasks, and a callable whose copy throws (no leak). ctest timeout 60 s | always (unless tests are off) |
| `thread_pool_test` | `ThreadPool`: results, exceptions, move-only arguments, `post` (all tasks run, arguments and move-only callables, FIFO order with one worker, rejected after shutdown), concurrent submitters, drain on shutdown, submit after shutdown, 64-byte alignment on the stack and the heap, plus the same stress loops as `baseline_pool_test` (repeated construct/destroy, 5000 round trips, bursts with pauses; ctest enforces a 120 s timeout) | always (unless tests are off) |
| `post_batch_test` | `ThreadPool::post_batch`: every task runs (batches of 0 to 1000), copies from an lvalue range or a view and moves from an rvalue container, each batch stays together with several producers, one call wakes enough sleeping workers, the range may use the pool, and nothing is queued after shutdown, when a copy throws, or when any single allocation fails (the test replaces `operator new`; this last check is skipped with Clang's ThreadSanitizer, whose runtime defines `operator new` itself). ctest timeout 120 s | always (unless tests are off) |
| `post_terminate_test`, `post_batch_terminate_test` | `ThreadPool::post` and `post_batch` (the same program, run with the argument `batch`): an exception escaping a posted task calls `std::terminate`. Runs in its own process; the test's terminate handler exits with 0, so reaching the end of `main` (after 10 s) is the failure | always (unless tests are off) |
| `stealing_thread_pool_test`, `stealing_post_batch_test`, `stealing_post_terminate_test`, `stealing_post_batch_terminate_test` | The same programs built for `WorkStealingPool` (CMake defines `TEST_POOL`): everything both pools promise | always (unless tests are off) |
| `work_stealing_pool_test` | What `WorkStealingPool` does differently: trees of tasks that submit tasks, a task that needs another worker to steal from it, batches posted by a task, shutdown while tasks still create tasks (outside calls throw, all workers stay until the end), no starvation of tasks from outside, two pools using each other, and `wait()`: recursive tasks that would deadlock with a blocking wait (1 to 8 workers), how fast a waiting worker is woken by its result or by new work, shutdown during a wait, exceptions and futures from elsewhere, and `TaskGroup`: recursion, waiting from threads outside the pool, exceptions, callables destroyed before `wait()` returns, tasks that add to their group, shutdown during a wait. Most lost wake-ups hang; `wait()` looks again every 10 ms by itself, so those tests measure the delay (median of 41 rounds below 4 ms). ctest timeout 300 s | always (unless tests are off) |
| `baseline_pool_test` | Every benchmark comparison pool (`CvPool`, `StopCbPool`, `SkipNotifyPool`, `SpinPool`, the `AnyCvPool` variants of Stages 5 and 6 and the `StepPool` variants of Stage 8, `StealPool`): results, drain on destruction, repeated immediate construct/destroy, 5000 submit-and-wait round trips, and bursts with pauses (a lost wakeup or a skipped needed notify hangs; ctest enforces a 120 s timeout). For `StealPool` also trees of tasks that post tasks, and a task that can only finish once another worker has stolen from it | only with `-DTHREAD_POOL_BUILD_BENCHMARKS=ON` |

```powershell
# Ninja builds (GCC / Clang)
ctest --test-dir build-gcc --output-on-failure
ctest --test-dir build-clang --output-on-failure
# or run the binary directly
.\build-gcc\thread_pool_test.exe

# MSVC (multi-config: name the configuration)
ctest --test-dir build -C Release --output-on-failure
```

`baseline_pool_test` takes about a second per toolchain; it is slower
under a sanitizer.

### Sanitizers (not yet run by the author)

`-DTHREAD_POOL_SANITIZE=thread|address|undefined` adds the matching
`-fsanitize=` flag for GCC and Clang; with MSVC the option is ignored.
All development so far has been on Windows, where these builds cannot be
used with the MinGW-w64 toolchains (checked on the author's machine with
an empty program):

| Toolchain | `thread` | `address` | `undefined` |
|---|---|---|---|
| MinGW-w64 GCC 14.2.0 | fails to link | fails to link | fails to link |
| Clang 19.1.7 (MinGW target) | option rejected | fails to link | links, with a linker warning |

So the intended route for ThreadSanitizer is WSL, a Linux machine or a
Linux CI runner; use a separate build directory per sanitizer. The
project's GitHub Actions workflow does this on every push (see
[ci.md](ci.md)); the commands below are for a Linux machine of your own.

```bash
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DTHREAD_POOL_SANITIZE=thread
cmake --build build-tsan
ctest --test-dir build-tsan --output-on-failure
```

`tsan.supp` suppresses a report involving libstdc++'s `exception_ptr`
handling that came up in an early Linux GCC 13 test run during
development. It has not been reproduced on the author's machine, so
re-check whether it is still needed before relying on it. `ctest` loads
the file automatically; if you run the test binary directly under TSan,
set `TSAN_OPTIONS=suppressions=tsan.supp` yourself.

## Benchmarks

Benchmarks are off by default. Enabling them downloads Google Benchmark
(v1.9.1) at configure time. **Always build them in Release** — Debug
numbers are meaningless.

### Build

```powershell
# GCC
cmake -S . -B build-gcc-rel -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release -DTHREAD_POOL_BUILD_BENCHMARKS=ON
cmake --build build-gcc-rel -j

# Clang
cmake -S . -B build-clang-rel -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release -DTHREAD_POOL_BUILD_BENCHMARKS=ON
cmake --build build-clang-rel -j

# MSVC (config is chosen at build time, not configure time)
cmake -S . -B build -DTHREAD_POOL_BUILD_BENCHMARKS=ON
cmake --build build --config Release -j
```

### Check, then run

Run the tests first: a broken comparison pool would silently invalidate
the comparison, and `baseline_pool_test` is built together with the
benchmarks.

```powershell
# Ninja builds (GCC / Clang)
ctest --test-dir build-gcc-rel --output-on-failure
.\build-gcc-rel\benchmarks\micro_bench.exe --benchmark_repetitions=5 --benchmark_report_aggregates_only=true

ctest --test-dir build-clang-rel --output-on-failure
.\build-clang-rel\benchmarks\micro_bench.exe --benchmark_repetitions=5 --benchmark_report_aggregates_only=true

# MSVC
ctest --test-dir build -C Release --output-on-failure
.\build\benchmarks\Release\micro_bench.exe --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

The futures and round-trip benchmarks have the most stable rows and run
faster than the full suite (a few minutes with all five pools):

```powershell
.\build-gcc-rel\benchmarks\micro_bench.exe --benchmark_repetitions=5 --benchmark_report_aggregates_only=true --benchmark_filter="Futures|RoundTrip"
```

**Check that the binary is current.** If rows for a pool are missing, the
executable is stale (for example after pulling new code without
rebuilding). List what a binary contains with:

```powershell
.\build\benchmarks\Release\micro_bench.exe --benchmark_list_tests | findstr SpinPool
```

Useful flags:

| Flag | Purpose |
|---|---|
| `--benchmark_repetitions=N` | Repeat each benchmark N times; with `--benchmark_report_aggregates_only=true` prints mean / median / stddev / cv only |
| `--benchmark_filter=REGEX` | Run a subset, e.g. `--benchmark_filter=RoundTrip` |
| `--benchmark_min_time=0.5s` | Run each benchmark longer for steadier numbers |
| `--benchmark_enable_random_interleaving=true` | Interleave repetitions of different benchmarks, which can reduce drift between pools measured minutes apart. Rows then print in shuffled order, and with aggregates-only nothing prints until the whole run finishes, so let it complete |
| `--benchmark_out=results.json --benchmark_out_format=json` | Save machine-readable results |

### Placement

Since Stage 15 every benchmark builds its pool at a fixed position within
a cache line (`benchmarks/placement.hpp`), because on MSVC throughput
depends on it (Stage 13). Results of earlier stages on MSVC were measured
without this.

### Pinning

`BM_Throughput_Counter` and `BM_Throughput_Post` can pin the submitting
thread and the pool's workers to fixed cores (Windows only; elsewhere the
variable is ignored). Set `BENCH_PIN` before running:

| `BENCH_PIN` | Layout |
|---|---|
| unset | No pinning: Windows places the threads |
| `same` | Submitting thread and every worker on separate cores of the first L3 group (one logical processor per core) |
| `cross` | Submitting thread on the first L3 group, workers on the second |

```powershell
$env:BENCH_PIN = "same"
```

```powershell
.\build\benchmarks\Release\micro_bench.exe "--benchmark_filter=Throughput_Post<StopCbPool>/(1|2|4)/" --benchmark_repetitions=5 --benchmark_report_aggregates_only=true
```

```powershell
Remove-Item Env:BENCH_PIN
```

`benchmarks/layout_probe` (built with the benchmarks, Stage 13) runs the
`post` loop for `StopCbPool`, `RingPool` and `ThreadPool` with the pool
placed at each 8-byte offset within a cache line, pinned as `same` on
Windows. `ThreadPool` is aligned to 64 bytes since Stage 14, so only
offset 0 applies to it and the other rows show `-`. The probe takes
no arguments and prints one line per worker count, counter placement and
offset:

```powershell
.\build\benchmarks\Release\layout_probe.exe
```

`benchmarks/sort_bench` (Stage 20) compares `std::sort` with a parallel
merge sort that uses `WorkStealingPool::wait()`. It takes the same options
as `micro_bench` and runs for about half a minute:

```powershell
.\build\benchmarks\Release\sort_bench.exe --benchmark_repetitions=5 --benchmark_min_time=0.1s --benchmark_report_aggregates_only=true
```

`benchmarks/library_bench` (Stage 21) compares both pools with oneTBB
2023.3.0, Taskflow 4.1.0, BS::thread_pool 5.1.0 and Asio 1.40.0. It is
built only on request. Configuring then downloads the four libraries from
GitHub with Git; they take about 300 MB in each build directory:

```powershell
cmake -S . -B build -DTHREAD_POOL_BUILD_BENCHMARKS=ON -DTHREAD_POOL_BUILD_LIBRARY_BENCHMARK=ON
```

```powershell
cmake --build build --config Release --target library_bench -j
```

```powershell
.\build\benchmarks\Release\library_bench.exe --benchmark_repetitions=5 --benchmark_min_time=0.05s --benchmark_report_aggregates_only=true
```

It takes the same options as `micro_bench` and honours `BENCH_PIN` (up to
5 workers with `same`, 6 with `cross`). `OursGroup` is `WorkStealingPool`
with a `TaskGroup` instead of futures (Stage 22). To check that oneTBB uses its own
allocator, set the environment variable `TBB_VERSION` to 1: the output
must contain lines starting with `TBBmalloc:`. To share one download
between build directories, pass
`-DFETCHCONTENT_SOURCE_DIR_ONETBB=<folder>`, and the same with `TASKFLOW`,
`BS_THREAD_POOL` and `ASIO`.

`benchmarks/batch_latency` (Stage 17) times single `post` calls while
another thread submits a burst of 100,000 tasks, with `post` or with
`post_batch` in calls of 100 to 100,000. It takes no arguments, runs for
about 6 to 13 seconds and also honours `BENCH_PIN`. All times are in
microseconds; the columns are explained at the top of
`benchmarks/batch_latency.cpp`:

```powershell
.\build\benchmarks\Release\batch_latency.exe
```

`benchmarks/latency_bench` (Stage 23) prints percentiles of `submit` round
trips and of the delay before a task starts under load. It takes no
arguments, runs for about a minute and also honours `BENCH_PIN`:

```powershell
.\build\benchmarks\Release\latency_bench.exe
```

A pinned row shows `pin=same` or `pin=cross` in its label. A layout needs
enough cores in the group (the 9900X has six per group, so `same` allows
up to five workers); otherwise the benchmark is skipped with an error.
The cores come from Windows' processor topology at run time
(`benchmarks/pinning.hpp`).

### What is measured

All benchmarks submit **empty tasks**, so they measure the pool's own
overhead (queueing, wake-up, type erasure, future plumbing), not useful
work.

| Benchmark | Measures |
|---|---|
| `BM_Throughput_Counter` | Tasks/sec, completion tracked with an atomic counter; uses `submit` and discards each future. Also reports `submit_share` (and `notify_share`), as below |
| `BM_Throughput_Post` | The same as `BM_Throughput_Counter`, but with `post` (no future at all). The two share one function, so the gap between them is the cost of the future |
| `BM_Throughput_PostBatch` | `BM_Throughput_Post` for `ThreadPool` with the same 10,000 tasks posted through `post_batch`; the arguments are workers and tasks per call (Stage 16) |
| `BM_ForkJoin_Submit` | `BM_ForkJoin` with `submit`, the futures discarded, for `WorkStealingPool` (Stage 20) |
| `BM_ForkJoin` | Tasks/sec for a binary tree of 16,383 empty tasks in which every inner task posts its two children; for `ThreadPool`, `StopCbPool`, `StealPool` (Stage 18) and `WorkStealingPool` (Stage 19) |
| `BM_Throughput_Post_AfterBurst` | `BM_Throughput_Post` after the queue has once held 1,000,000 tasks, for `StopCbPool` and `RingPool` (Stage 15) |
| `BM_Throughput_Futures` | Tasks/sec, every future collected and waited on. Also reports `submit_share` (fraction of the time spent in the submit loop; near 1 means the submitting thread is the bottleneck) and, for `SkipNotifyPool` / `SpinPool`, `notify_share` (fraction of submits that called `notify_one()`) |
| `BM_RoundTrip_Idle` | Submit one task to an idle (sleeping) pool and wait: wake-up latency |
| `BM_Notify_NoWaiter<Cv>`, `<CvAny>` | One `notify_one()` with nobody waiting, on `condition_variable` / `condition_variable_any`; one thread |
| `BM_Wait_Ready<Cv>`, `<CvAny>` | One `wait(lock, pred)` whose predicate is already true (never sleeps); one thread |
| `BM_Wait_Ready_Token` | The same through `condition_variable_any::wait(lock, stop_token, pred)`, as `ThreadPool` called it before Stage 7 |
| `BM_ThreadPerTask` | Cost of creating and joining one OS thread; the reason pools exist |

The throughput and round-trip benchmarks run against pools that
share the same single-mutex queue, `Task` type and `packaged_task`
futures, and differ only in thread and wake-up machinery:

| Pool | Threads | Wake-up |
|---|---|---|
| `thread_pool::ThreadPool` | `std::jthread` | `condition_variable` + `stop_callback`, as `StopCbPool` (until Stage 7: `condition_variable_any` with a stop token, now `AnyTokenPool`; until Stage 9 the `Task` was built before the lock, now `ReplicaPool`) |
| `bench::CvPool` | `std::thread` | `condition_variable` + `bool` flag |
| `bench::StopCbPool` | `std::jthread` | `condition_variable` + `stop_callback` |
| `bench::SkipNotifyPool` | as `StopCbPool` | as `StopCbPool`, but `submit` notifies only if a worker is registered as sleeping |
| `bench::SpinPool` | as `StopCbPool` | as `SkipNotifyPool`, plus a worker polls an atomic copy of the queue size for up to 1000 pause instructions before sleeping |
| `bench::AnyCbPool` | as `StopCbPool` | as `StopCbPool`, but with `condition_variable_any` (only `BM_Throughput_Post`) |
| `bench::AnyTokenPool` | as `StopCbPool` | `condition_variable_any::wait(lock, stop_token, pred)` and no `stop_callback` of its own, as `ThreadPool` before Stage 7 (`BM_Throughput_Post` and `BM_Throughput_Counter`) |
| `bench::AnyTokenGuardPool` | as `StopCbPool` | as `AnyTokenPool`, but the stop-token `wait` is called only when the queue is empty (only `BM_Throughput_Post`) |
| `bench::Small16Pool`, `Ring16Pool` | as `StopCbPool` | `StopCbPool` and `RingPool` with `bench::Task16`, a 16-byte `Task` (`detail::BasicTask<8>`, one-pointer buffer) (Stage 13) |
| `thread_pool::WorkStealingPool` | `std::jthread` | the library's version of `StealPool`: adds `shutdown()`, rejection, `post_batch` and a regular look at the shared queue (Stage 19) |
| `bench::StealPool` | as `StopCbPool` | one queue and lock per worker plus a shared queue, with work stealing (`benchmarks/steal_pool.hpp`) (Stage 18) |
| `bench::RingPool`, `HeapRingPool` | as `StopCbPool` | `StopCbPool` and `HeapTaskPool` with `bench::RingQueue` (`benchmarks/ring_queue.hpp`), a growable ring buffer, in place of `std::queue` (Stage 12) |
| `bench::HeapTaskPool`, `HeapOutsidePool` | as `StopCbPool` | `StopCbPool` and `OutsidePool` with `bench::HeapTask`, the heap-only `Task` of Stages 1 to 9 (`benchmarks/heap_task.hpp`); `HeapTaskPool` also `BM_Throughput_Counter` |
| `bench::OutsidePool`, `CheckPool`, `CallPool`, `ReplicaPool` | as `StopCbPool` | as `StopCbPool`; the submit path adds `ThreadPool`'s remaining differences one at a time: `Task` built before the lock, `stopping_` check, non-inlined push (`BENCH_NOINLINE`), and all three (`BM_Throughput_Post`; `ReplicaPool` also `BM_Throughput_Counter`, as the same-run reference for `ThreadPool` before Stage 9) |

How to read a comparison:

- (Stages 1 to 6, old `ThreadPool`) `StopCbPool` close to `CvPool`, both
  different from `ThreadPool`: the cost is `condition_variable_any`.
- `StopCbPool` close to `ThreadPool`, both different from `CvPool`: the
  cost is the `jthread` / stop-token machinery.
- `SkipNotifyPool` against `StopCbPool`: the effect of skipping the notify
  call when no worker sleeps.
- `SpinPool` against `SkipNotifyPool`: the effect of spinning before
  sleeping (it burns CPU while the queue is empty; that cost is not
  measured).
- All close: that factor does not matter for the workload.

`StopCbPool`'s stop callback takes the pool mutex for an instant before
calling `notify_all()`. That prevents a lost wakeup: a worker that has
evaluated its wait predicate but not yet blocked still holds the mutex, so
the callback cannot notify until the worker is actually waiting.
`SkipNotifyPool` and `SpinPool` keep the sleeper count under the same
mutex as the queue and read it in the same critical section as the push;
reading it outside the lock would be a data race.

All benchmarks use real (wall-clock) time: the work happens on worker
threads, so the benchmark thread's CPU time would be meaningless.

### Getting trustworthy numbers

- Release build, quiet machine, plugged in, high-performance power plan,
  other applications closed.
- Read the `cv` row (coefficient of variation) in the aggregates. **At 5%
  or more, treat that row as unreliable** and rerun or increase
  `--benchmark_repetitions` / `--benchmark_min_time`.
- `cv` only measures spread inside one run of the program. Results can
  also shift between separate invocations and between days (for example
  1.75M versus 2.76M tasks/sec for the same row, each with cv around 2%,
  or GCC's `ThreadPool` at 16 workers measuring 164k in one invocation and
  104k in the next). **Run each benchmark at least twice in separate
  invocations**, compare pools only within the same invocation, and only
  trust differences that appear in both.
- **Run one benchmark process at a time.** Two benchmark runs in different
  terminals compete for the same cores and contaminate each other; this
  happened twice in the published stages (see
  [benchmark-setup.md](benchmark-setup.md#setup)). Wait for one run to finish before starting the next.
- With one submitting thread, use at most `hardware_concurrency() - 1`
  workers for a fair row; the largest worker count in the default sweep
  oversubscribes the CPU.
- Check your thread model with `g++ -v` ("Thread model: posix" or
  "win32"). mingw-w64's posix model uses winpthreads, whose mutexes and
  condition variables can behave very differently from MSVC's native
  ones, so compare toolchains before drawing conclusions.
- Compare the pools with each other within one toolchain's run. Absolute
  numbers across machines or toolchains mostly reflect the platform's
  synchronization primitives.

### Charts

`tools/plot_bench.py` draws `BM_Throughput_Futures` results as SVGs: tasks
per second, `submit_share` and `notify_share` against worker count, one
panel per toolchain. Every invocation is a separate line and rows with
cv ≥ 5% are drawn hollow, so the charts show the run-to-run spread rather
than hiding it. It reads either the console text logs kept in
`docs/results/` or JSON from `--benchmark_out`.

Set up a virtual environment once, from the repo root (`.venv/` is ignored
by git):

```powershell
python -m venv .venv
.\.venv\Scripts\python -m pip install matplotlib
```

Name result files `<stage>_<anything>_<toolchain>_inv<N>.txt` (or `.json`), where
the toolchain is `gcc`, `clang` or `msvc`; the script takes the panel and the
line style from the name. To save JSON alongside the console output:

```powershell
.\build-gcc-rel\benchmarks\micro_bench.exe --benchmark_repetitions=5 --benchmark_report_aggregates_only=true --benchmark_filter=Futures --benchmark_out=docs\results\stage4_futures_gcc_inv1.json --benchmark_out_format=json
```

Then draw the charts (the script expands the pattern itself, since
PowerShell does not):

```powershell
.\.venv\Scripts\python tools\plot_bench.py --out docs\figures "docs\results\stage3_*.txt"
```

This writes `throughput.svg`, `submit_share.svg` and `notify_share.svg`
(the Stage 3 charts in [benchmark-results.md](benchmark-results.md)). For another benchmark, pass
`--bench`, for example `--bench BM_Throughput_Post --prefix post`. For a
ratio of two benchmarks' throughput (one chart, hollow where either row
has cv ≥ 5%), pass `--ratio NUM DEN`; the Stage 4 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --ratio BM_Throughput_Post BM_Throughput_Counter --prefix post --out docs\figures "docs\results\stage4_*.txt"
```

`--batch` plots `post_batch` ÷ `post` by tasks per call from the pinned
runs; the Stage 16 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --batch --prefix post_batch --out docs\figures "docs\results\stage16_batch_*.txt"
```

`--steal` plots `BM_ForkJoin` for `ThreadPool` and `StealPool` from the
pinned runs; the Stage 18 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --steal --prefix fork_join --out docs\figures "docs\results\stage18_steal_*.txt"
```

`--sort` plots the parallel sort's speed-up; the Stage 20 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --sort --prefix sort --out docs\figures "docs\results\stage20_sort_*.txt"
```

`--libraries` plots `library_bench`; the Stage 21 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --libraries --prefix libraries --out docs\figures "docs\results\stage21_libraries_same_*.txt"
```

`--latency` plots `latency_bench`; the Stage 23 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --latency --prefix latency --out docs\figures "docs\results\stage23_latency_none_*.txt"
```

`--libraries` draws the benchmarks and libraries it finds; the Stage 22 chart came from:

```powershell
.\.venv\Scripts\python tools\plot_bench.py --libraries --prefix task_group --out docs\figures "docs\results\stage22_wait_same_*.txt"
```

`--prefix` puts a name in front of each file,
for example to keep a later stage's charts beside these. The Stage 1 and
Stage 2 logs predate the counters and hold several runs per file, so they
are not charted. Add `--format png` for PNGs instead of SVGs.

## Known cross-toolchain differences (not bugs)

- **`Threads` detection path**: GCC's mingw64 runtime exposes
  `pthread_create` without an extra link flag; Clang on the same
  mingw64 sysroot needs `-lpthread`, which CMake finds and links
  automatically. Both report `Found Threads: TRUE` — different path,
  same correct outcome.
- **`std::thread::id` printed values**: MSVC's STL prints the raw
  Win32 thread ID (large, OS-assigned numbers); mingw64's libstdc++
  prints its own internal handle-derived value (small, sequential
  numbers). The standard only guarantees that `thread::id` is
  comparable, hashable and orderable, and says nothing about its printed
  form, so don't compare raw ID values across compilers. Use them only
  to distinguish threads within a single run.
- **Clang + MinGW libstdc++ and `<future>`**: linking fails with
  `undefined reference to std::__once_call` / `std::__once_callable`
  (plus `IMAGE_REL_AMD64_SECREL` relocation errors). `std::future` uses
  `std::call_once`, whose helper variables are thread-local. Clang
  defaults to native Windows TLS, which is what the MinGW GCC-built
  libstdc++ does not appear to provide for these symbols; compiling with
  `-femulated-tls` fixes it. The first version of the pool had no futures,
  which is why Clang built it without the flag. CMake now applies the flag
  to the `thread_pool` target for Clang with a GNU-style frontend on
  Windows.

- **oneTBB with MinGW-w64** (`library_bench` only): `benchmarks/CMakeLists.txt`
  adapts its build without changing its sources. It uses GNU mode, because
  oneTBB undefines `__STRICT_ANSI__` for Clang; it defines
  `LOAD_LIBRARY_SAFE_CURRENT_DIRS` if `windows.h` lacks it; and it names the
  allocator `tbbmalloc.dll`, the name oneTBB looks for. With MinGW's default
  name, `libtbbmalloc.dll`, oneTBB silently uses `malloc`.
- **Asio with Clang on MinGW-w64** (`library_bench` only): Asio looks for
  the macro `_MT`, which GCC always defines and Clang does not. It then
  assumes there are no threads, and creating a `thread_pool` throws
  `std::system_error`. The build defines `ASIO_HAS_THREADS=1`.

### Toolchain facts recorded for the published results

Commands used to check them (PowerShell), with the results on the
author's machine:

```powershell
g++ -v 2>&1 | Select-String "Thread model"
"#include <version>" | clang++ -std=c++20 -x c++ -dM -E - | Select-String "^#define (_GLIBCXX_RELEASE|__GLIBCXX__|_LIBCPP_VERSION) "
```

- MinGW-w64 GCC 14.2.0: `Thread model: posix`
- Clang 19.1.7: libstdc++ (`_GLIBCXX_RELEASE 14`, `__GLIBCXX__ 20240801`);
  `_LIBCPP_VERSION` is not defined, so it is not using libc++