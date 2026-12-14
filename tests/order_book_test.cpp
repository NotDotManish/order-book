#include "lob/order_book.hpp"

#include "recording_sink.hpp" // PrintTo overloads

#include <gtest/gtest.h>

#include <iterator>
#include <vector>

namespace lob {
namespace {

using Levels = std::vector<BookLevel>;

OrderBook sample_book() {
    OrderBook b;
    b.add(1, Side::Buy, 100, 10);
    b.add(2, Side::Buy, 102, 5);
    b.add(3, Side::Buy, 101, 7);
    b.add(4, Side::Buy, 102, 3); // joins an existing level
    b.add(5, Side::Sell, 105, 4);
    b.add(6, Side::Sell, 103, 6);
    b.add(7, Side::Sell, 104, 2);
    return b;
}

TEST(OrderBook, EmptyBook) {
    const OrderBook b;
    EXPECT_TRUE(b.empty());
    EXPECT_TRUE(b.best_bid().empty());
    EXPECT_TRUE(b.best_ask().empty());
    EXPECT_TRUE(b.depth(Side::Buy, 5).empty());
    EXPECT_EQ(b.find(1), nullptr);
}

TEST(OrderBook, BestBidIsHighestBestAskIsLowest) {
    const OrderBook b = sample_book();
    EXPECT_EQ(b.best_bid(), (BookLevel{102, 8}));
    EXPECT_EQ(b.best_ask(), (BookLevel{103, 6}));
    EXPECT_EQ(b.top(), (TopOfBook{{102, 8}, {103, 6}}));
}

TEST(OrderBook, DepthIsBestFirstAndTruncated) {
    const OrderBook b = sample_book();
    EXPECT_EQ(b.depth(Side::Buy, 10), (Levels{{102, 8}, {101, 7}, {100, 10}}));
    EXPECT_EQ(b.depth(Side::Sell, 2), (Levels{{103, 6}, {104, 2}}));
    EXPECT_TRUE(b.depth(Side::Sell, 0).empty());
}

TEST(OrderBook, CountsAndLookup) {
    const OrderBook b = sample_book();
    EXPECT_EQ(b.order_count(), 7u);
    EXPECT_EQ(b.level_count(Side::Buy), 3u);
    EXPECT_EQ(b.level_count(Side::Sell), 3u);
    EXPECT_TRUE(b.contains(4));
    EXPECT_FALSE(b.contains(99));

    const auto* loc = b.find(4);
    ASSERT_NE(loc, nullptr);
    EXPECT_EQ(loc->side, Side::Buy);
    EXPECT_EQ(loc->level->first, 102);
    EXPECT_EQ(loc->handle->id, 4u);
    EXPECT_EQ(loc->handle->qty, 3);
}

TEST(OrderBook, TimePriorityWithinLevel) {
    const OrderBook b = sample_book();
    std::vector<OrderId> fifo;
    for (const auto& o : b.bids().at(102)) {
        fifo.push_back(o.id);
    }
    EXPECT_EQ(fifo, (std::vector<OrderId>{2, 4}));
}

TEST(OrderBook, MapsSortedBestFirst) {
    const OrderBook b = sample_book();
    EXPECT_GT(b.bids().begin()->first, std::next(b.bids().begin())->first);
    EXPECT_LT(b.asks().begin()->first, std::next(b.asks().begin())->first);
}

TEST(OrderBook, FillBestPartialThenFull) {
    OrderBook b;
    b.add(1, Side::Sell, 100, 10);
    b.add(2, Side::Sell, 100, 5);

    const auto f1 = b.fill_best(Side::Sell, 4);
    EXPECT_EQ(f1.resting_id, 1u);
    EXPECT_EQ(f1.price, 100);
    EXPECT_EQ(f1.qty, 4);
    EXPECT_TRUE(b.contains(1));
    EXPECT_EQ(b.best_ask(), (BookLevel{100, 11}));

    const auto f2 = b.fill_best(Side::Sell, 100); // capped at the front order's 6
    EXPECT_EQ(f2.resting_id, 1u);
    EXPECT_EQ(f2.qty, 6);
    EXPECT_FALSE(b.contains(1));

    b.fill_best(Side::Sell, 5);
    EXPECT_TRUE(b.empty());
    EXPECT_EQ(b.level_count(Side::Sell), 0u); // emptied level erased
}

TEST(OrderBook, CancelReturnsRemainingAndErasesEmptyLevel) {
    OrderBook b;
    b.add(1, Side::Buy, 100, 10);
    b.add(2, Side::Buy, 99, 5);
    EXPECT_EQ(b.cancel(1), 10);
    EXPECT_EQ(b.level_count(Side::Buy), 1u);
    EXPECT_EQ(b.best_bid(), (BookLevel{99, 5}));
    EXPECT_EQ(b.cancel(1), std::nullopt);
    EXPECT_EQ(b.cancel(42), std::nullopt);
}

TEST(OrderBook, StoredIteratorsSurviveLevelChurn) {
    OrderBook b;
    b.add(1, Side::Buy, 500, 1);
    b.add(2, Side::Sell, 600, 1);
    for (OrderId i = 10; i < 2010; ++i) {
        const bool buy = i % 2 != 0;
        b.add(i, buy ? Side::Buy : Side::Sell,
              buy ? static_cast<Price>(400 - i % 300) : static_cast<Price>(700 + i % 300), 1);
    }
    for (OrderId i = 10; i < 2010; i += 3) {
        b.cancel(i);
    }
    EXPECT_EQ(b.find(1)->level->second.price(), 500);
    EXPECT_EQ(b.find(2)->level->second.price(), 600);

    // Every resting order is in the index, and its location agrees with the maps.
    std::size_t n = 0;
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (const auto& [px, lvl] : b.levels(side)) {
            Qty sum = 0;
            for (const auto& o : lvl) {
                const auto* loc = b.find(o.id);
                ASSERT_NE(loc, nullptr);
                EXPECT_EQ(loc->side, side);
                EXPECT_EQ(loc->level->first, px);
                EXPECT_EQ(loc->handle->id, o.id);
                sum += o.qty;
                ++n;
            }
            EXPECT_EQ(sum, lvl.total_qty());
        }
    }
    EXPECT_EQ(n, b.order_count());
}

} // namespace
} // namespace lob
