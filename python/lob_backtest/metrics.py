"""Backtest metrics (M5.5): P&L, inventory risk, fill counts and markouts.

Prices are ITCH units ($0.0001); money amounts in the summary are in dollars,
per-share amounts in cents.

* P&L uses average-cost accounting. A fill that increases the position updates
  the average cost; a fill that reduces it realises (price - avg cost) per
  share closed. Unrealised = inventory x (mid - avg cost). Realised +
  unrealised = cash + inventory x mid (the mark-to-market total).
* Spread capture vs inventory P&L: each fill's edge is its distance from the
  mid just before it (bought below / sold above the mid = positive edge). The
  sum of edges is what the strategy earned for providing liquidity; the rest of
  the total P&L came from holding inventory while the mid moved.
* Markouts: for a fill at price p, markout(h) = mid(t + h) - p for a buy and
  p - mid(t + h) for a sell, per share. Positive: the fill was still good h
  later. Negative: the price moved against it (adverse selection). Mids come
  from a second, strategy-free replay of the same file, evaluated at exactly
  t - 1 ns (before the fill) and t + h; the backtest showed its book equals the
  feed's side of the backtest's book.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Iterable, Sequence

import numpy as np
import pandas as pd

import lob

from .backtest import BacktestResult

NS = 1_000_000_000
PRICE_PER_DOLLAR = 10_000
MARKOUT_HORIZONS_S = (1, 10, 60)


def mids_at(path: str, symbol: str, times_ns: Iterable[int]) -> dict[int, float]:
    """Mid price (ITCH units) of the feed's book as of each time; NaN if one-sided."""
    replay = lob.ItchReplay(path, symbol, lob.ReplayMode.RECONSTRUCTION, check="none")
    out: dict[int, float] = {}
    for t in sorted(set(times_ns)):
        replay.run_until(t)
        bid, ask = replay.best_bid(), replay.best_ask()
        out[t] = (bid.price + ask.price) / 2 if bid and ask else float("nan")
    return out


def average_cost_path(sides: Sequence[str], prices: Sequence[int], qtys: Sequence[int]) -> pd.DataFrame:
    """Per fill, after the fill: inventory, average cost, cumulative realised P&L, cash."""
    inv, avg, realised, cash = 0, 0.0, 0.0, 0.0
    rows = []
    for side, price, qty in zip(sides, prices, qtys):
        signed = qty if side == "BUY" else -qty
        cash -= signed * price
        if inv == 0 or (inv > 0) == (signed > 0):  # opening or adding
            avg = (avg * abs(inv) + price * qty) / (abs(inv) + qty)
            inv += signed
        else:  # reducing, possibly flipping
            closed = min(qty, abs(inv))
            realised += closed * (price - avg) * (1 if inv > 0 else -1)
            inv += signed
            if inv == 0:
                avg = 0.0
            elif (inv > 0) == (signed > 0):  # flipped: the rest opens at this price
                avg = float(price)
        rows.append((inv, avg, realised, cash))
    return pd.DataFrame(rows, columns=["inventory", "avg_cost", "realised", "cash"])


def max_drawdown(series: pd.Series) -> float:
    """Largest fall from a running peak (>= 0), in the series' units."""
    if series.empty:
        return 0.0
    return float((series.cummax() - series).max())


@dataclass
class Metrics:
    summary: dict  # headline numbers (dollars, cents per share, shares, %)
    fills: pd.DataFrame  # per fill: price, mids, edge, markouts, running P&L
    path: pd.DataFrame  # per requote step: inventory, realised/unrealised/total P&L ($)


