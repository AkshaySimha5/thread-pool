#pragma once
// thread_pool::detail::Task as it was before Stage 10: every callable on the
// heap, behind a virtual Concept / Model<F> pair. Kept so that benchmarks
// can measure the small-buffer Task against it in the same run.
#include <concepts>
#include <memory>
#include <type_traits>
#include <utility>

namespace bench {

class HeapTask {
public:
    HeapTask() noexcept = default;

    template <typename F>
        requires(!std::same_as<std::decay_t<F>, HeapTask> &&
                 std::invocable<std::decay_t<F>&>)
    explicit HeapTask(F&& f)
        : impl_(std::make_unique<Model<std::decay_t<F>>>(std::forward<F>(f))) {}

    HeapTask(HeapTask&&) noexcept = default;
    HeapTask& operator=(HeapTask&&) noexcept = default;
    HeapTask(const HeapTask&) = delete;
    HeapTask& operator=(const HeapTask&) = delete;
    ~HeapTask() = default;

    void operator()() { impl_->run(); }
    explicit operator bool() const noexcept { return impl_ != nullptr; }

private:
    struct Concept {
        virtual ~Concept() = default;
        virtual void run() = 0;
    };

    template <typename F>
    struct Model final : Concept {
        template <typename U>
        explicit Model(U&& u) : fn(std::forward<U>(u)) {}
        void run() override { fn(); }
        F fn;
    };

    std::unique_ptr<Concept> impl_;
};

}  // namespace bench
