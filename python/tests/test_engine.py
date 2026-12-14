"""M5.1: the pybind11 module `lob`.

Run through ctest (python preset), or directly:
    PYTHONPATH=build/python/python .venv/bin/python -m unittest discover -s python/tests -v
"""

import os
import unittest

import lob

BUY, SELL = lob.Side.BUY, lob.Side.SELL


class Recorder:
    """Records every event as a tuple, in order."""

    def __init__(self):
        self.events = []

    def on_accepted(self, msg):
        self.events.append(("accepted", msg.id))

    def on_trade(self, t):
        self.events.append(("trade", t.aggressor_id, t.resting_id, t.price, t.qty, t.aggressor_side))

    def on_cancelled(self, oid, remaining, reason):
        self.events.append(("cancelled", oid, remaining, reason))

    def on_reduced(self, oid, by, remaining):
        self.events.append(("reduced", oid, by, remaining))

    def on_rejected(self, msg, reason):
        self.events.append(("rejected", msg.id, reason))

    def on_top_of_book(self, top):
        self.events.append(("top", top.bid and (top.bid.price, top.bid.qty), top.ask and (top.ask.price, top.ask.qty)))

    def of(self, kind):
        return [e for e in self.events if e[0] == kind]


def book_with_asks():
    """asks 10100: [1 x 50, 2 x 30], 10200: [3 x 40]; bids 9900: [4 x 25]."""
    rec = Recorder()
    eng = lob.Engine(rec)
    eng.limit(1, SELL, 10100, 50)
    eng.limit(2, SELL, 10100, 30)
    eng.limit(3, SELL, 10200, 40)
    eng.limit(4, BUY, 9900, 25)
    rec.events.clear()
    return eng, rec


class EngineEvents(unittest.TestCase):
    def test_limit_rests_and_reports_top_of_book(self):
        rec = Recorder()
        eng = lob.Engine(rec)
        eng.limit(1, BUY, 10000, 10, ts=5)
        self.assertEqual(rec.events, [("accepted", 1), ("top", (10000, 10), None)])
        self.assertEqual((eng.best_bid().price, eng.best_bid().qty), (10000, 10))
        self.assertIsNone(eng.best_ask())
        o = eng.order(1)
        self.assertEqual((o.id, o.side, o.price, o.qty, o.ts), (1, BUY, 10000, 10, 5))

    def test_crossing_limit_sweeps_in_price_time_order_and_rests_remainder(self):
        eng, rec = book_with_asks()
        eng.limit(10, BUY, 10200, 100)
        self.assertEqual(
            rec.of("trade"),
            [
                ("trade", 10, 1, 10100, 50, BUY),  # oldest at the best price first
                ("trade", 10, 2, 10100, 30, BUY),
                ("trade", 10, 3, 10200, 20, BUY),  # remainder of 3 stays: 20 left
            ],
        )
        self.assertNotIn(1, eng)
        self.assertEqual(eng.order(3).qty, 20)
        self.assertNotIn(10, eng)  # fully filled, never rested

    def test_market_remainder_is_cancelled_not_rested(self):
        eng, rec = book_with_asks()
        eng.market(11, BUY, 200)
        self.assertEqual(sum(t[4] for t in rec.of("trade")), 120)
        self.assertEqual(rec.of("cancelled"), [("cancelled", 11, 80, lob.CancelReason.MARKET_UNFILLED)])
        self.assertIsNone(eng.best_ask())
        self.assertNotIn(11, eng)

    def test_cancel_and_reduce(self):
        eng, rec = book_with_asks()
        eng.reduce(2, 10)
        eng.cancel(1)
        self.assertEqual(rec.of("reduced"), [("reduced", 2, 10, 20)])
        self.assertEqual(rec.of("cancelled"), [("cancelled", 1, 50, lob.CancelReason.REQUESTED)])
        self.assertEqual([(l.price, l.qty) for l in eng.depth(SELL)], [(10100, 20), (10200, 40)])
        self.assertEqual(len(eng), 3)

    def test_rejects(self):
        eng, rec = book_with_asks()
        eng.cancel(99)                       # unknown
        eng.limit(1, BUY, 9000, 5)           # duplicate resting id
        eng.limit(20, BUY, 9000, 0)          # zero qty
        eng.limit(21, BUY, 0, 5)             # zero price
        eng.limit(22, BUY, 9000, lob.MAX_ORDER_QTY + 1)
        eng.reduce(4, 26)                    # more than remains (25)
        R = lob.RejectReason
        self.assertEqual(
            rec.of("rejected"),
            [
                ("rejected", 99, R.UNKNOWN_ID),
                ("rejected", 1, R.DUPLICATE_ID),
                ("rejected", 20, R.INVALID_QTY),
                ("rejected", 21, R.INVALID_PRICE),
                ("rejected", 22, R.INVALID_QTY),
                ("rejected", 4, R.INVALID_QTY),
            ],
        )
        self.assertEqual(len(eng), 4)  # nothing changed

    def test_process_takes_order_messages(self):
        rec = Recorder()
        eng = lob.Engine(rec)
        msg = lob.OrderMsg.limit(7, SELL, 500, 3, ts=9)
        self.assertEqual((msg.id, msg.type, msg.side, msg.price, msg.qty, msg.ts), (7, lob.MsgType.LIMIT, SELL, 500, 3, 9))
        eng.process(msg)
        eng.process(lob.OrderMsg.market(8, BUY, 1))
        eng.process(lob.OrderMsg.reduce(7, 1))
        eng.process(lob.OrderMsg.cancel(7))
        self.assertEqual(len(eng), 0)
        self.assertEqual(len(rec.of("trade")), 1)
        self.assertEqual(msg, lob.OrderMsg.limit(7, SELL, 500, 3, ts=9))

    def test_bad_argument_types_raise_type_error(self):
        eng = lob.Engine()
        with self.assertRaises(TypeError):
            eng.limit(-1, BUY, 100, 1)  # ids are unsigned
        with self.assertRaises(TypeError):
            eng.limit(1, "BUY", 100, 1)


