// M3.6: end-to-end replay tests on the committed hand-written ITCH fixture
// (data/fixtures/itch/make_fixtures.py): the book after every message, the
// itch_extract output, every byte prefix of the file, and a corrupted copy.

#include "lob/replay.hpp"

#include "book_snapshot.hpp"
#include "recording_sink.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace lob {
namespace {

using Bytes = std::vector<std::uint8_t>;
using FilePtr = std::unique_ptr<std::FILE, int (*)(std::FILE*)>;

Bytes read_fixture(const std::string& name) {
    const std::string path = std::string(LOB_FIXTURE_DIR) + "/itch/" + name;
    FilePtr f(std::fopen(path.c_str(), "rb"), &std::fclose);
    Bytes out;
    if (!f) {
        ADD_FAILURE() << "cannot open " << path;
        return out;
    }
    std::uint8_t buf[4096];
    while (const std::size_t n = std::fread(buf, 1, sizeof buf, f.get())) {
        out.insert(out.end(), buf, buf + n);
    }
    return out;
}

// Offsets where each message ends (the file is a sequence of 2-byte big-endian
// length + message).
std::vector<std::size_t> message_ends(const Bytes& b) {
    std::vector<std::size_t> ends;
    std::size_t at = 0;
    while (at + 2 <= b.size()) {
        at += 2 + ((std::size_t{b[at]} << 8) | b[at + 1]);
        ends.push_back(at);
    }
    return ends;
}

struct Result {
    itch::FrameReader::Status status;
    std::uint64_t frames = 0;
};

// Feeds `bytes` through the real FrameReader into each replayer, then finish().
Result replay_bytes(const Bytes& bytes, std::initializer_list<Replayer*> rs) {
    FilePtr f(std::tmpfile(), &std::fclose);
    EXPECT_TRUE(f);
    std::fwrite(bytes.data(), 1, bytes.size(), f.get());
    std::rewind(f.get());
    itch::FrameReader reader(f.get(), 64); // small buffer: exercise refills
    std::span<const std::uint8_t> msg;
    Result res{};
    while ((res.status = reader.next(msg)) == itch::FrameReader::Status::Ok) {
        ++res.frames;
        for (Replayer* r : rs) {
            r->on_message(msg);
        }
    }
    for (Replayer* r : rs) {
        r->finish();
    }
    return res;
}

constexpr ValidationOptions kStrict{.conservation = true, .book_check_every = 1};

// --- expected TEST book after each message (as annotated in make_fixtures.py)

LevelSnapshot level(Price p, std::vector<std::pair<OrderId, Qty>> orders) {
    Qty total = 0;
    for (const auto& o : orders) {
        total += o.second;
    }
    return {p, total, std::move(orders)};
}

constexpr Price k99_99 = 999'900, k100_00 = 1'000'000, k100_01 = 1'000'100, k100_02 = 1'000'200,
                k100_03 = 1'000'300;

// Book after the first `n` messages of basic_session.itch (n = 0..30). Only
// the messages that change the TEST book are listed; the rest keep the state.
BookSnapshot expected_after(std::size_t n) {
    std::vector<std::pair<std::size_t, BookSnapshot>> steps = {
        {0, {}},
        {6, {{level(k100_00, {{1, 100}})}, {}}},                                       // A ref 1
        {7, {{level(k100_00, {{1, 100}}), level(k99_99, {{2, 200}})}, {}}},           // A ref 2
        {8, {{level(k100_00, {{1, 100}}), level(k99_99, {{2, 200}})},                 // F ref 3
             {level(k100_02, {{3, 150}})}}},
        {10, {{level(k100_00, {{1, 100}}), level(k99_99, {{2, 200}})},                // A ref 5
              {level(k100_02, {{3, 150}}), level(k100_03, {{5, 100}})}}},
        {13, {{level(k100_00, {{1, 100}}), level(k99_99, {{2, 200}})},                // E ref 3 50
              {level(k100_02, {{3, 100}}), level(k100_03, {{5, 100}})}}},
        {14, {{level(k100_00, {{1, 70}}), level(k99_99, {{2, 200}})},                 // C ref 1 30
              {level(k100_02, {{3, 100}}), level(k100_03, {{5, 100}})}}},
        {15, {{level(k100_00, {{1, 70}}), level(k99_99, {{2, 150}})},                 // X ref 2 50
              {level(k100_02, {{3, 100}}), level(k100_03, {{5, 100}})}}},
        {16, {{level(k100_00, {{1, 70}}), level(k99_99, {{2, 150}})},                 // U 5 -> 6
              {level(k100_01, {{6, 80}}), level(k100_02, {{3, 100}})}}},
        {18, {{level(k100_00, {{1, 70}}), level(k99_99, {{2, 150}})},                 // E ref 6 80
              {level(k100_02, {{3, 100}})}}},
        {19, {{level(k99_99, {{2, 150}})}, {level(k100_02, {{3, 100}})}}},            // D ref 1
        {23, {{level(k99_99, {{2, 150}})}, {level(k100_02, {{3, 100}, {7, 40}})}}},   // A ref 7
        {24, {{level(k99_99, {{2, 150}})}, {level(k100_02, {{7, 40}})}}},             // E ref 3 100
    };
    BookSnapshot out;
    for (auto& [at, book] : steps) {
        if (at <= n) {
            out = std::move(book);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------

class FixtureStepByStep : public ::testing::TestWithParam<ReplayMode> {};

TEST_P(FixtureStepByStep, BookMatchesTheAnnotatedStateAfterEveryMessage) {
    const Bytes bytes = read_fixture("basic_session.itch");
    const auto ends = message_ends(bytes);
    ASSERT_EQ(ends.size(), 30u);
    ASSERT_EQ(ends.back(), bytes.size());

    EventSink null;
    Replayer r(GetParam(), null, "TEST", kStrict);
    for (std::size_t n = 0; n < ends.size(); ++n) {
        const std::size_t begin = n == 0 ? 2 : ends[n - 1] + 2;
        r.on_message({bytes.data() + begin, ends[n] - begin});
        EXPECT_EQ(snapshot(r.book()), expected_after(n + 1)) << "after message " << n + 1;
    }
    r.finish();
    EXPECT_EQ(r.stats().violations(), 0u);
    EXPECT_TRUE(r.stats().issues.empty());
}

INSTANTIATE_TEST_SUITE_P(Modes, FixtureStepByStep,
                         ::testing::Values(ReplayMode::Reconstruction, ReplayMode::Matching),
                         [](const auto& info) { return std::string(to_string(info.param)); });

// ---------------------------------------------------------------------------

class ExtractEquivalence : public ::testing::TestWithParam<ReplayMode> {};

// itch_extract keeps market-wide messages plus one symbol. Replaying its output
// must be indistinguishable, for that symbol, from replaying the whole file.
TEST_P(ExtractEquivalence, ExtractedFileReplaysIdentically) {
    RecordingSink full_rec, ext_rec;
    Replayer full(GetParam(), full_rec, "TEST", kStrict);
    Replayer ext(GetParam(), ext_rec, "TEST", kStrict);
    const Result a = replay_bytes(read_fixture("basic_session.itch"), {&full});
    const Result b = replay_bytes(read_fixture("basic_session_TEST.itch"), {&ext});
    EXPECT_EQ(a.frames, 30u);
    EXPECT_EQ(b.frames, 27u);

    EXPECT_EQ(full.locate(), ext.locate());
    EXPECT_EQ(snapshot(full.book()), snapshot(ext.book()));
    EXPECT_EQ(full_rec.seq, ext_rec.seq);
    EXPECT_EQ(full_rec.accepted, ext_rec.accepted);
    EXPECT_EQ(full_rec.trades, ext_rec.trades);
    EXPECT_EQ(full_rec.cancels, ext_rec.cancels);
    EXPECT_EQ(full_rec.reduces, ext_rec.reduces);
    EXPECT_EQ(full_rec.rejects, ext_rec.rejects);

    const ReplayStats& fs = full.stats();
    const ReplayStats& es = ext.stats();
    EXPECT_EQ(fs.messages - es.messages, 3u); // the three OTHR messages
    EXPECT_EQ(fs.symbol_messages, es.symbol_messages);
    EXPECT_EQ(fs.by_kind, es.by_kind);
    EXPECT_EQ(fs.engine_messages, es.engine_messages);
    EXPECT_EQ(fs.feed_executions, es.feed_executions);
    EXPECT_EQ(fs.matched, es.matched);
    EXPECT_EQ(fs.issue_counts, es.issue_counts);
    EXPECT_EQ(es.violations(), 0u);
}

INSTANTIATE_TEST_SUITE_P(Modes, ExtractEquivalence,
                         ::testing::Values(ReplayMode::Reconstruction, ReplayMode::Matching),
                         [](const auto& info) { return std::string(to_string(info.param)); });

// ---------------------------------------------------------------------------

// Cut the file at every byte offset. Every complete prefix of a valid feed is
// a valid feed, so: no violations, both modes agree, the book equals the
// annotated state for the messages read, and the reader reports Truncated
// exactly when the cut falls inside a message.
TEST(FixturePrefixes, EveryBytePrefixReplaysCleanlyInBothModes) {
    const Bytes bytes = read_fixture("basic_session.itch");
    const auto ends = message_ends(bytes);
    const std::set<std::size_t> boundaries(ends.begin(), ends.end());

    for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
        SCOPED_TRACE("cut at byte " + std::to_string(cut));
        const Bytes prefix(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(cut));
        EventSink null_rec, null_mat;
        Replayer rec(ReplayMode::Reconstruction, null_rec, "TEST", kStrict);
        Replayer mat(ReplayMode::Matching, null_mat, "TEST", kStrict);
        const Result res = replay_bytes(prefix, {&rec, &mat});

        const bool on_boundary = cut == 0 || boundaries.contains(cut);
        EXPECT_EQ(res.status, on_boundary ? itch::FrameReader::Status::End
                                          : itch::FrameReader::Status::Truncated);
        std::size_t complete = 0;
        while (complete < ends.size() && ends[complete] <= cut) {
            ++complete;
        }
        EXPECT_EQ(res.frames, complete);
        EXPECT_EQ(rec.stats().violations(), 0u);
        EXPECT_EQ(mat.stats().violations(), 0u);
        EXPECT_EQ(snapshot(rec.book()), expected_after(complete));
        EXPECT_EQ(snapshot(mat.book()), expected_after(complete));
        if (HasFailure()) {
            return; // one cut's failure is enough to diagnose
        }
    }
}

// ---------------------------------------------------------------------------

// record_to captures the exact engine input: replaying it into a bare engine
// reproduces the replay's book, in both modes.
TEST(FixtureRecording, RecordedStreamReproducesTheBook) {
    for (const ReplayMode mode : {ReplayMode::Reconstruction, ReplayMode::Matching}) {
        SCOPED_TRACE(std::string(to_string(mode)));
        EventSink null;
        Replayer r(mode, null, "TEST");
        std::vector<OrderMsg> msgs;
        r.record_to(&msgs);
        replay_bytes(read_fixture("basic_session.itch"), {&r});
        EXPECT_EQ(msgs.size(), r.stats().engine_messages);

        RecordingSink rec;
        MatchingEngine engine(rec);
        for (const OrderMsg& m : msgs) {
            engine.process(m);
        }
        EXPECT_EQ(snapshot(engine.book()), snapshot(r.book()));
        EXPECT_EQ(rec.trades.size(), r.stats().engine_trades);
        EXPECT_TRUE(rec.rejects.empty());
    }
}

// ---------------------------------------------------------------------------

// The validator must catch a feed that is wrong: raise message 24 (E ref 3,
// 100 shares, all that is left) to 101 shares.
TEST(FixtureCorruption, OverExecutionIsReportedInBothModes) {
    Bytes bytes = read_fixture("basic_session.itch");
    const auto ends = message_ends(bytes);
    const std::size_t msg24 = ends[22] + 2; // message 24 starts after message 23's end + its length prefix
    ASSERT_EQ(bytes[msg24], 'E');
    // E layout: type(1) locate(2) tracking(2) timestamp(6) ref(8) shares(4) match(8).
    const std::size_t shares_at = msg24 + 19;
    ASSERT_EQ(bytes[shares_at + 3], 100);
    bytes[shares_at + 3] = 101;

    for (const ReplayMode mode : {ReplayMode::Reconstruction, ReplayMode::Matching}) {
        SCOPED_TRACE(std::string(to_string(mode)));
        EventSink null;
        Replayer r(mode, null, "TEST", kStrict);
        replay_bytes(bytes, {&r});
        const ReplayStats& s = r.stats();
        EXPECT_EQ(s.violations(), 1u);
        EXPECT_EQ(s.issue_counts[static_cast<std::size_t>(IssueKind::Reject)], 1u);
        EXPECT_EQ(s.rejects_by_reason[static_cast<std::size_t>(RejectReason::InvalidQty)], 1u);
        ASSERT_EQ(s.issues.size(), 1u);
        EXPECT_EQ(s.issues[0].ref, 3u);
        EXPECT_EQ(s.issues[0].type, 'E');
        // The bad execution was not applied: ref 3 still rests with 100.
        ASSERT_TRUE(r.book().contains(3));
        EXPECT_EQ(r.book().find(3)->handle->qty, 100);
    }
}

} // namespace
} // namespace lob
