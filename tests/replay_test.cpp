#include "book_snapshot.hpp"
#include "lob/replay.hpp"
#include "recording_sink.hpp"

#include <cstdio>
#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

namespace lob {
namespace {

using itch::Event;
using itch::EventKind;

void replay_fixture(Replayer& r) {
    const std::string path = std::string(LOB_FIXTURE_DIR) + "/itch/basic_session.itch";
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(path.c_str(), "rb"), &std::fclose);
    ASSERT_TRUE(f) << path;
    itch::FrameReader reader(f.get());
    std::span<const std::uint8_t> msg;
    while (reader.next(msg) == itch::FrameReader::Status::Ok) {
        r.on_message(msg);
    }
}

const BookSnapshot kFinalTestBook{
    {{999'900, 150, {{2, 150}}}}, // bid: ref 2, 150 @ 99.99
    {{1'000'200, 40, {{7, 40}}}}, // ask: ref 7,  40 @ 100.02
};

TEST(Replay, ReconstructionModeOnFixture) {
    RecordingSink rec;
    Replayer r(ReplayMode::Reconstruction, rec, "TEST");
    replay_fixture(r);
    const ReplayStats& s = r.stats();
    EXPECT_EQ(r.locate(), 1u);
    EXPECT_EQ(s.messages, 30u);
    EXPECT_EQ(s.symbol_messages,
              21u); // everything with locate 1 (27 in the TEST extract minus 6 S events)
    EXPECT_EQ(s.engine_messages, 13u);
    EXPECT_EQ(s.engine_rejects, 0u);
    EXPECT_EQ(s.engine_trades, 0u); // the engine never decides a trade in this mode
    EXPECT_EQ(s.feed_executions, 0u);
    EXPECT_TRUE(s.issues.empty());
    EXPECT_EQ(snapshot(r.book()), kFinalTestBook);
}

TEST(Replay, MatchingModeOnFixtureReproducesEveryExecution) {
    RecordingSink rec;
    Replayer r(ReplayMode::Matching, rec, "TEST");
    replay_fixture(r);
    const ReplayStats& s = r.stats();
    EXPECT_EQ(s.feed_executions, 4u); // E ref3, C ref1, E ref6, E ref3
    EXPECT_EQ(s.feed_execution_shares, 50 + 30 + 80 + 100);
    EXPECT_EQ(s.matched, 4u);
    EXPECT_EQ(s.trade_mismatches, 0u);
    EXPECT_EQ(s.exec_price_differs, 1u); // the C at 99.995 vs display 100.00
    EXPECT_EQ(s.exc_not_resting + s.exc_not_best + s.exc_not_front, 0u);
    EXPECT_EQ(s.engine_rejects, 0u);
    EXPECT_TRUE(s.issues.empty());

    // The engine's trades are the feed's executions, with synthetic aggressors.
    ASSERT_EQ(rec.trades.size(), 4u);
    EXPECT_EQ(rec.trades[0],
              (Trade{kAggressorIdBit | 1001, 3, 1'000'200, 50, rec.trades[0].ts, Side::Buy}));
    EXPECT_EQ(rec.trades[1].resting_id, 1u);
    EXPECT_EQ(rec.trades[1].aggressor_side, Side::Sell); // a bid was hit
    EXPECT_EQ(rec.trades[1].price, 1'000'000);           // display price, not the C price
    EXPECT_EQ(rec.trades[2].resting_id, 6u);
    EXPECT_EQ(rec.trades[3].resting_id, 3u);

    // Both modes end with the same book.
    EXPECT_EQ(snapshot(r.book()), kFinalTestBook);
}

TEST(Replay, EmptySymbolPicksFirstDirectoryEntry) {
    RecordingSink rec;
    Replayer r(ReplayMode::Reconstruction, rec);
    replay_fixture(r);
    EXPECT_EQ(r.locate(), 1u);
    EXPECT_EQ(snapshot(r.book()), kFinalTestBook);
}

TEST(Replay, OtherSymbolIsIndependent) {
    RecordingSink rec;
    Replayer r(ReplayMode::Matching, rec, "OTHR");
    replay_fixture(r);
    EXPECT_EQ(r.locate(), 2u);
    EXPECT_EQ(r.stats().feed_executions, 1u); // E ref 4, 500
    EXPECT_EQ(r.stats().matched, 1u);
    EXPECT_TRUE(r.book().empty());
}

TEST(Replay, UnknownSymbolTouchesNothing) {
    RecordingSink rec;
    Replayer r(ReplayMode::Matching, rec, "NOPE");
    replay_fixture(r);
    EXPECT_FALSE(r.locate().has_value());
    EXPECT_EQ(r.stats().engine_messages, 0u);
    EXPECT_TRUE(r.book().empty());
}

// ---------------------------------------------------------------------------
// Priority exceptions, with hand-built events.
// ---------------------------------------------------------------------------

class MatchingExceptions : public ::testing::Test {
protected:
    RecordingSink rec;
    Replayer r{ReplayMode::Matching, rec, "XYZ"};

    void SetUp() override {
        Event dir;
        dir.kind = EventKind::StockDirectory;
        dir.locate = 7;
        std::memcpy(dir.stock.data(), "XYZ     ", 8);
        r.apply(dir);
        add(1, Side::Sell, 100, 10); // asks 10: [1, 2]; 11: [3]
        add(2, Side::Sell, 100, 10);
        add(3, Side::Sell, 100, 11);
    }
    void add(OrderId ref, Side side, Qty shares, Price price) {
        Event e;
        e.kind = EventKind::AddOrder;
        e.type = 'A';
        e.locate = 7;
        e.ref = ref;
        e.side = side;
        e.shares = shares;
        e.price = price;
        r.apply(e);
    }
    void exec(OrderId ref, Qty shares, std::uint64_t match) {
        Event e;
        e.kind = EventKind::OrderExecuted;
        e.type = 'E';
        e.locate = 7;
        e.ref = ref;
        e.shares = shares;
        e.match = match;
        r.apply(e);
    }
};

TEST_F(MatchingExceptions, NotFirstInQueueIsAppliedDirectly) {
    exec(2, 30, 1); // 2 is behind 1 at the best price
    EXPECT_EQ(r.stats().exc_not_front, 1u);
    EXPECT_EQ(r.stats().matched, 0u);
    EXPECT_TRUE(rec.trades.empty());              // the engine was not asked to match
    EXPECT_EQ(r.book().find(2)->handle->qty, 70); // but the book followed the feed
    EXPECT_EQ(r.book().find(1)->handle->qty, 100);
    ASSERT_EQ(r.stats().issues.size(), 1u);
    EXPECT_EQ(r.stats().issues[0].ref, 2u);
}

TEST_F(MatchingExceptions, NotAtBestPriceIsAppliedDirectly) {
    exec(3, 100, 2); // 11 is behind the best ask of 10
    EXPECT_EQ(r.stats().exc_not_best, 1u);
    EXPECT_FALSE(r.book().contains(3));
}

TEST_F(MatchingExceptions, NotRestingIsRecorded) {
    exec(99, 5, 3);
    EXPECT_EQ(r.stats().exc_not_resting, 1u);
    EXPECT_EQ(r.stats().engine_messages, 3u); // only the three adds
}

TEST_F(MatchingExceptions, FrontOfBestIsMatchedByTheEngine) {
    exec(1, 100, 4); // fully executes the front order
    exec(2, 40, 5);  // now 2 is at the front
    EXPECT_EQ(r.stats().matched, 2u);
    EXPECT_EQ(r.stats().trade_mismatches, 0u);
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[1], (Trade{kAggressorIdBit | 5, 2, 10, 40, 0, Side::Buy}));
    EXPECT_EQ(r.book().find(2)->handle->qty, 60);
}

} // namespace
} // namespace lob
