#pragma once

// Maps one symbol's ITCH events to engine messages without access to the
// engine's book, so it can run on the intake thread of the two-thread pipeline.
//
// Produces exactly what reconstruction mode sends the engine
// (itch::reconstruction_ops). The only book state that mapping needs is the
// side of the original order on a replace (U), so the mapper keeps its own
// index of live orders: ref -> {side, remaining shares}. It mirrors the
// engine's acceptance rules (duplicate ref, non-positive or oversized quantity,
// non-positive price, over-execution), so the index tracks the engine's book
// exactly even on an inconsistent feed. Entries are erased when an order is
// deleted, replaced or fully executed, so the index stays the size of the live
// book.
//
// Matching mode cannot be mapped here: deciding whether an execution is at the
// front of the visible queue needs the whole book. It stays in Replayer.

#include "lob/itch_decoder.hpp"
#include "lob/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

namespace lob::itch {

class OrderMapper {
public:
    // `symbol`: empty selects the first symbol in the stock directory (as Replayer).
    explicit OrderMapper(std::string symbol = {});

    // Engine messages for `e` (none for other symbols and non-book events).
    [[nodiscard]] BookOps map(const Event& e);

    [[nodiscard]] std::optional<std::uint16_t> locate() const noexcept { return locate_; }
    [[nodiscard]] const std::string& symbol() const noexcept { return symbol_; }
    [[nodiscard]] std::size_t live_orders() const noexcept { return live_.size(); }

    // Counts, for reports.
    std::uint64_t symbol_messages = 0;
    std::uint64_t unresolved = 0; // U of an order the index does not know

private:
    struct Live {
        Side side;
        Qty remaining;
    };
    void reduce(OrderId ref, Qty shares);

    std::string symbol_;
    std::optional<std::uint16_t> locate_;
    std::unordered_map<OrderId, Live> live_;
};

} // namespace lob::itch
