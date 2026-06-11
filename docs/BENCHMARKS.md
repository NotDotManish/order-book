# Benchmarks

Progress: M4.1 single-threaded throughput baseline ✓ · M4.2 latency percentiles · M4.6 pipeline vs single-threaded · M4.8 before/after optimisation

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
