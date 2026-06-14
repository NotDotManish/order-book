// M4.3/M4.4: SpscQueue tests. Single-thread semantics (against a std::deque
// model), full/empty boundaries, index overflow, and two-thread stress tests
// that check every item's order and contents. The two-thread tests are the
// ones that matter under the tsan preset.

#include "lob/spsc_queue.hpp"
#include "lob/types.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <limits>
#include <random>
#include <string>
#include <thread>

namespace lob {

// Test-only: start the indices anywhere (e.g. just below 2^64).
template <typename T>
struct SpscQueueTestPeer {
    static void set_indices(SpscQueue<T>& q, std::uint64_t i) {
        q.head_.store(i, std::memory_order_relaxed);
        q.tail_.store(i, std::memory_order_relaxed);
        q.cached_head_ = i;
        q.cached_tail_ = i;
    }
};

namespace {

TEST(SpscQueue, CapacityRoundsUpToPowerOfTwo) {
    EXPECT_EQ(SpscQueue<int>(0).capacity(), 2u);
    EXPECT_EQ(SpscQueue<int>(2).capacity(), 2u);
    EXPECT_EQ(SpscQueue<int>(3).capacity(), 4u);
    EXPECT_EQ(SpscQueue<int>(1000).capacity(), 1024u);
    EXPECT_EQ(SpscQueue<int>(1024).capacity(), 1024u);
}

TEST(SpscQueue, IndicesLiveOnSeparateCacheLines) {
    EXPECT_EQ(alignof(SpscQueue<OrderMsg>), kCacheLine);
    EXPECT_EQ(sizeof(SpscQueue<OrderMsg>) % kCacheLine, 0u);
    EXPECT_GE(sizeof(SpscQueue<OrderMsg>), 3 * kCacheLine); // shared, producer, consumer lines
}

TEST(SpscQueue, PushThenPopIsFifo) {
    SpscQueue<OrderMsg> q(4);
    OrderMsg out{};
    EXPECT_TRUE(q.empty());
    EXPECT_FALSE(q.try_pop(out));
    for (OrderId id = 1; id <= 4; ++id) {
        EXPECT_TRUE(q.try_push(OrderMsg::limit(id, Side::Buy, 100, 1)));
    }
    EXPECT_FALSE(q.try_push(OrderMsg::limit(5, Side::Buy, 100, 1))); // full: all 4 slots usable
    EXPECT_EQ(q.size(), 4u);
    for (OrderId id = 1; id <= 4; ++id) {
        ASSERT_TRUE(q.try_pop(out));
        EXPECT_EQ(out.id, id);
    }
    EXPECT_FALSE(q.try_pop(out));
    EXPECT_TRUE(q.empty());
}

// ---------------------------------------------------------------------------
// Single thread
// ---------------------------------------------------------------------------

TEST(SpscQueue, FailedPushWritesNothingAndFailedPopLeavesOutputUntouched) {
    SpscQueue<int> q(2);
    ASSERT_TRUE(q.try_push(10));
    ASSERT_TRUE(q.try_push(20));
    EXPECT_FALSE(q.try_push(30)); // must not overwrite slot of 10
    EXPECT_FALSE(q.try_push(40));
    int out = -1;
    ASSERT_TRUE(q.try_pop(out));
    EXPECT_EQ(out, 10);
    EXPECT_TRUE(q.try_push(50)); // one slot free again
    EXPECT_FALSE(q.try_push(60));
    ASSERT_TRUE(q.try_pop(out));
    EXPECT_EQ(out, 20);
    ASSERT_TRUE(q.try_pop(out));
    EXPECT_EQ(out, 50);
    out = -7;
    EXPECT_FALSE(q.try_pop(out));
    EXPECT_EQ(out, -7);
}

TEST(SpscQueue, FillAndDrainRepeatedlyWrapsAround) {
    SpscQueue<std::uint64_t> q(8);
    std::uint64_t next_in = 0, next_out = 0;
    for (int round = 0; round < 1000; ++round) {
        while (q.try_push(next_in)) {
            ++next_in;
        }
        ASSERT_EQ(q.size(), 8u);
        std::uint64_t v = 0;
        while (q.try_pop(v)) {
            ASSERT_EQ(v, next_out++);
        }
        ASSERT_TRUE(q.empty());
    }
    EXPECT_EQ(next_in, 8000u);
    EXPECT_EQ(next_out, 8000u);
}

// Random interleaving of pushes and pops, checked against std::deque after
// every operation (result, value and size).
TEST(SpscQueue, MatchesDequeModelOnRandomOperations) {
    for (const std::size_t cap : {2u, 4u, 64u}) {
        SCOPED_TRACE("capacity " + std::to_string(cap));
        SpscQueue<std::uint32_t> q(cap);
        std::deque<std::uint32_t> model;
        std::mt19937_64 rng(cap);
        std::uint32_t next = 0;
        for (int i = 0; i < 200'000; ++i) {
            // Drift between mostly-pushing and mostly-popping phases so the
            // queue visits both full and empty many times.
            const bool push_phase = (i / 500) % 2 == 0;
            const bool push = rng() % 100 < (push_phase ? 70u : 30u);
            if (push) {
                const bool ok = q.try_push(next);
                ASSERT_EQ(ok, model.size() < cap);
                if (ok) {
                    model.push_back(next);
                }
                ++next;
            } else {
                std::uint32_t v = 0;
                const bool ok = q.try_pop(v);
                ASSERT_EQ(ok, !model.empty());
                if (ok) {
                    ASSERT_EQ(v, model.front());
                    model.pop_front();
                }
            }
            ASSERT_EQ(q.size(), model.size());
        }
    }
}

// The indices are free-running uint64 counters. Start them just below 2^64:
// tail - head and the slot mask must stay correct across the overflow.
TEST(SpscQueue, IndexOverflowIsHarmless) {
    SpscQueue<int> q(4);
    SpscQueueTestPeer<int>::set_indices(q, std::numeric_limits<std::uint64_t>::max() - 5);
    int next_in = 0, next_out = 0;
    for (int round = 0; round < 10; ++round) { // 40 pushes: crosses 2^64 in round 2
        for (int k = 0; k < 4; ++k) {
            ASSERT_TRUE(q.try_push(next_in++));
        }
        ASSERT_FALSE(q.try_push(-1));
        ASSERT_EQ(q.size(), 4u);
        int v = 0;
        for (int k = 0; k < 4; ++k) {
            ASSERT_TRUE(q.try_pop(v));
            ASSERT_EQ(v, next_out++);
        }
        ASSERT_FALSE(q.try_pop(v));
        ASSERT_EQ(q.size(), 0u);
    }
}

TEST(SpscQueue, ItemLargerThanACacheLine) {
    struct Big {
        std::array<std::uint64_t, 40> words; // 320 bytes
    };
    SpscQueue<Big> q(4);
    for (std::uint64_t round = 0; round < 10; ++round) {
        for (std::uint64_t k = 0; k < 3; ++k) {
            Big b{};
            b.words.fill(round * 10 + k);
            ASSERT_TRUE(q.try_push(b));
        }
        for (std::uint64_t k = 0; k < 3; ++k) {
            Big b{};
            ASSERT_TRUE(q.try_pop(b));
            for (const std::uint64_t w : b.words) {
                ASSERT_EQ(w, round * 10 + k);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Two threads
// ---------------------------------------------------------------------------

// Every field of message i is a function of i, so a torn, stale or reordered
// read shows up as a mismatch, not just a wrong count.
OrderMsg make_msg(std::uint64_t i) {
    return OrderMsg::limit(i, i % 2 == 0 ? Side::Buy : Side::Sell, static_cast<Price>(i * 7 + 1),
                           static_cast<Qty>(i % 1000 + 1), static_cast<Timestamp>(~i));
}

bool same_msg(const OrderMsg& a, const OrderMsg& b) {
    return a.id == b.id && a.side == b.side && a.type == b.type && a.price == b.price &&
           a.qty == b.qty && a.ts == b.ts;
}

// Pushes n messages from a producer thread while this thread pops and checks
// them. `jitter`: both sides randomly pause (yield) in bursts, to vary the
// interleavings. Returns the number of mismatches (0 expected).
std::uint64_t stress(std::size_t capacity, std::uint64_t n, bool jitter) {
    SpscQueue<OrderMsg> q(capacity);
    std::atomic<bool> producer_saw_oversize{false};

    std::thread producer([&] {
        std::mt19937_64 rng(1);
        for (std::uint64_t i = 0; i < n; ++i) {
            const OrderMsg m = make_msg(i);
            while (!q.try_push(m)) {
                std::this_thread::yield();
            }
            if (q.size() > q.capacity()) {
                producer_saw_oversize.store(true, std::memory_order_relaxed);
            }
            if (jitter && rng() % 64 == 0) {
                std::this_thread::yield();
            }
        }
    });

    std::mt19937_64 rng(2);
    std::uint64_t bad = 0;
    OrderMsg out{};
    for (std::uint64_t i = 0; i < n; ++i) {
        while (!q.try_pop(out)) {
            std::this_thread::yield();
        }
        bad += same_msg(out, make_msg(i)) ? 0 : 1;
        bad += q.size() > q.capacity() ? 1 : 0;
        if (jitter && rng() % 64 == 0) {
            std::this_thread::yield();
        }
    }
    producer.join();
    bad += producer_saw_oversize.load() ? 1 : 0;
    bad += q.empty() ? 0 : 1;
    return bad;
}

// Larger under optimised builds; TSan and debug runs are much slower per op.
#if defined(__SANITIZE_THREAD__) // GCC
#define LOB_TSAN 1
#elif defined(__has_feature)     // Clang
#if __has_feature(thread_sanitizer)
#define LOB_TSAN 1
#endif
#endif
#if defined(NDEBUG) && !defined(LOB_TSAN)
constexpr std::uint64_t kStressMessages = 2'000'000;
#else
constexpr std::uint64_t kStressMessages = 200'000;
#endif

class SpscStress : public ::testing::TestWithParam<std::size_t> {};

TEST_P(SpscStress, EveryMessageArrivesOnceInOrderAndIntact) {
    EXPECT_EQ(stress(GetParam(), kStressMessages, /*jitter=*/false), 0u);
}

TEST_P(SpscStress, WithRandomPausesOnBothSides) {
    EXPECT_EQ(stress(GetParam(), kStressMessages, /*jitter=*/true), 0u);
}

INSTANTIATE_TEST_SUITE_P(Capacities, SpscStress, ::testing::Values(2, 16, 1024),
                         [](const auto& info) { return "cap" + std::to_string(info.param); });

} // namespace
} // namespace lob
