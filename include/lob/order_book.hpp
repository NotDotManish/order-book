#pragma once

#include "lob/event_sink.hpp"
#include "lob/node_pool.hpp"
#include "lob/price_level.hpp"
#include "lob/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace lob {

// Resting orders for one instrument: price levels per side plus an
// order-ID -> location index.
//
// All container nodes (list nodes of resting orders, index entries, price
// levels) come from a NodeArena owned by the book (M4.8), so adding and removing
// orders does not call malloc/free in steady state.
//
// This is a passive data structure. It does no validation beyond assertions and
// emits no events; the matching engine decides what may rest and reports
// accepts/rejects/trades. Callers must not rest an order that would cross the
// book (the engine matches first and rests only the remainder).
class OrderBook {
public:
    // Price ordering chosen at runtime so that bids (descending) and asks
    // (ascending) share one map type, and therefore one iterator type that the
    // index can store. The branch is perfectly predictable per map.
    struct PriceOrder {
        bool descending = false;
        constexpr bool operator()(Price a, Price b) const noexcept {
            return descending ? b < a : a < b;
        }
    };
    // begin() is the best price on both sides.
    using Levels =
        std::map<Price, PriceLevel, PriceOrder, PoolAllocator<std::pair<const Price, PriceLevel>>>;

    // Where a resting order lives. Both iterators stay valid until that order
    // (or, for `level`, the whole level) is erased: std::map and std::list are
    // node-based, and a level is erased only once it holds no orders.
    struct Location {
        Side side;
        Levels::iterator level;
        PriceLevel::Handle handle;
    };

    // Result of one fill against the front of the best level.
    struct Fill {
        OrderId resting_id;
        Price price;
        Qty qty;
    };

    OrderBook() = default;
    // Not copyable: the copies' nodes would come from this book's arena. Movable:
    // the arena is on the heap, so the moved-to book's containers still point at
    // it. A moved-from book may only be destroyed.
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;
    OrderBook(OrderBook&&) noexcept = default;
    OrderBook& operator=(OrderBook&&) = delete;

    // Rest a new order at the back of its price level's queue.
    // Preconditions: !contains(id), qty > 0. O(log L) in the number of levels.
    void add(OrderId id, Side side, Price price, Qty qty, Timestamp ts = 0);

    // Fill up to `max_qty` against the oldest order at the best price on
    // `resting_side`. Keeps the book consistent: a fully filled order leaves the
    // index, and an emptied level is erased. Does not check prices; the caller
    // decides whether the incoming order crosses.
    // Preconditions: that side is non-empty, max_qty > 0. O(1) amortised.
    Fill fill_best(Side resting_side, Qty max_qty);

    // Remove a resting order. Returns its remaining qty, or nullopt if `id` is not
    // resting. Erases the level if it becomes empty. O(1) average.
    std::optional<Qty> cancel(OrderId id);

    // Shrink a resting order by `by`, keeping its time priority. Returns the
    // remaining qty (0: the order left the book), or nullopt if `id` is not
    // resting. Precondition: 0 < by <= remaining. O(1) average.
    std::optional<Qty> reduce(OrderId id, Qty by);

    // Best level on each side; BookLevel::empty() if that side has no orders. O(1).
    [[nodiscard]] BookLevel best_bid() const noexcept { return best_of(bids_); }
    [[nodiscard]] BookLevel best_ask() const noexcept { return best_of(asks_); }
    [[nodiscard]] TopOfBook top() const noexcept { return {best_bid(), best_ask()}; }

    // Up to `n` best levels on `side`, best first, as (price, total qty). O(n).
    [[nodiscard]] std::vector<BookLevel> depth(Side side, std::size_t n) const;

    [[nodiscard]] bool contains(OrderId id) const noexcept { return index_.contains(id); }
    // nullptr if the order is not resting.
    [[nodiscard]] const Location* find(OrderId id) const noexcept;

    [[nodiscard]] std::size_t order_count() const noexcept { return index_.size(); }
    [[nodiscard]] std::size_t level_count(Side side) const noexcept { return levels(side).size(); }
    [[nodiscard]] bool empty() const noexcept { return index_.empty(); }
    // Memory the book's node pool has reserved from the system (its peak footprint).
    [[nodiscard]] std::size_t pool_bytes_reserved() const noexcept {
        return arena_->bytes_reserved();
    }

    // Read-only access to the level maps for invariant checks and tests.
    [[nodiscard]] const Levels& bids() const noexcept { return bids_; }
    [[nodiscard]] const Levels& asks() const noexcept { return asks_; }
    [[nodiscard]] const Levels& levels(Side side) const noexcept {
        return side == Side::Buy ? bids_ : asks_;
    }

private:
    // Distinct name: a non-const overload of levels() would be picked (then fail access
    // checks) for callers holding a non-const OrderBook.
    [[nodiscard]] Levels& levels_mut(Side side) noexcept {
        return side == Side::Buy ? bids_ : asks_;
    }
    [[nodiscard]] static BookLevel best_of(const Levels& levels) noexcept;

    using Index = std::unordered_map<OrderId, Location, std::hash<OrderId>, std::equal_to<OrderId>,
                                     PoolAllocator<std::pair<const OrderId, Location>>>;

    // Declared first: destroyed after the containers that return nodes to it.
    std::unique_ptr<NodeArena> arena_ = std::make_unique<NodeArena>();
    Levels bids_{PriceOrder{.descending = true}, Levels::allocator_type(arena_.get())};
    Levels asks_{PriceOrder{.descending = false}, Levels::allocator_type(arena_.get())};
    Index index_{Index::allocator_type(arena_.get())};
    std::uint64_t next_seq_ = 0; // arrival counter for RestingOrder::seq
};

} // namespace lob
