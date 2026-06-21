"""Run the M5.6 backtest experiments and write tables and plots.

    PYTHONPATH=build/python/python:python .venv/bin/python python/experiments/run_experiments.py \
        data/raw/itch/AAPL.itch --out results

Experiments (all on the same day, same fill model; base = half-spread $0.01,
100 shares, limit 1,000, reservation shift $0.01 at the limit, requote 1 s):

  spread_limit_grid   half-spread {1, 2, 3, 5} cents x inventory limit {250, 500, 1000, 2000};
                      skew scaled so the reservation price moves $0.01 at the limit
  skew_sweep          reservation shift at the limit {0, 0.5, 1, 2, 4} cents, base otherwise
  requote_interval    requote every {100, 250, 1000, 5000} ms, base otherwise

Outputs (named by experiment, no run dates): <name>.csv for every table
(including pnl_by_time_of_day.csv for the base run) and spread_vs_pnl.png, pnl_decomposition.png, markouts_by_spread.png,
inventory_path.png, skew_vs_pnl.png, requote_interval_vs_pnl.png.

--quick runs a tiny version (for the ctest on the committed fixture).
"""

import argparse
import dataclasses
import os
import time

from lob_backtest import QuoteParams, compute_metrics, run_backtest
from lob_backtest import plots
from lob_backtest.experiments import skew_for, spread_limit_grid, sweep

NS = 1_000_000_000


def pnl_by_time_of_day(m, minutes):
    """Change in marked P&L, fills and shares per time-of-day bucket (base run)."""
    import pandas as pd

    width = minutes * 60 * NS
    path = m.path.assign(bucket=(m.path.ts // width) * width)
    pnl = path.groupby("bucket").total.last().diff()
    pnl.iloc[0] = path.groupby("bucket").total.last().iloc[0]  # from zero at the start
    f = m.fills.assign(bucket=(m.fills.ts // width) * width, weighted=m.fills.markout_1s * m.fills.qty)
    fills = f.groupby("bucket").agg(fills=("qty", "size"), shares=("qty", "sum"), weighted=("weighted", "sum"))
    fills["markout_1s_cents"] = fills.weighted / fills.shares / 100  # share-weighted, like the summary
    fills = fills.drop(columns="weighted")
    df = pd.DataFrame({"pnl_change": pnl / 1}).join(fills).fillna(0).reset_index()
    df.insert(0, "start", [f"{int(b // NS // 3600):02d}:{int(b // NS % 3600 // 60):02d}" for b in df.bucket])
    return df.drop(columns="bucket")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file")
    ap.add_argument("--symbol", default="")
    ap.add_argument("--out", default="results")
    ap.add_argument("--quick", action="store_true", help="tiny grid on a short session (fixture smoke test)")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    out = lambda name: os.path.join(args.out, name)  # noqa: E731

    if args.quick:
        half_spreads, limits = [100, 200], [100, 200]
        shifts, steps, base_limit = [0, 100], [500, 1000], 200
        end_ns = ((10 * 60) + 10) * 60 * NS
    else:
        half_spreads, limits = [100, 200, 300, 500], [250, 500, 1000, 2000]
        shifts, steps, base_limit = [0, 50, 100, 200, 400], [100, 250, 1000, 5000], 1000
        end_ns = None
    base = QuoteParams(half_spread=100, size=100, skew=skew_for(100, base_limit), max_inventory=base_limit)
    started = time.perf_counter()

    def save(df, name):
        df.round(6).to_csv(out(f"{name}.csv"), index=False)

    grid = spread_limit_grid(args.file, half_spreads, limits, symbol=args.symbol, end_ns=end_ns)
    save(grid, "spread_limit_grid")
    plots.spread_vs_pnl(grid, out("spread_vs_pnl.png"))
    plots.pnl_decomposition(grid, base_limit, out("pnl_decomposition.png"))
    plots.markouts_by_spread(grid, base_limit, out("markouts_by_spread.png"))

    skew = sweep(args.file, base, name="skew_sweep", values=shifts, symbol=args.symbol, end_ns=end_ns,
                 make=lambda b, v, step: (dataclasses.replace(b, skew=skew_for(v, b.max_inventory)), step))
    skew["shift_at_limit_cents"] = skew.value / 100
    save(skew, "skew_sweep")
    plots.sweep_chart(skew, "shift_at_limit_cents", "Reservation-price shift at the inventory limit (cents)",
                      "P&L by inventory skew (half-spread 1¢, limit {:,})".format(base_limit), out("skew_vs_pnl.png"))

    req = sweep(args.file, base, name="requote_interval", values=steps, symbol=args.symbol, end_ns=end_ns,
                make=lambda b, v, step: (b, v))
    save(req, "requote_interval")
    plots.sweep_chart(req, "value", "Requote interval", "P&L by requote interval (half-spread 1¢, limit {:,})".format(base_limit),
                      out("requote_interval_vs_pnl.png"), xticklabels=[f"{v / 1000:g} s" for v in sorted(steps)])

    kw = {} if end_ns is None else {"end_ns": end_ns}
    res = run_backtest(args.file, base, symbol=args.symbol, **kw)
    m = compute_metrics(res, args.file)
    plots.inventory_path(m.path, base.max_inventory, out("inventory_path.png"),
                         f"Base strategy through the day ({res.symbol}: half-spread 1¢, limit {base.max_inventory:,})")
    save(pnl_by_time_of_day(m, minutes=30), "pnl_by_time_of_day")

    n = len(grid) + len(skew) + len(req) + 1
    print(f"{n} backtests in {time.perf_counter() - started:.1f} s; tables and plots in {args.out}/")
    cols = ["half_spread_cents", "max_inventory", "fills", "total_pnl", "spread_capture", "inventory_pnl",
            "edge_cents", "markout_1s_cents", "markout_60s_cents", "max_abs_inventory", "time_at_limit_pct"]
    print(grid[cols].round(3).to_string(index=False))


if __name__ == "__main__":
    main()
