cmake_minimum_required(VERSION 3.20)

project(thread_pool LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(THREAD_POOL_BUILD_TESTS "Build tests" ON)
option(THREAD_POOL_BUILD_BENCHMARKS "Build benchmarks (downloads Google Benchmark)" OFF)
option(THREAD_POOL_BUILD_LIBRARY_BENCHMARK
  "With the benchmarks: also compare with oneTBB, Taskflow, BS::thread_pool and Asio (downloads them)" OFF)
set(THREAD_POOL_SANITIZE "" CACHE STRING "Sanitizer: thread, address, or undefined (empty = none)")

find_package(Threads REQUIRED)

# The pool is a library; the example and tests link against it.
add_library(thread_pool STATIC src/thread_pool.cpp src/work_stealing_pool.cpp)
# Clang + GCC-built libstdc++ on MinGW-w64: libstdc++ defines the TLS
# variables behind std::call_once (std::__once_call / __once_callable) with
# emulated TLS, while clang defaults to native Windows TLS, so anything that
# uses <future> fails to link. -femulated-tls makes clang reference the
# emulated names. Turn off if you use clang with libc++ instead.
if (WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
    AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
  option(THREAD_POOL_CLANG_EMULATED_TLS "Use -femulated-tls (clang + MinGW libstdc++)" ON)
  if (THREAD_POOL_CLANG_EMULATED_TLS)
    target_compile_options(thread_pool PUBLIC -femulated-tls)
  endif()
endif()
target_include_directories(thread_pool PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(thread_pool PUBLIC Threads::Threads)

add_executable(rooster examples/main.cpp)
target_link_libraries(rooster PRIVATE thread_pool)

if (THREAD_POOL_BUILD_TESTS)
  enable_testing()
  add_executable(task_test tests/task_test.cpp)
  target_link_libraries(task_test PRIVATE thread_pool)
  add_test(NAME task_test COMMAND task_test)
  set_tests_properties(task_test PROPERTIES TIMEOUT 60)

  add_executable(thread_pool_test tests/thread_pool_test.cpp)
  target_link_libraries(thread_pool_test PRIVATE thread_pool)
  add_test(NAME thread_pool_test COMMAND thread_pool_test)
  # Known libstdc++ exception_ptr false positive under TSan; see tsan.supp.
  set_tests_properties(thread_pool_test PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "TSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tsan.supp")

  add_executable(post_batch_test tests/post_batch_test.cpp)
  target_link_libraries(post_batch_test PRIVATE thread_pool)
  add_test(NAME post_batch_test COMMAND post_batch_test)
  set_tests_properties(post_batch_test PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "TSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tsan.supp")

  # post(): an exception escaping a posted task must call std::terminate.
  # Separate process, because terminate ends it (the test's handler exits 0).
  add_executable(post_terminate_test tests/post_terminate_test.cpp)
  target_link_libraries(post_terminate_test PRIVATE thread_pool)
  add_test(NAME post_terminate_test COMMAND post_terminate_test)
  # The same for post_batch().
  add_test(NAME post_batch_terminate_test COMMAND post_terminate_test batch)
  set_tests_properties(post_terminate_test post_batch_terminate_test PROPERTIES TIMEOUT 60)

  # WorkStealingPool: the same three programs built for it, plus its own test.
  foreach(t thread_pool_test post_batch_test post_terminate_test)
    add_executable(stealing_${t} tests/${t}.cpp)
    target_compile_definitions(stealing_${t} PRIVATE TEST_POOL=WorkStealingPool)
    target_link_libraries(stealing_${t} PRIVATE thread_pool)
    add_test(NAME stealing_${t} COMMAND stealing_${t})
  endforeach()
  add_test(NAME stealing_post_batch_terminate_test COMMAND stealing_post_terminate_test batch)
  add_executable(work_stealing_pool_test tests/work_stealing_pool_test.cpp)
  target_link_libraries(work_stealing_pool_test PRIVATE thread_pool)
  add_test(NAME work_stealing_pool_test COMMAND work_stealing_pool_test)
  set_tests_properties(stealing_thread_pool_test stealing_post_batch_test work_stealing_pool_test PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "TSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tsan.supp")
  # Many rounds of sleeping and waking, and far slower under a sanitizer.
  set_tests_properties(work_stealing_pool_test PROPERTIES TIMEOUT 300)
  set_tests_properties(stealing_post_terminate_test stealing_post_batch_terminate_test PROPERTIES TIMEOUT 60)
endif()

set(_targets thread_pool rooster)
if (THREAD_POOL_BUILD_TESTS)
  list(APPEND _targets task_test thread_pool_test post_batch_test post_terminate_test
    stealing_thread_pool_test stealing_post_batch_test stealing_post_terminate_test
    work_stealing_pool_test)
endif()

foreach(t IN LISTS _targets)
  if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${t} PRIVATE -pedantic-errors -Wall -Wextra -Wconversion -Wsign-conversion)
    if (THREAD_POOL_SANITIZE)
      target_compile_options(${t} PUBLIC -fsanitize=${THREAD_POOL_SANITIZE} -g)
      target_link_options(${t} PUBLIC -fsanitize=${THREAD_POOL_SANITIZE})
    endif()
  elseif (CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(${t} PRIVATE /permissive- /W4)
  endif()
endforeach()

if (THREAD_POOL_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()