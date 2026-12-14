#include "reference_engine.hpp"

#include "book_snapshot.hpp"
#include "lob/csv_parser.hpp"
#include "lob/matching_engine.hpp"
#include "recording_sink.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

namespace lob {
namespace {

using M = OrderMsg;

// ---------------------------------------------------------------------------
// The reference engine on its own: hand-specified expectations.
// ---------------------------------------------------------------------------

class Reference : public ::testing::Test {
protected:
    RecordingSink rec;
    ReferenceEngine ref{rec};

    void setup(std::initializer_list<OrderMsg> msgs) {
        for (const auto& m : msgs) {
            ref.process(m);
        }
        rec.clear();
    }
};

TEST_F(Reference, PriceThenTimePriority) {
    setup({M::limit(1, Side::Sell, 102, 5), M::limit(2, Side::Sell, 101, 5),
           M::limit(3, Side::Sell, 101, 5)});
    ref.process(M::limit(9, Side::Buy, 102, 12));
    ASSERT_EQ(rec.trades.size(), 3u);
    EXPECT_EQ(rec.trades[0], (Trade{9, 2, 101, 5, 0, Side::Buy})); // best price, earliest
    EXPECT_EQ(rec.trades[1], (Trade{9, 3, 101, 5, 0, Side::Buy}));
    EXPECT_EQ(rec.trades[2], (Trade{9, 1, 102, 2, 0, Side::Buy}));
    EXPECT_EQ(rec.seq, "ATTTB");
}

TEST_F(Reference, PartialFillKeepsPriority) {
    setup({M::limit(1, Side::Buy, 100, 10), M::limit(2, Side::Buy, 100, 10),
           M::market(3, Side::Sell, 4)});
    ref.process(M::market(4, Side::Sell, 8));
    ASSERT_EQ(rec.trades.size(), 2u);
    EXPECT_EQ(rec.trades[0], (Trade{4, 1, 100, 6, 0, Side::Sell}));
    EXPECT_EQ(rec.trades[1], (Trade{4, 2, 100, 2, 0, Side::Sell}));
}

TEST_F(Reference, LimitRemainderRestsMarketRemainderCancelled) {
    setup({M::limit(1, Side::Sell, 100, 5)});
    ref.process(M::limit(2, Side::Buy, 100, 8));
    EXPECT_EQ(ref.top(), (TopOfBook{{100, 3}, {}}));
    rec.clear();
    ref.process(M::market(3, Side::Sell, 10));
    EXPECT_EQ(rec.seq, "ATCB");
    EXPECT_EQ(rec.cancels, (std::vector<CancelEvent>{{3, 7, CancelReason::MarketUnfilled}}));
    EXPECT_EQ(ref.order_count(), 0u);
}

TEST_F(Reference, CancelAndRejects) {
    setup({M::limit(1, Side::Buy, 100, 5), M::limit(2, Side::Buy, 100, 5)});
    ref.process(M::cancel(1));
    EXPECT_EQ(rec.seq, "ACB");
    EXPECT_EQ(ref.snapshot().bids,
              (std::vector<LevelSnapshot>{{100, 5, {{2, 5}}}}));
    rec.clear();
    ref.process(M::cancel(1));
    ref.process(M::limit(2, Side::Sell, 100, 1));
    ref.process(M::limit(3, Side::Buy, 0, 1));
    ref.process(M::market(4, Side::Buy, 0));
    EXPECT_EQ(rec.rejects, (std::vector<RejectEvent>{{1, RejectReason::UnknownId},
                                                     {2, RejectReason::DuplicateId},
                                                     {3, RejectReason::InvalidPrice},
                                                     {4, RejectReason::InvalidQty}}));
}

TEST_F(Reference, SnapshotOrdersLevelsBestFirstAndFifo) {
    setup({M::limit(1, Side::Buy, 99, 1), M::limit(2, Side::Buy, 101, 2),
           M::limit(3, Side::Buy, 99, 3), M::limit(4, Side::Sell, 105, 4),
           M::limit(5, Side::Sell, 103, 5)});
    const BookSnapshot expected{
        {{101, 2, {{2, 2}}}, {99, 4, {{1, 1}, {3, 3}}}},
        {{103, 5, {{5, 5}}}, {105, 4, {{4, 4}}}},
    };
    EXPECT_EQ(ref.snapshot(), expected);
}

// ---------------------------------------------------------------------------
// Reference vs real engine on the hand-written fixture: identical events and
// identical book after every message.
// ---------------------------------------------------------------------------

std::vector<OrderMsg> load_fixture(const std::string& path) {
    std::ifstream in(path);
    EXPECT_TRUE(in) << "cannot open " << path;
    std::vector<OrderMsg> msgs;
    std::string line;
    while (std::getline(in, line)) {
        const CsvLine p = parse_csv_order(line);
        EXPECT_NE(p.kind, CsvLineKind::Error) << line;
        if (p.kind == CsvLineKind::Order) {
            msgs.push_back(p.msg);
        }
    }
    return msgs;
}

void expect_same_events(const RecordingSink& a, const RecordingSink& b) {
    EXPECT_EQ(a.seq, b.seq);
    EXPECT_EQ(a.accepted, b.accepted);
    EXPECT_EQ(a.trades, b.trades);
    EXPECT_EQ(a.cancels, b.cancels);
    EXPECT_EQ(a.rejects, b.rejects);
    EXPECT_EQ(a.tops, b.tops);
}

TEST(ReferenceVsEngine, BasicFixtureMatchesMessageByMessage) {
    const auto msgs = load_fixture(std::string(LOB_FIXTURE_DIR) + "/orders/basic.csv");
    ASSERT_FALSE(msgs.empty());

    RecordingSink eng_rec, ref_rec;
    MatchingEngine engine(eng_rec);
    ReferenceEngine ref(ref_rec);

    for (std::size_t i = 0; i < msgs.size(); ++i) {
        SCOPED_TRACE("message #" + std::to_string(i + 1));
        engine.process(msgs[i]);
        ref.process(msgs[i]);
        expect_same_events(eng_rec, ref_rec);
        EXPECT_EQ(snapshot(engine.book()), ref.snapshot());
        EXPECT_EQ(engine.book().top(), ref.top());
    }
    EXPECT_FALSE(eng_rec.trades.empty()); // the fixture does exercise matching
}

} // namespace
} // namespace lob
