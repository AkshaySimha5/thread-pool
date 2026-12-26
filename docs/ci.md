# Continuous integration (GitHub Actions)

The workflow is `.github/workflows/ci.yml`. It builds the project and runs
`ctest` on GitHub's machines: on Linux with sanitizers (which cannot run on
the author's Windows toolchains), and on Windows with MSVC and MinGW.

## What runs

11 jobs per run, all in parallel:

| Job | Machine | What it does |
|---|---|---|
| `Linux gcc thread`, `Linux clang thread` | Ubuntu 24.04 | Debug build with ThreadSanitizer; runs `task_test`, `thread_pool_test`, `post_batch_test`, `post_terminate_test`, `post_batch_terminate_test`, `stealing_thread_pool_test`, `stealing_post_batch_test`, `stealing_post_terminate_test`, `stealing_post_batch_terminate_test`, `work_stealing_pool_test`, `baseline_pool_test`. Reports data races |
| `Linux gcc address`, `Linux clang address` | Ubuntu 24.04 | Same with AddressSanitizer: use-after-free, buffer overflows, leaks |
| `Linux gcc undefined`, `Linux clang undefined` | Ubuntu 24.04 | Same with UndefinedBehaviorSanitizer (set to fail on the first finding) |
| `Linux gcc Release`, `Linux clang Release` | Ubuntu 24.04 | Full Release build (library, example, tests, benchmarks), `ctest`, and a short benchmark smoke run |
| `Windows MSVC Release` | Windows Server 2022 | Release build with the runner's Visual Studio, `ctest`, smoke run |
| `Windows MinGW gcc Release`, `Windows MinGW clang Release` | Windows Server 2022, MSYS2 UCRT64 | GCC and Clang with libstdc++ and the UCRT runtime, as on the author's machine |

Things to know:

