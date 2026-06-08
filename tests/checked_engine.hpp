#pragma once

// Test fixture that runs every message through the engine *and* the reference
// engine, and after each one checks the engine's invariants (ConservationChecker
// + check_book) and that both produced exactly the same events and book.
// Tests derive from it, call send()/setup(), then assert on `rec`.

#include "book_snapshot.hpp"
#include "lob/invariants.hpp"
#include "lob/matching_engine.hpp"
#include "recording_sink.hpp"
#include "reference_engine.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <initializer_list>
#include <string>

namespace lob {

class CheckedEngine : public ::testing::Test {
protected:
    RecordingSink rec;     // engine events (what tests assert on)
    RecordingSink ref_rec; // reference events
    ConservationChecker checker{&rec};
    MatchingEngine engine{checker};
    ReferenceEngine ref{ref_rec};
    std::size_t sent = 0;

    // Process one message on both engines and verify everything.
    void send(const OrderMsg& m) {
        ++sent;
        SCOPED_TRACE("message #" + std::to_string(sent));
        checker.begin(m, engine.book());
        engine.process(m);
        ref.process(m);
        if (const auto err = checker.end(engine.book())) {
            ADD_FAILURE() << "conservation: " << *err;
        }
        if (const auto err = check_book(engine.book())) {
            ADD_FAILURE() << "book invariant: " << *err;
        }
        EXPECT_EQ(rec.seq, ref_rec.seq);
        EXPECT_EQ(rec.trades, ref_rec.trades);
        EXPECT_EQ(rec.cancels, ref_rec.cancels);
        EXPECT_EQ(rec.reduces, ref_rec.reduces);
        EXPECT_EQ(rec.rejects, ref_rec.rejects);
        EXPECT_EQ(rec.tops, ref_rec.tops);
        EXPECT_EQ(snapshot(engine.book()), ref.snapshot());
    }

    // Send set-up messages, then clear the recorders so tests see only what follows.
    void setup(std::initializer_list<OrderMsg> msgs) {
        for (const auto& m : msgs) {
            send(m);
        }
        rec.clear();
        ref_rec.clear();
    }

    [[nodiscard]] const OrderBook& book() const { return engine.book(); }
};

} // namespace lob
