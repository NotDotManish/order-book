# Low-Latency Limit Order Book and Matching Engine

A C++20 price-time priority matching engine for limit, market and cancel orders, driven by replayed historical exchange data.
Order intake is decoupled from matching by a lock-free queue, and the engine is exposed to Python to backtest a market-making strategy.

> Work in progress. See [Milestones](#milestones).

## Features

- Price-time priority matching for **limit**, **market** and **cancel** orders
- Replay of **historical exchange data** (Nasdaq TotalView-ITCH 5.0)
- Order intake decoupled from matching with an **SPSC lock-free queue**
- **Benchmarked and profiled** for throughput and latency
- **Python bindings** (pybind11) used to backtest a **market-making strategy** and analyse its profitability and inventory risk

Stack: C++20, CMake, GoogleTest, Google Benchmark, pybind11, Python.

## Architecture

```
 data source ──► parser ──► OrderMsg ──► [SPSC queue] ──► MatchingEngine ──► OrderBook
 (CSV / ITCH / synthetic)                                       │
                                                                ▼
                                                  EventSink: trades, accepts, cancels,
                                                  rejects, top-of-book ──► logs / metrics / Python
```

## Milestones

Sub-milestone detail: [docs/ROADMAP.md](docs/ROADMAP.md).

- [x] M1: Simple engine (v0.1.0)
- [x] M2: Correctness (v0.2.0)
- [x] M3: Historical replay (v0.3.0)
- [x] M4: Performance and the lock-free queue (v0.4.0)
- [x] M5: Python and the market-making backtest (v0.5.0)
- [ ] M6: Polish (v1.0.0)

## Build and run

Requires CMake ≥ 3.24, Ninja and a C++20 compiler (Apple Clang, Clang or GCC).

```sh
cmake --preset release        # or: debug, asan, tsan
cmake --build --preset release
ctest --preset release
```

`ctest` runs the GoogleTest unit tests (`tests/`) and the golden-output tests for `csv_driver`, `itch_extract` and `replay_cli` on the committed fixtures. GoogleTest is fetched automatically on first configure. Pass `-DLOB_BUILD_TESTS=OFF` to skip it.

The randomised differential test (engine vs a naive reference, compared after every message) runs 720k messages by default. `LOB_DIFF_SCALE` multiplies that:

```sh
LOB_DIFF_SCALE=10 ctest --preset release -R Differential   # 7.2M messages
```

### csv_driver

Runs a hand-written order file through the engine and prints trades, cancels, rejects and top-of-book changes:

```sh
./build/release/apps/csv_driver data/fixtures/orders/basic.csv
cat orders.csv | ./build/release/apps/csv_driver -
```

Format: one order per line, `type,id,side,price,qty[,ts]`.
- `type` is `L`, `M`, `C` or `R` (or `LIMIT`, `MARKET`, `CANCEL`, `REDUCE`). `R,id,,,qty` removes `qty` from a resting order, keeping its place in the queue.
- `side` is `B` or `S`.
- `price` is in integer ticks. Quantities must be between 1 and 10⁹ (`kMaxOrderQty`); anything else is rejected.
- Fields a type doesn't use may be left empty, e.g. `M,9,S,,50` or `C,5`.
- `#` starts a comment.

### Historical data (Nasdaq ITCH)

```sh
data/fetch_itch_sample.sh AAPL   # download (4.8 GB), verify, extract one symbol into data/raw/itch/
```

See [data/README.md](data/README.md) for the format, checksums and what is (not) committed.

### replay_cli

Replays one symbol through the engine in **reconstruction** mode (apply the feed's own book changes) and/or **matching** mode (turn each feed execution into an incoming market order, so the engine's price-time matching decides the trade, then check it traded the same order). It validates as it goes and prints a report and the final book:

```sh
./build/release/apps/replay_cli data/raw/itch/AAPL.itch                       # both modes, full day
./build/release/apps/replay_cli data/raw/itch/AAPL.itch --mode matching --until 12:00:00
gunzip -c data/raw/itch/01302019.NASDAQ_ITCH50.gz | ./build/release/apps/replay_cli - --symbol AAPL
```

Options:
- `--symbol SYM`: default is the first symbol in the file.
- `--mode reconstruction|matching|both`: default `both`, which also checks that the two books stay identical.
- `--check fast|full|strict`: how much validation runs. `full` adds per-operation conservation checks; `strict` checks the whole book after every message.
- `--until HH:MM:SS`: stop at a time of day.
- `--depth N`: how many book levels to print.

The exit status is 0 only if there are no violations.

### Benchmarks

```sh
./build/release/bench/engine_bench                        # all; Replay/* needs data/raw/itch/AAPL.itch
./build/release/bench/engine_bench --benchmark_filter=Synthetic
./build/release/bench/latency_bench                       # per-message and queue latency (Release only)
./build/release/bench/pipeline_bench                      # pipeline vs single-threaded throughput
```

To profile, the `profile` preset builds release code with debug symbols; [docs/BENCHMARKS.md](docs/BENCHMARKS.md#m47-profile) has the Instruments commands and `bench/profile_summary.py` summarises a trace.

Pass `-DLOB_BUILD_BENCHMARKS=OFF` to skip fetching Google Benchmark (it is already off in the asan/tsan presets).

### pipeline

The same work split across two threads: an intake thread reads and parses (ITCH or CSV) and pushes `OrderMsg`s through the lock-free queue; the main thread runs the matching engine.

```sh
./build/release/apps/pipeline data/raw/itch/AAPL.itch               # ITCH, reconstruction mapping
./build/release/apps/pipeline data/fixtures/orders/basic.csv        # csv_driver's format
```

Options: `--format itch|csv` (default from the file extension), `--symbol SYM`, `--capacity N` (queue size, default 4096), `--depth N`. Counts and the final book go to stdout; timing and queue full/empty counts to stderr. ITCH input uses reconstruction mapping; matching mode needs the live book to decide each execution, so it stays in `replay_cli`.

### Python

The engine is exposed to Python as the module `lob` (pybind11), built by the `python` preset against a local venv:

```sh
python3 -m venv .venv && .venv/bin/python -m pip install -r python/requirements.txt
cmake --preset python && cmake --build --preset python
ctest --preset python                                 # C++ tests plus the Python unittest suite
export PYTHONPATH=$PWD/build/python/python
```

```python
import lob

class Printer:                       # any object; define only the events you need
    def on_trade(self, t):
        print(t)

eng = lob.Engine(Printer())
eng.limit(1, lob.Side.SELL, 10100, 50)
eng.limit(2, lob.Side.BUY, 10100, 20)   # Trade(aggressor=2, resting=1, price=10100, qty=20, ...)
eng.best_ask()                          # BookLevel(price=10100, qty=30)
eng.order(1)                            # RestingOrder(id=1, side=SELL, price=10100, qty=30, ts=0)
```

`Engine` also has `market`, `cancel`, `reduce`, `process(OrderMsg)`, `best_bid`, `top`, `depth(side, n)`, `len(eng)` and `id in eng`. Callbacks available: `on_accepted`, `on_trade`, `on_cancelled`, `on_reduced`, `on_rejected`, `on_top_of_book`. An exception in a callback is raised after the engine finishes the message (the book is never left half-updated), and calling the engine from inside a callback raises `RuntimeError`.

The historical replay is driven from Python with `lob.ItchReplay`. The message loop runs in C++, and `run_until(ts)` hands control back to Python at a time of day:

```python
replay = lob.ItchReplay("data/raw/itch/AAPL.itch", mode=lob.ReplayMode.MATCHING, sink=my_sink)
replay.run_until((9 * 3600 + 30 * 60) * 10**9)   # to 09:30:00 (ns since midnight)
replay.best_bid(), replay.best_ask(), replay.depth(lob.Side.BUY, 5)
replay.run()                                      # to the end of the file
replay.stats()["matched"], print(replay.report())
```

The market-making strategy lives in the `lob_backtest` package (`python/lob_backtest/`, add `python/` to `PYTHONPATH`): `compute_quotes` (mid ± half-spread, reservation price skewed by inventory, post-only, hard inventory limits) and `MarketMaker`, which turns target quotes into engine messages and tracks inventory and cash from its fills.

The backtest (`lob_backtest.run_backtest`, example `python/examples/backtest_day.py`) submits the strategy's quotes into the replay's own engine with `ItchReplay.submit`, so they are filled by the historical flow under real price-time priority. The fill model and its assumptions are in [docs/BACKTEST.md](docs/BACKTEST.md). `lob_backtest.compute_metrics` reports realised/unrealised P&L, spread capture vs inventory P&L, markouts at +1/+10/+60 s, and inventory risk.

`python/examples/replay_day.py` replays the AAPL day this way, sampling the top of the book every second (0.5 s for the whole day, with the same statistics as `replay_cli`).

## Benchmarks

Apple M2 laptop, Release build, Nasdaq ITCH sample day for AAPL (1.78M engine messages). Latency is per message; the clock resolves 42 ns. "Before" is the M4.1 engine (heap-allocated nodes), "after" the M4.8 engine (pooled nodes), measured interleaved.

| Configuration | Throughput before → after | p50 | p99 | p99.9 |
|---|---:|---:|---:|---:|
| **Engine, reconstruction stream** | 10.7 → **21.1M msg/s** | 83 → **42 ns** | 209 → **125–167 ns** | 295–335 → **209–419 ns** |
| Engine, matching stream | 10.6 → ~19M msg/s | 83 → 42 ns | 209 → 125–167 ns | 295 → 209–503 ns |
| End to end (decode + map + match), single thread | 7.1 → 12.0M ITCH msg/s | | | |
| End to end, two-thread pipeline | 8.2 → 16.0M ITCH msg/s | | | |
| Queue handoff, push → pop, paced 1M msg/s (M4.6) | | 125 ns | 5–16 µs | 0.4–1.2 ms |

- **Profile-driven optimisation:** Instruments showed ~49% of engine time in `malloc`/`free` (two heap nodes per resting order). Pooling the book's nodes made the engine ~2× faster on the real day, and up to 6× on cancel- and sweep-heavy load.
- **Pipeline:** 1.33× faster than single-threaded end to end; matching is the bottleneck. The queue handoff costs ~100 ns, and saturated queueing delay follows Little's law.
- **Latency tails at low load** come from the back-off policy (spin, then yield): with pure spinning the handoff p99 drops to ~230 ns.

Full before/after tables, method and caveats (including thermal drift on a fanless laptop): [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

## Backtest results

A two-sided market maker with inventory skew and hard limits, backtested on the Nasdaq ITCH day for AAPL with its quotes resting in the engine next to the replayed flow ([docs/BACKTEST.md](docs/BACKTEST.md)):

![Where the P&L comes from](results/pnl_decomposition.png)

- **It lost money at every setting tried**: about −$7.8k at a 1¢ half-spread (732k shares traded), shrinking to −$153 at 5¢.
- **It earned the spread (+0.5¢ per share) but was adversely selected:** one second after a fill the mid had moved about 1.15¢ against it, so inventory losses exceeded spread capture.
- **Spread width is the main lever, mostly through volume**; the inventory limit, skew and requote speed are second-order.
- **60% of the loss came in two hours**, after the open and after the 14:00 FOMC announcement on a post-earnings day. One day, in-sample: these describe that day, not expected performance.

## Design decisions

See [docs/DESIGN.md](docs/DESIGN.md).

## Data

Historical data is a public Nasdaq TotalView-ITCH 5.0 sample day from `emi.nasdaq.com`. Raw data is not redistributed and no real ITCH bytes are committed; test fixtures are hand-written in ITCH format. See [data/README.md](data/README.md) for download steps.

## Limitations and what I'd add next

- Self-trade prevention (an order can currently trade against a resting order from the same participant)
- Coverage-guided fuzzing (libFuzzer) of the engine against the reference implementation
- Market-order price protection (collars or a maximum sweep depth); market orders currently sweep the whole opposite side
- Replay refinement: rank replayed queues by ITCH order reference number (Nasdaq entry time) rather than display time, which explains 99.79% of AAPL executions against 98.76% today
- Intrusive order list and an open-addressing ID index: remove the remaining node-chasing and the hash's prime-modulo division (~21% of the remaining profile)
- Flat price-level array indexed by tick (with a sliding window): replaces the `std::map` search that now dominates adds across many levels
- Batched `head_` publication in the SPSC queue, and a busy-poll option for a dedicated matching core
- Market-making signals: order-book imbalance / microprice in the reservation price, event-aware quoting around the open and scheduled announcements, and evaluation across many days and symbols out of sample
- Maker rebates and a latency model in the backtest P&L
- Thread pinning for measurements on Linux (`pthread_setaffinity_np`, isolated cores); macOS only allows a performance-core hint
- _More to come as milestones land._
