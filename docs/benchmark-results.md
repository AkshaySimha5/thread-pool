# Benchmark results

Every table, stage by stage. How they were measured, and what the pool names
and the signs ⚠, † and ‡ mean: [benchmark-setup.md](benchmark-setup.md).
Conclusions: [findings.md](findings.md).

- [Stage 1, three pools](#stage-1-three-pools)
- [Stage 2, wake-up experiments (five pools)](#stage-2-wake-up-experiments-five-pools)
- [Stage 3, where the time goes](#stage-3-where-the-time-goes)
- [Stage 4, the cost of the future](#stage-4-the-cost-of-the-future)
- [Stage 5, the cost of `condition_variable_any`](#stage-5-the-cost-of-condition_variable_any)
- [Stage 6, a guarded stop-token wait](#stage-6-a-guarded-stop-token-wait)
- [Stage 7, `ThreadPool` after the switch](#stage-7-threadpool-after-the-switch)
- [Stage 8, what still separates `ThreadPool` from `StopCbPool`](#stage-8-what-still-separates-threadpool-from-stopcbpool)
- [Stage 9, `ThreadPool` with the `Task` built under the lock](#stage-9-threadpool-with-the-task-built-under-the-lock)
- [Stage 10, the small-buffer `Task`](#stage-10-the-small-buffer-task)
- [Stage 11, thread placement](#stage-11-thread-placement)
- [Stage 12, the queue](#stage-12-the-queue)
- [Stage 13, `Task` size](#stage-13-task-size)
- [Stage 13, the MSVC levels](#stage-13-the-msvc-levels)
- [Stage 14, `ThreadPool`'s layout](#stage-14-threadpools-layout)
- [Stage 15, the queue at a fixed layout](#stage-15-the-queue-at-a-fixed-layout)
- [Stage 16, `post_batch`](#stage-16-post_batch)
- [Stage 17, waiting beside a batch](#stage-17-waiting-beside-a-batch)
- [Stage 18, work stealing](#stage-18-work-stealing)
- [Stage 19, `WorkStealingPool`](#stage-19-workstealingpool)
- [Stage 20, `WorkStealingPool::wait`](#stage-20-workstealingpoolwait)
- [Stage 21, established libraries](#stage-21-established-libraries)
- [Stage 22, `TaskGroup` and a faster `wait()`](#stage-22-taskgroup-and-a-faster-wait)
- [Stage 23, latency percentiles](#stage-23-latency-percentiles)
- [Reproducibility of the key comparisons](#reproducibility-of-the-key-comparisons)

## Stage 1, three pools

The counter benchmark and the thread-per-task baseline were run once and
have not been repeated. The MSVC values come from the run that partly
overlapped with a Clang run (‡, see [Setup](benchmark-setup.md#setup)).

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
see [Setup](benchmark-setup.md#setup)).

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

## Stage 2, wake-up experiments (five pools)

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
[Setup](benchmark-setup.md#setup)).

| Toolchain, workers | TP | CV | SCB | Skip | Spin |
|---|---|---|---|---|---|
| MSVC, 1 | 0.82 / 0.92 ⚠ | 0.82 / 0.87 | 0.83 / 0.85 | 1.04 ⚠ / 0.88 | 0.60 ⚠ / 0.49 ⚠ |
| MSVC, 4 | 8.66 ⚠ / 10.83 ⚠ | 10.11 ⚠ / 10.23 ⚠ | 9.32 ⚠ / 9.51 ⚠ | 11.79 ⚠ / 9.18 ⚠ | 1.61 ⚠ / 1.99 ⚠ |
| GCC, 1 | 11.45 / 11.27 | 11.28 / 10.33 ⚠ | 11.72 / 10.74 | 12.07 ⚠ / 9.70 ⚠ | 9.76 / 9.52 ⚠ |
| GCC, 4 | 11.29 ⚠ / 11.14 | 11.79 / 10.49 | 11.77 / 10.75 | 11.92 ⚠ / 10.73 ⚠ | 9.02 ⚠ / 8.09 ⚠ |
| Clang, 1 | 9.02 / 11.10 ⚠ † | 9.33 / 10.84 ⚠ † | 8.80 ⚠ / 10.40 ⚠ † | 8.26 ⚠ / 9.84 ⚠ † | 7.70 / 9.19 ⚠ † |
| Clang, 4 | 8.01 ⚠ / 10.32 ⚠ † | 9.09 ⚠ / 9.16 ⚠ † | 10.48 ⚠ / 11.01 ⚠ † | 6.73 ⚠ / 10.67 ⚠ † | 5.57 / 7.66 ⚠ † |

## Stage 3, where the time goes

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

![Futures throughput vs workers](figures/throughput.svg)

Throughput (log scale). On GCC and Clang most pools converge on about 90k
tasks/s from 16 workers; Spin on GCC and single rows such as Clang CV in
invocation 1 sit well above that level.

![submit_share vs workers](figures/submit_share.svg)

`submit_share`. From 4 workers up, every pool spends more than 90% of the
time in the submit loop, on every toolchain.

![notify_share vs workers](figures/notify_share.svg)

`notify_share` of Skip and Spin. Near 0% at 1 to 2 workers, 100% from 16;
on this linear scale the 1 to 2 worker values (0.2% to 2%) are only
readable in the table above.

## Stage 4, the cost of the future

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

![post ÷ submit throughput vs workers](figures/post_ratio.svg)

`post` ÷ `submit` throughput; 1x (the grey line) means no difference.
The large MSVC values at 2 to 4 workers come from ⚠ `submit` rows.

![submit_share with post vs workers](figures/post_submit_share.svg)

`submit_share` with `post`: `ThreadPool` (blue) stays at 100% at every
worker count; the other pools drop below it at 1 to 2 workers (1 to 4 on
MSVC).

## Stage 5, the cost of `condition_variable_any`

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

## Stage 6, a guarded stop-token wait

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

## Stage 7, `ThreadPool` after the switch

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

## Stage 8, what still separates `ThreadPool` from `StopCbPool`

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

## Stage 9, `ThreadPool` with the `Task` built under the lock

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

## Stage 10, the small-buffer `Task`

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

## Stage 11, thread placement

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

## Stage 12, the queue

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

## Stage 13, `Task` size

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

## Stage 13, the MSVC levels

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

## Stage 14, `ThreadPool`'s layout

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

## Stage 15, the queue at a fixed layout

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

## Stage 16, `post_batch`

**`post_batch` ÷ `post`**, both on `ThreadPool`, by the number of tasks
per call (range over the invocations where both rows have cv < 5%, count
of 5 in brackets). The `post` column is the range of all five means, ⚠
rows included:

![post_batch ÷ post throughput vs tasks per call](figures/post_batch_ratio.svg)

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

## Stage 17, waiting beside a batch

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

## Stage 18, work stealing

**Tasks that post tasks** (`BM_ForkJoin`): range of all five means, then
the ratios over the invocations where both rows have cv < 5% (count of 5
in brackets):

![Fork-join throughput, ThreadPool vs StealPool](figures/fork_join_throughput.svg)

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

## Stage 19, `WorkStealingPool`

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

## Stage 20, `WorkStealingPool::wait`

**Parallel sort: speed-up over `std::sort`** by number of workers (range
over the invocations where both rows have cv < 5%, count of 3 in
brackets):

![Parallel sort speed-up over std::sort](figures/sort_speedup.svg)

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

## Stage 21, established libraries

Millions of tasks per second, higher is better, unless stated otherwise:
range over the invocations with cv < 5%, count of 3 in brackets. The first
three benchmarks use empty tasks, so they show only the cost of scheduling.

![Throughput of both pools and four libraries](figures/libraries_throughput.svg)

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

## Stage 22, `TaskGroup` and a faster `wait()`

**What a future costs.** Every thread repeats one operation on objects of
its own, so nothing is shared on purpose. Millions of operations per second,
all threads together, one run:

| Toolchain | Threads | `malloc` + `free` | `std::call_once` | `std::mutex` | `std::packaged_task` |
|---|---|---|---|---|---|
| MSVC | 1 | 55.2 | 96.8 | 92.0 | 14.3 |
| MSVC | 2 | 55.7 | 192.1 | 180.6 | 28.0 |
| MSVC | 4 | 60.2 | 380.8 | 361.6 | 55.7 |
| MSVC | 12 | 96.7 | 868.7 | 844.3 | 123.1 |
| MSVC | 24 | 97.8 | 1533.0 | 1437.7 | 224.4 |
| GCC | 1 | 54.1 | 10.6 | 26.5 | 4.2 |
| GCC | 2 | 78.1 | 8.6 | 52.4 | 4.9 |
| GCC | 4 | 69.6 | 5.3 | 104.4 | 3.8 |
| GCC | 12 | 79.9 | 2.0 | 222.7 | 1.5 |
| GCC | 24 | 108.1 | 1.6 | 336.6 | 1.2 |
| Clang | 1 | 54.5 | 10.7 | 26.5 | 4.0 |
| Clang | 2 | 77.1 | 6.9 | 52.5 | 4.9 |
| Clang | 4 | 75.3 | 4.6 | 79.4 | 4.1 |
| Clang | 12 | 81.0 | 1.9 | 225.2 | 1.6 |
| Clang | 24 | 108.5 | 1.6 | 352.9 | 1.2 |

**Tree, tasks wait**, as in Stage 21. Millions of tasks per second, higher
is better: range over the invocations with cv < 5%, count of 3 in brackets.

![Throughput of the tree whose tasks wait](figures/task_group_throughput.svg)

Pinned to one L3 group:

| Toolchain | Workers | `wait()`, Stage 20 | `wait()` | `TaskGroup` | Taskflow | oneTBB |
|---|---|---|---|---|---|---|
| MSVC | 1 | 4.2 (2) | 4.3 (1) | 7.3 (1) | 16.6–16.7 (2) | 9.1–9.2 (3) |
| MSVC | 2 | 8.3 (3) | 8.2–8.3 (2) | 21.5 (1) | 32.2–32.5 (2) | 18.2 (2) |
| MSVC | 4 | 15.9 (3) | 14.9–15.0 (3) | 45.9 (1) | 58.7–59.0 (2) | 35.1–35.6 (3) |
| GCC | 1 | 2.4–2.5 (2) | 2.3–2.4 (2) | 11.2–11.4 (3) | 12.2–12.4 (2) | 9.9–10.0 (3) |
| GCC | 2 | 3.1 (2) | 3.0–3.1 (3) | 21.4–21.7 (3) | 23.9–24.3 (2) | 19.8–19.9 (2) |
| GCC | 4 | 2.5–2.6 (3) | 2.7–2.8 (3) | 36.4 (1) | 39.1–43.3 (2) | 38.6–39.0 (2) |
| Clang | 1 | 2.2–2.3 (3) | 2.2 (1) | 9.7–9.9 (2) | 8.0–8.3 (3) | 9.0–9.1 (3) |
| Clang | 2 | 3.0 (1) | 3.1 (2) | 18.2–18.4 (3) | – (14.4 to 15.6 ⚠) | 17.6–18.1 (3) |
| Clang | 4 | 2.5–2.6 (3) | 2.7 (1) | 32.4 (1) | 27.2 (1) | 35.5 (1) |

Not pinned:

| Toolchain | Workers | `wait()`, Stage 20 | `wait()` | `TaskGroup` | Taskflow | oneTBB |
|---|---|---|---|---|---|---|
| MSVC | 4 | 15.8 (3) | 10.9 (1) | – (33.2 to 41.3 ⚠) | – (42.1 to 53.9 ⚠) | – (32.1 to 34.2 ⚠) |
| MSVC | 12 | 15.5–15.6 (2) | 20.4–20.7 (3) | 63.3–64.8 (3) | – (51.8 to 58.3 ⚠) | – (79.3 to 83.1 ⚠) |
| MSVC | 24 | 9.2–9.4 (3) | 20.4–21.3 (3) | 51.9 (2) | 63.9–65.3 (2) | 123.3–125.1 (3) |
| GCC | 4 | 2.6–2.7 (3) | – (1.9 to 2.6 ⚠) | 24.5 (1) | – (32.0 to 35.6 ⚠) | 39.0 (1) |
| GCC | 12 | 1.0 (3) | 1.1 (3) | – (31.8 to 36.7 ⚠) | 57.8 (1) | – (82.1 to 85.5 ⚠) |
| GCC | 24 | 0.7 (3) | 0.8 (1) | – (16.8 to 19.9 ⚠) | – (54.7 to 63.5 ⚠) | 116.9–118.5 (2) |
| Clang | 4 | 2.6–2.7 (3) | – (1.9 to 2.5 ⚠) | – (24.2 to 29.2 ⚠) | – (22.8 to 27.8 ⚠) | – (29.6 to 34.6 ⚠) |
| Clang | 12 | 1.0 (3) | 1.1 (3) | 33.7 (1) | – (45.8 to 49.6 ⚠) | 79.0 (1) |
| Clang | 24 | 0.7 (2) | 0.8 (3) | 35.5 (1) | 60.4–61.3 (2) | 111.5–115.6 (2) |

**Parallel sort** in milliseconds, lower is better. 1,048,576 elements:

| Toolchain | Workers | `wait()`, Stage 20 | `wait()` | `TaskGroup` | Taskflow | oneTBB |
|---|---|---|---|---|---|---|
| MSVC | 1 |  | 50.60–53.50 (2) | 50.70–53.40 (2) | 50.40–53.30 (3) | 50.60–52.70 (3) |
| MSVC | 4 | 16.30 (1) | 16.50 (1) | 16.30–19.20 (3) | 16.30–18.90 (2) | 16.60 (1) |
| MSVC | 12 | 10.00 (2) | 9.89–10.00 (2) | 10.10–10.60 (2) | 9.80 (1) | 9.78–10.70 (3) |
| MSVC | 24 | 8.33–8.48 (3) | 8.26–8.63 (3) | 8.27–8.59 (3) | 8.13–8.58 (3) | 8.25–8.61 (2) |
| GCC | 1 |  | 49.20–50.10 (3) | 49.90–50.30 (3) | 49.30–50.50 (3) | 48.40–49.20 (3) |
| GCC | 4 | 17.30 (1) | 17.90–18.30 (2) | 17.80 (1) | 17.50 (1) | 17.20–17.60 (3) |
| GCC | 12 | – (11.10 to 11.50 ⚠) | 11.20–11.40 (2) | 10.80–11.10 (2) | 10.30–10.60 (3) | 10.00–10.30 (3) |
| GCC | 24 | 9.45–9.84 (3) | 9.19–9.29 (2) | 9.17–9.36 (3) | 8.65–8.83 (3) | 8.04–8.08 (3) |
| Clang | 1 |  | 40.90–42.90 (3) | 40.50–43.00 (3) | 40.70–42.40 (3) | 40.60–42.20 (3) |
| Clang | 4 | 12.50–13.50 (2) | 12.60–14.10 (2) | 12.60–13.90 (2) | 12.60–13.30 (2) | 12.50–13.90 (3) |
| Clang | 12 | 7.06–7.14 (3) | 6.94–7.98 (3) | 6.99–7.57 (2) | 6.91–7.40 (3) | 6.81–7.42 (3) |
| Clang | 24 | 6.04–6.05 (2) | 5.92–6.12 (3) | 5.90–6.01 (3) | 5.65–5.77 (3) | 5.40–5.67 (3) |

16,777,216 elements:

| Toolchain | Workers | `wait()`, Stage 20 | `wait()` | `TaskGroup` | Taskflow | oneTBB |
|---|---|---|---|---|---|---|
| MSVC | 4 | 303.0–325.0 (2) | 300.0–311.0 (2) | 302.0 (1) | 303.0–344.0 (2) | 302.0–349.0 (2) |
| MSVC | 24 | 139.0–159.0 (2) | 139.0–149.0 (2) | 151.0 (1) | 141.0–146.0 (2) | 133.0–140.0 (3) |
| GCC | 4 | – (317.0 to 328.0 ⚠) | 334.0 (1) | 329.0–340.0 (2) | 319.0–333.0 (3) | 329.0 (1) |
| GCC | 24 | – (156.0 to 168.0 ⚠) | 158.0–162.0 (2) | – (157.0 to 163.0 ⚠) | 143.0 (1) | 133.0 (3) |
| Clang | 4 | 221.0–222.0 (2) | 220.0–248.0 (3) | 220.0–249.0 (3) | 221.0 (1) | 221.0 (1) |
| Clang | 24 | – (91.7 to 93.7 ⚠) | 94.7–98.6 (3) | 89.0–93.2 (3) | 89.1–90.7 (3) | 84.3–87.1 (2) |

**`wait()` with futures**, the same tree with nothing else in the process,
new throughput divided by old, count of 5 in brackets:

| Toolchain | Workers | Stage 22 ÷ Stage 20 | Control |
|---|---|---|---|
| MSVC | 1, pinned | 1.01 (1) | 1.00 (2) |
| MSVC | 2, pinned | 0.98–1.00 (4) | 0.97–1.00 (3) |
| MSVC | 4, pinned | 0.93–0.97 (4) | 0.97–1.00 (3) |
| MSVC | 4 | 0.94–0.96 (5) | 0.99–1.01 (5) |
| MSVC | 12 | 1.33–1.43 (5) | 0.97–1.07 (4) |
| MSVC | 24 | 2.16–2.30 (4) | 0.99–1.04 (5) |
| GCC | 1, pinned | 1.08 (1) | 1.03–1.05 (2) |
| GCC | 2, pinned | 0.99–1.03 (3) | 1.03 (2) |
| GCC | 4, pinned | 1.00–1.11 (3) | 0.93–1.05 (3) |
| GCC | 4 | 0.97–1.06 (4) | 0.91–1.01 (4) |
| GCC | 12 | 1.06–1.16 (4) | 0.98–1.05 (3) |
| GCC | 24 | 1.23 (1) | 1.01 (1) |
| Clang | 1, pinned | 0.98 (1) | 1.03 (1) |
| Clang | 2, pinned | 0.98–1.03 (2) | 0.97–1.02 (2) |
| Clang | 4, pinned | 1.01–1.08 (4) | 0.96–1.01 (3) |
| Clang | 4 | 0.99–1.04 (4) | 0.97–0.99 (4) |
| Clang | 12 | 1.09–1.10 (5) | 0.92–1.00 (5) |
| Clang | 24 | 1.20–1.23 (2) | 0.97–1.02 (3) |

**Cost for `submit` and `post`**: throughput of Stage 22 divided by that of
Stage 20, count of 5 in brackets:

| Toolchain | Layout | Workers | `post`, outside | `post`, tree | `submit`, outside | `submit`, tree |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 1.00 (1) | 0.99–1.02 (4) | 0.93–1.08 (5) | 0.98 (1) |
| MSVC | same | 2 | 0.97–1.05 (5) | 1.00–1.02 (3) | 0.99–1.00 (4) | 0.87 (1) |
| MSVC | same | 4 | 0.96–1.08 (5) | 1.00–1.02 (4) | 0.95–1.03 (4) | – (0.96 to 1.03 ⚠) |
| MSVC | cross | 1 | 0.97–1.05 (4) | 0.97–1.00 (4) | – (0.98 to 1.17 ⚠) | 1.00–1.01 (2) |
| MSVC | cross | 2 | 1.02–1.09 (2) | 0.99–1.00 (4) | 0.98–1.02 (5) | – (0.93 to 1.03 ⚠) |
| MSVC | cross | 4 | – (0.93 to 1.03 ⚠) | 0.97–1.01 (4) | 1.00–1.04 (4) | – (0.90 to 1.01 ⚠) |
| GCC | same | 1 | 0.93–1.00 (4) | 0.99–1.01 (4) | 1.04 (1) | 0.98–1.03 (5) |
| GCC | same | 2 | 1.00 (1) | 1.00–1.01 (2) | 1.02–1.03 (2) | 0.92–1.02 (4) |
| GCC | same | 4 | 0.95–1.04 (2) | – (0.89 to 1.06 ⚠) | – (0.37 to 2.04 ⚠) | 1.00 (1) |
| GCC | cross | 1 | – (0.84 to 1.07 ⚠) | 1.00–1.01 (5) | 1.00–1.04 (4) | 0.93–1.01 (2) |
| GCC | cross | 2 | 1.03–1.04 (2) | 0.97–1.01 (3) | 1.16 (1) | 0.92–1.05 (4) |
| GCC | cross | 4 | – (0.94 to 1.20 ⚠) | 0.97–0.99 (2) | – (0.94 to 1.19 ⚠) | – (0.95 to 1.07 ⚠) |
| Clang | same | 1 | 1.03 (1) | 0.99–1.03 (4) | 0.98–1.02 (5) | 0.97–1.02 (4) |
| Clang | same | 2 | 0.99–1.00 (2) | 1.00 (2) | 0.99–1.02 (4) | 0.99–1.00 (2) |
| Clang | same | 4 | 0.99–1.01 (2) | 1.00 (1) | – (0.62 to 1.69 ⚠) | 0.91–1.03 (4) |
| Clang | cross | 1 | – (0.81 to 1.04 ⚠) | 0.99 (2) | 0.97–1.04 (4) | 0.97–1.06 (3) |
| Clang | cross | 2 | – (0.80 to 1.11 ⚠) | 0.98–1.00 (3) | 0.96 (1) | 1.03 (1) |
| Clang | cross | 4 | – (0.90 to 1.07 ⚠) | 0.99 (1) | 0.92 (1) | 0.87–1.10 (2) |

The control, the Stage 20 library against itself:

| Toolchain | Layout | Workers | `post`, outside | `post`, tree | `submit`, outside | `submit`, tree |
|---|---|---|---|---|---|---|
| MSVC | same | 1 | 1.01 (1) | 0.99–1.02 (4) | 0.99–1.04 (5) | 1.02 (1) |
| MSVC | same | 2 | 0.98–1.07 (4) | 0.99–1.01 (4) | 0.99–1.01 (4) | – (0.85 to 1.02 ⚠) |
| MSVC | same | 4 | 0.96–1.09 (5) | 0.98–1.02 (4) | 0.96–1.02 (5) | – (0.93 to 1.08 ⚠) |
| MSVC | cross | 1 | 0.99–1.01 (3) | 1.00 (4) | – (0.86 to 1.21 ⚠) | 1.01 (1) |
| MSVC | cross | 2 | 1.02–1.03 (2) | 1.00–1.03 (4) | 0.94–1.02 (5) | – (0.98 to 1.04 ⚠) |
| MSVC | cross | 4 | – (0.83 to 1.02 ⚠) | 0.99–1.00 (3) | 0.99–1.03 (4) | – (0.92 to 1.05 ⚠) |
| GCC | same | 1 | 0.96–1.05 (4) | 0.98–1.01 (4) | 1.02 (1) | 0.96–1.02 (3) |
| GCC | same | 2 | – (0.91 to 1.01 ⚠) | 1.00–1.01 (2) | 0.95–1.03 (3) | 0.93–1.08 (4) |
| GCC | same | 4 | – (0.93 to 1.14 ⚠) | – (0.92 to 1.07 ⚠) | – (0.30 to 2.82 ⚠) | 0.90–0.99 (2) |
| GCC | cross | 1 | – (0.81 to 1.03 ⚠) | 0.99–1.01 (5) | 1.01 (2) | 0.98–1.02 (2) |
| GCC | cross | 2 | – (0.95 to 1.08 ⚠) | 1.00–1.01 (3) | – (0.97 to 1.15 ⚠) | 0.96–0.97 (2) |
| GCC | cross | 4 | – (0.93 to 1.16 ⚠) | 0.99–1.00 (2) | – (0.99 to 1.30 ⚠) | 0.93 (1) |
| Clang | same | 1 | 0.94–1.01 (3) | 0.99–1.02 (5) | 0.98–1.02 (5) | 0.97–1.02 (4) |
| Clang | same | 2 | – (0.96 to 1.05 ⚠) | 0.99–1.01 (3) | 0.95–1.03 (4) | 0.95–1.03 (4) |
| Clang | same | 4 | 0.99 (1) | 1.00–1.01 (2) | – (0.61 to 2.03 ⚠) | 0.91–1.07 (4) |
| Clang | cross | 1 | – (0.96 to 1.15 ⚠) | 0.98–1.00 (2) | 0.98–1.01 (3) | 0.99–1.01 (2) |
| Clang | cross | 2 | – (0.93 to 1.19 ⚠) | 0.99–1.00 (2) | – (0.90 to 1.17 ⚠) | 0.99–1.02 (2) |
| Clang | cross | 4 | – (0.94 to 1.15 ⚠) | 0.97 (1) | 0.86 (1) | 0.96 (1) |

## Stage 23, latency percentiles

Microseconds, lower is better: range over 3 invocations. p50 is the typical
case, p99 the slowest 1 in 100, p99.9 the slowest 1 in 1,000. Not pinned
unless stated.

![Latency percentiles with 4 workers](figures/latency_percentiles.svg)

**Round trip, no pause**: `submit([]{}).get()`, one after the other.

| Toolchain | Workers | Percentile | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|
| MSVC | 1 | p50 | 0.8 | 0.8 | 0.2–0.3 |
| MSVC | 1 | p99 | 1.0–1.2 | 1.2–1.3 | 0.8 |
| MSVC | 1 | p99.9 | 11.4–16.9 | 4.7–14.7 | 0.9 |
| MSVC | 4 | p50 | 4.0–5.2 | 4.9–10.7 | 1.1–1.3 |
| MSVC | 4 | p99 | 18–21 | 18–21 | 9.4–9.9 |
| MSVC | 4 | p99.9 | 24–35 | 24–27 | 15.9–17.7 |
| MSVC | 12 | p50 | 11.1–11.5 | 9.1–11.4 | 2.2–2.3 |
| MSVC | 12 | p99 | 22 | 21–22 | 9.8–10.3 |
| MSVC | 12 | p99.9 | 26–28 | 27–28 | 16.0–17.6 |
| GCC | 1 | p50 | 10.0–11.2 | 10.7–10.9 | 8.8–9.7 |
| GCC | 1 | p99 | 17.3–19.9 | 17.4–18.2 | 18.9–19.3 |
| GCC | 1 | p99.9 | 28–30 | 26–29 | 26–29 |
| GCC | 4 | p50 | 10.0–10.9 | 10.8–11.6 | 3.2–3.3 |
| GCC | 4 | p99 | 18–20 | 17.4–19.1 | 34–38 |
| GCC | 4 | p99.9 | 29–30 | 28 | 44–47 |
| GCC | 12 | p50 | 9.8–11.2 | 10.7–10.8 | 2.9–3.0 |
| GCC | 12 | p99 | 19–21 | 18.8–19.0 | 42–45 |
| GCC | 12 | p99.9 | 26–30 | 27–30 | 52–57 |
| Clang | 1 | p50 | 10.4–10.9 | 9.8–11.2 | 8.8–10.0 |
| Clang | 1 | p99 | 17.7–19.6 | 16.5–17.7 | 18.1–19.3 |
| Clang | 1 | p99.9 | 26–32 | 26–30 | 27–28 |
| Clang | 4 | p50 | 10.1–11.0 | 10.1–11.1 | 3.1–3.4 |
| Clang | 4 | p99 | 17.5–18.8 | 18–21 | 36–38 |
| Clang | 4 | p99.9 | 26–30 | 29–30 | 45–50 |
| Clang | 12 | p50 | 10.3–10.9 | 10.5–10.9 | 2.6–2.8 |
| Clang | 12 | p99 | 19–22 | 20–21 | 43 |
| Clang | 12 | p99.9 | 28–30 | 28–30 | 51–54 |

**Round trip after a pause** of 50 to 150 µs, so that the workers sleep:

| Toolchain | Workers | Percentile | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|
| MSVC | 1 | p50 | 8.3–11.0 | 8.9–11.4 | 8.4–10.4 |
| MSVC | 1 | p99 | 13–20 | 13.7–17.2 | 19–20 |
| MSVC | 1 | p99.9 | 21–30 | 24–29 | 29–32 |
| MSVC | 4 | p50 | 8.8–11.1 | 9.1–11.1 | 4.1–9.9 |
| MSVC | 4 | p99 | 20–21 | 17–22 | 20 |
| MSVC | 4 | p99.9 | 28 | 26–35 | 28–32 |
| MSVC | 12 | p50 | 9.6–10.0 | 5.5–11.4 | 5.8–11.1 |
| MSVC | 12 | p99 | 19–20 | 17–20 | 20–21 |
| MSVC | 12 | p99.9 | 27–32 | 27–32 | 29–35 |
| GCC | 1 | p50 | 11.2–11.8 | 11.0–11.6 | 11.2–11.3 |
| GCC | 1 | p99 | 20 | 19–22 | 21–24 |
| GCC | 1 | p99.9 | 32–38 | 31–36 | 34–39 |
| GCC | 4 | p50 | 11.1–11.7 | 11.0 | 11.2–11.8 |
| GCC | 4 | p99 | 20–23 | 23–24 | 21–22 |
| GCC | 4 | p99.9 | 33–37 | 35–36 | 35–37 |
| GCC | 12 | p50 | 11.0–11.7 | 11.1–11.5 | 11.3–11.7 |
| GCC | 12 | p99 | 21–22 | 18–22 | 22–25 |
| GCC | 12 | p99.9 | 32–36 | 33–35 | 35–36 |
| Clang | 1 | p50 | 11.1–11.9 | 10.9–11.8 | 11.1–11.9 |
| Clang | 1 | p99 | 20–21 | 21–23 | 19–25 |
| Clang | 1 | p99.9 | 32–34 | 32–36 | 31–38 |
| Clang | 4 | p50 | 11.2–11.8 | 11.0–11.8 | 11.1–11.3 |
| Clang | 4 | p99 | 18–22 | 18–22 | 23–25 |
| Clang | 4 | p99.9 | 29–34 | 32–34 | 37–39 |
| Clang | 12 | p50 | 11.2–11.9 | 11.2–11.9 | 11.3–11.9 |
| Clang | 12 | p99 | 21–23 | 19–23 | 21–24 |
| Clang | 12 | p99.9 | 34–36 | 31–35 | 33–41 |

**Start delay at 50% load**: tasks of 100 µs arrive at random times; from
the planned arrival until the task starts. "Ideal" is computed for the same
arrivals and a pool that costs nothing: this much waiting comes from tasks
arriving close together.

| Toolchain | Workers | Percentile | ideal | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|---|
| MSVC | 1 | p50 | 0.0–1.1 | 7.2–8.1 | 7.0–8.4 | 8.1–8.3 |
| MSVC | 1 | p99 | 326–345 | 332–352 | 332–351 | 332–351 |
| MSVC | 1 | p99.9 | 491–522 | 501–526 | 503–528 | 500–528 |
| MSVC | 4 | p50 | 0.0 | 5.0–6.0 | 5.9–6.1 | 4.8–6.0 |
| MSVC | 4 | p99 | 71–73 | 77–79 | 77–79 | 76–79 |
| MSVC | 4 | p99.9 | 111–131 | 116–137 | 118–136 | 117–134 |
| MSVC | 12 | p50 | 0.0 | 5.6–5.7 | 5.5–5.8 | 3.5–3.7 |
| MSVC | 12 | p99 | 7.5–11.4 | 14.0–18.0 | 14.4–18.4 | 13.4–16.5 |
| MSVC | 12 | p99.9 | 28–35 | 35–46 | 34–41 | 32–40 |
| GCC | 1 | p50 | 0.0 | 8.6–9.1 | 7.7–9.0 | 7.8–8.4 |
| GCC | 1 | p99 | 321–356 | 328–364 | 328–363 | 327–363 |
| GCC | 1 | p99.9 | 512–531 | 521–538 | 523–537 | 522–538 |
| GCC | 4 | p50 | 0.0 | 7.0–7.2 | 7.3–7.6 | 6.1–6.8 |
| GCC | 4 | p99 | 68–73 | 77–82 | 78–83 | 76–82 |
| GCC | 4 | p99.9 | 114–137 | 125–148 | 124–161 | 123–148 |
| GCC | 12 | p50 | 0.0 | 7.2–7.5 | 6.7–7.5 | 6.1–6.3 |
| GCC | 12 | p99 | 10.2–11.8 | 31–33 | 29–32 | 37–41 |
| GCC | 12 | p99.9 | 30–37 | 49–52 | 49–51 | 65–68 |
| Clang | 1 | p50 | 0.0–2.7 | 8.0–11.2 | 7.5–10.1 | 6.3–12.7 |
| Clang | 1 | p99 | 331–348 | 339–355 | 340–357 | 339–355 |
| Clang | 1 | p99.9 | 496–749 | 503–759 | 504–760 | 505–760 |
| Clang | 4 | p50 | 0.0 | 6.7–7.3 | 5.5–7.3 | 5.7–5.8 |
| Clang | 4 | p99 | 68–71 | 78–81 | 76–80 | 76–78 |
| Clang | 4 | p99.9 | 108–112 | 119–120 | 116–121 | 117–119 |
| Clang | 12 | p50 | 0.0 | 7.0–7.2 | 7.2–7.4 | 5.9–6.0 |
| Clang | 12 | p99 | 9.5–10.9 | 30–31 | 31–33 | 37–39 |
| Clang | 12 | p99.9 | 31–35 | 49–51 | 53–59 | 58–61 |

**Start delay at 80% load**:

| Toolchain | Workers | Percentile | ideal | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|---|
| MSVC | 1 | p50 | 130–136 | 136–141 | 136–142 | 136–141 |
| MSVC | 1 | p99 | 885–1193 | 896–1204 | 896–1203 | 894–1202 |
| MSVC | 1 | p99.9 | 1321–1853 | 1330–1867 | 1346–1872 | 1333–1869 |
| MSVC | 4 | p50 | 13.7–16.1 | 20–22 | 20–22 | 19–21 |
| MSVC | 4 | p99 | 218–237 | 230–245 | 229–246 | 226–244 |
| MSVC | 4 | p99.9 | 286–351 | 296–364 | 318–362 | 296–359 |
| MSVC | 12 | p50 | 0.0 | 6.1–6.4 | 6.3–6.4 | 4.5–4.9 |
| MSVC | 12 | p99 | 65–82 | 71–89 | 71–89 | 70–87 |
| MSVC | 12 | p99.9 | 100–121 | 107–130 | 107–129 | 104–126 |
| GCC | 1 | p50 | 120–138 | 128–145 | 129–146 | 128–146 |
| GCC | 1 | p99 | 876–942 | 892–972 | 893–976 | 892–971 |
| GCC | 1 | p99.9 | 1231–1463 | 1252–1480 | 1270–1483 | 1250–1480 |
| GCC | 4 | p50 | 13.9–16.5 | 23–25 | 23–25 | 23–25 |
| GCC | 4 | p99 | 224–257 | 238–274 | 240–277 | 243–278 |
| GCC | 4 | p99.9 | 338–391 | 357–410 | 369–410 | 361–418 |
| GCC | 12 | p50 | 0.0 | 9.2–9.7 | 9.0–9.8 | 11.1–12.2 |
| GCC | 12 | p99 | 65–82 | 80–284 | 82–103 | 91–106 |
| GCC | 12 | p99.9 | 94–129 | 109–804 | 118–158 | 129–159 |
| Clang | 1 | p50 | 123–131 | 131–139 | 131–139 | 130–138 |
| Clang | 1 | p99 | 953–1020 | 978–1045 | 982–1047 | 975–1045 |
| Clang | 1 | p99.9 | 1256–1658 | 1286–1707 | 1297–1692 | 1274–1693 |
| Clang | 4 | p50 | 10.6–15.5 | 19–24 | 20–24 | 17–23 |
| Clang | 4 | p99 | 240–258 | 262–277 | 259–277 | 260–275 |
| Clang | 4 | p99.9 | 381–527 | 402–556 | 402–589 | 402–556 |
| Clang | 12 | p50 | 0.0 | 9.1–9.9 | 8.9–10.1 | 10.3–13.5 |
| Clang | 12 | p99 | 69–79 | 86–95 | 86–97 | 89–102 |
| Clang | 12 | p99.9 | 97–116 | 119–130 | 113–134 | 121–139 |

<details>
<summary>The same with pinned threads. Many rows contain stalls of several
milliseconds that the unpinned runs do not have (see the findings)</summary>

Round trip, no pause, one L3 group:

| Toolchain | Workers | Percentile | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|
| MSVC | 1 | p50 | 0.7–0.8 | 0.7–0.8 | 0.4 |
| MSVC | 1 | p99 | 1.3–9.1 | 1.4–9.4 | 1.0–1.3 |
| MSVC | 1 | p99.9 | 8.4–10.8 | 9.7–12.9 | 1.3–1.5 |
| MSVC | 4 | p50 | 4.8–5.1 | 4.9–5.3 | 0.5–0.6 |
| MSVC | 4 | p99 | 9.6–9.9 | 9.9–13.2 | 2.1–2.9 |
| MSVC | 4 | p99.9 | 15–21 | 13–104 | 4.1–6.5 |
| GCC | 1 | p50 | 8.2–8.6 | 8.2–8.5 | 3.6–3.8 |
| GCC | 1 | p99 | 10.0–11.6 | 9.6–11.7 | 8.3–12.0 |
| GCC | 1 | p99.9 | 21–25 | 23–31 | 17–22 |
| GCC | 4 | p50 | 8.3–8.9 | 8.4–9.0 | 1.8–2.3 |
| GCC | 4 | p99 | 10.2–11.7 | 10.0–13.3 | 25–26 |
| GCC | 4 | p99.9 | 20–28 | 19–25 | 32–33 |
| Clang | 1 | p50 | 8.1–8.3 | 8.5–8.7 | 3.2–3.7 |
| Clang | 1 | p99 | 10.1–11.6 | 10.4–11.6 | 8.2–13.9 |
| Clang | 1 | p99.9 | 22–27 | 23–28 | 17.2–19.2 |
| Clang | 4 | p50 | 8.8–8.9 | 8.8–9.0 | 1.7–2.3 |
| Clang | 4 | p99 | 10.3–11.7 | 11.1–12.1 | 26–28 |
| Clang | 4 | p99.9 | 21–27 | 24–26 | 34–35 |

Round trip after a pause, one L3 group:

| Toolchain | Workers | Percentile | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|
| MSVC | 1 | p50 | 5.5–7.6 | 5.5–7.6 | 4.8–7.5 |
| MSVC | 1 | p99 | 9.9–10.2 | 9.9–10.4 | 9.6–9.8 |
| MSVC | 1 | p99.9 | 33–50 | 24–35 | 21–22 |
| MSVC | 4 | p50 | 5.0 | 5.0 | 5.0 |
| MSVC | 4 | p99 | 10.9–13.0 | 11.9–12.5 | 11.7–12.1 |
| MSVC | 4 | p99.9 | 19–79 | 18–395 | 20–25 |
| GCC | 1 | p50 | 8.6–8.7 | 8.7–8.8 | 8.6–8.7 |
| GCC | 1 | p99 | 12.0–15.9 | 15.9–16.0 | 13.1–14.7 |
| GCC | 1 | p99.9 | 31–43 | 32–35 | 34–64 |
| GCC | 4 | p50 | 8.9–9.0 | 9.0–9.1 | 8.9–9.0 |
| GCC | 4 | p99 | 15.7–16.4 | 16.2–16.5 | 15.1–15.9 |
| GCC | 4 | p99.9 | 34–45 | 23–329 | 30–568 |
| Clang | 1 | p50 | 8.6–8.8 | 8.7–8.8 | 8.5–9.2 |
| Clang | 1 | p99 | 14.0–16.1 | 16.1 | 14.5–15.7 |
| Clang | 1 | p99.9 | 40–48 | 35–38 | 30–55 |
| Clang | 4 | p50 | 9.0–9.1 | 9.0–9.2 | 9.0 |
| Clang | 4 | p99 | 16.2–16.3 | 15.9–16.5 | 15.2–16.8 |
| Clang | 4 | p99.9 | 30–48 | 25–83 | 51–161 |

Start delay at 50% load, one L3 group:

| Toolchain | Workers | Percentile | ideal | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|---|
| MSVC | 1 | p50 | 1.2–4.1 | 7.5–8.7 | 7.3–8.8 | 7.0–8.9 |
| MSVC | 1 | p99 | 330–360 | 334–365 | 335–365 | 334–376 |
| MSVC | 1 | p99.9 | 508–563 | 511–571 | 512–571 | 511–595 |
| MSVC | 4 | p50 | 0.0 | 4.3–4.4 | 4.3–4.4 | 4.2–4.3 |
| MSVC | 4 | p99 | 68–71 | 76–100 | 73–76 | 72–77 |
| MSVC | 4 | p99.9 | 104–116 | 126–1005 | 111–122 | 109–135 |
| GCC | 1 | p50 | 0.0–1.5 | 6.9–8.2 | 7.1–8.1 | 6.8–8.0 |
| GCC | 1 | p99 | 313–369 | 318–382 | 319–375 | 318–376 |
| GCC | 1 | p99.9 | 482–615 | 487–651 | 488–623 | 488–624 |
| GCC | 4 | p50 | 0.0 | 4.8–4.9 | 4.8–4.9 | 4.8 |
| GCC | 4 | p99 | 67–71 | 82–2550 | 82–28290 | 84–102 |
| GCC | 4 | p99.9 | 105–116 | 311–5966 | 907–35958 | 1327–1467 |
| Clang | 1 | p50 | 0.0–1.8 | 7.4–8.8 | 7.4–8.4 | 7.2–8.3 |
| Clang | 1 | p99 | 305–347 | 314–356 | 311–356 | 325–353 |
| Clang | 1 | p99.9 | 445–532 | 504–540 | 451–539 | 508–18623 |
| Clang | 4 | p50 | 0.0 | 4.9 | 4.9–5.0 | 4.8 |
| Clang | 4 | p99 | 71–75 | 78–114 | 92–5608 | 82–3572 |
| Clang | 4 | p99.9 | 119–131 | 131–1765 | 956–9662 | 913–4416 |

Start delay at 80% load, one L3 group:

| Toolchain | Workers | Percentile | ideal | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|---|
| MSVC | 1 | p50 | 123–129 | 128–142 | 128–134 | 128–134 |
| MSVC | 1 | p99 | 941–1024 | 950–3694 | 949–1040 | 948–1036 |
| MSVC | 1 | p99.9 | 1270–1493 | 1295–5553 | 1296–1503 | 1280–1498 |
| MSVC | 4 | p50 | 11.8–13.3 | 16.3–17.6 | 15.9–17.8 | 15.1–16.4 |
| MSVC | 4 | p99 | 237–241 | 242–259 | 243–246 | 241–247 |
| MSVC | 4 | p99.9 | 331–348 | 336–476 | 336–355 | 336–495 |
| GCC | 1 | p50 | 128–134 | 134–141 | 135–146 | 134–141 |
| GCC | 1 | p99 | 977–1038 | 997–1055 | 1001–6923 | 996–1055 |
| GCC | 1 | p99.9 | 1343–1554 | 1359–1577 | 1359–9055 | 1360–1577 |
| GCC | 4 | p50 | 14.2–16.3 | 21–22 | 20–23 | 19–21 |
| GCC | 4 | p99 | 258–283 | 267–3209 | 267–425 | 279–336 |
| GCC | 4 | p99.9 | 360–456 | 373–4708 | 373–1229 | 481–818 |
| Clang | 1 | p50 | 119–129 | 127–136 | 127–148 | 126–136 |
| Clang | 1 | p99 | 1048–1156 | 1078–1946 | 1067–15692 | 1067–1181 |
| Clang | 1 | p99.9 | 1332–1655 | 1653–4754 | 1356–20609 | 1357–1680 |
| Clang | 4 | p50 | 14.2–15.9 | 20–23 | 21–25 | 19–21 |
| Clang | 4 | p99 | 237–249 | 246–391 | 282–7469 | 245–452 |
| Clang | 4 | p99.9 | 356–368 | 377–1752 | 451–8940 | 365–812 |

Round trip, no pause, across L3 groups:

| Toolchain | Workers | Percentile | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|
| MSVC | 1 | p50 | 1.5–1.6 | 1.5 | 1.1–1.2 |
| MSVC | 1 | p99 | 11.5–12.4 | 11.6–11.8 | 1.8–2.0 |
| MSVC | 1 | p99.9 | 15.6–17.9 | 17.2–19.2 | 5.9–8.0 |
| MSVC | 4 | p50 | 11.4–11.6 | 11.5–11.6 | 1.9–2.0 |
| MSVC | 4 | p99 | 12.9–13.0 | 12.9–13.1 | 4.4 |
| MSVC | 4 | p99.9 | 28–30 | 22–28 | 12.6–17.2 |
| GCC | 1 | p50 | 12.3–12.7 | 12.5–13.1 | 5.9–8.5 |
| GCC | 1 | p99 | 14.3–15.5 | 14.2–15.1 | 16.0–17.4 |
| GCC | 1 | p99.9 | 32–37 | 31–34 | 38–39 |
| GCC | 4 | p50 | 12.8–13.1 | 13.0–13.2 | 2.6–2.7 |
| GCC | 4 | p99 | 14.7–16.5 | 14.7–15.0 | 33–34 |
| GCC | 4 | p99.9 | 34–36 | 33–37 | 40–42 |
| Clang | 1 | p50 | 12.3–12.9 | 12.7 | 7.3–8.8 |
| Clang | 1 | p99 | 14.3–16.7 | 14.3–15.0 | 11.1–13.1 |
| Clang | 1 | p99.9 | 29–40 | 31–37 | 36–38 |
| Clang | 4 | p50 | 12.8–13.2 | 12.6–13.2 | 2.6 |
| Clang | 4 | p99 | 14.5–16.8 | 14.9–15.2 | 33 |
| Clang | 4 | p99.9 | 33–42 | 37–39 | 42–45 |

Round trip after a pause, across L3 groups:

| Toolchain | Workers | Percentile | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|
| MSVC | 1 | p50 | 8.1–11.2 | 10.3–11.0 | 8.1–10.3 |
| MSVC | 1 | p99 | 13.7–17.4 | 17.6–17.7 | 13.8–16.4 |
| MSVC | 1 | p99.9 | 27–38 | 32–38 | 37–40 |
| MSVC | 4 | p50 | 11.0–11.8 | 11.7–11.9 | 11.7 |
| MSVC | 4 | p99 | 17.6–18.2 | 13.7–18.0 | 14.1–15.0 |
| MSVC | 4 | p99.9 | 40–49 | 32–38 | 33–41 |
| GCC | 1 | p50 | 12.7–13.0 | 12.9–13.3 | 12.5–12.9 |
| GCC | 1 | p99 | 18–21 | 20–22 | 18.1–18.6 |
| GCC | 1 | p99.9 | 42–47 | 44–49 | 39–61 |
| GCC | 4 | p50 | 13.1–13.3 | 13.1–13.6 | 13.2–13.4 |
| GCC | 4 | p99 | 20–21 | 20 | 18.2–18.9 |
| GCC | 4 | p99.9 | 44–52 | 38–44 | 39–46 |
| Clang | 1 | p50 | 12.9 | 12.9–13.4 | 12.6–12.9 |
| Clang | 1 | p99 | 18–20 | 18–20 | 19–21 |
| Clang | 1 | p99.9 | 37–65 | 38–49 | 49–139 |
| Clang | 4 | p50 | 13.1–13.4 | 13.0–13.4 | 13.2–13.4 |
| Clang | 4 | p99 | 20 | 20 | 18.4–18.9 |
| Clang | 4 | p99.9 | 38–46 | 41–51 | 37–38 |

Start delay at 50% load, across L3 groups:

| Toolchain | Workers | Percentile | ideal | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|---|
| MSVC | 1 | p50 | 0.9–2.1 | 9.0–9.7 | 9.2–9.6 | 8.4–9.0 |
| MSVC | 1 | p99 | 339–357 | 353–364 | 359–378 | 347–367 |
| MSVC | 1 | p99.9 | 502–597 | 512–606 | 570–1691 | 511–606 |
| MSVC | 4 | p50 | 0.0 | 6.0 | 5.9–6.0 | 5.6–5.7 |
| MSVC | 4 | p99 | 70 | 76–77 | 76–77 | 76–77 |
| MSVC | 4 | p99.9 | 109–120 | 115–126 | 116–128 | 115–126 |
| GCC | 1 | p50 | 0.0 | 9.4–10.1 | 9.5–10.9 | 9.0–9.8 |
| GCC | 1 | p99 | 325–349 | 339–359 | 351–430 | 339–359 |
| GCC | 1 | p99.9 | 462–698 | 475–719 | 587–7926 | 475–717 |
| GCC | 4 | p50 | 0.0 | 6.7–6.8 | 6.8–6.9 | 6.5–6.6 |
| GCC | 4 | p99 | 69–75 | 78–11471 | 78–83 | 76–83 |
| GCC | 4 | p99.9 | 111–124 | 122–21432 | 121–134 | 119–134 |
| Clang | 1 | p50 | 0.0–4.4 | 9.5–13.3 | 9.6–12.9 | 9.4–13.0 |
| Clang | 1 | p99 | 325–349 | 336–362 | 338–366 | 336–365 |
| Clang | 1 | p99.9 | 509–587 | 523–605 | 524–605 | 523–604 |
| Clang | 4 | p50 | 0.0 | 6.6–6.8 | 6.8–6.9 | 6.5–6.6 |
| Clang | 4 | p99 | 71–73 | 80–6993 | 79–5531 | 80–88 |
| Clang | 4 | p99.9 | 113–121 | 127–13355 | 126–14076 | 125–1467 |

Start delay at 80% load, across L3 groups:

| Toolchain | Workers | Percentile | ideal | `ThreadPool` | `WorkStealingPool` | `SpinPool` |
|---|---|---|---|---|---|---|
| MSVC | 1 | p50 | 129–136 | 137–145 | 137–145 | 137–144 |
| MSVC | 1 | p99 | 892–1195 | 911–1220 | 910–1220 | 909–1218 |
| MSVC | 1 | p99.9 | 1285–1655 | 1311–1691 | 1310–1690 | 1310–1689 |
| MSVC | 4 | p50 | 10.9–13.4 | 17.1–19.6 | 17.0–19.6 | 15.8–18.4 |
| MSVC | 4 | p99 | 210–262 | 219–272 | 219–272 | 219–270 |
| MSVC | 4 | p99.9 | 282–398 | 295–407 | 297–406 | 294–405 |
| GCC | 1 | p50 | 128–134 | 140–146 | 141–147 | 143–150 |
| GCC | 1 | p99 | 1039–1174 | 1083–1219 | 1084–1222 | 1081–2126 |
| GCC | 1 | p99.9 | 1438–1539 | 1483–1610 | 1484–1609 | 1476–5061 |
| GCC | 4 | p50 | 11.5–14.1 | 20–22 | 20–23 | 19–21 |
| GCC | 4 | p99 | 218–244 | 231–261 | 231–1570 | 229–260 |
| GCC | 4 | p99.9 | 334–392 | 348–410 | 348–1946 | 347–410 |
| Clang | 1 | p50 | 125–135 | 139–147 | 139–148 | 138–147 |
| Clang | 1 | p99 | 876–1021 | 906–1080 | 908–1075 | 904–1072 |
| Clang | 1 | p99.9 | 1278–1490 | 1307–1562 | 1307–1564 | 1304–1560 |
| Clang | 4 | p50 | 12.3–14.9 | 20–23 | 21–27 | 19–22 |
| Clang | 4 | p99 | 220–246 | 234–263 | 235–3602 | 231–261 |
| Clang | 4 | p99.9 | 333–355 | 351–376 | 350–5767 | 347–375 |

</details>

## reproducibility of the key comparisons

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
