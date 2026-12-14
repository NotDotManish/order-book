"""Run the market-making backtest on one symbol of a Nasdaq ITCH day (M5.4).

    PYTHONPATH=build/python/python:python .venv/bin/python python/examples/backtest_day.py \
        data/raw/itch/AAPL.itch --half-spread-cents 1 --size 100 --skew 0.02 --max-inventory 1000

Prints the replay's validation (the feed must be unaffected by the strategy),
the strategy's fills and inventory, and a rough P&L marked at the last mid.
Full metrics (realised/unrealised P&L, markouts) come with M5.5.
"""

import argparse

import lob
from lob_backtest import QuoteParams, run_backtest

TICK = 10_000  # ITCH price units per dollar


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
    print(f"  fills               {s['strategy_fills']:,} ({s['strategy_fill_shares']:,} shares): "
          f"{s['strategy_fills_on_executions']:,} ahead of executions, "
          f"{s['strategy_fills_on_crossing_adds']:,} by crossing feed orders; "
          f"{s['strategy_orders_crossed_out']:,} quotes crossed out")
    if not res.fills.empty:
        bought = res.fills[res.fills.side == "BUY"].qty.sum()
        sold = res.fills[res.fills.side == "SELL"].qty.sum()
        print(f"  volume              bought {bought:,}, sold {sold:,} shares")
    inv = res.samples.inventory
    print(f"  inventory           final {res.inventory:+,}, max |inventory| {inv.abs().max():,} "
          f"(limit {params.max_inventory:,})")
    last = res.samples.dropna().iloc[-1]
    mid = (last.bid + last.ask) / 2
    pnl = (res.cash + res.inventory * mid) / TICK
    print(f"  rough P&L           ${pnl:,.2f} (cash + inventory at the last sampled mid; no fees)")


if __name__ == "__main__":
    main()
