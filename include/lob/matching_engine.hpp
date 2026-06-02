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
//   accepted:  on_accepted, then on_trade per fill (in fill order),
//              then on_top_of_book if the best bid or ask changed.
class MatchingEngine {
public:
    // The sink must outlive the engine.
    explicit MatchingEngine(EventSink& sink) noexcept : sink_(sink) {}

    void process(const OrderMsg& msg);

    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }

private:
    void process_limit(const OrderMsg& msg);

    // Fill `msg` against the opposite side while it crosses. Returns unfilled qty.
    Qty match(const OrderMsg& msg);

    OrderBook book_;
    EventSink& sink_;
};

} // namespace lob
