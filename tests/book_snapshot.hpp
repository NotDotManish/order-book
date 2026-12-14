#pragma once

// Canonical, implementation-independent view of a book, used to compare the
// real engine with the reference engine: per side, levels best-first, each with
// its orders (id, remaining qty) in FIFO order.

#include "lob/order_book.hpp"
#include "lob/types.hpp"

#include <ostream>
#include <utility>
#include <vector>

namespace lob {

struct LevelSnapshot {
    Price price;
    Qty total_qty;
    std::vector<std::pair<OrderId, Qty>> orders; // FIFO: front = oldest
    friend bool operator==(const LevelSnapshot&, const LevelSnapshot&) = default;
};

struct BookSnapshot {
    std::vector<LevelSnapshot> bids; // highest price first
    std::vector<LevelSnapshot> asks; // lowest price first
    friend bool operator==(const BookSnapshot&, const BookSnapshot&) = default;
};

inline BookSnapshot snapshot(const OrderBook& book) {
    BookSnapshot s;
    for (const Side side : {Side::Buy, Side::Sell}) {
        auto& out = side == Side::Buy ? s.bids : s.asks;
        for (const auto& [price, level] : book.levels(side)) {
            LevelSnapshot ls{price, level.total_qty(), {}};
            for (const auto& o : level) {
                ls.orders.emplace_back(o.id, o.qty);
            }
            out.push_back(std::move(ls));
        }
    }
    return s;
}

inline void PrintTo(const BookSnapshot& s, std::ostream* os) {
    auto side = [os](const char* name, const std::vector<LevelSnapshot>& levels) {
        *os << name << ":";
        for (const auto& l : levels) {
            *os << " [" << l.price << " x " << l.total_qty << ":";
            for (const auto& [id, q] : l.orders) {
                *os << " " << id << "/" << q;
            }
            *os << "]";
        }
    };
    *os << "{";
    side("bids", s.bids);
    *os << " | ";
    side("asks", s.asks);
    *os << "}";
}

} // namespace lob
