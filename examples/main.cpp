#include <future>
#include <iostream>
#include <stdexcept>
#include <syncstream>
#include <thread>
#include <vector>

#include "thread_pool/thread_pool.hpp"

int main() {
    const unsigned hw = std::thread::hardware_concurrency();
    thread_pool::ThreadPool pool(hw != 0 ? hw : 4);

    // Phase 1: tasks that print. Keep their futures and wait for them, so
    // this phase is finished before the next one prints anything.
    // std::osyncstream keeps each line intact between the worker threads.
    std::vector<std::future<void>> printers;
    for (int i = 0; i < 5; ++i) {
        printers.push_back(pool.submit([i] {
            std::osyncstream(std::cout) << "Task " << i << " on thread "
                                        << std::this_thread::get_id() << '\n';
        }));
    }
    for (auto& f : printers) f.get();

    // Phase 2: tasks with arguments and return values.
    std::vector<std::future<int>> squares;
    for (int i = 1; i <= 5; ++i) {
        squares.push_back(pool.submit([](int x) { return x * x; }, i));
    }
    for (auto& f : squares) std::cout << f.get() << ' ';
    std::cout << '\n';

    // Phase 3: exception propagation through the future.
    auto bad = pool.submit([]() -> int { throw std::runtime_error("boom"); });
    try {
        bad.get();
    } catch (const std::exception& e) {
        std::cout << "caught from task: " << e.what() << '\n';
    }
}