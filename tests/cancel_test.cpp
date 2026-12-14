#include "recording_sink.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace lob {
namespace {

using M = OrderMsg;

class Cancel : public ::testing::Test, protected EngineFixture {
protected:
    std::vector<OrderId> bid_fifo_at_best() const {
        std::vector<OrderId> v;
        for (const auto& o : book().bids().begin()->second) {
            v.push_back(o.id);
        }
        return v;
    }
};

TEST_F(Cancel, FromMiddleFrontBackPreservesFifo) {
    setup({M::limit(1, Side::Buy, 100, 10), M::limit(2, Side::Buy, 100, 10),
           M::limit(3, Side::Buy, 100, 10), M::limit(4, Side::Buy, 100, 10),
           M::limit(9, Side::Sell, 105, 1)});

    send(M::cancel(2)); // middle: best price unchanged, but its qty changes
    EXPECT_EQ(rec.seq, "ACB");
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{2, 10, CancelReason::Requested}}));
    EXPECT_EQ(book().best_bid(), (BookLevel{100, 30}));
    EXPECT_EQ(bid_fifo_at_best(), (std::vector<OrderId>{1, 3, 4}));

    send(M::cancel(1)); // front
    send(M::cancel(4)); // back
    EXPECT_EQ(bid_fifo_at_best(), (std::vector<OrderId>{3}));
    EXPECT_EQ(book().order_count(), 2u);
}

TEST_F(Cancel, LastOrderErasesLevel) {
    setup({M::limit(1, Side::Buy, 100, 10), M::limit(9, Side::Sell, 105, 1)});
    send(M::cancel(1));
    EXPECT_EQ(rec.seq, "ACB");
    EXPECT_EQ(book().level_count(Side::Buy), 0u);
    EXPECT_EQ(rec.tops.back(), (TopOfBook{{}, {105, 1}}));
}

TEST_F(Cancel, PartlyFilledOrderReturnsOnlyRemaining) {
    setup({M::limit(1, Side::Sell, 100, 10), M::market(2, Side::Buy, 4)});
    send(M::cancel(1));
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 6, CancelReason::Requested}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(Cancel, BehindTouchEmitsNoTopOfBook) {
    setup({M::limit(1, Side::Sell, 100, 5), M::limit(2, Side::Sell, 101, 5)});
    send(M::cancel(2));
    EXPECT_EQ(rec.seq, "AC");
    EXPECT_EQ(book().level_count(Side::Sell), 1u);
}

TEST_F(Cancel, CancelledOrderNoLongerMatches) {
    setup({M::limit(1, Side::Sell, 100, 5), M::limit(2, Side::Sell, 100, 5), M::cancel(1)});
    send(M::limit(3, Side::Buy, 100, 5));
    ASSERT_EQ(rec.trades.size(), 1u);
    EXPECT_EQ(rec.trades[0].resting_id, 2u);
}

TEST_F(Cancel, UnknownIdRejectsForEveryNonRestingCase) {
    setup({
        M::limit(1, Side::Sell, 100, 5), M::limit(2, Side::Buy, 100, 5), // both fully traded
        M::limit(3, Side::Buy, 90, 5), M::cancel(3),                      // already cancelled
        M::market(4, Side::Buy, 1),                                       // market: never rests
    });
    for (const OrderId id : {99, 1, 2, 3, 4}) {
        send(M::cancel(id));
    }
    EXPECT_EQ(rec.seq, "RRRRR");
    for (const auto& r : rec.rejects) {
        EXPECT_EQ(r.reason, RejectReason::UnknownId);
    }
    EXPECT_TRUE(book().empty());
}

TEST_F(Cancel, DuplicateIdRejectedWhileRestingReusableAfterCancel) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    send(M::limit(1, Side::Buy, 101, 5));
    send(M::market(1, Side::Sell, 1));
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::DuplicateId},
                                                     {1, RejectReason::DuplicateId}}));
    EXPECT_EQ(book().best_bid(), (BookLevel{100, 5}));

    send(M::cancel(1));
    rec.clear();
    send(M::limit(1, Side::Buy, 101, 5));
    EXPECT_TRUE(rec.rejects.empty());
    EXPECT_EQ(book().best_bid(), (BookLevel{101, 5}));
}

} // namespace
} // namespace lob
