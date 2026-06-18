"""M5.2: driving the historical ITCH replay from Python (lob.ItchReplay).

Uses the committed hand-written fixtures in data/fixtures/itch/ (see
make_fixtures.py for the message-by-message expected book).
"""

import os
import unittest

import lob

BUY, SELL = lob.Side.BUY, lob.Side.SELL
FIXTURES = os.environ.get(
    "LOB_FIXTURE_DIR", os.path.join(os.path.dirname(__file__), "..", "..", "data", "fixtures"))
BASIC = os.path.join(FIXTURES, "itch", "basic_session.itch")
PRIORITY = os.path.join(FIXTURES, "itch", "priority_session.itch")


def t(hh, mm, ss=0, ns=0):
    """Time of day -> nanoseconds since midnight (ITCH timestamps)."""
    return ((hh * 60 + mm) * 60 + ss) * 1_000_000_000 + ns


def levels(replay, side):
    return [(l.price, l.qty) for l in replay.depth(side, 10)]


class Trades:
    def __init__(self):
        self.trades = []

    def on_trade(self, tr):
        self.trades.append(tr)


class ReplayFixture(unittest.TestCase):
    def test_reconstruction_stats(self):
        r = lob.ItchReplay(BASIC, "TEST", lob.ReplayMode.RECONSTRUCTION)
        self.assertEqual(r.run(), 30)
        self.assertTrue(r.done)
        self.assertFalse(r.truncated)
        s = r.stats()
        self.assertEqual((s["messages"], s["symbol_messages"], s["engine_messages"]), (30, 21, 13))
        self.assertEqual((s["engine_trades"], s["engine_rejects"], s["violations"]), (0, 0, 0))
        self.assertEqual(s["by_type"]["ADD"], 5)
        self.assertEqual(r.symbol, "TEST")

    def test_matching_mode_trades_reach_the_sink(self):
        sink = Trades()
        r = lob.ItchReplay(BASIC, "TEST", sink=sink)  # MATCHING is the default
        r.run()
        s = r.stats()
        self.assertEqual((s["feed_executions"], s["matched"], s["trade_mismatches"]), (4, 4, 0))
        self.assertEqual([tr.resting_id for tr in sink.trades], [3, 1, 6, 3])
        self.assertEqual(sum(tr.qty for tr in sink.trades), 260)
        first = sink.trades[0]
        self.assertEqual(first.aggressor_id, lob.AGGRESSOR_ID_BIT | 1001)  # synthetic aggressor: match number 1001
        self.assertEqual((first.price, first.aggressor_side, first.ts), (1_000_200, BUY, t(9, 30, 1)))

    def test_run_until_stops_at_a_time_and_the_book_can_be_inspected(self):
        r = lob.ItchReplay(BASIC, "TEST")
        r.run_until(t(9, 30, 4))  # up to and including the replace (U) at 09:30:04
        self.assertEqual(r.now, t(9, 30, 4))
        self.assertEqual(r.next_time, t(9, 30, 5))  # the P message, read but held back
        self.assertFalse(r.done)
        self.assertEqual(levels(r, BUY), [(1_000_000, 70), (999_900, 150)])
        self.assertEqual(levels(r, SELL), [(1_000_100, 80), (1_000_200, 100)])
        o = r.order(6)
        self.assertEqual((o.side, o.price, o.qty), (SELL, 1_000_100, 80))  # the replaced order, side kept
        self.assertEqual(r.run_until(t(9, 30, 4)), 0)  # idempotent
        r.run()
        self.assertEqual(levels(r, BUY), [(999_900, 150)])
        self.assertEqual(levels(r, SELL), [(1_000_200, 40)])
        self.assertEqual(len(r), 2)

    def test_stepping_gives_the_same_result_as_one_run(self):
        one = lob.ItchReplay(BASIC, "TEST")
        one.run()
        stepped = lob.ItchReplay(BASIC, "TEST")
        ts = t(3, 0)
        while not stepped.done:
            stepped.run_until(ts)
            ts += 1_000_000_000 * 60  # one minute at a time
            if ts > t(21, 0):
                stepped.run()
        self.assertEqual(stepped.stats(), one.stats())
        self.assertEqual(levels(stepped, BUY), levels(one, BUY))
        self.assertEqual(levels(stepped, SELL), levels(one, SELL))

    def test_report_matches_replay_cli(self):
        """report() is the text replay_cli prints (its golden output, before the book)."""
        with open(os.path.join(FIXTURES, "itch", "basic_session.replay.expected")) as f:
            golden = f.read()
        rec_part = golden[: golden.index("Book (top")]
        mat_start = golden.index("Replay: TEST, mode matching")
        mat_part = golden[mat_start: golden.index("Book (top", mat_start)]
        for mode, expected in [(lob.ReplayMode.RECONSTRUCTION, rec_part), (lob.ReplayMode.MATCHING, mat_part)]:
            r = lob.ItchReplay(BASIC, "TEST", mode, check="strict")
            r.run()
            self.assertEqual(r.report(), expected)

    def test_priority_exceptions_are_reported_not_violations(self):
        r = lob.ItchReplay(PRIORITY)
        r.run()
        s = r.stats()
        self.assertEqual((s["matched"], s["not_first_in_queue"], s["not_best_price"], s["violations"]), (2, 1, 1, 0))
        self.assertEqual(s["issues"]["executed order not first in queue"], 1)
        self.assertEqual(len(r), 0)


class ReplayErrors(unittest.TestCase):
    def test_missing_file(self):
        with self.assertRaises(FileNotFoundError):
            lob.ItchReplay("/nonexistent/day.itch")

    def test_bad_check_level(self):
        with self.assertRaises(ValueError):
            lob.ItchReplay(BASIC, check="paranoid")

    def test_callback_error_stops_after_the_message_and_can_resume(self):
        class FailOnce:
            def __init__(self):
                self.failed = False
                self.trades = 0

            def on_trade(self, tr):
                self.trades += 1
                if not self.failed:
                    self.failed = True
                    raise RuntimeError("strategy bug")

        sink = FailOnce()
        r = lob.ItchReplay(BASIC, "TEST", sink=sink)
        with self.assertRaisesRegex(RuntimeError, "strategy bug"):
            r.run()
        self.assertEqual(r.now, t(9, 30, 1))  # stopped right after the first execution
        self.assertFalse(r.done)
        r.run()  # the replay is consistent and can carry on
        self.assertEqual(r.stats()["matched"], 4)
        self.assertEqual(sink.trades, 4)

    def test_callback_cannot_reenter_the_replay(self):
        class Reenters:
            replay = None

            def on_trade(self, tr):
                self.replay.run()

        sink = Reenters()
        r = lob.ItchReplay(BASIC, "TEST", sink=sink)
        sink.replay = r
        with self.assertRaisesRegex(RuntimeError, "re-entrant"):
            r.run()

    def test_truncated_file(self):
        import tempfile

        with open(BASIC, "rb") as f:
            data = f.read()
        with tempfile.NamedTemporaryFile(suffix=".itch", delete=False) as tmp:
            tmp.write(data[:-5])  # cut the last message
            path = tmp.name
        try:
            r = lob.ItchReplay(path, "TEST")
            self.assertEqual(r.run(), 29)
            self.assertTrue(r.done and r.truncated)
        finally:
            os.unlink(path)


if __name__ == "__main__":
    unittest.main()
