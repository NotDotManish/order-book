#pragma once

#include "lob/event_sink.hpp"
#include "lob/price_level.hpp"
#include "lob/types.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <unordered_map>
#include <vector>

namespace lob {

// Resting orders for one instrument: price levels per side plus an
// order-ID -> location index.
//
// This is a passive data structure. It does no validation beyond assertions and
// emits no events; the matching engine decides what may rest and reports
// accepts/rejects/trades. Callers must not rest an order that would cross the
// book (the engine matches first and rests only the remainder).
class OrderBook {
public:
    // Bids sorted high -> low and asks low -> high, so begin() is the best price on both sides.
    using BidLevels = std::map<Price, PriceLevel, std::greater<Price>>;
    using AskLevels = std::map<Price, PriceLevel, std::less<Price>>;

    // Where a resting order lives. `level` is stable: std::map never relocates
    // nodes, and a level is erased only once it holds no orders.
    struct Location {
        Side side;
        Price price;
        PriceLevel* level;
        PriceLevel::Handle handle;
    };

    // Result of one fill against the front of the best level.
    struct Fill {
        OrderId resting_id;
        Price price;
        Qty qty;
    };

    // Rest a new order at the back of its price level's queue.
    // Preconditions: !contains(id), qty > 0. O(log L) in the number of levels.
    void add(OrderId id, Side side, Price price, Qty qty, Timestamp ts = 0);

    // Fill up to `max_qty` against the oldest order at the best price on
    // `resting_side`. Keeps the book consistent: a fully filled order leaves the
    // index, and an emptied level is erased. Does not check prices; the caller
    // decides whether the incoming order crosses.
    // Preconditions: that side is non-empty, max_qty > 0. O(1) amortised.
    Fill fill_best(Side resting_side, Qty max_qty);

    // Best level on each side; BookLevel::empty() if that side has no orders. O(1).
    [[nodiscard]] BookLevel best_bid() const noexcept;
    [[nodiscard]] BookLevel best_ask() const noexcept;
    [[nodiscard]] TopOfBook top() const noexcept { return {best_bid(), best_ask()}; }

    // Up to `n` best levels on `side`, best first, as (price, total qty). O(n).
    [[nodiscard]] std::vector<BookLevel> depth(Side side, std::size_t n) const;

    [[nodiscard]] bool contains(OrderId id) const noexcept { return index_.contains(id); }
    // nullptr if the order is not resting.
    [[nodiscard]] const Location* find(OrderId id) const noexcept;

    [[nodiscard]] std::size_t order_count() const noexcept { return index_.size(); }
    [[nodiscard]] std::size_t level_count(Side side) const noexcept {
        return side == Side::Buy ? bids_.size() : asks_.size();
    }
    [[nodiscard]] bool empty() const noexcept { return index_.empty(); }

    // Read-only access to the level maps for invariant checks and tests.
    [[nodiscard]] const BidLevels& bids() const noexcept { return bids_; }
    [[nodiscard]] const AskLevels& asks() const noexcept { return asks_; }

private:
    BidLevels bids_;
    AskLevels asks_;
    std::unordered_map<OrderId, Location> index_;
};

} // namespace lob
