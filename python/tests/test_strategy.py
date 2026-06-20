"""M5.3: market-making quotes, order management and inventory limits."""

import random
import unittest

import lob
from lob_backtest import STRATEGY_ID_BASE, MarketMaker, Quote, QuoteParams, compute_quotes

BUY, SELL = lob.Side.BUY, lob.Side.SELL
P = QuoteParams(half_spread=100, size=100, skew=0.0, max_inventory=1000)  # $0.01 each side, 100 shares


class ComputeQuotes(unittest.TestCase):
    def test_flat_inventory_quotes_symmetrically_around_mid(self):
        # market $1.0000 / $1.0200: mid $1.0100, quotes one cent either side
        self.assertEqual(compute_quotes(P, 10_000, 10_200, 0), (Quote(10_000, 100), Quote(10_200, 100)))

    def test_rounding_never_narrows_the_spread(self):
        # mid 10_050 (half a cent off grid): bid floors, ask ceils
        bid, ask = compute_quotes(P, 10_000, 10_100, 0)
        self.assertEqual((bid.price, ask.price), (9_900, 10_200))
        self.assertGreaterEqual(ask.price - bid.price, 2 * P.half_spread)

    def test_long_inventory_shifts_both_quotes_down(self):
        p = QuoteParams(half_spread=100, size=100, skew=0.2, max_inventory=1000)
        flat = compute_quotes(p, 10_000, 10_200, 0)
        long_ = compute_quotes(p, 10_000, 10_200, 500)  # reservation 100 units ($0.01) lower
        short = compute_quotes(p, 10_000, 10_200, -500)
        self.assertEqual([q.price for q in long_], [q.price - 100 for q in flat])
        self.assertEqual([q.price for q in short], [q.price + 100 for q in flat])

    def test_post_only_never_crosses_the_visible_market(self):
        p = QuoteParams(half_spread=100, size=100, skew=2.0, max_inventory=10_000)
        bid, ask = compute_quotes(p, 10_000, 10_100, -5_000)  # huge short: reservation far above the ask
        self.assertEqual(bid.price, 10_000)  # best_ask - tick, not through the ask
        self.assertGreater(ask.price, bid.price)
        bid, ask = compute_quotes(p, 10_000, 10_100, 2_000)  # big long: reservation far below the bid
        self.assertEqual(ask.price, 10_100)  # best_bid + tick
        self.assertLess(bid.price, ask.price)

    def test_hard_limits_clip_size_so_a_full_fill_stays_within_the_limit(self):
        bid, ask = compute_quotes(P, 10_000, 10_200, 950)
        self.assertEqual((bid.size, ask.size), (50, 100))
        bid, ask = compute_quotes(P, 10_000, 10_200, 1000)
        self.assertIsNone(bid)  # at the long limit: no bid at all
        self.assertEqual(ask.size, 100)
        bid, ask = compute_quotes(P, 10_000, 10_200, -1000)
        self.assertIsNone(ask)
        self.assertEqual(bid.size, 100)

    def test_no_quotes_without_a_two_sided_market(self):
        self.assertEqual(compute_quotes(P, None, 10_200, 0), (None, None))
        self.assertEqual(compute_quotes(P, 10_000, None, 0), (None, None))

    def test_parameter_validation(self):
        for bad in [dict(half_spread=0), dict(size=0), dict(max_inventory=0), dict(tick=0), dict(skew=-1.0)]:
            with self.assertRaises(ValueError):
                QuoteParams(**bad)


