# Benchmark setup and method

The pools compared, the machine, and how each stage was measured. Results:
[benchmark-results.md](benchmark-results.md). Conclusions:
[findings.md](findings.md).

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
[docs/build.md](build.md#benchmarks).

## Setup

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
    [docs/build.md](build.md#pinning)): unpinned; `same`, the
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
    - `layout_probe` (see [docs/build.md](build.md)): the same loop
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
    [docs/build.md](build.md)). One thread submits a burst of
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
  - **Stage 22, `TaskGroup` and a faster `wait()`**: the libraries and
    settings of Stage 21, 3 invocations, for the tree that waits
    (`stage22_wait_same_*`, `stage22_wait_none_*`) and the sort
    (`stage22_sort_*`); "Stage 20" columns are the previous library
    (`stage22_wait_before_*`, `stage22_sort_before_*`). `wait()` old against
    new, alone in the process, 5 invocations in alternating order with a
    control (`stage22_future_*`). The cost for `submit` and `post`, measured
    as in Stage 20 (`stage22_cost_*`). The parts of a future: one run of
    0.25 s per cell of a small separate program, no cv
    (`stage22_parts_*`).
  - **Stage 23, latency percentiles**: `latency_bench`, which explains its
    method at the top of the file. Per row and invocation 20,000 round trips
    without and 10,000 with a pause, 18,000 delays under load at 1 worker and
    36,000 at 4 and 12, in blocks that run in random order. All pools get the
    same arrival times; every invocation draws new ones, so under load
    compare a pool with "ideal" and not one invocation with another.
    3 invocations per toolchain and layout, not pinned and pinned
    (`stage23_latency_*`). The cv rule does not apply to percentiles; a
    finding must show in all 3 invocations. The clock ticks every 0.1 µs.
    Checks of the method: for one worker, the mean delays (53 to 56 and 181
    to 214 µs in a trial run) match queueing theory (50 and 200 µs plus the
    pool's own cost), and stalls of 5 ms built in on purpose show at full
    length, while measuring from the actual `submit` showed about half.
- Raw output of every stage is in [docs/results/](results/), one set
  of files per stage (`stage1_*` to `stage23_*`); the tables in
  [benchmark-results.md](benchmark-results.md) were copied from those files.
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

  These values are kept in the tables, but no [finding](findings.md) relies on
  a † value, and every conclusion that uses a ‡ value also holds without
  it. From now on only one benchmark process runs at a time.
- Method: 5 repetitions per invocation, mean values; a single thread
  submits all tasks (10,000 per iteration). A warning sign (⚠) marks values
  whose coefficient of variation (cv) is 5% or more; treat those as
  unreliable.
- **Reproducibility rule:** cv measures spread inside one process only. A
  result is stated as a [finding](findings.md) only if it held in more than one
  separate invocation with cv under 5% on the rows compared. Single
  invocations are observations.
- Not controlled: no thread pinning, and the benchmark does not fix CPU
  boost or power settings.
- Compare pools *within* an invocation. Absolute levels moved between runs
  (see the findings), and absolute numbers across toolchains mostly reflect the
  platform's mutex and condition variable implementations.
