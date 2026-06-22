# Low-Latency Limit Order Book and Matching Engine

A C++20 price-time priority matching engine for limit, market and cancel orders, driven by a replayed Nasdaq TotalView-ITCH day.
Order intake is decoupled from matching by a lock-free SPSC queue, and the engine is exposed to Python to backtest a market-making strategy.

## Features

- Price-time priority matching for **limit**, **market** and **cancel** orders (plus in-place size reduction), with O(1) cancel
- Replay of **historical exchange data** (Nasdaq TotalView-ITCH 5.0) in two modes, validated message by message: 0 violations over a full AAPL day, with 98.76% of the feed's executions reproduced exactly by the engine's own matching
- Order intake decoupled from matching with an **SPSC lock-free queue** (acquire/release, cache-line separated, ThreadSanitizer-tested)
- **Benchmarked and profiled**: 21M messages/s single-threaded on the real day, p50 42 ns per message. The profile showed half the time in `malloc`; pooled nodes made the engine 2× faster
- **Python bindings** (pybind11) used to backtest a **market-making strategy** whose quotes rest in the engine alongside the replayed flow, with analysis of its **profitability and inventory risk**

Stack: C++20, CMake, GoogleTest, Google Benchmark, pybind11, Python (numpy, pandas, matplotlib).

## Architecture

```
               intake thread                                         matching thread
 ┌──────────────────────────────────────┐                ┌──────────────────────────────────────────┐
 │ CSV file │ ITCH replay │ generator   │   SPSC queue   │ MatchingEngine::process(OrderMsg)         │
 │   └─► parser / ITCH decoder + mapper │ ─► OrderMsg ─► │   └─► OrderBook: price levels (std::map), │
 │       → fixed-size POD OrderMsg      │  (lock-free)   │       FIFO per level, ID index, node pool │
 └──────────────────────────────────────┘                │   └─► EventSink: trade / accept / cancel /│
                                                         │       reduce / reject / top of book       │
                                                         └────────────────────┬─────────────────────┘
                                                                              ▼
                                  trade logs · replay validation · benchmarks · Python (pybind11) → backtest
```

The engine is single-threaded and does no I/O: it takes one `OrderMsg` at a time and reports everything through an `EventSink`. Threads, queues, parsers, validation and Python all live around it.

## Milestones

Sub-milestone detail: [docs/ROADMAP.md](docs/ROADMAP.md).

- [x] M1: Simple engine (v0.1.0)
- [x] M2: Correctness (v0.2.0)
- [x] M3: Historical replay (v0.3.0)
- [x] M4: Performance and the lock-free queue (v0.4.0)
- [x] M5: Python and the market-making backtest (v0.5.0)
- [x] M6: Polish (v1.0.0)

## Build and run

Requires CMake ≥ 3.24, Ninja and a C++20 compiler (Apple Clang, Clang or GCC). GoogleTest, Google Benchmark and pybind11 are fetched by CMake on first configure.

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
```

| Preset | Purpose |
|---|---|
| `release` | `-O3` plus a native-CPU flag; tests, benchmarks and apps |
| `debug` | unoptimised, assertions on |
| `asan` | AddressSanitizer + UndefinedBehaviorSanitizer |
| `tsan` | ThreadSanitizer (the lock-free queue and the pipeline) |
| `profile` | release flags plus debug symbols, for Instruments or perf |
| `python` | release plus the pybind11 module, built against `.venv` |

Code style is `.clang-format` (LLVM-based, 100 columns); format everything with
`git ls-files '*.cpp' '*.hpp' | xargs clang-format -i`. Builds are warning-free under `-Wall -Wextra -Wpedantic` in every preset, with Apple Clang on macOS and with GCC and Clang on Linux. GitHub Actions ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) builds and tests the `debug` and `tsan` presets with GCC and Clang on Ubuntu on every push.

### Tests

`ctest` runs about 240 tests:
- the GoogleTest suites (`tests/`)
- golden-output tests of every app on committed fixtures
- benchmark smoke runs

What's covered:
- **Correctness:** a randomised differential test against a deliberately naive reference engine (720k messages by default; `LOB_DIFF_SCALE=10` for 7.2M), and an invariant checker (book never crossed, quantity conservation, FIFO order, index consistent with the book).
- **Replay:** hand-written ITCH fixtures replayed message by message, cut at every byte, and deliberately corrupted.
- **Concurrency:** queue and pipeline stress tests under ThreadSanitizer. Each memory-ordering mutation was confirmed to be caught.
- **Python:** the `python` preset adds 50 `unittest` tests (bindings, replay, strategy, fill model, metrics).

### csv_driver

Runs a hand-written order file through the engine and prints every event and the top of book:

```sh
./build/release/apps/csv_driver data/fixtures/orders/basic.csv
```

Format: one order per line, `type,id,side,price,qty[,ts]`.
- `type` is `L`, `M`, `C` or `R` (limit, market, cancel, reduce; `R,id,,,qty` shrinks a resting order in place, keeping its queue position).
- `side` is `B` or `S`; prices are integer ticks; quantities are 1 to 10⁹.
- Unused fields may be empty (`M,9,S,,50`, `C,5`); `#` starts a comment.

