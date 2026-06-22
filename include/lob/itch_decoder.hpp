#pragma once

// Nasdaq TotalView-ITCH 5.0 message decoding, in two steps:
//
//   1. decode(bytes) -> Event          stateless: fixed-offset big-endian fields
//                                      into a typed Event (no book knowledge)
//   2. reconstruction_ops(Event, book) the event's direct effect on the book as
//      -> up to 2 OrderMsg             engine messages ("reconstruction mode")
//
// Matching mode (executions replayed as incoming aggressive orders) builds on
// the same Event in M3.3. Field offsets follow the ITCH 5.0 specification.

#include "lob/itch_framing.hpp"
#include "lob/order_book.hpp"
#include "lob/types.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace lob::itch {

enum class EventKind : std::uint8_t {
    AddOrder,               // A, F
    OrderExecuted,          // E   (at the resting order's display price)
    OrderExecutedWithPrice, // C   (at `price`, which differs from the display price)
    OrderCancel,            // X   partial cancel
    OrderDelete,            // D
    OrderReplace,           // U   `ref` -> `new_ref`, new `shares` and `price`
    Trade,                  // P   hidden (non-displayed) order executed: no book effect
    CrossTrade,             // Q   opening/closing/IPO cross print: no book effect
    BrokenTrade,            // B   no book effect
    SystemEvent,            // S   `code` = event code (O, S, Q, M, E, C)
    StockDirectory,         // R   `stock`
    TradingAction,          // H   `stock`, `code` = trading state (H, P, Q, T)
    Other,                  // any other (administrative / imbalance) message
    Malformed,              // known type with the wrong length, or an invalid field
};

[[nodiscard]] std::string_view to_string(EventKind k) noexcept;

struct Event {
    EventKind kind = EventKind::Other;
    char type = 0;
    std::uint16_t locate = 0;
    Timestamp ts = 0;            // nanoseconds since midnight
    OrderId ref = 0;             // order reference (U: the original)
    OrderId new_ref = 0;         // U only
    Side side = Side::Buy;       // A, F, P
    Qty shares = 0;              // A F E C X U P Q
    Price price = 0;             // A F U P: display/match price; C: execution price; Q: cross price
    std::uint64_t match = 0;     // E C P Q B
    bool printable = true;       // C: false = non-printable execution
    char code = 0;               // S event code, H trading state, Q cross type
    std::array<char, 8> stock{}; // A F P Q R H: space-padded symbol

    [[nodiscard]] std::string_view symbol() const noexcept;
};

// Decodes one framed ITCH message (without its 2-byte length prefix).
[[nodiscard]] Event decode(std::span<const std::uint8_t> msg) noexcept;

// Up to two engine messages for one feed event.
struct BookOps {
    std::array<OrderMsg, 2> msgs{};
    std::uint8_t count = 0;
    // True if the event refers to an order the book does not know, so its full
    // effect cannot be expressed (only possible for U, whose side comes from the
    // original order). The ops still include whatever can be expressed.
    bool unresolved = false;

    [[nodiscard]] std::span<const OrderMsg> view() const& noexcept { return {msgs.data(), count}; }
    // A view of a temporary would dangle, e.g. `for (m : mapper.map(e).view())`
    // (the range-for keeps only the span alive, not the BookOps). Name it first.
    std::span<const OrderMsg> view() const&& = delete;
};

// Reconstruction mode: apply the feed's own book changes directly.
//   A, F       -> Limit(ref, side, price, shares)
//   E, C, X    -> Reduce(ref, shares)                 (executions/partial cancels shrink the order)
//   D          -> Cancel(ref)
//   U          -> Cancel(ref) + Limit(new_ref, side of ref, price, shares)
//   otherwise  -> nothing
// ITCH reference numbers are used as OrderIds, Price(4) integers as ticks.
[[nodiscard]] BookOps reconstruction_ops(const Event& e, const OrderBook& book) noexcept;

} // namespace lob::itch
