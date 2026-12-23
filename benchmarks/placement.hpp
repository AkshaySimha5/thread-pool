#pragma once
// Builds a pool at a fixed position within a 64-byte cache line (Stage 15).
//
// On MSVC a pool's throughput depends on that position (Stage 13), and a
// plain local variable gets a different one in each process. Placed<Pool>
// puts every comparison pool where its mutex starts at byte 56 on MSVC, as
// ThreadPool's does since Stage 14, so that pools are compared like for like.
// The pools themselves are unchanged: layout_probe still shows the effect.
#include <cstddef>

#include "baseline_pool.hpp"

namespace bench {

// The pool's start, in bytes past a cache-line boundary. The queue is the
// first member; MSVC's std::queue is 40 bytes (16 + 40 = 56).
template <typename Pool>
inline constexpr std::size_t kPlaceAt = 16;

// RingQueue is 32 bytes (24 + 32 = 56).
template <bool kOutside, bool kCheck, bool kOutOfLine, typename TaskT>
inline constexpr std::size_t kPlaceAt<StepPool<kOutside, kCheck, kOutOfLine, TaskT, RingQueue<TaskT>>> = 24;

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // padded due to alignment specifier: intended
#endif

template <typename Pool, bool kAligned = (alignof(Pool) >= 64)>
struct Placed {
    explicit Placed(std::size_t workers) : pool(workers) {}
    alignas(64) std::byte pad[kPlaceAt<Pool>];
    Pool pool;
};

// ThreadPool places its own members (Stage 14).
template <typename Pool>
struct Placed<Pool, true> {
    explicit Placed(std::size_t workers) : pool(workers) {}
    Pool pool;
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

}  // namespace bench
