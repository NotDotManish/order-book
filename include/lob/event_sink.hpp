#pragma once

#include "lob/types.hpp"

#include <cstdint>
#include <string_view>

namespace lob {

enum class RejectReason : std::uint8_t {
    DuplicateId = 0,  // new order reuses an ID that is live in the book
    UnknownId = 1,    // cancel/reduce for an ID not resting in the book
    InvalidQty = 2,   // qty <= 0 or qty > kMaxOrderQty; reduce by more than remains
    InvalidPrice = 3, // limit price <= 0
};

enum class CancelReason : std::uint8_t {
    Requested = 0,      // explicit Cancel message
    MarketUnfilled = 1, // remainder of a market order once the opposite side is exhausted
};

[[nodiscard]] constexpr std::string_view to_string(RejectReason r) noexcept {
    switch (r) {
    case RejectReason::DuplicateId:
        return "DUPLICATE_ID";
    case RejectReason::UnknownId:
        return "UNKNOWN_ID";
    case RejectReason::InvalidQty:
        return "INVALID_QTY";
    case RejectReason::InvalidPrice:
        return "INVALID_PRICE";
    }
    return "?";
}

[[nodiscard]] constexpr std::string_view to_string(CancelReason r) noexcept {
    switch (r) {
    case CancelReason::Requested:
        return "REQUESTED";
    case CancelReason::MarketUnfilled:
        return "MARKET_UNFILLED";
    }
    return "?";
}

// Best price and total quantity on one side. qty == 0 means the side is empty
// (price is then meaningless).
struct BookLevel {
    Price price = 0;
    Qty qty = 0;

    [[nodiscard]] constexpr bool empty() const noexcept { return qty == 0; }
    friend constexpr bool operator==(const BookLevel&, const BookLevel&) = default;
};

struct TopOfBook {
    BookLevel bid;
    BookLevel ask;

    friend constexpr bool operator==(const TopOfBook&, const TopOfBook&) = default;
};

// Everything the engine reports goes through this interface; the engine itself
// does no I/O. Default implementations do nothing, so a sink overrides only the
// events it needs (and a plain EventSink works as a null sink).
//
// Calls happen synchronously on the matching thread, in event order. Sinks must
// not call back into the engine.
class EventSink {
public:
    virtual ~EventSink() = default;

    // Message passed validation and will be processed.
    virtual void on_accepted(const OrderMsg& /*msg*/) {}
    // One fill. A sweep across several resting orders produces several calls.
    virtual void on_trade(const Trade& /*trade*/) {}
    // Order left the book (or never rested) with `remaining` unfilled.
    virtual void on_cancelled(OrderId /*id*/, Qty /*remaining*/, CancelReason /*reason*/) {}
    // Resting order shrank by `reduced_by` (partial cancel) and keeps its queue
    // position; `remaining == 0` means it has left the book.
    virtual void on_reduced(OrderId /*id*/, Qty /*reduced_by*/, Qty /*remaining*/) {}
    // Message was invalid; book state is unchanged.
    virtual void on_rejected(const OrderMsg& /*msg*/, RejectReason /*reason*/) {}
    // Best bid/ask changed (price or quantity) as a result of the last message.
    virtual void on_top_of_book(const TopOfBook& /*top*/) {}
};

} // namespace lob
