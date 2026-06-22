#pragma once

// Replays a Nasdaq ITCH 5.0 stream for one symbol through the matching engine,
// in one of two modes, and validates it.
//
//   Reconstruction  Apply the feed's own book changes (reconstruction_ops). The
//                   engine is a bookkeeper; it never decides who trades, so any
//                   engine trade means the feed's book crossed or we decoded a
//                   price/side wrongly. This is the validation baseline.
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
//
// Validation (see ValidationOptions): best bid < best ask after every message;
// every engine reject is an issue ("reference does not resolve"); full
// check_book every N messages and in finish(); optionally the
// ConservationChecker around every engine message.

#include "lob/event_sink.hpp"
#include "lob/invariants.hpp"
#include "lob/itch_decoder.hpp"
#include "lob/matching_engine.hpp"
#include "lob/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lob {

enum class ReplayMode : std::uint8_t { Reconstruction, Matching };

[[nodiscard]] std::string_view to_string(ReplayMode m) noexcept;

// Matching-mode aggressor IDs: the feed's day-unique match number with the top
// bit set, so they can never collide with a feed order reference.
inline constexpr OrderId kAggressorIdBit = OrderId{1} << 63;

// Strategy order IDs (M5.4): [2^62, 2^63). Disjoint from feed order references
// (far smaller on any real day) and from matching-mode aggressor IDs.
inline constexpr OrderId kStrategyIdBase = OrderId{1} << 62;
[[nodiscard]] constexpr bool is_strategy_id(OrderId id) noexcept {
    return id >= kStrategyIdBase && id < kAggressorIdBit;
}

enum class IssueKind : std::uint8_t {
    Reject,              // engine rejected a feed operation: the reference does not resolve
    Unresolved,          // replace of an order the book does not know
    ReconstructionTrade, // engine traded in reconstruction mode: the feed's book crossed
    NotResting,          // matching: executed order unknown to the book
    NotBestPrice,        // matching: executed order not at the best price
    NotFirstInQueue,     // matching: at the best price but not first in its queue
    TradeMismatch,       // matching: engine traded something other than the executed order
    Crossed,             // best bid >= best ask after a message
    BookInvariant,       // check_book failed
    Conservation,        // ConservationChecker failed
};
inline constexpr std::size_t kIssueKinds = 10;

[[nodiscard]] std::string_view to_string(IssueKind k) noexcept;
// True for issue kinds that mean something is wrong in our code or the data
// (as opposed to matching-mode priority exceptions, which describe the exchange).
[[nodiscard]] bool is_violation(IssueKind k) noexcept;

struct ReplayIssue {
    IssueKind kind;
    Timestamp ts;
    char type;   // ITCH message type
    OrderId ref; // order reference involved
    std::string what;
};

struct ValidationOptions {
    // Run the ConservationChecker around every engine message. Exact but O(price
    // levels) per message: about 2 minutes for a busy symbol's day.
    bool conservation = false;
    // Run the full check_book every N messages of the symbol (0 = only in finish()).
    std::uint64_t book_check_every = 10'000;
};

struct ReplayStats {
    std::uint64_t messages = 0;              // every message seen (all symbols)
    std::uint64_t symbol_messages = 0;       // messages for the replayed symbol
    std::array<std::uint64_t, 14> by_kind{}; // indexed by itch::EventKind, symbol only
    std::uint64_t malformed = 0;             // all symbols
    std::uint64_t engine_messages = 0;
    std::uint64_t engine_rejects = 0;
    std::array<std::uint64_t, 4> rejects_by_reason{}; // indexed by RejectReason
    std::uint64_t unresolved = 0;                     // replace of an unknown order
    std::uint64_t engine_trades = 0;
    Qty engine_trade_shares = 0;

    // Matching mode: the feed's visible executions (E, C) and what the engine did.
    std::uint64_t feed_executions = 0;
    Qty feed_execution_shares = 0;
    std::uint64_t matched = 0;            // engine traded exactly the executed order
    std::uint64_t trade_mismatches = 0;   // engine traded something else: an engine bug
    std::uint64_t exec_price_differs = 0; // C executions: feed price != display price (expected)
    std::uint64_t exc_not_resting = 0;    // priority exceptions (see IssueKind)
    std::uint64_t exc_not_best = 0;
    std::uint64_t exc_not_front = 0;

    // Strategy orders resting alongside the feed (M5.4, matching mode only).
    std::uint64_t strategy_messages = 0; // submitted by the strategy
    std::uint64_t strategy_rejects = 0;  // engine rejects of strategy messages (not violations)
    std::uint64_t strategy_fills = 0;    // trades against a strategy order
    Qty strategy_fill_shares = 0;
    std::uint64_t strategy_fills_on_executions = 0; // filled ahead of an executed feed order
    std::uint64_t strategy_fills_on_crossing_adds =
        0; // filled by a feed order priced through the quote
    std::uint64_t strategy_orders_crossed_out = 0; // rest of a crossed quote, cancelled

