# Benchmarks

Progress: M4.1 single-threaded throughput baseline ✓ · M4.2 latency percentiles ✓ · M4.6 pipeline vs single-threaded ✓ · M4.7 profile ✓ · M4.8 before/after optimisation ✓

## Setup

- **Hardware:** Apple M2 laptop (8 cores, 16 GB), normal desktop load (no isolation or core pinning).
- **Build:** `release` preset: Apple Clang 17, `-O3 -mcpu=native`.
- **Harness:** Google Benchmark 1.9.1, `bench/engine_bench.cpp`. Median of 5 repetitions; run-to-run CV is ≤ 5% on CPU time for every row.
- **Method:** each benchmark replays a pre-built `std::vector<OrderMsg>` into a fresh `MatchingEngine` with a no-op `EventSink`. Building messages, pre-filling the book and destroying the engine are excluded from timing. Each timed batch is ≥ 10⁵ messages.
- **Data:** Nasdaq ITCH sample day, AAPL (1,668,782 ITCH messages → 1,779,560 engine messages). Not committed; see [data/README.md](../data/README.md).

Reproduce:

```sh
cmake --preset release && cmake --build --preset release
./build/release/bench/engine_bench --benchmark_repetitions=5 --benchmark_report_aggregates_only=true \
    --benchmark_out=results/raw/engine_bench.json --benchmark_out_format=json
```

Raw JSON (which records the host and run time) goes to `results/raw/`, which is gitignored.

## M4.1 Single-threaded throughput baseline

The M3 engine as it stands: `std::map` price levels, `std::list` FIFO per level, `std::unordered_map` ID index, virtual `EventSink`.

| Workload | Messages | ns / message | Throughput |
|---|---:|---:|---:|
| **Replay, AAPL day: engine only, reconstruction stream** | 1,779,560 | 93 | 10.7 M msg/s |
| **Replay, AAPL day: engine only, matching stream** | 1,779,560 | 94 | 10.6 M msg/s |
| Replay, AAPL day: full replay layer (decode + map + engine), per ITCH message | 1,668,782 | 118 | 8.5 M msg/s |
| Random mix (differential-test stream; ≤ 200 live orders, 0.4 trades per message) | 1,000,000 | 70 | 14.2 M msg/s |
| Adds, book grows to 100k orders, 1 level per side | 100,000 | 53 | 19.0 M msg/s |
| Adds, 100 levels per side | 100,000 | 80 | 12.4 M msg/s |
| Adds, 10,000 levels per side | 100,000 | 152 | 6.6 M msg/s |
| Cancels, 100k resting orders in random order | 100,000 | 156 | 6.4 M msg/s |
| Market orders sweeping 1 level each | 100,000 | 131 | 7.7 M trades/s |
| Market orders sweeping 10 levels each | 10,000 | 1,231 | 8.1 M trades/s |
| Market orders sweeping 100 levels each | 1,000 | 12,167 | 8.2 M trades/s |

What the numbers say:

- **A real day costs ~93 ns per message in the engine**: a full AAPL day is matched in about 0.17 s. Matching mode costs the same as reconstruction; the extra work (turning executions into market orders) is only 5% of messages.
- **Adds slow down with price levels, as the `std::map` predicts.** 53 → 80 → 152 ns going from 1 to 100 to 10,000 levels: each new level is a tree insert, and more levels mean deeper, cache-missing pointer chases. At 1 level the 53 ns is mostly the two heap allocations (list node, hash node) and the hash insert.
- **Cancels cost ~156 ns, not the few ns "O(1)" suggests.** In random order each cancel touches a hash bucket, a list node and often a map node that are not in cache (100k orders is several MB of nodes, more than the caches hold). The cost is memory latency, not algorithmic.
- **Each fill costs ~120–130 ns whatever the sweep size**: the trade event, unlinking and freeing the list node, erasing the index entry and the emptied level. The market order's own overhead is negligible at 10+ levels.
- **The replay layer adds ~18 ns per ITCH message** on top of the engine (decoding, symbol filter, mapping, O(1) cross check). `replay_cli` itself is slower (≈ 0.8 s per mode on the same day): the difference is file reading and the periodic full book checks, to be confirmed by the M4.7 profile.

