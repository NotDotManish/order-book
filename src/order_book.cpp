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

template <class Levels, class Index>
OrderBook::Fill fill_front_of_best(Levels& levels, Index& index, Qty max_qty) {
    assert(!levels.empty());
    assert(max_qty > 0);

    const auto best = levels.begin();
    PriceLevel& lvl = best->second;
    const RestingOrder& front = lvl.front();
    const OrderBook::Fill fill{front.id, lvl.price(), std::min(max_qty, front.qty)};

    if (lvl.fill_front(fill.qty)) {
        index.erase(fill.resting_id); // fully filled: no longer resting
    }
    if (lvl.empty()) {
        levels.erase(best); // no index entry can point here any more
    }
    return fill;
}

} // namespace

OrderBook::Fill OrderBook::fill_best(Side resting_side, Qty max_qty) {
    return resting_side == Side::Buy ? fill_front_of_best(bids_, index_, max_qty)
                                     : fill_front_of_best(asks_, index_, max_qty);
}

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
