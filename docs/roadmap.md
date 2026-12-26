# Roadmap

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
- [x] Latency percentiles (p50, p99, p99.9) for `submit` round trips and
      under load (Stage 23)
- [x] Comparison with oneTBB, Taskflow, BS::thread_pool and Asio
      (Stage 21)
- [x] `TaskGroup`: waiting for tiny subtasks without futures, 4x to 14x
      faster than `wait()` on GCC and Clang at 1 to 4 workers (Stage 22)
- [ ] C++20 coroutine integration

## Next experiments

- Why `TaskGroup` falls behind oneTBB at 12 and more workers (Stage 22).
- A larger inline buffer for `WorkStealingPool`'s tasks. A `TaskGroup` task
  that captures more than two pointers is allocated on the heap. A first
  test with 40 bytes made groups faster, but `post` from outside slower on
  GCC.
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