Every workload in this table allocates on each add and frees on each removal, and chases pointers through three node-based containers. That is the expected target for M4.7 and M4.8.

## M4.2 Per-message latency

`bench/latency_bench.cpp` times every message on its own (`t0 = now(); process(m); t1 = now()`), records the durations in a log-linear histogram (`include/lob/latency_histogram.hpp`), and reports percentiles. Per workload: one untimed warm-up pass, then 5 timed passes, each on a fresh engine. The thread asks macOS for a performance core (QoS user-interactive); there is no hard pinning on macOS.

```sh
./build/release/bench/latency_bench            # Release only; refuses to run otherwise
```

**Clock.** `steady_clock` on Apple Silicon ticks at 24 MHz: **41.7 ns resolution**, ~16 ns per read. An empty timed region reads 0 ns at p50 and 42 ns at p99. So every value below is a multiple of ~42 ns, p50 can only say "2 ticks", and percentiles are within one tick (plus at most 1.6% histogram bucket width). The tails (hundreds of ns and up) are resolved well. On x86 Linux the same code gets ~1 ns resolution from the TSC.

Same engine as the M4.1 baseline. Three runs; single values were the same in all three, ranges show the spread:

| Workload | Messages timed | Mean | p50 | p90 | p99 | p99.9 | p99.99 |
|---|---:|---:|---:|---:|---:|---:|---:|
| **AAPL day, reconstruction stream** | 8.9M (5 × 1.78M) | 90–92 ns | 83 ns | 125 ns | 209–251 ns | 335–503 ns | 1.4–3.6 µs |
| **AAPL day, matching stream** | 8.9M | 94–98 ns | 83 ns | 125 ns | 251 ns | 543–583 ns | 1.9–4.0 µs |
| Random mix | 5M | 66–70 ns | 42 ns | 125 ns | 335–375 ns | 1.7 µs | 3.2–3.4 µs |

By message type (AAPL reconstruction, one run): limit adds p50 84 / p99 251 / p99.9 375 ns; cancels 83 / 167 / 291 ns; partial cancels 83 / 167 / 251 ns.

What the numbers say:

- **The mean agrees with the throughput benchmark.** 90 ns per message from the histogram against 93 ns from M4.1's untimed loop; per-message timing does not distort the average. The wall time per message *with* timing is ~112 ns: the ~20 ns difference is the two clock reads.
- **The typical message is 2–3 ticks (83–125 ns), the 99th percentile about 2.5× that.** Adds are the slowest type (they allocate and may create a price level); cancels and partial cancels are the cheapest.
- **p99.9 and beyond are noisy and not about the matching logic.** p99.99 moves between 1.4 and 4.5 µs between identical runs. Candidates: a heap allocation that has to get fresh memory, an `unordered_map` rehash (it rehashes every resting order at once when the index grows past its load factor), and OS interrupts. The M4.7 profile should tell these apart.
- **Max (0.2–16 ms across runs) is the OS, not the engine**: a thread pre-empted mid-message. It is printed by the tool but not reported as a result.
- **The random mix has a lower p50 but a fatter tail** than the real day: its book is tiny (≤ 200 orders, so everything is in cache), but 0.4 trades per message and frequent multi-level crosses make the slow cases slower.

## M4.6 Pipeline vs single-threaded

`bench/pipeline_bench.cpp` (Google Benchmark, wall time, median of 5) and `latency_bench --section queue`. Both threads ask for performance cores (QoS user-interactive; a hint, not pinning). The AAPL day is held in memory, so no disk I/O is timed.

### Throughput

| Configuration | Time for the day | ns / message | Throughput | CV |
|---|---:|---:|---:|---:|
| **End to end, single thread** (decode + map + match) | 235 ms | 141 | 7.1 M ITCH msg/s | 0.5% |
| **End to end, pipeline**, queue 64 / 1k / 4k / 64k | 201–213 ms | 121–128 | 7.8–8.3 M ITCH msg/s | 1–15% |
| Pre-mapped messages, single thread (match only) | 165 ms | 93 | 10.8 M msg/s | 0.7% |
| Pre-mapped messages, pipeline, queue 64 / 4k | 203–220 ms | 114–124 | 8.1–8.7 M msg/s | 7–14% |

