// Edge cases. Every message here goes through a checked harness: after each one
// the engine must satisfy its invariants (ConservationChecker + check_book) and
// produce exactly the same events and book as the reference engine. Each test
// then adds its own specific expectations.

#include "book_snapshot.hpp"
#include "lob/invariants.hpp"
#include "lob/matching_engine.hpp"
#include "recording_sink.hpp"
#include "reference_engine.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace lob {
namespace {

using M = OrderMsg;
constexpr Price kMaxPrice = std::numeric_limits<Price>::max();
constexpr Qty kHugeQty = std::numeric_limits<Qty>::max() / 2 + 1;

class EdgeCase : public ::testing::Test {
protected:
    RecordingSink rec;     // engine events (what tests assert on)
    RecordingSink ref_rec; // reference events
    ConservationChecker checker{&rec};
    MatchingEngine engine{checker};
    ReferenceEngine ref{ref_rec};
    std::size_t sent = 0;

    // Process one message on both engines and verify everything.
    void send(const OrderMsg& m) {
        ++sent;
        SCOPED_TRACE("message #" + std::to_string(sent));
        checker.begin(m, engine.book());
        engine.process(m);
        ref.process(m);
        if (const auto err = checker.end(engine.book())) {
            ADD_FAILURE() << "conservation: " << *err;
        }
        if (const auto err = check_book(engine.book())) {
            ADD_FAILURE() << "book invariant: " << *err;
        }
        EXPECT_EQ(rec.seq, ref_rec.seq);
        EXPECT_EQ(rec.trades, ref_rec.trades);
        EXPECT_EQ(rec.cancels, ref_rec.cancels);
        EXPECT_EQ(rec.rejects, ref_rec.rejects);
        EXPECT_EQ(rec.tops, ref_rec.tops);
        EXPECT_EQ(snapshot(engine.book()), ref.snapshot());
    }

    // Send set-up messages, then clear the recorders so tests see only what follows.
    void setup(std::initializer_list<OrderMsg> msgs) {
        for (const auto& m : msgs) {
            send(m);
        }
        rec.clear();
        ref_rec.clear();
    }

    [[nodiscard]] const OrderBook& book() const { return engine.book(); }
};

// --- Cancel a partly filled order -------------------------------------------

TEST_F(EdgeCase, CancelPartlyFilledRestingOrder) {
    setup({M::limit(1, Side::Sell, 100, 10), M::limit(2, Side::Buy, 100, 3)});
    send(M::cancel(1));
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 7, CancelReason::Requested}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(EdgeCase, CancelPartlyFilledAggressorRemainder) {
    // Order 2 trades 4 as an aggressor, rests 6, then is cancelled.
    setup({M::limit(1, Side::Sell, 100, 4), M::limit(2, Side::Buy, 100, 10)});
    send(M::cancel(2));
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{2, 6, CancelReason::Requested}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(EdgeCase, CancelAfterSeveralPartialFills) {
    setup({M::limit(1, Side::Buy, 100, 10), M::market(2, Side::Sell, 1),
           M::market(3, Side::Sell, 2), M::limit(4, Side::Sell, 100, 3)});
    send(M::cancel(1));
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 4, CancelReason::Requested}}));
}

// --- Unknown ID ---------------------------------------------------------------

TEST_F(EdgeCase, CancelOnEmptyBook) {
    send(M::cancel(1));
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::UnknownId}}));
}

TEST_F(EdgeCase, CancelFullyFilledOrder) {
    setup({M::limit(1, Side::Sell, 100, 5), M::market(2, Side::Buy, 5)});
    send(M::cancel(1));
    send(M::cancel(2)); // the market aggressor never rested either
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::UnknownId},
                                                     {2, RejectReason::UnknownId}}));
}

TEST_F(EdgeCase, CancelTwice) {
    setup({M::limit(1, Side::Buy, 100, 5), M::cancel(1)});
    send(M::cancel(1));
    EXPECT_EQ(rec.seq, "R");
}

