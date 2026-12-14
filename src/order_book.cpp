#include "lob/order_book.hpp"

#include <algorithm>
#include <cassert>

namespace lob {

void OrderBook::add(OrderId id, Side side, Price price, Qty qty, Timestamp ts) {
    assert(!contains(id));
    assert(qty > 0);

    // try_emplace constructs PriceLevel(price, arena) only if the level is new.
    const Levels::iterator lvl = levels_mut(side).try_emplace(price, price, arena_.get()).first;
    const PriceLevel::Handle h = lvl->second.push_back(id, qty, ts, next_seq_++);
    index_.emplace(id, Location{side, lvl, h});
}

OrderBook::Fill OrderBook::fill_best(Side resting_side, Qty max_qty) {
    Levels& side = levels_mut(resting_side);
    assert(!side.empty());
    assert(max_qty > 0);

    const Levels::iterator best = side.begin();
    PriceLevel& lvl = best->second;
    const RestingOrder& front = lvl.front();
    const Fill fill{front.id, lvl.price(), std::min(max_qty, front.qty)};

    if (lvl.fill_front(fill.qty)) {
        index_.erase(fill.resting_id); // fully filled: no longer resting
    }
    if (lvl.empty()) {
        side.erase(best); // no index entry can point here any more
    }
    return fill;
}

std::optional<Qty> OrderBook::cancel(OrderId id) {
    const auto it = index_.find(id); // O(1) average
    if (it == index_.end()) {
        return std::nullopt;
    }
    const Location loc = it->second;
    index_.erase(it);

    const Qty remaining = loc.level->second.erase(loc.handle); // O(1) list unlink
    if (loc.level->second.empty()) {
        levels_mut(loc.side).erase(loc.level); // O(1) amortised: erase by iterator, no search
    }
    return remaining;
}

std::optional<Qty> OrderBook::reduce(OrderId id, Qty by) {
    const auto it = index_.find(id);
    if (it == index_.end()) {
        return std::nullopt;
    }
    const Location loc = it->second;
    const Qty remaining = loc.level->second.reduce(loc.handle, by);
    if (remaining == 0) {
        index_.erase(it);
        if (loc.level->second.empty()) {
            levels_mut(loc.side).erase(loc.level);
        }
    }
    return remaining;
}

BookLevel OrderBook::best_of(const Levels& levels) noexcept {
    if (levels.empty()) {
        return {};
    }
    const PriceLevel& lvl = levels.begin()->second;
    return {lvl.price(), lvl.total_qty()};
}

std::vector<BookLevel> OrderBook::depth(Side side, std::size_t n) const {
    const Levels& lv = levels(side);
    std::vector<BookLevel> out;
    out.reserve(std::min(n, lv.size()));
    for (auto it = lv.begin(); it != lv.end() && out.size() < n; ++it) {
        out.push_back({it->second.price(), it->second.total_qty()});
    }
    return out;
}

const OrderBook::Location* OrderBook::find(OrderId id) const noexcept {
    const auto it = index_.find(id);
    return it == index_.end() ? nullptr : &it->second;
}

} // namespace lob
