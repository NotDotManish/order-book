#include "lob/price_level.hpp"

#include <gtest/gtest.h>

#include <utility>
#include <vector>

namespace lob {
namespace {

std::vector<OrderId> ids(const PriceLevel& l) {
    std::vector<OrderId> v;
    for (const auto& o : l) {
        v.push_back(o.id);
    }
    return v;
}

TEST(PriceLevel, StartsEmpty) {
    const PriceLevel l(10050);
    EXPECT_TRUE(l.empty());
    EXPECT_EQ(l.price(), 10050);
    EXPECT_EQ(l.total_qty(), 0);
    EXPECT_EQ(l.order_count(), 0u);
}

TEST(PriceLevel, PushBackKeepsFifoAndAggregates) {
    PriceLevel l(100);
    l.push_back(1, 100, 10, 1);
    l.push_back(2, 50, 20, 2);
    l.push_back(3, 25, 30, 3);
    EXPECT_EQ(ids(l), (std::vector<OrderId>{1, 2, 3}));
    EXPECT_EQ(l.front().id, 1u);
    EXPECT_EQ(l.total_qty(), 175);
    EXPECT_EQ(l.order_count(), 3u);
}

TEST(PriceLevel, PartialFillKeepsFrontPosition) {
    PriceLevel l(100);
    l.push_back(1, 100, 0, 1);
    l.push_back(2, 50, 0, 2);
    EXPECT_FALSE(l.fill_front(40));
    EXPECT_EQ(l.front().id, 1u);
    EXPECT_EQ(l.front().qty, 60);
    EXPECT_EQ(l.total_qty(), 110);
}

TEST(PriceLevel, FullFillPopsFront) {
    PriceLevel l(100);
    l.push_back(1, 10, 0, 1);
    l.push_back(2, 5, 0, 2);
    EXPECT_TRUE(l.fill_front(10));
    EXPECT_EQ(l.front().id, 2u);
    EXPECT_EQ(l.total_qty(), 5);
    EXPECT_TRUE(l.fill_front(5));
    EXPECT_TRUE(l.empty());
    EXPECT_EQ(l.total_qty(), 0);
}

TEST(PriceLevel, EraseFromAnywhereKeepsOtherHandlesValid) {
    PriceLevel l(100);
    const auto h1 = l.push_back(1, 10, 0, 1);
    const auto h2 = l.push_back(2, 20, 0, 2);
    const auto h3 = l.push_back(3, 30, 0, 3);

    EXPECT_EQ(l.erase(h2), 20); // middle
    EXPECT_EQ(ids(l), (std::vector<OrderId>{1, 3}));
    EXPECT_EQ(l.total_qty(), 40);
    EXPECT_EQ(h1->id, 1u);
    EXPECT_EQ(h3->id, 3u);

    EXPECT_EQ(l.erase(h3), 30); // back
    EXPECT_EQ(l.erase(h1), 10); // front
    EXPECT_TRUE(l.empty());
    EXPECT_EQ(l.total_qty(), 0);
}

TEST(PriceLevel, EraseReturnsRemainingAfterPartialFill) {
    PriceLevel l(100);
    const auto h = l.push_back(1, 10, 0, 1);
    l.fill_front(4);
    EXPECT_EQ(l.erase(h), 6);
    EXPECT_EQ(l.total_qty(), 0);
}

TEST(PriceLevel, NewOrderAfterEraseGoesToBack) {
    PriceLevel l(100);
    l.push_back(1, 1, 0, 1);
    const auto h2 = l.push_back(2, 1, 0, 2);
    l.push_back(3, 1, 0, 3);
    l.erase(h2);
    l.push_back(4, 1, 0, 4);
    EXPECT_EQ(ids(l), (std::vector<OrderId>{1, 3, 4}));
}

TEST(PriceLevel, HandleSurvivesMoveOfLevel) {
    PriceLevel a(1);
    const auto h = a.push_back(9, 5, 0, 9);
    PriceLevel b = std::move(a);
    EXPECT_EQ(b.erase(h), 5);
    EXPECT_TRUE(b.empty());
}

} // namespace
} // namespace lob