    // Validation.
    std::uint64_t cross_checks = 0;        // best bid < best ask checks (one per symbol message)
    std::uint64_t book_checks = 0;         // full check_book runs
    std::uint64_t conservation_checks = 0; // ConservationChecker runs
    std::array<std::uint64_t, kIssueKinds> issue_counts{};

    std::vector<ReplayIssue> issues; // first kMaxIssues issues, in order
    static constexpr std::size_t kMaxIssues = 20;

    [[nodiscard]] std::uint64_t violations() const noexcept;
};

class Replayer {
public:
    // `symbol`: the symbol to replay. Empty: the first symbol in the stock
    // directory (convenient for files made by itch_extract).
    Replayer(ReplayMode mode, EventSink& downstream, std::string symbol = {},
             ValidationOptions validation = {});

    Replayer(const Replayer&) = delete;
    Replayer& operator=(const Replayer&) = delete;

    // Decode one framed ITCH message (without its length prefix) and apply it.
    void on_message(std::span<const std::uint8_t> msg);
    // Apply an already decoded event.
    void apply(const itch::Event& e);

    // Strategy order (M5.4): rests in the engine alongside the replayed feed and
    // is filled by the feed's flow under price-time priority, assuming the extra
    // fills have no impact on later historical flow:
    //  * A feed execution becomes a market order; strategy orders at a better
    //    price, or ahead in the queue at the same price, fill first. The executed
    //    feed order is then reduced by the rest, so it executes exactly what the
    //    feed says and the feed's book is unchanged.
    //  * A feed order priced through a strategy quote fills it (up to the feed
    //    order's size); any rest of that quote is cancelled; the feed order then
    //    rests with its full size.
    // Requires matching mode and an ID in [kStrategyIdBase, kAggressorIdBit).
    // Limit orders must not cross the book (post-only); market orders are not
    // accepted (a strategy order may never take the feed's liquidity). Throws
    // std::invalid_argument / std::logic_error otherwise. Events go to the
    // downstream sink like any other.
    void submit(const OrderMsg& m);
    // End-of-stream checks (a final full check_book). Call once after the last message.
    void finish();

    // Also append every OrderMsg sent to the engine to `*out` (nullptr: stop).
    // Captures the exact engine input of a replay, e.g. for benchmarks.
    void record_to(std::vector<OrderMsg>* out) noexcept { record_ = out; }

    [[nodiscard]] ReplayMode mode() const noexcept { return mode_; }
    [[nodiscard]] const ReplayStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const OrderBook& book() const noexcept { return engine_.book(); }
    [[nodiscard]] std::optional<std::uint16_t> locate() const noexcept { return locate_; }
    [[nodiscard]] const std::string& symbol() const noexcept { return symbol_; }

private:
    // Sits between the engine and the downstream sink: counts and captures
    // trades and rejects of the message being sent, then forwards everything.
    class Tap final : public EventSink {
    public:
        explicit Tap(EventSink& down) noexcept : down_(down) {}
        void on_accepted(const OrderMsg& m) override { down_.on_accepted(m); }
        void on_trade(const Trade& t) override;
        void on_cancelled(OrderId id, Qty rem, CancelReason r) override {
            down_.on_cancelled(id, rem, r);
        }
        void on_reduced(OrderId id, Qty by, Qty rem) override { down_.on_reduced(id, by, rem); }
        void on_rejected(const OrderMsg& m, RejectReason r) override;
        void on_top_of_book(const TopOfBook& t) override { down_.on_top_of_book(t); }

        std::vector<Trade> captured;                             // since last clear
        std::vector<std::pair<OrderMsg, RejectReason>> rejected; // since last clear
        std::uint64_t trades = 0;
        Qty trade_shares = 0;

    private:
        EventSink& down_;
    };

    void send(const itch::Event& e, const OrderMsg& m);
    void send_feed_limit(const itch::Event& e,
                         const OrderMsg& m); // fills crossed strategy quotes first
    void match_execution(const itch::Event& e);
    void issue(IssueKind kind, const itch::Event& e, OrderId ref, std::string what);
    void check_after(const itch::Event& e);

    ReplayMode mode_;
    std::string symbol_;
    ValidationOptions validation_;
    std::optional<std::uint16_t> locate_;
    Tap tap_;
    ConservationChecker checker_; // engine -> checker -> tap when validation_.conservation
    MatchingEngine engine_;       // declared last: it holds a reference to tap_ or checker_
    ReplayStats stats_;
    Timestamp last_ts_ = 0;
    std::vector<OrderMsg>* record_ = nullptr;
    bool strategy_active_ = false; // a strategy order was ever submitted
};

// Human-readable summary and mismatch report.
void print_report(std::FILE* out, const Replayer& replayer);

} // namespace lob
