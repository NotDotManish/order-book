"""Replay one symbol of a Nasdaq ITCH day from Python and summarise the market (M5.2).

The message loop runs in C++ (lob.ItchReplay); Python steps it one interval at a
time, samples the top of the book, and collects the engine's trades through a
callback, the same pattern the market-making backtest uses.

    PYTHONPATH=build/python/python .venv/bin/python python/examples/replay_day.py data/raw/itch/AAPL.itch

Prices in ITCH files are in units of $0.0001.
"""

import argparse
import time

import pandas as pd

import lob

NS = 1_000_000_000
OPEN, CLOSE = (9 * 60 + 30) * 60, 16 * 60 * 60  # regular session, seconds since midnight
TICK = 10_000  # ITCH price units per dollar


class TradeTape:
    """Collects the engine's trades (matching mode: the feed's visible executions)."""

    def __init__(self):
        self.rows = []

    def on_trade(self, t):
        self.rows.append((t.ts, t.price, t.qty, t.aggressor_side == lob.Side.BUY))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("file")
    ap.add_argument("--symbol", default="")
    ap.add_argument("--step", type=int, default=1, help="sampling interval in seconds (default 1)")
    args = ap.parse_args()

    tape = TradeTape()
    replay = lob.ItchReplay(args.file, args.symbol, lob.ReplayMode.MATCHING, sink=tape)

    started = time.perf_counter()
    samples = []
    for sec in range(OPEN, CLOSE + 1, args.step):
        replay.run_until(sec * NS)  # everything up to this second, in C++
        bid, ask = replay.best_bid(), replay.best_ask()
        if bid and ask:
            samples.append((sec, bid.price, bid.qty, ask.price, ask.qty))
    replay.run()  # after-hours to the end of the file
    elapsed = time.perf_counter() - started

    s = replay.stats()
    print(f"Replay: {replay.symbol}, matching mode, driven from Python in {args.step}s steps")
    print(f"  messages            {s['messages']:,} ({s['symbol_messages']:,} for the symbol) in {elapsed:.2f} s")
    print(f"  feed executions     {s['feed_executions']:,}, matched exactly by the engine "
          f"{s['matched']:,} ({100 * s['matched'] / s['feed_executions']:.3f}%)")
    print(f"  violations          {s['violations']}")

    book = pd.DataFrame(samples, columns=["sec", "bid", "bid_qty", "ask", "ask_qty"])
    book["mid"] = (book.bid + book.ask) / 2 / TICK
    book["spread_c"] = (book.ask - book.bid) / TICK * 100
    trades = pd.DataFrame(tape.rows, columns=["ts", "price", "qty", "buyer_initiated"])
    trades = trades[(trades.ts >= OPEN * NS) & (trades.ts <= CLOSE * NS)]

    print(f"\nRegular session, top of book sampled every {args.step} s ({len(book):,} samples)")
    print(f"  mid ($)             open {book.mid.iloc[0]:.4f}  high {book.mid.max():.4f}  "
          f"low {book.mid.min():.4f}  close {book.mid.iloc[-1]:.4f}")
    print(f"  spread (cents)      median {book.spread_c.median():.2f}  mean {book.spread_c.mean():.2f}  "
          f"p95 {book.spread_c.quantile(0.95):.2f}  one tick (1c) {100 * (book.spread_c <= 1.0 + 1e-9).mean():.1f}% of the time")
    print(f"  size at the touch   median bid {book.bid_qty.median():.0f}, ask {book.ask_qty.median():.0f} shares")
    vwap = (trades.price * trades.qty).sum() / trades.qty.sum() / TICK
    print(f"  engine trades       {len(trades):,} ({trades.qty.sum():,} shares), VWAP ${vwap:.4f}, "
          f"{100 * trades.buyer_initiated.mean():.1f}% buyer-initiated")


if __name__ == "__main__":
    main()