End-to-end rows count ITCH messages (1,668,782); pre-mapped rows count engine messages (1,779,560).

- **The pipeline is 1.10–1.17× faster end to end.** That is about the ceiling: matching is ~93 ns of the ~141 ns per message, so moving decode and map to another thread can at best reach the matching-only time (Amdahl). The queue was full on ~45–50% of pushes: the matching thread is the bottleneck, and the intake waits.
- **The handoff itself costs the matching thread ~20–30 ns per message.** With pre-mapped messages (intake does nothing but push) the pipeline is *slower* than calling the engine directly: 114–124 ns against 93. Popping means pulling each message's cache line from the other core, and with the queue full on ~75% of pushes, the producer keeps re-reading the consumer's `head_` line, so that line likely moves between the cores on almost every pop. That is a hypothesis for the M4.7 profile; batching the `head_` update is the standard fix.
- **Single-threaded end to end is 141 ns here against 118 ns through `Replayer` (M4.1).** The book-free `OrderMapper` keeps its own hash index of live orders, so most messages pay an extra hash operation: the price of not sharing the book across threads.
- **Capacity hardly changes throughput.** With a producer faster than the consumer, the queue is always full whatever its size. The two-thread rows also vary more between runs (CV up to 15%) than the single-thread ones, because thread placement varies.

### Queue latency: push → processed

Each message is stamped when the intake thread emits it; the matching thread records push → pop (the handoff plus any time queued) and push → processed. Pre-mapped AAPL stream, so the intake does only stamping and pushing. Clock resolution 42 ns. Two typical runs:

| Load | Queue | push→pop p50 | p99 | p99.9 | push→processed p50 | p99 |
|---|---:|---:|---:|---:|---:|---:|
| paced 1 M msg/s (~13% load) | 4096 | 125 ns | 5–16 µs | 0.4–1.2 ms | 209 ns | 5–17 µs |
| paced 5 M msg/s (~65% load) | 4096 | 83 ns | 22–25 µs | 124–170 µs | 167 ns | 22–25 µs |
| paced 8 M msg/s (over capacity) | 4096 | 520 µs | 650–680 µs | 0.74–0.77 ms | 520–532 µs | 650–680 µs |
| saturated | 64 | 8.1 µs | 10.6–11.5 µs | 18–26 µs | 8.1 µs | 10.8–11.6 µs |
| saturated | 4096 | 516 µs | 647 µs | 745–754 µs | 516 µs | 647 µs |
| saturated | 65536 | 8.3–8.4 ms | 9.3–9.8 ms | 9.3–9.9 ms | 8.3–8.4 ms | 9.3–9.8 ms |

- **An idle handoff is ~83–125 ns** (2–3 clock ticks) from push to pop, and ~170–210 ns to processed: one cross-core cache-line transfer for the slot, one for the tail index, and the message itself.
- **Saturated, latency is Little's law:** waiting time = queue depth × service time. At ~126 ns per message on the pipeline's matching thread: 64 → 8.1 µs, 4096 → 516 µs, 65536 → 8.3 ms, exactly as measured. A bigger queue buys burst absorption, not throughput, and costs latency once it fills. For latency the queue should be as small as the bursts allow.
- **The pipeline's consumer saturates at ~7.7–7.8 M msg/s** with this back-off, so the 8 M/s paced run overloads it and behaves like the saturated case.
- **Tails at low load come from the back-off policy, not the queue.** At 1 M msg/s the consumer is idle most of the time, gets past its 64 spins and calls `sched_yield`; a message arriving then waits for the OS round-trip. Experiment, with pure spinning instead (two runs):

| Load (queue 4096) | Back-off | push→pop p50 | p99 | p99.9 | Achieved |
|---|---|---:|---:|---:|---:|
| paced 1 M msg/s | spin 64, then yield (default) | 125 ns | 5–16 µs | 0.4–1.2 ms | 1.00 M/s |
| paced 1 M msg/s | spin only | 83 ns | 209–251 ns | 24–25 µs | 1.00 M/s |
| paced 5 M msg/s | spin only | 83 ns | 9–11 µs | 164–184 µs | 5.00 M/s |
| paced 8 M msg/s | spin only | 251 ns | 170–190 µs | 217–274 µs | 7.99 M/s |

