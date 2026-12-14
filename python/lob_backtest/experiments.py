"""Parameter experiments for the market-making backtest (M5.6).

Each run replays the whole day with one parameter set and reduces it to one
row of metrics. All runs use the same data, the same fill model and the same
session, so rows are directly comparable. One day of one stock: these are
in-sample descriptions of that day, not estimates of future performance.
"""

from __future__ import annotations

from dataclasses import asdict
from typing import Iterable, Optional

import pandas as pd

from .backtest import REGULAR_CLOSE, REGULAR_OPEN, NS, run_backtest
from .metrics import compute_metrics
from .strategy import QuoteParams


def skew_for(shift_at_limit: float, max_inventory: int) -> float:
    """Skew (price units per share) that moves the reservation price by
    `shift_at_limit` price units when |inventory| reaches the limit."""
    return shift_at_limit / max_inventory


def run_one(path: str, params: QuoteParams, symbol: str = "", step_ms: int = 1000,
            start_ns: int = REGULAR_OPEN, end_ns: int = REGULAR_CLOSE - 60 * NS, **labels) -> dict:
    res = run_backtest(path, params, symbol=symbol, step_ms=step_ms, start_ns=start_ns, end_ns=end_ns)
    m = compute_metrics(res, path)
    s = res.stats
    return {
        **labels,
        **{f"param_{k}": v for k, v in asdict(params).items()},
        "step_ms": step_ms,
        **m.summary,
        "fills_ahead_of_executions": s["strategy_fills_on_executions"],
        "fills_by_crossing_orders": s["strategy_fills_on_crossing_adds"],
        "quotes_crossed_out": s["strategy_orders_crossed_out"],
        "strategy_messages": s["strategy_messages"],
        "replay_violations": s["violations"],
    }


def spread_limit_grid(path: str, half_spreads: Iterable[int], limits: Iterable[int], *, size: int = 100,
                      shift_at_limit: float = 100, symbol: str = "", step_ms: int = 1000,
                      end_ns: Optional[int] = None) -> pd.DataFrame:
    """Grid over half-spread x inventory limit. The skew is scaled with the limit
    so the reservation price moves `shift_at_limit` (default $0.01) at the limit."""
    rows = []
    for limit in limits:
        for h in half_spreads:
            p = QuoteParams(half_spread=h, size=size, skew=skew_for(shift_at_limit, limit), max_inventory=limit)
            kw = {} if end_ns is None else {"end_ns": end_ns}
            rows.append(run_one(path, p, symbol, step_ms, experiment="spread_limit_grid",
                                half_spread_cents=h / 100, max_inventory=limit, **kw))
    return pd.DataFrame(rows)


def sweep(path: str, base: QuoteParams, *, name: str, values: Iterable, make, symbol: str = "",
          step_ms: int = 1000, end_ns: Optional[int] = None) -> pd.DataFrame:
    """One-parameter sweep around `base`; make(base, value) -> (params, step_ms)."""
    rows = []
    for v in values:
        p, step = make(base, v, step_ms)
        kw = {} if end_ns is None else {"end_ns": end_ns}
        rows.append(run_one(path, p, symbol, step, experiment=name, value=v, **kw))
    return pd.DataFrame(rows)
