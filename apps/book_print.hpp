#pragma once

// Book printing shared by the command-line apps.

#include "lob/order_book.hpp"
#include "lob/types.hpp"

#include <cstdio>
#include <string>

namespace lob::apps {

// ITCH Price(4) ticks as dollars with 4 decimals.
inline std::string dollars(Price p) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld.%04lld", static_cast<long long>(p / 10'000),
                  static_cast<long long>(p % 10'000));
    return buf;
}

inline std::string ticks(Price p) {
    return std::to_string(p);
}

// Top `n` levels per side, side by side.
inline void print_book(const OrderBook& book, std::size_t n, std::string (*price)(Price)) {
    const auto bids = book.depth(Side::Buy, n);
    const auto asks = book.depth(Side::Sell, n);
    std::printf("Book (top %zu levels, price x shares)\n  %-26s %s\n", n, "BID", "ASK");
    if (bids.empty() && asks.empty()) {
        std::printf("  (empty)\n");
    }
    for (std::size_t i = 0; i < bids.size() || i < asks.size(); ++i) {
        std::string b, a;
        if (i < bids.size()) {
            b = price(bids[i].price) + " x " + std::to_string(bids[i].qty);
        }
        if (i < asks.size()) {
            a = price(asks[i].price) + " x " + std::to_string(asks[i].qty);
        }
        if (a.empty()) {
            std::printf("  %s\n", b.c_str());
        } else {
            std::printf("  %-26s %s\n", b.c_str(), a.c_str());
        }
    }
}

} // namespace lob::apps
