#include "lob/invariants.hpp"

#include <cstdint>
#include <iterator>
#include <string>
#include <utility>

namespace lob {

namespace {

std::string s(std::int64_t v) {
    return std::to_string(v);
}
std::string u(std::uint64_t v) {
    return std::to_string(v);
}
std::string side_name(Side side) {
    return std::string(to_string(side));
}
std::size_t idx(Side side) {
    return static_cast<std::size_t>(side);
}

Qty side_total(const OrderBook& book, Side side) {
    Qty total = 0;
    for (const auto& [px, lvl] : book.levels(side)) {
        total += lvl.total_qty();
    }
    return total;
}

} // namespace

// ---------------------------------------------------------------------------
// Structural checks
// ---------------------------------------------------------------------------

std::optional<std::string> check_book(const OrderBook& book) {
    const BookLevel bid = book.best_bid();
    const BookLevel ask = book.best_ask();
    if (!bid.empty() && !ask.empty() && bid.price >= ask.price) {
        return "crossed book: best bid " + s(bid.price) + " >= best ask " + s(ask.price);
    }

    std::size_t orders_in_levels = 0;
    for (const Side side : {Side::Buy, Side::Sell}) {
        const OrderBook::Levels& levels = book.levels(side);
        std::optional<Price> prev_price;
        for (auto it = levels.begin(); it != levels.end(); ++it) {
            const Price key = it->first;
            const PriceLevel& lvl = it->second;
            // Error text is built only when a check fails: building it eagerly for
            // every level and order made periodic checks dominate replay_cli (M4.7).
            const auto where = [&] { return side_name(side) + " level " + s(key); };

            if (lvl.empty()) {
                return where() + ": empty level left in the book";
            }
            if (lvl.price() != key) {
                return where() + ": level reports price " + s(lvl.price());
            }
            if (prev_price && !(side == Side::Buy ? key < *prev_price : key > *prev_price)) {
                return where() + ": levels not sorted best-first (previous " + s(*prev_price) + ")";
            }
            prev_price = key;

            Qty sum = 0;
            std::optional<std::uint64_t> prev_seq;
            for (auto o = lvl.begin(); o != lvl.end(); ++o) {
                const auto order = [&] { return where() + ", order " + u(o->id); };
                if (o->qty <= 0) {
                    return order() + ": non-positive remaining qty " + s(o->qty);
                }
                if (prev_seq && o->seq <= *prev_seq) {
                    return order() + ": FIFO violated (seq " + u(o->seq) + " after " +
                           u(*prev_seq) + ")";
                }
                prev_seq = o->seq;

                const OrderBook::Location* loc = book.find(o->id);
                if (loc == nullptr) {
                    return order() + ": resting order missing from the index";
                }
                if (loc->side != side || loc->level != it || &*loc->handle != &*o) {
                    return order() + ": index entry points somewhere else";
                }
                sum += o->qty;
                ++orders_in_levels;
            }
            if (sum != lvl.total_qty()) {
                return where() + ": total_qty " + s(lvl.total_qty()) + " != sum of orders " +
                       s(sum);
            }
        }
    }
    // Every level order maps to a distinct index entry (each handle matched its own
    // node), so equal counts mean the index has no stale or extra entries.
    if (orders_in_levels != book.order_count()) {
        return "index has " + u(book.order_count()) + " entries but the book holds " +
               u(orders_in_levels) + " orders";
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Conservation checks
// ---------------------------------------------------------------------------

void ConservationChecker::begin(const OrderMsg& msg, const OrderBook& book) {
    msg_ = msg;
    before_ = {side_total(book, Side::Buy), side_total(book, Side::Sell)};
    count_before_ = book.order_count();
    cancel_target_qty_.reset();
    if (const OrderBook::Location* loc = book.find(msg.id)) {
        cancel_target_qty_ = loc->handle->qty;
        cancel_target_side_ = loc->side;
        cancel_target_seq_ = loc->handle->seq;
    }
    accepted_ = rejected_ = 0;
    traded_ = cancelled_requested_ = market_unfilled_ = reduced_ = 0;
    reduce_events_ = 0;
    reduce_reported_remaining_ = -1;
    last_trade_price_.reset();
    error_.reset();
}

void ConservationChecker::note(std::string error) {
    if (!error_) {
        error_ = std::move(error);
    }
}

void ConservationChecker::on_accepted(const OrderMsg& msg) {
    ++accepted_;
    if (!(msg == msg_)) {
        note("accepted message differs from the one being processed");
    }
    if (down_) {
        down_->on_accepted(msg);
    }
}

void ConservationChecker::on_trade(const Trade& t) {
    traded_ += t.qty;
    if (t.aggressor_id != msg_.id || t.aggressor_side != msg_.side) {
        note("trade aggressor " + u(t.aggressor_id) + " is not the incoming order " + u(msg_.id));
    }
    if (t.qty <= 0) {
        note("trade with non-positive qty " + s(t.qty));
    }
    const bool buy = msg_.side == Side::Buy;
    if (msg_.type == MsgType::Limit && (buy ? t.price > msg_.price : t.price < msg_.price)) {
        note("trade at " + s(t.price) + " is through the limit " + s(msg_.price));
    }
    if (last_trade_price_ && (buy ? t.price < *last_trade_price_ : t.price > *last_trade_price_)) {
        note("price priority violated: trade at " + s(t.price) + " after " + s(*last_trade_price_));
    }
    last_trade_price_ = t.price;
    if (down_) {
        down_->on_trade(t);
    }
}

void ConservationChecker::on_cancelled(OrderId id, Qty remaining, CancelReason reason) {
    if (id != msg_.id) {
        note("cancel event for " + u(id) + " while processing " + u(msg_.id));
    }
    (reason == CancelReason::Requested ? cancelled_requested_ : market_unfilled_) += remaining;
    if (down_) {
        down_->on_cancelled(id, remaining, reason);
    }
}

void ConservationChecker::on_rejected(const OrderMsg& msg, RejectReason reason) {
    ++rejected_;
    if (down_) {
        down_->on_rejected(msg, reason);
    }
}

void ConservationChecker::on_reduced(OrderId id, Qty reduced_by, Qty remaining) {
    if (id != msg_.id) {
        note("reduce event for " + u(id) + " while processing " + u(msg_.id));
    }
    reduced_ += reduced_by;
    ++reduce_events_;
    reduce_reported_remaining_ = remaining;
    if (down_) {
        down_->on_reduced(id, reduced_by, remaining);
    }
}

void ConservationChecker::on_top_of_book(const TopOfBook& top) {
    if (down_) {
        down_->on_top_of_book(top);
    }
}

std::optional<std::string> ConservationChecker::end(const OrderBook& book) {
    if (error_) {
        return error_;
    }
    const std::array<Qty, 2> after{side_total(book, Side::Buy), side_total(book, Side::Sell)};
    const Side own = msg_.side;
    const Side opp = opposite(own);
    const auto what = [&] {
        return std::string(to_string(msg_.type)) + " " + u(msg_.id) + ": ";
    }; // only on failure

    if (rejected_ + accepted_ != 1) {
        return what() + "expected exactly one accept or reject, got " + s(accepted_) +
               " accepts and " + s(rejected_) + " rejects";
    }
    if (rejected_ == 1) {
        if (traded_ != 0 || cancelled_requested_ != 0 || market_unfilled_ != 0 ||
            reduce_events_ != 0) {
            return what() + "rejected message still traded, cancelled or reduced";
        }
        if (after != before_ || book.order_count() != count_before_) {
            return what() + "rejected message changed the book";
        }
        return std::nullopt;
    }

    switch (msg_.type) {
    case MsgType::Limit: {
        const OrderBook::Location* loc = book.find(msg_.id);
        const Qty rested = loc ? loc->handle->qty : 0;
        if (cancelled_requested_ != 0 || market_unfilled_ != 0 || reduce_events_ != 0) {
            return what() + "limit order produced a cancel or reduce event";
        }
        if (msg_.qty != traded_ + rested) {
            return what() + "qty " + s(msg_.qty) + " != traded " + s(traded_) + " + rested " +
                   s(rested);
        }
        if (loc) {
            const PriceLevel& lvl = loc->level->second;
            if (loc->side != own || lvl.price() != msg_.price) {
                return what() + "remainder rested at the wrong side or price";
            }
            if (std::prev(lvl.end())->id != msg_.id) {
                return what() + "remainder is not at the back of its level";
            }
        }
        if (after[idx(own)] != before_[idx(own)] + rested ||
            after[idx(opp)] != before_[idx(opp)] - traded_) {
            return what() + "side totals not conserved";
        }
        break;
    }
    case MsgType::Market:
        if (book.contains(msg_.id)) {
            return what() + "market order rested";
        }
        if (cancelled_requested_ != 0 || reduce_events_ != 0) {
            return what() + "market order produced a requested cancel or reduce";
        }
        if (msg_.qty != traded_ + market_unfilled_) {
            return what() + "qty " + s(msg_.qty) + " != traded " + s(traded_) + " + unfilled " +
                   s(market_unfilled_);
        }
        if (market_unfilled_ > 0 && after[idx(opp)] != 0) {
            return what() + "unfilled remainder cancelled while the opposite side still has " +
                   s(after[idx(opp)]);
        }
        if (after[idx(own)] != before_[idx(own)] ||
            after[idx(opp)] != before_[idx(opp)] - traded_) {
            return what() + "side totals not conserved";
        }
        break;
    case MsgType::Cancel: {
        if (!cancel_target_qty_) {
            return what() + "accepted a cancel for an order that was not resting";
        }
        if (traded_ != 0 || market_unfilled_ != 0) {
            return what() + "cancel produced trades or a market cancel";
        }
        if (reduce_events_ != 0) {
            return what() + "cancel produced a reduce event";
        }
        if (cancelled_requested_ != *cancel_target_qty_) {
            return what() + "cancelled " + s(cancelled_requested_) + " but " +
                   s(*cancel_target_qty_) + " was resting";
        }
        if (book.contains(msg_.id)) {
            return what() + "order still resting after cancel";
        }
        const Side cs = cancel_target_side_;
        if (after[idx(cs)] != before_[idx(cs)] - cancelled_requested_ ||
            after[idx(opposite(cs))] != before_[idx(opposite(cs))]) {
            return what() + "side totals not conserved";
        }
        break;
    }
    case MsgType::Reduce: {
        if (!cancel_target_qty_) {
            return what() + "accepted a reduce for an order that was not resting";
        }
        if (traded_ != 0 || cancelled_requested_ != 0 || market_unfilled_ != 0) {
            return what() + "reduce produced trades or cancels";
        }
        if (reduce_events_ != 1 || reduced_ != msg_.qty) {
            return what() + "expected one reduce event of " + s(msg_.qty) + ", got " +
                   s(reduce_events_) + " totalling " + s(reduced_);
        }
        const Qty expected = *cancel_target_qty_ - msg_.qty;
        if (reduce_reported_remaining_ != expected) {
            return what() + "reported remaining " + s(reduce_reported_remaining_) +
                   " != " + s(expected);
        }
        const OrderBook::Location* loc = book.find(msg_.id);
        if (expected == 0 && loc != nullptr) {
            return what() + "order still resting after reducing to zero";
        }
        if (expected > 0) {
            if (loc == nullptr || loc->handle->qty != expected) {
                return what() + "order missing or wrong qty after reduce";
            }
            if (loc->handle->seq != cancel_target_seq_) {
                return what() + "reduce changed the order's queue position";
            }
        }
        const Side cs = cancel_target_side_;
        if (after[idx(cs)] != before_[idx(cs)] - msg_.qty ||
            after[idx(opposite(cs))] != before_[idx(opposite(cs))]) {
            return what() + "side totals not conserved";
        }
        break;
    }
    }
    return std::nullopt;
}

} // namespace lob
