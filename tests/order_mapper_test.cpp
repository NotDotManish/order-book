// M4.5: OrderMapper produces exactly the engine input of reconstruction mode,
// without access to the book.

#include "lob/order_mapper.hpp"
#include "lob/replay.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace lob {
namespace {

using itch::Event;
using itch::EventKind;
using itch::OrderMapper;

std::vector<Event> fixture_events() {
    const std::string path = std::string(LOB_FIXTURE_DIR) + "/itch/basic_session.itch";
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(path.c_str(), "rb"), &std::fclose);
    std::vector<Event> out;
    if (!f) {
        ADD_FAILURE() << path;
        return out;
    }
    itch::FrameReader reader(f.get());
    std::span<const std::uint8_t> msg;
    while (reader.next(msg) == itch::FrameReader::Status::Ok) {
        out.push_back(itch::decode(msg));
    }
    return out;
}

std::vector<OrderMsg> map_all(OrderMapper& mapper, const std::vector<Event>& events) {
    std::vector<OrderMsg> out;
    for (const Event& e : events) {
        const itch::BookOps ops = mapper.map(e);
        for (const OrderMsg& m : ops.view()) {
            out.push_back(m);
        }
    }
    return out;
}

std::vector<OrderMsg> replayer_stream(const std::vector<Event>& events, const std::string& symbol) {
    EventSink null;
    Replayer r(ReplayMode::Reconstruction, null, symbol);
    std::vector<OrderMsg> out;
    r.record_to(&out);
    for (const Event& e : events) {
        r.apply(e);
    }
    return out;
}

TEST(OrderMapper, SameStreamAsReconstructionReplayOnFixture) {
    const auto events = fixture_events();
    for (const std::string symbol : {"TEST", "OTHR", ""}) {
        SCOPED_TRACE("symbol '" + symbol + "'");
        OrderMapper mapper(symbol);
        const auto mapped = map_all(mapper, events);
        EXPECT_EQ(mapped, replayer_stream(events, symbol));
        EXPECT_EQ(mapper.unresolved, 0u);
    }
    OrderMapper test("TEST");
    (void)map_all(test, events);
    EXPECT_EQ(test.locate(), 1u);
    EXPECT_EQ(test.symbol_messages, 21u);
    EXPECT_EQ(test.live_orders(), 2u); // refs 2 and 7, as in the final book
}

// Hand-built feed covering the index's edge cases, including inconsistent
// events the engine rejects: the mapper must track the engine's book anyway.
class MapperEdgeCases : public ::testing::Test {
protected:
    std::vector<Event> events;

    void SetUp() override {
        Event dir;
        dir.kind = EventKind::StockDirectory;
        dir.locate = 5;
        std::memcpy(dir.stock.data(), "XYZ     ", 8);
        events.push_back(dir);
    }
    Event& add(EventKind kind, OrderId ref, Qty shares = 0, Price price = 0, Side side = Side::Buy,
               OrderId new_ref = 0) {
        Event e;
        e.kind = kind;
        e.locate = 5;
        e.ts = static_cast<Timestamp>(events.size());
        e.ref = ref;
        e.shares = shares;
        e.price = price;
        e.side = side;
        e.new_ref = new_ref;
        events.push_back(e);
        return events.back();
    }
};

TEST_F(MapperEdgeCases, MatchesReplayEvenOnInconsistentFeed) {
    add(EventKind::AddOrder, 1, 100, 50, Side::Sell);
    add(EventKind::AddOrder, 1, 70, 49, Side::Buy);          // duplicate ref: engine rejects
    add(EventKind::OrderReplace, 1, 80, 51, {}, 2);           // must use side Sell (the original)
    add(EventKind::OrderExecuted, 2, 200);                    // over-execution: rejected, 2 keeps 80
    add(EventKind::OrderReplace, 2, 10, 52, {}, 3);           // so 2 is still replaceable
    add(EventKind::AddOrder, 4, 0, 50, Side::Buy);            // zero shares: rejected, not indexed
    add(EventKind::OrderReplace, 4, 5, 50, {}, 5);            // unresolved
    add(EventKind::OrderCancel, 3, 10);                       // fully removed
    add(EventKind::OrderReplace, 3, 5, 50, {}, 6);            // unresolved: 3 is gone
    add(EventKind::AddOrder, 7, 30, 0, Side::Buy);            // price 0: rejected, not indexed
    add(EventKind::OrderReplace, 7, 30, 10, {}, 8);           // unresolved

    OrderMapper mapper("XYZ");
    const auto mapped = map_all(mapper, events);
    EXPECT_EQ(mapped, replayer_stream(events, "XYZ"));
    EXPECT_EQ(mapper.unresolved, 3u);
    EXPECT_EQ(mapper.live_orders(), 0u);
    ASSERT_GE(mapped.size(), 4u);
    EXPECT_EQ(mapped[3], OrderMsg::limit(2, Side::Sell, 51, 80, 3)); // side from the original
}

TEST_F(MapperEdgeCases, OtherSymbolsAndAdminMessagesProduceNothing) {
    Event other;
    other.kind = EventKind::AddOrder;
    other.locate = 6;
    other.ref = 1;
    other.shares = 10;
    other.price = 10;
    events.push_back(other);
    add(EventKind::Other, 0);
    OrderMapper mapper("XYZ");
    EXPECT_TRUE(map_all(mapper, events).empty());
    EXPECT_EQ(mapper.symbol_messages, 2u); // directory + admin event
}

} // namespace
} // namespace lob
