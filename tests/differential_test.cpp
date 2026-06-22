// Randomised differential test: MatchingEngine vs ReferenceEngine on seeded
// random streams. After every message: the engine's invariants must hold
// (check_book + ConservationChecker), and its full event stream, top of book and
// book snapshot must match the reference exactly.
//
// Scale: LOB_DIFF_SCALE (default 1) multiplies the messages per seed, e.g.
//   LOB_DIFF_SCALE=50 ./build/release/tests/lob_tests --gtest_filter='*Differential*'

#include "book_snapshot.hpp"
#include "lob/invariants.hpp"
#include "lob/matching_engine.hpp"
#include "random_order_gen.hpp"
#include "recording_sink.hpp"
#include "reference_engine.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <gtest/gtest.h>
#include <string>
#include <tuple>
#include <vector>

namespace lob {
namespace {

constexpr std::uint64_t kBaseMessagesPerSeed = 20'000;
// FNV-1a of the first 1000 messages of RandomOrderGen({}, 42); see StreamIsPinnedAcrossPlatforms.
constexpr std::uint64_t kPinnedHash = 14682412954012907349ULL;
constexpr std::uint64_t kSeeds[] = {1, 2, 3, 42, 1234567, 0xDEADBEEF};

std::uint64_t scale() {
    const char* s = std::getenv("LOB_DIFF_SCALE");
    const long long v = s ? std::atoll(s) : 1;
    return v > 0 ? static_cast<std::uint64_t>(v) : 1;
}

std::vector<Profile> profiles() {
    std::vector<Profile> v;
    v.push_back({.name = "balanced"});
    v.push_back({.name = "narrow_aggressive", .pct_limit = 55, .pct_market = 15, .half_band = 3});
    v.push_back({.name = "cancel_heavy", .pct_limit = 45, .pct_market = 2, .max_live = 60});
    v.push_back(
        {.name = "wide_deep", .pct_limit = 70, .pct_market = 3, .half_band = 50, .max_live = 400});
    v.push_back({.name = "sweeps",
                 .pct_limit = 60,
                 .pct_market = 10,
                 .large_qty_max = 2000,
                 .pct_large = 25});
    v.push_back({.name = "invalid_heavy", .pct_invalid = 25});
    v.push_back({.name = "reduce_heavy", .pct_limit = 50, .pct_market = 5, .pct_reduce = 25});
    return v;
}

std::string describe(const OrderMsg& m) {
    return std::string(to_string(m.type)) + " id=" + std::to_string(m.id) + " " +
           std::string(to_string(m.side)) + " px=" + std::to_string(m.price) +
           " qty=" + std::to_string(m.qty);
}

bool same_events(const RecordingSink& a, const RecordingSink& b) {
    return a.seq == b.seq && a.accepted == b.accepted && a.trades == b.trades &&
           a.cancels == b.cancels && a.reduces == b.reduces && a.rejects == b.rejects &&
           a.tops == b.tops;
}

struct Stats {
    std::uint64_t messages = 0, trades = 0, rejects = 0, cancels = 0;
    std::size_t max_orders = 0, max_levels = 0, max_queue = 0;
};

class Differential : public ::testing::TestWithParam<std::tuple<Profile, std::uint64_t>> {};

TEST_P(Differential, EngineMatchesReferenceAfterEveryMessage) {
    const auto& [profile, seed] = GetParam();
    const std::uint64_t n = kBaseMessagesPerSeed * scale();

    RandomOrderGen gen(profile, seed);
    RecordingSink eng_rec, ref_rec;
    ConservationChecker checker(&eng_rec); // engine -> checker -> recorder
    MatchingEngine engine(checker);
    ReferenceEngine ref(ref_rec);
    Stats st;

    for (std::uint64_t i = 0; i < n; ++i) {
        const OrderMsg m = gen.next();
        checker.begin(m, engine.book());
        engine.process(m);
        ref.process(m);

        const auto where = [&] {
            return "profile=" + profile.name + " seed=" + std::to_string(seed) +
                   " message#=" + std::to_string(i + 1) + " msg: " + describe(m);
        };
        // Invariants first: they name the broken rule, not just "differs".
        if (const auto err = checker.end(engine.book())) {
            FAIL() << "conservation violated: " << *err << ", " << where();
        }
        if (const auto err = check_book(engine.book())) {
            FAIL() << "book invariant violated: " << *err << ", " << where();
        }
        if (!same_events(eng_rec, ref_rec)) {
            // Show each differing event list with readable values, then stop.
            EXPECT_EQ(eng_rec.seq, ref_rec.seq);
            EXPECT_EQ(eng_rec.trades, ref_rec.trades);
            EXPECT_EQ(eng_rec.cancels, ref_rec.cancels);
            EXPECT_EQ(eng_rec.reduces, ref_rec.reduces);
            EXPECT_EQ(eng_rec.rejects, ref_rec.rejects);
            EXPECT_EQ(eng_rec.tops, ref_rec.tops);
            FAIL() << "event mismatch (engine = left, reference = right), " << where();
        }
        ASSERT_EQ(engine.book().top(), ref.top()) << "top-of-book mismatch, " << where();
        ASSERT_EQ(snapshot(engine.book()), ref.snapshot()) << "book mismatch, " << where();

        st.trades += eng_rec.trades.size();
        st.rejects += eng_rec.rejects.size();
        st.cancels += eng_rec.cancels.size();
        st.max_orders = std::max(st.max_orders, engine.book().order_count());
        st.max_levels = std::max({st.max_levels, engine.book().level_count(Side::Buy),
                                  engine.book().level_count(Side::Sell)});
        if (!engine.book().empty()) {
            for (const Side s : {Side::Buy, Side::Sell}) {
                for (const auto& [px, lvl] : engine.book().levels(s)) {
                    st.max_queue = std::max(st.max_queue, lvl.order_count());
                }
            }
        }
        eng_rec.clear();
        ref_rec.clear();
    }
    st.messages = n;

    // Guard against a vacuous pass: the stream must actually exercise the engine.
    EXPECT_GT(st.trades, n / 20);
    EXPECT_GT(st.rejects, 0u);
    EXPECT_GT(st.cancels, 0u);
    EXPECT_GE(st.max_levels, 3u);
    EXPECT_GE(st.max_queue, 2u);

    std::printf(
        "    [%s seed=%llu] msgs=%llu trades=%llu cancels=%llu rejects=%llu "
        "max_orders=%zu max_levels/side=%zu max_queue=%zu\n",
        profile.name.c_str(), static_cast<unsigned long long>(seed),
        static_cast<unsigned long long>(st.messages), static_cast<unsigned long long>(st.trades),
        static_cast<unsigned long long>(st.cancels), static_cast<unsigned long long>(st.rejects),
        st.max_orders, st.max_levels, st.max_queue);
}

INSTANTIATE_TEST_SUITE_P(Seeds, Differential,
                         ::testing::Combine(::testing::ValuesIn(profiles()),
                                            ::testing::ValuesIn(kSeeds)),
                         [](const auto& info) {
                             return std::get<0>(info.param).name + "_seed" +
                                    std::to_string(std::get<1>(info.param));
                         });

TEST(RandomOrderGen, SameSeedSameStream) {
    RandomOrderGen a({.name = "x"}, 7), b({.name = "x"}, 7), c({.name = "x"}, 8);
    bool differs = false;
    for (int i = 0; i < 10'000; ++i) {
        const OrderMsg ma = a.next();
        ASSERT_EQ(ma, b.next()) << "at " << i;
        differs |= !(ma == c.next());
    }
    EXPECT_TRUE(differs);
}

// Pins the first messages for one seed, so a change to the generator (which would
// silently change every differential stream) is a deliberate, visible decision.
TEST(RandomOrderGen, StreamIsPinnedAcrossPlatforms) {
    RandomOrderGen g({.name = "x"}, 42);
    std::uint64_t h = 1469598103934665603ULL; // FNV-1a over the first 1000 messages
    for (int i = 0; i < 1000; ++i) {
        const OrderMsg m = g.next();
        for (const std::int64_t v :
             {static_cast<std::int64_t>(m.id), m.price, m.qty, m.ts,
              static_cast<std::int64_t>(m.side), static_cast<std::int64_t>(m.type)}) {
            h = (h ^ static_cast<std::uint64_t>(v)) * 1099511628211ULL;
        }
    }
    EXPECT_EQ(h, kPinnedHash) << "generator output changed; update the pin deliberately";
}

} // namespace
} // namespace lob
