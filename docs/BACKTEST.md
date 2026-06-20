# Market-making backtest

Progress: M5.3 strategy ✓ · M5.4 fill model ✓ · M5.5 metrics · M5.6 experiments · M5.7 write-up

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

## Results

_Coming in M5.5–M5.7._
