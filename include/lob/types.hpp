#pragma once

#include <cstdint>
#include <string_view>
#include <type_traits>

namespace lob {

// Prices are integer ticks; no floating point anywhere in the engine.
using Price = std::int64_t;
// Signed so that invalid (zero/negative) quantities from a source can be
// represented and rejected rather than silently wrapping.
using Qty = std::int64_t;
// IDs come from the source (feed or file), not from the engine.
using OrderId = std::uint64_t;
// Source event time in nanoseconds (e.g. since midnight for Nasdaq ITCH). 0 if the
// source has no timestamps. Not a wall-clock date.
using Timestamp = std::int64_t;

// Largest quantity a single order may have; larger ones are rejected (InvalidQty).
// Level totals and side totals are sums of order quantities, so without a cap two
// orders near INT64_MAX/2 at one price overflow int64 (undefined behaviour).
// With this cap an overflow would need more than 9 x 10^9 resting orders at one
// level, which cannot fit in memory. 10^9 is far above any real order size.
inline constexpr Qty kMaxOrderQty = 1'000'000'000;

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

[[nodiscard]] constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

[[nodiscard]] constexpr std::string_view to_string(Side s) noexcept {
    return s == Side::Buy ? "BUY" : "SELL";
}

enum class MsgType : std::uint8_t {
    Limit = 0,  // rest any unfilled remainder at `price`
    Market = 1, // `price` ignored; unfilled remainder is cancelled, never rests
    Cancel = 2, // full cancel of `id`; `side`, `price`, `qty` ignored
    Reduce = 3, // partial cancel: shrink resting `id` by `qty`, keeping time priority;
                // removed if it reaches zero. `side`, `price` ignored
};

[[nodiscard]] constexpr std::string_view to_string(MsgType t) noexcept {
    switch (t) {
    case MsgType::Limit:
        return "LIMIT";
    case MsgType::Market:
        return "MARKET";
    case MsgType::Cancel:
        return "CANCEL";
    case MsgType::Reduce:
        return "REDUCE";
    }
    return "?";
}

// One inbound instruction to the engine. Fixed-size and trivially copyable so it
// can be memcpy'd through the lock-free queue (M4) without serialisation.
struct OrderMsg {
    OrderId id;
    Price price;
    Qty qty;
    Timestamp ts;
    Side side;
    MsgType type;

    [[nodiscard]] static constexpr OrderMsg limit(OrderId id, Side side, Price price, Qty qty,
                                                  Timestamp ts = 0) noexcept {
        return {id, price, qty, ts, side, MsgType::Limit};
    }
    [[nodiscard]] static constexpr OrderMsg market(OrderId id, Side side, Qty qty,
                                                   Timestamp ts = 0) noexcept {
        return {id, 0, qty, ts, side, MsgType::Market};
    }
    [[nodiscard]] static constexpr OrderMsg cancel(OrderId id, Timestamp ts = 0) noexcept {
        return {id, 0, 0, ts, Side::Buy, MsgType::Cancel};
    }
    [[nodiscard]] static constexpr OrderMsg reduce(OrderId id, Qty by, Timestamp ts = 0) noexcept {
        return {id, 0, by, ts, Side::Buy, MsgType::Reduce};
    }

    friend constexpr bool operator==(const OrderMsg&, const OrderMsg&) = default;
};

static_assert(std::is_trivially_copyable_v<OrderMsg>);
static_assert(std::is_standard_layout_v<OrderMsg>);
// 4 x 8-byte fields + 2 x 1-byte enums, padded to 8-byte alignment.
static_assert(sizeof(OrderMsg) == 40, "OrderMsg layout changed; check queue/cache assumptions");

// One execution between an incoming (aggressor) order and a resting order.
// Always prints at the resting order's price.
struct Trade {
    OrderId aggressor_id;
    OrderId resting_id;
    Price price;
    Qty qty;
    Timestamp ts; // source time of the aggressor message
    Side aggressor_side;

    friend constexpr bool operator==(const Trade&, const Trade&) = default;
};

static_assert(std::is_trivially_copyable_v<Trade>);

} // namespace lob