def compute_metrics(res: BacktestResult, path: str, horizons_s: Sequence[int] = MARKOUT_HORIZONS_S) -> Metrics:
    fills = res.fills.copy().reset_index(drop=True)
    limit = res.params.max_inventory
    sign = np.where(fills.side == "BUY", 1, -1) if not fills.empty else np.array([], dtype=int)

    # Mids before each fill and at each markout horizon, from a strategy-free replay.
    end_t = int(res.samples.ts.iloc[-1]) if not res.samples.empty else 0
    queries = list(fills.ts - 1) + [int(t) + h * NS for t in fills.ts for h in horizons_s] + [end_t]
    mids = mids_at(path, res.symbol, queries) if len(queries) > 0 else {}
    fills["mid_before"] = [mids[t - 1] for t in fills.ts]
    fills["edge"] = sign * (fills.mid_before - fills.price)  # price units per share
    for h in horizons_s:
        fills[f"markout_{h}s"] = sign * (np.array([mids[t + h * NS] for t in fills.ts]) - fills.price)

    acct = average_cost_path(list(fills.side), list(fills.price), list(fills.qty))
    fills = pd.concat([fills, acct], axis=1)

    # P&L path at each requote step (as of the step, marked at the feed mid).
    steps = res.samples.copy()
    steps["mid"] = (steps.bid + steps.ask) / 2
    if not fills.empty:
        steps = pd.merge_asof(steps.sort_values("ts"), fills[["ts", "realised", "avg_cost"]].sort_values("ts"),
                              on="ts", direction="backward")
        steps[["realised", "avg_cost"]] = steps[["realised", "avg_cost"]].fillna(0.0)
    else:
        steps["realised"] = 0.0
        steps["avg_cost"] = 0.0
    steps["mid"] = steps["mid"].ffill()
    steps["total"] = (steps.cash + steps.inventory * steps.mid) / PRICE_PER_DOLLAR
    steps["realised"] = steps.realised / PRICE_PER_DOLLAR
    steps["unrealised"] = steps.total - steps.realised
    path_df = steps[["ts", "mid", "inventory", "realised", "unrealised", "total"]]

    # End of run: the inventory left is marked at the last mid.
    final_mid = mids.get(end_t, float("nan"))
    shares = int(fills.qty.sum()) if not fills.empty else 0
    total = (res.cash + res.inventory * final_mid) / PRICE_PER_DOLLAR
    realised = float(acct.realised.iloc[-1]) / PRICE_PER_DOLLAR if not acct.empty else 0.0
    spread_capture = float((fills.edge * fills.qty).sum()) / PRICE_PER_DOLLAR if shares else 0.0

    def per_share_cents(col: str) -> float:
        ok = fills[col].notna()
        q = fills.qty[ok]
        return float((fills[col][ok] * q).sum() / q.sum()) / 100 if q.sum() else float("nan")

    buys, sells = fills[fills.side == "BUY"], fills[fills.side == "SELL"]
    inv = res.samples.inventory
    summary = {
        "fills": len(fills),
        "buy_fills": len(buys),
        "sell_fills": len(sells),
        "shares_bought": int(buys.qty.sum()),
        "shares_sold": int(sells.qty.sum()),
        "dollar_volume": float((fills.price * fills.qty).sum()) / PRICE_PER_DOLLAR,
        "total_pnl": total,
        "realised_pnl": realised,
        "unrealised_pnl": total - realised,
        "spread_capture": spread_capture,
        "inventory_pnl": total - spread_capture,
        "pnl_per_share_cents": 100 * total / shares if shares else float("nan"),
        "edge_cents": per_share_cents("edge"),
        **{f"markout_{h}s_cents": per_share_cents(f"markout_{h}s") for h in horizons_s},
        "final_inventory": int(res.inventory),
        "max_abs_inventory": int(inv.abs().max()) if not inv.empty else 0,
        "mean_abs_inventory": float(inv.abs().mean()) if not inv.empty else 0.0,
        "time_at_limit_pct": float((inv.abs() >= limit).mean() * 100) if not inv.empty else 0.0,
        "max_drawdown": max_drawdown(path_df.total.dropna()),
    }
    return Metrics(summary, fills, path_df)


def format_summary(m: Metrics) -> str:
    s = m.summary
    lines = [
        f"  fills               {s['fills']:,} ({s['buy_fills']:,} buys, {s['sell_fills']:,} sells); "
        f"{s['shares_bought']:,} shares bought, {s['shares_sold']:,} sold; ${s['dollar_volume']:,.0f} traded",
        f"  P&L                 total ${s['total_pnl']:,.2f} = realised ${s['realised_pnl']:,.2f} "
        f"+ unrealised ${s['unrealised_pnl']:,.2f}  ({s['pnl_per_share_cents']:+.3f} c/share)",
        f"  P&L sources         spread capture ${s['spread_capture']:,.2f} "
        f"+ inventory ${s['inventory_pnl']:,.2f}",
        f"  per share (cents)   edge at fill {s['edge_cents']:+.3f}; markout "
        + ", ".join(f"+{h}s {s[f'markout_{h}s_cents']:+.3f}" for h in MARKOUT_HORIZONS_S if f"markout_{h}s_cents" in s),
        f"  inventory           final {s['final_inventory']:+,}, max |inv| {s['max_abs_inventory']:,}, "
        f"mean |inv| {s['mean_abs_inventory']:,.0f}, at the limit {s['time_at_limit_pct']:.1f}% of steps",
        f"  risk                max drawdown of marked P&L ${s['max_drawdown']:,.2f}",
    ]
    return "\n".join(lines)
