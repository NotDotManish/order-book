// M4.8: NodeArena and PoolAllocator, alone and inside the standard containers
// the order book uses. The book itself is covered by every engine test, the
// differential test and the invariant checks, which all run on pooled nodes.

#include "lob/node_pool.hpp"
#include "lob/order_book.hpp"

#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>
#include <list>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lob {
namespace {

TEST(NodeArena, BlocksAreDistinctAlignedAndSpanChunks) {
    NodeArena a;
    std::set<std::uintptr_t> seen;
    constexpr int kN = 10'000; // 48-byte blocks: several 64 KiB chunks
    std::vector<void*> blocks;
    for (int i = 0; i < kN; ++i) {
        void* p = a.allocate(40);
        ASSERT_EQ(reinterpret_cast<std::uintptr_t>(p) % NodeArena::kGranule, 0u);
        ASSERT_TRUE(seen.insert(reinterpret_cast<std::uintptr_t>(p)).second)
            << "block handed out twice";
        std::memset(p, 0xAB, 40); // writable (and not poisoned under ASan)
        blocks.push_back(p);
    }
    EXPECT_GT(a.bytes_reserved(), NodeArena::kChunkBytes);
    for (void* p : blocks) {
        a.deallocate(p, 40);
    }
}

TEST(NodeArena, FreedBlockIsReusedFirst) {
    NodeArena a;
    void* x = a.allocate(24);
    void* y = a.allocate(24);
    a.deallocate(x, 24);
    a.deallocate(y, 24);
    EXPECT_EQ(a.allocate(24), y); // LIFO: most recently freed (warmest) first
    EXPECT_EQ(a.allocate(24), x);
}

TEST(NodeArena, SizeClassesAreSeparate) {
    NodeArena a;
    void* small = a.allocate(16);
    a.deallocate(small, 16);
    void* big = a.allocate(64);
    EXPECT_NE(big, small);           // a 64-byte request never gets a 16-byte block
    EXPECT_EQ(a.allocate(9), small); // 9 rounds up to the 16-byte class
}

TEST(NodeArena, SteadyStateDoesNotGrow) {
    NodeArena a;
    std::vector<void*> live;
    std::size_t after_first = 0;
    for (int round = 0; round < 5; ++round) {
        for (int i = 0; i < 5000; ++i) {
            live.push_back(a.allocate(48));
        }
        for (void* p : live) {
            a.deallocate(p, 48);
        }
        live.clear();
        if (round == 0) {
            after_first = a.bytes_reserved();
        }
        EXPECT_EQ(a.bytes_reserved(), after_first) << "round " << round;
    }
}

TEST(PoolAllocator, EqualityFollowsTheArenaAndSurvivesRebind) {
    NodeArena a, b;
    const PoolAllocator<int> pa(&a), pa2(&a), pb(&b);
    const PoolAllocator<double> rebound(pa);
    EXPECT_TRUE(pa == pa2);
    EXPECT_FALSE(pa == pb);
    EXPECT_TRUE(rebound == pa);
    EXPECT_EQ(rebound.arena(), &a);
    EXPECT_EQ(PoolAllocator<int>().arena(), nullptr);
}

TEST(PoolAllocator, ArraysAndArenalessAllocatorsUseOperatorNew) {
    NodeArena a;
    PoolAllocator<std::uint64_t> alloc(&a);
    std::uint64_t* arr = alloc.allocate(1000); // e.g. a hash bucket array
    arr[999] = 7;
    alloc.deallocate(arr, 1000);
    EXPECT_EQ(a.bytes_reserved(), 0u); // the arena was not touched

    PoolAllocator<std::uint64_t> plain;
    std::uint64_t* one = plain.allocate(1);
    *one = 3;
    plain.deallocate(one, 1);
}

// The three container types the book uses, with many inserts and erases.
TEST(PoolAllocator, WorksInsideStandardContainers) {
    NodeArena arena;
    std::list<int, PoolAllocator<int>> l{PoolAllocator<int>(&arena)};
    std::unordered_map<int, int, std::hash<int>, std::equal_to<int>,
                       PoolAllocator<std::pair<const int, int>>>
        m{PoolAllocator<std::pair<const int, int>>(&arena)};
    std::map<int, int, std::less<int>, PoolAllocator<std::pair<const int, int>>> t{
        std::less<int>{}, PoolAllocator<std::pair<const int, int>>(&arena)};
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < 20'000; ++i) {
            l.push_back(i);
            m.emplace(i, i * 2);
            t.emplace(i, i * 3);
        }
        for (int i = 0; i < 20'000; i += 2) { // erase half, from the middle
            m.erase(i);
            t.erase(i);
        }
        int sum = 0;
        for (const int v : l) {
            sum += v % 7;
        }
        EXPECT_GT(sum, 0);
        EXPECT_EQ(m.size(), 10'000u);
        EXPECT_EQ(t.size(), 10'000u);
        EXPECT_EQ(m.at(1), 2);
        EXPECT_EQ(t.at(19'999), 59'997);
        l.clear();
        m.clear();
        t.clear();
    }
    EXPECT_GT(arena.bytes_reserved(), 0u);
}

TEST(OrderBookPool, ReusesNodesInSteadyStateAndSurvivesMove) {
    OrderBook book;
    const auto cycle = [](OrderBook& b) {
        for (OrderId id = 1; id <= 20'000; ++id) {
            b.add(id, id % 2 ? Side::Buy : Side::Sell,
                  id % 2 ? 1000 - Price(id % 300) : 2000 + Price(id % 300), 5);
        }
        for (OrderId id = 1; id <= 20'000; ++id) {
            ASSERT_TRUE(b.cancel(id).has_value());
        }
    };
    cycle(book);
    const std::size_t peak = book.pool_bytes_reserved();
    EXPECT_GT(peak, 0u);
    cycle(book);
    EXPECT_EQ(book.pool_bytes_reserved(), peak); // same peak: every node came back from the pool

    OrderBook moved(std::move(book));
    cycle(moved);
    EXPECT_EQ(moved.pool_bytes_reserved(), peak);
    moved.add(7, Side::Buy, 990, 3);
    EXPECT_EQ(moved.best_bid().price, 990);
}

#ifdef LOB_ASAN
// Pooled memory is never returned to the system, but freed blocks are poisoned,
// so ASan still reports a use-after-free of a book node.
TEST(NodeArenaDeathTest, UseAfterFreeIsReportedUnderAsan) {
    EXPECT_DEATH(
        {
            NodeArena a;
            auto* p = static_cast<volatile std::uint64_t*>(a.allocate(32));
            a.deallocate(const_cast<std::uint64_t*>(p), 32);
            *p = 1;
        },
        "use-after-poison");
}
#endif

} // namespace
} // namespace lob
