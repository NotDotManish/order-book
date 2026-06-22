#include "book_snapshot.hpp"
#include "lob/invariants.hpp"
#include "lob/itch_decoder.hpp"
#include "lob/matching_engine.hpp"
#include "recording_sink.hpp"

#include <cstdio>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <vector>

namespace lob::itch {
namespace {

constexpr std::uint16_t kTest = 1; // stock locate of TEST in the fixture
constexpr std::uint16_t kOthr = 2;

Timestamp at(int hh, int mm, int ss = 0) {
    return ((static_cast<Timestamp>(hh) * 60 + mm) * 60 + ss) * 1'000'000'000;
}

std::vector<Event> fixture_events() {
    const std::string path = std::string(LOB_FIXTURE_DIR) + "/itch/basic_session.itch";
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(path.c_str(), "rb"), &std::fclose);
    EXPECT_TRUE(f) << path;
    std::vector<Event> out;
    if (!f) {
        return out;
    }
    FrameReader r(f.get());
    std::span<const std::uint8_t> msg;
    while (r.next(msg) == FrameReader::Status::Ok) {
        out.push_back(decode(msg));
    }
    return out;
}

// Message n (1-based, as listed in make_fixtures.py).
const Event& nth(const std::vector<Event>& ev, std::size_t n) {
    return ev.at(n - 1);
}

TEST(ItchDecoder, DecodesEveryFixtureMessage) {
    const auto ev = fixture_events();
    ASSERT_EQ(ev.size(), 30u);
    for (const auto& e : ev) {
        EXPECT_NE(e.kind, EventKind::Malformed) << "type " << e.type;
    }

    EXPECT_EQ(nth(ev, 1).kind, EventKind::SystemEvent);
    EXPECT_EQ(nth(ev, 1).code, 'O');
    EXPECT_EQ(nth(ev, 1).locate, 0u);

    EXPECT_EQ(nth(ev, 2).kind, EventKind::StockDirectory);
    EXPECT_EQ(nth(ev, 2).symbol(), "TEST");
    EXPECT_EQ(nth(ev, 2).locate, kTest);
    EXPECT_EQ(nth(ev, 3).symbol(), "OTHR");

    const Event& a1 = nth(ev, 6); // A ref 1, B 100 @ 100.00
    EXPECT_EQ(a1.kind, EventKind::AddOrder);
    EXPECT_EQ(a1.type, 'A');
    EXPECT_EQ(a1.ts, at(4, 1));
    EXPECT_EQ(a1.ref, 1u);
    EXPECT_EQ(a1.side, Side::Buy);
    EXPECT_EQ(a1.shares, 100);
    EXPECT_EQ(a1.price, 1'000'000);
    EXPECT_EQ(a1.symbol(), "TEST");

    EXPECT_EQ(nth(ev, 9).locate, kOthr); // A ref 4 belongs to OTHR
    EXPECT_EQ(nth(ev, 9).symbol(), "OTHR");

    const Event& f3 = nth(ev, 8); // F ref 3, S 150 @ 100.02 (with MPID)
    EXPECT_EQ(f3.kind, EventKind::AddOrder);
    EXPECT_EQ(f3.type, 'F');
    EXPECT_EQ(f3.side, Side::Sell);
    EXPECT_EQ(f3.shares, 150);
    EXPECT_EQ(f3.price, 1'000'200);

    const Event& e3 = nth(ev, 13); // E ref 3, 50, match 1001
    EXPECT_EQ(e3.kind, EventKind::OrderExecuted);
    EXPECT_EQ(e3.ref, 3u);
    EXPECT_EQ(e3.shares, 50);
    EXPECT_EQ(e3.match, 1001u);

    const Event& c1 = nth(ev, 14); // C ref 1, 30 @ 99.995, printable
    EXPECT_EQ(c1.kind, EventKind::OrderExecutedWithPrice);
    EXPECT_EQ(c1.ref, 1u);
    EXPECT_EQ(c1.shares, 30);
    EXPECT_EQ(c1.match, 1002u);
    EXPECT_TRUE(c1.printable);
    EXPECT_EQ(c1.price, 999'950);

    const Event& x2 = nth(ev, 15); // X ref 2, 50
    EXPECT_EQ(x2.kind, EventKind::OrderCancel);
    EXPECT_EQ(x2.ref, 2u);
    EXPECT_EQ(x2.shares, 50);

    const Event& u5 = nth(ev, 16); // U 5 -> 6, 80 @ 100.01
    EXPECT_EQ(u5.kind, EventKind::OrderReplace);
    EXPECT_EQ(u5.ref, 5u);
    EXPECT_EQ(u5.new_ref, 6u);
    EXPECT_EQ(u5.shares, 80);
    EXPECT_EQ(u5.price, 1'000'100);

    const Event& p = nth(ev, 17); // P hidden trade, B 25 @ 100.015, match 1003
    EXPECT_EQ(p.kind, EventKind::Trade);
    EXPECT_EQ(p.ref, 0u);
    EXPECT_EQ(p.side, Side::Buy);
    EXPECT_EQ(p.shares, 25);
    EXPECT_EQ(p.price, 1'000'150);
    EXPECT_EQ(p.match, 1003u);

    const Event& d1 = nth(ev, 19);
    EXPECT_EQ(d1.kind, EventKind::OrderDelete);
    EXPECT_EQ(d1.ref, 1u);

    EXPECT_EQ(nth(ev, 21).kind, EventKind::TradingAction);
    EXPECT_EQ(nth(ev, 21).code, 'H');
    EXPECT_EQ(nth(ev, 22).code, 'T');

    EXPECT_EQ(nth(ev, 25).kind, EventKind::BrokenTrade);
    EXPECT_EQ(nth(ev, 25).match, 1004u);
    EXPECT_EQ(nth(ev, 26).kind, EventKind::Other); // NOII
    EXPECT_EQ(nth(ev, 11).kind, EventKind::Other); // Reg SHO

    const Event& q = nth(ev, 28); // closing cross 1000 @ 100.02
    EXPECT_EQ(q.kind, EventKind::CrossTrade);
    EXPECT_EQ(q.shares, 1000);
    EXPECT_EQ(q.price, 1'000'200);
    EXPECT_EQ(q.match, 1007u);
    EXPECT_EQ(q.code, 'C');

    std::string sys;
    for (const auto& e : ev) {
        if (e.kind == EventKind::SystemEvent) {
            sys += e.code;
        }
    }
    EXPECT_EQ(sys, "OSQMEC");
}

TEST(ItchDecoder, Malformed) {
    // Too short for a header.
    const std::vector<std::uint8_t> tiny = {'A', 0, 1};
    EXPECT_EQ(decode(tiny).kind, EventKind::Malformed);

    // Known type, wrong length.
    std::vector<std::uint8_t> a(36, 0);
    a[0] = 'A';
    a[19] = 'B';
    EXPECT_EQ(decode(a).kind, EventKind::AddOrder);
    a.pop_back();
    EXPECT_EQ(decode(a).kind, EventKind::Malformed);

    // Invalid side byte.
    std::vector<std::uint8_t> bad_side(36, 0);
    bad_side[0] = 'A';
    bad_side[19] = 'Z';
    EXPECT_EQ(decode(bad_side).kind, EventKind::Malformed);

    // Unknown type of any length is "Other", not malformed.
    const std::vector<std::uint8_t> unknown = {'?', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2};
    EXPECT_EQ(decode(unknown).kind, EventKind::Other);
}

TEST(ItchDecoder, PricesAreUnsigned32Bit) {
    // Price(4) is an unsigned 32-bit field: 0xFFFFFFFF must not come out negative.
    std::vector<std::uint8_t> a(36, 0);
    a[0] = 'A';
    a[19] = 'S';
    a[32] = a[33] = a[34] = a[35] = 0xFF;
    a[20] = a[21] = a[22] = a[23] = 0xFF; // shares too
    const Event e = decode(a);
    EXPECT_EQ(e.price, 4'294'967'295LL);
    EXPECT_EQ(e.shares, 4'294'967'295LL); // above kMaxOrderQty: the engine will reject it
}

// ---------------------------------------------------------------------------
// reconstruction_ops
// ---------------------------------------------------------------------------

TEST(ReconstructionOps, MapsEachKind) {
    OrderBook book;
    book.add(5, Side::Sell, 1'000'300, 100);

    Event add;
    add.kind = EventKind::AddOrder;
    add.ref = 9;
    add.side = Side::Buy;
    add.shares = 10;
    add.price = 1'000'000;
    add.ts = 7;
    auto ops = reconstruction_ops(add, book);
    ASSERT_EQ(ops.count, 1u);
    EXPECT_EQ(ops.msgs[0], OrderMsg::limit(9, Side::Buy, 1'000'000, 10, 7));

    for (const EventKind k :
         {EventKind::OrderExecuted, EventKind::OrderExecutedWithPrice, EventKind::OrderCancel}) {
        Event e;
        e.kind = k;
        e.ref = 5;
        e.shares = 30;
        ops = reconstruction_ops(e, book);
        ASSERT_EQ(ops.count, 1u);
        EXPECT_EQ(ops.msgs[0], OrderMsg::reduce(5, 30)) << to_string(k);
    }

    Event del;
    del.kind = EventKind::OrderDelete;
    del.ref = 5;
    ops = reconstruction_ops(del, book);
    ASSERT_EQ(ops.count, 1u);
    EXPECT_EQ(ops.msgs[0], OrderMsg::cancel(5));

    Event rep; // side comes from the original resting order
    rep.kind = EventKind::OrderReplace;
    rep.ref = 5;
    rep.new_ref = 6;
    rep.shares = 80;
    rep.price = 1'000'100;
    ops = reconstruction_ops(rep, book);
    ASSERT_EQ(ops.count, 2u);
    EXPECT_FALSE(ops.unresolved);
    EXPECT_EQ(ops.msgs[0], OrderMsg::cancel(5));
    EXPECT_EQ(ops.msgs[1], OrderMsg::limit(6, Side::Sell, 1'000'100, 80));

    for (const EventKind k : {EventKind::Trade, EventKind::CrossTrade, EventKind::BrokenTrade,
                              EventKind::SystemEvent, EventKind::StockDirectory,
                              EventKind::TradingAction, EventKind::Other, EventKind::Malformed}) {
        Event e;
        e.kind = k;
        e.ref = 5;
        EXPECT_EQ(reconstruction_ops(e, book).count, 0u) << to_string(k);
    }
}

TEST(ReconstructionOps, ReplaceOfUnknownOrderIsUnresolved) {
    const OrderBook book;
    Event rep;
    rep.kind = EventKind::OrderReplace;
    rep.ref = 42;
    rep.new_ref = 43;
    rep.shares = 1;
    rep.price = 1;
    const auto ops = reconstruction_ops(rep, book);
    EXPECT_TRUE(ops.unresolved);
    ASSERT_EQ(ops.count, 1u); // the cancel (which the engine will reject as UnknownId)
    EXPECT_EQ(ops.msgs[0], OrderMsg::cancel(42));
}

// Replays the fixture's TEST messages in reconstruction mode through the engine,
// checking invariants after every engine message, and compares the book with
// the expected state noted in make_fixtures.py.
TEST(ReconstructionOps, ReplaysFixtureSessionToExpectedBook) {
    const auto ev = fixture_events();
    RecordingSink rec;
    ConservationChecker checker(&rec);
    MatchingEngine engine(checker);
    std::size_t applied = 0;
    TopOfBook after_replace{};

    for (std::size_t i = 0; i < ev.size(); ++i) {
        const Event& e = ev[i];
        if (e.locate != kTest) {
            continue; // OTHR and market-wide messages are not TEST's book
        }
        const BookOps ops = reconstruction_ops(e, engine.book());
        EXPECT_FALSE(ops.unresolved) << "message " << i + 1;
        for (const OrderMsg& m : ops.view()) {
            checker.begin(m, engine.book());
            engine.process(m);
            ++applied;
            if (const auto err = checker.end(engine.book())) {
                ADD_FAILURE() << "message " << i + 1 << ": " << *err;
            }
            if (const auto err = check_book(engine.book())) {
                ADD_FAILURE() << "message " << i + 1 << ": " << *err;
            }
        }
        if (i + 1 == 16) { // just after the replace
            after_replace = engine.book().top();
        }
    }

    // 5 adds (A1 A2 F3 A5 A7) + 5 reduces (E3 C1 X2 E6 E3) + replace (2 ops) + 1 delete.
    EXPECT_EQ(applied, 13u);
    EXPECT_TRUE(rec.rejects.empty());
    EXPECT_TRUE(rec.trades.empty()); // the feed's own book never crosses: our engine must not match
    EXPECT_EQ(after_replace, (TopOfBook{{1'000'000, 70}, {1'000'100, 80}}));

    const BookSnapshot expected{
        {{999'900, 150, {{2, 150}}}},
        {{1'000'200, 40, {{7, 40}}}},
    };
    EXPECT_EQ(snapshot(engine.book()), expected);
}

} // namespace
} // namespace lob::itch
