"""Run the market-making backtest on one symbol of a Nasdaq ITCH day (M5.4).

    PYTHONPATH=build/python/python:python .venv/bin/python python/examples/backtest_day.py \
        data/raw/itch/AAPL.itch --half-spread-cents 1 --size 100 --skew 0.02 --max-inventory 1000

Prints the replay's validation (the feed must be unaffected by the strategy),
how the strategy's quotes were filled, and the metrics: P&L (realised,
unrealised; spread capture vs inventory), markouts, inventory risk.
"""

import argparse

from lob_backtest import QuoteParams, compute_metrics, format_summary, run_backtest


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file")
    ap.add_argument("--symbol", default="")
    ap.add_argument("--half-spread-cents", type=float, default=1.0)
    ap.add_argument("--size", type=int, default=100)
    ap.add_argument("--skew", type=float, default=0.02, help="price units ($0.0001) per share of inventory")
    ap.add_argument("--max-inventory", type=int, default=1000)
    ap.add_argument("--step-ms", type=int, default=1000)
    args = ap.parse_args()

    params = QuoteParams(half_spread=round(args.half_spread_cents * 100), size=args.size, skew=args.skew,
                         max_inventory=args.max_inventory)
    res = run_backtest(args.file, params, symbol=args.symbol, step_ms=args.step_ms)
    s = res.stats
    print(f"Backtest: {res.symbol}, {params}")
    print(f"  replay              {s['messages']:,} messages, {s['violations']} violations, "
          f"{s['matched']:,} of {s['feed_executions']:,} feed executions matched exactly")
    print(f"  strategy            {res.messages_sent:,} messages, {s['strategy_rejects']} rejects, "
          f"{len(res.samples):,} requote steps")
    print(f"  fill sources        {s['strategy_fills']:,} ({s['strategy_fill_shares']:,} shares): "
          f"{s['strategy_fills_on_executions']:,} ahead of executions, "
          f"{s['strategy_fills_on_crossing_adds']:,} by crossing feed orders; "
          f"{s['strategy_orders_crossed_out']:,} quotes crossed out")
    print(format_summary(compute_metrics(res, args.file)))


if __name__ == "__main__":
    main()
