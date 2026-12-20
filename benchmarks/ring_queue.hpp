#pragma once
// A FIFO queue on one circular array that doubles when full and never
// shrinks (Stage 12). Once it has grown to the deepest queue a run reaches,
// push() and pop() only move an element into or out of a slot: no memory
// is allocated or freed, unlike std::deque, which allocates and frees a
// block as the queue fills and empties.
//
// The subset of std::queue that the pools use: empty, front, push, pop.
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace bench {

template <typename T>
class RingQueue {
    static_assert(std::is_nothrow_move_constructible_v<T>, "grow() relocates by move");

public:
    RingQueue() = default;
    ~RingQueue() {
        while (!empty()) pop();
        if (data_ != nullptr) std::allocator<T>{}.deallocate(data_, capacity_);
    }
    RingQueue(const RingQueue&) = delete;
    RingQueue& operator=(const RingQueue&) = delete;

    bool empty() const noexcept { return size_ == 0; }
    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return capacity_; }

    T& front() noexcept { return data_[head_]; }

    void push(T&& value) {
        if (size_ == capacity_) grow();
        std::construct_at(data_ + slot(size_), std::move(value));
        ++size_;
    }

    void pop() noexcept {
        std::destroy_at(data_ + head_);
        head_ = slot(1);
        --size_;
    }

private:
    // capacity_ is a power of two, so the wrap-around is a mask.
    std::size_t slot(std::size_t offset) const noexcept { return (head_ + offset) & (capacity_ - 1); }

    void grow() {
        const std::size_t new_capacity = capacity_ == 0 ? kInitialCapacity : capacity_ * 2;
        T* fresh = std::allocator<T>{}.allocate(new_capacity);
        for (std::size_t i = 0; i < size_; ++i) {
            T* old = data_ + slot(i);
            std::construct_at(fresh + i, std::move(*old));
            std::destroy_at(old);
        }
        if (data_ != nullptr) std::allocator<T>{}.deallocate(data_, capacity_);
        data_ = fresh;
        capacity_ = new_capacity;
        head_ = 0;
    }

    static constexpr std::size_t kInitialCapacity = 64;

    T* data_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t head_ = 0;
    std::size_t size_ = 0;
};

}  // namespace bench
