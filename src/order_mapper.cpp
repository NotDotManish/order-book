#include "lob/order_mapper.hpp"

#include <utility>

namespace lob::itch {

namespace {

// The engine accepts a new limit order only with qty in [1, kMaxOrderQty] and price > 0.
bool engine_accepts_limit(const Event& e) noexcept {
    return e.shares > 0 && e.shares <= kMaxOrderQty && e.price > 0;
}

} // namespace

OrderMapper::OrderMapper(std::string symbol) : symbol_(std::move(symbol)) {}

void OrderMapper::reduce(OrderId ref, Qty shares) {
    const auto it = live_.find(ref);
    // Engine rejects (order untouched): unknown ref, qty <= 0, qty > remaining.
    if (it == live_.end() || shares <= 0 || shares > it->second.remaining) {
        return;
    }
    it->second.remaining -= shares;
    if (it->second.remaining == 0) {
        live_.erase(it);
    }
}

BookOps OrderMapper::map(const Event& e) {
    BookOps ops;
    if (e.kind == EventKind::Malformed) {
        return ops;
    }
    if (e.kind == EventKind::StockDirectory && !locate_ &&
        (symbol_.empty() || e.symbol() == symbol_)) {
        locate_ = e.locate;
        symbol_ = std::string(e.symbol());
    }
    if (!locate_ || e.locate != *locate_) {
        return ops;
    }
    ++symbol_messages;
    const auto push = [&ops](const OrderMsg& m) { ops.msgs[ops.count++] = m; };

    switch (e.kind) {
    case EventKind::AddOrder:
        push(OrderMsg::limit(e.ref, e.side, e.price, e.shares, e.ts));
        if (engine_accepts_limit(e)) {
            live_.try_emplace(
                e.ref, Live{e.side, e.shares}); // duplicate ref: engine rejects, keep the original
        }
        break;
    case EventKind::OrderExecuted:
    case EventKind::OrderExecutedWithPrice:
    case EventKind::OrderCancel:
        push(OrderMsg::reduce(e.ref, e.shares, e.ts));
        reduce(e.ref, e.shares);
        break;
    case EventKind::OrderDelete:
        push(OrderMsg::cancel(e.ref, e.ts));
        live_.erase(e.ref);
        break;
    case EventKind::OrderReplace: {
        // Same mapping as reconstruction_ops: cancel the original, add the new
        // order on the original's side (a replace loses time priority).
        push(OrderMsg::cancel(e.ref, e.ts));
        const auto it = live_.find(e.ref);
        if (it == live_.end()) {
            ops.unresolved = true;
            ++unresolved;
            break;
        }
        const Side side = it->second.side;
        live_.erase(it);
        push(OrderMsg::limit(e.new_ref, side, e.price, e.shares, e.ts));
        if (engine_accepts_limit(e)) {
            live_.try_emplace(e.new_ref, Live{side, e.shares});
        }
        break;
    }
    default:
        break;
    }
    return ops;
}

} // namespace lob::itch
