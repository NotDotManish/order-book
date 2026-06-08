#pragma once

// Invariant checks for the book and the matching engine. Diagnostic tools: the
// engine never calls them, so they cost nothing unless a test or tool opts in.

#include "lob/event_sink.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace lob {

// Structural invariants of a book between messages. Returns a description of
// the first violation, or nullopt. O(N) in resting orders.
//   1. Not crossed: best bid < best ask.
//   2. Levels: none empty; map key == level price; sorted best-first;
//      total_qty == sum of order qtys; every remaining qty > 0.
//   3. FIFO: arrival seq strictly increasing from front to back of each level.
//   4. Index consistent: every resting order is indexed with its true side,
//      level and handle, and the index has no extra entries.
[[nodiscard]] std::optional<std::string> check_book(const OrderBook& book);

// Per-message conservation checks. An EventSink placed between the engine and an
// optional downstream sink (events are forwarded unchanged):
//
//   ConservationChecker chk(&downstream);
//   MatchingEngine engine(chk);
//   chk.begin(msg, engine.book());
//   engine.process(msg);
//   if (auto err = chk.end(engine.book())) { ... }
//
// Checks, for the message just processed:
//   limit:   qty == traded + rested; side totals move by +rested / -traded; a rested
//            remainder sits at its limit price at the back of its level.
//   market:  qty == traded + unfilled; nothing rests; any unfilled remainder means
//            the opposite side is now empty.
//   cancel:  cancelled qty == qty that was resting; removed from that side only.
//   reduce:  reduced by exactly qty; remaining reported == resting - qty; the order
//            keeps its arrival seq (queue position) or is gone at zero; only its
//            side's total drops, by qty.
//   reject:  no other events; book totals and order count unchanged.
//   trades:  belong to this aggressor, qty > 0, never through the limit, and prices
//            move only away from the touch during a sweep (price priority).
class ConservationChecker final : public EventSink {
public:
    explicit ConservationChecker(EventSink* downstream = nullptr) noexcept : down_(downstream) {}

    void begin(const OrderMsg& msg, const OrderBook& book);
    [[nodiscard]] std::optional<std::string> end(const OrderBook& book);

    void on_accepted(const OrderMsg& msg) override;
    void on_trade(const Trade& trade) override;
    void on_cancelled(OrderId id, Qty remaining, CancelReason reason) override;
    void on_rejected(const OrderMsg& msg, RejectReason reason) override;
    void on_reduced(OrderId id, Qty reduced_by, Qty remaining) override;
    void on_top_of_book(const TopOfBook& top) override;

private:
    void note(std::string error); // keep the first error seen during the message

    EventSink* down_;

    // State captured by begin().
    OrderMsg msg_{};
    std::array<Qty, 2> before_{}; // total resting qty per side (index = Side)
    std::size_t count_before_ = 0;
    std::optional<Qty> cancel_target_qty_; // qty resting under msg_.id, if any
    Side cancel_target_side_ = Side::Buy;
    std::uint64_t cancel_target_seq_ = 0;

    // Accumulated from events.
    int accepted_ = 0;
    int rejected_ = 0;
    Qty traded_ = 0;
    Qty cancelled_requested_ = 0;
    Qty market_unfilled_ = 0;
    Qty reduced_ = 0;
    int reduce_events_ = 0;
    Qty reduce_reported_remaining_ = -1;
    std::optional<Price> last_trade_price_;
    std::optional<std::string> error_;
};

} // namespace lob
