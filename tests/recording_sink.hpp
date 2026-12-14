#pragma once

// Test-only EventSink that records every event, plus gtest printers so failed
// expectations show readable values.

#include "lob/event_sink.hpp"
#include "lob/matching_engine.hpp"
#include "lob/types.hpp"

#include <ostream>
#include <string>
#include <vector>

namespace lob {

struct CancelEvent {
    OrderId id;
    Qty remaining;
    CancelReason reason;
    friend bool operator==(const CancelEvent&, const CancelEvent&) = default;
};

struct ReduceEvent {
    OrderId id;
    Qty reduced_by;
    Qty remaining;
    friend bool operator==(const ReduceEvent&, const ReduceEvent&) = default;
};

struct RejectEvent {
    OrderId id;
    RejectReason reason;
    friend bool operator==(const RejectEvent&, const RejectEvent&) = default;
};

// Records events in order. `seq` has one letter per event so tests can assert
// event ordering compactly: A=accepted T=trade C=cancelled X=reduced R=rejected
// B=top-of-book.
class RecordingSink final : public EventSink {
public:
    std::string seq;
    std::vector<OrderId> accepted;
    std::vector<Trade> trades;
    std::vector<CancelEvent> cancels;
    std::vector<ReduceEvent> reduces;
    std::vector<RejectEvent> rejects;
    std::vector<TopOfBook> tops;

    void on_accepted(const OrderMsg& m) override {
        seq += 'A';
        accepted.push_back(m.id);
    }
    void on_trade(const Trade& t) override {
        seq += 'T';
        trades.push_back(t);
    }
    void on_cancelled(OrderId id, Qty remaining, CancelReason why) override {
        seq += 'C';
        cancels.push_back({id, remaining, why});
    }
    void on_reduced(OrderId id, Qty by, Qty remaining) override {
        seq += 'X';
        reduces.push_back({id, by, remaining});
    }
    void on_rejected(const OrderMsg& m, RejectReason why) override {
        seq += 'R';
        rejects.push_back({m.id, why});
    }
    void on_top_of_book(const TopOfBook& top) override {
        seq += 'B';
        tops.push_back(top);
    }

    void clear() { *this = RecordingSink{}; }
};

// Engine + recorder bundle. `setup()` feeds messages then clears the recorder,
// so a test asserts only on the events of the message under test.
struct EngineFixture {
    RecordingSink rec;
    MatchingEngine engine{rec};

    void setup(std::initializer_list<OrderMsg> msgs) {
        for (const auto& m : msgs) {
            engine.process(m);
        }
        rec.clear();
    }
    void send(const OrderMsg& m) { engine.process(m); }
    [[nodiscard]] const OrderBook& book() const { return engine.book(); }
};

// --- gtest printers (found by ADL) ---
inline void PrintTo(Side s, std::ostream* os) {
    *os << to_string(s);
}
inline void PrintTo(RejectReason r, std::ostream* os) {
    *os << to_string(r);
}
inline void PrintTo(CancelReason r, std::ostream* os) {
    *os << to_string(r);
}
inline void PrintTo(const BookLevel& l, std::ostream* os) {
    if (l.empty()) {
        *os << "{empty}";
    } else {
        *os << "{" << l.price << " x " << l.qty << "}";
    }
}
inline void PrintTo(const TopOfBook& t, std::ostream* os) {
    *os << "{bid ";
    PrintTo(t.bid, os);
    *os << ", ask ";
    PrintTo(t.ask, os);
    *os << "}";
}
inline void PrintTo(const Trade& t, std::ostream* os) {
    *os << "Trade{aggr=" << t.aggressor_id << " " << to_string(t.aggressor_side)
        << ", rest=" << t.resting_id << ", " << t.price << " x " << t.qty << ", ts=" << t.ts << "}";
}
inline void PrintTo(const CancelEvent& c, std::ostream* os) {
    *os << "Cancel{" << c.id << ", rem=" << c.remaining << ", " << to_string(c.reason) << "}";
}
inline void PrintTo(const ReduceEvent& r, std::ostream* os) {
    *os << "Reduce{" << r.id << ", by=" << r.reduced_by << ", rem=" << r.remaining << "}";
}
inline void PrintTo(const RejectEvent& r, std::ostream* os) {
    *os << "Reject{" << r.id << ", " << to_string(r.reason) << "}";
}

} // namespace lob
