#include "thread_pool/thread_pool.hpp"

#include <stdexcept>

namespace thread_pool {

ThreadPool::ThreadPool(std::size_t thread_count) {
    if (thread_count == 0) {
        throw std::invalid_argument("ThreadPool requires at least one thread");
    }
    // If emplace_back throws part-way, workers_ (declared last) is destroyed
    // first: each started jthread gets a stop request, is woken by its
    // stop_callback, drains nothing (queue is empty) and joins.
    workers_.reserve(thread_count);
    
    for (std::size_t i = 0; i < thread_count; ++i) {
            // jthread passes its own stop_token as the first argument when the
            // callable accepts one.
            workers_.emplace_back([this](std::stop_token st) { worker_loop(st); });
    }
}

ThreadPool::~ThreadPool() { shutdown(); }

void ThreadPool::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;  // from here on, enqueue() rejects new tasks
    }
    // Order matters: stopping_ is set BEFORE stop is requested, so once a
    // worker can observe stop, no new task can be enqueued behind its back.
    // Each request_stop() runs that worker's stop_callback (see worker_loop)
    // on this thread, which wakes the sleepers. mutex_ is not held here, so
    // the callback can take it.
    for (auto& w : workers_) w.request_stop();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
}

void ThreadPool::enqueue_batch(std::vector<detail::Task>& batch) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            throw std::runtime_error("submit on stopped ThreadPool");
        }
        std::size_t added = 0;
        try {
            for (; added < batch.size(); ++added) {
                tasks_.push_back(std::move(batch[added]));
            }
        } catch (...) {
            // Out of memory part-way. Take the tasks back into the batch, so
            // that they are destroyed by the caller, outside the lock: a
            // callable's destructor is user code. Moving a Task cannot throw.
            while (added > 0) {
                batch[--added] = std::move(tasks_.back());
                tasks_.pop_back();
            }
            throw;
        }
    }
    // workers_ never changes size after construction, so reading it here
    // without the lock is safe.
    if (batch.size() >= workers_.size()) {
        condition_.notify_all();
    } else {
        for (std::size_t i = 0; i < batch.size(); ++i) condition_.notify_one();
    }
}

void ThreadPool::worker_loop(std::stop_token st) {
    // A plain condition_variable cannot observe a stop_token, so this worker
    // wakes the sleepers itself when stop is requested. It is registered once
    // per worker, not once per wait (condition_variable_any's stop_token
    // wait registered one on every call; see docs/findings.md).
    //
    // The empty critical section prevents a lost wake-up: a worker that has
    // evaluated the predicate (false) but not yet blocked still HOLDS mutex_,
    // so the callback cannot get past the lock, and therefore cannot notify,
    // until that worker is actually waiting. Without it, the notify could
    // fall between the check and the wait, and shutdown would hang.
    //
    // If stop was already requested (the constructor failed part-way), the
    // callback runs right here, before this thread takes mutex_: harmless.
    std::stop_callback wake(st, [this] {
        { std::lock_guard<std::mutex> lock(mutex_); }
        condition_.notify_all();
    });

    while (true) {
        detail::Task task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait(lock, [&] { return st.stop_requested() || !tasks_.empty(); });
            // Stop requested while tasks remain: the queue is not empty, so
            // keep draining. Empty here means stop was requested and the
            // queue is fully drained: exit.
            if (tasks_.empty()) {
                return;  // `lock` is released before `wake` is destroyed
            }
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }

        // Run outside the lock. submit()'s packaged_task captures an exception;
        // post()'s wrapper is noexcept, so there it terminates.
        task();
    }
}

}  // namespace thread_pool