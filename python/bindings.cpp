// pybind11 module `lob`: the matching engine, its message and event types, and
// book queries, with engine events delivered to Python callbacks.
//
//   import lob
//   class Printer:
//       def on_trade(self, t): print(t)
//   eng = lob.Engine(Printer())
//   eng.limit(1, lob.Side.SELL, 10100, 50)
//   eng.limit(2, lob.Side.BUY, 10100, 20)   # prints Trade(aggressor=2, resting=1, ...)
//   eng.best_ask()                          # BookLevel(price=10100, qty=30)
//
// The sink is any Python object; the engine calls whichever of these methods it
// defines: on_accepted(msg), on_trade(trade), on_cancelled(id, remaining, reason),
// on_reduced(id, reduced_by, remaining), on_rejected(msg, reason),
// on_top_of_book(top). Methods are looked up once, when the Engine is created,
// so an event without a handler costs nothing.
//
// ItchReplay drives a historical replay (lob::Replayer) of one symbol of a
// Nasdaq ITCH 5.0 file. The message loop runs in C++; Python steers it with
// run_until(ts), inspecting the book between calls, and receives engine events
// through the same kind of sink.
//
// Safety rules (the C++ engine is neither exception-safe against its sink nor
// re-entrant):
//  * An exception raised by a callback is held until the engine has finished the
//    current message, then raised from the call that sent it. The book is never
//    left half-updated; later callbacks for that message are skipped.
//  * Calling the engine from inside a callback raises RuntimeError.

#include "lob/itch_framing.hpp"
#include "lob/matching_engine.hpp"
#include "lob/replay.hpp"
#include "lob/types.hpp"

#include <cerrno>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <memory>
#include <optional>
#include <pybind11/operators.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace py = pybind11;
using namespace lob;

namespace {

// EventSink that forwards to a Python object's methods.
class PySink final : public EventSink {
public:
    explicit PySink(const py::object& target) {
        if (target.is_none()) {
            return;
        }
        const auto method = [&](const char* name) -> py::object {
            if (!py::hasattr(target, name)) {
                return {};
            }
            py::object m = target.attr(name);
            if (!PyCallable_Check(m.ptr())) {
                throw py::type_error(std::string("sink.") + name + " is not callable");
            }
            return m;
        };
        target_ = target;
        accepted_ = method("on_accepted");
        trade_ = method("on_trade");
        cancelled_ = method("on_cancelled");
        reduced_ = method("on_reduced");
        rejected_ = method("on_rejected");
        top_ = method("on_top_of_book");
    }

    void on_accepted(const OrderMsg& m) override { call(accepted_, m); }
    void on_trade(const Trade& t) override { call(trade_, t); }
    void on_cancelled(OrderId id, Qty remaining, CancelReason why) override {
        call(cancelled_, id, remaining, why);
    }
    void on_reduced(OrderId id, Qty by, Qty remaining) override {
        call(reduced_, id, by, remaining);
    }
    void on_rejected(const OrderMsg& m, RejectReason why) override { call(rejected_, m, why); }
    void on_top_of_book(const TopOfBook& top) override { call(top_, top); }

    // Raise the first exception a callback threw during the last message.
    void rethrow_pending() {
        if (pending_) {
            std::exception_ptr e = std::exchange(pending_, nullptr);
            std::rethrow_exception(e);
        }
    }

    [[nodiscard]] bool has_pending() const noexcept { return pending_ != nullptr; }
    [[nodiscard]] py::object target() const { return target_ ? target_ : py::none(); }

private:
    template <class... Args>
    void call(const py::object& fn, const Args&... args) {
        if (!fn || pending_) {
            return; // no handler, or an earlier callback for this message failed
        }
        try {
            fn(args...);
        } catch (...) {
            pending_ = std::current_exception();
        }
    }

