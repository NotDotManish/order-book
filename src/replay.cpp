#include "lob/replay.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace lob {

using itch::Event;
using itch::EventKind;

std::string_view to_string(ReplayMode m) noexcept {
    return m == ReplayMode::Matching ? "matching" : "reconstruction";
}

std::string_view to_string(IssueKind k) noexcept {
    switch (k) {
    case IssueKind::Reject:
        return "engine reject (reference does not resolve)";
    case IssueKind::Unresolved:
        return "replace of unknown order";
    case IssueKind::ReconstructionTrade:
        return "engine trade in reconstruction mode";
    case IssueKind::NotResting:
        return "executed order not resting";
    case IssueKind::NotBestPrice:
        return "executed order not at best price";
    case IssueKind::NotFirstInQueue:
        return "executed order not first in queue";
    case IssueKind::TradeMismatch:
        return "engine traded the wrong order";
    case IssueKind::Crossed:
        return "book crossed or locked";
    case IssueKind::BookInvariant:
        return "book invariant violated";
    case IssueKind::Conservation:
        return "conservation violated";
    }
    return "?";
}

bool is_violation(IssueKind k) noexcept {
    return k != IssueKind::NotBestPrice && k != IssueKind::NotFirstInQueue &&
           k != IssueKind::NotResting;
}

std::uint64_t ReplayStats::violations() const noexcept {
    std::uint64_t n = 0;
    for (std::size_t k = 0; k < kIssueKinds; ++k) {
        if (is_violation(static_cast<IssueKind>(k))) {
            n += issue_counts[k];
        }
    }
    return n;
}

void Replayer::Tap::on_trade(const Trade& t) {
    captured.push_back(t);
    ++trades;
    trade_shares += t.qty;
    down_.on_trade(t);
}

void Replayer::Tap::on_rejected(const OrderMsg& m, RejectReason r) {
    rejected.emplace_back(m, r);
    down_.on_rejected(m, r);
}

Replayer::Replayer(ReplayMode mode, EventSink& downstream, std::string symbol,
                   ValidationOptions validation)
    : mode_(mode), symbol_(std::move(symbol)), validation_(validation), tap_(downstream),
      checker_(&tap_), engine_(validation.conservation ? static_cast<EventSink&>(checker_) : tap_) {
}

void Replayer::on_message(std::span<const std::uint8_t> msg) {
    apply(itch::decode(msg));
}

void Replayer::issue(IssueKind kind, const Event& e, OrderId ref, std::string what) {
    ++stats_.issue_counts[static_cast<std::size_t>(kind)];
    if (stats_.issues.size() < ReplayStats::kMaxIssues) {
        stats_.issues.push_back({kind, e.ts, e.type, ref, std::move(what)});
    }
}

void Replayer::send(const Event& e, const OrderMsg& m) {
    ++stats_.engine_messages;
    if (record_ != nullptr) {
        record_->push_back(m);
    }
    tap_.captured.clear();
    tap_.rejected.clear();
    if (validation_.conservation) {
        checker_.begin(m, engine_.book());
    }
    engine_.process(m);
    if (validation_.conservation) {
        ++stats_.conservation_checks;
        if (auto err = checker_.end(engine_.book())) {
            issue(IssueKind::Conservation, e, m.id, std::move(*err));
        }
    }
    for (const auto& [msg, reason] : tap_.rejected) {
        if (is_strategy_id(msg.id)) {
            ++stats_.strategy_rejects; // e.g. cancelling a quote that just filled: the strategy's
                                       // concern
            continue;
        }
        ++stats_.engine_rejects;
        ++stats_.rejects_by_reason[static_cast<std::size_t>(reason)];
        issue(IssueKind::Reject, e, msg.id,
              std::string(to_string(msg.type)) + " rejected: " + std::string(to_string(reason)));
    }
    if (mode_ == ReplayMode::Reconstruction && !tap_.captured.empty()) {
        issue(IssueKind::ReconstructionTrade, e, m.id,
              "feed add crossed the book and traded " + std::to_string(tap_.captured.size()) +
                  " time(s)");
    }
    for (const Trade& t : tap_.captured) {
        if (is_strategy_id(t.resting_id)) {
            ++stats_.strategy_fills;
            stats_.strategy_fill_shares += t.qty;
        }
    }
    stats_.engine_trades = tap_.trades;
    stats_.engine_trade_shares = tap_.trade_shares;
}

