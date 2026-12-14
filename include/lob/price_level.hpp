#pragma once

#include "lob/node_pool.hpp"
#include "lob/types.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <list>

namespace lob {

// An order resting in the book. Side and price are implied by the level that
// holds it, so they are not stored per order.
struct RestingOrder {
    OrderId id;
    Qty qty; // remaining (unfilled) quantity, always > 0 while resting
    Timestamp ts;
    // Book-wide arrival sequence number. Strictly increasing from front to back
    // of every level, which makes time priority checkable (source timestamps can
    // tie or go backwards, so they cannot prove arrival order).
    std::uint64_t seq;
};

// All resting orders at one price on one side, in time priority (FIFO: oldest
// at the front), plus their aggregate remaining quantity.
//
// std::list gives O(1) erase from the middle and iterators that stay valid while
// other orders are added or removed. The order-ID index stores a Handle to each
// order, which makes cancel O(1). List nodes come from the book's NodeArena
// (M4.8); a level constructed without one uses operator new.
class PriceLevel {
public:
    using Container = std::list<RestingOrder, PoolAllocator<RestingOrder>>;
    using Handle = Container::iterator;
    using const_iterator = Container::const_iterator;

    explicit PriceLevel(Price price, NodeArena* arena = nullptr) noexcept
        : price_(price), orders_(PoolAllocator<RestingOrder>(arena)) {}

    // Append at the back of the queue (lowest time priority). O(1).
    Handle push_back(OrderId id, Qty qty, Timestamp ts, std::uint64_t seq) {
        assert(qty > 0);
        assert(orders_.empty() || orders_.back().seq < seq);
        total_qty_ += qty;
        return orders_.insert(orders_.end(), RestingOrder{id, qty, ts, seq});
    }

    // Oldest order: next to trade. Precondition: !empty(). O(1).
    [[nodiscard]] const RestingOrder& front() const noexcept {
        assert(!empty());
        return orders_.front();
    }

    // Fill `qty` against the front order. Removes it if fully filled and returns
    // true in that case (the caller then drops it from the ID index).
    // Precondition: !empty() and 0 < qty <= front().qty. O(1).
    bool fill_front(Qty qty) noexcept {
        assert(!empty());
        RestingOrder& o = orders_.front();
        assert(qty > 0 && qty <= o.qty);
        o.qty -= qty;
        total_qty_ -= qty;
        if (o.qty == 0) {
            orders_.pop_front();
            return true;
        }
        return false;
    }

    // Shrink an order in place by `by` (partial cancel); it keeps its queue
    // position. Removes it if it reaches zero; the handle is then invalid.
    // Returns the remaining qty. Precondition: 0 < by <= h->qty. O(1).
    Qty reduce(Handle h, Qty by) noexcept {
        assert(by > 0 && by <= h->qty);
        h->qty -= by;
        total_qty_ -= by;
        const Qty remaining = h->qty;
        if (remaining == 0) {
            orders_.erase(h);
        }
        return remaining;
    }

    // Remove an order from anywhere in the queue (cancel). The handle must belong
    // to this level; it is invalid afterwards. Returns the removed remaining qty. O(1).
    Qty erase(Handle h) noexcept {
        const Qty remaining = h->qty;
        total_qty_ -= remaining;
        orders_.erase(h);
        return remaining;
    }

    [[nodiscard]] Price price() const noexcept { return price_; }
    [[nodiscard]] Qty total_qty() const noexcept { return total_qty_; }
    [[nodiscard]] std::size_t order_count() const noexcept { return orders_.size(); }
    [[nodiscard]] bool empty() const noexcept { return orders_.empty(); }

    // FIFO iteration (front = oldest), for depth queries and invariant checks.
    [[nodiscard]] const_iterator begin() const noexcept { return orders_.begin(); }
    [[nodiscard]] const_iterator end() const noexcept { return orders_.end(); }

private:
    Price price_;
    Qty total_qty_ = 0;
    Container orders_;
};

} // namespace lob