TEST_F(EdgeCase, CancelIgnoresSidePriceAndQtyFields) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    OrderMsg c = M::cancel(1);
    c.side = Side::Sell; // wrong side
    c.price = -7;        // nonsense price
    c.qty = -3;          // nonsense qty
    send(c);
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 5, CancelReason::Requested}}));
}

// --- Duplicate ID -------------------------------------------------------------

TEST_F(EdgeCase, DuplicateIdSameSideOppositeSideAndMarket) {
    setup({M::limit(1, Side::Buy, 100, 5)});
    send(M::limit(1, Side::Buy, 99, 5));   // same side
    send(M::limit(1, Side::Sell, 100, 5)); // opposite side, would have crossed its own ID
    send(M::market(1, Side::Sell, 5));     // market with a resting ID
    EXPECT_EQ(rec.seq, "RRR");
    EXPECT_EQ(book().best_bid(), (BookLevel{100, 5}));
}

TEST_F(EdgeCase, IdReusableAfterFillOrCancel) {
    setup({M::limit(1, Side::Sell, 100, 5), M::market(2, Side::Buy, 5)}); // 1 filled
    send(M::limit(1, Side::Buy, 90, 5));
    send(M::cancel(1));
    send(M::limit(1, Side::Sell, 110, 5));
    EXPECT_TRUE(rec.rejects.empty());
    EXPECT_TRUE(book().contains(1));
}

// --- Zero / negative / oversized quantity -------------------------------------

TEST_F(EdgeCase, NonPositiveQuantities) {
    setup({M::limit(1, Side::Sell, 100, 5)});
    send(M::limit(2, Side::Buy, 100, 0));
    send(M::limit(3, Side::Buy, 100, -1));
    send(M::limit(4, Side::Buy, 100, std::numeric_limits<Qty>::min()));
    send(M::market(5, Side::Buy, 0));
    send(M::market(6, Side::Buy, -100));
    EXPECT_EQ(rec.seq, "RRRRR");
    for (const auto& r : rec.rejects) {
        EXPECT_EQ(r.reason, RejectReason::InvalidQty);
    }
    EXPECT_EQ(book().best_ask(), (BookLevel{100, 5})); // untouched
}

TEST_F(EdgeCase, OversizedQuantitiesCannotOverflowLevelTotals) {
    // Two orders this size at one price would overflow the level's int64 total.
    send(M::limit(1, Side::Buy, 100, kHugeQty));
    send(M::limit(2, Side::Buy, 100, kHugeQty));
    send(M::market(3, Side::Sell, std::numeric_limits<Qty>::max()));
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::InvalidQty},
                                                     {2, RejectReason::InvalidQty},
                                                     {3, RejectReason::InvalidQty}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(EdgeCase, MaxOrderQtyIsAccepted) {
    send(M::limit(1, Side::Buy, 100, kMaxOrderQty));
    send(M::limit(2, Side::Buy, 100, kMaxOrderQty));
    send(M::limit(3, Side::Buy, 100, kMaxOrderQty + 1));
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{3, RejectReason::InvalidQty}}));
    EXPECT_EQ(book().best_bid(), (BookLevel{100, 2 * kMaxOrderQty}));
}

// --- Market order into an empty (or one-sided) book ----------------------------

TEST_F(EdgeCase, MarketIntoEmptyBook) {
    send(M::market(1, Side::Buy, 10));
    send(M::market(2, Side::Sell, 10));
    EXPECT_EQ(rec.seq, "ACAC");
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{1, 10, CancelReason::MarketUnfilled},
                                                     {2, 10, CancelReason::MarketUnfilled}}));
    EXPECT_TRUE(book().empty());
}

TEST_F(EdgeCase, MarketWhenOnlyOwnSideHasLiquidity) {
    setup({M::limit(1, Side::Sell, 100, 5)});
    send(M::market(2, Side::Sell, 3));
    EXPECT_EQ(rec.seq, "AC");
    EXPECT_EQ(book().best_ask(), (BookLevel{100, 5}));
}

// --- Exact exhaustion of the opposite side ------------------------------------

