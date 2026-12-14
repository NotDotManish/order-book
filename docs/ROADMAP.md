# Roadmap

Progress is tracked by milestone only.

## M1: Simple engine (v0.1.0)
- [x] M1.1 Repo skeleton: CMake (C++20), presets, folder layout, `.gitignore`, `.clang-format`, README stub, empty ROADMAP/DESIGN docs
- [x] M1.2 Core types: `Side`, `MsgType`, `OrderMsg`, `Trade`, `EventSink` interface
- [x] M1.3 `PriceLevel`: FIFO queue of resting orders plus aggregate volume
- [x] M1.4 `OrderBook`: bids/asks as `std::map` (bids descending), order-ID → location index, add resting limit order, best bid/ask, depth query
- [x] M1.5 Limit order matching: price-time priority, partial fills, multi-level sweep, remainder rests
- [x] M1.6 Market orders: sweep until filled or book empty; unfilled remainder is cancelled (never rests)
- [x] M1.7 O(1) cancel via the ID index; clean rejects for unknown or duplicate IDs
- [x] M1.8 `csv_driver` app: reads orders from CSV, prints trades and top of book
- [x] M1.9 GoogleTest set up, with unit tests for M1.3–M1.7

**Done when:** hand-written order files produce the correct trades and all tests pass.

## M2: Correctness (v0.2.0)
- [x] M2.1 Naive reference implementation (vectors and linear scans, obviously correct)
- [x] M2.2 Randomised differential test: seeded random order streams; trades and book state must match the reference exactly
- [x] M2.3 Invariant checker: book never crossed after matching, quantity conservation, FIFO within each level, index consistent with book
- [x] M2.4 Edge cases: cancel a partly filled order, unknown ID, duplicate ID, zero/negative quantity, market order into an empty book

**Done when:** millions of random messages run with zero mismatches, and the tests pass under ASan.

## M3: Historical replay (v0.3.0)
> Dataset switched from LOBSTER to Nasdaq TotalView-ITCH 5.0 (see `data/README.md` and DESIGN M3.1).

- [x] M3.1 Dataset: Nasdaq ITCH 5.0 sample day; download steps in `data/README.md`; framing reader and `itch_extract`; hand-written ITCH fixture (no real bytes committed)
- [x] M3.2 ITCH message decoder into `OrderMsg` (add, execute, partial cancel, delete, replace)
- [x] M3.3 Replay mapping: reconstruction mode and matching mode; document any unresolvable orders
- [x] M3.4 Validation: invariants after every message, references resolve, matching-mode trades equal feed executions; mismatch report
- [x] M3.5 `replay_cli` app with stats: messages per type, trades, mismatches, final book
- [x] M3.6 Tests on the committed hand-written ITCH fixture

**Done when:** a full sample day for one symbol replays in both modes with zero invariant violations and matching-mode trades equal to feed executions (known exceptions documented).

## M4: Performance and the lock-free queue (v0.4.0)
- [x] M4.1 Google Benchmark: single-threaded throughput baseline on replay data plus synthetic stress
- [x] M4.2 Latency harness: warm-up, per-message latency, p50/p99/p99.9 from a histogram; Release only
- [x] M4.3 SPSC ring buffer: power-of-two capacity, head/tail on separate cache lines, acquire/release, `try_push`/`try_pop`
- [x] M4.4 Queue tests: single-thread semantics, wrap-around, full/empty, two-thread stress under TSan
- [x] M4.5 Two-thread pipeline app: intake thread → queue → matching thread; back-pressure (spin, then yield)
- [x] M4.6 End-to-end benchmark: pipeline vs single-threaded; queue latency (push → processed)
- [x] M4.7 Profile with Instruments or perf; identify the hot spot with evidence
- [x] M4.8 One profile-driven optimisation; before/after recorded in `docs/BENCHMARKS.md`

**Done when:** `docs/BENCHMARKS.md` has a clean before/after table and every number can be explained.

## M5: Python and the market-making backtest (v0.5.0)
- [x] M5.1 pybind11 module `lob` (CMake option): engine, submit/cancel, book queries, trade/fill callbacks
- [x] M5.2 Drive the historical replay from Python
- [x] M5.3 Market-making strategy: spread around mid, inventory skew, hard inventory limits
- [x] M5.4 Fill model: strategy orders rest in our engine alongside replayed flow; separate ID range; assumptions documented
- [x] M5.5 Metrics: realised/unrealised P&L, inventory path, max |inventory|, fill counts, markouts (+1s/+10s/+60s)
- [x] M5.6 Experiments: grid over spread width and inventory limit; plots in `results/`
- [x] M5.7 `docs/BACKTEST.md`: setup, assumptions, results, why it made or lost money, limitations

**Done when:** a plot plus a short write-up explains the strategy's profitability and inventory risk.

## M6: Polish (v1.0.0)
- [x] M6.1 README finalised
- [x] M6.2 clang-format across the repo; dead code removed; consistent naming; warning-free build
- [x] M6.3 Optional: GitHub Actions build + test (debug + tsan)
