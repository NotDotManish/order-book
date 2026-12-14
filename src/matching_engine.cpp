#include "lob/matching_engine.hpp"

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
    case MsgType::Market: // M1.6
    case MsgType::Cancel: // M1.7
        break;
    }
}

void MatchingEngine::process_limit(const OrderMsg& msg) {
    if (msg.qty <= 0) {
        sink_.on_rejected(msg, RejectReason::InvalidQty);
        return;
    }
    if (msg.price <= 0) {
        sink_.on_rejected(msg, RejectReason::InvalidPrice);
        return;
    }
    if (book_.contains(msg.id)) {
        sink_.on_rejected(msg, RejectReason::DuplicateId);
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

Qty MatchingEngine::match(const OrderMsg& msg) {
    const Side resting_side = opposite(msg.side);
    Qty remaining = msg.qty;

    while (remaining > 0) {
        const BookLevel best =
            resting_side == Side::Buy ? book_.best_bid() : book_.best_ask();
        if (best.empty() || !crosses(msg.side, msg.price, best.price)) {
            break;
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
