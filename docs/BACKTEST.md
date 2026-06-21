# Market-making backtest

Progress: M5.3 strategy ✓ · M5.4 fill model ✓ · M5.5 metrics ✓ · M5.6 experiments ✓ · M5.7 write-up ✓

Data: Nasdaq TotalView-ITCH 5.0 sample day, AAPL (not redistributed; see [data/README.md](../data/README.md)).

## Summary

A two-sided market maker (quotes around a reservation price skewed by inventory, hard inventory limits) was backtested on one full Nasdaq day of AAPL, with its orders resting in the C++ matching engine next to the replayed order flow, so fills come from real price-time priority.

![Where the P&L comes from](../results/pnl_decomposition.png)

- **It lost money at every setting tried:** about −$7.8k at a 1¢ half-spread (10.6k fills, 732k shares), shrinking to −$153 at 5¢ (942 fills). No spread, inventory limit, skew or requote interval in the grid was profitable.
- **It earned the spread, and lost more on inventory.** Every fill was on average +0.5¢ better than the mid just before it, but one second later the mid had moved about 1.15¢ against it. That is adverse selection: passive quotes get filled most when the price is about to move through them.
- **Spread width is the main lever, mostly through volume.** Wider quotes trade about 11× less from 1¢ to 5¢ and lose less per share (−1.06¢ → −0.25¢). The inventory limit, skew and requote speed are second-order.
- **The losses are concentrated:** 60% came in two of the 6.5 hours, the first hour after the open and the hour after the 14:00 FOMC announcement, on a post-earnings day. A maker rebate (not modelled) would bring the widest setting to about break-even, but not the others.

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

## First run (M5.5 defaults)

This run predates the experiments and uses a smaller skew (0.02 price units per share, a $0.002 shift at the limit) than their base ($0.01 at the limit). AAPL, half-spread $0.01, 100 shares per quote, skew 0.02 price units ($0.000002) per share, limit 1,000 shares, requote every 1 s from 09:30 to 15:59.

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

## Experiments

`python/experiments/run_experiments.py` runs 26 full-day backtests (about 22 s) and writes every table and chart to `results/`. Rerunning gives byte-identical tables. Base parameters: half-spread $0.01, 100 shares per quote, inventory limit 1,000, reservation price shifted $0.01 at the limit, requote every 1 s. One day of one stock: these describe that day in-sample; they are not estimates of future performance.

### Spread width × inventory limit (`results/spread_limit_grid.csv`)

Skew scaled with the limit (reservation shift $0.01 at the limit).

![Total P&L by spread and inventory limit](../results/spread_vs_pnl.png)

| Half-spread | Limit 250 | Limit 500 | Limit 1,000 | Limit 2,000 | Fills (limit 1,000) |
|---:|---:|---:|---:|---:|---:|
| 1¢ | −$6,541 | −$7,269 | −$7,779 | −$8,034 | 10,626 |
| 2¢ | −$3,246 | −$3,578 | −$3,289 | −$3,384 | 5,211 |
| 3¢ | −$1,483 | −$1,207 | −$733 | −$1,275 | 2,529 |
| 5¢ | −$203 | −$193 | −$153 | −$249 | 942 |

- **No setting made money on this day.** Losses shrink from about −$7k at a 1¢ half-spread to about −$200 at 5¢.
- **Spread width dominates; the inventory limit is second-order.** Across limits, a column varies by at most about $1.5k, and not monotonically: at 1¢ the tightest limit loses least, at 3¢ the 1,000-share limit does. Time at the limit is 3–5% of steps with a 250-share limit and essentially zero at 2,000 (which is never reached).

![Where the P&L comes from](../results/pnl_decomposition.png)

- **Every setting earns the spread and loses more on inventory.** Wider quotes mostly lose less by **trading less**: fills fall about 11× from 1¢ to 5¢, while the loss per share traded improves only from −1.06¢ to −0.25¢ (limit 1,000; −0.25¢ to −0.41¢ at 5¢ across limits).

![Markouts by spread](../results/markouts_by_spread.png)

- **Adverse selection at every width.** At 1–3¢ the edge at fill is only +0.5–0.6¢ per share: quotes away from the touch are reached only once the market has moved toward them. One second later the average fill is underwater (−0.5 to −0.7¢) and keeps losing to +60 s. At 5¢ the edge is +1.0¢, the +1 s markout is close to zero, and by +60 s fills are slightly positive at the wider limits. The wider quote is reached mostly by moves that partly revert.

### Inventory skew (`results/skew_sweep.csv`)

Reservation shift at the limit 0 to 4¢; half-spread 1¢, limit 1,000.

![P&L by inventory skew](../results/skew_vs_pnl.png)

More skew helps slightly (−$8,367 with no skew → −$7,262 with a 4¢ shift). Spread capture falls a little and inventory losses fall more; at 4¢ the limit is no longer reached (max |inventory| 786). It doesn't change the sign of the result.

### Requote interval (`results/requote_interval.csv`)

Requote every 0.1, 0.25, 1 or 5 s; half-spread 1¢, limit 1,000.

![P&L by requote interval](../results/requote_interval_vs_pnl.png)

Faster requoting earns more spread (+$4,921 at 0.1 s vs +$3,617 at 1 s): quotes track the touch, so more of them sit at the front of the market. It also takes proportionally more inventory losses, so the total barely moves (−$7.8k to −$8.2k). Requoting only every 5 s halves both fills and losses (−$4,055). Stale quotes are not what drives the loss; the adverse move after a fill is.

### The base run through the day

![Inventory and P&L through the day](../results/inventory_path.png)

