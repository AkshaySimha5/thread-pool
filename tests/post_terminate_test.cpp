// post() has no future, so an exception escaping a posted task must call
// std::terminate (like std::thread). This runs in its own process because
// terminate ends it: the handler below exits with 0, and reaching the end
// of main means terminate was NOT called, which is a failure.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <thread>

#include "thread_pool/thread_pool.hpp"

namespace {

[[noreturn]] void on_terminate() {
    std::fputs("std::terminate called, as expected\n", stdout);
    std::fflush(stdout);
    std::_Exit(0);
}

}  // namespace

int main() {
    std::set_terminate(on_terminate);
    thread_pool::ThreadPool pool(1);
    // MSVC keeps the terminate handler per thread, so install it on the
    // (only) worker too. Tasks run in order on one worker.
    pool.post([] { std::set_terminate(on_terminate); });
    pool.post([] { throw std::runtime_error("escapes a posted task"); });

    std::this_thread::sleep_for(std::chrono::seconds(10));
    std::fputs("FAIL: std::terminate was not called\n", stderr);
    return 1;
}