- **Compiler versions differ from the published results.** The runners
  have whatever Ubuntu 24.04, Visual Studio 2022 and MSYS2 currently ship
  (the MinGW jobs print theirs in the "Toolchain versions" step). The
  verified versions in [build.md](build.md#verified-environment) (MSVC 19.51, GCC 14.2.0, Clang 19.1.7) are
  the author's machine.
- **Benchmark numbers from CI are not used.** Runners are shared virtual
  machines, so their timings are far too noisy. The smoke run only checks
  that `micro_bench` starts and runs.
- **A run starts** on every push to `main`, on every pull request, and when
  you start it by hand (below).
- **A newer push cancels the older run** on the same branch, if that run is
  still going.

## Status

A GitHub Actions workflow builds and runs
`ctest` (`task_test`, `thread_pool_test`, `post_batch_test`,
`post_terminate_test`, `post_batch_terminate_test`, the same four pool
tests for `WorkStealingPool`, `work_stealing_pool_test`,
`baseline_pool_test`) on every push to `main`. Run #25 (commit `276afc4`,
Stage 21) passed all 11 jobs. Run #26 (commit `dafd081`, Stage 22) failed in
the two ThreadSanitizer jobs and passed the other 9. The likely cause is a
timing assumption in `work_stealing_pool_test`: slowing the pool's search
down on 4 CPUs made the test fail in the same step every time, and the test
was corrected. Earlier milestones: run #24 (commit `372d5f8`),
the first with `WorkStealingPool::wait` (Stage 20); run #23 (commit `b55d886`), the first with `WorkStealingPool`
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
  the versions in [build.md](build.md#verified-environment).
- A sanitizer only checks what the tests execute, and ThreadSanitizer only
  sees interleavings that happen in that run. One clean run per
  configuration is evidence, not proof, of no data races.
- `tsan.supp` hides one known false positive in libstdc++'s exception
  handling (`std::__future_base::_Result`); nothing else is suppressed.
- Benchmark numbers from the runners are not used (shared virtual
  machines; the smoke run only checks that `micro_bench` runs).

## Cost

- **Public repository:** GitHub's standard runners are free.
- **Private repository:** runs use the account's monthly Actions minutes,
  and Windows minutes count more than Linux ones. Check the current
  allowance on GitHub's "About billing for GitHub Actions" page before
  relying on this.
- **Checking which one you have:** your repository's page shows "Public" or
  "Private" next to its name. Settings → General → "Danger Zone" also shows
  the visibility.

## 1. Push the workflow

From the repo root:

```powershell
git add .github/workflows/ci.yml benchmarks/CMakeLists.txt docs/ci.md docs/build.md README.md
```

```powershell
git commit -m "ci: Add GitHub Actions with Linux sanitizers and Windows builds"
```

```powershell
git push
```

The push to `main` starts the first run.

## 2. Watch a run

1. Open the repository on GitHub and click the **Actions** tab, or go
   straight to `https://github.com/<your-user>/thread-pool/actions`.
2. The newest run is at the top, named after the commit message. A yellow
   dot means it is running, a green tick that it passed, and a red cross
   that it failed.
3. Click the run to see its 11 jobs on the left.
4. Click a job to see its steps. Click a step (for example **Test**) to
   expand its log. The ctest output is there, and a sanitizer report
   appears inside it.
5. Your commit on the repository's front page and in the commit list also
   shows the tick or cross. Hover over it for a summary of the jobs.

By default, GitHub emails you when a run you triggered fails. You can
change that under your profile picture → Settings → Notifications →
"Actions".

## 3. Start a run by hand

Use this to re-test without a new commit, for example to see whether a
failure repeats.

1. Go to **Actions**.
2. In the left list, click **CI**.
3. On the right, click **Run workflow**, keep the branch `main`, then click
   the green **Run workflow** button.
4. The new run appears in the list after a few seconds (refresh if it
   doesn't).

## 4. Re-run failed jobs

Open the run and click **Re-run jobs** (top right):

- **Re-run failed jobs** repeats only the red ones.
- **Re-run all jobs** repeats everything.

A job that fails once and then passes on a re-run points to an
intermittent (timing-dependent) problem. That is exactly what concurrency
bugs look like, so keep the failing log before re-running (see "Report a
failure" below).

## 5. Pull requests

If you work on a branch and open a pull request, the same jobs run on it.
Their results appear at the bottom of the pull request as "checks", so you
can see before merging whether the change broke anything.

## 6. Reading a failure

| What the log shows | Meaning |
|---|---|
| `WARNING: ThreadSanitizer: data race` | Two threads accessed the same memory without synchronisation. The report lists both stacks ("Write of size ... by thread T1" / "Previous read ... by thread T2") and where the threads were created |
| `ThreadSanitizer: lock-order-inversion (potential deadlock)` | Two mutexes taken in opposite orders on different paths |
| `ERROR: AddressSanitizer: heap-use-after-free` (or `stack-use-after-scope`, `heap-buffer-overflow`) | Memory used after it was freed or outside its bounds; the report shows where it was allocated, freed and used |
| `ERROR: LeakSanitizer: detected memory leaks` | Memory never freed at exit |
| `runtime error:` (from UBSan) | Undefined behaviour, for example signed overflow or a misaligned access |
| `***Timeout` in ctest | A test ran longer than 120 s (300 s for `work_stealing_pool_test`, 60 s for the `*_terminate_test`s and `task_test`): most likely a hang, for example a lost wake-up |
| `FAIL tests/...cpp:NN  <condition>` | A `CHECK` in a test failed at that line |
| A compiler error in "Build" | The code does not compile with that compiler version. The runners' compilers are newer or older than the author's |
| An error in "Configure" or in `setup-msys2` | A problem with the build setup or the runner, not the code. Try a re-run |
| A build error in a file under `_deps/benchmark-src` | Google Benchmark's own code, which builds itself with strict flags, fails on a newer compiler. Not this project's code; usually fixed in `benchmarks/CMakeLists.txt` (as was done for Clang's `-Wc2y-extensions`) |

Warnings on the run's summary page (yellow) do not fail a run:

- **"Node.js 20 is deprecated"** names an action that needs a newer
  version; update the `uses:` line.
- **"Failed to save: Unable to reserve cache ..."** from `setup-msys2`: the
  two MinGW jobs both tried to save the same package cache, and one lost.
  Harmless; the next run uses the saved cache.

`tsan.supp` is applied automatically by `ctest`. It hides one known false
positive inside libstdc++'s exception handling. A report that mentions
`std::__future_base::_Result` and `~_Result` is that one; anything else is
not suppressed.

## Report a failure

Copy the failing step's log, or at least the sanitizer report from
`WARNING:`/`ERROR:` to the end of that report:

- Expand the step and select the text, or
- click the gear icon at the top right of the job log → **Download log
  archive**.

Then paste it into the conversation with Claude, or open an issue.

## Optional: the GitHub CLI

Everything above works in the browser. If you prefer the terminal, install
the GitHub CLI and sign in once:

```powershell
winget install --id GitHub.cli
```

```powershell
gh auth login
```

Then, from the repo root:

```powershell
gh run list --workflow CI --limit 5
```

```powershell
gh run watch
```

```powershell
gh workflow run CI --ref main
```

```powershell
gh run view --log-failed
```

They list recent runs, follow the latest run live, start a run by hand,
and print only the failed steps' logs.

## After a change

The "Status" section above names the run and commit
its results come from. When a later change matters for correctness (for
example switching `ThreadPool`'s wake-up design), update it to the run
that tested that change.

Optional status badge: add this line under the title in `README.md` to
show the latest result of `main`:

```markdown
![CI](https://github.com/AkshaySimha5/thread-pool/actions/workflows/ci.yml/badge.svg)
```