class Requote(unittest.TestCase):
    def kinds(self, msgs):
        return [(m.type, m.side if m.type == lob.MsgType.LIMIT else None, m.price, m.qty) for m in msgs]

    def test_first_quote_then_unchanged_market_sends_nothing(self):
        mm = MarketMaker(P)
        msgs = mm.requote(10_000, 10_200)
        self.assertEqual(self.kinds(msgs), [(lob.MsgType.LIMIT, BUY, 10_000, 100), (lob.MsgType.LIMIT, SELL, 10_200, 100)])
        self.assertEqual([m.id for m in msgs], [STRATEGY_ID_BASE, STRATEGY_ID_BASE + 1])
        self.assertEqual(mm.requote(10_000, 10_200), [])  # keep queue priority

    def test_price_change_cancels_and_replaces(self):
        mm = MarketMaker(P)
        first = mm.requote(10_000, 10_200)
        msgs = mm.requote(10_100, 10_300)
        # all cancels first, then the new quotes
        self.assertEqual([(m.type, m.id) for m in msgs[:2]],
                         [(lob.MsgType.CANCEL, first[0].id), (lob.MsgType.CANCEL, first[1].id)])
        self.assertEqual(self.kinds(msgs)[2], (lob.MsgType.LIMIT, BUY, 10_100, 100))
        self.assertEqual(msgs[3].price, 10_300)
        self.assertTrue(all(mm.owns(m.id) for m in msgs))

    def test_inventory_limit_shrinks_in_place_with_a_reduce(self):
        mm = MarketMaker(P)
        mm.requote(10_000, 10_200)
        mm.inventory = 960  # as if filled elsewhere; limit now allows only 40 more
        msgs = mm.requote(10_000, 10_200)
        self.assertEqual(self.kinds(msgs), [(lob.MsgType.REDUCE, None, 0, 60)])
        self.assertEqual(mm.live[BUY].remaining, 40)

    def test_reaching_the_limit_pulls_the_side(self):
        mm = MarketMaker(P)
        mm.requote(10_000, 10_200)
        mm.inventory = 1000
        msgs = mm.requote(10_000, 10_200)
        self.assertEqual([m.type for m in msgs], [lob.MsgType.CANCEL])
        self.assertIsNone(mm.live[BUY])

    def test_empty_market_pulls_both_quotes(self):
        mm = MarketMaker(P)
        mm.requote(10_000, 10_200)
        self.assertEqual([m.type for m in mm.requote(None, 10_200)], [lob.MsgType.CANCEL] * 2)
        self.assertEqual(mm.cancel_all(), [])


class Dispatcher:
    """Forwards engine events to the strategy (as the backtest will)."""

    def __init__(self, mm):
        self.mm = mm

    def on_trade(self, t):
        self.mm.on_trade(t)

    def on_rejected(self, msg, reason):
        self.mm.on_rejected(msg, reason)


class WithEngine(unittest.TestCase):
    def test_fills_update_inventory_cash_and_the_next_quotes(self):
        p = QuoteParams(half_spread=100, size=100, skew=0.5, max_inventory=1000)
        mm = MarketMaker(p)
        eng = lob.Engine(Dispatcher(mm))
        eng.limit(1, BUY, 9_800, 500)  # outside liquidity: market 0.98 / 1.04
        eng.limit(2, SELL, 10_400, 500)
        for m in mm.requote(9_800, 10_400):
            eng.process(m)
        self.assertEqual((eng.best_bid().price, eng.best_ask().price), (10_000, 10_200))  # we are the inside

        eng.market(3, SELL, 60)  # hits our bid first (best price)
        self.assertEqual((mm.inventory, mm.cash), (60, -60 * 10_000))
        self.assertEqual(mm.live[BUY].remaining, 40)
        self.assertEqual(mm.fills, [(0, BUY, 10_000, 60)])

        # Long 60 with skew 0.5 -> reservation 30 units lower; quotes move down.
        msgs = mm.requote(eng.best_bid().price, eng.best_ask().price)
        for m in msgs:
            eng.process(m)
        self.assertEqual(mm.rejects, 0)
        self.assertLessEqual(mm.live[SELL].price, 10_200)

    def test_inventory_never_exceeds_the_limit_under_random_flow(self):
        rng = random.Random(7)
        p = QuoteParams(half_spread=100, size=300, skew=0.05, max_inventory=1000)
        mm = MarketMaker(p)
        eng = lob.Engine(Dispatcher(mm))
        next_id = 1
        worst = 0
        for step in range(3000):
            # Outside liquidity around $1.00, replenished every step.
            for side, px in ((BUY, 9_900 - 100 * rng.randint(0, 3)), (SELL, 10_100 + 100 * rng.randint(0, 3))):
                eng.limit(next_id, side, px, rng.randint(50, 400))
                next_id += 1
            bid, ask = eng.best_bid(), eng.best_ask()
            for m in mm.requote(bid and bid.price, ask and ask.price):
                eng.process(m)
            # Aggressive flow, often bigger than our quote.
            eng.market(next_id, rng.choice([BUY, SELL]), rng.randint(1, 800))
            next_id += 1
            worst = max(worst, abs(mm.inventory))
            self.assertLessEqual(abs(mm.inventory), p.max_inventory)
        self.assertGreater(len(mm.fills), 100)  # the strategy really traded
        self.assertGreater(worst, 0)
        self.assertEqual(mm.rejects, 0)
        # Strategy state agrees with the engine's book.
        for side, live in mm.live.items():
            if live is not None:
                o = eng.order(live.id)
                self.assertEqual((o.side, o.price, o.qty), (side, live.price, live.remaining))


if __name__ == "__main__":
    unittest.main()
