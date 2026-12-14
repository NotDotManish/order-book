#include "lob/order_book.hpp"

#include <algorithm>
#include <cassert>

namespace lob {

namespace {

template <class Levels>
PriceLevel& level_at(Levels& levels, Price price) {
    // try_emplace constructs PriceLevel(price) only if the level is new.
    return levels.try_emplace(price, price).first->second;
}

template <class Levels>
BookLevel best_of(const Levels& levels) noexcept {
    if (levels.empty()) {
        return {};
    }
    const PriceLevel& lvl = levels.begin()->second;
    return {lvl.price(), lvl.total_qty()};
}

template <class Levels>
std::vector<BookLevel> top_n(const Levels& levels, std::size_t n) {
    std::vector<BookLevel> out;
    out.reserve(std::min(n, levels.size()));
    for (auto it = levels.begin(); it != levels.end() && out.size() < n; ++it) {
        out.push_back({it->second.price(), it->second.total_qty()});
    }
    return out;
}

} // namespace

void OrderBook::add(OrderId id, Side side, Price price, Qty qty, Timestamp ts) {
    assert(!contains(id));
    assert(qty > 0);

    PriceLevel& lvl = side == Side::Buy ? level_at(bids_, price) : level_at(asks_, price);
    const PriceLevel::Handle h = lvl.push_back(id, qty, ts);
    index_.emplace(id, Location{side, price, &lvl, h});
}

BookLevel OrderBook::best_bid() const noexcept { return best_of(bids_); }
BookLevel OrderBook::best_ask() const noexcept { return best_of(asks_); }

std::vector<BookLevel> OrderBook::depth(Side side, std::size_t n) const {
    return side == Side::Buy ? top_n(bids_, n) : top_n(asks_, n);
}

const OrderBook::Location* OrderBook::find(OrderId id) const noexcept {
    const auto it = index_.find(id);
    return it == index_.end() ? nullptr : &it->second;
}

} // namespace lob
