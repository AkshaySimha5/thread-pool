#include "thread_pool/work_stealing_pool.hpp"

#include <chrono>
#include <stdexcept>

namespace thread_pool {

namespace {

// After this many tasks a worker looks at the shared queue before its own,
// so that tasks which keep creating tasks cannot hold it up forever.
constexpr unsigned kSharedFirstEvery = 64;

/// Append all of `batch`, or none of it. Precondition: the queue is locked.
void append(std::deque<detail::Task>& queue, std::vector<detail::Task>& batch) {
    std::size_t added = 0;
    try {
        for (; added < batch.size(); ++added) {
            queue.push_back(std::move(batch[added]));
        }
    } catch (...) {
        // Out of memory part-way: take the tasks back, so that the caller
        // destroys them outside the lock. Moving a Task cannot throw.
        while (added > 0) {
            batch[--added] = std::move(queue.back());
            queue.pop_back();
        }
        throw;
    }
}

}  // namespace

WorkStealingPool::WorkStealingPool(std::size_t thread_count) : count_(thread_count) {
    if (thread_count == 0) {
        throw std::invalid_argument("WorkStealingPool requires at least one thread");
    }
    local_ = std::make_unique<Local[]>(thread_count);
    workers_.reserve(thread_count);
    try {
        for (std::size_t i = 0; i < thread_count; ++i) {
            workers_.emplace_back([this, i] { worker_loop(local_[i]); });
        }
    } catch (...) {
        // The started workers would wait for the missing ones to fall
        // asleep. Send them home; destroying workers_ joins them.
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finished_ = true;
        }
        condition_.notify_all();
        throw;
    }
}

WorkStealingPool::~WorkStealingPool() { shutdown(); }

void WorkStealingPool::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    condition_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
}

void WorkStealingPool::enqueue_batch(std::vector<detail::Task>& batch) {
    const Current c = current();
    if (c.pool == this) {
        {
            std::lock_guard<std::mutex> lock(c.local->mutex);
            append(c.local->tasks, batch);
            c.local->size.store(c.local->tasks.size(), std::memory_order_seq_cst);
        }
        if (sleepers_.load(std::memory_order_seq_cst) == 0) return;
        { std::lock_guard<std::mutex> lock(mutex_); }
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            throw std::runtime_error("submit on stopped WorkStealingPool");
        }
        append(shared_, batch);
        shared_size_.store(shared_.size(), std::memory_order_relaxed);
    }
    if (batch.size() >= count_) {
        condition_.notify_all();
    } else {
        for (std::size_t i = 0; i < batch.size(); ++i) condition_.notify_one();
    }
}

bool WorkStealingPool::take_own(Local& own, detail::Task& task) {
    // Only the owner adds tasks, so 0 here means empty.
    if (own.size.load(std::memory_order_relaxed) == 0) return false;
    bool waiters = false;
    bool taken = false;
    {
        std::lock_guard<std::mutex> lock(own.mutex);
        waiters = own.waiters.load(std::memory_order_relaxed) != 0;
        if (!own.tasks.empty()) {  // else stolen meanwhile
            task = std::move(own.tasks.back());
            own.tasks.pop_back();
            own.size.store(own.tasks.size(), std::memory_order_relaxed);
            taken = true;
        }
    }
    if (waiters) wake_waiters();
    return taken;
}

void WorkStealingPool::pop_shared(detail::Task& task) {
    task = std::move(shared_.front());
    shared_.pop_front();
    shared_size_.store(shared_.size(), std::memory_order_relaxed);
}

bool WorkStealingPool::take_shared(Local& own, detail::Task& task) {
    // Only a hint; worker_loop checks again under the lock before sleeping.
    if (shared_size_.load(std::memory_order_relaxed) == 0) {
        announce_results(own);
        return false;
    }
    bool waiters = false;
    bool taken = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        waiters = waiting_ != 0;
        if (!shared_.empty()) {
            pop_shared(task);
            taken = true;
        }
    }
    if (waiters) condition_.notify_all();
    return taken;
}