TEST_F(EdgeCase, MarketExactlyEmptiesBookEmitsNoUnfilledCancel) {
    setup({M::limit(1, Side::Buy, 100, 4), M::limit(2, Side::Buy, 99, 6)});
    send(M::market(3, Side::Sell, 10));
    EXPECT_EQ(rec.seq, "ATTB");
    EXPECT_EQ(rec.tops.back(), (TopOfBook{}));
}

TEST_F(EdgeCase, LimitExactlyEmptiesOppositeSideRestsNothing) {
    setup({M::limit(1, Side::Sell, 100, 4), M::limit(2, Side::Sell, 101, 6)});
    send(M::limit(3, Side::Buy, 101, 10));
    EXPECT_EQ(rec.seq, "ATTB");
    EXPECT_TRUE(book().empty());
}

// --- Extreme prices and IDs ---------------------------------------------------

TEST_F(EdgeCase, ExtremeLimitPricesSweepAndRest) {
    setup({M::limit(1, Side::Sell, 100, 5), M::limit(2, Side::Sell, 5'000, 5)});
    send(M::limit(3, Side::Buy, kMaxPrice, 12)); // crosses everything, rests 2 at INT64_MAX
    EXPECT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(book().best_bid(), (BookLevel{kMaxPrice, 2}));

    send(M::limit(4, Side::Sell, 1, 2)); // lowest valid price crosses the top bid
    EXPECT_EQ(rec.trades.back(), (Trade{4, 3, kMaxPrice, 2, 0, Side::Sell}));
    EXPECT_TRUE(book().empty());

    send(M::limit(5, Side::Buy, 1, 1));
    send(M::limit(6, Side::Sell, kMaxPrice, 1)); // widest possible spread: both rest
    EXPECT_EQ(book().top(), (TopOfBook{{1, 1}, {kMaxPrice, 1}}));
}

TEST_F(EdgeCase, ExtremeIds) {
    constexpr OrderId kMaxId = std::numeric_limits<OrderId>::max();
    send(M::limit(0, Side::Buy, 100, 1));
    send(M::limit(kMaxId, Side::Sell, 101, 1));
    send(M::cancel(0));
    send(M::market(kMaxId - 1, Side::Buy, 1));
    EXPECT_TRUE(rec.rejects.empty());
    EXPECT_EQ(rec.trades.back().resting_id, kMaxId);
    EXPECT_TRUE(book().empty());
}

// --- Level lifecycle and deep sweeps -----------------------------------------

TEST_F(EdgeCase, LevelRecreatedAfterEraseStartsFreshQueue) {
    setup({M::limit(1, Side::Buy, 100, 5), M::limit(2, Side::Buy, 100, 5), M::cancel(1),
           M::cancel(2), M::limit(3, Side::Buy, 100, 5), M::limit(4, Side::Buy, 100, 5)});
    send(M::market(5, Side::Sell, 6));
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0].resting_id, 3u);
    EXPECT_EQ(rec.trades[1].resting_id, 4u);
}

TEST_F(EdgeCase, CancelBestLevelRevealsNextLevel) {
    setup({M::limit(1, Side::Sell, 100, 5), M::limit(2, Side::Sell, 103, 7)});
    send(M::cancel(1));
    EXPECT_EQ(rec.tops.back().ask, (BookLevel{103, 7}));
}

TEST_F(EdgeCase, SweepThousandLevels) {
    for (OrderId i = 1; i <= 1000; ++i) {
        send(M::limit(i, Side::Sell, static_cast<Price>(1000 + i), 1));
    }
    rec.clear();
    ref_rec.clear();
    send(M::limit(5000, Side::Buy, 1500, 600)); // sweeps 500 levels, rests 100
    EXPECT_EQ(rec.trades.size(), 500u);
    EXPECT_EQ(rec.trades.front().price, 1001);
    EXPECT_EQ(rec.trades.back().price, 1500);
    EXPECT_EQ(book().top(), (TopOfBook{{1500, 100}, {1501, 1}}));
    EXPECT_EQ(book().level_count(Side::Sell), 500u);
}

} // namespace
} // namespace lob
