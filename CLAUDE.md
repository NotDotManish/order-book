# Project brief: Low-Latency Limit Order Book and Matching Engine

You are helping me build this project one sub-milestone at a time. Read this whole file at the start of every session, check `docs/ROADMAP.md` for progress, and continue from the first unchecked sub-milestone unless I say otherwise.

---

## 1. What the finished project must do

The finished project must match this description exactly, so stay inside this scope:

- C++20, CMake, GoogleTest, Google Benchmark, pybind11, Python
- A matching engine with **price-time priority** for **limit, market and cancel** orders
- Driven by **replayed historical exchange data**
- Order intake **decoupled from matching with a lock-free queue**
- **Benchmarked and profiled** to optimise throughput and latency
- Exposed to **Python** to **backtest a market-making strategy** and analyse its **profitability and inventory risk**

Anything beyond this goes in the README's "What I'd add next" section, not in the code, unless I ask for it.

---

## 2. How we work together

1. **One sub-milestone at a time.** Before coding, give me a short plan: files you'll touch, data structures, the complexity of key operations, and anything you're unsure about.
2. **After each sub-milestone:**
   - build it, and run all tests (and benchmarks if relevant)
   - update `docs/ROADMAP.md` (tick the sub-milestone) and, when a whole milestone is finished, the README checklist
   - add the design decision to `docs/DESIGN.md`: what you chose, the alternatives, and the trade-off
   - add 2–3 likely interview questions about this part, with model answers, to `notes/interview-prep.md` (gitignored, private)
   - give me a one-line suggested commit message (imperative mood, 72 characters or fewer, e.g. `Add O(1) cancel via order-ID index`)
   - **then stop and wait for me.**
