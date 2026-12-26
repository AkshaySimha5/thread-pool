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

# Stage 23: percentiles of round trips and of start delays under load.
add_executable(latency_bench latency_bench.cpp)
target_link_libraries(latency_bench PRIVATE thread_pool)

set(_bench_targets micro_bench layout_probe batch_latency sort_bench latency_bench)

# Stage 21: the pools against established libraries. Off by default; nothing
# else in the project uses these libraries.
if (THREAD_POOL_BUILD_LIBRARY_BENCHMARK)
  # The three header-only libraries: SOURCE_SUBDIR names a directory without a
  # CMakeLists.txt, so they are downloaded and not configured.
  FetchContent_Declare(taskflow
    GIT_REPOSITORY https://github.com/taskflow/taskflow.git
    GIT_TAG v4.1.0
    GIT_SHALLOW ON
    SOURCE_SUBDIR taskflow)
  FetchContent_Declare(bs_thread_pool
    GIT_REPOSITORY https://github.com/bshoshany/thread-pool.git
    GIT_TAG v5.1.0
    GIT_SHALLOW ON
    SOURCE_SUBDIR include)
  FetchContent_Declare(asio
    GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
    GIT_TAG asio-1-40-0
    GIT_SHALLOW ON
    SOURCE_SUBDIR include)
  FetchContent_Declare(onetbb
    GIT_REPOSITORY https://github.com/uxlfoundation/oneTBB.git
    GIT_TAG v2023.3.0
    GIT_SHALLOW ON)
  set(TBB_TEST OFF CACHE BOOL "" FORCE)
  set(TBB_STRICT OFF CACHE BOOL "" FORCE)
  set(TBB_INSTALL OFF CACHE BOOL "" FORCE)
  set(TBBMALLOC_PROXY_BUILD OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(taskflow bs_thread_pool asio onetbb)

  if (MINGW)
    # oneTBB undefines __STRICT_ANSI__ for Clang, which libstdc++ accepts only
    # in GNU mode, and uses a constant that MinGW-w64's headers may lack
    # (value from the Windows SDK's libloaderapi.h).
    foreach(t IN ITEMS tbb tbbmalloc)
      set_target_properties(${t} PROPERTIES CXX_EXTENSIONS ON)
      if (THREAD_POOL_CLANG_EMULATED_TLS)  # see the top-level CMakeLists.txt
        target_compile_options(${t} PRIVATE -femulated-tls)
      endif()
    endforeach()
    # The name oneTBB looks for on Windows. Without it, oneTBB silently uses
    # malloc instead of its own allocator.
    set_target_properties(tbbmalloc PROPERTIES PREFIX "")
    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(LOAD_LIBRARY_SAFE_CURRENT_DIRS windows.h THREAD_POOL_HAVE_SAFE_CURRENT_DIRS)
    if (NOT THREAD_POOL_HAVE_SAFE_CURRENT_DIRS)
      target_compile_definitions(tbb PRIVATE LOAD_LIBRARY_SAFE_CURRENT_DIRS=0x00002000)
    endif()
  endif()

  add_executable(library_bench library_bench.cpp)
  # SYSTEM: no warnings from the libraries' headers.
  target_include_directories(library_bench SYSTEM PRIVATE
    ${taskflow_SOURCE_DIR} ${bs_thread_pool_SOURCE_DIR}/include
    ${asio_SOURCE_DIR}/include ${onetbb_SOURCE_DIR}/include)
  target_compile_definitions(library_bench PRIVATE ASIO_STANDALONE)
  target_link_libraries(library_bench PRIVATE thread_pool benchmark::benchmark TBB::tbb)
  # oneTBB loads its allocator at run time if it finds it.
  add_dependencies(library_bench tbbmalloc)
  if (WIN32)
    # Asio includes the socket headers. 0x0A00: Windows 10. ASIO_HAS_THREADS:
    # with Clang on MinGW-w64, Asio otherwise assumes that there are no
    # threads, and creating a pool throws.
    target_compile_definitions(library_bench PRIVATE _WIN32_WINNT=0x0A00 ASIO_HAS_THREADS=1)
    target_link_libraries(library_bench PRIVATE ws2_32 mswsock)
    add_custom_command(TARGET library_bench POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
      $<TARGET_FILE:tbb> $<TARGET_FILE:tbbmalloc> $<TARGET_FILE_DIR:library_bench>)
  endif()
  list(APPEND _bench_targets library_bench)
endif()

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