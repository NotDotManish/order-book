#pragma once

// Naive reference matching engine for differential testing.
//
// Deliberately simple and slow: every resting order (both sides) lives in one
// vector in arrival order, and every decision is a linear scan. Price-time
// priority is the *definition* of which order trades next ("best price; on a tie,
// the earliest arrival"), not a property of a data structure. It shares only the
// message/event types with the real engine, none of its book code.
//
// Spec it implements (must match MatchingEngine exactly):
//   New order (limit or market):
//     qty <= 0 or qty > kMaxOrderQty  -> reject InvalidQty
//     limit and price <= 0            -> reject InvalidPrice
//     id already resting              -> reject DuplicateId
//     else: accepted; trade against the best opposite order while qty remains and
//     (market, or the best opposite price is at/through the limit); each trade
//     prints at the resting price; then a limit remainder rests at the back of the
//     queue, a market remainder is cancelled (MarketUnfilled).
//   Cancel: id not resting -> reject UnknownId; else accepted, cancelled(Requested).
//   Reduce: qty <= 0 or qty > kMaxOrderQty -> InvalidQty; id not resting -> UnknownId;
//     qty > remaining -> InvalidQty; else accepted, reduced(qty, remaining - qty).
//     The order keeps its place (it is shrunk where it stands); at zero it is removed.
//   After any accepted message: on_top_of_book if best bid/ask (price or qty) changed.

#include "book_snapshot.hpp"
#include "lob/event_sink.hpp"
#include "lob/types.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <vector>

namespace lob {

class ReferenceEngine {
public:
    explicit ReferenceEngine(EventSink& sink) noexcept : sink_(sink) {}

    void process(const OrderMsg& m) {
        if (m.type == MsgType::Cancel) {
            cancel(m);
        } else if (m.type == MsgType::Reduce) {
            reduce(m);
        } else {
            new_order(m);
        }
    }

    [[nodiscard]] TopOfBook top() const { return {best_level(Side::Buy), best_level(Side::Sell)}; }

    [[nodiscard]] BookSnapshot snapshot() const {
        BookSnapshot s;
        for (const Side side : {Side::Buy, Side::Sell}) {
            // Distinct prices on this side, best first.
            std::vector<Price> prices;
            for (const auto& o : orders_) {
                if (o.side == side &&
                    std::find(prices.begin(), prices.end(), o.price) == prices.end()) {
                    prices.push_back(o.price);
                }
            }
            std::sort(prices.begin(), prices.end(), [side](Price a, Price b) {
                return better(side, a, b);
            });
            auto& out = side == Side::Buy ? s.bids : s.asks;
            for (const Price p : prices) {
                LevelSnapshot ls{p, 0, {}};
                for (const auto& o : orders_) { // vector order == arrival order == FIFO
                    if (o.side == side && o.price == p) {
                        ls.orders.emplace_back(o.id, o.qty);
                        ls.total_qty += o.qty;
                    }
                }
                out.push_back(std::move(ls));
            }
        }
        return s;
    }

    [[nodiscard]] std::size_t order_count() const noexcept { return orders_.size(); }

private:
    struct Order {
        OrderId id;
        Side side;
        Price price;
        Qty qty; // remaining
    };

    // Is price `a` strictly better than `b` for resting orders on `side`?
    static bool better(Side side, Price a, Price b) noexcept {
        return side == Side::Buy ? a > b : a < b;
    }

    [[nodiscard]] std::optional<std::size_t> find(OrderId id) const {
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            if (orders_[i].id == id) {
                return i;
            }
        }
        return std::nullopt;
    }

    // Next resting order to trade on `side`: best price, then earliest arrival.
    // Strict `better` keeps the first (earliest) order on a price tie.
    [[nodiscard]] std::optional<std::size_t> next_to_trade(Side side) const {
        std::optional<std::size_t> best;
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            if (orders_[i].side == side &&
                (!best || better(side, orders_[i].price, orders_[*best].price))) {
                best = i;
            }
        }
        return best;
    }

    [[nodiscard]] BookLevel best_level(Side side) const {
        const auto i = next_to_trade(side);
        if (!i) {
            return {};
        }
        BookLevel l{orders_[*i].price, 0};
        for (const auto& o : orders_) {
            if (o.side == side && o.price == l.price) {
                l.qty += o.qty;
            }
        }
        return l;
    }

    void emit_top_if_changed(const TopOfBook& before) {
        const TopOfBook after = top();
        if (after != before) {
            sink_.on_top_of_book(after);
        }
    }

    void new_order(const OrderMsg& m) {
        if (m.qty <= 0 || m.qty > kMaxOrderQty) {
            sink_.on_rejected(m, RejectReason::InvalidQty);
            return;
        }
        if (m.type == MsgType::Limit && m.price <= 0) {
            sink_.on_rejected(m, RejectReason::InvalidPrice);
            return;
        }
        if (find(m.id)) {
            sink_.on_rejected(m, RejectReason::DuplicateId);
            return;
        }
        sink_.on_accepted(m);
        const TopOfBook before = top();

        const Side resting_side = opposite(m.side);
        Qty remaining = m.qty;
        while (remaining > 0) {
            const auto i = next_to_trade(resting_side);
            if (!i) {
                break;
            }
            Order& r = orders_[*i];
            const bool crosses = m.side == Side::Buy ? r.price <= m.price : r.price >= m.price;
            if (m.type == MsgType::Limit && !crosses) {
                break;
            }
            const Qty q = std::min(remaining, r.qty);
            sink_.on_trade(Trade{m.id, r.id, r.price, q, m.ts, m.side});
            r.qty -= q;
            remaining -= q;
            if (r.qty == 0) {
                orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*i));
            }
        }

        if (remaining > 0) {
            if (m.type == MsgType::Limit) {
                orders_.push_back({m.id, m.side, m.price, remaining});
            } else {
                sink_.on_cancelled(m.id, remaining, CancelReason::MarketUnfilled);
            }
        }
        emit_top_if_changed(before);
    }

    void cancel(const OrderMsg& m) {
        const auto i = find(m.id);
        if (!i) {
            sink_.on_rejected(m, RejectReason::UnknownId);
            return;
        }
        const TopOfBook before = top();
        const Qty remaining = orders_[*i].qty;
        orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*i));
        sink_.on_accepted(m);
        sink_.on_cancelled(m.id, remaining, CancelReason::Requested);
        emit_top_if_changed(before);
    }

    void reduce(const OrderMsg& m) {
        if (m.qty <= 0 || m.qty > kMaxOrderQty) {
            sink_.on_rejected(m, RejectReason::InvalidQty);
            return;
        }
        const auto i = find(m.id);
        if (!i) {
            sink_.on_rejected(m, RejectReason::UnknownId);
            return;
        }
        if (m.qty > orders_[*i].qty) {
            sink_.on_rejected(m, RejectReason::InvalidQty);
            return;
        }
        const TopOfBook before = top();
        orders_[*i].qty -= m.qty; // shrink in place: position (time priority) unchanged
        const Qty remaining = orders_[*i].qty;
        if (remaining == 0) {
            orders_.erase(orders_.begin() + static_cast<std::ptrdiff_t>(*i));
        }
        sink_.on_accepted(m);
        sink_.on_reduced(m.id, m.qty, remaining);
        emit_top_if_changed(before);
    }

    std::vector<Order> orders_; // all resting orders, arrival order
    EventSink& sink_;
};

} // namespace lob
