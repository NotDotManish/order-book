#include "lob/matching_engine.hpp"

#include <optional>

namespace lob {

namespace {

// Does an incoming order on `side` with limit `limit` trade against a resting
// level at `level_price`? A buy crosses asks at or below its limit; a sell
// crosses bids at or above its limit.
constexpr bool crosses(Side side, Price limit, Price level_price) noexcept {
    return side == Side::Buy ? level_price <= limit : level_price >= limit;
}

} // namespace

void MatchingEngine::process(const OrderMsg& msg) {
    switch (msg.type) {
    case MsgType::Limit:
        process_limit(msg);
        break;
    case MsgType::Market:
        process_market(msg);
        break;
    case MsgType::Cancel:
        process_cancel(msg);
        break;
    case MsgType::Reduce:
        process_reduce(msg);
        break;
    }
}

void MatchingEngine::process_reduce(const OrderMsg& msg) {
    // Validation order: qty sanity, then the ID must be resting, then it must hold
    // at least `qty` (a larger reduce means inconsistent input; surface it).
    if (msg.qty <= 0 || msg.qty > kMaxOrderQty) {
        sink_.on_rejected(msg, RejectReason::InvalidQty);
        return;
    }
    const OrderBook::Location* loc = book_.find(msg.id);
    if (loc == nullptr) {
        sink_.on_rejected(msg, RejectReason::UnknownId);
        return;
    }
    if (msg.qty > loc->handle->qty) {
        sink_.on_rejected(msg, RejectReason::InvalidQty);
        return;
    }
    const TopOfBook before = book_.top();
    const Qty remaining = *book_.reduce(msg.id, msg.qty);
    sink_.on_accepted(msg);
    sink_.on_reduced(msg.id, msg.qty, remaining);

    const TopOfBook after = book_.top();
    if (after != before) {
        sink_.on_top_of_book(after);
    }
}

void MatchingEngine::process_cancel(const OrderMsg& msg) {
    const TopOfBook before = book_.top();

    // One hash lookup finds and removes the order; no search of levels or queues.
    const std::optional<Qty> remaining = book_.cancel(msg.id);
    if (!remaining) {
        // Never seen, already filled, already cancelled, or a market order (never rests).
        sink_.on_rejected(msg, RejectReason::UnknownId);
        return;
    }
    sink_.on_accepted(msg);
    sink_.on_cancelled(msg.id, *remaining, CancelReason::Requested);

    const TopOfBook after = book_.top();
    if (after != before) {
        sink_.on_top_of_book(after);
    }
}

bool MatchingEngine::validate_new(const OrderMsg& msg) {
    if (msg.qty <= 0 || msg.qty > kMaxOrderQty) {
        sink_.on_rejected(msg, RejectReason::InvalidQty);
        return false;
    }
    if (msg.type == MsgType::Limit && msg.price <= 0) {
        sink_.on_rejected(msg, RejectReason::InvalidPrice);
        return false;
    }
    // Checked for market orders too: even though they never rest, reusing a live
    // ID would make trade reports ambiguous.
    if (book_.contains(msg.id)) {
        sink_.on_rejected(msg, RejectReason::DuplicateId);
        return false;
    }
    return true;
}

void MatchingEngine::process_limit(const OrderMsg& msg) {
    if (!validate_new(msg)) {
        return;
    }
    sink_.on_accepted(msg);
    const TopOfBook before = book_.top();

    const Qty remaining = match(msg);
    if (remaining > 0) {
        book_.add(msg.id, msg.side, msg.price, remaining, msg.ts);
    }

    const TopOfBook after = book_.top();
    if (after != before) {
        sink_.on_top_of_book(after);
    }
}

void MatchingEngine::process_market(const OrderMsg& msg) {
    if (!validate_new(msg)) {
        return;
    }
    sink_.on_accepted(msg);
    const TopOfBook before = book_.top();

    // A market order has no price to rest at: whatever the book cannot fill is
    // cancelled, never rested.
    const Qty remaining = match(msg);
    if (remaining > 0) {
        sink_.on_cancelled(msg.id, remaining, CancelReason::MarketUnfilled);
    }

    const TopOfBook after = book_.top();
    if (after != before) {
        sink_.on_top_of_book(after);
    }
}

Qty MatchingEngine::match(const OrderMsg& msg) {
    const Side resting_side = opposite(msg.side);
    const bool is_market = msg.type == MsgType::Market;
    Qty remaining = msg.qty;

    while (remaining > 0) {
        const BookLevel best =
            resting_side == Side::Buy ? book_.best_bid() : book_.best_ask();
        if (best.empty()) {
            break; // opposite side exhausted
        }
        if (!is_market && !crosses(msg.side, msg.price, best.price)) {
            break; // limit reached
        }
        // Price priority: always the best level. Time priority: always its oldest order.
        const OrderBook::Fill fill = book_.fill_best(resting_side, remaining);
        remaining -= fill.qty;
        // Trades print at the resting order's price (the aggressor gets any improvement).
        sink_.on_trade(Trade{msg.id, fill.resting_id, fill.price, fill.qty, msg.ts, msg.side});
    }
    return remaining;
}

} // namespace lob
