"""M5.5: P&L accounting, markouts and the metrics summary."""

import math
import os
import unittest

import pandas as pd

from lob_backtest import (BacktestResult, QuoteParams, average_cost_path, compute_metrics, max_drawdown, mids_at,
                          run_backtest)

FIXTURES = os.environ.get(
    "LOB_FIXTURE_DIR", os.path.join(os.path.dirname(__file__), "..", "..", "data", "fixtures"))
BASIC = os.path.join(FIXTURES, "itch", "basic_session.itch")
NS = 1_000_000_000


def t(hh, mm, ss=0.0):
    return int(((hh * 60 + mm) * 60 + ss) * NS)


class AverageCost(unittest.TestCase):
    def test_adding_reducing_and_flipping(self):
        sides = ["BUY", "BUY", "SELL", "SELL", "BUY"]
        prices = [100, 102, 103, 105, 104]
        qtys = [100, 100, 150, 100, 80]
        p = average_cost_path(sides, prices, qtys)
        self.assertEqual(list(p.inventory), [100, 200, 50, -50, 30])
        self.assertEqual(list(p.avg_cost), [100, 101, 101, 105, 104])
        # sell 150 @103 vs 101: +300; sell 100 @105 closes 50 vs 101: +200 (then short 50 @105);
        # buy 80 @104 closes 50 short @105: +50 (then long 30 @104)
        self.assertEqual(list(p.realised), [0, 0, 300, 500, 550])

    def test_realised_plus_unrealised_equals_mark_to_market(self):
        sides = ["BUY", "SELL", "SELL", "BUY", "BUY", "SELL"]
        prices = [100, 99, 101, 98, 103, 97]
        qtys = [30, 10, 50, 20, 60, 15]
        p = average_cost_path(sides, prices, qtys)
        for mid in (90, 100, 110):
            last = p.iloc[-1]
            self.assertAlmostEqual(last.realised + last.inventory * (mid - last.avg_cost),
                                   last.cash + last.inventory * mid)

    def test_max_drawdown(self):
        self.assertEqual(max_drawdown(pd.Series([0, 5, 3, 8, 2, 4])), 6)
        self.assertEqual(max_drawdown(pd.Series([1, 2, 3])), 0)
        self.assertEqual(max_drawdown(pd.Series([], dtype=float)), 0)


class Markouts(unittest.TestCase):
    def test_mids_from_the_fixture(self):
        m = mids_at(BASIC, "TEST", [t(9, 30), t(9, 30, 4), t(3, 0)])
        self.assertEqual(m[t(9, 30)], 1_000_100)  # 100.00 / 100.02
        self.assertEqual(m[t(9, 30, 4)], 1_000_050)  # 100.00 / 100.01 after the replace
        self.assertTrue(math.isnan(m[t(3, 0)]))  # empty book before the session

    def test_edge_and_markouts_of_a_known_fill(self):
        fills = pd.DataFrame([(t(9, 30, 0.5), "BUY", 1_000_050, 10)], columns=["ts", "side", "price", "qty"])
        samples = pd.DataFrame([(t(9, 30), 1_000_000, 1_000_200, 0, 0), (t(9, 31), 999_900, 1_000_200, 10, -10_000_500)],
                               columns=["ts", "bid", "ask", "inventory", "cash"])
        res = BacktestResult(QuoteParams(), "TEST", samples, fills, {}, 10, -10_000_500, 0, "")
        m = compute_metrics(res, BASIC)
        f = m.fills.iloc[0]
        self.assertEqual(f.mid_before, 1_000_100)  # bought half a cent below the mid
        self.assertEqual(f.edge, 50)
        self.assertEqual(f.markout_1s, 50)  # 09:30:01.5: still 100.00 / 100.02
        self.assertEqual(f.markout_10s, 0)  # 09:30:10.5: 99.99 / 100.02, mid 100.005
        self.assertEqual(f.markout_60s, 0)
        s = m.summary
        self.assertAlmostEqual(s["edge_cents"], 0.5)
        self.assertAlmostEqual(s["markout_10s_cents"], 0.0)
        # Marked at the end (09:31, mid 100.005): bought at 100.005 -> flat P&L, all of it unrealised.
        self.assertAlmostEqual(s["total_pnl"], 0.0)
        self.assertAlmostEqual(s["spread_capture"], 10 * 50 / 10_000)
        self.assertAlmostEqual(s["inventory_pnl"], -10 * 50 / 10_000)

    def test_sell_markout_sign(self):
        fills = pd.DataFrame([(t(9, 30, 0.5), "SELL", 1_000_150, 10)], columns=["ts", "side", "price", "qty"])
        samples = pd.DataFrame([(t(9, 31), 999_900, 1_000_200, -10, 10_001_500)],
                               columns=["ts", "bid", "ask", "inventory", "cash"])
        m = compute_metrics(BacktestResult(QuoteParams(), "TEST", samples, fills, {}, -10, 10_001_500, 0, ""), BASIC)
        self.assertEqual(m.fills.iloc[0].edge, 50)  # sold half a cent above the mid
        self.assertEqual(m.fills.iloc[0].markout_10s, 100)  # mid fell to 100.005: the sale looks better


class OnABacktest(unittest.TestCase):
    def test_identities_on_a_fixture_backtest(self):
        res = run_backtest(BASIC, QuoteParams(half_spread=100, size=50, max_inventory=200), symbol="TEST",
                           step_ms=500, end_ns=t(10, 10))
        m = compute_metrics(res, BASIC)
        s = m.summary
        self.assertEqual(s["fills"], res.stats["strategy_fills"])
        self.assertAlmostEqual(s["realised_pnl"] + s["unrealised_pnl"], s["total_pnl"])
        self.assertAlmostEqual(s["spread_capture"] + s["inventory_pnl"], s["total_pnl"])
        self.assertLessEqual(s["max_abs_inventory"], 200)
        self.assertEqual(len(m.path), len(res.samples))
        self.assertTrue((m.path.realised + m.path.unrealised - m.path.total).abs().max() < 1e-9)


if __name__ == "__main__":
    unittest.main()