void Replayer::send_feed_limit(const Event& e, const OrderMsg& m) {
    if (strategy_active_) {
        // Strategy quotes on the other side that this feed order is priced
        // through. Nasdaq's own book never crosses, so these are normally
        // strategy orders only; stop at the first feed order (if the feed itself
        // crossed, the engine trades it and validation reports it as before).
        const OrderBook::Levels& opp = engine_.book().levels(opposite(m.side));
        const auto crosses = [&](Price p) {
            return m.side == Side::Buy ? p <= m.price : p >= m.price;
        };
        Qty strategy_qty = 0;
        std::vector<OrderId> crossed;
        bool feed_order_reached = false;
        for (auto lvl = opp.begin(); lvl != opp.end() && crosses(lvl->first) && !feed_order_reached;
             ++lvl) {
            for (const RestingOrder& o : lvl->second) {
                if (!is_strategy_id(o.id)) {
                    feed_order_reached = true;
                    break;
                }
                strategy_qty += o.qty;
                crossed.push_back(o.id);
            }
        }
        if (strategy_qty > 0) {
            // The feed order would have traded with the quotes it is priced
            // through: fill them with a synthetic aggressor of at most their
            // total size (so it trades only with them and never rests).
            const std::uint64_t fills_before = stats_.strategy_fills;
            send(e, OrderMsg::limit(kAggressorIdBit | m.id, m.side, m.price,
                                    std::min(strategy_qty, m.qty), m.ts));
            stats_.strategy_fills_on_crossing_adds += stats_.strategy_fills - fills_before;
            // Whatever is left of those quotes is priced through the market: cancel it.
            for (const OrderId id : crossed) {
                if (engine_.book().contains(id)) {
                    send(e, OrderMsg::cancel(id, m.ts));
                    ++stats_.strategy_orders_crossed_out;
                }
            }
        }
    }
    send(e, m); // the feed order rests with its full size, as the feed says
}

void Replayer::submit(const OrderMsg& m) {
    if (mode_ != ReplayMode::Matching) {
        throw std::logic_error(
            "strategy orders need matching mode (feed executions must be matched by the engine)");
    }
    if (!is_strategy_id(m.id)) {
        throw std::invalid_argument("strategy order IDs must be in [2^62, 2^63)");
    }
    if (m.type == MsgType::Market) {
        throw std::invalid_argument(
            "strategy market orders are not supported: they would take the feed's liquidity");
    }
    if (m.type == MsgType::Limit) {
        const BookLevel opp =
            m.side == Side::Buy ? engine_.book().best_ask() : engine_.book().best_bid();
        if (!opp.empty() && (m.side == Side::Buy ? m.price >= opp.price : m.price <= opp.price)) {
            throw std::invalid_argument(
                "strategy limit order would cross the book (orders must be post-only)");
        }
    }
    strategy_active_ = true;
    ++stats_.strategy_messages;
    Event e;
    e.ts = m.ts;
    e.type = '*'; // marks strategy messages in issue reports
    e.ref = m.id;
    send(e, m);
}

void Replayer::check_after(const Event& e) {
    ++stats_.cross_checks;
    const BookLevel bid = engine_.book().best_bid();
    const BookLevel ask = engine_.book().best_ask();
    if (!bid.empty() && !ask.empty() && bid.price >= ask.price) {
        issue(IssueKind::Crossed, e, e.ref,
              "best bid " + std::to_string(bid.price) + " >= best ask " +
                  std::to_string(ask.price));
    }
    if (validation_.book_check_every != 0 &&
        stats_.symbol_messages % validation_.book_check_every == 0) {
        ++stats_.book_checks;
        if (auto err = check_book(engine_.book())) {
            issue(IssueKind::BookInvariant, e, e.ref, std::move(*err));
        }
    }
}

