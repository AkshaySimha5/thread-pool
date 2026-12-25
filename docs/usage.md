# Usage

## Which pool

| | `ThreadPool` | `WorkStealingPool` |
|---|---|---|
| Use it when | tasks come from outside the pool | tasks create most of the tasks |
| Start order | submission order | no overall order |
| Tasks submitted by tasks during shutdown | throw | accepted and run |
| A task may wait for its own subtasks | no (can deadlock) | yes, with `TaskGroup` or `wait()` |

## Features in detail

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
  idle workers steal from the others. `TaskGroup` or `wait(future)` lets a
  task wait for its subtasks: the worker runs other tasks meanwhile, so nothing deadlocks

## Examples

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

A task that needs results from its subtasks runs them in a `TaskGroup`:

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

`group.wait()` rethrows the first exception of the group's tasks. The
group's destructor waits too, so the tasks may refer to local variables
declared before the group. Threads outside the pool can use a group as well.

With futures, a task waits with `pool.wait()`, which is slower for small
subtasks:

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

Rules for both kinds of `wait()` inside a task: wait only for tasks that this task, or
one it created, submitted to the same pool; do not hold a mutex that other
tasks lock; and stop splitting at a sensible size, since tasks run while
waiting are nested on the worker's stack. Without `wait()`, in either pool,
a task that blocks on another task's future can deadlock the pool once
every worker blocks that way.

For very small subtasks, `TaskGroup` is about as fast as oneTBB at up to 4
workers, but much slower than it at 24 (Stage 22). With 16,384-element
leaves in a parallel sort the differences are small.
