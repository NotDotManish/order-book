# Market-making backtest

Progress: M5.3 strategy ✓ · M5.4 fill model ✓ · M5.5 metrics ✓ · M5.6 experiments · M5.7 write-up

Data: Nasdaq TotalView-ITCH 5.0 sample day, AAPL (not redistributed; see [data/README.md](../data/README.md)).

## Setup

- **Strategy** (`python/lob_backtest/strategy.py`): two-sided quotes around a reservation price `mid − skew × inventory`, `half_spread` either side, rounded outward to the $0.01 grid, post-only, with sizes clipped so `|inventory| ≤ max_inventory` even after a complete fill. Quotes whose price is unchanged are left alone (they keep their queue position); a smaller allowed size is applied in place with a reduce.
- **Driver** (`python/lob_backtest/backtest.py`): the day is replayed in matching mode through the C++ engine. Every `step_ms` of feed time (default 1 s) the strategy reads the market (Nasdaq's displayed book **excluding its own orders**), requotes, and its messages are submitted into the same engine. Quoting runs from 09:30:00 to 15:59:00; then the quotes are cancelled and the rest of the day is replayed. Remaining inventory is marked to market.

## Fill model

The strategy's orders rest in the replay's engine next to the feed's orders, so fills come from the engine's price-time priority, not from a rule of thumb:

1. **Feed executions.** A visible execution (ITCH `E`/`C`) is replayed as an incoming market order of the executed size. Strategy quotes at a **better price**, or **earlier in the queue at the same price**, fill first; the executed feed order gets the rest. That feed order is then reduced by the shares the strategy took, so it still executes exactly what the feed says.
2. **Feed orders priced through a quote.** A new feed order (`A`/`F`, or the new side of a `U`) at or through a strategy quote would have traded with it, so it fills the quote(s), best price first, up to its own size. Any rest of a quote that is now priced through the market is cancelled. The feed order then rests with its full size.
3. **Queue priority among the feed's own orders is unchanged.** Whether an execution is "at the front of the queue" is judged among feed orders only, so a strategy quote inside the spread neither creates nor hides priority exceptions.

Checked on the AAPL day: with the strategy trading (10,493 fills), the replay's feed statistics are identical to a strategy-free replay (88,621 executions matched exactly, 1,114 priority exceptions, 0 violations, 0 rejects). Stepping both replays side by side, the feed's top 10 levels on each side (strategy quantity removed) were **identical at all 46,802 one-second comparisons**.

## Assumptions and limitations

- **No market impact.** A strategy fill is *extra* volume: the historical aggressor still executes everything the feed says, and no later message changes because the strategy traded or quoted. In reality the strategy's quotes would change other traders' behaviour and its fills would take liquidity others received. This is the standard assumption for a small participant; it becomes optimistic as the strategy's share of volume grows.
- **Queue position from arrival time.** A quote joins the back of its level when submitted, as on Nasdaq. Hidden and reserve orders, which can sit ahead in the real queue, are invisible here, so queue position is optimistic.
- **Hidden-order executions (`P`) and crosses (`Q`) never fill the strategy.** It only trades against visible flow.
- **Nasdaq only.** The strategy sees and trades on Nasdaq's book, not the NBBO across exchanges.
- **Zero latency, discrete reaction.** Quotes are in the book at the step time with no delay. The strategy reacts only at steps: a fill is noticed, and the quotes adjusted, at the next step. Within a step a resting quote can be filled more than once.
- **No fees or rebates.** Nasdaq pays makers a rebate and charges takers a fee (of the order of $0.002–0.003 per share); a passive strategy would earn the rebate. Excluding it is conservative.
- **Strategy orders are passive only.** Market orders or crossing limits are rejected: a strategy order taking the feed's liquidity would make later feed messages inconsistent.

## Metrics

Computed by `lob_backtest.compute_metrics` (`python/lob_backtest/metrics.py`). Money in dollars, per-share amounts in cents.

- **P&L, average-cost accounting.** A fill that adds to the position updates its average cost; a fill that reduces it realises `(price − average cost)` per share closed. Unrealised = `inventory × (mid − average cost)`. Realised + unrealised = `cash + inventory × mid`, the mark-to-market total (asserted in tests). Inventory left at the end is marked at the final mid, not flattened.
- **Spread capture vs inventory P&L.** Each fill's **edge** is its distance from the mid just before it (bought below or sold above the mid is positive). Summed over fills, that is what the strategy earned for providing liquidity. The rest of the total, **inventory P&L**, came from holding a position while the mid moved.
- **Markouts** (the adverse-selection measure): `mid(t + h) − price` per share for a buy, `price − mid(t + h)` for a sell, at h = 1 s, 10 s, 60 s, share-weighted. A markout below the edge means the mid moved against the fill afterwards; below zero, the fill lost money within h. Mids come from a second, strategy-free replay of the same day, evaluated at exactly `t − 1 ns` and `t + h` (M5.4 showed its book equals the feed side of the backtest's book).
- **Inventory risk:** final, maximum and mean |inventory| (at requote steps), share of steps at the limit, maximum drawdown of the marked P&L path.
- **Fill counts:** buys and sells, shares, dollar volume; and from the replay, how each fill happened (ahead of an executed order vs a feed order priced through the quote).

## First result (default parameters)

AAPL, half-spread $0.01, 100 shares per quote, skew 0.02 price units ($0.000002) per share, limit 1,000 shares, requote every 1 s from 09:30 to 15:59.

| Metric | Value |
|---|---:|
| Fills | 10,493 (5,186 buys, 5,307 sells), 725,754 shares, $118.4M traded |
| How filled | 7,448 ahead of executed orders, 3,045 by feed orders priced through the quote; 311 quote remainders crossed out |
| **Total P&L** | **−$7,782.84** (−1.07 ¢/share) = realised −$7,768.46 + unrealised −$14.38 |
| Spread capture | **+$3,630.89** (edge +0.50 ¢/share) |
| Inventory P&L | **−$11,413.74** |
| Markouts | +1 s **−0.65 ¢**, +10 s −0.96 ¢, +60 s −1.23 ¢ per share |
| Inventory | final −374, max 1,000 (the limit), mean 253, at the limit 1.0% of steps |
| Max drawdown | $7,809.51 |

**Reading it.** The strategy earns its edge, about half a cent per share, for providing liquidity. But one second after the average fill the mid has moved about 1.15 ¢ against it, and the drift continues to 60 s. The fills are adversely selected: the strategy is filled most when the price is about to move through its quote. Some fills even have negative edge (down to −3 ¢): quotes that went stale within the 1 s requote interval and were picked off by orders priced through them. The loss is inventory P&L, not spread. M5.6 sweeps spread width and inventory limit to see whether a wider spread or tighter limit changes that balance.

## Results

_Coming in M5.6–M5.7._
