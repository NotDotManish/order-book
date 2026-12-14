#pragma once

// Log-linear latency histogram (the idea behind HdrHistogram), for nanosecond
// values.
//
//   values 0..127          one exact bucket each
//   values >= 128          64 buckets per power of two: [64<<s, 128<<s) is split
//                          into 64 buckets of width 2^s, so a bucket's width is
//                          at most 1/64 (1.6%) of its values
//
// 3776 buckets cover the whole uint64 range in ~30 KB. record() is O(1) with
// one count-leading-zeros; percentile() walks the buckets once. Exact min, max
// and sum are kept alongside.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace lob {

class LatencyHistogram {
public:
    static constexpr unsigned kSubBits = 6;                     // 64 sub-buckets per power of two
    static constexpr std::uint64_t kLinear = 2u << kSubBits;    // 128 exact buckets
    static constexpr std::size_t kBuckets = kLinear + (64 - kSubBits - 1) * (1u << kSubBits);

    static constexpr std::size_t bucket_of(std::uint64_t v) noexcept {
        if (v < kLinear) {
            return static_cast<std::size_t>(v);
        }
        const unsigned msb = 63u - static_cast<unsigned>(std::countl_zero(v)); // >= 7
        const unsigned shift = msb - kSubBits;                                 // >= 1
        const std::uint64_t sub = (v >> shift) - (1u << kSubBits);            // 0..63
        return static_cast<std::size_t>(kLinear + (shift - 1) * (1u << kSubBits) + sub);
    }
    // Smallest and largest value that land in bucket `b`.
    static constexpr std::uint64_t lowest(std::size_t b) noexcept {
        if (b < kLinear) {
            return b;
        }
        const std::size_t shift = (b - kLinear) / (1u << kSubBits) + 1;
        const std::uint64_t sub = (b - kLinear) % (1u << kSubBits) + (1u << kSubBits);
        return sub << shift;
    }
    static constexpr std::uint64_t highest(std::size_t b) noexcept {
        if (b < kLinear) {
            return b;
        }
        const std::size_t shift = (b - kLinear) / (1u << kSubBits) + 1;
        return lowest(b) + ((std::uint64_t{1} << shift) - 1);
    }

    void record(std::uint64_t v) noexcept {
        ++counts_[bucket_of(v)];
        ++count_;
        sum_ += v;
        min_ = std::min(min_, v);
        max_ = std::max(max_, v);
    }

    void merge(const LatencyHistogram& o) noexcept {
        for (std::size_t i = 0; i < kBuckets; ++i) {
            counts_[i] += o.counts_[i];
        }
        count_ += o.count_;
        sum_ += o.sum_;
        min_ = std::min(min_, o.min_);
        max_ = std::max(max_, o.max_);
    }

    // Value at percentile p in [0, 100]: the highest value of the bucket holding
    // the ceil(p% * count)-th smallest sample (never above the exact max).
    // So the result is >= the true percentile and within one bucket width of it.
    [[nodiscard]] std::uint64_t percentile(double p) const noexcept {
        if (count_ == 0) {
            return 0;
        }
        const auto rank = std::max<std::uint64_t>(
            1, static_cast<std::uint64_t>(std::ceil(p / 100.0 * static_cast<double>(count_))));
        std::uint64_t seen = 0;
        for (std::size_t b = 0; b < kBuckets; ++b) {
            seen += counts_[b];
            if (seen >= rank) {
                return std::min(highest(b), max_);
            }
        }
        return max_;
    }

    [[nodiscard]] std::uint64_t count() const noexcept { return count_; }
    [[nodiscard]] std::uint64_t min() const noexcept { return count_ == 0 ? 0 : min_; }
    [[nodiscard]] std::uint64_t max() const noexcept { return max_; }
    [[nodiscard]] double mean() const noexcept {
        return count_ == 0 ? 0.0 : static_cast<double>(sum_) / static_cast<double>(count_);
    }

private:
    std::array<std::uint64_t, kBuckets> counts_{};
    std::uint64_t count_ = 0;
    std::uint64_t sum_ = 0;
    std::uint64_t min_ = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t max_ = 0;
};

static_assert(LatencyHistogram::bucket_of(127) == 127);
static_assert(LatencyHistogram::bucket_of(128) == 128);
static_assert(LatencyHistogram::bucket_of(~std::uint64_t{0}) == LatencyHistogram::kBuckets - 1);

} // namespace lob