// Starts at own.victim, the queue the last theft succeeded at.
bool WorkStealingPool::steal(Local& own, detail::Task& task) {
    std::size_t& victim = own.victim;
    for (std::size_t k = 0; k < count_; ++k) {
        Local& other = local_[victim];
        if (other.size.load(std::memory_order_relaxed) != 0) {
            std::lock_guard<std::mutex> lock(other.mutex);
            if (!other.tasks.empty()) {
                task = std::move(other.tasks.front());
                other.tasks.pop_front();
                other.size.store(other.tasks.size(), std::memory_order_relaxed);
                return true;
            }
        }
        victim = victim + 1 == count_ ? 0 : victim + 1;
    }
    return false;
}

bool WorkStealingPool::local_work() const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
        if (local_[i].size.load(std::memory_order_seq_cst) != 0) return true;
    }
    return false;
}

void WorkStealingPool::announce_results(Local& own) {
    // A read-modify-write, not a load: see "Waiting" in the header.
    if (own.waiters.fetch_add(0, std::memory_order_acq_rel) != 0) wake_waiters();
}

void WorkStealingPool::wake_waiters() {
    { std::lock_guard<std::mutex> lock(mutex_); }
    // All of them: only the one concerned knows whose future is ready.
    condition_.notify_all();
}

void WorkStealingPool::help_until(bool (*ready)(const void*), const void* future) {
    // Only for futures that no worker of this pool makes ready.
    constexpr auto kRecheck = std::chrono::milliseconds(10);
    Local& own = *current().local;
    while (!ready(future)) {
        detail::Task task;
        // The own queue first: it most likely holds the task waited for, and
        // running that nests no deeper than a plain recursive call. The
        // shared queue last, as it starts unrelated work.
        bool found = take_own(own, task);
        if (!found) {
            announce_results(own);
            found = steal(own, task) || take_shared(own, task);
        }
        if (found) {
            task();
            continue;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        sleepers_.fetch_add(1, std::memory_order_seq_cst);
        ++waiting_;
        for (std::size_t i = 0; i < count_; ++i) {
            std::lock_guard<std::mutex> local_lock(local_[i].mutex);
            local_[i].waiters.fetch_add(1, std::memory_order_acq_rel);
        }
        const auto work = [&] { return !shared_.empty() || local_work(); };
        condition_.wait_for(lock, kRecheck, [&] { return ready(future) || work(); });
        for (std::size_t i = 0; i < count_; ++i) {
            local_[i].waiters.fetch_sub(1, std::memory_order_relaxed);
        }
        --waiting_;
        sleepers_.fetch_sub(1, std::memory_order_seq_cst);
        // This worker may have received the notify for a new task, but goes
        // back to its own: pass it on.
        const bool pass_on = work();
        lock.unlock();
        if (pass_on) condition_.notify_one();
    }
    // The last task run here may have been waited for by another worker.
    announce_results(own);
}

void WorkStealingPool::worker_loop(Local& own) {
    current() = {this, &own};
    own.victim = static_cast<std::size_t>(&own - local_.get());
    unsigned taken = 0;

    while (true) {
        detail::Task task;
        const bool shared_first = ++taken % kSharedFirstEvery == 0;
        if (!(shared_first && take_shared(own, task)) && !take_own(own, task) &&
            !take_shared(own, task) && !steal(own, task)) {
            std::unique_lock<std::mutex> lock(mutex_);
            sleepers_.fetch_add(1, std::memory_order_seq_cst);
            condition_.wait(lock, [&] {
                return !shared_.empty() || local_work() || finished_ ||
                       (stopping_ && waiting_ == 0 &&
                        sleepers_.load(std::memory_order_relaxed) == count_);
            });
            if (!shared_.empty()) {
                sleepers_.fetch_sub(1, std::memory_order_seq_cst);
                pop_shared(task);
            } else if (local_work()) {
                sleepers_.fetch_sub(1, std::memory_order_seq_cst);
                continue;  // steal it
            } else if (finished_ || (stopping_ && waiting_ == 0 &&
                                     sleepers_.load(std::memory_order_relaxed) == count_)) {
                // All workers are here, so no task runs and none is queued.
                finished_ = true;
                lock.unlock();
                condition_.notify_all();
                return;
            } else {
                sleepers_.fetch_sub(1, std::memory_order_seq_cst);
                continue;  // the task was taken before this check
            }
        }
        // Outside every lock. submit()'s packaged_task captures an exception;
        // post()'s wrapper is noexcept, so there it terminates.
        task();
    }
}

}  // namespace thread_pool
