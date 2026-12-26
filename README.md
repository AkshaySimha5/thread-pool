# thread-pool

A C++20 thread pool built from scratch, as a way to learn the language
features, concurrency model and memory model that real pools are built on,
and then to benchmark it honestly against established libraries.

## Features

- **`ThreadPool`**, for tasks that come from outside the pool. Tasks start in
  submission order.
- **`WorkStealingPool`**, for tasks that create tasks (divide and conquer).
  Every worker has its own queue and idle workers steal from the others.
- Both offer `submit` (returns a `std::future`), `post` (no future, faster)
  and `post_batch` (many tasks under one lock).
- `TaskGroup` and `WorkStealingPool::wait` let a task wait for its subtasks
  without deadlock.
- `shutdown()` and the destructor run every accepted task before the workers
  exit.
- Small callables need no heap allocation of their own.
- No dependencies.

## Usage

```cpp
#include <iostream>
#include "thread_pool/thread_pool.hpp"

int main() {
    thread_pool::ThreadPool pool(4);
    auto sum = pool.submit([](int a, int b) { return a + b; }, 20, 22);
    std::cout << sum.get() << '\n';  // 42; get() also rethrows exceptions
    pool.post([] { std::cout << "no future\n"; });
}   // destructor drains queued tasks, then joins the workers
```

A task that needs results from its subtasks:

```cpp
#include <iostream>
#include "thread_pool/work_stealing_pool.hpp"

long fib(thread_pool::WorkStealingPool& pool, int n) {
    if (n < 20) return n < 2 ? n : fib(pool, n - 1) + fib(pool, n - 2);
    long a = 0;
    thread_pool::TaskGroup group(pool);
    group.run([&] { a = fib(pool, n - 1); });
    const long b = fib(pool, n - 2);
    group.wait();  // runs other tasks until a is there
    return a + b;
}

int main() {
    thread_pool::WorkStealingPool pool(4);
    std::cout << fib(pool, 30) << '\n';  // 832040
}
```

An exception that escapes a `post`ed task ends the program, as with
`std::thread`. Inside a task, wait only for subtasks of your own, and never
block on a future with `get()` before it is ready. More examples and the full
rules are in [docs/usage.md](docs/usage.md).

## Build and test

Requires CMake 3.20 or newer and a C++20 compiler.

```powershell
cmake -S . -B build
cmake --build build --config Release -j
ctest --test-dir build -C Release --output-on-failure
```

Tested on Windows 11 with MSVC 19.51, MinGW-w64 GCC 14.2.0 and Clang 19.1.7,
and in [CI](docs/ci.md) on Windows and Linux, there also with
ThreadSanitizer, AddressSanitizer and UndefinedBehaviorSanitizer. Commands
for the other toolchains, sanitizers and benchmarks are in
[docs/build.md](docs/build.md).

## Results in brief

Measured on one Windows 11 desktop (Ryzen 9 9900X). Apart from the sort, the
tasks are empty, so the numbers show scheduling cost only.

- **Real work:** a parallel merge sort of 16.8 million integers on
  `WorkStealingPool` is 5.8x to 10.1x faster than `std::sort` with 24
  workers.
- **Tasks from outside:** `ThreadPool` is 2.5x to 3.3x faster than
  BS::thread_pool on MSVC at 1 to 4 workers, and 2.0x to 2.9x on GCC and Clang.
  At 12 and more workers on GCC and Clang the two are equally slow.
- **Tasks that create tasks:** `WorkStealingPool` is 6.6x to
  7.4x faster than `ThreadPool` at 4 workers.
- **Waiting for tiny subtasks:** `TaskGroup` is roughly level with oneTBB at
  up to 4 workers on GCC and Clang. At 24 workers oneTBB is well ahead on
  every toolchain.
- **Latency:** a round trip to sleeping workers typically takes 6 to
  12 µs, and the slowest 1 in 1,000 take 21 to 38 µs.
- **One submitting thread is the limit:** with empty tasks from a single
  thread, both pools get slower as workers are added.

Speed-up of the parallel sort over `std::sort`:

![Speed-up of the parallel sort over std::sort](docs/figures/sort_speedup.svg)

Latency with 4 workers: p50 is the typical case, p99 the slowest 1 in 100,
p99.9 the slowest 1 in 1,000. `SpinPool` exists only in the benchmarks.

![Latency percentiles with 4 workers](docs/figures/latency_percentiles.svg)

## Documentation

- [Usage](docs/usage.md): which pool to use, examples, rules for waiting
- [Design notes](docs/design.md): why the pools are built this way
- [Findings](docs/findings.md): conclusions, withdrawn claims, caveats
- [Benchmark results](docs/benchmark-results.md): every table and chart
- [Benchmark setup](docs/benchmark-setup.md): pools compared, machine, method
- [Build guide](docs/build.md): all toolchains, sanitizers, benchmarks, charts
- [Continuous integration](docs/ci.md): what runs, status, how to use it
- [Project layout](docs/project-layout.md): what each file is for
- [Roadmap](docs/roadmap.md): done, planned, next experiments