    py::object target_, accepted_, trade_, cancelled_, reduced_, rejected_, top_;
    std::exception_ptr pending_;
};

// What `order(id)` returns for a resting order.
struct RestingInfo {
    OrderId id;
    Side side;
    Price price;
    Qty qty;
    Timestamp ts;
};

// Book queries shared by Engine and ItchReplay.
std::optional<BookLevel> best_of(const OrderBook& book, Side side) {
    const BookLevel l = side == Side::Buy ? book.best_bid() : book.best_ask();
    return l.empty() ? std::nullopt : std::optional<BookLevel>(l);
}

std::optional<RestingInfo> order_of(const OrderBook& book, OrderId id) {
    const OrderBook::Location* loc = book.find(id);
    if (loc == nullptr) {
        return std::nullopt;
    }
    return RestingInfo{id, loc->side, loc->level->first, loc->handle->qty, loc->handle->ts};
}

// Sets a flag for the duration of a call; a nested call (from a sink callback)
// is refused, because neither the engine nor the replay is re-entrant.
class BusyGuard {
public:
    explicit BusyGuard(bool& busy) : busy_(busy) {
        if (busy_) {
            throw std::runtime_error("called from inside one of its own event callbacks; the "
                                     "engine is not re-entrant (queue the "
                                     "action and perform it after the current call returns)");
        }
        busy_ = true;
    }
    ~BusyGuard() { busy_ = false; }
    BusyGuard(const BusyGuard&) = delete;
    BusyGuard& operator=(const BusyGuard&) = delete;

private:
    bool& busy_;
};

class Engine {
public:
    explicit Engine(const py::object& sink) : sink_(sink), engine_(sink_) {}

    void process(const OrderMsg& m) {
        {
            const BusyGuard guard(busy_);
            engine_.process(
                m); // callbacks cannot throw through here: PySink holds their exceptions
        }
        sink_.rethrow_pending();
    }