void Replayer::apply(const Event& e) {
    ++stats_.messages;
    if (e.kind == EventKind::Malformed) {
        ++stats_.malformed;
        return;
    }
    if (e.kind == EventKind::StockDirectory && !locate_ &&
        (symbol_.empty() || e.symbol() == symbol_)) {
        locate_ = e.locate;
        symbol_ = std::string(e.symbol());
    }
    // Market-wide messages (locate 0) and other symbols do not touch this book.
    if (!locate_ || e.locate != *locate_) {
        return;
    }
    ++stats_.symbol_messages;
    ++stats_.by_kind[static_cast<std::size_t>(e.kind)];
    last_ts_ = e.ts;

    if (mode_ == ReplayMode::Matching &&
        (e.kind == EventKind::OrderExecuted || e.kind == EventKind::OrderExecutedWithPrice)) {
        match_execution(e);
    } else {
        const itch::BookOps ops = itch::reconstruction_ops(e, engine_.book());
        if (ops.unresolved) {
            ++stats_.unresolved;
            issue(IssueKind::Unresolved, e, e.ref, "replace of an order the book does not know");
        }
        for (const OrderMsg& m : ops.view()) {
            if (m.type == MsgType::Limit && mode_ == ReplayMode::Matching) {
                send_feed_limit(e, m);
            } else {
                send(e, m);
            }
        }
    }
    check_after(e);
}

void Replayer::finish() {
    ++stats_.book_checks;
    if (auto err = check_book(engine_.book())) {
        Event end;
        end.ts = last_ts_;
        end.type = '-';
        issue(IssueKind::BookInvariant, end, 0, "at end of stream: " + std::move(*err));
    }
}

void Replayer::match_execution(const Event& e) {
    ++stats_.feed_executions;
    stats_.feed_execution_shares += e.shares;

    const OrderBook& book = engine_.book();
    const OrderBook::Location* loc = book.find(e.ref);
    if (loc == nullptr) {
        ++stats_.exc_not_resting;
        issue(IssueKind::NotResting, e, e.ref, "executed order is not resting");
        return;
    }
    // Priority is judged among the feed's own orders: strategy orders (M5.4) are
    // not in Nasdaq's book. Without strategy orders these loops stop at once.
    const OrderBook::Levels& levels = book.levels(loc->side);
    bool at_best = true;
    for (auto lvl = levels.begin(); lvl != loc->level && at_best; ++lvl) {
        at_best = std::all_of(lvl->second.begin(), lvl->second.end(),
                              [](const RestingOrder& o) { return is_strategy_id(o.id); });
    }
    bool at_front = at_best;
    for (auto o = loc->level->second.begin(); at_front && &*o != &*loc->handle; ++o) {
        at_front = is_strategy_id(o->id);
    }
    if (!at_front || e.shares > loc->handle->qty) {
        // Visible price-time priority does not explain this execution (or the data
        // is inconsistent, which the Reduce's reject will report). Apply it as the
        // feed says to stay in sync.
        if (!at_best) {
            ++stats_.exc_not_best;
            issue(IssueKind::NotBestPrice, e, e.ref, "executed order not at the best price");
        } else if (!at_front) {
            ++stats_.exc_not_front;
            issue(IssueKind::NotFirstInQueue, e, e.ref, "executed order not first in its queue");
        }
        send(e, OrderMsg::reduce(e.ref, e.shares, e.ts));
        return;
    }

    // Let the engine choose: an incoming market order on the opposite side.
    // Strategy orders ahead of the executed order (better price, or earlier at
    // the same price) fill first; the executed order gets the rest.
    const Side resting_side = loc->side;
    const Price display_price = loc->level->first;
    const OrderId aggressor = kAggressorIdBit | e.match;
    send(e, OrderMsg::market(aggressor, opposite(resting_side), e.shares, e.ts));

    Qty strategy_qty = 0, executed_qty = 0;
    bool only_expected =
        true; // every trade was against a strategy order or the executed order at its price
    for (const Trade& t : tap_.captured) {
        only_expected = only_expected && t.aggressor_id == aggressor;
        if (is_strategy_id(t.resting_id)) {
            strategy_qty += t.qty;
            ++stats_.strategy_fills_on_executions;
        } else if (t.resting_id == e.ref && t.price == display_price) {
            executed_qty += t.qty;
        } else {
            only_expected = false;
        }
    }
    if (only_expected && executed_qty + strategy_qty == e.shares) {
        ++stats_.matched;
    } else {
        ++stats_.trade_mismatches;
        issue(IssueKind::TradeMismatch, e, e.ref,
              "engine traded something other than the executed order");
    }
    if (strategy_qty > 0) {
        // No market impact: the feed order still executes everything the feed says.
        send(e, OrderMsg::reduce(e.ref, strategy_qty, e.ts));
    }
    if (e.kind == EventKind::OrderExecutedWithPrice && e.price != display_price) {
        ++stats_.exec_price_differs;
    }
}

