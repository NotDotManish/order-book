// M4.5: the two-thread pipeline gives exactly the same engine events and book
// as calling the engine directly. Meaningful under the tsan preset.

#include "lob/pipeline.hpp"

#include "book_snapshot.hpp"
#include "random_order_gen.hpp"
#include "recording_sink.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

namespace lob {
namespace {

std::vector<OrderMsg> random_stream(std::size_t n, std::uint64_t seed) {
    RandomOrderGen gen(Profile{.name = "default"}, seed);
    std::vector<OrderMsg> out;
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(gen.next());
    }
    return out;
}

void expect_same_events(const RecordingSink& a, const RecordingSink& b) {
    EXPECT_EQ(a.seq, b.seq);
    EXPECT_EQ(a.accepted, b.accepted);
    EXPECT_EQ(a.trades, b.trades);
    EXPECT_EQ(a.cancels, b.cancels);
    EXPECT_EQ(a.reduces, b.reduces);
    EXPECT_EQ(a.rejects, b.rejects);
    EXPECT_EQ(a.tops, b.tops);
}

class PipelineEquivalence : public ::testing::TestWithParam<std::size_t> {};

TEST_P(PipelineEquivalence, SameEventsAndBookAsSingleThreaded) {
    const auto msgs = random_stream(100'000, 11);

    RecordingSink direct_rec;
    MatchingEngine direct(direct_rec);
    for (const OrderMsg& m : msgs) {
        direct.process(m);
    }

    RecordingSink piped_rec;
    MatchingEngine piped(piped_rec);
    const PipelineStats stats = run_pipeline(piped, GetParam(), [&](auto&& emit) {
        for (const OrderMsg& m : msgs) {
            emit(m);
        }
    });

    EXPECT_EQ(stats.messages, msgs.size());
    expect_same_events(piped_rec, direct_rec);
    EXPECT_EQ(snapshot(piped.book()), snapshot(direct.book()));
    EXPECT_FALSE(direct_rec.trades.empty()); // the stream does exercise matching
}

INSTANTIATE_TEST_SUITE_P(Capacities, PipelineEquivalence, ::testing::Values(2, 1024),
                         [](const auto& info) { return "cap" + std::to_string(info.param); });

TEST(Pipeline, EmptyInput) {
    RecordingSink rec;
    MatchingEngine engine(rec);
    const PipelineStats stats = run_pipeline(engine, 16, [](auto&&) {});
    EXPECT_EQ(stats.messages, 0u);
    EXPECT_TRUE(rec.seq.empty());
}

// An intake error is rethrown on the calling thread, after every message
// emitted before it has been processed.
TEST(Pipeline, IntakeExceptionPropagatesAfterDraining) {
    RecordingSink rec;
    MatchingEngine engine(rec);
    EXPECT_THROW(run_pipeline(engine, 2,
                              [](auto&& emit) {
                                  for (OrderId id = 1; id <= 10; ++id) {
                                      emit(OrderMsg::limit(id, Side::Buy, 100, 1));
                                  }
                                  throw std::runtime_error("bad input");
                              }),
                 std::runtime_error);
    EXPECT_EQ(rec.accepted.size(), 10u);
    EXPECT_EQ(engine.book().order_count(), 10u);
}

// A slow consumer forces the producer to wait on a full queue (back-pressure);
// nothing may be lost.
TEST(Pipeline, BackPressureLosesNothing) {
    struct SlowSink final : EventSink {
        std::uint64_t accepted = 0;
        void on_accepted(const OrderMsg&) override {
            ++accepted;
            if (accepted % 64 == 0) {
                std::this_thread::yield();
            }
        }
    } sink;
    MatchingEngine engine(sink);
    constexpr OrderId kN = 20'000;
    const PipelineStats stats = run_pipeline(engine, 2, [](auto&& emit) {
        for (OrderId id = 1; id <= kN; ++id) {
            emit(OrderMsg::limit(id, Side::Sell, 100 + static_cast<Price>(id % 50), 1));
        }
    });
    EXPECT_EQ(stats.messages, kN);
    EXPECT_EQ(sink.accepted, kN);
    EXPECT_GT(stats.producer_waits, 0u);
}

} // namespace
} // namespace lob
