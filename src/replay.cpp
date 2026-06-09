#include "lob/replay.hpp"

#include <utility>

namespace lob {

using itch::Event;
using itch::EventKind;

std::string_view to_string(ReplayMode m) noexcept {
    return m == ReplayMode::Matching ? "matching" : "reconstruction";
}

void Replayer::Tap::on_trade(const Trade& t) {
    captured.push_back(t);
    ++trades;
    trade_shares += t.qty;
    down_.on_trade(t);
}

void Replayer::Tap::on_rejected(const OrderMsg& m, RejectReason r) {
    ++rejects;
    down_.on_rejected(m, r);
}

Replayer::Replayer(ReplayMode mode, EventSink& downstream, std::string symbol)
    : mode_(mode), symbol_(std::move(symbol)), tap_(downstream), engine_(tap_) {}

void Replayer::on_message(std::span<const std::uint8_t> msg) { apply(itch::decode(msg)); }

void Replayer::issue(const Event& e, std::string what) {
    if (stats_.issues.size() < ReplayStats::kMaxIssues) {
        stats_.issues.push_back({e.ts, e.type, e.ref, std::move(what)});
    }
}

void Replayer::send(const OrderMsg& m) {
    ++stats_.engine_messages;
    engine_.process(m);
    stats_.engine_rejects = tap_.rejects;
    stats_.engine_trades = tap_.trades;
    stats_.engine_trade_shares = tap_.trade_shares;
}

void Replayer::apply(const Event& e) {
    ++stats_.messages;
    if (e.kind == EventKind::Malformed) {
        ++stats_.malformed;
        return;
    }
    if (e.kind == EventKind::StockDirectory) {
        if (!locate_ && (symbol_.empty() || e.symbol() == symbol_)) {
            locate_ = e.locate;
            symbol_ = std::string(e.symbol());
        }
        if (!(locate_ && e.locate == *locate_)) {
            return;
        }
    }
    // Market-wide messages (locate 0) and other symbols do not touch this book.
    if (!locate_ || e.locate != *locate_) {
        return;
    }
    ++stats_.symbol_messages;
    ++stats_.by_kind[static_cast<std::size_t>(e.kind)];

    if (mode_ == ReplayMode::Matching &&
        (e.kind == EventKind::OrderExecuted || e.kind == EventKind::OrderExecutedWithPrice)) {
        match_execution(e);
        return;
    }
    const itch::BookOps ops = itch::reconstruction_ops(e, engine_.book());
    if (ops.unresolved) {
        ++stats_.unresolved;
        issue(e, "replace of an order the book does not know");
    }
    for (const OrderMsg& m : ops.view()) {
        send(m);
    }
}

void Replayer::match_execution(const Event& e) {
    ++stats_.feed_executions;
    stats_.feed_execution_shares += e.shares;

    const OrderBook& book = engine_.book();
    const OrderBook::Location* loc = book.find(e.ref);
    if (loc == nullptr) {
        ++stats_.exc_not_resting;
        issue(e, "executed order is not resting");
        return;
    }
    const OrderBook::Levels& levels = book.levels(loc->side);
    const bool at_best = loc->level == levels.begin();
    const bool at_front = at_best && &loc->level->second.front() == &*loc->handle;
    if (!at_front || e.shares > loc->handle->qty) {
        // Visible price-time priority does not explain this execution (or the data
        // is inconsistent). Apply it as the feed says to stay in sync.
        if (!at_best) {
            ++stats_.exc_not_best;
            issue(e, "executed order not at the best price");
        } else if (!at_front) {
            ++stats_.exc_not_front;
            issue(e, "executed order not first in its queue");
        }
        send(OrderMsg::reduce(e.ref, e.shares, e.ts));
        return;
    }

    // Let the engine choose: an incoming market order on the opposite side.
    const Side resting_side = loc->side;
    const Price display_price = loc->level->first;
    const OrderId aggressor = kAggressorIdBit | e.match;
    tap_.captured.clear();
    send(OrderMsg::market(aggressor, opposite(resting_side), e.shares, e.ts));

    const bool exact = tap_.captured.size() == 1 && tap_.captured[0].resting_id == e.ref &&
                       tap_.captured[0].price == display_price &&
                       tap_.captured[0].qty == e.shares && tap_.captured[0].aggressor_id == aggressor;
    if (exact) {
        ++stats_.matched;
    } else {
        ++stats_.trade_mismatches;
        issue(e, "engine traded something other than the executed order");
    }
    if (e.kind == EventKind::OrderExecutedWithPrice && e.price != display_price) {
        ++stats_.exec_price_differs;
    }
}

} // namespace lob
