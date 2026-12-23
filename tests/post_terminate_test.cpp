// post() and post_batch() (run with the argument "batch") have no future, so an exception escaping a posted task must call
// std::terminate (like std::thread). This runs in its own process because
// terminate ends it: the handler below exits with 0, and reaching the end
// of main means terminate was NOT called, which is a failure.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <thread>
#include <vector>

#include "thread_pool/thread_pool.hpp"
#include "thread_pool/work_stealing_pool.hpp"

// Built once per pool: CMake defines TEST_POOL for the second program.
#ifndef TEST_POOL
#define TEST_POOL ThreadPool
#endif

namespace {

[[noreturn]] void on_terminate() {
    std::fputs("std::terminate called, as expected\n", stdout);
    std::fflush(stdout);
    std::_Exit(0);
}

}  // namespace

int main(int argc, char**) {
    std::set_terminate(on_terminate);
    thread_pool::TEST_POOL pool(1);
    // MSVC keeps the terminate handler per thread, so install it on the
    // (only) worker too. Tasks run in order on one worker.
    pool.post([] { std::set_terminate(on_terminate); });
    auto throwing = [] { throw std::runtime_error("escapes a posted task"); };
    if (argc > 1) {
        pool.post_batch(std::vector<decltype(throwing)>(1, throwing));
    } else {
        pool.post(throwing);
    }

    std::this_thread::sleep_for(std::chrono::seconds(10));
    std::fputs("FAIL: std::terminate was not called\n", stderr);
    return 1;
}
