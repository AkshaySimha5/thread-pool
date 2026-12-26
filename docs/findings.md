# Findings

What the [benchmark results](benchmark-results.md) show, which earlier claims
did not hold, and what limits the numbers.

## What the numbers show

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
  GCC, and slower on Clang. Stage 22 measured why.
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
- **Stage 22: with MinGW, `std::future` itself makes `wait()` slow for tiny
  tasks.** Creating, running and reading one `packaged_task` with no pool
  involved reaches 4M to 5M per second on one thread and 1.2M on 24 threads
  together; on MSVC it grows from 14M to 224M. Of the parts measured,
  `std::call_once`, which libstdc++ uses to store the result, shows the same
  decline (11M to 1.6M); `malloc` and `std::mutex` do not. One run each. The
  second cost is waiting workers falling asleep and being woken.
- **Stage 22: `TaskGroup` is 4x to 14x faster than the old `wait()` on GCC
  and Clang at 1 to 4 workers** and 5.5x on MSVC at 24 (*reproduced*, except
  that at 4 workers GCC and Clang have one stable invocation each).
  Against oneTBB it is 1.02x to 1.14x at 1 and 2 workers on GCC and Clang
  (*reproduced*). At 4 workers one stable pair each gives 1.29x on MSVC and
  0.94x on GCC. On MSVC at 1 worker it is slower than oneTBB (0.80x, one
  pair).
- **Stage 22: with many workers oneTBB stays far ahead**: 2.4x faster than
  `TaskGroup` on MSVC at 24 workers (*reproduced*), about 3x on Clang (one
  stable pair) and about 6x on GCC (`TaskGroup` unstable).
- **Stage 22: in the parallel sort `TaskGroup` and `wait()` take the same
  time**, within the spread: with 16,384-element leaves the future's cost
  does not matter.
- **Stage 22: `wait()` with futures gains at many workers and loses about 5%
  on MSVC at 4** (*reproduced*). At 24 workers it is 2.2x to 2.3x faster on
  MSVC and about 1.2x on Clang; at 12, 1.3x to 1.4x on MSVC and 1.06x to
  1.16x on GCC and Clang. On MSVC at 4 workers it is 0.93x to 0.97x, against
  0.97x to 1.01x for the control. Elsewhere no clear difference shows.
- **Stage 22: `submit` and `post` keep their speed.** The rule was at most
  5% slower. The median over all 18 rows is 1.00x for each of the four
  benchmarks, and the rows spread as widely in the control. Many rows are
  unstable, so a small change in a single row could go unnoticed.
- **Stage 23: a typical round trip to sleeping workers takes 6 to 12 µs,
  the slowest 1 in 100 take 13 to 24 µs and the slowest 1 in 1,000 21 to
  38 µs** (*reproduced*, not pinned). `ThreadPool` and `WorkStealingPool`
  do not differ clearly, and the number of workers hardly matters. Most of
  this is the wake-up: on MSVC with 1 worker and no pause, where the worker
  seldom falls asleep, the typical round trip takes 0.8 µs.
- **Stage 23: under load, most of the delay is not the pool's.** With tasks
  of 100 µs at 50% and 80% load, both pools add about 4 to 11 µs to the mean
  delay of an ideal pool (*reproduced*; one invocation of `ThreadPool` on GCC
  at 12 workers added 16 µs). The slowest 1 in 100 wait 76 to 364 µs at 50%
  load with 1 and 4 workers, but in an ideal pool nearly as long, because
  tasks sometimes arrive close together. The pool shows most at 12 workers
  and 50% load on GCC and Clang: p99 is 29 to 33 µs against 10 to 12 µs.
- **Stage 23: an average would hide what spinning does** (*reproduced*). On
  GCC and Clang with 4 and 12 workers and no pause between round trips,
  `SpinPool`'s typical round trip is about 3x to 4x faster than
  `ThreadPool`'s (2.6 to 3.4 µs against 9.8 to 11.2 µs), but its slowest 1 in
  100 is about twice as slow (34 to 45 µs against 17 to 22 µs). On MSVC it is
  faster in both. After a pause longer than it spins, the advantage is gone
  on GCC and Clang.
- **Stage 23: pinning causes rare long stalls.** 93 of 432 pinned rows
  contain a task that took over 1 ms longer than ideal, against 0 of 324
  rows that were not pinned. A pinned thread cannot move when something else
  takes its core, which would explain it; the cause was not traced. Pinning
  steadies averages (Stage 11) but is wrong for measuring the slowest cases.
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

### Claims from earlier runs that did not hold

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
  [Setup](benchmark-setup.md#setup)).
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

## Caveats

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

- The latency rows (Stage 23) have one submitting thread that never sleeps,
  and tasks of one length. A p99.9 rests on 10 to 36 samples per invocation.
- The library comparison (Stage 21) covers one way of using each library, on
  Windows. The calls are the ones their documentation gives for the job, but
  a library's authors might tune it further. With MinGW, oneTBB and Asio need
  small build adjustments ([docs/build.md](build.md)). The rows without
  pinning are often unstable at 4 workers.
- One of the four places where `WorkStealingPool` checks for waiting
  threads could be removed without a test noticing (before a waiting worker
  steals). It is kept as a precaution. The test for passing on a wake-up
  catches its absence only in some runs.
- `StealPool`'s wake-up needs a lock that the tests alone do not protect:
  without it, `baseline_pool_test` still passed 3 of 3 runs, and hung in 3
  of 3 once a delay widened the window. Removing the notify or the check
  of the other queues before sleeping hangs the unmodified test.
