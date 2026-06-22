#include "lob/itch_decoder.hpp"

#include <algorithm>

namespace lob::itch {

namespace {

std::array<char, 8> stock_at(std::span<const std::uint8_t> m, std::size_t off) noexcept {
    std::array<char, 8> s{};
    std::copy_n(reinterpret_cast<const char*>(&m[off]), 8, s.begin());
    return s;
}

// 'B'/'S' -> Side; false for anything else.
bool side_at(std::span<const std::uint8_t> m, std::size_t off, Side& out) noexcept {
    if (m[off] == 'B') {
        out = Side::Buy;
        return true;
    }
    if (m[off] == 'S') {
        out = Side::Sell;
        return true;
    }
    return false;
}

Price price4(const std::uint8_t* p) noexcept {
    return static_cast<Price>(be32(p));
}
Qty qty32(const std::uint8_t* p) noexcept {
    return static_cast<Qty>(be32(p));
}

} // namespace

std::string_view to_string(EventKind k) noexcept {
    switch (k) {
    case EventKind::AddOrder:
        return "ADD";
    case EventKind::OrderExecuted:
        return "EXECUTED";
    case EventKind::OrderExecutedWithPrice:
        return "EXECUTED_WITH_PRICE";
    case EventKind::OrderCancel:
        return "CANCEL";
    case EventKind::OrderDelete:
        return "DELETE";
    case EventKind::OrderReplace:
        return "REPLACE";
    case EventKind::Trade:
        return "TRADE";
    case EventKind::CrossTrade:
        return "CROSS_TRADE";
    case EventKind::BrokenTrade:
        return "BROKEN_TRADE";
    case EventKind::SystemEvent:
        return "SYSTEM_EVENT";
    case EventKind::StockDirectory:
        return "STOCK_DIRECTORY";
    case EventKind::TradingAction:
        return "TRADING_ACTION";
    case EventKind::Other:
        return "OTHER";
    case EventKind::Malformed:
        return "MALFORMED";
    }
    return "?";
}

std::string_view Event::symbol() const noexcept {
    std::string_view s(stock.data(), stock.size());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) {
        s.remove_suffix(1);
    }
    return s;
}

Event decode(std::span<const std::uint8_t> m) noexcept {
    Event e;
    if (m.size() < kHeaderLen) {
        e.kind = EventKind::Malformed;
        return e;
    }
    const Header h = read_header(m);
    e.type = h.type;
    e.locate = h.locate;
    e.ts = static_cast<Timestamp>(h.timestamp_ns);

    const std::size_t expected = message_length(h.type);
    if (expected != 0 && m.size() != expected) {
        e.kind = EventKind::Malformed;
        return e;
    }
    const std::uint8_t* p = m.data();
    switch (h.type) {
    case 'A':
    case 'F':
        // ref@11(8) side@19(1) shares@20(4) stock@24(8) price@32(4) [F: mpid@36(4)]
        e.kind = EventKind::AddOrder;
        e.ref = be64(p + 11);
        e.shares = qty32(p + 20);
        e.stock = stock_at(m, 24);
        e.price = price4(p + 32);
        if (!side_at(m, 19, e.side)) {
            e.kind = EventKind::Malformed;
        }
        break;
    case 'E': // ref@11(8) shares@19(4) match@23(8)
        e.kind = EventKind::OrderExecuted;
        e.ref = be64(p + 11);
        e.shares = qty32(p + 19);
        e.match = be64(p + 23);
        break;
    case 'C': // ref@11(8) shares@19(4) match@23(8) printable@31(1) price@32(4)
        e.kind = EventKind::OrderExecutedWithPrice;
        e.ref = be64(p + 11);
        e.shares = qty32(p + 19);
        e.match = be64(p + 23);
        e.printable = p[31] != 'N';
        e.price = price4(p + 32);
        break;
    case 'X': // ref@11(8) cancelled_shares@19(4)
        e.kind = EventKind::OrderCancel;
        e.ref = be64(p + 11);
        e.shares = qty32(p + 19);
        break;
    case 'D': // ref@11(8)
        e.kind = EventKind::OrderDelete;
        e.ref = be64(p + 11);
        break;
    case 'U': // original_ref@11(8) new_ref@19(8) shares@27(4) price@31(4)
        e.kind = EventKind::OrderReplace;
        e.ref = be64(p + 11);
        e.new_ref = be64(p + 19);
        e.shares = qty32(p + 27);
        e.price = price4(p + 31);
        break;
    case 'P': // ref@11(8) side@19(1) shares@20(4) stock@24(8) price@32(4) match@36(8)
        e.kind = EventKind::Trade;
        e.ref = be64(p + 11);
        e.shares = qty32(p + 20);
        e.stock = stock_at(m, 24);
        e.price = price4(p + 32);
        e.match = be64(p + 36);
        if (!side_at(m, 19, e.side)) {
            e.kind = EventKind::Malformed;
        }
        break;
    case 'Q': // shares@11(8) stock@19(8) price@27(4) match@31(8) cross_type@39(1)
        e.kind = EventKind::CrossTrade;
        e.shares = static_cast<Qty>(be64(p + 11));
        e.stock = stock_at(m, 19);
        e.price = price4(p + 27);
        e.match = be64(p + 31);
        e.code = static_cast<char>(p[39]);
        break;
    case 'B': // match@11(8)
        e.kind = EventKind::BrokenTrade;
        e.match = be64(p + 11);
        break;
    case 'S': // event_code@11(1)
        e.kind = EventKind::SystemEvent;
        e.code = static_cast<char>(p[11]);
        break;
    case 'R': // stock@11(8) ...
        e.kind = EventKind::StockDirectory;
        e.stock = stock_at(m, 11);
        break;
    case 'H': // stock@11(8) trading_state@19(1) reserved@20(1) reason@21(4)
        e.kind = EventKind::TradingAction;
        e.stock = stock_at(m, 11);
        e.code = static_cast<char>(p[19]);
        break;
    default:
        e.kind = EventKind::Other;
        break;
    }
    return e;
}

BookOps reconstruction_ops(const Event& e, const OrderBook& book) noexcept {
    BookOps ops;
    const auto push = [&ops](const OrderMsg& m) { ops.msgs[ops.count++] = m; };
    switch (e.kind) {
    case EventKind::AddOrder:
        push(OrderMsg::limit(e.ref, e.side, e.price, e.shares, e.ts));
        break;
    case EventKind::OrderExecuted:
    case EventKind::OrderExecutedWithPrice:
    case EventKind::OrderCancel:
        push(OrderMsg::reduce(e.ref, e.shares, e.ts));
        break;
    case EventKind::OrderDelete:
        push(OrderMsg::cancel(e.ref, e.ts));
        break;
    case EventKind::OrderReplace: {
        // Side, symbol and attribution cannot change on a replace (spec 1.4.5), so
        // the new order takes the original's side. It joins the back of its new
        // level: a replace loses time priority.
        const OrderBook::Location* orig = book.find(e.ref);
        push(OrderMsg::cancel(e.ref, e.ts));
        if (orig != nullptr) {
            push(OrderMsg::limit(e.new_ref, orig->side, e.price, e.shares, e.ts));
        } else {
            ops.unresolved = true;
        }
        break;
    }
    default:
        break;
    }
    return ops;
}

} // namespace lob::itch
