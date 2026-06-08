#pragma once

#include "lob/event_sink.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

namespace lob {

// Single-threaded price-time priority matching engine for one instrument.
// Takes one OrderMsg at a time and reports everything through the EventSink;
// it does no I/O and owns no threads.
//
// Event order for one message:
//   rejected:  on_rejected only (book unchanged)
//   cancel:    on_accepted, on_cancelled(Requested), then on_top_of_book if changed
//   reduce:    on_accepted, on_reduced, then on_top_of_book if changed
//   accepted:  on_accepted, then on_trade per fill (in fill order),
//              then on_cancelled(MarketUnfilled) for a market order's unfilled
//              remainder, then on_top_of_book if the best bid or ask changed.
class MatchingEngine {
public:
    // The sink must outlive the engine.
    explicit MatchingEngine(EventSink& sink) noexcept : sink_(sink) {}

    void process(const OrderMsg& msg);

    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }

private:
    void process_limit(const OrderMsg& msg);
    void process_market(const OrderMsg& msg);
    void process_cancel(const OrderMsg& msg);
    void process_reduce(const OrderMsg& msg);

    // Checks shared by limit and market orders. Emits on_rejected and returns
    // false if the message is invalid.
    bool validate_new(const OrderMsg& msg);

    // Fill `msg` against the opposite side while it crosses (a market order
    // crosses every level). Returns the unfilled qty.
    Qty match(const OrderMsg& msg);

    OrderBook book_;
    EventSink& sink_;
};

} // namespace lob