3. **Git is mine.** Never run `git commit`, `git push`, `git tag`, `git rebase`, or change git config. I handle all git operations. You may run `git status` and `git diff` to check the working tree.
4. **Explain as you go.** For the important pieces (matching loop, cancel, the replay mapping, the lock-free queue's memory ordering, the backtest fill model), explain the idea in plain words in chat, not just in code. I need to be able to defend every line in a technical interview.
5. **Quiz me at the end of each milestone.** Ask me 3 questions an interviewer would ask about that milestone, wait for my answers, then correct or deepen them.
6. **Ask before adding any dependency** not listed in section 5.
7. **Don't overbuild.** If something seems worth adding, suggest it; don't implement it unprompted.

---

## 3. No dates anywhere: milestone-based tracking only

Progress is tracked **only by milestone**. Never put calendar dates, times or "last updated" notes anywhere in the repository.

- **Docs:** README, ROADMAP, DESIGN, BENCHMARKS and BACKTEST track progress with milestone checklists (M1–M6), never dates. No changelog with dates.
- **Versions:** follow milestones. Set `project(... VERSION x.y.z)` in CMake. M1 = 0.1.0, M2 = 0.2.0, M3 = 0.3.0, M4 = 0.4.0, M5 = 0.5.0, M6 = 1.0.0.
- **Code:** no dates in comments or file headers. No author/date header blocks.
- **Benchmark output:** Google Benchmark's JSON/console context includes the run date and host. Write raw output only to `results/raw/` (gitignored). Put cleaned summary tables (throughput, p50/p99/p99.9) in `docs/BENCHMARKS.md` and the README, with no run timestamps.
- **Plots and generated files:** name them by experiment (e.g. `spread_vs_pnl.png`, `inventory_path.png`), never by run time. No timestamps in plot titles, legends or logs that get committed.
- **LICENSE:** if added, omit the year from the copyright line.
- **Exception:** historical market data carries its own trading dates (e.g. in Nasdaq ITCH filenames). That's fine, because it describes the market data, not the project. Refer to datasets by exchange and ticker (e.g. "Nasdaq ITCH sample day, AAPL").
- Monotonic clock values used for **latency measurement** (nanosecond durations) are fine. They're durations, not dates.

---

## 4. Architecture

```
            ┌────────────────────── intake thread ──────────────────────┐
 data  ───► │ Source: CSV file │ ITCH replay  │ synthetic generator     │
            │        └──► Parser ──► OrderMsg (fixed-size, POD)          │
            └──────────────────────────────┬────────────────────────────┘
                                           │  SPSC lock-free ring buffer (M4)
            ┌──────────────────────────────▼──────── matching thread ───┐
            │ MatchingEngine::process(const OrderMsg&)                  │
            │        └──► OrderBook (price levels + FIFO + ID index)     │
            │        └──► EventSink callbacks: trade / accept / cancel / │
            │             reject / top-of-book update                    │
            └──────────────────────────────┬────────────────────────────┘
                                           ▼
          trade log · book snapshots · metrics · Python bridge (M5)
```

**Design rules (decide these up front so later milestones never force a rewrite):**

- The engine is **single-threaded and does no I/O**. It takes one `OrderMsg` at a time and reports everything through an `EventSink`. Threads, queues, parsers and Python all live *around* the engine.
- `OrderMsg` is a **fixed-size, trivially copyable struct**: order ID, side, message type, price in ticks, quantity, plus a source event-time field if the data has one. Add `static_assert(std::is_trivially_copyable_v<OrderMsg>)`.
- **Prices are integer ticks** (`int64_t`), quantities are integers. No floating point anywhere in the engine.
- **Order IDs come from the source** (feed or file). The engine rejects duplicates and unknown-ID cancels cleanly, without crashing.
- The `EventSink` is an interface with implementations for logging, test recording, metrics and the Python bridge. In M4, consider replacing virtual dispatch with a template parameter if profiling shows it matters.
- Deterministic: all random generators take explicit seeds; the same input gives the same output.
- Namespace: `lob`.

**Repository layout:**

```
CMakeLists.txt
CMakePresets.json          # debug, release, tsan, asan
include/lob/               # public headers (types, price_level, order_book, matching_engine, event_sink, spsc_queue, parsers)
src/                       # implementations
apps/                      # csv_driver, replay_cli, pipeline (two-thread)
tests/                     # GoogleTest
bench/                     # Google Benchmark + latency harness
python/                    # pybind11 bindings + lob_backtest package
data/                      # README with download steps; tiny committed fixtures in data/fixtures/
docs/                      # ROADMAP.md, DESIGN.md, BENCHMARKS.md, BACKTEST.md
results/                   # committed summary plots/tables; results/raw/ gitignored
notes/                     # private, gitignored
README.md
.clang-format
.gitignore                 # build/, results/raw/, data/raw/, notes/, .venv/, __pycache__/
```

---

## 5. Tooling and conventions

- **Compiler:** C++20. Must build with Apple Clang on macOS (Apple Silicon) and with Clang or GCC on Linux.
- **Warnings:** `-Wall -Wextra -Wpedantic`. Release builds use `-O3` plus a native-CPU flag (`-mcpu=native` on Apple Silicon, `-march=native` on x86).
- **Dependencies** via CMake `FetchContent` (no system installs): GoogleTest, Google Benchmark (testing off), pybind11.
- **Python:** a `.venv` with numpy, pandas, matplotlib. Nothing else without asking.
- **Formatting:** `.clang-format` (LLVM-based); run it before suggesting a commit.
- **Sanitizers:** `asan` and `tsan` presets. Every M4 concurrency test must pass under ThreadSanitizer.
- **Cache-line size:** use a project constant (128 bytes on Apple Silicon, 64 on x86). Don't rely on `std::hardware_destructive_interference_size`.
- **Profiling:** Instruments (Time Profiler / `xctrace`) on macOS; `perf` on Linux.

---

## 6. Milestones and sub-milestones

Keep `docs/ROADMAP.md` as a checklist mirroring this section. The README shows the milestone-level checklist.

### M1: Simple engine (v0.1.0)
- [ ] M1.1 Repo skeleton: CMake (C++20), presets, folder layout, `.gitignore`, `.clang-format`, README stub, empty ROADMAP/DESIGN docs
- [ ] M1.2 Core types: `Side`, `MsgType`, `OrderMsg`, `Trade`, `EventSink` interface
- [ ] M1.3 `PriceLevel`: FIFO queue of resting orders plus aggregate volume
- [ ] M1.4 `OrderBook`: bids/asks as `std::map` (bids descending), order-ID → location index, add resting limit order, best bid/ask, depth query
- [ ] M1.5 Limit order matching: price-time priority, partial fills, multi-level sweep, remainder rests
- [ ] M1.6 Market orders: sweep until filled or book empty; unfilled remainder is cancelled (never rests)
- [ ] M1.7 O(1) cancel via the ID index; clean rejects for unknown or duplicate IDs
- [ ] M1.8 `csv_driver` app: reads orders from CSV, prints trades and top of book
- [ ] M1.9 GoogleTest set up, with unit tests for M1.3–M1.7

**Done when:** hand-written order files produce the correct trades and all tests pass.

### M2: Correctness (v0.2.0)
- [ ] M2.1 Naive reference implementation (vectors and linear scans, obviously correct)
- [ ] M2.2 Randomised differential test: seeded random order streams; trades and book state must match the reference exactly
- [ ] M2.3 Invariant checker: book never crossed after matching, quantity conservation, FIFO within each level, index consistent with book
- [ ] M2.4 Edge cases: cancel a partly filled order, unknown ID, duplicate ID, zero/negative quantity, market order into an empty book

**Done when:** millions of random messages run with zero mismatches, and the tests pass under ASan.

### M3: Historical replay (v0.3.0)

> Dataset switched from LOBSTER to **Nasdaq TotalView-ITCH 5.0** during M3.1: LOBSTER's free sample is no longer downloadable and its current terms forbid committing slices or publishing derived results. ITCH sample days are public at `emi.nasdaq.com/ITCH/`, but redistribution is unclear, so **no real ITCH bytes are committed**; fixtures are hand-written in ITCH format. Aggregate results (benchmarks, backtest statistics and plots) may be published. See `data/README.md`.

- [ ] M3.1 Dataset: Nasdaq ITCH 5.0 sample day, download steps in `data/README.md`, binary framing reader, `itch_extract` (one symbol), hand-written ITCH fixture generated by a committed script. Raw data is gitignored.
- [ ] M3.2 ITCH message decoder into `OrderMsg`: A/F add, E/C execution, X partial cancel, D delete, U replace (cancel + new order, loses priority); P/Q/B and administrative messages have no book effect.
- [ ] M3.3 Replay mapping: implement two modes and explain the difference to me:
  - **Reconstruction mode:** apply feed events directly to the book. This is the validation baseline.
  - **Matching mode:** convert visible executions (E, C) into incoming aggressive orders on the opposite side, so *our engine* generates the trades. Check that the engine's trades match the feed's executions.
  - ITCH days start from an empty book (start-of-messages event), so no seeding is needed; document any orders that still cannot be resolved.
- [ ] M3.4 Validation (ITCH has no snapshot files): book invariants after every message, every reference resolves with enough shares, and matching-mode trades equal feed executions; mismatch report
- [ ] M3.5 `replay_cli` app with stats: messages processed per type, trades, mismatches, final book
- [ ] M3.6 Tests on the committed hand-written fixture

**Done when:** a full sample day for one symbol replays in both modes, with zero invariant violations and matching-mode trades equal to the feed's executions (any known, documented exceptions listed).

### M4: Performance and the lock-free queue (v0.4.0)
- [ ] M4.1 Google Benchmark: single-threaded throughput baseline on replay data plus synthetic stress (deep book, many cancels, aggressive sweeps)
- [ ] M4.2 Latency harness: warm-up, per-message latency, p50/p99/p99.9 from a histogram; Release build only
- [ ] M4.3 SPSC ring buffer: power-of-two capacity, head/tail atomics on separate cache lines, acquire/release ordering, `try_push`/`try_pop`, no locks. Explain why each memory order is correct.
- [ ] M4.4 Queue tests: single-thread semantics, wrap-around, full/empty, plus a two-thread stress test that must pass under TSan
- [ ] M4.5 Two-thread pipeline app: intake thread (parse + push) → queue → matching thread; back-pressure when full (spin, then yield)
- [ ] M4.6 End-to-end benchmark: pipeline vs single-threaded; queue latency (push → processed)
- [ ] M4.7 Profile with Instruments or perf; identify the hot spot and show me the evidence
- [ ] M4.8 One optimisation chosen from the profile (e.g. flat price-level array indexed by tick, or an order object pool / intrusive list). Re-measure and record before/after in `docs/BENCHMARKS.md`.

**Done when:** `docs/BENCHMARKS.md` has a clean before/after table and I can explain every number.

### M5: Python and the market-making backtest (v0.5.0)
- [ ] M5.1 pybind11 module `lob` built via CMake option: create engine, submit/cancel, book queries, trade/fill callbacks into Python
- [ ] M5.2 Drive the historical replay from Python through the bindings
- [ ] M5.3 Market-making strategy: quotes around mid with a configurable spread, inventory skew (reservation price shifted by inventory), hard inventory limits
- [ ] M5.4 Fill model: strategy orders rest in *our engine* alongside replayed flow (matching mode), so fills come from real price-time priority. Separate ID range for strategy orders. Document the assumptions (no market impact on later historical flow, etc.).
- [ ] M5.5 Metrics: realised and unrealised P&L, inventory over time, max |inventory|, fill counts, and markouts after each fill (+1s/+10s/+60s) as the adverse-selection measure
- [ ] M5.6 Experiments: grid over spread width and inventory limit; plots saved to `results/` with experiment-based names
- [ ] M5.7 `docs/BACKTEST.md`: setup, assumptions, results, why the strategy made or lost money, limitations

**Done when:** a plot plus a short write-up explains the strategy's profitability and inventory risk.

### M6: Polish (v1.0.0)
- [ ] M6.1 README finalised (structure in section 7)
- [ ] M6.2 Run clang-format across the repo; remove dead code; consistent naming; build has no warnings
- [ ] M6.3 Optional: GitHub Actions workflow to build and test (debug + tsan) on push

---

## 7. README structure

1. **Title and two-line overview**
2. **Features**, matching section 1
3. **Architecture**: the diagram from section 4, simplified
4. **Milestones**: checklist M1–M6 with ✓ (milestone-based progress only; link to `docs/ROADMAP.md` for sub-milestones)
5. **Build and run**: presets, running the tests, `csv_driver`, `replay_cli`, the pipeline, Python setup
6. **Benchmarks**: summary table (configuration, throughput, p50, p99, p99.9) and a generic hardware description
7. **Backtest results**: key plot plus 3–4 bullet findings (link to `docs/BACKTEST.md`)
8. **Design decisions**: short bullets linking to `docs/DESIGN.md`
9. **Data**: source, how to download, note that raw data isn't redistributed
10. **Limitations and what I'd add next**: e.g. order modify, a network gateway/FIX, persistence, multiple symbols, thread pinning

Remember section 3: no dates anywhere.