### Historical data and replay_cli

```sh
data/fetch_itch_sample.sh AAPL                            # download (4.8 GB), verify, extract AAPL into data/raw/itch/
./build/release/apps/replay_cli data/raw/itch/AAPL.itch    # both replay modes, full day, validation report
```

**Reconstruction** mode applies the feed's own book changes. **Matching** mode turns each feed execution into an incoming market order, so the engine's matching decides the trade and is checked against the feed. Running both, which is the default, also checks that the two books stay identical.

Options:
- `--symbol SYM`
- `--mode reconstruction|matching|both`
- `--check fast|full|strict`: per-operation conservation checks, or a full book check after every message
- `--until HH:MM:SS`
- `--depth N`

The exit status is 0 only with zero violations. `gunzip -c <day>.gz | replay_cli - --symbol AAPL` streams the full compressed day.

### pipeline

The same work on two threads: an intake thread reads and parses (ITCH or CSV) and pushes `OrderMsg`s through the lock-free queue; the main thread matches.

```sh
./build/release/apps/pipeline data/raw/itch/AAPL.itch --capacity 4096
```

### Benchmarks

```sh
./build/release/bench/engine_bench      # throughput: replay streams and synthetic stress (Google Benchmark)
./build/release/bench/latency_bench     # per-message and queue latency percentiles (Release only)
./build/release/bench/pipeline_bench    # two-thread pipeline vs single thread
```

### Python

```sh
python3 -m venv .venv && .venv/bin/python -m pip install -r python/requirements.txt
cmake --preset python && cmake --build --preset python && ctest --preset python
export PYTHONPATH=$PWD/build/python/python:$PWD/python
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
```

- **`lob.ItchReplay`** replays a historical day with the message loop in C++. `run_until(ts)` hands control back to Python at a time of day, and `submit(msg)` places strategy orders that rest alongside the replayed flow.
- **An exception in a callback** is raised only after the engine has finished the message, and calling the engine from inside a callback raises `RuntimeError`.
- **The backtest:**

  ```sh
  .venv/bin/python python/examples/backtest_day.py data/raw/itch/AAPL.itch                # one run, full metrics
  .venv/bin/python python/experiments/run_experiments.py data/raw/itch/AAPL.itch --out results   # all experiments and plots
  ```

## Benchmarks

Apple M2 laptop (8 cores, 16 GB), Apple Clang 17, `-O3 -mcpu=native`. Data: the Nasdaq ITCH sample day for AAPL (1.67M ITCH messages, 1.78M engine messages). Throughput is the median of repeated runs; latency is measured per message with a 42 ns clock.

| Configuration | Throughput | p50 | p99 | p99.9 |
|---|---:|---:|---:|---:|
| **Engine, AAPL replay (reconstruction stream)** | **21.1M msg/s** (47 ns/msg) | **42 ns** | 125–167 ns | 209–419 ns |
| Engine, AAPL replay (matching stream) | 21.1M msg/s (47 ns/msg) | 42 ns | 125–167 ns | 209–503 ns |
| End to end: decode + map + match, one thread | 12.0M ITCH msg/s | | | |
| End to end: two-thread pipeline | 16.0M ITCH msg/s | | | |
| Queue handoff push → pop, paced 1M msg/s (spin, then yield) | | 125 ns | 5–16 µs | 0.4–1.2 ms |
| Queue handoff push → pop, paced 1M msg/s (pure spin) | | 83 ns | 209–251 ns | ~25 µs |

