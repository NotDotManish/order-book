#pragma once

// Seeded random OrderMsg stream for differential testing.
//
// Determinism: std::mt19937_64's output sequence is fully specified by the
// standard, but std::uniform_int_distribution is implementation-defined (libc++
// and libstdc++ differ). So all draws go through `uniform()` below, built only on
// raw mt19937_64 output: the same seed gives the same stream on every platform.
//
// Every random draw is also made in its own statement, never as one of several
// arguments to a call: C++ leaves argument evaluation order unspecified (GCC on
// x86-64 evaluates right to left, Clang left to right), which would make the
// stream platform-dependent. The order below is left to right.

#include "lob/types.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace lob {

struct Profile {
    std::string name;
    // Message mix in percent (the rest are cancels).
    int pct_limit = 60;
    int pct_market = 5;
    // Partial cancels of a believed-resting ID, by 1..small_qty_max (may exceed what
    // remains, which must be rejected). 0 keeps a profile's stream unchanged.
    int pct_reduce = 0;
    // Percent of messages that are deliberately invalid (bad or oversized qty, bad price, duplicate
    // ID, cancel of a never-issued ID, or several of these at once).
    int pct_invalid = 2;
    // Limit prices: mid +/- half_band ticks, so both sides overlap and cross often.
    Price mid = 10'000;
    Price half_band = 10;
    // Quantities: usually [1, small_qty_max]; pct_large of orders use [1, large_qty_max].
    Qty small_qty_max = 20;
    Qty large_qty_max = 500;
    int pct_large = 5;
    // Cap on IDs believed resting; when full, the next message is a cancel. Bounds
    // book depth so the O(n) reference stays fast.
    std::size_t max_live = 200;
};

// gtest printer (found by ADL) so parameterised test names/params read as the profile name.
inline void PrintTo(const Profile& p, std::ostream* os) {
    *os << p.name;
}

class RandomOrderGen {
public:
    RandomOrderGen(Profile p, std::uint64_t seed) : p_(std::move(p)), rng_(seed) {}

    OrderMsg next() {
        ++ts_;
        if (chance(p_.pct_invalid)) {
            return invalid();
        }
        if (live_.size() >= p_.max_live) {
            return cancel_live();
        }
        const int r = static_cast<int>(uniform(0, 99));
        if (r < p_.pct_limit) {
            return limit();
        }
        if (r < p_.pct_limit + p_.pct_market) {
            const Side s = side();
            const Qty q = qty();
            return OrderMsg::market(next_id_++, s, q, ts_);
        }
        if (r < p_.pct_limit + p_.pct_market + p_.pct_reduce && !live_.empty()) {
            const OrderId id = live_[static_cast<std::size_t>(
                uniform(0, static_cast<std::int64_t>(live_.size()) - 1))];
            const Qty by = uniform(1, p_.small_qty_max);
            return OrderMsg::reduce(id, by, ts_);
        }
        return live_.empty() ? limit() : cancel_live();
    }

    [[nodiscard]] const Profile& profile() const noexcept { return p_; }

private:
    // Uniform integer in [lo, hi]. Modulo bias is < 2^-50 for our ranges; irrelevant here.
    std::int64_t uniform(std::int64_t lo, std::int64_t hi) {
        const auto span = static_cast<std::uint64_t>(hi - lo) + 1;
        return lo + static_cast<std::int64_t>(rng_() % span);
    }
    bool chance(int pct) { return uniform(0, 99) < pct; }
    Side side() { return uniform(0, 1) == 0 ? Side::Buy : Side::Sell; }
    Qty qty() { return uniform(1, chance(p_.pct_large) ? p_.large_qty_max : p_.small_qty_max); }

    OrderMsg limit() {
        const OrderId id = next_id_++;
        live_.push_back(id); // may fill immediately; a later cancel then exercises UnknownId
        const Side s = side();
        const Price px = uniform(p_.mid - p_.half_band, p_.mid + p_.half_band);
        const Qty q = qty();
        return OrderMsg::limit(id, s, px, q, ts_);
    }

    // Cancel a random ID from the pool (swap-and-pop). It may already have filled.
    OrderMsg cancel_live() {
        const auto i =
            static_cast<std::size_t>(uniform(0, static_cast<std::int64_t>(live_.size()) - 1));
        const OrderId id = live_[i];
        live_[i] = live_.back();
        live_.pop_back();
        return OrderMsg::cancel(id, ts_);
    }

    OrderMsg invalid() {
        switch (uniform(0, 6)) {
        case 0: { // non-positive qty
            const Side s = side();
            const Qty q = -uniform(0, 5);
            return OrderMsg::limit(next_id_++, s, p_.mid, q, ts_);
        }
        case 1: { // non-positive limit price
            const Side s = side();
            const Price px = -uniform(0, 5);
            const Qty q = qty();
            return OrderMsg::limit(next_id_++, s, px, q, ts_);
        }
        case 2: { // market with non-positive qty
            const Side s = side();
            const Qty q = -uniform(0, 5);
            return OrderMsg::market(next_id_++, s, q, ts_);
        }
        case 3: // reuse an ID (duplicate if still resting, otherwise a valid reuse)
            if (!live_.empty()) {
                const OrderId id = live_[static_cast<std::size_t>(
                    uniform(0, static_cast<std::int64_t>(live_.size()) - 1))];
                const Side s = side();
                const Price px = uniform(p_.mid - p_.half_band, p_.mid + p_.half_band);
                const Qty q = qty();
                return OrderMsg::limit(id, s, px, q, ts_);
            }
            [[fallthrough]];
        case 4: { // several things wrong at once: pins the validation precedence
            const OrderId id = !live_.empty() && chance(50) ? live_.front() : next_id_++;
            if (chance(50)) {
                const Side s = side();
                const Price px = uniform(-2, 2);
                const Qty q = uniform(-2, 2);
                return OrderMsg::limit(id, s, px, q, ts_);
            }
            const Side s = side();
            const Qty q = uniform(-2, 2);
            return OrderMsg::market(id, s, q, ts_);
        }
        case 5: { // oversized qty (just above the cap, or near INT64_MAX)
            const Side s = side();
            const Qty q = chance(50) ? kMaxOrderQty + uniform(1, 3)
                                     : std::numeric_limits<Qty>::max() - uniform(0, 3);
            return OrderMsg::limit(next_id_++, s, p_.mid, q, ts_);
        }
        default: // cancel an ID that was never issued
            return OrderMsg::cancel(next_id_ + 1'000'000'000, ts_);
        }
    }

    Profile p_;
    std::mt19937_64 rng_;
    OrderId next_id_ = 1;
    Timestamp ts_ = 0;
    std::vector<OrderId> live_;
};

} // namespace lob
