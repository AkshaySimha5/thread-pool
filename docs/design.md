# Design notes

Why the pools are built the way they are. "Stage N" refers to the
measurements in [benchmark-results.md](benchmark-results.md).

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
- **`TaskGroup`: a counter instead of futures** (Stage 22). `run()` raises a
  counter and queues the callable; the task lowers it as its very last step.
  After that the group may already be gone, so the task cannot wake anyone:
  the worker does it, with the same check as for futures. The callable is
  destroyed before the counter drops, so it cannot outlive what it refers to.
- **Search before sleeping in `wait()`** (Stage 22). A worker in `wait()`
  looks 2000 times for a task or its result, 0.1 to 0.2 ms, before it
  sleeps. It pauses between looks and does not yield: on an overloaded
  computer a yielding thread waited so long for its next turn that a test
  took over 100 times as long.
- **`WorkStealingPool`: every 64th task a worker looks at the shared queue
  first**, so tasks that keep creating tasks cannot hold up tasks from
  outside forever. The value was not tuned.
