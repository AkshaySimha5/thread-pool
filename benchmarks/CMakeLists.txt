include(FetchContent)

# Keep the benchmark library lean: no tests, no install rules.
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
# Google Benchmark builds itself with -Werror by default; a newer compiler
# (e.g. on a CI runner) could then fail on a harmless warning in its code.
set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
  benchmark
  GIT_REPOSITORY https://github.com/google/benchmark.git
  GIT_TAG        v1.9.1
)
FetchContent_MakeAvailable(benchmark)

# Google Benchmark also compiles itself with -pedantic-errors (independent of
# the -Werror option above). Newer Clang reports the __COUNTER__ check in
# benchmark.h as a C2y extension, which -pedantic-errors turns into an error.
# Silence that one warning for the library's own targets only, and only on
# compilers that know it (GCC and MSVC do not).
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag(-Wc2y-extensions THREAD_POOL_HAVE_WC2Y_EXTENSIONS)
if (THREAD_POOL_HAVE_WC2Y_EXTENSIONS)
  foreach(t IN ITEMS benchmark benchmark_main)
    if (TARGET ${t})
      target_compile_options(${t} PRIVATE -Wno-c2y-extensions)
    endif()
  endforeach()
endif()

add_executable(micro_bench micro_bench.cpp)
target_link_libraries(micro_bench PRIVATE thread_pool benchmark::benchmark)

# Stage 13: throughput by the pool's position within a cache line.
add_executable(layout_probe layout_probe.cpp)
target_link_libraries(layout_probe PRIVATE thread_pool)

# Stage 17: how long large batches keep other threads waiting.
add_executable(batch_latency batch_latency.cpp)
target_link_libraries(batch_latency PRIVATE thread_pool)

# Stage 20: a parallel merge sort with WorkStealingPool::wait().
add_executable(sort_bench sort_bench.cpp)
target_link_libraries(sort_bench PRIVATE thread_pool benchmark::benchmark)

set(_bench_targets micro_bench layout_probe batch_latency sort_bench)

# The baseline pools are only useful if they are correct.
if (THREAD_POOL_BUILD_TESTS)
  add_executable(baseline_pool_test baseline_pool_test.cpp)
  target_link_libraries(baseline_pool_test PRIVATE thread_pool)
  add_test(NAME baseline_pool_test COMMAND baseline_pool_test)
  set_tests_properties(baseline_pool_test PROPERTIES
    TIMEOUT 120
    ENVIRONMENT "TSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tsan.supp")
  list(APPEND _bench_targets baseline_pool_test)
endif()

foreach(t IN LISTS _bench_targets)
  if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(${t} PRIVATE -Wall -Wextra -Wconversion -Wsign-conversion)
    # Without optimisation, the many template instances exceed the number of
    # sections an ordinary Windows object file can have ("file too big").
    if (MINGW)
      target_compile_options(${t} PRIVATE -Wa,-mbig-obj)
    endif()
  elseif (CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    target_compile_options(${t} PRIVATE /permissive- /W4)
  endif()
endforeach()