#include "recording_sink.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace lob {
namespace {

using M = OrderMsg;
using Levels = std::vector<BookLevel>;

class LimitMatching : public ::testing::Test, protected EngineFixture {};

TEST_F(LimitMatching, NonCrossingOrdersRest) {
    send(M::limit(1, Side::Buy, 100, 10));
    send(M::limit(2, Side::Sell, 101, 10));
    EXPECT_TRUE(rec.trades.empty());
    EXPECT_EQ(rec.seq, "ABAB");
    EXPECT_EQ(rec.tops.back(), (TopOfBook{{100, 10}, {101, 10}}));
    EXPECT_EQ(book().order_count(), 2u);
}

TEST_F(LimitMatching, OrderBehindTouchEmitsNoTopOfBook) {
    setup({M::limit(1, Side::Buy, 100, 10)});
    send(M::limit(2, Side::Buy, 99, 5));
    EXPECT_EQ(rec.seq, "A");
}

TEST_F(LimitMatching, OrderJoiningBestLevelEmitsTopOfBook) {
    setup({M::limit(1, Side::Buy, 100, 10)});
    send(M::limit(2, Side::Buy, 100, 5)); // price same, qty changes
    EXPECT_EQ(rec.seq, "AB");
    EXPECT_EQ(rec.tops.back().bid, (BookLevel{100, 15}));
}

TEST_F(LimitMatching, ExactFillAtRestingPrice) {
    setup({M::limit(1, Side::Sell, 100, 10)});
    send(M::limit(2, Side::Buy, 105, 10, 777));
    EXPECT_EQ(rec.seq, "ATB");
    ASSERT_EQ(rec.trades.size(), 1u);
    // Buyer bid 105 but trades at the resting 100: price improvement goes to the aggressor.
    EXPECT_EQ(rec.trades[0], (Trade{2, 1, 100, 10, 777, Side::Buy}));
    EXPECT_TRUE(book().empty());
    EXPECT_EQ(book().level_count(Side::Sell), 0u);
}

TEST_F(LimitMatching, PartialFillOfRestingOrderKeepsPriority) {
    setup({M::limit(1, Side::Sell, 100, 10), M::limit(2, Side::Sell, 100, 10)});
    send(M::limit(3, Side::Buy, 100, 4));
    ASSERT_EQ(rec.trades.size(), 1u);
    EXPECT_EQ(rec.trades[0].resting_id, 1u);
    EXPECT_EQ(book().find(1)->handle->qty, 6);
    EXPECT_EQ(book().best_ask(), (BookLevel{100, 16}));
    EXPECT_EQ(book().level_count(Side::Buy), 0u); // aggressor fully filled, nothing rests

    rec.clear();
    send(M::limit(4, Side::Buy, 100, 8)); // order 1 (6 left) still first, then order 2
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0], (Trade{4, 1, 100, 6, 0, Side::Buy}));
    EXPECT_EQ(rec.trades[1], (Trade{4, 2, 100, 2, 0, Side::Buy}));
    EXPECT_FALSE(book().contains(1));
    EXPECT_EQ(book().find(2)->handle->qty, 8);
}

TEST_F(LimitMatching, PartialFillOfIncomingRestsRemainderAtLimit) {
    setup({M::limit(1, Side::Sell, 100, 5)});
    send(M::limit(2, Side::Buy, 101, 12));
    ASSERT_EQ(rec.trades.size(), 1u);
    EXPECT_EQ(rec.trades[0].qty, 5);
    EXPECT_EQ(book().top(), (TopOfBook{{101, 7}, {}}));
    EXPECT_TRUE(book().contains(2));
}

TEST_F(LimitMatching, MultiLevelSweepStopsAtLimit) {
    setup({M::limit(1, Side::Sell, 101, 5), M::limit(2, Side::Sell, 102, 5),
           M::limit(3, Side::Sell, 103, 5), M::limit(4, Side::Sell, 101, 1)});
    send(M::limit(9, Side::Buy, 102, 20));
    ASSERT_EQ(rec.trades.size(), 3u);
    EXPECT_EQ(rec.trades[0], (Trade{9, 1, 101, 5, 0, Side::Buy}));
    EXPECT_EQ(rec.trades[1], (Trade{9, 4, 101, 1, 0, Side::Buy}));
    EXPECT_EQ(rec.trades[2], (Trade{9, 2, 102, 5, 0, Side::Buy}));
    EXPECT_EQ(rec.seq, "ATTTB");
    EXPECT_EQ(book().top(), (TopOfBook{{102, 9}, {103, 5}})); // 20 - 11 rests at 102
    EXPECT_EQ(book().level_count(Side::Sell), 1u);
}

TEST_F(LimitMatching, SellSweepsBidsHighToLow) {
    setup({M::limit(1, Side::Buy, 99, 5), M::limit(2, Side::Buy, 100, 5),
           M::limit(3, Side::Buy, 98, 5)});
    send(M::limit(9, Side::Sell, 99, 7));
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0], (Trade{9, 2, 100, 5, 0, Side::Sell}));
    EXPECT_EQ(rec.trades[1], (Trade{9, 1, 99, 2, 0, Side::Sell}));
    EXPECT_EQ(book().depth(Side::Buy, 5), (Levels{{99, 3}, {98, 5}}));
    EXPECT_TRUE(book().best_ask().empty());
}

TEST_F(LimitMatching, LimitEqualToBestCrosses) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    send(M::limit(2, Side::Sell, 100, 5));
    EXPECT_EQ(rec.trades.size(), 1u);
    EXPECT_TRUE(book().empty());
}

TEST_F(LimitMatching, BookNeverCrossedAfterMatching) {
    setup({M::limit(1, Side::Sell, 101, 5), M::limit(2, Side::Sell, 103, 5)});
    send(M::limit(3, Side::Buy, 102, 50));
    const auto top = book().top();
    EXPECT_LT(top.bid.price, top.ask.price);
}

TEST_F(LimitMatching, InvalidMessagesRejectedAndBookUnchanged) {
    setup({M::limit(1, Side::Buy, 100, 10)});
    send(M::limit(2, Side::Buy, 100, 0));
    send(M::limit(3, Side::Buy, 100, -5));
    send(M::limit(4, Side::Buy, 0, 5));
    send(M::limit(5, Side::Buy, -1, 5));
    send(M::limit(1, Side::Sell, 100, 5)); // duplicate of resting order; would have crossed
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{2, RejectReason::InvalidQty},
                                                     {3, RejectReason::InvalidQty},
                                                     {4, RejectReason::InvalidPrice},
                                                     {5, RejectReason::InvalidPrice},
                                                     {1, RejectReason::DuplicateId}}));
    EXPECT_EQ(rec.seq, "RRRRR");
    EXPECT_EQ(book().order_count(), 1u);
    EXPECT_EQ(book().best_bid(), (BookLevel{100, 10}));
}

// Precedence when several things are wrong: qty, then price, then duplicate ID.
TEST_F(LimitMatching, ValidationPrecedence) {
    setup({M::limit(1, Side::Buy, 100, 10)});
    send(M::limit(1, Side::Buy, 0, 0));   // bad qty + bad price + duplicate
    send(M::limit(1, Side::Buy, 0, 5));   // bad price + duplicate
    send(M::market(1, Side::Buy, -1));    // bad qty + duplicate
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::InvalidQty},
                                                     {1, RejectReason::InvalidPrice},
                                                     {1, RejectReason::InvalidQty}}));
}

} // namespace
} // namespace lob
