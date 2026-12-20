#pragma once

#include <concepts>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

namespace thread_pool::detail {

/**
 * @brief A move-only, type-erased wrapper around any `void()` callable,
 *        with a small inline buffer.
 *
 * Why not std::function<void()>?
 *   std::function requires its target to be CopyConstructible (until
 *   C++23's std::move_only_function). std::packaged_task - which is what
 *   gives submit() its future - is move-only, so it cannot be stored in
 *   a std::function. Task fixes that.
 *
 * Small-buffer storage (since Stage 10):
 *   A callable that fits in kInlineSize bytes, needs no more than
 *   kInlineAlign alignment and has a noexcept move constructor is built
 *   directly inside the Task, so creating the Task allocates nothing.
 *   Anything else is allocated on the heap and the buffer holds the
 *   pointer. 24 bytes holds a packaged_task (16 bytes in libstdc++, 24 in
 *   MSVC's library) and post()'s wrapper around a lambda that captures up
 *   to three pointers or references. sizeof(Task) is 32 on 64-bit targets.
 *
 *   The noexcept-move condition keeps Task's own moves noexcept: moving an
 *   inline callable runs its move constructor, while moving a heap one
 *   only copies the pointer.
 *
 * How the type erasure works:
 *   Task itself is not a template, so a std::queue<Task> can hold tasks
 *   wrapping completely different callable types. For each concrete
 *   callable type F the constructor picks a static table of three
 *   function pointers (invoke, relocate, destroy) written for F and for
 *   where F is stored (inline or heap). Calling through the table is the
 *   "erasure": the Task only knows the table, the callable's real type
 *   lives only inside the functions it points to. This replaces the
 *   earlier virtual Concept / Model<F> pair, which always needed a heap
 *   object to hold its vtable pointer.
 *
 * Cost: one indirect call per run; one heap allocation only for callables
 *   that do not fit (plus whatever the callable itself allocates, such as
 *   a packaged_task's shared state).
 */
class Task {
public:
    static constexpr std::size_t kInlineSize = 3 * sizeof(void*);
    static constexpr std::size_t kInlineAlign = alignof(void*);

    /// True if a callable of type F (after decay) is stored without a heap
    /// allocation. Exposed for tests.
    template <typename F>
    static constexpr bool stores_inline =
        sizeof(std::decay_t<F>) <= kInlineSize &&
        alignof(std::decay_t<F>) <= kInlineAlign &&
        std::is_nothrow_move_constructible_v<std::decay_t<F>>;

    Task() noexcept = default;  // empty: ops_ == nullptr

    // Constrained so that:
    //  - Task(Task&) / Task(const Task&) never hijack the copy/move ctors
    //    (the decay check: a forwarding ctor would otherwise be a better
    //    match for a non-const lvalue Task than the deleted copy ctor)
    //  - only callables invocable as void() are accepted.
    // explicit: no silent conversion of a lambda into a Task.
    template <typename F>
        requires(!std::same_as<std::decay_t<F>, Task> &&
                 std::invocable<std::decay_t<F>&>)
    explicit Task(F&& f) {
        using D = std::decay_t<F>;
        if constexpr (stores_inline<D>) {
            ::new (static_cast<void*>(buffer_)) D(std::forward<F>(f));
            ops_ = &kInlineOps<D>;
        } else {
            // If new or D's constructor throws, ops_ stays null and the
            // destructor does nothing.
            D* heap = new D(std::forward<F>(f));
            ::new (static_cast<void*>(buffer_)) D*(heap);
            ops_ = &kHeapOps<D>;
        }
    }

    Task(Task&& other) noexcept : ops_(other.ops_) {
        if (ops_ != nullptr) {
            ops_->relocate(other.buffer_, buffer_);
            other.ops_ = nullptr;
        }
    }

    Task& operator=(Task&& other) noexcept {
        if (this != &other) {
            reset();
            if (other.ops_ != nullptr) {
                other.ops_->relocate(other.buffer_, buffer_);
                ops_ = other.ops_;
                other.ops_ = nullptr;
            }
        }
        return *this;
    }

    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;

    ~Task() { reset(); }

    /// Invoke the stored callable. Precondition: *this is non-empty.
    void operator()() { ops_->invoke(buffer_); }

    /// True if a callable is stored.
    explicit operator bool() const noexcept { return ops_ != nullptr; }

private:
    struct Ops {
        using InvokeFn = void (*)(void* storage);
        // Move the callable from one buffer into another (raw) buffer and
        // end its lifetime in the first; afterwards `from` holds nothing.
        using RelocateFn = void (*)(void* from, void* to) noexcept;
        using DestroyFn = void (*)(void* storage) noexcept;

        // A constructor rather than aggregate initialisation: MSVC warns
        // (C4268) on constexpr aggregate static members of class templates.
        constexpr Ops(InvokeFn i, RelocateFn r, DestroyFn d) noexcept
            : invoke(i), relocate(r), destroy(d) {}

        InvokeFn invoke;
        RelocateFn relocate;
        DestroyFn destroy;
    };

    template <typename D>
    static D* inline_ptr(void* storage) noexcept {
        return std::launder(static_cast<D*>(storage));
    }
    template <typename D>
    static D*& heap_ptr(void* storage) noexcept {
        return *std::launder(static_cast<D**>(storage));
    }

    // The functions behind each table. The callable's return value, if
    // any, is discarded.
    template <typename D>
    static void invoke_inline(void* s) { (*inline_ptr<D>(s))(); }
    template <typename D>
    static void relocate_inline(void* from, void* to) noexcept {
        D* src = inline_ptr<D>(from);
        ::new (to) D(std::move(*src));
        src->~D();
    }
    template <typename D>
    static void destroy_inline(void* s) noexcept { inline_ptr<D>(s)->~D(); }

    template <typename D>
    static void invoke_heap(void* s) { (*heap_ptr<D>(s))(); }
    template <typename D>
    static void relocate_heap(void* from, void* to) noexcept {
        ::new (to) D*(heap_ptr<D>(from));
    }
    template <typename D>
    static void destroy_heap(void* s) noexcept { delete heap_ptr<D>(s); }

    // One table per callable type and storage kind, shared by all Tasks
    // holding that type.
    template <typename D>
    static constexpr Ops kInlineOps{&invoke_inline<D>, &relocate_inline<D>, &destroy_inline<D>};
    template <typename D>
    static constexpr Ops kHeapOps{&invoke_heap<D>, &relocate_heap<D>, &destroy_heap<D>};

    void reset() noexcept {
        if (ops_ != nullptr) {
            ops_->destroy(buffer_);
            ops_ = nullptr;
        }
    }

    alignas(kInlineAlign) unsigned char buffer_[kInlineSize];
    const Ops* ops_ = nullptr;
};

}  // namespace thread_pool::detail
