// M4.3: basic SpscQueue checks. The full suite (wrap-around, full/empty
// boundaries, two-thread stress under TSan) is M4.4.

#include "lob/spsc_queue.hpp"
#include "lob/types.hpp"

#include <gtest/gtest.h>

namespace lob {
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

} // namespace
} // namespace lob
