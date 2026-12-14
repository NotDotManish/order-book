#pragma once

// Replays a Nasdaq ITCH 5.0 stream for one symbol through the matching engine,
// in one of two modes:
//
//   Reconstruction  Apply the feed's own book changes (reconstruction_ops). The
//                   engine is a bookkeeper; it never decides who trades. This is
//                   the validation baseline.
//
//   Matching        Adds, cancels, deletes and replaces are applied the same way,
//                   but each visible execution (E, C) is turned into an incoming
//                   *market* order on the opposite side for the executed shares,
//                   so the engine's own price-time matching decides which resting
//                   order trades. The replayer then checks that the engine traded
//                   exactly the order the feed says was executed, at its price,
//                   for the same shares.
//
// Matching mode keeps the book identical to Nasdaq's: an execution is only sent
// through the engine when the executed order is at the front of the best level
// on its side (where visible price-time priority says the next trade must come
// from). Otherwise it is recorded as a priority exception and applied directly
// as a Reduce, so later comparisons are not poisoned by an earlier divergence.

#include "lob/event_sink.hpp"
#include "lob/itch_decoder.hpp"
#include "lob/matching_engine.hpp"
#include "lob/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lob {

enum class ReplayMode : std::uint8_t { Reconstruction, Matching };

[[nodiscard]] std::string_view to_string(ReplayMode m) noexcept;

// Matching-mode aggressor IDs: the feed's day-unique match number with the top
// bit set, so they can never collide with a feed order reference.
inline constexpr OrderId kAggressorIdBit = OrderId{1} << 63;

struct ReplayIssue {
    Timestamp ts;
    char type;   // ITCH message type
    OrderId ref; // order reference involved
    std::string what;
};

struct ReplayStats {
    std::uint64_t messages = 0;      // every message seen (all symbols)
    std::uint64_t symbol_messages = 0; // messages for the replayed symbol
    std::array<std::uint64_t, 14> by_kind{}; // indexed by itch::EventKind, symbol only
    std::uint64_t malformed = 0;     // all symbols
    std::uint64_t engine_messages = 0;
    std::uint64_t engine_rejects = 0;
    std::uint64_t unresolved = 0;    // replace of an unknown order
    std::uint64_t engine_trades = 0;
    Qty engine_trade_shares = 0;

    // Matching mode: the feed's visible executions (E, C) and what the engine did.
    std::uint64_t feed_executions = 0;
    Qty feed_execution_shares = 0;
    std::uint64_t matched = 0;        // engine traded exactly the executed order
    std::uint64_t trade_mismatches = 0; // engine traded something else: an engine bug
    std::uint64_t exec_price_differs = 0; // C executions: feed price != display price (expected)
    // Priority exceptions: executions visible price-time priority does not explain.
    std::uint64_t exc_not_resting = 0; // executed order unknown to the book
    std::uint64_t exc_not_best = 0;    // executed order not at the best price
    std::uint64_t exc_not_front = 0;   // at the best price but not first in the queue

    std::vector<ReplayIssue> issues;   // first kMaxIssues issues, in order
    static constexpr std::size_t kMaxIssues = 20;
};

class Replayer {
public:
    // `symbol`: the symbol to replay. Empty: the first symbol in the stock
    // directory (convenient for files made by itch_extract).
    Replayer(ReplayMode mode, EventSink& downstream, std::string symbol = {});

    Replayer(const Replayer&) = delete;
    Replayer& operator=(const Replayer&) = delete;

    // Decode one framed ITCH message (without its length prefix) and apply it.
    void on_message(std::span<const std::uint8_t> msg);
    // Apply an already decoded event.
    void apply(const itch::Event& e);

    [[nodiscard]] ReplayMode mode() const noexcept { return mode_; }
    [[nodiscard]] const ReplayStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const OrderBook& book() const noexcept { return engine_.book(); }
    [[nodiscard]] std::optional<std::uint16_t> locate() const noexcept { return locate_; }

private:
    // Sits between the engine and the downstream sink: counts rejects and trades
    // and captures the trades of the message being sent, then forwards everything.
    class Tap final : public EventSink {
    public:
        explicit Tap(EventSink& down) noexcept : down_(down) {}
        void on_accepted(const OrderMsg& m) override { down_.on_accepted(m); }
        void on_trade(const Trade& t) override;
        void on_cancelled(OrderId id, Qty rem, CancelReason r) override { down_.on_cancelled(id, rem, r); }
        void on_reduced(OrderId id, Qty by, Qty rem) override { down_.on_reduced(id, by, rem); }
        void on_rejected(const OrderMsg& m, RejectReason r) override;
        void on_top_of_book(const TopOfBook& t) override { down_.on_top_of_book(t); }

        std::vector<Trade> captured; // trades since the last clear
        std::uint64_t rejects = 0;
        std::uint64_t trades = 0;
        Qty trade_shares = 0;

    private:
        EventSink& down_;
    };

    void send(const OrderMsg& m);
    void match_execution(const itch::Event& e);
    void issue(const itch::Event& e, std::string what);

    ReplayMode mode_;
    std::string symbol_;
    std::optional<std::uint16_t> locate_;
    Tap tap_;
    MatchingEngine engine_; // declared after tap_: it holds a reference to it
    ReplayStats stats_;
};

} // namespace lob