class Sinks(unittest.TestCase):
    def test_no_sink(self):
        eng = lob.Engine()
        eng.limit(1, SELL, 100, 5)
        eng.market(2, BUY, 5)
        self.assertEqual(len(eng), 0)
        self.assertIsNone(eng.sink)

    def test_partial_sink_only_gets_what_it_defines(self):
        class TradesOnly:
            def __init__(self):
                self.trades = []

            def on_trade(self, t):
                self.trades.append(t)

        sink = TradesOnly()
        eng = lob.Engine(sink)
        eng.limit(1, SELL, 100, 5)
        eng.limit(2, BUY, 100, 2)
        self.assertEqual([(t.resting_id, t.qty) for t in sink.trades], [(1, 2)])
        self.assertIs(eng.sink, sink)

    def test_non_callable_handler_is_rejected_up_front(self):
        class Bad:
            on_trade = 42

        with self.assertRaises(TypeError):
            lob.Engine(Bad())

    def test_callback_exception_is_raised_after_the_message_completes(self):
        """A failing callback must not leave the C++ book half-updated."""

        class Explodes:
            def __init__(self):
                self.calls = 0

            def on_trade(self, t):
                self.calls += 1
                raise ValueError("strategy bug")

        sink = Explodes()
        eng = lob.Engine(sink)
        eng.limit(1, SELL, 100, 5)
        eng.limit(2, SELL, 101, 5)
        with self.assertRaisesRegex(ValueError, "strategy bug"):
            eng.limit(3, BUY, 101, 10)  # sweeps both levels
        self.assertEqual(sink.calls, 1)  # later callbacks for that message are skipped
        self.assertEqual(len(eng), 0)  # but the engine finished the whole sweep
        self.assertIsNone(eng.best_ask())
        eng.limit(4, BUY, 50, 1)  # and stays usable
        self.assertIn(4, eng)

    def test_calling_the_engine_from_a_callback_raises(self):
        class Reenters:
            engine = None

            def on_trade(self, t):
                self.engine.cancel(t.resting_id)

        sink = Reenters()
        eng = lob.Engine(sink)
        sink.engine = eng
        eng.limit(1, SELL, 100, 5)
        eng.limit(9, SELL, 100, 5)
        with self.assertRaisesRegex(RuntimeError, "re-entrant"):
            eng.limit(2, BUY, 100, 3)
        self.assertEqual(eng.order(1).qty, 2)  # the trade happened; the nested cancel did not
        self.assertIn(9, eng)


def run_csv(path):
    """Feed a csv_driver order file through the Python bindings; return summary counts."""

    class Counts:
        trades = volume = cancels = rejects = 0

        def on_trade(self, t):
            self.trades += 1
            self.volume += t.qty

        def on_cancelled(self, *_):
            self.cancels += 1

        def on_rejected(self, *_):
            self.rejects += 1

    c = Counts()
    eng = lob.Engine(c)
    messages = 0
    side = {"B": BUY, "S": SELL}
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or line.startswith("type"):
                continue
            typ, oid, s, price, qty, *_ = (line.split(",") + [""] * 5)[:6]
            oid = int(oid)
            messages += 1
            if typ == "L":
                eng.limit(oid, side[s], int(price), int(qty))
            elif typ == "M":
                eng.market(oid, side[s], int(qty))
            elif typ == "C":
                eng.cancel(oid)
            elif typ == "R":
                eng.reduce(oid, int(qty))
    return {"messages": messages, "trades": c.trades, "volume": c.volume, "cancels": c.cancels,
            "rejects": c.rejects, "resting": len(eng)}


class MatchesCppDriver(unittest.TestCase):
    def test_csv_fixture_gives_the_same_summary_as_csv_driver(self):
        fixtures = os.environ.get("LOB_FIXTURE_DIR", os.path.join(os.path.dirname(__file__), "..", "..", "data", "fixtures"))
        orders = os.path.join(fixtures, "orders")
        got = run_csv(os.path.join(orders, "basic.csv"))
        with open(os.path.join(orders, "basic.expected")) as f:
            summary = next(l for l in f if l.startswith("Summary:"))
        expected = {k: int(v) for k, v in (kv.split("=") for kv in summary.split()[1:]) if k != "parse_errors"}
        self.assertEqual(got, expected)


if __name__ == "__main__":
    unittest.main()
