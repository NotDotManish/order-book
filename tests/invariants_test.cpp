#include "lob/invariants.hpp"
#include "lob/matching_engine.hpp"
#include "recording_sink.hpp"

#include <gtest/gtest.h>
#include <optional>
#include <string>

namespace lob {
namespace {

using M = OrderMsg;

::testing::AssertionResult Ok(const std::optional<std::string>& err) {
    if (!err) {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << *err;
}

::testing::AssertionResult FailsWith(const std::optional<std::string>& err,
                                     const std::string& part) {
    if (!err) {
        return ::testing::AssertionFailure()
               << "expected a violation containing \"" << part << "\"";
    }
    if (err->find(part) == std::string::npos) {
        return ::testing::AssertionFailure()
               << "violation \"" << *err << "\" lacks \"" << part << "\"";
    }
    return ::testing::AssertionSuccess();
}

// ---------------------------------------------------------------------------
// check_book
// ---------------------------------------------------------------------------

TEST(CheckBook, EmptyAndNormalBooksPass) {
    OrderBook b;
    EXPECT_TRUE(Ok(check_book(b)));
    b.add(1, Side::Buy, 100, 5);
    b.add(2, Side::Buy, 100, 3);
    b.add(3, Side::Buy, 99, 7);
    b.add(4, Side::Sell, 101, 2);
    b.add(5, Side::Sell, 103, 9);
    EXPECT_TRUE(Ok(check_book(b)));
    b.fill_best(Side::Sell, 2);
    b.cancel(2);
    EXPECT_TRUE(Ok(check_book(b)));
}

TEST(CheckBook, DetectsCrossedBook) {
    OrderBook b; // OrderBook::add does not check crossing; the engine is responsible
    b.add(1, Side::Buy, 101, 5);
    b.add(2, Side::Sell, 100, 5);
    EXPECT_TRUE(FailsWith(check_book(b), "crossed book"));
}

TEST(CheckBook, DetectsLockedBook) {
    OrderBook b; // equal bid and ask is also invalid after matching
    b.add(1, Side::Buy, 100, 5);
    b.add(2, Side::Sell, 100, 5);
    EXPECT_TRUE(FailsWith(check_book(b), "crossed book"));
}

TEST(CheckBook, ArrivalSeqIncreasesAcrossLevelsAndAfterRemovals) {
    OrderBook b;
    b.add(1, Side::Buy, 100, 1);
    b.add(2, Side::Buy, 99, 1);
    b.add(3, Side::Buy, 100, 1);
    b.cancel(1);
    b.add(4, Side::Buy, 100, 1);
    const auto& lvl = b.bids().at(100);
    EXPECT_LT(lvl.begin()->seq, std::next(lvl.begin())->seq);
    EXPECT_TRUE(Ok(check_book(b)));
}

// ---------------------------------------------------------------------------
// ConservationChecker with the real engine: every message passes.
// ---------------------------------------------------------------------------

class Checked : public ::testing::Test {
protected:
    RecordingSink rec;
    ConservationChecker chk{&rec};
    MatchingEngine engine{chk};

    std::optional<std::string> send(const OrderMsg& m) {
        chk.begin(m, engine.book());
        engine.process(m);
        if (auto err = chk.end(engine.book())) {
            return err;
        }
        return check_book(engine.book());
    }
};

TEST_F(Checked, EngineSatisfiesInvariantsOnEveryMessageKind) {
    EXPECT_TRUE(Ok(send(M::limit(1, Side::Sell, 101, 5))));
    EXPECT_TRUE(Ok(send(M::limit(2, Side::Sell, 102, 5))));
    EXPECT_TRUE(Ok(send(M::limit(3, Side::Buy, 99, 4))));
    EXPECT_TRUE(Ok(send(M::limit(4, Side::Buy, 102, 7))));  // sweep + rest 0
    EXPECT_TRUE(Ok(send(M::limit(5, Side::Buy, 102, 10)))); // fill 3, rest 7
    EXPECT_TRUE(Ok(send(M::market(6, Side::Sell, 30))));    // sweep all bids, remainder cancelled
    EXPECT_TRUE(Ok(send(M::limit(7, Side::Buy, 100, 5))));
    EXPECT_TRUE(Ok(send(M::cancel(7))));
    EXPECT_TRUE(Ok(send(M::cancel(7))));                 // reject
    EXPECT_TRUE(Ok(send(M::limit(8, Side::Buy, 0, 5)))); // reject
    EXPECT_TRUE(rec.seq.size() > 10);                    // events were forwarded downstream
}

// ---------------------------------------------------------------------------
// ConservationChecker fed fake, inconsistent event sequences: each rule fires.
// ---------------------------------------------------------------------------

class FakeEngine : public ::testing::Test {
protected:
    OrderBook book;
    ConservationChecker chk;
};

TEST_F(FakeEngine, LimitQtyNotConserved) {
    const auto m = M::limit(9, Side::Buy, 100, 10);
    book.add(1, Side::Sell, 100, 3);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_trade({9, 1, 100, 3, 0, Side::Buy});
    book.fill_best(Side::Sell, 3); // 7 should now rest, but the fake engine "loses" it
    EXPECT_TRUE(FailsWith(chk.end(book), "qty 10 != traded 3 + rested 0"));
}

TEST_F(FakeEngine, RemainderNotAtBackOfQueue) {
    const auto m = M::limit(9, Side::Buy, 100, 5);
    book.add(1, Side::Buy, 100, 5);
    chk.begin(m, book);
    chk.on_accepted(m);
    // Fake engine rests the new order, then something else lands behind it in the
    // same message, so the new order is no longer the newest at its level.
    book.add(9, Side::Buy, 100, 5);
    book.cancel(1);
    book.add(1, Side::Buy, 100, 5);
    EXPECT_TRUE(FailsWith(chk.end(book), "not at the back"));
}

TEST_F(FakeEngine, TradeThroughLimit) {
    const auto m = M::limit(9, Side::Buy, 100, 5);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_trade({9, 1, 101, 5, 0, Side::Buy});
    EXPECT_TRUE(FailsWith(chk.end(book), "through the limit"));
}

TEST_F(FakeEngine, PricePriorityViolatedDuringSweep) {
    const auto m = M::market(9, Side::Sell, 10);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_trade({9, 1, 99, 5, 0, Side::Sell});
    chk.on_trade({9, 2, 100, 5, 0, Side::Sell}); // a sell sweep must go down, not up
    EXPECT_TRUE(FailsWith(chk.end(book), "price priority"));
}

TEST_F(FakeEngine, MarketRemainderCancelledWhileLiquidityRemains) {
    const auto m = M::market(9, Side::Buy, 10);
    book.add(1, Side::Sell, 100, 50);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_cancelled(9, 10, CancelReason::MarketUnfilled);
    EXPECT_TRUE(FailsWith(chk.end(book), "opposite side still has 50"));
}

TEST_F(FakeEngine, MarketOrderRested) {
    const auto m = M::market(9, Side::Buy, 10);
    chk.begin(m, book);
    chk.on_accepted(m);
    book.add(9, Side::Buy, 1, 10);
    EXPECT_TRUE(FailsWith(chk.end(book), "market order rested"));
}

TEST_F(FakeEngine, CancelQtyMismatch) {
    const auto m = M::cancel(1);
    book.add(1, Side::Sell, 100, 8);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_cancelled(1, 5, CancelReason::Requested);
    book.cancel(1);
    EXPECT_TRUE(FailsWith(chk.end(book), "cancelled 5 but 8 was resting"));
}

TEST_F(FakeEngine, AcceptedCancelOfNonRestingOrder) {
    const auto m = M::cancel(42);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_cancelled(42, 1, CancelReason::Requested);
    EXPECT_TRUE(FailsWith(chk.end(book), "was not resting"));
}

TEST_F(FakeEngine, RejectThatChangesBook) {
    const auto m = M::limit(9, Side::Buy, 0, 5);
    chk.begin(m, book);
    chk.on_rejected(m, RejectReason::InvalidPrice);
    book.add(9, Side::Buy, 1, 5);
    EXPECT_TRUE(FailsWith(chk.end(book), "rejected message changed the book"));
}

TEST_F(FakeEngine, NeitherAcceptedNorRejected) {
    const auto m = M::limit(9, Side::Buy, 100, 5);
    chk.begin(m, book);
    EXPECT_TRUE(FailsWith(chk.end(book), "exactly one accept or reject"));
}

TEST_F(FakeEngine, TradeForWrongAggressor) {
    const auto m = M::market(9, Side::Buy, 5);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_trade({8, 1, 100, 5, 0, Side::Buy});
    EXPECT_TRUE(FailsWith(chk.end(book), "is not the incoming order"));
}

TEST_F(FakeEngine, SideTotalsNotConservedOnCancel) {
    const auto m = M::cancel(1);
    book.add(1, Side::Sell, 100, 8);
    book.add(2, Side::Buy, 90, 4);
    chk.begin(m, book);
    chk.on_accepted(m);
    chk.on_cancelled(1, 8, CancelReason::Requested);
    book.cancel(1);
    book.cancel(2); // fake: also removes an unrelated order on the other side
    EXPECT_TRUE(FailsWith(chk.end(book), "side totals not conserved"));
}

} // namespace
} // namespace lob