Inventory mean-reverts within the limit, hitting it a few times, but the marked P&L falls steadily all day. The steepest stretches are the first hour after the open and **14:00**, when the Federal Reserve's FOMC statement was scheduled that day. A market maker quoting tight through a scheduled macro announcement is filled exactly as the price jumps.

### P&L by time of day (`results/pnl_by_time_of_day.csv`)

Base run, 30-minute buckets.

| Start | P&L change | Fills | Shares | Markout +1 s (¢/share) |
|---|---:|---:|---:|---:|
| 09:30 | −$1,354 | 2,007 | 135,769 | −1.02 |
| 10:00 | −$1,585 | 1,293 | 84,895 | −0.46 |
| 10:30 | −$448 | 752 | 52,098 | −0.48 |
| 11:00 | −$280 | 717 | 50,147 | −0.51 |
| 11:30 | −$467 | 503 | 36,259 | −0.62 |
| 12:00 | −$260 | 457 | 32,214 | −0.55 |
| 12:30 | −$211 | 485 | 33,192 | −0.45 |
| 13:00 | −$279 | 422 | 26,574 | −0.68 |
| 13:30 | −$154 | 386 | 25,690 | −0.17 |
| 14:00 | −$1,062 | 1,228 | 83,116 | −0.74 |
| 14:30 | −$669 | 967 | 62,360 | −0.69 |
| 15:00 | −$320 | 690 | 54,740 | −0.71 |
| 15:30 | −$690 | 719 | 54,999 | −0.64 |

Every bucket lost money. The first hour lost $2,939 (38% of the day) and 14:00–15:00 lost $1,731 (22%). Fills spike in the same windows, and the open has the worst markout (−1.02¢ in its first 30 minutes).

## Why the strategy lost money

1. **Adverse selection outweighs the spread.** With the base parameters, the average fill was +0.49¢ per share better than the mid just before it, and −0.66¢ one second later: the mid moved about 1.15¢ against the fill within a second, and the drift continued to −1.24¢ at 60 s. A market maker profits only if its edge exceeds the move that follows its fills. Here it doesn't, at any spread up to 3¢.
2. **Price-time priority decides *which* fills a passive quote gets.** A quote that joins the back of a price level is filled only once the orders ahead of it are gone, which happens mostly when the level is about to break. A quote alone at a better price is first in line for every incoming order, including the informed ones. And 29% of base-run fills (3,039 of 10,626) were feed orders priced *through* the quote, by definition the moment the price moved past it. That share falls with wider quotes (14% at 5¢), which is part of why their markouts are better.
3. **The day was unusually hostile to a passive market maker.** AAPL reported earnings after the previous close; the day's range was $160.29–$166.12. The Federal Reserve's FOMC statement was scheduled for 14:00. 60% of the loss came in the first hour and the hour after 14:00, when prices moved fastest and fills spiked.
4. **The obvious levers don't fix it.**
   - Wider quotes raise the edge (to +1.03¢ at 5¢) but lose mainly by trading less.
   - Faster requoting (0.1 s) earns more spread and loses as much more on inventory.
   - Stronger skew trims the loss by about 13%.
   - The inventory limit changes the result by at most $1.5k.

   None of them gives the strategy information about *when* the price is about to move, which is what it lacks.
5. **Costs and credits not modelled.** Nasdaq pays a rebate to orders that add displayed liquidity, of the order of $0.002–0.003 per share for high-volume tiers (lower tiers less). Illustrative arithmetic on the grid's limit-1,000 row (not part of the backtest):

   | Half-spread | Shares traded | P&L | + $0.002/share | + $0.003/share |
   |---:|---:|---:|---:|---:|
   | 1¢ | 732,053 | −$7,779 | −$6,315 | −$5,583 |
   | 2¢ | 343,134 | −$3,289 | −$2,603 | −$2,260 |
   | 3¢ | 172,982 | −$733 | −$387 | −$214 |
   | 5¢ | 60,687 | −$153 | −$32 | +$29 |

   A rebate reaches break-even only for the widest, least active setting. It doesn't change the conclusion.

## What would change the result

Suggestions, not implemented:

- **A short-term price signal in the reservation price.** Order-book imbalance or the microprice (mid weighted by the sizes at the touch), and recent aggressive flow, predict the next move over seconds. Skewing quotes away from the side about to be run over attacks adverse selection directly, which none of the tested parameters does.
- **Event-aware quoting.** Wider quotes or no quotes in the first minutes after the open and around scheduled announcements, where 60% of this day's loss came from.
- **Queue-aware placement.** Quote where the strategy can be early in the queue (e.g. not joining a long level at the touch) and keep resting orders longer, rather than relying on inside-the-spread prices that put it first in line for informed flow.
- **Evaluation across many days and symbols, out of sample.** One post-earnings, FOMC day of one stock says little about an average day; parameters should be chosen on one set of days and judged on another.
- **Rebates and fee tiers in the P&L**, and a latency model for quote placement and cancellation.

## Limitations of these results

- **One symbol, one day, in-sample.** Every number describes this day; nothing here estimates expected performance, and no parameter was tuned on held-out data.
- **An atypical day** (post-earnings, FOMC), probably worse than average for a passive strategy.
- **The fill model leans optimistic:**
  - no market impact (fills are extra volume)
  - zero latency
  - queue position ignoring hidden and reserve orders that would really sit ahead
  - the strategy can never be filled by hidden-order executions it couldn't see either way

  Ignoring rebates leans the other way. Since the strategy lost money under mostly optimistic assumptions, a live version would likely do no better without the changes above.
- **Nasdaq's book only**, not the consolidated market: the mid used for edge and markouts is Nasdaq's mid, and the strategy can't trade on other venues.
- **Discrete reaction:** the strategy acts only every `step_ms` and can't react to its own fill until the next step.
