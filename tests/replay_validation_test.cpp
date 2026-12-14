// M3.4: replay validation and the mismatch report.

#include "lob/replay.hpp"
#include "recording_sink.hpp"

#include <cstdio>
#include <cstring>
#include <gtest/gtest.h>
#include <memory>
#include <string>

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
    r.finish();
}

std::string report_of(const Replayer& r) {
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::tmpfile(), &std::fclose);
    print_report(f.get(), r);
    std::rewind(f.get());
    std::string out;
    char buf[512];
    while (const std::size_t n = std::fread(buf, 1, sizeof buf, f.get())) {
        out.append(buf, n);
    }
    return out;
}

class FixtureFullValidation : public ::testing::TestWithParam<ReplayMode> {};

TEST_P(FixtureFullValidation, NoIssuesWithEveryCheckOnEveryMessage) {
    EventSink null;
    Replayer r(GetParam(), null, "TEST", {.conservation = true, .book_check_every = 1});
    replay_fixture(r);
    const ReplayStats& s = r.stats();
    EXPECT_EQ(s.violations(), 0u);
    EXPECT_TRUE(s.issues.empty());
    EXPECT_EQ(s.cross_checks, s.symbol_messages);
    EXPECT_EQ(s.book_checks, s.symbol_messages + 1); // + finish()
    EXPECT_EQ(s.conservation_checks, s.engine_messages);
    EXPECT_GT(s.conservation_checks, 0u);

    const std::string rep = report_of(r);
    EXPECT_NE(rep.find("Replay: TEST, mode " + std::string(to_string(GetParam()))),
              std::string::npos)
        << rep;
    EXPECT_NE(rep.find("violations          0"), std::string::npos) << rep;
    EXPECT_EQ(rep.find("First "), std::string::npos) << rep; // no issue list
}

INSTANTIATE_TEST_SUITE_P(Modes, FixtureFullValidation,
                         ::testing::Values(ReplayMode::Reconstruction, ReplayMode::Matching),
                         [](const auto& info) { return std::string(to_string(info.param)); });

// Hand-built, deliberately inconsistent feeds.
class InconsistentFeed : public ::testing::Test {
protected:
    RecordingSink rec;
    Replayer r{
        ReplayMode::Reconstruction, rec, "XYZ", {.conservation = true, .book_check_every = 1}};
    std::uint64_t next_ts = 1;

    void SetUp() override {
        Event dir;
        dir.kind = EventKind::StockDirectory;
        dir.type = 'R';
        dir.locate = 3;
        std::memcpy(dir.stock.data(), "XYZ     ", 8);
        r.apply(dir);
        apply(make('A', EventKind::AddOrder, 1, Side::Sell, 100, 10)); // ask 100 @ 10
    }
    Event make(char type, EventKind kind, OrderId ref, Side side = Side::Buy, Qty shares = 0,
               Price price = 0) {
        Event e;
        e.type = type;
        e.kind = kind;
        e.locate = 3;
        e.ts = static_cast<Timestamp>(next_ts++);
        e.ref = ref;
        e.side = side;
        e.shares = shares;
        e.price = price;
        return e;
    }
    void apply(const Event& e) { r.apply(e); }
    std::uint64_t count(IssueKind k) const {
        return r.stats().issue_counts[static_cast<std::size_t>(k)];
    }
};

TEST_F(InconsistentFeed, ExecutionLargerThanRestingIsAReject) {
    apply(make('E', EventKind::OrderExecuted, 1, Side::Buy, 150));
    EXPECT_EQ(count(IssueKind::Reject), 1u);
    EXPECT_EQ(r.stats().rejects_by_reason[static_cast<std::size_t>(RejectReason::InvalidQty)], 1u);
    EXPECT_EQ(r.book().find(1)->handle->qty, 100); // unchanged
    EXPECT_EQ(r.stats().violations(), 1u);
}

TEST_F(InconsistentFeed, DeleteOfUnknownOrderIsAReject) {
    apply(make('D', EventKind::OrderDelete, 99));
    EXPECT_EQ(count(IssueKind::Reject), 1u);
    EXPECT_EQ(r.stats().rejects_by_reason[static_cast<std::size_t>(RejectReason::UnknownId)], 1u);
    ASSERT_EQ(r.stats().issues.size(), 1u);
    EXPECT_EQ(r.stats().issues[0].ref, 99u);
    EXPECT_EQ(r.stats().issues[0].type, 'D');
}

TEST_F(InconsistentFeed, ReplaceOfUnknownOrderIsUnresolvedAndRejected) {
    Event u = make('U', EventKind::OrderReplace, 99, Side::Buy, 10, 9);
    u.new_ref = 100;
    apply(u);
    EXPECT_EQ(count(IssueKind::Unresolved), 1u);
    EXPECT_EQ(count(IssueKind::Reject), 1u); // the cancel half
    EXPECT_FALSE(r.book().contains(100));
}

TEST_F(InconsistentFeed, CrossingAddTradesInReconstructionMode) {
    apply(make('A', EventKind::AddOrder, 2, Side::Buy, 40, 11)); // bid 11 crosses ask 10
    EXPECT_EQ(count(IssueKind::ReconstructionTrade), 1u);
    EXPECT_EQ(r.stats().engine_trades, 1u);
    EXPECT_EQ(count(IssueKind::Crossed), 0u); // the engine matched, so the book is not crossed
    EXPECT_EQ(count(IssueKind::Conservation), 0u);
    EXPECT_EQ(count(IssueKind::BookInvariant), 0u);
}

TEST_F(InconsistentFeed, ReportListsIssuesWithTimes) {
    apply(make('D', EventKind::OrderDelete, 99));
    r.finish();
    const std::string rep = report_of(r);
    EXPECT_NE(rep.find("violations          1"), std::string::npos) << rep;
    EXPECT_NE(rep.find("engine reject (reference does not resolve)"), std::string::npos) << rep;
    EXPECT_NE(rep.find("First 1 issues"), std::string::npos) << rep;
    EXPECT_NE(rep.find("D ref 99: CANCEL rejected: UNKNOWN_ID"), std::string::npos) << rep;
}

TEST(ReplayValidation, PriorityExceptionsAreNotViolations) {
    EXPECT_FALSE(is_violation(IssueKind::NotFirstInQueue));
    EXPECT_FALSE(is_violation(IssueKind::NotBestPrice));
    EXPECT_FALSE(is_violation(IssueKind::NotResting));
    EXPECT_TRUE(is_violation(IssueKind::TradeMismatch));
    EXPECT_TRUE(is_violation(IssueKind::Reject));
    EXPECT_TRUE(is_violation(IssueKind::BookInvariant));
}

} // namespace
} // namespace lob
