"""M5.4: strategy orders resting in the replay alongside the feed (fill model)."""

import os
import unittest

import lob
from lob_backtest import STRATEGY_ID_BASE, MarketMaker, QuoteParams, feed_best, run_backtest

BUY, SELL = lob.Side.BUY, lob.Side.SELL
FIXTURES = os.environ.get(
    "LOB_FIXTURE_DIR", os.path.join(os.path.dirname(__file__), "..", "..", "data", "fixtures"))
BASIC = os.path.join(FIXTURES, "itch", "basic_session.itch")
S1 = STRATEGY_ID_BASE + 1


def t(hh, mm, ss=0):
    return ((hh * 60 + mm) * 60 + ss) * 1_000_000_000


class Fills:
    def __init__(self):
        self.trades = []

    def on_trade(self, tr):
        if tr.resting_id >= STRATEGY_ID_BASE and tr.resting_id < lob.AGGRESSOR_ID_BIT:
            self.trades.append(tr)


class Submit(unittest.TestCase):
    def setUp(self):
        self.r = lob.ItchReplay(BASIC, "TEST")
        self.r.run_until(t(9, 30))  # bids 100.00 / 99.99, asks 100.02 / 100.03

    def test_validation(self):
        with self.assertRaisesRegex(ValueError, "cross"):
            self.r.submit(lob.OrderMsg.limit(S1, BUY, 1_000_200, 10))  # at the best ask
        with self.assertRaisesRegex(ValueError, "IDs"):
            self.r.submit(lob.OrderMsg.limit(42, BUY, 990_000, 10))
        with self.assertRaisesRegex(ValueError, "market"):
            self.r.submit(lob.OrderMsg.market(S1, BUY, 10))
        recon = lob.ItchReplay(BASIC, "TEST", lob.ReplayMode.RECONSTRUCTION)
        with self.assertRaisesRegex(RuntimeError, "matching mode"):
            recon.submit(lob.OrderMsg.limit(S1, BUY, 990_000, 10))

    def test_quote_inside_the_spread_fills_ahead_of_the_executed_order(self):
        sink = Fills()
        r = lob.ItchReplay(BASIC, "TEST", sink=sink)
        r.run_until(t(9, 30))
        r.submit(lob.OrderMsg.limit(S1, SELL, 1_000_100, 50))  # ask 100.01, better than the feed's 100.02
        r.run_until(t(9, 30, 1))  # E: ref 3 executes 50
        self.assertEqual([(x.price, x.qty) for x in sink.trades], [(1_000_100, 50)])
        self.assertEqual(r.order(3).qty, 100)  # the feed order still executed its 50 (no market impact)
        self.assertIsNone(r.order(S1))
        r.run()
        s = r.stats()
        self.assertEqual((s["matched"], s["violations"], s["strategy_fills_on_executions"]), (4, 0, 1))

    def test_feed_order_priced_through_a_quote_fills_it(self):
        sink = Fills()
        r = lob.ItchReplay(BASIC, "TEST", sink=sink)
        r.run_until(t(9, 30, 3))
        r.submit(lob.OrderMsg.limit(S1, BUY, 1_000_100, 30))  # bid 100.01
        r.run_until(t(9, 30, 4))  # U: ref 5 -> 6, ask 80 @ 100.01 lands on our bid
        self.assertEqual([(x.price, x.qty, x.aggressor_side) for x in sink.trades], [(1_000_100, 30, SELL)])
        self.assertEqual(r.order(6).qty, 80)  # rests with its full size
        r.run()
        self.assertEqual(r.stats()["violations"], 0)
        self.assertEqual(r.stats()["matched"], 4)


class FeedBestAndBacktest(unittest.TestCase):
    def test_feed_best_ignores_the_strategys_own_quote(self):
        mm = MarketMaker(QuoteParams())
        r = lob.ItchReplay(BASIC, "TEST", sink=mm)
        r.run_until(t(9, 30))
        for m in mm.requote(feed_best(r, BUY, mm), feed_best(r, SELL, mm)):
            r.submit(m)
        # mid 100.01 -> bid 100.00 (joins the feed's best bid), ask 100.02 (joins the best ask)
        self.assertEqual((mm.live[BUY].price, mm.live[SELL].price), (1_000_000, 1_000_200))
        self.assertEqual((feed_best(r, BUY, mm), feed_best(r, SELL, mm)), (1_000_000, 1_000_200))
        r.submit(lob.OrderMsg.cancel(mm.live[SELL].id))
        mm.live[SELL] = None
        r.submit(lob.OrderMsg.limit(STRATEGY_ID_BASE + 99, SELL, 1_000_100, 10))  # alone at a better level
        self.assertEqual(r.best_ask().price, 1_000_100)
        self.assertEqual(feed_best(r, SELL, mm), 1_000_100)  # unknown to mm: counted as market (as it should)

    def test_backtest_leaves_the_feed_unchanged(self):
        plain = lob.ItchReplay(BASIC, "TEST")
        plain.run()
        res = run_backtest(BASIC, QuoteParams(half_spread=100, size=50, skew=0.0, max_inventory=200),
                           symbol="TEST", step_ms=500, end_ns=t(10, 10))
        s, p = res.stats, plain.stats()
        for k in ("matched", "not_first_in_queue", "not_best_price", "violations", "engine_rejects", "unresolved"):
            self.assertEqual(s[k], p[k], k)
        self.assertGreater(res.messages_sent, 0)
        self.assertEqual(s["strategy_rejects"], 0)
        self.assertLessEqual(res.samples.inventory.abs().max(), 200)
        self.assertEqual(len(res.fills), s["strategy_fills"])


if __name__ == "__main__":
    unittest.main()
