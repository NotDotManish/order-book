#pragma once

// Bounded single-producer, single-consumer lock-free queue (ring buffer).
//
// Exactly one thread may call try_push and exactly one (other) thread may call
// try_pop. Both are wait-free: a fixed number of steps, no locks, no retries.
//
// Indices. head_ (next slot to pop) and tail_ (next slot to push) are 64-bit
// counters that only increase; the slot is `index & mask_`. The queue holds
// tail_ - head_ items: empty when equal, full when the difference is capacity.
// All capacity slots are usable, and wrap-around is just the mask.
//
// Memory ordering (each release store pairs with the other thread's acquire
// load of the same index):
//
//   producer                                consumer
//   --------                                --------
//   write slot[t]                           h == cached tail? reload tail_ (acquire)
//   tail_.store(t + 1, release) ──────────► sees t + 1, so also sees slot[t]
//                                           read slot[h]
//   cached head full? reload head_ (acquire) ◄── head_.store(h + 1, release)
//   sees h + 1, so the read of slot[h] is finished: safe to overwrite it
//
// Each thread loads its own index relaxed: it is the only writer.
//
// Cache layout: the producer's fields, the consumer's fields and the buffer
// each start on their own cache line, and the buffer is padded at both ends.
// Each side also keeps a private copy of the other side's index and reloads it
// only when the queue looks full (producer) or empty (consumer), so in steady
// state the two cores do not pass the index lines back and forth on every call.

#include "lob/platform.hpp"

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace lob {

template <typename T>
struct SpscQueueTestPeer; // test-only access to the indices (tests/spsc_queue_test.cpp)

template <typename T>
class SpscQueue {
    static_assert(std::is_trivially_copyable_v<T>, "SpscQueue copies items with plain assignment");
    static_assert(std::is_default_constructible_v<T>);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

public:
    // Capacity is rounded up to a power of two (minimum 2).
    explicit SpscQueue(std::size_t min_capacity)
        : capacity_(round_up(min_capacity)), mask_(capacity_ - 1),
          slots_(std::make_unique<T[]>(capacity_ + 2 * kPadSlots)) {}

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    // Producer thread only. False if the queue is full (nothing written).
    [[nodiscard]] bool try_push(const T& item) noexcept {
        const std::uint64_t t = tail_.load(std::memory_order_relaxed); // only we write tail_
        if (t - cached_head_ == capacity_) {
            // Looks full: refresh our copy of head_. Acquire pairs with the
            // consumer's release in try_pop, so its read of the slot we are
            // about to overwrite has finished.
            cached_head_ = head_.load(std::memory_order_acquire);
            if (t - cached_head_ == capacity_) {
                return false;
            }
        }
        slot(t) = item;
        // Release: the slot write above becomes visible before the new tail.
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread only. False if the queue is empty (`out` untouched).
    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::uint64_t h = head_.load(std::memory_order_relaxed); // only we write head_
        if (h == cached_tail_) {
            // Looks empty: refresh our copy of tail_. Acquire pairs with the
            // producer's release in try_push, so the slot contents are visible.
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (h == cached_tail_) {
                return false;
            }
        }
        out = slot(h);
        // Release: our read of the slot completes before the producer can see
        // it free and overwrite it.
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // Approximate when the other thread is active; exact when it is idle.
    // head_ is read first: tail_ only grows, so tail >= head and the result
    // never underflows. Clamped because tail_ may have moved on meanwhile.
    [[nodiscard]] std::size_t size() const noexcept {
        const std::uint64_t h = head_.load(std::memory_order_acquire);
        const std::uint64_t t = tail_.load(std::memory_order_acquire);
        const std::uint64_t n = t - h;
        return n > capacity_ ? capacity_ : static_cast<std::size_t>(n);
    }
    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

private:
    friend struct SpscQueueTestPeer<T>;

    // Slots of padding before and after the buffer, so slot 0 and the last slot
    // never share a cache line with other heap data.
    static constexpr std::size_t kPadSlots = (kCacheLine + sizeof(T) - 1) / sizeof(T);

    static std::size_t round_up(std::size_t n) {
        if (n > (std::size_t{1} << 62)) {
            throw std::length_error("SpscQueue capacity too large");
        }
        return std::bit_ceil(n < 2 ? std::size_t{2} : n);
    }
    T& slot(std::uint64_t i) noexcept { return slots_[kPadSlots + (i & mask_)]; }

    // Read-only after construction: shared by both threads without contention.
    const std::size_t capacity_;
    const std::size_t mask_;
    const std::unique_ptr<T[]> slots_;

    // Producer's cache line: written only by the producer (tail_ is read by the consumer).
    alignas(kCacheLine) std::atomic<std::uint64_t> tail_{0};
    std::uint64_t cached_head_ = 0;

    // Consumer's cache line: written only by the consumer (head_ is read by the producer).
    alignas(kCacheLine) std::atomic<std::uint64_t> head_{0};
    std::uint64_t cached_tail_ = 0;
    // The class is aligned to kCacheLine, so its size is a multiple of it and
    // whatever follows the object cannot share the consumer's line.
};

} // namespace lob
