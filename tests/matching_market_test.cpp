#include "recording_sink.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace lob {
namespace {

using M = OrderMsg;

class MarketMatching : public ::testing::Test, protected EngineFixture {};

TEST_F(MarketMatching, SweepsLevelsIgnoringPrice) {
    setup({M::limit(1, Side::Sell, 101, 5), M::limit(2, Side::Sell, 150, 5),
           M::limit(3, Side::Buy, 90, 5)});
    send(M::market(9, Side::Buy, 8, 55));
    EXPECT_EQ(rec.seq, "ATTB");
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0], (Trade{9, 1, 101, 5, 55, Side::Buy}));
    EXPECT_EQ(rec.trades[1], (Trade{9, 2, 150, 3, 55, Side::Buy}));
    EXPECT_TRUE(rec.cancels.empty());
    EXPECT_FALSE(book().contains(9));
    EXPECT_EQ(book().top(), (TopOfBook{{90, 5}, {150, 2}}));
}

TEST_F(MarketMatching, RemainderCancelledNeverRests) {
    setup({M::limit(1, Side::Buy, 100, 3), M::limit(2, Side::Buy, 99, 4),
           M::limit(5, Side::Sell, 120, 1)});
    send(M::market(9, Side::Sell, 10));
    EXPECT_EQ(rec.seq, "ATTCB");
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0], (Trade{9, 1, 100, 3, 0, Side::Sell}));
    EXPECT_EQ(rec.trades[1], (Trade{9, 2, 99, 4, 0, Side::Sell}));
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{9, 3, CancelReason::MarketUnfilled}}));
    EXPECT_FALSE(book().contains(9));
    EXPECT_TRUE(book().best_bid().empty());
    EXPECT_EQ(book().best_ask(), (BookLevel{120, 1})); // nothing rested on the sell side
}

TEST_F(MarketMatching, IntoEmptyBookIsAcceptedThenFullyCancelled) {
    send(M::market(1, Side::Buy, 7));
    EXPECT_EQ(rec.seq, "AC"); // no top-of-book change
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 7, CancelReason::MarketUnfilled}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(MarketMatching, SameSideLiquidityDoesNotHelp) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    send(M::market(2, Side::Buy, 2));
    EXPECT_EQ(rec.seq, "AC");
    EXPECT_EQ(book().order_count(), 1u);
}

TEST_F(MarketMatching, PartialFillOfRestingKeepsPriority) {
    setup({M::limit(1, Side::Sell, 100, 10), M::limit(2, Side::Sell, 100, 10)});
    send(M::market(9, Side::Buy, 4));
    EXPECT_EQ(rec.seq, "ATB");
    EXPECT_EQ(rec.trades[0].resting_id, 1u);
    EXPECT_EQ(book().find(1)->handle->qty, 6);
}

TEST_F(MarketMatching, ExactFillEmitsNoCancel) {
    setup({M::limit(1, Side::Sell, 100, 10), M::limit(2, Side::Sell, 101, 6)});
    send(M::market(9, Side::Buy, 16));
    EXPECT_EQ(rec.seq, "ATTB");
    EXPECT_TRUE(rec.cancels.empty());
    EXPECT_TRUE(book().empty());
}

TEST_F(MarketMatching, Rejects) {
    setup({M::limit(1, Side::Sell, 100, 5)});
    send(M::market(2, Side::Buy, 0));
    send(M::market(3, Side::Buy, -1));
    send(M::market(1, Side::Buy, 2)); // resting ID reused
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{2, RejectReason::InvalidQty},
                                                     {3, RejectReason::InvalidQty},
                                                     {1, RejectReason::DuplicateId}}));
    EXPECT_EQ(rec.seq, "RRR");
    EXPECT_EQ(book().best_ask(), (BookLevel{100, 5}));
}

TEST_F(MarketMatching, PriceFieldIsIgnored) {
    setup({M::limit(1, Side::Sell, 100, 5)});
    OrderMsg m = M::market(2, Side::Buy, 5);
    m.price = -42; // would be InvalidPrice for a limit order
    send(m);
    EXPECT_EQ(rec.seq, "ATB");
}

} // namespace
} // namespace lob
