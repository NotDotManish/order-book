#include "lob/latency_histogram.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace lob {
namespace {

using H = LatencyHistogram;

TEST(LatencyHistogram, BucketsTileTheWholeRangeWithoutGaps) {
    EXPECT_EQ(H::lowest(0), 0u);
    for (std::size_t b = 0; b + 1 < H::kBuckets; ++b) {
        ASSERT_EQ(H::highest(b) + 1, H::lowest(b + 1)) << "bucket " << b;
        ASSERT_EQ(H::bucket_of(H::lowest(b)), b);
        ASSERT_EQ(H::bucket_of(H::highest(b)), b);
    }
    EXPECT_EQ(H::highest(H::kBuckets - 1), ~std::uint64_t{0});
}

TEST(LatencyHistogram, ExactBelow128AndWithinOneSixtyFourthAbove) {
    for (std::size_t b = 0; b < H::kBuckets; ++b) {
        const std::uint64_t lo = H::lowest(b), hi = H::highest(b);
        if (b < 128) {
            EXPECT_EQ(lo, hi);
        } else {
            EXPECT_LE(static_cast<double>(hi - lo + 1) / static_cast<double>(lo), 1.0 / 64) << b;
        }
    }
}

TEST(LatencyHistogram, EmptyHistogram) {
    H h;
    EXPECT_EQ(h.count(), 0u);
    EXPECT_EQ(h.percentile(50), 0u);
    EXPECT_EQ(h.min(), 0u);
    EXPECT_EQ(h.max(), 0u);
    EXPECT_EQ(h.mean(), 0.0);
}

TEST(LatencyHistogram, SmallValuesAreExact) {
    H h;
    for (std::uint64_t v = 1; v <= 100; ++v) {
        h.record(v);
    }
    EXPECT_EQ(h.percentile(0), 1u);
    EXPECT_EQ(h.percentile(50), 50u);
    EXPECT_EQ(h.percentile(99), 99u);
    EXPECT_EQ(h.percentile(100), 100u);
    EXPECT_DOUBLE_EQ(h.mean(), 50.5);
    EXPECT_EQ(h.min(), 1u);
    EXPECT_EQ(h.max(), 100u);
}

// Against exact percentiles of a sorted sample: never below the true value and
// at most one bucket above it.
TEST(LatencyHistogram, PercentilesBracketTheExactValue) {
    std::mt19937_64 rng(7);
    std::vector<std::uint64_t> xs;
    H h;
    for (int i = 0; i < 200'000; ++i) {
        // Heavy-tailed: mostly ~100 ns, occasionally up to ~1 ms.
        const int e = static_cast<int>(rng() % 1000 == 0 ? 20 : 7 + rng() % 3);
        const std::uint64_t v = rng() % (std::uint64_t{1} << e);
        xs.push_back(v);
        h.record(v);
    }
    std::sort(xs.begin(), xs.end());
    for (const double p : {1.0, 25.0, 50.0, 90.0, 99.0, 99.9, 99.99, 100.0}) {
        const auto rank = static_cast<std::size_t>(std::ceil(p / 100 * static_cast<double>(xs.size())));
        const std::uint64_t exact = xs[std::max<std::size_t>(rank, 1) - 1];
        const std::uint64_t got = h.percentile(p);
        EXPECT_GE(got, exact) << "p" << p;
        EXPECT_LE(got, H::highest(H::bucket_of(exact))) << "p" << p;
    }
    EXPECT_EQ(h.max(), xs.back());
}

TEST(LatencyHistogram, MergeEqualsRecordingEverything) {
    H a, b, all;
    for (std::uint64_t v = 0; v < 5000; v += 7) {
        (v % 2 == 0 ? a : b).record(v * 13);
        all.record(v * 13);
    }
    a.merge(b);
    EXPECT_EQ(a.count(), all.count());
    EXPECT_EQ(a.min(), all.min());
    EXPECT_EQ(a.max(), all.max());
    EXPECT_DOUBLE_EQ(a.mean(), all.mean());
    for (const double p : {10.0, 50.0, 99.0, 99.9}) {
        EXPECT_EQ(a.percentile(p), all.percentile(p));
    }
}

} // namespace
} // namespace lob
