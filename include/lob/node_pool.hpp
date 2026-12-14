#pragma once

// Pooled allocation for the order book's container nodes (M4.8).
//
// Profiling (M4.7) showed ~49% of engine time in operator new/delete: every
// resting order is two heap nodes (its std::list node in a price level and its
// unordered_map node in the ID index), and a new price level is a std::map
// node. These are all small, fixed-size, and allocated and freed constantly.
//
// NodeArena keeps one free list per 16-byte size class. Allocating pops the
// head of the free list (or bumps a pointer through the current chunk);
// freeing pushes the block back. Both are a few instructions, no locks, no
// system calls, and the most recently freed block (likely still in cache) is
// reused first. Memory is obtained from the system in 64 KiB chunks and kept
// until the arena is destroyed, so the arena's footprint is the book's peak.
//
// PoolAllocator<T> is a standard allocator over an arena. Single objects
// (n == 1, the container nodes) come from the arena; arrays (e.g. the hash
// table's bucket array), objects larger than kMaxBlock, and allocators with no
// arena fall back to operator new.
//
// Not thread-safe: one arena belongs to one book, which is only touched by the
// matching thread.
//
// Under AddressSanitizer, free blocks are poisoned, so a use-after-free of a
// pooled node is still reported even though the memory is never returned to
// the system.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define LOB_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define LOB_ASAN 1
#endif
#endif
#ifdef LOB_ASAN
#include <sanitizer/asan_interface.h>
#define LOB_POISON(p, n) ASAN_POISON_MEMORY_REGION((p), (n))
#define LOB_UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION((p), (n))
#else
#define LOB_POISON(p, n) ((void)(p), (void)(n))
#define LOB_UNPOISON(p, n) ((void)(p), (void)(n))
#endif

namespace lob {

class NodeArena {
public:
    static constexpr std::size_t kGranule =
        16; // block sizes are multiples of this, and so is alignment
    static constexpr std::size_t kMaxBlock = 512; // larger requests are not pooled
    static constexpr std::size_t kChunkBytes = 64 * 1024;

    NodeArena() = default;
    NodeArena(const NodeArena&) = delete;
    NodeArena& operator=(const NodeArena&) = delete;
    ~NodeArena();

    // A block of at least `bytes` (1..kMaxBlock), aligned to kGranule.
    [[nodiscard]] void* allocate(std::size_t bytes) {
        Pool& p = pools_[class_of(bytes)];
        if (p.free != nullptr) {
            FreeBlock* b = p.free;
            LOB_UNPOISON(b, block_size(bytes));
            p.free = b->next;
            return b;
        }
        if (p.bump != p.end) {
            std::byte* b = p.bump;
            p.bump += block_size(bytes);
            LOB_UNPOISON(b, block_size(bytes));
            return b;
        }
        return refill(p, block_size(bytes));
    }

    // Return a block from allocate(bytes) with the same `bytes`.
    void deallocate(void* ptr, std::size_t bytes) noexcept {
        Pool& p = pools_[class_of(bytes)];
        auto* b = static_cast<FreeBlock*>(ptr);
        b->next = p.free;
        p.free = b;
        LOB_POISON(b, block_size(bytes));
    }

    // Bytes obtained from the system so far (never shrinks).
    [[nodiscard]] std::size_t bytes_reserved() const noexcept {
        return chunks_.size() * kChunkBytes;
    }

    [[nodiscard]] static constexpr std::size_t block_size(std::size_t bytes) noexcept {
        return (bytes + kGranule - 1) / kGranule * kGranule;
    }

private:
    struct FreeBlock {
        FreeBlock* next;
    };
    struct Pool {
        FreeBlock* free = nullptr; // LIFO list of returned blocks
        std::byte* bump = nullptr; // next never-used block in the current chunk
        std::byte* end = nullptr;
    };

    static constexpr std::size_t class_of(std::size_t bytes) noexcept {
        return (bytes - 1) / kGranule;
    }
    void* refill(Pool& p, std::size_t block); // new chunk, then allocate from it

    std::array<Pool, kMaxBlock / kGranule> pools_{};
    std::vector<std::byte*> chunks_;
};

template <class T>
class PoolAllocator {
public:
    using value_type = T;
    // Containers move and swap their allocators along with their nodes.
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;
    using is_always_equal = std::false_type;

    PoolAllocator() noexcept = default; // no arena: plain operator new/delete
    explicit PoolAllocator(NodeArena* arena) noexcept : arena_(arena) {}
    template <class U>
    PoolAllocator(const PoolAllocator<U>& other) noexcept
        : arena_(other.arena()) {} // NOLINT: rebind

    [[nodiscard]] T* allocate(std::size_t n) {
        if (pooled(n)) {
            return static_cast<T*>(arena_->allocate(sizeof(T)));
        }
        return static_cast<T*>(::operator new(n * sizeof(T)));
    }
    void deallocate(T* p, std::size_t n) noexcept {
        if (pooled(n)) {
            arena_->deallocate(p, sizeof(T));
        } else {
            ::operator delete(p);
        }
    }

    [[nodiscard]] NodeArena* arena() const noexcept { return arena_; }

    template <class U>
    friend bool operator==(const PoolAllocator& a, const PoolAllocator<U>& b) noexcept {
        return a.arena() == b.arena();
    }

private:
    static constexpr bool kPoolable =
        sizeof(T) <= NodeArena::kMaxBlock && alignof(T) <= NodeArena::kGranule;
    [[nodiscard]] bool pooled(std::size_t n) const noexcept {
        return kPoolable && n == 1 && arena_ != nullptr;
    }

    NodeArena* arena_ = nullptr;
};

} // namespace lob
