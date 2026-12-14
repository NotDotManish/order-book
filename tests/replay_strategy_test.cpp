// M5.4: strategy orders resting in the replay's engine alongside the feed.
// Hand-built ITCH events; matching mode.

#include "book_snapshot.hpp"
#include "lob/replay.hpp"
#include "recording_sink.hpp"

#include <cstring>
#include <gtest/gtest.h>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace lob {
namespace {

using itch::Event;
using itch::EventKind;

constexpr OrderId kQuote1 = kStrategyIdBase + 1;
constexpr OrderId kQuote2 = kStrategyIdBase + 2;

class StrategyFills : public ::testing::Test {
protected:
    RecordingSink rec;
    Replayer r{ReplayMode::Matching, rec, "XYZ", {.conservation = true, .book_check_every = 1}};
    Timestamp now = 1;

    void SetUp() override {
        Event dir;
        dir.kind = EventKind::StockDirectory;
        dir.type = 'R';
        dir.locate = 4;
        std::memcpy(dir.stock.data(), "XYZ     ", 8);
        r.apply(dir);
    }
    Event ev(EventKind kind, char type, OrderId ref, Side side = Side::Buy, Qty shares = 0,
             Price price = 0) {
        Event e;
        e.kind = kind;
        e.type = type;
        e.locate = 4;
        e.ts = now++;
        e.ref = ref;
        e.side = side;
        e.shares = shares;
        e.price = price;
        return e;
    }
    void add(OrderId ref, Side side, Qty shares, Price price) {
        r.apply(ev(EventKind::AddOrder, 'A', ref, side, shares, price));
    }
    void exec(OrderId ref, Qty shares, std::uint64_t match) {
        Event e = ev(EventKind::OrderExecuted, 'E', ref, Side::Buy, shares);
        e.match = match;
        r.apply(e);
    }
    void quote(OrderId id, Side side, Price price, Qty qty) {
        r.submit(OrderMsg::limit(id, side, price, qty, now++));
    }
    Qty qty_of(OrderId id) const {
        const auto* loc = r.book().find(id);
        return loc == nullptr ? 0 : loc->handle->qty;
    }
    std::vector<Trade> strategy_trades() const {
        std::vector<Trade> out;
        for (const Trade& t : rec.trades) {
            if (is_strategy_id(t.resting_id)) {
                out.push_back(t);
            }
        }
        return out;
    }
    void expect_clean() const {
        EXPECT_EQ(r.stats().violations(), 0u);
        EXPECT_EQ(r.stats().trade_mismatches, 0u);
        EXPECT_EQ(r.stats().engine_rejects, 0u);
    }
};

TEST_F(StrategyFills, BehindTheExecutedOrderInQueueGetsNothing) {
    add(1, Side::Sell, 100, 1000);
    quote(kQuote1, Side::Sell, 1000, 50); // joins the back of the level
    exec(1, 60, 7);
    EXPECT_TRUE(strategy_trades().empty());
    EXPECT_EQ(qty_of(1), 40);
    EXPECT_EQ(qty_of(kQuote1), 50);
    EXPECT_EQ(r.stats().matched, 1u);
    expect_clean();
}

TEST_F(StrategyFills, AheadInQueueFillsFirstAndTheFeedOrderStillExecutesInFull) {
    quote(kQuote1, Side::Sell, 1000, 50); // first at 10.00
    add(1, Side::Sell, 100, 1000);
    exec(1, 30, 7); // the feed says ref 1 executed 30
    const auto st = strategy_trades();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_EQ(st[0], (Trade{kAggressorIdBit | 7, kQuote1, 1000, 30, st[0].ts, Side::Buy}));
    EXPECT_EQ(qty_of(kQuote1), 20);
    EXPECT_EQ(qty_of(1), 70); // 100 - 30, exactly as the feed says (no market impact)
    EXPECT_EQ(r.stats().matched, 1u);
    EXPECT_EQ(r.stats().strategy_fills_on_executions, 1u);
    expect_clean();
}

TEST_F(StrategyFills, BetterPricedQuoteFillsFirst) {
    add(1, Side::Sell, 100, 1000);
    quote(kQuote1, Side::Sell, 999, 50); // inside the spread, better than the feed's best ask
    exec(1, 60, 8);                      // ref 1 is still first among the feed's orders
    const auto st = strategy_trades();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_EQ(std::make_tuple(st[0].price, st[0].qty), std::make_tuple(999, 50)); // at our price
    EXPECT_FALSE(r.book().contains(kQuote1));
    EXPECT_EQ(qty_of(1), 40); // 100 - 60
    EXPECT_EQ(r.stats().matched, 1u);
    EXPECT_EQ(r.stats().exc_not_best, 0u); // our order does not make ref 1 "not at best"
    expect_clean();
}

TEST_F(StrategyFills, PriorityExceptionsIgnoreStrategyOrders) {
    add(1, Side::Sell, 100, 1000);
    add(2, Side::Sell, 100, 1000);
    quote(kQuote1, Side::Sell, 999, 50);
    exec(2, 10, 9); // 2 is behind 1: a real exception, applied directly; no strategy fill
    EXPECT_EQ(r.stats().exc_not_front, 1u);
    EXPECT_TRUE(strategy_trades().empty());
    EXPECT_EQ(qty_of(2), 90);
    expect_clean();
}

TEST_F(StrategyFills, FeedOrderPricedThroughAQuoteFillsItAndRestsInFull) {
    add(1, Side::Buy, 100, 990);
    add(2, Side::Sell, 100, 1010);
    quote(kQuote1, Side::Buy, 1000, 50); // our bid inside the spread
    add(3, Side::Sell, 30, 1000);        // a seller adds at our price: it would have hit us
    const auto st = strategy_trades();
    ASSERT_EQ(st.size(), 1u);
    EXPECT_EQ(std::make_tuple(st[0].price, st[0].qty, st[0].aggressor_side),
              std::make_tuple(1000, 30, Side::Sell));
    EXPECT_FALSE(
        r.book().contains(kQuote1)); // the rest of our bid (20) is priced through: cancelled
    EXPECT_EQ(r.stats().strategy_orders_crossed_out, 1u);
    EXPECT_EQ(qty_of(3), 30); // the feed's order rests with its full size
    EXPECT_EQ(r.book().best_bid().price, 990);
    EXPECT_EQ(r.book().best_ask().price, 1000);
    EXPECT_EQ(r.stats().strategy_fills_on_crossing_adds, 1u);
    expect_clean();
}

TEST_F(StrategyFills, CrossingFeedOrderLargerThanTheQuotes) {
    add(2, Side::Sell, 100, 1010);
    quote(kQuote1, Side::Buy, 1001, 20);
    quote(kQuote2, Side::Buy, 1000, 20);
    add(3, Side::Sell, 100, 999); // through both quotes
    const auto st = strategy_trades();
    ASSERT_EQ(st.size(), 2u);
    EXPECT_EQ(std::make_tuple(st[0].resting_id, st[0].price),
              std::make_tuple(kQuote1, 1001)); // best price first
    EXPECT_EQ(std::make_tuple(st[1].resting_id, st[1].price), std::make_tuple(kQuote2, 1000));
    EXPECT_EQ(qty_of(3), 100);
    EXPECT_EQ(r.stats().strategy_orders_crossed_out, 0u); // both fully filled
    expect_clean();
}

TEST_F(StrategyFills, ReplaceThroughAQuoteIsAFeedOrderToo) {
    add(2, Side::Sell, 100, 1010);
    quote(kQuote1, Side::Buy, 1000, 20);
    Event u = ev(EventKind::OrderReplace, 'U', 2, Side::Sell, 100, 1000); // ask moves onto our bid
    u.new_ref = 5;
    r.apply(u);
    ASSERT_EQ(strategy_trades().size(), 1u);
    EXPECT_EQ(qty_of(5), 100);
    expect_clean();
}

TEST_F(StrategyFills, StrategyRejectsAreNotViolations) {
    quote(kQuote1, Side::Sell, 1000, 10);
    r.submit(OrderMsg::cancel(kQuote1));
    r.submit(OrderMsg::cancel(kQuote1)); // already gone
    EXPECT_EQ(r.stats().strategy_rejects, 1u);
    EXPECT_EQ(r.stats().violations(), 0u);
}

TEST_F(StrategyFills, SubmitValidation) {
    add(1, Side::Sell, 100, 1000);
    EXPECT_THROW(r.submit(OrderMsg::limit(42, Side::Buy, 900, 10)),
                 std::invalid_argument); // feed-range id
    EXPECT_THROW(r.submit(OrderMsg::limit(kAggressorIdBit | 1, Side::Buy, 900, 10)),
                 std::invalid_argument);
    EXPECT_THROW(r.submit(OrderMsg::market(kQuote1, Side::Buy, 10)), std::invalid_argument);
    EXPECT_THROW(r.submit(OrderMsg::limit(kQuote1, Side::Buy, 1000, 10)),
                 std::invalid_argument); // would cross
    EXPECT_NO_THROW(r.submit(OrderMsg::limit(kQuote1, Side::Buy, 999, 10)));

    EventSink null;
    Replayer recon(ReplayMode::Reconstruction, null, "XYZ");
    EXPECT_THROW(recon.submit(OrderMsg::limit(kQuote2, Side::Buy, 999, 10)), std::logic_error);
}

TEST_F(StrategyFills, ReportShowsTheStrategySection) {
    quote(kQuote1, Side::Sell, 1000, 50);
    add(1, Side::Sell, 100, 1000);
    exec(1, 30, 7);
    r.finish();
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::tmpfile(), &std::fclose);
    print_report(f.get(), r);
    std::rewind(f.get());
    char buf[4096] = {};
    ASSERT_GT(std::fread(buf, 1, sizeof buf - 1, f.get()),
              0u); // glibc marks fread warn_unused_result
    EXPECT_NE(
        std::string(buf).find("fills               1 (30 shares): 1 ahead of executed orders"),
        std::string::npos)
        << buf;
}

} // namespace
} // namespace lob