    [[nodiscard]] const OrderBook& book() const noexcept { return engine_.book(); }
    [[nodiscard]] py::object sink() const { return sink_.target(); }

private:
    PySink sink_;
    MatchingEngine engine_; // after sink_: it holds a reference to it
    bool busy_ = false;
};

ValidationOptions validation_from(const std::string& check) {
    if (check == "none") {
        return {.conservation = false,
                .book_check_every = 0}; // O(1) cross check per message, full check at the end
    }
    if (check == "fast") {
        return {.conservation = false, .book_check_every = 10'000};
    }
    if (check == "full") {
        return {.conservation = true, .book_check_every = 10'000};
    }
    if (check == "strict") {
        return {.conservation = true, .book_check_every = 1};
    }
    throw py::value_error("check must be 'none', 'fast', 'full' or 'strict'");
}

// Historical replay of one symbol of an ITCH file, steered from Python.
class ItchReplay {
public:
    ItchReplay(const std::string& path, const std::string& symbol, ReplayMode mode,
               const std::string& check, const py::object& sink)
        : sink_(sink), file_(std::fopen(path.c_str(), "rb"), &std::fclose),
          replayer_(mode, sink_, symbol, validation_from(check)) {
        if (!file_) {
            PyErr_SetFromErrnoWithFilename(PyExc_OSError, path.c_str()); // FileNotFoundError etc.
            throw py::error_already_set();
        }
        reader_ = std::make_unique<itch::FrameReader>(file_.get(), std::size_t{4} << 20);
    }

    // Apply every message with timestamp <= `until` (all remaining if nullopt),
    // in C++. Returns the number of messages applied. At the end of the file,
    // runs the end-of-stream checks and sets done.
    std::uint64_t run_until(std::optional<Timestamp> until) {
        std::uint64_t applied = 0;
        {
            const BusyGuard guard(busy_);
            while (!done_) {
                if (!held_) {
                    std::span<const std::uint8_t> msg;
                    const auto st = reader_->next(msg);
                    if (st != itch::FrameReader::Status::Ok) {
                        truncated_ = st == itch::FrameReader::Status::Truncated;
                        replayer_.finish();
                        done_ = true;
                        break;
                    }
                    next_ = itch::decode(msg);
                    held_ = true;
                }
                // Malformed messages carry no usable time; apply them where they are.
                if (until && next_.kind != itch::EventKind::Malformed && next_.ts > *until) {
                    break; // keep it for the next call
                }
                replayer_.apply(next_);
                held_ = false;
                ++applied;
                if (next_.kind != itch::EventKind::Malformed) {
                    now_ = next_.ts;
                }
                if (sink_.has_pending()) {
                    break; // a callback raised: stop after this message
                }
            }
        }
        sink_.rethrow_pending();
        return applied;
    }

    // A strategy order (M5.4): rests in the replay's engine and is filled by the
    // replayed flow under price-time priority. See Replayer::submit.
    void submit(const OrderMsg& m) {
        {
            const BusyGuard guard(busy_);
            replayer_.submit(
                m); // std::invalid_argument -> ValueError, std::logic_error -> RuntimeError
        }
        sink_.rethrow_pending();
    }

    [[nodiscard]] const Replayer& replayer() const noexcept { return replayer_; }
    [[nodiscard]] const OrderBook& book() const noexcept { return replayer_.book(); }
    [[nodiscard]] bool done() const noexcept { return done_; }
    [[nodiscard]] bool truncated() const noexcept { return truncated_; }
    [[nodiscard]] Timestamp now() const noexcept { return now_; }
    [[nodiscard]] std::optional<Timestamp> next_time() const noexcept {
        return held_ && next_.kind != itch::EventKind::Malformed
                   ? std::optional<Timestamp>(next_.ts)
                   : std::nullopt;
    }
    [[nodiscard]] py::object sink() const { return sink_.target(); }

private:
    PySink sink_;
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> file_;
    std::unique_ptr<itch::FrameReader> reader_;
    Replayer replayer_; // holds a reference to sink_
    itch::Event next_{};
    bool held_ = false; // next_ was read but not applied (beyond the last `until`)
    bool done_ = false;
    bool truncated_ = false;
    Timestamp now_ = 0;
    bool busy_ = false;
};

py::dict stats_dict(const ReplayStats& s) {
    py::dict d;
    d["messages"] = s.messages;
    d["symbol_messages"] = s.symbol_messages;
    d["malformed"] = s.malformed;
    d["engine_messages"] = s.engine_messages;
    d["engine_rejects"] = s.engine_rejects;
    d["unresolved"] = s.unresolved;
    d["engine_trades"] = s.engine_trades;
    d["engine_trade_shares"] = s.engine_trade_shares;
    d["feed_executions"] = s.feed_executions;
    d["feed_execution_shares"] = s.feed_execution_shares;
    d["matched"] = s.matched;
    d["trade_mismatches"] = s.trade_mismatches;
    d["exec_price_differs"] = s.exec_price_differs;
    d["not_resting"] = s.exc_not_resting;
    d["not_best_price"] = s.exc_not_best;
    d["not_first_in_queue"] = s.exc_not_front;
    d["strategy_messages"] = s.strategy_messages;
    d["strategy_rejects"] = s.strategy_rejects;
    d["strategy_fills"] = s.strategy_fills;
    d["strategy_fill_shares"] = s.strategy_fill_shares;
    d["strategy_fills_on_executions"] = s.strategy_fills_on_executions;
    d["strategy_fills_on_crossing_adds"] = s.strategy_fills_on_crossing_adds;
    d["strategy_orders_crossed_out"] = s.strategy_orders_crossed_out;
    d["cross_checks"] = s.cross_checks;
    d["book_checks"] = s.book_checks;
    d["conservation_checks"] = s.conservation_checks;
    d["violations"] = s.violations();
    py::dict by_kind;
    for (std::size_t k = 0; k < s.by_kind.size(); ++k) {
        if (s.by_kind[k] != 0) {
            by_kind[py::str(std::string(itch::to_string(static_cast<itch::EventKind>(k))))] =
                s.by_kind[k];
        }
    }
    d["by_type"] = by_kind;
    py::dict issues;
    for (std::size_t k = 0; k < kIssueKinds; ++k) {
        if (s.issue_counts[k] != 0) {
            issues[py::str(std::string(to_string(static_cast<IssueKind>(k))))] = s.issue_counts[k];
        }
    }
    d["issues"] = issues;
    return d;
}

std::string report_string(const Replayer& r) {
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::tmpfile(), &std::fclose);
    if (!f) {
        throw std::runtime_error("cannot create a temporary file for the report");
    }
    print_report(f.get(), r);
    std::rewind(f.get());
    std::string out;
    char buf[4096];
    while (const std::size_t n = std::fread(buf, 1, sizeof buf, f.get())) {
        out.append(buf, n);
    }
    return out;
}

std::string repr_of(const char* type_name,
                    std::initializer_list<std::pair<const char*, std::string>> fields) {
    std::ostringstream os;
    os << type_name << '(';
    bool first = true;
    for (const auto& [k, v] : fields) {
        os << (first ? "" : ", ") << k << '=' << v;
        first = false;
    }
    os << ')';
    return os.str();
}

std::string side_str(Side s) {
    return s == Side::Buy ? "BUY" : "SELL";
}
std::string level_str(const BookLevel& l) {
    return l.empty() ? std::string("None")
                     : "BookLevel(price=" + std::to_string(l.price) +
                           ", qty=" + std::to_string(l.qty) + ")";
}

} // namespace

PYBIND11_MODULE(lob, m) {
    m.doc() =
        "Price-time priority limit order book and matching engine (C++20) with Python callbacks.";
    m.attr("__version__") = LOB_VERSION;
    m.attr("MAX_ORDER_QTY") = kMaxOrderQty;

    py::enum_<Side>(m, "Side").value("BUY", Side::Buy).value("SELL", Side::Sell);
    py::enum_<MsgType>(m, "MsgType")
        .value("LIMIT", MsgType::Limit)
        .value("MARKET", MsgType::Market)
        .value("CANCEL", MsgType::Cancel)
        .value("REDUCE", MsgType::Reduce);
    py::enum_<RejectReason>(m, "RejectReason")
        .value("DUPLICATE_ID", RejectReason::DuplicateId)
        .value("UNKNOWN_ID", RejectReason::UnknownId)
        .value("INVALID_QTY", RejectReason::InvalidQty)
        .value("INVALID_PRICE", RejectReason::InvalidPrice);
    py::enum_<CancelReason>(m, "CancelReason")
        .value("REQUESTED", CancelReason::Requested)
        .value("MARKET_UNFILLED", CancelReason::MarketUnfilled);

    py::class_<OrderMsg>(m, "OrderMsg", "One inbound instruction to the engine (immutable).")
        .def_static("limit", &OrderMsg::limit, py::arg("id"), py::arg("side"), py::arg("price"),
                    py::arg("qty"), py::arg("ts") = 0)
        .def_static("market", &OrderMsg::market, py::arg("id"), py::arg("side"), py::arg("qty"),
                    py::arg("ts") = 0)
        .def_static("cancel", &OrderMsg::cancel, py::arg("id"), py::arg("ts") = 0)
        .def_static("reduce", &OrderMsg::reduce, py::arg("id"), py::arg("by"), py::arg("ts") = 0)
        .def_readonly("id", &OrderMsg::id)
        .def_readonly("type", &OrderMsg::type)
        .def_readonly("side", &OrderMsg::side)
        .def_readonly("price", &OrderMsg::price)
        .def_readonly("qty", &OrderMsg::qty)
        .def_readonly("ts", &OrderMsg::ts)
        .def(py::self == py::self)
        .def("__repr__", [](const OrderMsg& o) {
            return repr_of("OrderMsg", {{"type", std::string(to_string(o.type))},
                                        {"id", std::to_string(o.id)},
                                        {"side", side_str(o.side)},
                                        {"price", std::to_string(o.price)},
                                        {"qty", std::to_string(o.qty)},
                                        {"ts", std::to_string(o.ts)}});
        });

    py::class_<Trade>(m, "Trade",
                      "One fill between an incoming (aggressor) order and a resting order.")
        .def_readonly("aggressor_id", &Trade::aggressor_id)
        .def_readonly("resting_id", &Trade::resting_id)
        .def_readonly("price", &Trade::price)
        .def_readonly("qty", &Trade::qty)
        .def_readonly("ts", &Trade::ts)
        .def_readonly("aggressor_side", &Trade::aggressor_side)
        .def(py::self == py::self)
        .def("__repr__", [](const Trade& t) {
            return repr_of("Trade", {{"aggressor", std::to_string(t.aggressor_id)},
                                     {"resting", std::to_string(t.resting_id)},
                                     {"price", std::to_string(t.price)},
                                     {"qty", std::to_string(t.qty)},
                                     {"aggressor_side", side_str(t.aggressor_side)},
                                     {"ts", std::to_string(t.ts)}});
        });

    py::class_<BookLevel>(m, "BookLevel", "Price and total resting quantity of one level.")
        .def_readonly("price", &BookLevel::price)
        .def_readonly("qty", &BookLevel::qty)
        .def(py::self == py::self)
        .def("__repr__", &level_str);

    py::class_<TopOfBook>(m, "TopOfBook", "Best bid and ask; a side is None when empty.")
        .def_property_readonly("bid",
                               [](const TopOfBook& t) {
                                   return t.bid.empty() ? std::nullopt
                                                        : std::optional<BookLevel>(t.bid);
                               })
        .def_property_readonly("ask",
                               [](const TopOfBook& t) {
                                   return t.ask.empty() ? std::nullopt
                                                        : std::optional<BookLevel>(t.ask);
                               })
        .def("__repr__", [](const TopOfBook& t) {
            return "TopOfBook(bid=" + level_str(t.bid) + ", ask=" + level_str(t.ask) + ")";
        });

    py::class_<RestingInfo>(m, "RestingOrder", "A resting order as seen in the book.")
        .def_readonly("id", &RestingInfo::id)
        .def_readonly("side", &RestingInfo::side)
        .def_readonly("price", &RestingInfo::price)
        .def_readonly("qty", &RestingInfo::qty)
        .def_readonly("ts", &RestingInfo::ts)
        .def("__repr__", [](const RestingInfo& r) {
            return repr_of("RestingOrder", {{"id", std::to_string(r.id)},
                                            {"side", side_str(r.side)},
                                            {"price", std::to_string(r.price)},
                                            {"qty", std::to_string(r.qty)},
                                            {"ts", std::to_string(r.ts)}});
        });

    py::class_<Engine>(
        m, "Engine",
        "Price-time priority matching engine. Events go to `sink` (any object with on_trade, "
        "on_accepted, on_cancelled, on_reduced, on_rejected and/or on_top_of_book methods).")
        .def(py::init<const py::object&>(), py::arg("sink") = py::none())
        .def_property_readonly("sink", &Engine::sink)
        .def("process", &Engine::process, py::arg("msg"), "Send one OrderMsg.")
        .def(
            "limit",
            [](Engine& e, OrderId id, Side side, Price price, Qty qty, Timestamp ts) {
                e.process(OrderMsg::limit(id, side, price, qty, ts));
            },
            py::arg("id"), py::arg("side"), py::arg("price"), py::arg("qty"), py::arg("ts") = 0,
            "Limit order: match while it crosses, rest any remainder.")
        .def(
            "market",
            [](Engine& e, OrderId id, Side side, Qty qty, Timestamp ts) {
                e.process(OrderMsg::market(id, side, qty, ts));
            },
            py::arg("id"), py::arg("side"), py::arg("qty"), py::arg("ts") = 0,
            "Market order: sweep the opposite side; any remainder is cancelled.")
        .def(
            "cancel",
            [](Engine& e, OrderId id, Timestamp ts) { e.process(OrderMsg::cancel(id, ts)); },
            py::arg("id"), py::arg("ts") = 0, "Cancel a resting order.")
        .def(
            "reduce",
            [](Engine& e, OrderId id, Qty by, Timestamp ts) {
                e.process(OrderMsg::reduce(id, by, ts));
            },
            py::arg("id"), py::arg("by"), py::arg("ts") = 0,
            "Shrink a resting order by `by`, keeping its queue position.")
        .def(
            "best_bid", [](const Engine& e) { return best_of(e.book(), Side::Buy); },
            "Best bid level, or None.")
        .def(
            "best_ask", [](const Engine& e) { return best_of(e.book(), Side::Sell); },
            "Best ask level, or None.")
        .def("top", [](const Engine& e) { return e.book().top(); })
        .def(
            "depth",
            [](const Engine& e, Side side, std::size_t n) { return e.book().depth(side, n); },
            py::arg("side"), py::arg("n") = 5, "Up to n best levels on one side, best first.")
        .def(
            "order", [](const Engine& e, OrderId id) { return order_of(e.book(), id); },
            py::arg("id"), "The resting order with this ID, or None.")
        .def(
            "level_count", [](const Engine& e, Side side) { return e.book().level_count(side); },
            py::arg("side"))
        .def(
            "__len__", [](const Engine& e) { return e.book().order_count(); },
            "Number of resting orders.")
        .def("__contains__", [](const Engine& e, OrderId id) { return e.book().contains(id); });

    // --- historical replay -------------------------------------------------
    m.attr("AGGRESSOR_ID_BIT") = kAggressorIdBit;
    m.attr("STRATEGY_ID_BASE") = kStrategyIdBase;
    py::enum_<ReplayMode>(m, "ReplayMode")
        .value("RECONSTRUCTION", ReplayMode::Reconstruction)
        .value("MATCHING", ReplayMode::Matching);

    py::class_<ItchReplay>(
        m, "ItchReplay",
        "Replay one symbol of a Nasdaq ITCH 5.0 file through the engine. The message loop runs in "
        "C++; run_until(ts) returns control to Python between messages. In MATCHING mode, feed "
        "executions become market orders (ids with AGGRESSOR_ID_BIT set) so the engine's "
        "price-time "
        "matching produces the trades.")
        .def(py::init<const std::string&, const std::string&, ReplayMode, const std::string&,
                      const py::object&>(),
             py::arg("path"), py::arg("symbol") = "", py::arg("mode") = ReplayMode::Matching,
             py::arg("check") = "fast", py::arg("sink") = py::none())
        .def("run_until", &ItchReplay::run_until, py::arg("ts"),
             "Apply every message with timestamp <= ts (nanoseconds since midnight). Returns the "
             "number applied.")
        .def(
            "run", [](ItchReplay& r) { return r.run_until(std::nullopt); },
            "Replay to the end of the file.")
        .def("submit", &ItchReplay::submit, py::arg("msg"),
             "Send a strategy order (MATCHING mode; id in [STRATEGY_ID_BASE, AGGRESSOR_ID_BIT); "
             "limit orders must "
             "not cross the book; no market orders). It rests alongside the feed and fills under "
             "price-time "
             "priority, assuming no impact on later historical flow.")
        .def_property_readonly("done", &ItchReplay::done)
        .def_property_readonly("truncated", &ItchReplay::truncated,
                               "The file ended in the middle of a message.")
        .def_property_readonly("now", &ItchReplay::now,
                               "Timestamp of the last applied message (ns since midnight).")
        .def_property_readonly("next_time", &ItchReplay::next_time,
                               "Timestamp of the next message, if already read.")
        .def_property_readonly("symbol", [](const ItchReplay& r) { return r.replayer().symbol(); })
        .def_property_readonly("mode", [](const ItchReplay& r) { return r.replayer().mode(); })
        .def_property_readonly("sink", &ItchReplay::sink)
        .def("stats", [](const ItchReplay& r) { return stats_dict(r.replayer().stats()); })
        .def(
            "report", [](const ItchReplay& r) { return report_string(r.replayer()); },
            "The validation report replay_cli prints.")
        .def("best_bid", [](const ItchReplay& r) { return best_of(r.book(), Side::Buy); })
        .def("best_ask", [](const ItchReplay& r) { return best_of(r.book(), Side::Sell); })
        .def("top", [](const ItchReplay& r) { return r.book().top(); })
        .def(
            "depth",
            [](const ItchReplay& r, Side side, std::size_t n) { return r.book().depth(side, n); },
            py::arg("side"), py::arg("n") = 5)
        .def(
            "order", [](const ItchReplay& r, OrderId id) { return order_of(r.book(), id); },
            py::arg("id"))
        .def("__len__", [](const ItchReplay& r) { return r.book().order_count(); });
}
