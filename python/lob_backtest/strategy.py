"""Market-making strategy (M5.3): quotes around the mid with an inventory skew
and hard inventory limits.

Prices are integers in ITCH units ($0.0001); US stocks trade on a $0.01 grid,
so the default tick is 100 units.

Quoting, given the best bid/ask (b, a) and inventory q (shares, + = long):

    mid         m = (b + a) / 2
    reservation r = m - skew * q          long  -> quote lower (sell more, buy less)
                                          short -> quote higher
    bid         floor_to_tick(r - half_spread)
    ask         ceil_to_tick(r + half_spread)   (rounding never narrows the spread)
    post-only   bid <= a - tick, ask >= b + tick: never cross the visible market,
                so the strategy only ever provides liquidity
    hard limit  bid size <= max_inventory - q, ask size <= max_inventory + q:
                even a complete fill cannot take |q| past max_inventory

This is the inventory-skew idea of Avellaneda and Stoikov (2008) with a
constant skew coefficient in place of their risk-aversion x volatility x
time-to-close term.

MarketMaker turns target quotes into engine messages and keeps the strategy's
state (live orders, inventory, cash) from what it sends and the fills it
receives. Its order IDs start at STRATEGY_ID_BASE = 2**62, a range disjoint
from ITCH order reference numbers and from the replay's synthetic aggressor IDs
(2**63 | match number).
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Callable, Optional

import lob

TICK = 100  # $0.01 in ITCH price units
STRATEGY_ID_BASE = lob.STRATEGY_ID_BASE  # 2**62, the replay's strategy ID range


@dataclass(frozen=True)
class QuoteParams:
    half_spread: int = 100  # price units from the reservation price to each quote ($0.01)
    size: int = 100  # shares per quote
    skew: float = 0.0  # price units the reservation price moves per share of inventory
    max_inventory: int = 1000  # hard limit on |inventory| in shares
    tick: int = TICK  # price grid

    def __post_init__(self):
        if self.half_spread <= 0 or self.size <= 0 or self.max_inventory <= 0 or self.tick <= 0:
            raise ValueError("half_spread, size, max_inventory and tick must be positive")
        if self.skew < 0:
            raise ValueError("skew must be >= 0 (a negative skew would add to inventory risk)")


@dataclass(frozen=True)
class Quote:
    price: int
    size: int


def compute_quotes(p: QuoteParams, best_bid: Optional[int], best_ask: Optional[int],
                   inventory: int) -> tuple[Optional[Quote], Optional[Quote]]:
    """Target (bid, ask) quotes; None for a side that should not be quoted."""
    if best_bid is None or best_ask is None:
        return None, None  # no two-sided market, no mid
    reservation = (best_bid + best_ask) / 2 - p.skew * inventory
    bid_px = math.floor((reservation - p.half_spread) / p.tick) * p.tick
    ask_px = math.ceil((reservation + p.half_spread) / p.tick) * p.tick
    bid_px = min(bid_px, best_ask - p.tick)  # post-only
    ask_px = max(ask_px, best_bid + p.tick)
    bid_size = min(p.size, p.max_inventory - inventory)
    ask_size = min(p.size, p.max_inventory + inventory)
    bid = Quote(bid_px, bid_size) if bid_size > 0 and bid_px > 0 else None
    ask = Quote(ask_px, ask_size) if ask_size > 0 else None
    return bid, ask


def _opposite(side: lob.Side) -> lob.Side:
    return lob.Side.SELL if side == lob.Side.BUY else lob.Side.BUY


@dataclass
class LiveOrder:
    id: int
    price: int
    remaining: int


class MarketMaker:
    """Two-sided quoting with inventory skew and limits.

    Use as (part of) the engine's event sink: it needs on_trade and on_rejected.
    Call requote(best_bid, best_ask) whenever the strategy should react (e.g. on
    a timer) and send the returned messages to the engine, in order.
    """

    def __init__(self, params: QuoteParams, first_id: int = STRATEGY_ID_BASE):
        self.params = params
        self._first_id = first_id
        self._next_id = first_id
        self.live: dict[lob.Side, Optional[LiveOrder]] = {lob.Side.BUY: None, lob.Side.SELL: None}
        self.inventory = 0  # shares, + = long
        self.cash = 0  # price units x shares (ITCH units; divide by 10_000 for dollars)
        self.fills: list[tuple[int, lob.Side, int, int]] = []  # (ts, our side, price, qty)
        self.rejects = 0
        self.messages_sent = 0

    # --- identity -----------------------------------------------------------
    def owns(self, order_id: int) -> bool:
        return self._first_id <= order_id < self._next_id

    def _new_id(self) -> int:
        oid = self._next_id
        self._next_id += 1
        return oid

    # --- quoting -------------------------------------------------------------
    def requote(self, best_bid: Optional[int], best_ask: Optional[int], ts: int = 0,
                lookup: Optional[Callable[[int], object]] = None) -> list[lob.OrderMsg]:
        """Messages that move the live quotes to the current targets.

        Keeps an order (and its queue position) when its price is unchanged;
        shrinks it in place with a reduce when the inventory limit allows less;
        otherwise cancels and replaces it. All cancels come before any new
        order, so a new quote never meets the strategy's own stale quote.

        `lookup(id)` (e.g. ItchReplay.order) reconciles the live orders with the
        book first: a quote the replay cancelled (priced through by the feed) is
        dropped, a partly filled one gets its remaining size.
        """
        if lookup is not None:
            self.reconcile(lookup)
        bid, ask = compute_quotes(self.params, best_bid, best_ask, self.inventory)
        cancels: list[lob.OrderMsg] = []
        others: list[lob.OrderMsg] = []
        for side, target in ((lob.Side.BUY, bid), (lob.Side.SELL, ask)):
            live = self.live[side]
            if live is not None and target is not None and live.price == target.price:
                if target.size < live.remaining:
                    others.append(lob.OrderMsg.reduce(live.id, live.remaining - target.size, ts))
                    live.remaining = target.size
                continue  # same price: keep queue priority (a partly filled order is not topped up)
            if live is not None:
                cancels.append(lob.OrderMsg.cancel(live.id, ts))
                self.live[side] = None
            if target is not None:
                oid = self._new_id()
                others.append(lob.OrderMsg.limit(oid, side, target.price, target.size, ts))
                self.live[side] = LiveOrder(oid, target.price, target.size)
        msgs = cancels + others
        self.messages_sent += len(msgs)
        return msgs

    def reconcile(self, lookup: Callable[[int], object]) -> None:
        """Bring live orders in line with the book (lookup(id) -> resting order or None)."""
        for side, live in self.live.items():
            if live is None:
                continue
            resting = lookup(live.id)
            if resting is None:
                self.live[side] = None
            else:
                live.remaining = resting.qty

    def cancel_all(self, ts: int = 0) -> list[lob.OrderMsg]:
        msgs = [lob.OrderMsg.cancel(o.id, ts) for o in self.live.values() if o is not None]
        self.live = {lob.Side.BUY: None, lob.Side.SELL: None}
        self.messages_sent += len(msgs)
        return msgs

    # --- engine events -------------------------------------------------------
    def on_trade(self, t: lob.Trade) -> None:
        if self.owns(t.resting_id):
            side = _opposite(t.aggressor_side)  # our resting order is on the other side
            live = self.live[side]
            if live is not None and live.id == t.resting_id:
                live.remaining -= t.qty
                if live.remaining == 0:
                    self.live[side] = None
            self._book_fill(t.ts, side, t.price, t.qty)
        if self.owns(t.aggressor_id):  # not expected: quotes are post-only
            self._book_fill(t.ts, t.aggressor_side, t.price, t.qty)

    def on_rejected(self, msg: lob.OrderMsg, reason: lob.RejectReason) -> None:
        if self.owns(msg.id):
            self.rejects += 1
            for side, live in self.live.items():
                if live is not None and live.id == msg.id and msg.type == lob.MsgType.LIMIT:
                    self.live[side] = None

    def _book_fill(self, ts: int, side: lob.Side, price: int, qty: int) -> None:
        if side == lob.Side.BUY:
            self.inventory += qty
            self.cash -= price * qty
        else:
            self.inventory -= qty
            self.cash += price * qty
        self.fills.append((ts, side, price, qty))
