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
// Safety rules (the C++ engine is neither exception-safe against its sink nor
// re-entrant):
//  * An exception raised by a callback is held until the engine has finished the
//    current message, then raised from the call that sent it. The book is never
//    left half-updated; later callbacks for that message are skipped.
//  * Calling the engine from inside a callback raises RuntimeError.

#include "lob/matching_engine.hpp"
#include "lob/types.hpp"

#include <pybind11/operators.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <exception>
#include <initializer_list>
#include <optional>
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
    void on_cancelled(OrderId id, Qty remaining, CancelReason why) override { call(cancelled_, id, remaining, why); }
    void on_reduced(OrderId id, Qty by, Qty remaining) override { call(reduced_, id, by, remaining); }
    void on_rejected(const OrderMsg& m, RejectReason why) override { call(rejected_, m, why); }
    void on_top_of_book(const TopOfBook& top) override { call(top_, top); }

    // Raise the first exception a callback threw during the last message.
    void rethrow_pending() {
        if (pending_) {
            std::exception_ptr e = std::exchange(pending_, nullptr);
            std::rethrow_exception(e);
        }
    }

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

// What `Engine.order(id)` returns for a resting order.
struct RestingInfo {
    OrderId id;
    Side side;
    Price price;
    Qty qty;
    Timestamp ts;
};

class Engine {
public:
    explicit Engine(const py::object& sink) : sink_(sink), engine_(sink_) {}

    void process(const OrderMsg& m) {
        if (busy_) {
            throw std::runtime_error(
                "the engine was called from inside one of its own event callbacks; the engine is not "
                "re-entrant (queue the order and send it after the current call returns)");
        }
        busy_ = true;
        engine_.process(m); // callbacks cannot throw through here: PySink holds their exceptions
        busy_ = false;
        sink_.rethrow_pending();
    }

    [[nodiscard]] const OrderBook& book() const noexcept { return engine_.book(); }
    [[nodiscard]] py::object sink() const { return sink_.target(); }

    [[nodiscard]] std::optional<BookLevel> best(Side side) const {
        const BookLevel l = side == Side::Buy ? book().best_bid() : book().best_ask();
        return l.empty() ? std::nullopt : std::optional<BookLevel>(l);
    }

    [[nodiscard]] std::optional<RestingInfo> order(OrderId id) const {
        const OrderBook::Location* loc = book().find(id);
        if (loc == nullptr) {
            return std::nullopt;
        }
        return RestingInfo{id, loc->side, loc->level->first, loc->handle->qty, loc->handle->ts};
    }

private:
    PySink sink_;
    MatchingEngine engine_; // after sink_: it holds a reference to it
    bool busy_ = false;
};

std::string repr_of(const char* type_name, std::initializer_list<std::pair<const char*, std::string>> fields) {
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

std::string side_str(Side s) { return s == Side::Buy ? "BUY" : "SELL"; }
std::string level_str(const BookLevel& l) {
    return l.empty() ? std::string("None") : "BookLevel(price=" + std::to_string(l.price) + ", qty=" + std::to_string(l.qty) + ")";
}

} // namespace

PYBIND11_MODULE(lob, m) {
    m.doc() = "Price-time priority limit order book and matching engine (C++20) with Python callbacks.";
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
        .def_static("limit", &OrderMsg::limit, py::arg("id"), py::arg("side"), py::arg("price"), py::arg("qty"),
                    py::arg("ts") = 0)
        .def_static("market", &OrderMsg::market, py::arg("id"), py::arg("side"), py::arg("qty"), py::arg("ts") = 0)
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
            return repr_of("OrderMsg",
                           {{"type", std::string(to_string(o.type))},
                            {"id", std::to_string(o.id)},
                            {"side", side_str(o.side)},
                            {"price", std::to_string(o.price)},
                            {"qty", std::to_string(o.qty)},
                            {"ts", std::to_string(o.ts)}});
        });

    py::class_<Trade>(m, "Trade", "One fill between an incoming (aggressor) order and a resting order.")
        .def_readonly("aggressor_id", &Trade::aggressor_id)
        .def_readonly("resting_id", &Trade::resting_id)
        .def_readonly("price", &Trade::price)
        .def_readonly("qty", &Trade::qty)
        .def_readonly("ts", &Trade::ts)
        .def_readonly("aggressor_side", &Trade::aggressor_side)
        .def(py::self == py::self)
        .def("__repr__", [](const Trade& t) {
            return repr_of("Trade",
                           {{"aggressor", std::to_string(t.aggressor_id)},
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
        .def_property_readonly("bid", [](const TopOfBook& t) { return t.bid.empty() ? std::nullopt : std::optional<BookLevel>(t.bid); })
        .def_property_readonly("ask", [](const TopOfBook& t) { return t.ask.empty() ? std::nullopt : std::optional<BookLevel>(t.ask); })
        .def("__repr__", [](const TopOfBook& t) { return "TopOfBook(bid=" + level_str(t.bid) + ", ask=" + level_str(t.ask) + ")"; });

    py::class_<RestingInfo>(m, "RestingOrder", "A resting order as seen in the book.")
        .def_readonly("id", &RestingInfo::id)
        .def_readonly("side", &RestingInfo::side)
        .def_readonly("price", &RestingInfo::price)
        .def_readonly("qty", &RestingInfo::qty)
        .def_readonly("ts", &RestingInfo::ts)
        .def("__repr__", [](const RestingInfo& r) {
            return repr_of("RestingOrder",
                           {{"id", std::to_string(r.id)},
                            {"side", side_str(r.side)},
                            {"price", std::to_string(r.price)},
                            {"qty", std::to_string(r.qty)},
                            {"ts", std::to_string(r.ts)}});
        });

    py::class_<Engine>(m, "Engine",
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
            [](Engine& e, OrderId id, Side side, Qty qty, Timestamp ts) { e.process(OrderMsg::market(id, side, qty, ts)); },
            py::arg("id"), py::arg("side"), py::arg("qty"), py::arg("ts") = 0,
            "Market order: sweep the opposite side; any remainder is cancelled.")
        .def(
            "cancel", [](Engine& e, OrderId id, Timestamp ts) { e.process(OrderMsg::cancel(id, ts)); }, py::arg("id"),
            py::arg("ts") = 0, "Cancel a resting order.")
        .def(
            "reduce",
            [](Engine& e, OrderId id, Qty by, Timestamp ts) { e.process(OrderMsg::reduce(id, by, ts)); },
            py::arg("id"), py::arg("by"), py::arg("ts") = 0,
            "Shrink a resting order by `by`, keeping its queue position.")
        .def("best_bid", [](const Engine& e) { return e.best(Side::Buy); }, "Best bid level, or None.")
        .def("best_ask", [](const Engine& e) { return e.best(Side::Sell); }, "Best ask level, or None.")
        .def("top", [](const Engine& e) { return e.book().top(); })
        .def(
            "depth", [](const Engine& e, Side side, std::size_t n) { return e.book().depth(side, n); },
            py::arg("side"), py::arg("n") = 5, "Up to n best levels on one side, best first.")
        .def("order", &Engine::order, py::arg("id"), "The resting order with this ID, or None.")
        .def("level_count", [](const Engine& e, Side side) { return e.book().level_count(side); }, py::arg("side"))
        .def("__len__", [](const Engine& e) { return e.book().order_count(); }, "Number of resting orders.")
        .def("__contains__", [](const Engine& e, OrderId id) { return e.book().contains(id); });
}
