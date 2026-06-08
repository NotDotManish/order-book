// MsgType::Reduce (partial cancel). Every message goes through the CheckedEngine
// harness, so each test also verifies invariants (including "reduce keeps the
// order's arrival seq") and exact agreement with the reference engine.

#include "checked_engine.hpp"

#include <gtest/gtest.h>

#include <vector>

namespace lob {
namespace {

using M = OrderMsg;

class Reduce : public CheckedEngine {
protected:
    std::vector<OrderId> fifo(Side side, Price px) const {
        std::vector<OrderId> v;
        for (const auto& o : book().levels(side).at(px)) {
            v.push_back(o.id);
        }
        return v;
    }
};

TEST_F(Reduce, PartialReduceKeepsTimePriority) {
    setup({M::limit(1, Side::Sell, 100, 10), M::limit(2, Side::Sell, 100, 10)});
    send(M::reduce(1, 4));
    EXPECT_EQ(rec.seq, "AXB"); // qty at the best ask changed
    EXPECT_EQ(rec.reduces, (std::vector<ReduceEvent>{{1, 4, 6}}));
    EXPECT_EQ(fifo(Side::Sell, 100), (std::vector<OrderId>{1, 2})); // still first in line
    EXPECT_EQ(book().best_ask(), (BookLevel{100, 16}));

    send(M::market(3, Side::Buy, 7)); // order 1 (6 left) still trades first
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0].resting_id, 1u);
    EXPECT_EQ(rec.trades[0].qty, 6);
}

TEST_F(Reduce, ToZeroRemovesOrderAndEmptyLevel) {
    setup({M::limit(1, Side::Buy, 100, 5), M::limit(2, Side::Buy, 99, 5)});
    send(M::reduce(1, 5));
    EXPECT_EQ(rec.reduces, (std::vector<ReduceEvent>{{1, 5, 0}}));
    EXPECT_FALSE(book().contains(1));
    EXPECT_EQ(book().best_bid(), (BookLevel{99, 5}));
    EXPECT_EQ(book().level_count(Side::Buy), 1u);
}

TEST_F(Reduce, BehindTouchEmitsNoTopOfBook) {
    setup({M::limit(1, Side::Buy, 100, 5), M::limit(2, Side::Buy, 99, 5)});
    send(M::reduce(2, 1));
    EXPECT_EQ(rec.seq, "AX");
}

TEST_F(Reduce, MiddleOfQueueKeepsNeighbours) {
    setup({M::limit(1, Side::Buy, 100, 5), M::limit(2, Side::Buy, 100, 5),
           M::limit(3, Side::Buy, 100, 5)});
    send(M::reduce(2, 3));
    send(M::reduce(2, 2)); // now gone
    EXPECT_EQ(fifo(Side::Buy, 100), (std::vector<OrderId>{1, 3}));
}

TEST_F(Reduce, PartlyFilledOrder) {
    setup({M::limit(1, Side::Sell, 100, 10), M::market(2, Side::Buy, 3)}); // 7 left
    send(M::reduce(1, 7));
    EXPECT_EQ(rec.reduces, (std::vector<ReduceEvent>{{1, 7, 0}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(Reduce, Rejects) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    send(M::reduce(1, 6));                // more than remains
    send(M::reduce(1, 0));                // zero
    send(M::reduce(1, -2));               // negative
    send(M::reduce(1, kMaxOrderQty + 1)); // oversized
    send(M::reduce(42, 1));               // unknown id
    send(M::reduce(42, 0));               // bad qty is checked before the id
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::InvalidQty},
                                                     {1, RejectReason::InvalidQty},
                                                     {1, RejectReason::InvalidQty},
                                                     {1, RejectReason::InvalidQty},
                                                     {42, RejectReason::UnknownId},
                                                     {42, RejectReason::InvalidQty}}));
    EXPECT_EQ(rec.seq, "RRRRRR");
    EXPECT_EQ(book().best_bid(), (BookLevel{100, 5})); // untouched
}

TEST_F(Reduce, ReducedOrderCanStillBeCancelled) {
    setup({M::limit(1, Side::Sell, 100, 10), M::reduce(1, 4)});
    send(M::cancel(1));
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 6, CancelReason::Requested}}));
}

TEST_F(Reduce, ReduceIgnoresSideAndPriceFields) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    OrderMsg r = M::reduce(1, 2);
    r.side = Side::Sell;
    r.price = -1;
    send(r);
    EXPECT_EQ(rec.reduces, (std::vector<ReduceEvent>{{1, 2, 3}}));
}

} // namespace
} // namespace lob