namespace {

std::string hms(Timestamp ns) {
    const long long s = ns / 1'000'000'000;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02lld:%02lld:%02lld.%09lld", s / 3600, s % 3600 / 60, s % 60,
                  static_cast<long long>(ns % 1'000'000'000));
    return buf;
}

double pct(std::uint64_t a, std::uint64_t b) {
    return b == 0 ? 0.0 : 100.0 * static_cast<double>(a) / static_cast<double>(b);
}

} // namespace

void print_report(std::FILE* out, const Replayer& r) {
    const ReplayStats& s = r.stats();
    using ull = unsigned long long;
    std::fprintf(out, "Replay: %s, mode %s\n",
                 r.symbol().empty() ? "(symbol not found)" : r.symbol().c_str(),
                 std::string(to_string(r.mode())).c_str());
    std::fprintf(out, "  messages            %llu total, %llu for the symbol, %llu malformed\n",
                 ull(s.messages), ull(s.symbol_messages), ull(s.malformed));
    std::fprintf(out, "  by type            ");
    for (std::size_t k = 0; k < s.by_kind.size(); ++k) {
        if (s.by_kind[k] != 0) {
            std::fprintf(out, " %s=%llu",
                         std::string(itch::to_string(static_cast<EventKind>(k))).c_str(),
                         ull(s.by_kind[k]));
        }
    }
    std::fprintf(out,
                 "\n  engine              %llu messages, %llu trades (%lld shares), %llu rejects\n",
                 ull(s.engine_messages), ull(s.engine_trades),
                 static_cast<long long>(s.engine_trade_shares), ull(s.engine_rejects));
    std::fprintf(out, "  final book          orders %zu, bid levels %zu, ask levels %zu\n",
                 r.book().order_count(), r.book().level_count(Side::Buy),
                 r.book().level_count(Side::Sell));

    if (r.mode() == ReplayMode::Matching) {
        std::fprintf(out, "Matching (feed executions vs engine trades)\n");
        std::fprintf(out, "  feed executions     %llu (%lld shares)\n", ull(s.feed_executions),
                     static_cast<long long>(s.feed_execution_shares));
        std::fprintf(out, "  matched exactly     %llu (%.3f%%)\n", ull(s.matched),
                     pct(s.matched, s.feed_executions));
        std::fprintf(out, "  trade mismatches    %llu\n", ull(s.trade_mismatches));
        std::fprintf(out,
                     "  priority exceptions %llu not resting, %llu not at best price, %llu not "
                     "first in queue\n",
                     ull(s.exc_not_resting), ull(s.exc_not_best), ull(s.exc_not_front));
        std::fprintf(
            out, "  C price differs     %llu (expected: executed at a price other than display)\n",
            ull(s.exec_price_differs));
    }

    if (s.strategy_messages != 0) {
        std::fprintf(out, "Strategy (orders resting alongside the feed)\n");
        std::fprintf(out, "  messages            %llu sent, %llu rejected\n",
                     ull(s.strategy_messages), ull(s.strategy_rejects));
        std::fprintf(out,
                     "  fills               %llu (%lld shares): %llu ahead of executed orders, "
                     "%llu by crossing feed orders\n",
                     ull(s.strategy_fills), static_cast<long long>(s.strategy_fill_shares),
                     ull(s.strategy_fills_on_executions), ull(s.strategy_fills_on_crossing_adds));
        std::fprintf(out, "  quotes crossed out  %llu\n", ull(s.strategy_orders_crossed_out));
    }

    std::fprintf(out, "Validation\n");
    std::fprintf(out, "  checks run          %llu cross, %llu full book, %llu conservation\n",
                 ull(s.cross_checks), ull(s.book_checks), ull(s.conservation_checks));
    std::fprintf(out, "  violations          %llu\n", ull(s.violations()));
    for (std::size_t k = 0; k < kIssueKinds; ++k) {
        if (s.issue_counts[k] != 0) {
            const auto kind = static_cast<IssueKind>(k);
            std::fprintf(out, "    %-44s %llu%s\n", std::string(to_string(kind)).c_str(),
                         ull(s.issue_counts[k]),
                         is_violation(kind) ? "" : "  (exchange behaviour, not an error)");
        }
    }
    if (!s.issues.empty()) {
        std::fprintf(out, "First %zu issues\n", s.issues.size());
        for (const ReplayIssue& i : s.issues) {
            std::fprintf(out, "  %s %c ref %llu: %s\n", hms(i.ts).c_str(), i.type, ull(i.ref),
                         i.what.c_str());
        }
    }
}

} // namespace lob