Pure spinning cuts the low-load p99 from microseconds to ~230 ns and lets the consumer sustain 8 M msg/s, at the cost of a core at 100% even when idle. The default stays spin-then-yield; the choice is recorded in DESIGN.md.

- **One run in three was disturbed:** at 5 M msg/s (well within capacity) the queue was full 66% of the time and p50 was 557 µs, as if the matching thread ran much slower for that whole run (likely placed on an efficiency core; QoS is only a hint on macOS). It shows how a slower consumer turns directly into queueing delay. Excluded from the table above.

## M4.7 Profile

Instruments Time Profiler (`xctrace`, 1 ms sampling) on the `profile` preset (release flags plus `-g`; Apple's arm64 ABI keeps frame pointers, so stacks are complete), summarised with `bench/profile_summary.py`. Each hypothesis from M4.1–M4.6 was then tested with a targeted experiment rather than read off the profile alone.

```sh
cmake --preset profile && cmake --build --preset profile
xcrun xctrace record --template 'Time Profiler' --output results/raw/profiles/engine.trace \
    --launch -- build/profile/bench/engine_bench --benchmark_filter=BM_Replay_Engine/reconstruction --benchmark_min_time=15s
xcrun xctrace export --input results/raw/profiles/engine.trace \
    --xpath '/trace-toc/run[@number="1"]/data/table[@schema="time-profile"]' > results/raw/profiles/engine.xml
python3 bench/profile_summary.py results/raw/profiles/engine.xml "MatchingEngine::process" --children "MatchingEngine::process"
```

### The engine's hot spot: heap allocation

28,029 samples inside `MatchingEngine::process` on the AAPL replay stream:

| Where the time goes | Share of samples |
|---|---:|
| **`operator new` + `operator delete` (inclusive)** | **49%** |
| Self time inside `libsystem_malloc` alone | 42% |
| ID index (`unordered_map`): find, bucket modulo, emplace, erase | ~21% |
| Price levels (`std::map`): tree search and the price comparator | ~11% |
| Everything else, including the matching logic itself | ~10% |

The single biggest self-time entries are `tiny_malloc_from_free_list` (9.0%), the index's `find` (7.3%), the price map's `__find_equal` (6.9%), `tiny_free_no_lock` (6.3%) and `free_tiny` (6.2%). `__constrain_hash` (5.7%) is libc++ reducing the hash modulo a prime bucket count, which is an integer division.

**Why so much allocation:** counting `operator new`/`delete` on the AAPL stream gives **2.19 allocations per limit order and 2.16 frees per cancel** (1.76 per partial cancel, which only frees when the order is fully removed). Each resting order is two heap nodes: one `std::list` node in its price level and one `unordered_map` node in the ID index. A new price level adds a `std::map` node (the extra ~0.19). That is ~3.9M `malloc`/`free` calls for 1.78M messages, each also a likely cache miss on a scattered node.

### Hypotheses from earlier milestones

| Hypothesis | Experiment | Verdict |
|---|---|---|
| Allocation and node-chasing dominate the engine (M4.1) | Time Profiler + allocation count | **Confirmed**: ~49% in `new`/`delete`, ~32% in the two node-based containers |
| Index rehash causes the latency tail (M4.2) | Count rehashes and time each; rerun with the index pre-sized to 65,536, 3 runs | **Rejected as the tail driver.** 15 rehashes per day, median 1.4–3.9 µs, max ~180–188 µs every run: they are the largest single spikes but only 0.0008% of messages, far beyond p99.99. Pre-sizing removes them yet makes p99.9 slightly *worse* every run (333–666 ns vs 292 ns), probably because a 64k bucket array has worse locality while the book is small. Not worth changing |
| The pipeline's `head_` line ping-pongs between cores (M4.6) | Per-thread profile of the pre-mapped pipeline | **Not supported.** The consumer spends 92.5% of its samples in `process()` and only 0.3% in `try_pop`; the producer spends 52% in `sched_yield` (`swtch_pri`) and the rest retrying `try_push`. The consumer's extra cost shows up instead as `process()` self time rising from 3.2% to 8.9% of samples |
| A busy second core slows the engine (clock speed shared within the cluster) | Engine alone vs alongside a thread that spins / yields / reads an unshared atomic, 12 interleaved rounds | **Small: 2–3%.** Not the explanation for the pipeline's +20–34 ns per message |
| What remains for the pipeline | (inference) | The first thing `process()` does is read the message's type, and that message was just written by the other core, so its cache line must be fetched across cores; out-of-order execution charges that stall to the first instruction that uses the data (in `process()`), not to the copy in `try_pop`. This fits all the observations above, but confirming it directly needs cache-miss counters |
| `replay_cli` is ~4× slower per mode than the replay layer (M4.1) | Time Profiler on `replay_cli --mode reconstruction` | **Found: validation tooling, not the engine.** 75% of its samples are in `check_after`, mostly `new`/`delete` and string building: `check_book` builds a description string for every level and every resting order on every check, even though they are only used when a check fails |

**Measurement hazard found on the way.** This is a fanless laptop. After a few minutes of sustained load, the same single-threaded pass drifted from 92 to 140–180 ns/message, which made a first, block-ordered version of the co-busy experiment meaningless (the "alone" control run last was the slowest). The fix was to interleave conditions round by round and compare each run with the control from the same round, and to use Google Benchmark's `--benchmark_enable_random_interleaving` when comparing configurations. Under sustained load, CV rose to 10–14%. Earlier tables were taken from cool runs; M4.8 uses interleaved before/after runs.

`engine_bench` now also requests a performance core: 16% of its profiled samples had been on efficiency cores.

### Candidates for M4.8

1. **Pool-allocated order nodes** (recommended): a free-list pool for the per-order nodes, used as the allocator for the price-level list and the index. It targets the ~49% directly, keeps the containers and their tests, and adds no dependency. Expected: most of the `malloc`/`free` cost goes; node-chasing stays.
2. **Intrusive order list + open-addressing index**: orders live in a pool and are linked directly; the index is a flat, power-of-two table from ID to slot. Removes both allocations *and* the bucket modulo and most pointer chasing; a bigger rewrite of `PriceLevel` and `OrderBook`.
3. **Flat price-level array indexed by tick**: replaces the `std::map` (~11%). AAPL rests orders across a wide price range, so it needs a sliding window or a sparse fallback, and it attacks the smaller share.

## M4.8 Optimisation: pooled order-book nodes

**What changed.** All of the book's container nodes (the `std::list` node of each resting order, its `unordered_map` index entry, and each `std::map` price level) now come from a per-book `NodeArena` (`include/lob/node_pool.hpp`) through a standard `PoolAllocator`. The arena keeps one LIFO free list per 16-byte size class, carved from 64 KiB chunks: allocating and freeing a node is a few instructions, with no locks and no `malloc`. The containers, their algorithms, the public interface and all tests are unchanged. On the AAPL day the pool peaks at 4.5 MiB (≈ 110 bytes per resting order at the 42,774-order peak).

**How it was measured.** The baseline binaries were kept, and the before and after builds were run interleaved in A-B-B-A order (engine: 3 rounds, 6 runs each; latency: 2 runs each; pipeline: 2 rounds, 4 runs each), with the median per benchmark. Interleaving cancels the thermal drift found in M4.7. Absolute numbers depend on how warm the machine was; within each table, before and after are directly comparable.

### Throughput (engine_bench, ns per message, median of 6 interleaved runs)

| Workload | Before | After | Change |
|---|---:|---:|---:|
| **AAPL day, engine only, reconstruction stream** | 113.5 | 58.0 | **−49% (1.96×)** |
| **AAPL day, engine only, matching stream** | 113.7 | 61.8 | **−46% (1.84×)** |
| AAPL day, full replay layer, reconstruction | 147.5 | 82.0 | −44% |
| AAPL day, full replay layer, matching | 146.4 | 87.7 | −40% |
| Random mix | 86.4 | 39.7 | −54% |
| Adds, 1 level per side | 59.1 | 28.7 | −51% |
| Adds, 100 levels per side | 97.3 | 59.2 | −39% |
| Adds, 10,000 levels per side | 189.3 | 129.8 | −31% |
| Cancels, 100k resting orders in random order | 186.3 | 49.6 | −73% |
| Market orders sweeping 1 level (per order = per trade) | 164.6 | 37.8 | −77% |
| Market orders sweeping 10 levels (per order) | 1,560 | 253 | −84% |
| Market orders sweeping 100 levels (per order) | 15,453 | 2,307 | −85% |

These runs were taken on a warm machine (the cool M4.1 baseline was 93 ns for the first row). Pipeline runs below happened to be cool:

### End to end and pipeline (pipeline_bench, ns per message, median of 4 interleaved runs)

| Configuration | Before | After | Change | After, throughput |
|---|---:|---:|---:|---:|
| **Engine only (pre-mapped stream), single thread** | 93.4 | 47.4 | −49% | **21.1 M msg/s** |
| End to end, single thread (per ITCH message) | 140.2 | 83.1 | −41% | 12.0 M msg/s |
| End to end, two-thread pipeline, queue 4096 | 121.3 | 62.6 | −48% | 16.0 M msg/s |
| Pre-mapped, two-thread pipeline, queue 4096 | 111.7 | 60.9 | −46% | 16.4 M msg/s |

### Latency per message (latency_bench, ns; two interleaved runs each)

| Workload | | Mean | p50 | p90 | p99 | p99.9 | p99.99 |
|---|---|---:|---:|---:|---:|---:|---:|
| AAPL day, reconstruction | before | 87–88 | 83 | 125 | 209 | 295–335 | 1,263–1,295 |
| | **after** | **42–46** | **42** | **83** | **125–167** | **209–419** | **751–1,135** |
| AAPL day, matching | before | 88–89 | 83 | 125 | 209 | 295 | 1,167–2,591 |
| | **after** | **43–47** | **42** | **83** | **125–167** | **209–503** | **751–919** |
| Random mix | before | 66 | 42 | 125 | 335 | 1,631 | 3,167–3,231 |
| | **after** | **30** | **41** | **42** | **125** | **335** | **591** |

### Why each number moved

- **The AAPL day is ~2× faster** because each order was two `malloc`s and two `free`s (M4.7: ~49% of samples), and those are now free-list pops and pushes. The remaining cost is mostly the hash index and the price map.
- **Cancels (−73%) and sweeps (−77–85%) gain the most.** They are almost pure node removal: unlink, free, erase from the index. Freeing to the pool is a push onto a list. A just-freed node is then reused by the next add while it is still in cache.
- **Adds with many price levels gain least (−31%)**: at 10,000 levels per side the cost is the `std::map` search, which pooling does not change. That is the flat price-level array's territory (not done; see "what I'd add next").
- **The latency tail shrinks too**, most in the random mix (p99.9 1.6 µs → 335 ns, p99.99 3.2 µs → 591 ns): fewer trips into the allocator's slower paths. p99.9 on AAPL is noisier between runs (209–503 ns) than the medians.
- **The pipeline's advantage grows from 1.16× to 1.33×** (140 → 83 single-threaded vs 121 → 63 pipelined). Matching got cheaper, so decode and map, which the pipeline moves to the intake thread, are a larger share (Amdahl). The handoff overhead (pre-mapped pipeline vs single) is ~13 ns per message.
- **Memory:** the pool keeps its peak (4.5 MiB on AAPL) until the book is destroyed, instead of returning nodes to `malloc`. Fine for a book whose working set is its own peak; a book that grows once and stays small would want an explicit trim.

### Also fixed: replay_cli validation cost

M4.7 found `check_book` building description strings for every level and order on every check, even when nothing failed. They are now built only on failure. `replay_cli` on AAPL, one mode, `--check fast`: **0.80–0.84 s → 0.27 s** with byte-identical output. Both modes now take 0.42 s, including the engine speedup.
