// Tests for thread_pool::detail::Task, the small-buffer type-erased callable
// behind ThreadPool's queue: storage choice (inline or heap), object
// lifetimes through moves, move-only callables, empty Tasks and a callable
// whose copy throws. AddressSanitizer in CI checks the same code for leaks
// and invalid accesses.
#include <cstdlib>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

#include "thread_pool/detail/task.hpp"

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  "    \
                      << #cond << "\n";                                    \
            std::exit(1);                                                  \
        }                                                                  \
    } while (0)

using thread_pool::detail::BasicTask;
using thread_pool::detail::Task;
// The smallest buffer: one pointer, 16 bytes in all (benchmarks, Stage 13).
using Task16 = BasicTask<sizeof(void*)>;

namespace {

// Counts live objects, so every construction is matched by a destruction.
struct Counts {
    int live = 0;
    int runs = 0;
    bool throw_on_copy = true;  // read at run time, so the throw is not "always"
};

// Small, nothrow-movable: stored inline.
struct SmallFn {
    Counts* c;
    explicit SmallFn(Counts* counts) : c(counts) { ++c->live; }
    SmallFn(const SmallFn& o) : c(o.c) { ++c->live; }
    SmallFn(SmallFn&& o) noexcept : c(o.c) { ++c->live; }
    SmallFn& operator=(const SmallFn&) = delete;
    SmallFn& operator=(SmallFn&&) = delete;
    ~SmallFn() { --c->live; }
    void operator()() { ++c->runs; }
};

// Too big for the buffer: stored on the heap.
struct BigFn : SmallFn {
    explicit BigFn(Counts* counts) : SmallFn(counts) {}
    char pad[Task::kInlineSize]{};
};

// Fits, but its move constructor may throw: stored on the heap, so that
// Task's own moves stay noexcept.
struct ThrowingMoveFn {
    int* runs;
    ThrowingMoveFn(int* r) : runs(r) {}
    ThrowingMoveFn(const ThrowingMoveFn&) = default;
    ThrowingMoveFn(ThrowingMoveFn&& o) noexcept(false) : runs(o.runs) {}
    void operator()() { ++*runs; }
};

// Small enough, but needs more alignment than the buffer: stored on the
// heap. Two pointers, so the alignment adds no padding.
struct alignas(2 * Task::kInlineAlign) OverAlignedFn {
    int* runs;
    int* unused = nullptr;
    void operator()() { ++*runs; }
};

// Copying throws: a Task built from an lvalue of it must not leak or crash.
struct ThrowOnCopyFn {
    Counts* c;
    explicit ThrowOnCopyFn(Counts* counts) : c(counts) { ++c->live; }
    ThrowOnCopyFn(const ThrowOnCopyFn& o) : c(o.c) {
        if (c->throw_on_copy) throw std::runtime_error("copy");
        ++c->live;
    }
    ThrowOnCopyFn(ThrowOnCopyFn&& o) noexcept : c(o.c) { ++c->live; }
    ThrowOnCopyFn& operator=(const ThrowOnCopyFn&) = delete;
    ThrowOnCopyFn& operator=(ThrowOnCopyFn&&) = delete;
    ~ThrowOnCopyFn() { --c->live; }
    void operator()() { ++c->runs; }
};

// The same, too big for the buffer: the throw happens inside new D(...).
struct ThrowOnCopyBigFn : ThrowOnCopyFn {
    explicit ThrowOnCopyBigFn(Counts* counts) : ThrowOnCopyFn(counts) {}
    ThrowOnCopyBigFn(const ThrowOnCopyBigFn& o) : ThrowOnCopyFn(o) {}
    ThrowOnCopyBigFn(ThrowOnCopyBigFn&& o) noexcept : ThrowOnCopyFn(std::move(o)) {}
    char pad[Task::kInlineSize]{};
};

void storage_choice() {
    static_assert(sizeof(Task) == Task::kInlineSize + sizeof(void*));
    static_assert(std::is_nothrow_move_constructible_v<Task>);
    static_assert(std::is_nothrow_move_assignable_v<Task>);
    static_assert(!std::is_copy_constructible_v<Task>);

    int x = 0;
    [[maybe_unused]] auto one_ref = [&x] { ++x; };
    static_assert(Task::stores_inline<decltype(one_ref)>);
    // submit() stores a packaged_task; it must fit on every toolchain.
    static_assert(Task::stores_inline<std::packaged_task<void()>>);
    static_assert(Task::stores_inline<std::packaged_task<int()>>);
    static_assert(Task::stores_inline<SmallFn>);
    static_assert(!Task::stores_inline<BigFn>);
    static_assert(!Task::stores_inline<ThrowingMoveFn>);
    static_assert(sizeof(OverAlignedFn) <= Task::kInlineSize);
    static_assert(!Task::stores_inline<OverAlignedFn>);
    static_assert(Task::stores_inline<ThrowOnCopyFn>);
    static_assert(!Task::stores_inline<ThrowOnCopyBigFn>);
}

// Construct, move-construct, move-assign (into empty and into occupied),
// run; every object constructed must be destroyed exactly once.
template <typename Fn, typename TaskT = Task>
void lifetimes() {
    Counts c;
    {
        TaskT a{Fn(&c)};
        CHECK(static_cast<bool>(a));
        a();
        CHECK(c.runs == 1);

        TaskT b(std::move(a));
        CHECK(!a);
        CHECK(static_cast<bool>(b));
        b();
        CHECK(c.runs == 2);

        TaskT d;
        d = std::move(b);  // into an empty task
        CHECK(!b);
        d();
        CHECK(c.runs == 3);

        TaskT e{Fn(&c)};
        e = std::move(d);  // into an occupied task: the old callable is destroyed
        CHECK(!d);
        e();
        CHECK(c.runs == 4);
        CHECK(c.live == 1);

        TaskT& alias = e;
        e = std::move(alias);  // self-move leaves it intact
        CHECK(static_cast<bool>(e));
        e();
        CHECK(c.runs == 5);
    }
    CHECK(c.live == 0);
}

void state_kept_between_runs() {
    int seen = 0;
    Task t{[n = 0, &seen]() mutable { seen = ++n; }};
    t();
    t();
    Task u(std::move(t));
    u();
    CHECK(seen == 3);
}

void move_only_callables() {
    int out = 0;
    Task small{[p = std::make_unique<int>(7), &out] { out = *p; }};
    small();
    CHECK(out == 7);

    struct Big {
        std::unique_ptr<int> p;
        char pad[Task::kInlineSize]{};
        int* out;
        void operator()() { *out = *p; }
    };
    static_assert(!Task::stores_inline<Big>);
    Task big{Big{std::make_unique<int>(9), {}, &out}};
    Task moved(std::move(big));
    moved();
    CHECK(out == 9);
}

void heap_only_kinds_run() {
    int runs = 0;
    Task a{ThrowingMoveFn(&runs)};
    Task b{OverAlignedFn{&runs}};
    Task c(std::move(a));
    Task d(std::move(b));
    c();
    d();
    CHECK(runs == 2);
}

void return_value_discarded() {
    int n = 0;
    Task t{[&n] { return ++n; }};
    t();
    CHECK(n == 1);
}

void packaged_task_result() {
    std::packaged_task<int()> pt([] { return 42; });
    auto f = pt.get_future();
    Task t(std::move(pt));
    Task u(std::move(t));
    u();
    CHECK(f.get() == 42);
}

template <typename Fn>
void throwing_copy_leaves_nothing() {
    Counts c;
    {
        Fn fn(&c);
        bool threw = false;
        try {
            Task t(fn);  // lvalue: copies, and the copy throws
        } catch (const std::runtime_error&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(c.live == 1);  // only fn itself
    }
    CHECK(c.live == 0);
}

void empty_task() {
    Task t;
    CHECK(!t);
    Task u(std::move(t));
    CHECK(!u);
    u = Task{};
    CHECK(!u);
}

}  // namespace

// The 16-byte variant: a one-pointer callable inline, anything bigger on
// the heap, through the same lifetime checks.
void other_buffer_size() {
    static_assert(sizeof(Task16) == 2 * sizeof(void*));
    static_assert(Task16::stores_inline<SmallFn>);
    static_assert(!Task16::stores_inline<BigFn>);
    struct TwoPointers {
        int* a;
        int* b;
        void operator()() { ++*a; }
    };
    static_assert(!Task16::stores_inline<TwoPointers>);
    static_assert(Task::stores_inline<TwoPointers>);
    lifetimes<SmallFn, Task16>();
    lifetimes<BigFn, Task16>();
    int runs = 0;
    Task16 t{TwoPointers{&runs, nullptr}};
    t();
    CHECK(runs == 1);
}

int main() {
    storage_choice();
    lifetimes<SmallFn>();
    lifetimes<BigFn>();
    other_buffer_size();
    state_kept_between_runs();
    move_only_callables();
    heap_only_kinds_run();
    return_value_discarded();
    packaged_task_result();
    throwing_copy_leaves_nothing<ThrowOnCopyFn>();     // inline path
    throwing_copy_leaves_nothing<ThrowOnCopyBigFn>();  // heap path
    empty_task();
    std::cout << "all tests passed\n";
}