Ranges are the spread over repeated runs. The two queue-handoff rows were measured in M4.6, before the node pool (push → pop latency doesn't include matching).

- **Profile-driven optimisation.** Instruments showed ~49% of engine time in `malloc`/`free`: every resting order was two heap nodes. A per-book node pool made the engine ~2× faster on the real day (93 → 47 ns per message, interleaved before/after), up to 6× on cancel- and sweep-heavy load, and halved p50 latency (83 → 42 ns).
- **Pipeline.** 1.33× faster than one thread end to end; matching is the bottleneck. When the queue is saturated, latency follows Little's law (queue depth × service time).
- **Latency tails at low load come from the back-off policy:** pure spinning cuts the handoff p99 to ~230 ns, at the cost of a busy core.

Full tables, method and caveats (thermal drift on a fanless laptop, clock resolution): [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

## Backtest results

A two-sided market maker (quotes around a reservation price skewed by inventory, hard inventory limits), backtested on the AAPL day. Its quotes rest in the engine next to the replayed flow, so fills come from real price-time priority ([docs/BACKTEST.md](docs/BACKTEST.md)):

![Where the P&L comes from](results/pnl_decomposition.png)

- **It lost money at every setting tried:** about −$7.8k at a 1¢ half-spread (732k shares traded), shrinking to −$153 at 5¢.
- **It earned the spread but was adversely selected.** Each fill was +0.5¢ per share better than the mid just before it, but one second later the mid had moved ~1.15¢ against it, so inventory losses exceeded spread capture.
- **Spread width is the main lever, mostly through volume.** The inventory limit, skew and requote speed are second-order.
- **60% of the loss came in two hours:** after the open, and after the 14:00 FOMC announcement on a post-earnings day. This is one day, in-sample: it describes that day, not expected performance.

## Design decisions

Each decision, its alternatives and the trade-off are in [docs/DESIGN.md](docs/DESIGN.md):

- **Prices are integer ticks**, `OrderMsg` is a fixed-size trivially copyable struct, and the engine reports through an `EventSink` ([M1.2](docs/DESIGN.md#m12-core-types-and-the-eventsink-interface)).
- **Book structure:** a `std::map` of price levels (bids descending), a FIFO list per level, and an ID index for O(1) cancel ([M1.4](docs/DESIGN.md#m14-orderbook-sorted-levels-plus-an-order-id-index), [M1.7](docs/DESIGN.md#m17-o1-cancel-and-id-rejects)).
- **Correctness:** a naive reference engine plus seeded differential testing ([M2.1](docs/DESIGN.md#m21-naive-reference-implementation), [M2.2](docs/DESIGN.md#m22-randomised-differential-test)) and an invariant checker ([M2.3](docs/DESIGN.md#m23-invariant-checker)).
- **Data:** Nasdaq ITCH instead of LOBSTER, with no real bytes committed ([M3.1](docs/DESIGN.md#m31-dataset-from-lobster-to-nasdaq-totalview-itch-50)). Two replay modes, with priority exceptions separated from violations ([M3.3](docs/DESIGN.md#m33-replay-modes-reconstruction-and-matching), [M3.4](docs/DESIGN.md#m34-replay-validation-and-the-mismatch-report)).
- **Queue:** SPSC ring with monotonic indices, release/acquire pairs and cached opposite indices ([M4.3](docs/DESIGN.md#m43-spsc-lock-free-queue)). Book-free ITCH mapping on the intake thread ([M4.5](docs/DESIGN.md#m45-two-thread-pipeline)).
- **Performance:** a log-linear latency histogram ([M4.2](docs/DESIGN.md#m42-latency-harness-and-histogram)), profiling and experiments before changing code ([M4.7](docs/DESIGN.md#m47-profiling-method)), and the pool allocator ([M4.8](docs/DESIGN.md#m48-pooled-order-book-nodes)).
- **Python:** callbacks that can't corrupt the book, and a replay loop in C++ steered from Python ([M5.1](docs/DESIGN.md#m51-pybind11-module-lob), [M5.2](docs/DESIGN.md#m52-driving-the-replay-from-python)). A queue-aware, no-impact fill model ([M5.4](docs/DESIGN.md#m54-fill-model-strategy-orders-in-the-replays-engine)) and exact markouts ([M5.5](docs/DESIGN.md#m55-backtest-metrics)).

## Data

Historical data is a public Nasdaq TotalView-ITCH 5.0 sample day from `emi.nasdaq.com` (4.8 GB compressed). `data/fetch_itch_sample.sh AAPL` downloads it, verifies its size and SHA-256, and extracts one symbol. Raw data is **not redistributed**: no real ITCH bytes are committed, the test fixtures are hand-written in ITCH format by `data/fixtures/itch/make_fixtures.py`, and only aggregate results (counts, benchmarks, backtest statistics and plots) are published. See [data/README.md](data/README.md).

## Limitations and what I'd add next

Limitations:
- **One instrument per engine.** The replay follows one symbol; there's no routing across symbols.
- **No order modify.** A price or size change is cancel-and-replace (losing priority); only size *reductions* keep queue position.
- **No self-trade prevention.** An order can trade against a resting order from the same participant.
- **Market orders sweep the whole opposite side,** with no price collar or maximum sweep depth.
- **No network gateway or persistence.** Input comes from files and Python; there's no FIX or binary order entry, and no journal or snapshot recovery.
- **The backtest covers one stock on one day, in-sample,** with a no-market-impact, zero-latency fill model on Nasdaq's book only (see [docs/BACKTEST.md](docs/BACKTEST.md#limitations-of-these-results)).

What I'd add next:
- **Engine:**
  - multiple symbols (one book per instrument, routed by symbol)
  - an amend message
  - self-trade prevention
  - market-order collars
- **Performance:**
  - an intrusive order list with an open-addressing ID index (the remaining node-chasing and the hash's division)
  - a flat tick-indexed price array for adds across many levels
  - batched `head_` publication in the queue
  - a busy-poll option for a pinned matching core (on Linux, `pthread_setaffinity_np` and isolated cores; macOS only allows a performance-core hint)
- **Replay:** rank queues by ITCH reference number (Nasdaq entry time), which explains 99.79% of AAPL executions against 98.76% today.
- **Backtest:**
  - order-book imbalance or microprice in the reservation price
  - event-aware quoting around the open and scheduled announcements
  - maker rebates and a latency model
  - evaluation across many days and symbols, out of sample
- **Testing:** coverage-guided fuzzing (libFuzzer) of the engine against the reference implementation.
- **Infrastructure:** a network gateway (FIX or a binary protocol), and a persistence journal with snapshot recovery.
