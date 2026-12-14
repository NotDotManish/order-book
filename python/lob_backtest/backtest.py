"""Backtest driver (M5.4): the market maker's orders rest in the replay's engine.

The historical day is replayed in matching mode (lob.ItchReplay). Every
`step_ms` of feed time the strategy wakes up, reads the market, and requotes;
its orders are submitted into the same engine as the replayed flow, so its
fills come from real price-time priority:

  * A feed execution is replayed as an incoming market order. Strategy quotes at
    a better price, or ahead in the queue at the same price, fill first.
  * A feed order priced through a strategy quote fills it.

Assumptions (see docs/BACKTEST.md):
  * No market impact: a strategy fill is extra volume. The historical aggressor
    still executes everything the feed says, and no later message changes
    because the strategy traded.
  * The market the strategy reads is Nasdaq's displayed book excluding its own
    orders (not the NBBO; hidden liquidity is invisible).
  * Zero latency: quotes are in the book at the step time; the strategy only
    reacts at steps (a fill is seen at the next step).
  * No fees or rebates.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Optional

import pandas as pd

import lob

from .strategy import MarketMaker, QuoteParams

NS = 1_000_000_000
REGULAR_OPEN = (9 * 3600 + 30 * 60) * NS
REGULAR_CLOSE = 16 * 3600 * NS


def feed_best(replay: lob.ItchReplay, side: lob.Side, mm: MarketMaker) -> Optional[int]:
    """Best price on `side` among the feed's orders, ignoring the strategy's own quote."""
    own = mm.live[side]
    for level in replay.depth(side, 2):  # the strategy has at most one order per side
        own_qty = own.remaining if own is not None and own.price == level.price else 0
        if level.qty > own_qty:
            return level.price
    return None


@dataclass
class BacktestResult:
    params: QuoteParams
    symbol: str
    samples: pd.DataFrame  # one row per step: ts, bid, ask, inventory, cash
    fills: pd.DataFrame  # ts, side, price, qty
    stats: dict  # the replay's statistics (validation, strategy fills)
    inventory: int  # at the end of the run
    cash: int  # price units x shares
    messages_sent: int
    report: str = field(repr=False)


def run_backtest(path: str, params: QuoteParams, symbol: str = "", step_ms: int = 1000,
                 start_ns: int = REGULAR_OPEN, end_ns: int = REGULAR_CLOSE - 60 * NS,
                 check: str = "fast") -> BacktestResult:
    """Quote from start_ns to end_ns (default: the open to one minute before the
    close), then cancel and replay the rest of the day. Inventory is not
    flattened; metrics mark it to market (M5.5)."""
    mm = MarketMaker(params)
    replay = lob.ItchReplay(path, symbol, lob.ReplayMode.MATCHING, check, sink=mm)
    step = step_ms * 1_000_000
    rows = []
    t = start_ns
    while t <= end_ns and not replay.done:
        replay.run_until(t)
        bid = feed_best(replay, lob.Side.BUY, mm)
        ask = feed_best(replay, lob.Side.SELL, mm)
        for msg in mm.requote(bid, ask, ts=t, lookup=replay.order):
            replay.submit(msg)
        rows.append((t, bid, ask, mm.inventory, mm.cash))
        t += step
    for msg in mm.cancel_all(ts=t):
        if replay.order(msg.id) is not None:
            replay.submit(msg)
    replay.run()

    samples = pd.DataFrame(rows, columns=["ts", "bid", "ask", "inventory", "cash"])
    fills = pd.DataFrame(mm.fills, columns=["ts", "side", "price", "qty"])
    fills["side"] = fills["side"].map({lob.Side.BUY: "BUY", lob.Side.SELL: "SELL"})
    return BacktestResult(params, replay.symbol, samples, fills, replay.stats(), mm.inventory, mm.cash,
                          mm.messages_sent, replay.report())
