# Design decisions

Each entry: what was chosen, the alternatives, and the trade-off.

## M1: Simple engine

### M1.1 Build system and repository skeleton

**Chosen.** One top-level `CMakeLists.txt` with four `CMakePresets.json` presets (`debug`, `release`, `asan`, `tsan`). Each preset builds into `build/<preset>` with Ninja. Every target links a shared INTERFACE target, `lob::options`, which holds the build flags:
- warnings: `-Wall -Wextra -Wpedantic`
- in Release only: `-O3` plus `-mcpu=native` on ARM or `-march=native` on x86, each checked with `check_cxx_compiler_flag` before use
- sanitizer flags from the `LOB_SANITIZER` cache variable

**Alternatives.**
- Setting global `CMAKE_CXX_FLAGS` per preset. It's simpler, but the flags also land on third-party code pulled in by FetchContent, so GoogleTest and Benchmark would be compiled with `-Wpedantic`, and that's noise we don't control.
- Separate toolchain files per sanitizer. That's heavier than one cache variable for no benefit at this size.
- A single build directory that switches build type. This forces full rebuilds when you switch, and Release and sanitizer artefacts can get mixed up.

**Trade-offs.**
- Native-CPU flags make Release binaries non-portable to older CPUs. That's acceptable: they're for benchmarking on the build machine. `LOB_NATIVE_ARCH=OFF` turns them off.
- `tsan` uses `RelWithDebInfo`. TSan already slows code down 5–15×, and an unoptimised build would make the two-thread stress tests too slow to reach interesting interleavings.
- `asan` uses `Debug`, with UBSan bundled in and `-fno-sanitize-recover=all`, so any undefined behaviour fails the test instead of printing a message and carrying on.
- C++20 is required twice: through `CMAKE_CXX_STANDARD` and through `target_compile_features(lob_options INTERFACE cxx_std_20)`. The variable only covers this directory tree. The compile feature travels with the target, so any consumer, such as the pybind11 module or an outside project that pulls this one in with `add_subdirectory`, also compiles as C++20.
- The core `lob` target started as an INTERFACE library and became STATIC in M1.4, when `src/` gained its first translation unit. Callers link `lob::lob` either way.

### M1.2 Core types and the EventSink interface

**Chosen.**
- `Price` is `int64_t` ticks, `Qty` is signed `int64_t`, `OrderId` is `uint64_t` (assigned by the source) and `Timestamp` is `int64_t` source nanoseconds.
- `OrderMsg` is a 40-byte aggregate (`id, price, qty, ts, side, type`). Static asserts check that it is trivially copyable and has standard layout, and pin its size.
- `EventSink` is a polymorphic base class (not abstract) whose virtual methods do nothing by default.

**Alternatives and trade-offs.**
- **Signed vs unsigned quantity.** With an unsigned quantity, a bad input of −5 wraps to about 1.8×10¹⁹ and looks valid. A signed one lets the engine reject `qty <= 0` explicitly (M2.4). The one bit of range we lose is irrelevant.
- **`int64` vs `int32` quantity.** `int32` would shrink `OrderMsg` to 32 bytes, which divides evenly into a 64- or 128-byte cache line. ITCH sends share counts as `uint32` (up to 4.29×10⁹, above `int32`'s 2.1×10⁹), but after the M2.4 cap of 10⁹ every accepted quantity would fit. But aggregate level volumes and P&L sums need 64 bits, and mixing widths invites overflow bugs. I kept one 64-bit type for now. Packing is an M4 candidate *if* the profile shows queue or memory bandwidth matters. The `sizeof == 40` assert makes any layout change deliberate.
- **Plain struct vs `std::variant` per message type.** A single flat struct with a `type` tag is trivially copyable, has a fixed size and needs no visitation, which suits a ring buffer. The cost is fields that some types ignore: `price` for Market, and everything except `id` for Cancel.
- **Cancel semantics.** `Cancel` is always a full cancel. Partial reductions arrive with the feed in M3: ITCH's `X` (partial cancel) and the `E`/`C` executions in reconstruction mode, after the M3.1 switch from LOBSTER to ITCH. The plan is to add a `MsgType` value rather than overload `Cancel`'s `qty`. That's additive, so existing code doesn't change. *(Done in M3.2: `MsgType::Reduce`.)*
- **`EventSink` with virtual dispatch vs a template parameter.** Virtual dispatch keeps the engine a single non-template class, so it compiles fast, has readable errors, and lets you swap the sink at runtime (log sink, test recorder, Python bridge). It costs an indirect call per event and blocks inlining. CLAUDE.md defers that decision to M4 profiling. The callbacks take only plain types, so switching to a template parameter later changes only the engine's declaration, not the sinks.
- **Default no-op callbacks vs pure virtual.** With defaults, a test sink that only records trades is a few lines, and a bare `EventSink` works as a null sink. The risk is a misspelt override silently doing nothing, which is why every override in the codebase uses `override`.
- **Top-of-book representation.** An empty side is `qty == 0`, not a sentinel price or a `std::optional`. It's trivially copyable, cheap to compare, and can't be confused with a real level, since a resting level always has `qty > 0`.

### M1.3 PriceLevel: FIFO queue plus aggregate volume

> **Revised in M2.3:** `RestingOrder` gained a book-wide arrival `seq` (now 32 bytes), so FIFO order can be *checked*. See M2.3.

**Chosen.** Each `PriceLevel` holds its price, a `std::list<RestingOrder>` in arrival order, and a running `total_qty_`. `push_back`, `front`, `fill_front` and `erase(Handle)` are all O(1). A `Handle` is a list iterator. The order-ID index (M1.4) stores one per order, so cancel never has to search the queue. `RestingOrder` stores only id, remaining qty and timestamp; side and price come from the level.

**Alternatives.**
- **`std::deque` / `std::vector` as the FIFO.** These are cache-friendly with fast push-back and pop-front (deque). But erasing from the middle is O(n), and it invalidates other elements' iterators or indices, so the ID index can't hold a stable location. A cancel would have to scan the level.
- **Vector with lazy cancel (tombstones).** Mark cancelled orders dead and skip them when matching. Cancel becomes O(1) and storage stays contiguous, but dead entries pile up, the matching loop has to skip them, and `total_qty`/`order_count` need separate bookkeeping. It's a reasonable M4 option, but harder to prove correct.
- **Intrusive doubly-linked list with an object pool.** O(1) everything, no allocation per order, and the order object itself lives in the index. This is what production engines do. It's the planned M4.8 candidate, but only if the profile shows allocation or pointer-chasing is the hot spot.

**Trade-offs.**
- `std::list` costs one heap allocation per resting order. Its nodes are scattered in memory, so walking a level chases pointers. In return it gives the two properties correctness needs, O(1) erase from the middle and stable handles, with almost no code to get wrong.
- `total_qty_` is updated on every change, so depth queries and top-of-book are O(1) rather than a sum over the queue. M2.3 checks it against a recomputed sum.
- `fill_front` returns whether the front order was removed, so the engine knows to drop that ID from the index. The level itself doesn't know about the index.
- Handles survive moving the `PriceLevel` (`std::list`'s move keeps its nodes), so storing levels by value in a `std::map` is safe.

### M1.4 OrderBook: sorted levels plus an order-ID index

> **Revised in M1.7:** both sides now share one map type with a runtime-direction comparator, and the index stores a map iterator instead of `PriceLevel*`. See M1.7 for why. The reasoning below is kept as the M1.4 decision.

**Chosen.**
- Bids are a `std::map<Price, PriceLevel, std::greater<Price>>` and asks a `std::map<Price, PriceLevel, std::less<Price>>`, so the best price on either side is `begin()`.
- An `std::unordered_map<OrderId, Location>` index stores each resting order's side, price, a `PriceLevel*` and its list `Handle`.
- The book is passive: it checks preconditions with `assert`, sends no events and does no validation. The engine owns those.

**Complexity** (L = number of price levels on a side)
- `add` is O(log L) for the map, plus an O(1) average hash insert.
- `best_bid`, `best_ask` and `top` are O(1).
- `depth(n)` is O(n).
- `contains` and `find` are O(1) on average.

**Alternatives.**
- **One ascending map for both sides, with best bid at `rbegin()`.** Both sides would share an iterator type, so `Location` could store a map iterator. But the bid-side code would be asymmetric (reverse iteration everywhere), which invites off-by-one mistakes. With two comparators, `begin()` means "best" on both sides, and template helpers share the code.
- **Flat array indexed by tick (`price - min_price`).** O(1) access to any level and cache-friendly. It needs a bounded price range and a scan to find the next best level after one empties. It's the leading M4.8 candidate, since real books cluster near the touch, and the reason the book's interface hides the map.
- **Sorted `std::vector` of levels.** Cache-friendly, but inserting a level in the middle is O(L). It works well when most activity is near the touch, if the best level is at the back of the vector.
- **Index storing only `(side, price)`.** Cancel would then need a map lookup, O(log L), to find the level. Storing the `PriceLevel*` makes the cancel path O(1) except when a level empties and has to be erased from the map.

**Trade-offs.**
- `std::map` is a red-black tree: one heap node per level, plus pointer-chasing. It's simple and correct, and has no price-range assumptions, which suits M1–M3. M4 profiling decides whether it gets replaced.
- `PriceLevel*` in the index is safe only because `std::map` never moves its nodes and a level is erased only when it's empty, so no index entry can still point to it. M2.3's invariant checker verifies that every index entry's pointer and handle agree with the maps.
- `depth()` returns a `std::vector`, which allocates. That's fine for queries and snapshots, but it's not for the per-message hot path. That path uses `best_bid()`/`best_ask()`, which don't allocate.
- `lob` became a STATIC library here (its first `.cpp`). It links `lob::options` PUBLIC, so every consumer gets the same standard, warnings and sanitizer flags. The sanitizer flags have to reach the final link step.

### M1.5 Limit order matching

**Chosen.**
- `MatchingEngine::process` validates the message, then matches it.
- The matching loop takes the best opposite level and fills against its oldest order. It repeats until the incoming quantity is used up, the opposite side is empty, or the best price no longer crosses the limit.
- Any remainder rests at the limit price, at the back of that level's queue.
- Trades print at the **resting** order's price.
- The work is split in two. `OrderBook::fill_best(side, max_qty)` does the mechanics: it fills the front order, drops a fully filled order from the index and erases an emptied level. The engine owns the policy: validation, the crossing test and all events.

**Event order:** a rejected message produces only `on_rejected`. An accepted one produces `on_accepted`, then one `on_trade` per fill in fill order, then `on_top_of_book` if the best bid or ask changed.

**Validation:** quantity ≤ 0 is `InvalidQty`, price ≤ 0 is `InvalidPrice`, and an ID currently resting in the book is `DuplicateId`. A rejected message never changes the book.

**Complexity:** O(F + log L) per limit order, where F is the number of fills. Each fill is O(1): the best level is `begin()`, its oldest order is the list front, and erasing `begin()` from a `std::map` is amortised O(1). The log L comes only from resting the remainder.

**Alternatives and trade-offs.**
- **Matching inside `OrderBook`.** Fewer calls, but the book would then need to know about sinks and validation. Keeping the book as a "consistent data structure" and the engine as the "rules plus events" layer means a different policy, such as M3's reconstruction mode, can reuse the same book primitives.
- **Trade price = aggressor's limit or midpoint.** Price-time priority markets print at the resting price: the maker set that price first, and the taker receives any improvement. A buy at 105 against an ask at 100 trades at 100.
- **One trade event per level instead of per resting order.** Fewer events, but it loses who was filled, which M5's strategy fills and markouts need.
- **Top-of-book: compare before and after vs track changes inside the loop.** Comparing two `TopOfBook` snapshots costs two O(1) calls per message and can't miss a case. Tracking inside the loop is a micro-optimisation to revisit only if M4 profiling flags it.
- **Duplicate = "currently resting" vs "ever seen".** Remembering every ID ever seen would also catch reuse of a filled or cancelled ID, but that set grows forever. Real feeds give unique IDs: ITCH order reference numbers are day-unique, and on the M3.1 AAPL sample no add or replace reused a live reference. So the resting check is what's needed to protect the index.
- **No self-trade prevention.** Out of scope. Noted under "What I'd add next".

### M1.6 Market orders

**Chosen.**
- A market order uses the same `match()` loop as a limit order, but skips the price check. It sweeps the opposite side until it's filled or that side is empty.
- Any remainder gets `on_cancelled(id, remaining, CancelReason::MarketUnfilled)` and **never rests**.
- Validation is shared with limit orders through `validate_new`: quantity ≤ 0 is rejected, a resting duplicate ID is rejected, and the price is ignored.
- Event order: `on_accepted`, then each `on_trade`, then `on_cancelled` if anything is left, then `on_top_of_book` if the best bid or ask changed.
- Cost: O(F), where F is the number of fills. Nothing rests, so there's no map insert.

**Alternatives and trade-offs.**
- **Treat a market order as a limit at ±infinity.** That would reuse `process_limit` completely, but the remainder would then *rest* at an absurd price, which is exactly what must never happen. An explicit `is_market` flag inside one shared loop keeps a single copy of the matching code, while leaving the rest-or-cancel decision with the caller.
- **Reject a market order into an empty book** instead of accepting and cancelling it. The message was well-formed; the book just had no liquidity. Accept plus `MarketUnfilled` cancel separates "your message was bad" (`on_rejected`) from "nothing to trade against" (`on_cancelled`). That distinction matters for M5 metrics and M2.4's edge cases.
- **Allow a market order to reuse a resting ID.** It never enters the index, so the book wouldn't be corrupted. But a trade could then carry the same ID as aggressor and resting order, which makes fill attribution ambiguous. Rejecting is cheap (one hash lookup).
- **Price protection (collars or a max sweep depth).** Real venues cap how far a market order can sweep, to stop a thin book causing a disastrous fill. That's out of scope and noted under "What I'd add next".

### M1.7 O(1) cancel and ID rejects

**Chosen.**
- `OrderBook::cancel(id)` does one hash lookup in the index, unlinks the list node, and erases the level by iterator if it's now empty. It returns the remaining quantity, or `nullopt` if the ID isn't resting.
- In the engine, an unknown ID gets `on_rejected(UnknownId)`. A known one gets `on_accepted`, then `on_cancelled(id, remaining, Requested)`, then `on_top_of_book` if the best bid or ask changed.
- Duplicate-ID rejects (a new limit or market order whose ID is resting) are unchanged from M1.5/M1.6.
- **Unknown ID covers every non-resting case:** never seen, already filled, already cancelled, and market orders (which never rest). The engine doesn't keep history to tell these apart.

**Change to M1.4: one map type for both sides.**
- **Before:** bids used `std::map<…, std::greater>` and asks `std::map<…, std::less>`. Those are distinct types, so their iterators are too, and the index stored a `PriceLevel*`. Cancel was O(1) *until a level emptied*. Then `bids_.erase(price)` had to search the tree, O(log L).
- **Now:** both sides are `Levels = std::map<Price, PriceLevel, PriceOrder>`, where `PriceOrder{descending}` holds the sort direction as a runtime flag. They share one iterator type, so `Location` stores `{Side, Levels::iterator, Handle}`. Erasing through an iterator is amortised O(1) with no search, so cancel is O(1) average in every case.
- **Cost:** one branch per key comparison inside the tree, and it predicts perfectly because the flag never changes for a given map. Insertion is still O(log L).
- **Alternatives considered:**
  - storing negated prices as bid keys in an ascending map: no branch, but every key on the bid side is a confusing negative number
  - `std::variant` of the two iterator types: clunky visiting on every cancel
  - storing both iterator types in `Location`: wastes 8 bytes per order
  - accepting O(log L) on level-emptying cancels: honest, but it misses the "O(1) cancel" goal for a small, local fix
- **Side benefit:** the template helpers in `order_book.cpp` are gone, since both sides are now the same type.

**Why cancel is O(1), step by step:**
1. The `unordered_map` lookup is O(1) average.
2. `std::list::erase(handle)` relinks two neighbours, O(1).
3. `total_qty_ -= remaining`, O(1).
4. If the level is now empty, `std::map::erase(iterator)` is amortised O(1). Rebalancing a red-black tree after erase does at most 3 rotations, plus recolouring that is amortised constant.

All of it rests on the index holding *stable* handles. That's why `std::list` and `std::map` are node-based containers here, and why a level is erased only once it holds no orders.

**Trade-offs.**
- "O(1) average", not worst case: `unordered_map` has a worst-case O(n) bucket chain under adversarial or colliding keys. Sequential exchange IDs hash well with `std::hash<uint64_t>` (identity on libc++/libstdc++) over a power-of-two or prime bucket count, so this isn't a practical concern here.
- An open-addressing flat hash map would be faster (no node per entry), but it needs a new dependency or custom code. That's an M4 candidate if the profile shows the index lookup.

### M1.8 csv_driver and the CSV order format

**Chosen.**
- **Format:** `type,id,side,price,qty[,ts]`. Type and side accept one-letter or full words, in any case. Prices are integer ticks. Fields a type ignores may be empty, so `C,5` and `M,9,S,,50` are valid. `#` comments, blank lines and a `type,...` header are skipped.
- **Parser:** `parse_csv_order(string_view)` in the core library returns `{Order | Skip | Error, msg, error}`. It doesn't allocate (fields are `string_view` slices, numbers go through `std::from_chars`), and its error messages are static strings.
- **Driver:** a `PrintingSink` (the logging `EventSink`) prints one line per trade, cancel, reject and top-of-book change, tagged with the message number. At the end it prints a summary and the top-5 depth. A malformed line is reported with its line number and skipped, and the exit status becomes 1. Usage or IO errors exit with 2.
- **Golden test:** ctest `csv_driver.basic` runs the driver on `data/fixtures/orders/basic.csv` and compares stdout byte for byte against `basic.expected`. The comparison script is `cmake/golden_test.cmake`, so no extra tools are needed. The fixture covers resting orders, partial fills that keep priority, a multi-level sweep with remainder, a market sweep, a market order larger than the book, a cancel of a partly filled order, and all four reject reasons. I checked the expected output by hand.

**Alternatives and trade-offs.**
- **Parser in the library vs in the app.** In the library it can be unit-tested (M1.9), and the M4 pipeline can reuse it for its CSV source. The cost is that the core library now holds a little non-engine code. The engine itself still does no I/O: the parser turns text into an `OrderMsg` and never touches the book.
- **`std::from_chars` vs `std::stoll` or streams.** `from_chars` doesn't allocate, throw or depend on the locale, and it reports exactly where parsing stopped. That lets "12abc" be rejected rather than silently read as 12.
- **Negative quantities parse successfully.** The parser checks *syntax*; the engine checks *meaning* (`InvalidQty`). That keeps a single place that decides what's valid, and lets fixture files exercise engine rejects.
- **Skip bad lines vs abort.** Skipping with a line-numbered error and a non-zero exit shows every problem in one run, and the exit code still fails scripts and CI.
- **Golden-file test vs GoogleTest assertions.** A golden file checks the whole observable output (event order, formatting, summary) end to end, and it's easy to review in a diff. The downside is that it's brittle to *intentional* format changes, which need the file regenerated and reviewed. Unit tests in M1.9 cover individual behaviours.

### M1.9 Unit tests with GoogleTest

**Chosen.**
- GoogleTest v1.15.2 via `FetchContent`, pinned by URL **and** SHA-256, so a changed or compromised tarball fails the configure step. It's built with the sanitizer flags, so ASan and TSan see instrumented code everywhere, but *not* with our warning flags, which live on `lob::options` (see M1.1).
- There's one `lob_tests` binary, and `gtest_discover_tests` registers each `TEST` with ctest. `LOB_BUILD_TESTS` defaults to on only when this is the top-level project.
- `tests/recording_sink.hpp` is the test-recording `EventSink`. It records every event plus a one-letter-per-event `seq` string (`"ATTCB"`), so tests assert event *order* as well as content. `EngineFixture::setup()` sends the starting orders and then clears the recorder, so each test asserts only on the message under test. `PrintTo` overloads make failures readable (`Trade{aggr=9 BUY, rest=2, 100 x 5}` instead of a byte dump).
- Test files: one per sub-milestone area (price level, book, limit, market, cancel, parser), 50 tests in all, plus the M1.8 golden test.

**Verifying the tests themselves.** I ran two hand-made bugs ("mutants") against the suite:
- making crossing strict (`<` instead of `<=`) failed 7 tests
- not erasing a level once cancel empties it failed 4 tests

Both also broke the golden test. A suite that passes on broken code would show nothing, so this check matters.

**A bug the tests found.** `OrderBook` had a public `levels(Side) const` and a private non-const `levels(Side)`. Overload resolution happens *before* access checking, so code outside the class holding a non-const `OrderBook` picked the private overload and failed to compile. The scratch checks missed it because they only went through `engine.book()`, which is const. The private overload is now `levels_mut`.

**Alternatives and trade-offs.**
- **Catch2 / doctest vs GoogleTest.** GoogleTest is specified in the brief. It's also the most widely recognised framework, and `gtest_discover_tests` integrates with ctest per test case.
- **One test binary vs one per file.** One binary links faster and keeps CMake short. Per-test filtering still works through ctest or `--gtest_filter`.
- **`find_package(GTest)` (system install) vs `FetchContent`.** `FetchContent` needs no system install and pins the exact version, which the brief requires. The cost is a download on the first configure of each preset.
- **Scratch checks during M1.3–M1.7.** Building the framework last followed the roadmap, but it meant checks were rewritten each step and not committed until now. For future milestones, tests land in the same sub-milestone as the code.

## M2: Correctness

### M2.1 Naive reference implementation

**Chosen.** `tests/reference_engine.hpp` holds a test-only `ReferenceEngine` with the same `process(OrderMsg)` and `EventSink` interface as `MatchingEngine`.
- **Book:** one `std::vector` of every resting order, both sides, in arrival order.
- **Next order to trade:** a linear scan for the best price, with a *strict* "better" comparison so the earliest order wins a tie. Price-time priority is stated directly as the selection rule, not delivered by a data structure.
- **Everything else:** top of book, snapshots and cancel are also linear scans.
- **Independence:** it shares only `types.hpp` and `event_sink.hpp` with the real engine, none of `OrderBook`, `PriceLevel` or the matching loop. Its header restates the spec (validation order, event order, rest vs cancel).

`tests/book_snapshot.hpp` defines `BookSnapshot`: per side, levels best first, each with `(id, remaining qty)` in FIFO order. One equality check compares level prices, aggregate quantities, queue order and per-order remaining quantity. Both engines produce it: the real one from its maps through `snapshot(const OrderBook&)`, the reference by sorting distinct prices.

**Verification.**
- 5 hand-specified tests on the reference alone.
- The `basic.csv` fixture run through both engines, requiring identical events and identical snapshots after **every** message.
- A deliberate bug (ties going to the *latest* order) failed 3 tests, including the engine-versus-reference comparison.

**Alternatives and trade-offs.**
- **Reference shares code with the engine** (say, the same `PriceLevel`). Less code, but a shared bug would appear in both and the comparison would pass. The value of a differential test comes from independent implementations, so the reference reuses only the interface.
- **Reference as a "slightly simpler" fast engine** (say, sorted vectors of levels). It would be faster for M2.2's millions of messages, but more cleverness means less obviously correct. I chose clarity, and M2.2 controls cost by keeping the random books shallow (bounded price range and cancel-heavy flow), which keeps n small.
- **Compare only trades** vs full events plus snapshots. Trades alone would miss a wrong resting quantity, a wrong FIFO order that hasn't traded yet, a missing top-of-book event, or a wrong reject reason. The snapshot comparison catches book-state bugs at the message that causes them, not thousands of messages later.
- **Location:** `tests/`, not `lob`. It's a test oracle and must never be linked into the product.

**Complexity:** O(n) per fill and O(n) per cancel or top-of-book query. A snapshot is O(n·L + L log L). This is fine for test-sized books.

### M2.2 Randomised differential test

**Chosen.**
- `tests/random_order_gen.hpp` generates a seeded `OrderMsg` stream from a `Profile`: the limit/market/cancel mix, a price band around a fixed mid, small and large quantities, and an invalid-message rate. The invalid messages cover bad quantity, bad price, duplicate ID, cancel of a never-issued ID, and **several faults at once**.
- Cancels target a pool of IDs the generator *believes* are resting. Many have already filled, which exercises `UnknownId`. When the pool reaches `max_live`, the generator forces a cancel, which bounds book depth.
- `tests/differential_test.cpp` runs 6 profiles × 6 seeds. Each message goes to both engines, and after **every** message the test requires equal event lists, equal top of book and equal full snapshots. On the first mismatch it prints the differing event lists and the profile, seed, message number and message, then stops.
- Anti-vacuity checks require each run to produce trades, rejects and cancels, at least 3 levels on a side, and queues of at least 2 orders.

**Results** (all zero mismatches):

| Run | Messages | Wall time |
|---|---|---|
| Default ctest | 720k per preset (Debug, Release, ASan, TSan) | 3 s in Release, 71 s under ASan with `-j8` |
| `LOB_DIFF_SCALE=10`, Release | 7.2M | ≈ 22–38 s |
| `LOB_DIFF_SCALE=3`, ASan | 2.16M | ≈ 2.5–7.5 min, depending on machine load |

Per 20k-message run: about 4k–9k trades, up to 59 levels per side, queues up to 26 orders, and up to 145 resting orders.

**What it caught that unit tests didn't.** Swapping the engine's validation order (price checked before quantity) passed **all 58 unit tests** but failed the differential test at message #1012 (`LIMIT px=0 qty=-1`: engine `INVALID_PRICE`, reference `INVALID_QTY`). It was only caught after I added the "several faults at once" generator case; before that, no generated message could tell the two orders apart. That's the general lesson: a random test only finds bugs its *input distribution* can expose. I also added an explicit `ValidationPrecedence` unit test, so the rule is stated as well as enforced.

**Determinism.** `std::uniform_int_distribution` is implementation-defined (libc++ and libstdc++ produce different values), so the generator uses only raw `std::mt19937_64` output, which the standard fully specifies, mapped with `% span`. The modulo bias is below 2⁻⁵⁰ for these ranges. A test pins an FNV-1a hash of the first 1000 messages for seed 42, so any change to the generator's output, which would silently change every differential stream, fails loudly and has to be re-pinned deliberately. That's already happened once, when the multi-fault case was added.

**Alternatives and trade-offs.**
- **Compare only at the end, or every K messages.** Much faster, but a divergence would surface far from its cause. Comparing per message makes the first failing message the root cause, at the price of an O(n log n) reference snapshot per message. Keeping the books shallow keeps that cheap.
- **A generator that reads the engine's book** to choose cancel targets. It could aim cancels precisely, but the generator would then depend on the system under test, and a book bug could change the input stream. The blind generator stays independent, and its misses are useful test cases.
- **Coverage-guided fuzzing** (libFuzzer) instead of profile-driven random streams. It's stronger at finding odd inputs, but needs a fuzzing toolchain and harness. That's worth adding later; the README lists it under future work.
- **Fixed mid price.** Prices stay within ±band of a fixed mid, so the book never trends. Gaps far from the touch, and long-lived deep books, are covered less.

### M2.3 Invariant checker

**Chosen.** `include/lob/invariants.hpp` provides two checkers. They live in the library rather than `tests/` so M3's replay can use them on real data. The engine never calls them.

**`check_book(book)`** checks the book's structure between messages. It's O(N) and returns the first violation in plain words:
1. **Not crossed:** best bid < best ask. A *locked* book (bid = ask) also fails, since it can't exist after matching.
2. **Levels:** no empty level, map key = level price, sorted best first, `total_qty` = sum of the orders, every remaining quantity > 0.
3. **FIFO:** `seq` strictly increases from front to back of every level.
4. **Index consistent:**
   - every resting order's index entry points to its actual side, level iterator and list node, compared by node address
   - the index size equals the number of orders in the levels

   Each order matched *its own* node, so those orders map to distinct index entries, and equal counts then rule out stale extra entries. That makes the index and the book match exactly one-to-one.

**`ConservationChecker`** checks quantities per message. It's an `EventSink` placed between the engine and the downstream sink, forwarding every event unchanged. `begin(msg, book)` records the side totals and order count, plus the resting quantity under `msg.id` if any. The events accumulate, and `end(book)` checks:
- **Limit:** quantity = traded + rested. Our side's total moves by exactly +rested and the other side's by −traded. The remainder rests at its limit price, at the **back** of its level.
- **Market:** quantity = traded + unfilled. Nothing rests. **If anything was unfilled, the opposite side must now be empty**, because a market order may only stop early by running out of book.
- **Cancel:** the cancelled quantity equals what was resting, and only that side changes.
- **Reject:** exactly one reject, no other effects, and the totals and order count are unchanged.
- **Every trade:** belongs to this aggressor, quantity > 0, never through the limit, and the price only moves away from the touch during a sweep (price priority).

**Wired into the differential test:** the engine's sink chain is engine → checker → recorder. Both checkers run on every message *before* the reference comparison, so a failure names the broken rule rather than just "differs".

**Evidence.**
- 12 fake-event tests drive the checker directly, one per rule, since it's only a sink.
- Crossed and locked books built through the public `add()` are caught.
- Three engine mutants were each caught by the invariant they break, within a few hundred messages:
  - a level total not reduced on a fill: *side totals not conserved* (message #15)
  - a filled order left in the index: *index has 2 entries but the book holds 1 orders* (#7)
  - a sell limit not crossing at an equal price: *crossed book: best bid 9992 >= best ask 9992* (#173)

**The `seq` field (revises M1.3).** `RestingOrder` gained a book-wide arrival counter, assigned in `OrderBook::add`. That's 8 bytes more per order (now 32 bytes), with no other cost. Without it FIFO can't be verified: source timestamps can tie (measured in M3.1: 4.6% of the AAPL ITCH day's messages share the previous message's nanosecond timestamp) or go backwards, so "ts non-decreasing" would be neither necessary nor sufficient. `PriceLevel::push_back` asserts that `seq` increases.

**Alternatives and trade-offs.**
- **Checks inside the engine behind `#ifndef NDEBUG`.** That's always on in Debug builds with zero cost in Release, but it mixes verification into the hot path's code and can't be switched on for a Release replay. As separate tools, they're opt-in anywhere: tests, `replay_cli --check` in M3, or debug runs.
- **Make `OrderBook` a friend of the checker to read the index directly.** It isn't needed: `find()`, `order_count()` and the level maps give a complete check using only the public API, which keeps the checker honest about what the book actually exposes.
- **Return all violations vs the first.** The first is enough to locate the bug, and the differential test stops at the first failing message anyway. Collecting everything would add noise caused by the first violation.
- **Cost:** `check_book` is O(N) plus a hash lookup per order, and the conservation checks are O(L) per message for the side totals. That's fine for tests and validation runs, but never for production throughput.

### M2.4 Edge cases

**Chosen.** `tests/edge_cases_test.cpp` has 21 edge-case tests on a **checked harness**: after every message, the invariants (`ConservationChecker`, `check_book`) must hold *and* the events and snapshot must equal the reference engine's. Each case also has its own specific assertions. The cases:
- **Cancel a partly filled order:** a resting order partly hit by others, an aggressor whose remainder rested, and an order after several partial fills. The cancel reports only the unfilled remainder.
- **Unknown ID:** cancel on an empty book, of a filled order, of a market order's ID, cancelled twice. Also a cancel carrying junk side, price and quantity fields, which are ignored.
- **Duplicate ID:** same side, opposite side (it would have crossed its own ID) and market. Also reuse after a fill or cancel, which is allowed.
- **Zero or negative quantity:** limit and market, down to `INT64_MIN`. **Oversized quantity** (new, see below).
- **Market into an empty book**, and into a book that only has liquidity on its own side.
- **Extremes:** prices 1 and `INT64_MAX` (a buy at `INT64_MAX` sweeps everything and rests), IDs 0 and `UINT64_MAX`, exactly emptying the opposite side (no unfilled-cancel event), a level re-created after being erased (fresh FIFO), and a 500-level sweep of a 1,000-level book.

**Behaviour change: a maximum order quantity.**
- **The bug:** level totals, and the checker's side totals, are sums of `int64` quantities. Two orders of about `INT64_MAX/2` at one price overflowed `int64`, which is **undefined behaviour**. I wrote the test first, and the `asan` preset's UBSan reported `signed integer overflow … price_level.hpp:42` (`total_qty_ += qty`).
- **The fix:** `kMaxOrderQty = 10⁹` in `types.hpp`. The engine rejects `qty > kMaxOrderQty` as `InvalidQty`, reusing the existing reason, so there's no new enum value. The reference engine's spec and the random generator were updated too: a new "oversized" invalid case, with the generator hash re-pinned.
- **Why 10⁹:** overflowing a level then needs more than 9.2×10⁹ resting orders at one price, which can't fit in memory, so the sums can't overflow on any reachable input. 10⁹ is also far above real order sizes. Measured on the M3.1 AAPL ITCH sample (adds and replaces): median 100 shares, p99 1,000, max 147,400.
- **Alternatives:**
  - checked addition (`__builtin_add_overflow`) on every update: extra branches on the hot path, and still no good answer when it trips
  - `__int128` totals: wider data and slower arithmetic
  - a documented precondition only: leaves UB reachable from a malformed file

  A cap at the input boundary is what real venues do: every exchange has a maximum order size.
- **Prices need no cap:** the engine only *compares* prices and never adds them, so `INT64_MAX` is safe, and a test proves it. P&L arithmetic in M5 will need its own range reasoning.

**M2 result.** After the cap, the differential test (with invariants on every message) ran **7.2M messages in Release and 2.16M under ASan+UBSan with zero mismatches and zero violations**. With that, M2 is complete and the version is now 0.2.0.

## M3: Historical replay

### M3.1 Dataset: from LOBSTER to Nasdaq TotalView-ITCH 5.0

**Change of dataset.** The brief specified the LOBSTER free sample, but:
- it's no longer freely downloadable: the old sample URLs now serve the site's web page, and samples go through a request and approval flow
- LOBSTER's current *Trial and Sample Data Terms and Conditions* forbid sharing the data in repositories (§4.3, §5f) and publicly posting "results, tables, figures, statistics … derived from the Data" (§5b)

That rules out both committing a fixture slice and publishing replay benchmarks or backtest plots. Nasdaq publishes **TotalView-ITCH 5.0** sample days at `emi.nasdaq.com/ITCH/`. That's the raw order-level feed LOBSTER is itself derived from. I found no licence for those files, and secondhand sources say historical ITCH is "not eligible for redistribution". So the policy, agreed with the project owner, is:
- **no real ITCH bytes are committed**; fixtures are hand-written in ITCH format
- aggregate results (statistics, benchmarks, backtest plots) may be published

**Chosen.**
- `include/lob/itch_framing.hpp`:
  - big-endian helpers (`be16`, `be32`, `be48`, `be64`)
  - the 11-byte header (`read_header`) and a per-type length table taken from the spec
  - `stock_field`, which strips the space padding from symbols
  - `FrameReader`, which streams 2-byte-length-prefixed messages from a `FILE*` through a large buffer and returns a `span` into it
- `apps/itch_extract` keeps market-wide messages (locate 0) plus one symbol's messages. It learns the symbol's locate from its `R` stock directory message, keeps the original order and framing, and prints counts per type. It reads stdin, so the 11.2 GB uncompressed day streams through `gunzip -c` and is never stored. That takes about 20 s for 368M messages.
- `data/fixtures/itch/make_fixtures.py` (standard library only) writes a 30-message invented session (`TEST` plus `OTHR`) covering every book-affecting type and several irrelevant ones, along with the expected `itch_extract TEST` output, which a ctest compares byte for byte.
- `data/fetch_itch_sample.sh` downloads the file, checks its exact size, runs `gzip -t` (the CRC over the whole day) and checks a pinned SHA-256, then extracts the symbol.

**Alternatives.**
- **Keep LOBSTER and stay private.** Real-data results could never be published, which defeats the point of the benchmark and backtest write-ups.
- **The smaller Nasdaq BX or PSX ITCH days** (0.4–1.7 GB). They download faster, but their books are thin, so matching and backtest results would mean less.
- **Read `.gz` directly in C++ with zlib.** That's a new dependency, outside the approved list. Piping through the system `gunzip` costs nothing, and `gunzip` turns out to be the bottleneck anyway.
- **Commit a short slice of real AAPL messages.** That's the most realistic fixture, but redistribution is unclear. Hand-written messages exercise the same code paths and are documented message by message.
- **`mmap` the file instead of `fread` into a buffer.** It's faster for random access, but it can't read from a pipe, and the extract has to stream through `gunzip`. The decode-only replay in M3.5 can revisit this.

**What the profile established** (see `data/README.md` for the numbers):
- **zero** references to unknown orders, and **zero** executions or cancels larger than the resting size; the book is empty at the end of the day. ITCH days start from an empty book, so M3.3 needs no seeding. That was the main open problem with LOBSTER.
- 4.6% of messages share their predecessor's timestamp, which is real-data support for the arrival-sequence FIFO check (M2.3) over timestamps.
- prices span $0.0001 to $199,999.99, presumably placeholder quotes. They're harmless to the engine, which only compares prices, but anything that does *arithmetic* on prices (mid-price, P&L in M5) must handle them.
- replaces (`U`) are 7% of messages and sometimes *increase* size (1,257 times). Mapping a replace to "cancel + new order" also matches Nasdaq's rule that a replace loses time priority.

**Download note.** Nasdaq throttles each connection (0.2–0.4 MB/s). Six parallel `curl -r` byte ranges ran at about 3–20 MB/s combined. The joined file passed size, `gzip -t` and SHA-256 checks. Nasdaq's `.md5sum` files return 404 over HTTPS, hence the pinned SHA-256.

### M3.2 ITCH decoder and `MsgType::Reduce`

**Engine extension: `Reduce` (partial cancel).** Two feed events shrink a resting order without removing it, and the engine had no way to express that: ITCH `X` (partial cancel) and, when the feed's own book is applied directly, `E`/`C` (executions against the order).
- **What it does:** `Reduce(id, qty)` shrinks the order **in place, keeping its queue position.** That's Nasdaq's rule for partial cancels, and the only behaviour consistent with replaying executions. At zero the order is removed, and its level too if that empties.
- **Validation:** `qty ≤ 0` or `> kMaxOrderQty` is `InvalidQty`; an ID not resting is `UnknownId`; `qty` greater than what remains is `InvalidQty`. Bad data is surfaced rather than clamped; on the real AAPL day this never fires.
- **Event:** `on_reduced(id, reduced_by, remaining)`, where `remaining == 0` means the order is gone.
- **Cost:** O(1) average, via a hash lookup and `PriceLevel::reduce(handle, by)` in place. Erasing an emptied level is by iterator.
- **Also taught about it:** the reference engine (spec plus linear-search implementation), the `ConservationChecker` (the order's arrival `seq` must be *unchanged*, which is a direct check that priority was kept), a new `reduce_heavy` differential profile, the CSV format (`R,id,,,qty`) and `csv_driver`.
- **Alternatives:**
  - *overload `Cancel` with a quantity:* one type with two meanings, so every consumer has to branch on `qty`
  - *Cancel + re-add with the smaller size:* wrong, because it loses time priority
  - *clamp an over-large reduce to the remaining size:* hides inconsistent input

**Decoder, in two steps** (`include/lob/itch_decoder.hpp`):
1. **`decode(span) → Event` is stateless:** fixed-offset big-endian fields into a typed `Event` (kind, refs, side, shares, price, match number, printable flag, codes, symbol). A known type with the wrong length, or a side byte other than `B`/`S`, gives `Malformed`. Unknown types give `Other`, not an error, because Nasdaq adds message types over time. `Price(4)` and share counts are *unsigned* 32-bit, so they're widened to `int64` and never go negative. Share counts above `kMaxOrderQty` would then be rejected by the engine.
2. **`reconstruction_ops(Event, book) → up to 2 OrderMsg`** turns a feed event into its direct book effect: `A`/`F` becomes `Limit`; `E`/`C`/`X` become `Reduce`; `D` becomes `Cancel`; `U` becomes `Cancel(old)` + `Limit(new, side of old, …)`. Everything else is nothing. ITCH reference numbers are used directly as `OrderId`s, and `Price(4)` integers directly as ticks.

**Why split decode from mapping?** The same decoded `Event` feeds both replay modes: reconstruction now, and matching in M3.3, which turns `E`/`C` into incoming aggressive orders instead. Decoding stays pure and testable byte by byte; book-dependent logic lives in the mapping.

**Replace (`U`) needs the book.** The spec says side, symbol and attribution can't change on a replace, so `U` doesn't carry the side. The mapping looks it up from the original resting order. If that's unknown, the result is marked `unresolved`; on AAPL that never happens. The new order joins the **back** of its level, because a Nasdaq replace loses time priority, even at the same price (1,169 AAPL replaces) or with a larger size (1,257).
- *Alternative:* a native `Replace` engine message. That's "order modify", which the brief puts out of scope ("What I'd add next"). Cancel plus new limit is exactly a replace's effect on the book.

**Evidence.**
- Every field of every message in the hand-written fixture is checked against the generating script. Also tested: malformed lengths, bad sides, unknown types, and `0xFFFFFFFF` prices and shares, which must decode as large positive numbers.
- Replaying the fixture's `TEST` messages through `reconstruction_ops` → engine, with both invariant checkers on every operation, gives exactly the book the script documents (bid `2×150 @ 99.99`, ask `7×40 @ 100.02`), with 0 rejects and 0 trades.
- **The real AAPL day** (not a committed test):
  - 1,668,782 messages, **0 malformed**, 1,779,560 engine operations
  - **0 rejects, 0 unresolved replaces, 0 engine-generated trades** (so the displayed book never crossed)
  - **0 invariant violations** with the conservation checker on every operation
  - peak 42,774 orders and 3,069 levels per side; empty at end of day
  - informally, about 4.6M messages/s for decode plus reconstruction. The full conservation checker slows that to 135 s, because it re-sums each side's levels on every operation. That's fine for validation, but the replay tool should sample `check_book` and keep the full checker optional.

### M3.3 Replay modes: reconstruction and matching

**Chosen.** `include/lob/replay.hpp` adds `Replayer(mode, downstream sink, symbol)`.
- **Input:** it decodes each message, learns the symbol's stock locate from the `R` directory message (an empty symbol means "the first one", which suits `itch_extract` files), ignores other symbols and market-wide messages, and drives one `MatchingEngine`.
- **The sink chain:** a private `Tap` sink sits between the engine and the caller's sink. It counts trades and rejects, and captures the trades of the message being processed.

**The two modes.**
- **Reconstruction** applies the feed's own book changes (`reconstruction_ops`). The engine only keeps books and never decides a trade, so it must produce **zero** trades. This is the baseline: it validates decoding and book-keeping.
- **Matching** applies adds, cancels, deletes and replaces the same way. Each **visible execution** (`E`/`C`) of resting order R for q shares becomes an incoming **market order** on the opposite side for q shares. The engine's own price-time matching then picks the resting order, and the replayer checks that the engine traded **exactly** R, at R's display price, for q.
  - *Market, not limit:* a market order's remainder is cancelled, never rested, so a disagreement can't leave stray orders in the book.
  - *Synthetic aggressor IDs:* `2⁶³ | match_number`. Match numbers are day-unique and feed references are far below 2⁶³, so they can't collide.
  - *Several executions from one aggressor:* one real aggressor that swept several resting orders appears as several `E`s, so it becomes several market orders. The effect on the book is identical.

**Keeping matching mode in sync with Nasdaq.** An execution goes through the engine only if R is at the **front of the best level** on its side, i.e. where visible price-time priority says the next trade must come from. Otherwise it's counted as a *priority exception* (not resting / not at best price / not first in queue) and applied as `Reduce(R, q)`.
- *Why:* without this, a single real-world exception would make our book diverge from Nasdaq's, and every later comparison would measure that old divergence instead of the engine.
- *Trade-off:* the engine is only asked to match where pure visible price-time applies. So the matched percentage measures how much of Nasdaq's real flow that rule explains, and *trade mismatches* (the engine trading something else when asked) isolate engine bugs.
- **`C` executions** are at a price different from the display price by definition. The engine prints at the display price, so `C` is compared on order and quantity, and the price difference is counted separately as expected.

**Results on the AAPL sample day** (both modes in lockstep, whole day in 0.50 s):

| | |
|---|---|
| Reconstruction: rejects / unresolved / engine trades | 0 / 0 / **0** |
| Feed visible executions (`E` + `C`) | 89,735 (9,820,785 shares) |
| **Matched exactly by the engine** | **88,621 (98.76%)**, 9,698,773 shares |
| Trade mismatches (engine traded the wrong order) | **0** |
| Exceptions: not resting / not at best price | 0 / 0 |
| Exceptions: at best price but not first in queue | 1,114 (1.24%) |
| `C` executions at a price other than the display price | 447 |
| Book comparisons between the modes (every 50k messages) | 34, **0 divergences** |

**Why some executions aren't first in the queue (investigated).**
- **None** of the exceptions is at a non-best price. All 1,114 are *time*-priority exceptions within the best level.
- **Pattern:** in 927 of them (83%), the executed order has the **lowest ITCH reference number at its level**, although another order was *displayed* (added) earlier. ITCH reference numbers are assigned when Nasdaq receives an order.
- **Typical case:** just after 09:30, orders with low reference numbers (received pre-market) are displayed only at the open, yet they execute ahead of orders displayed in pre-market.
- **Comparison over all 89,735 at-best executions:** "lowest reference number first" explains **99.79%**, against **98.76%** for "first displayed first".
- **Conclusion:** consistent with Nasdaq ranking time priority by order **entry** rather than by when the order became visible. That's inferred from the data, not confirmed in Nasdaq's rulebook.
- **Unexplained (0.21%):** the other 187, attributed to order types the visible feed doesn't fully describe (reserve or refresh, midpoint and pegged interactions, anti-internalization). These are the documented known exceptions for M3.
- **Decision:** the engine is **not** changed to order by reference number. It's a general price-time engine where "time" is arrival at our engine. Ranking replayed queues by feed reference number would be a feed-specific rule inside the engine. It's listed as a possible replay refinement, not implemented.

**Alternatives.**
- **Limit orders at R's price, instead of market orders.** These are closer to a real marketable limit, but if FIFO disagreed, the remainder would rest and pollute the book.
- **Always let the engine match, even when R isn't first.** That's purer, but it diverges permanently from Nasdaq's book at the first exception, so later numbers stop meaning anything.
- **Repair the book after a wrong trade instead of predicting.** The engine has no undo, and rebuilding is expensive and complex. The front-of-queue check is O(1).

### M3.4 Replay validation and the mismatch report

**Chosen.** ITCH has no snapshot files to compare against, so validation is by **properties that must hold**. Each runs at the cheapest frequency that still pins a problem to the message that caused it.

| Check | Frequency | Cost | What a failure means |
|---|---|---|---|
| Best bid < best ask | every symbol message | O(1) | the engine left a crossed or locked book |
| Every engine reject is an issue | every message | free | a feed execute/cancel/delete/replace referred to an unknown order, or to more shares than it holds |
| Replace of an unknown order | every `U` | free | same, for replaces |
| No engine trades in reconstruction mode | every message | free | the feed's book crossed, or a price or side was decoded wrongly |
| Engine trade = feed execution | every execution (matching mode) | O(1) | an engine matching bug |
| Full `check_book` | every N messages (default 10,000) and in `finish()` | O(orders) | FIFO, totals or index broken |
| `ConservationChecker` | optional, every engine operation | O(levels) | an operation's effect on quantities was wrong |

**Not `check_book` after every message:** at AAPL's peak of about 42,000 resting orders over 1.67M messages, that's roughly 7×10¹⁰ steps. The O(1) checks plus per-operation conservation catch errors at the message that causes them, and the periodic full check confirms the structure. `book_check_every = 1` is available when a failure needs pinpointing; the fixture tests use it.

**Issue model.** Every issue has an `IssueKind`, counted per kind, with the first 20 kept in detail: time, message type, reference, description. Kinds split into:
- **violations:** something is wrong in our code or the data, and the count must be 0.
  - *engine reject*: the reference doesn't resolve
  - *unresolved replace*
  - *reconstruction trade*
  - *crossed book*
  - *book invariant*
  - *conservation*
  - *trade mismatch*
- **priority exceptions:** exchange behaviour outside visible price-time priority (not resting / not at best price / not first in queue). These are reported and explained in M3.3, not counted as errors.

`print_report(FILE*, replayer)` writes the summary (message counts by type, engine totals, final book), the matching results, the checks run, violations by kind, and the first issues.

**Design notes.**
- The conservation checker sits in the sink chain (engine → checker → tap → downstream) **only when enabled**; the engine's sink is chosen at construction. Disabled, it costs nothing.
- Rejects are captured per engine message by the tap and attributed to the feed message that caused them, so the report shows "D ref 99: CANCEL rejected: UNKNOWN_ID" rather than an anonymous count.
- `finish()` runs the final full check. The book's end state is the strongest single check of a whole day.

**Result: the AAPL sample day, maximum practical validation** (conservation on every operation, full check every 10,000 messages and at the end), each mode in about 195 s:

| | Reconstruction | Matching |
|---|---|---|
| Symbol messages / engine operations | 1,668,775 / 1,779,560 | 1,668,775 / 1,779,560 |
| Checks run: cross / full book / conservation | 1,668,775 / 167 / 1,779,560 | same |
| Engine rejects | 0 | 0 |
| Engine trades | 0 | 88,621 (all exact matches) |
| **Violations** | **0** | **0** |
| Priority exceptions (not violations) | – | 1,114 not first in queue |
| Final book | empty | empty |

**Tests.**
- The fixture in both modes with **every** check on **every** message: zero issues, and the check counts add up.
- Hand-built inconsistent feeds, each landing in the right category: an execution larger than what rests, a delete of an unknown order, a replace of an unknown order, a crossing add in reconstruction mode.
- Report content, and the violation/exception split.

**Alternatives.**
- **Exceptions or aborting on the first violation.** Useful when debugging, but a validation run should report *everything*: counts per kind plus the first examples.
- **Recompute the book from scratch with the reference engine and compare.** The O(n) reference would take hours on 1.7M messages with a 42k-order book; invariants scale.

### M3.5 `replay_cli`

**Chosen.** `apps/replay_cli` is a thin command-line layer over `Replayer` and `print_report`; there's no replay logic in the app.

`replay_cli <file | -> [--symbol] [--mode reconstruction|matching|both] [--check fast|full|strict] [--until HH:MM:SS] [--depth N]`

- **Stdin input.** `gunzip -c day.gz | replay_cli - --symbol AAPL` replays straight from the compressed full day, which makes `itch_extract` optional: 368M messages filtered to AAPL in 23 s, bounded by `gunzip`.
- **`--mode both` (default)** runs both replayers in lockstep on the same decoded events, so each message is decoded once. It compares their complete books every 10,000 messages and at the end, and any difference counts as a violation.
- **`--check` presets:**
  - `fast` (default): O(1) cross check every message, full book check every 10k
  - `full`: adds the conservation checker on every operation
  - `strict`: full book check after every message, for small inputs or pinpointing a failure
- **`--until`:** AAPL's book is empty at 20:05, so `--until` is how to see a live book. At 12:00:00 the book is bid $162.30 × 101 / ask $162.31 × 400, with 99.07% of executions so far matched exactly.
- **Output:** prices are printed as dollars (ITCH `Price(4)` ticks / 10⁴). Reports go to **stdout**, which is deterministic; elapsed time goes to **stderr**. That lets the fixture run be a byte-for-byte golden ctest (`replay_cli.basic`, both modes, `--check strict`).
- **Exit status:** 0 with no violations, 1 with violations (or diverging books, or truncated input), 2 for usage or I/O errors. Scripts and CI can use it directly.

**Real data, AAPL full day, both modes:** 1.65 s, 0 violations, books identical at all 167 comparisons, 88,621 of 89,735 executions (98.76%) reproduced exactly by the engine.

**Alternatives.**
- **Separate binaries per mode.** Running both in one pass halves decoding and makes the cross-mode comparison possible.
- **A config file instead of flags.** That's overkill for six options.
- **A JSON report for machine consumption.** Not needed until M5 drives the replay from Python, which will read the stats through the bindings instead.

### M3.6 Tests on the committed fixtures

**Chosen.** Real ITCH bytes can't be committed, so the hand-written fixtures have to carry the end-to-end tests. The earlier sub-milestones already tested the final book, the matching stats and the report. M3.6 adds what those leave out (`tests/replay_fixture_test.cpp`, plus one golden test):

- **Book after every message, in both modes.** The expected state is written out in the test from the script's annotations. A checkpoint list ("from message n on, the book is …") keeps it to 13 entries for 30 messages. A final-book check can pass while an intermediate state is wrong, for example two errors that cancel out. This can't.
- **Extract equivalence.** Replaying `itch_extract`'s output must give the same book, the same event stream from the engine, and the same per-symbol stats as the whole file. This shows that filtering a day down to one symbol loses nothing the replay needs.
- **Every byte prefix (916 cuts × 2 modes, strict checks).** Every complete prefix of a valid feed is itself a valid feed. So for every cut there should be no violations, the reader should report `Truncated` exactly when the cut is inside a message, and the book should equal the annotated state for the messages read. The test uses a 64-byte reader buffer so the refill path runs too. This covers the framing reader, the decoder and the replay together, deterministically, in about 70 ms.
- **A corrupted copy.** Raising one execution from 100 to 101 shares, more than is left, must produce exactly one violation (an `INVALID_QTY` reject on ref 3) in both modes, with the bad execution not applied. This is a positive control: it shows the validator would notice a wrong feed, not just that a correct one passes.
- **`priority_session.itch` + golden `replay_cli` output.** A second fixture with one not-first-in-queue and one not-at-best-price execution. It is the only committed input that exercises the exception path end to end: both are listed and not counted as violations, the books in both modes stay identical, and the exit status is 0.

Each new test was checked by breaking things on purpose. Changing one annotated quantity fails the step-by-step and prefix tests. Removing matching mode's front-of-queue check fails the new golden test, as well as the hand-built exception tests.

**Alternatives.**
- **Golden output only.** It's cheap, but it only fixes the *final* text, and re-recording it after a change is too easy to do without thinking. Explicit expected books are reviewable against the script's comments.
- **Random fuzzing of the bytes.** Byte prefixes are exhaustive and deterministic for this file size. Coverage-guided fuzzing (libFuzzer) is already on the "what I'd add next" list.
- **Commit a slice of real AAPL data.** Ruled out in M3.1: redistribution isn't clearly allowed.

## M4: Performance

### M4.1 Throughput benchmark baseline

**Chosen.** Google Benchmark (`bench/engine_bench.cpp`), with every benchmark structured the same way: replay a pre-built `std::vector<OrderMsg>` into a fresh engine with a no-op sink, timing only the `process()` loop. Results are in [BENCHMARKS.md](BENCHMARKS.md).

- **Pre-built messages.** Generating or decoding messages inside the loop would measure the generator. The engine's real input is a stream of `OrderMsg`, so that is what is timed.
- **Fresh engine per iteration, set up and torn down with the timer paused.** Each iteration does identical work, so later iterations don't run against a different (bigger, emptier) book. `PauseTiming` costs ~hundreds of ns, which is why every timed batch is ≥ 10⁵ messages, making its share < 0.01%.
- **Real data through a capture hook.** `Replayer::record_to(&vec)` stores exactly the `OrderMsg`s a replay sends the engine, in both modes. The benchmark times the engine on the real AAPL day without decoding, mapping or validation in the loop. A separate `Replay/Full` benchmark times the whole replay layer, so the difference is the replay overhead (~18 ns per ITCH message). A test checks the recorded stream reproduces the replay's book.
- **Synthetic stress isolates one cost each.** Adds with 1/100/10k levels (map depth), random-order cancels (cache misses on the index), sweeps of 1/10/100 levels (per-fill cost), and the differential test's random stream (shallow, trade-heavy). Each workload is run once with a counting sink before timing to check it does what it claims (trade count, final book size); a wrong workload is reported as an error, not a number.
- **Median of 5 repetitions**, with the coefficient of variation shown, so noise is visible. Raw JSON (which carries date and host) stays in gitignored `results/raw/`; the cleaned table goes in BENCHMARKS.md.
- **Not in the sanitizer presets** (`LOB_BUILD_BENCHMARKS=OFF`): sanitized timings are meaningless. A ctest runs every synthetic benchmark once so the code cannot rot.

**Alternatives.**
- **Time the whole loop including setup.** Simpler, but then "cancels" would mostly measure the adds that built the book.
- **Pause timing per message.** The pause itself would cost more than the message.
- **Measure through `replay_cli`.** It includes file I/O and validation; good as an end-to-end number but not as an engine baseline. (It is ~4× slower per mode than the replay layer alone, which the M4.7 profile should explain.)
- **A hand-rolled `std::chrono` loop.** Works, but Google Benchmark gives repetitions, aggregates, iteration sizing, `DoNotOptimize` and JSON output, and it is already an approved dependency.

### M4.2 Latency harness and histogram

**Chosen.** A plain program (`bench/latency_bench.cpp`) that brackets every `process()` call with two `steady_clock` reads and records the difference in a log-linear histogram (`include/lob/latency_histogram.hpp`).

- **Histogram layout.** 128 exact buckets for 0–127 ns, then 64 buckets per power of two up to 2⁶⁴: 3,776 counters (~30 KB), so values are within 1.6%. `record()` is one count-leading-zeros, a shift and an increment, with no allocation. A percentile walks the buckets once and returns the bucket's upper bound, so it never under-reports. Exact min, max and sum are kept on the side. Unit tests check that the buckets tile the whole range with no gaps, that the width bound holds, and that percentiles bracket the exact values of a sorted, heavy-tailed sample.
- **Warm-up.** One full untimed pass of each stream before measuring, so the allocator has its memory, the page tables are populated, and the caches and branch predictors have seen the code. Each timed pass then starts from a fresh, empty engine, like the real day.
- **Report the clock's limits with the results.** On Apple Silicon `steady_clock` ticks at 24 MHz (41.7 ns) and costs ~16 ns per read. There is no user-space cycle counter: the CPU's performance counters need root and private frameworks. So the tool measures and prints the resolution, the read cost and the distribution of an empty timed region before any result. The low percentiles are honest about their ±1-tick precision, and the tails, which are what latency work is about, are well resolved.
- **Ranges over runs.** p50 through p99 repeat to within a tick. p99.9 and p99.99 move between runs, so BENCHMARKS.md gives ranges over three runs rather than one lucky or unlucky number.
- **Release only.** The program refuses to run when built without `NDEBUG`, and its smoke ctest is only registered in Release builds.
- **Performance core.** The thread asks macOS for QoS user-interactive so it is scheduled on a performance core. macOS has no hard CPU affinity; on Linux this would be `pthread_setaffinity_np` (listed under what I'd add next).

**Alternatives.**
- **Store every sample and sort.** Exact, but 8.9M samples × 8 bytes per workload is 71 MB of writes mixed into the measurement, which pollutes the caches the engine uses. The histogram is a few hot cache lines.
- **Fixed-width 1 ns buckets.** Exact to the nanosecond, but either huge (to cover ms outliers) or with an overflow bucket that hides the tail.
- **Time batches and divide.** Accurate mean, but no distribution, and the tail is the point.
- **Google Benchmark.** It reports a per-iteration mean, not per-message percentiles.
- **Subtract the clock overhead.** It can't be subtracted per sample when each sample is quantised to 42 ns; instead the floor is reported next to the results.
- **HdrHistogram as a dependency.** Same idea, but it would need approval and is ~10× more code than needed here.

### M4.3 SPSC lock-free queue

**Chosen.** `include/lob/spsc_queue.hpp`: a bounded ring buffer for exactly one producer thread and one consumer thread, with `try_push` and `try_pop` that are wait-free (a fixed number of steps, no locks, no retry loops).

- **Power-of-two capacity, monotonic 64-bit indices.** `tail_` counts pushes and `head_` counts pops; neither wraps in practice (2⁶⁴ messages at 10⁹/s is ~584 years). The slot is `index & mask`. The size is `tail − head`, so empty is `==` and full is `== capacity`, and all slots are usable. The classic alternative wraps the indices at capacity and must keep one slot empty to tell full from empty.
- **Memory ordering. Two release/acquire pairs, everything else relaxed:**
  - *Producer publishes:* write the slot, then `tail_.store(t+1, release)`. The consumer's `tail_.load(acquire)` that sees `t+1` is guaranteed to also see the slot contents. Without release/acquire the CPU or compiler could make the new tail visible before the data (on ARM this really happens), and the consumer would read a half-written `OrderMsg`.
  - *Consumer frees:* read the slot, then `head_.store(h+1, release)`. The producer's `head_.load(acquire)` that sees `h+1` is guaranteed that the consumer's read has finished, so overwriting the slot is safe. This is the less obvious pair: without it, the producer could overwrite a slot the consumer is still reading.
  - *Own index: relaxed.* Each index has a single writer, and a thread always sees its own latest write.
  - *Not `seq_cst`.* Sequential consistency orders all atomics globally, which is not needed when each variable has one writer and the ordering requirement is pairwise. On ARM a `seq_cst` store needs a stronger barrier (`stlr` is release; `seq_cst` additionally constrains later loads). On x86 a `seq_cst` store compiles to `xchg` (a full fence) while release is a plain `mov`.
- **Cache layout** (`kCacheLine` = 128 on Apple Silicon, 64 elsewhere, in `platform.hpp`). The object is three cache lines: read-only fields (capacity, mask, buffer pointer) shared freely; the producer's line (`tail_` and its private `cached_head_`); the consumer's line (`head_` and its private `cached_tail_`). Checked by printing the member offsets: 0, 128, 256. The buffer is padded at both ends by one cache line so slot 0 and the last slot do not share a line with other heap data.
- **Cached opposite index.** Each side keeps a private copy of the other's index and reloads it (the acquire load) only when the queue looks full (producer) or empty (consumer). In steady state with a non-empty, non-full queue, `try_push` touches only the producer's line and the slot, so the index lines are not transferred between cores on every operation. The copy can only be stale in the safe direction: the real head is ≥ the cached head (the queue is at most as full as it looks), and the real tail is ≥ the cached tail.
- **`T` must be trivially copyable**, checked by `static_assert`. Slots are default-constructed once and items are assigned in and out, with no constructors or destructors running per message. `OrderMsg` is trivially copyable by design rule.

**Alternatives.**
- **Mutex + condition variable.** Simple and correct, but a lock costs ~20–50 ns uncontended and much more when contended, and a blocked thread costs a context switch (microseconds), which is longer than processing a message.
- **MPMC queue (e.g. Vyukov's, with per-slot sequence numbers).** Needed with several producers; here there is exactly one intake thread and one matching thread, and the SPSC version needs no compare-and-swap at all.
- **No cached indices.** Half the state and still correct, but each `try_push` reads `head_` from the consumer's line and vice versa, so the lines move between cores on every call. This is measurable, and a candidate experiment for M4.6.
- **`std::hardware_destructive_interference_size`.** Not available in every standard library, it can change between compiler versions (an ABI hazard), and it doesn't reflect Apple Silicon's 128-byte line; CLAUDE.md asks for a project constant.

### M4.4 Queue tests

**Chosen.** `tests/spsc_queue_test.cpp`, in two layers.

- **Single thread: exact semantics.**
  - Exact full/empty boundaries: a failed push must not overwrite the oldest item, and a failed pop leaves its output untouched.
  - Repeated fill-and-drain (1,000 trips round the ring).
  - 600k random pushes and pops at capacities 2, 4 and 64, checked against a `std::deque` model after every operation (result, value and `size()`). The push/pop ratio drifts between phases so the queue reaches both full and empty many times.
  - Index overflow: a test-only peer (`SpscQueueTestPeer`, one `friend` line in the queue) starts the counters 6 below 2⁶⁴. `tail − head` and `index & mask` stay correct across the wrap, because unsigned arithmetic is modulo 2⁶⁴ and the capacity divides 2⁶⁴.
  - An item larger than a cache line (320 bytes).
- **Two threads: stress.**
  - A producer thread pushes sequenced `OrderMsg`s while the test thread pops them. Every field of message *i* is a function of *i*, so a torn, stale or reordered read is a field mismatch, not just a wrong count.
  - Capacities 2, 16 and 1024: capacity 2 forces a full/empty transition on nearly every operation, which is where the cached indices get refreshed.
  - With and without random bursts of `yield()` on both sides, to vary the interleavings.
  - `size()` is read concurrently from both threads and must never exceed the capacity.
  - 2M messages per test in optimised builds, 200k under debug and sanitizers.

**Mutation check under TSan.** Weakening any one of the orderings fails the tsan preset. Each was tried separately, then restored:
- the producer's release store of `tail_` → relaxed
- the consumer's release store of `head_` → relaxed
- the consumer's acquire load of `tail_` → relaxed

Each time, ThreadSanitizer reported a data race on the slot, and ctest failed all six stress tests. **The stress tests' own checks still passed with the mutants**: on these runs the hardware never actually showed a torn message. That is why the TSan run is part of the definition of done. TSan checks the C++ memory model's happens-before rules, so it flags a missing release/acquire whether or not the CPU happens to reorder on that run.

**Alternatives.**
- **Stress test without TSan.** The mutants above show this misses real bugs.
- **A model checker (CDSChecker, Relacy) or `std::atomic` reasoning tools.** These explore every allowed interleaving exhaustively, but need extra dependencies; TSan plus mutation testing covers the two orderings that matter here.
- **Exposing the indices publicly for the overflow test.** That would widen the API for a test; a friend peer keeps it private.

### M4.5 Two-thread pipeline

**Chosen.** `include/lob/pipeline.hpp` `run_pipeline(engine, capacity, produce)`: `produce(emit)` runs on a new intake thread and `emit` pushes into an `SpscQueue<OrderMsg>`; the calling thread pops and calls `engine.process`. `apps/pipeline` uses it for ITCH and CSV input.

- **What crosses the queue: `OrderMsg`, as in the architecture.** All parsing and mapping is on the intake thread and the matching thread does nothing but `process()`, so the engine stays single-threaded with no I/O.
- **Mapping without the book: `itch::OrderMapper`.** Reconstruction mapping needs one fact from the book: the side of the original order on a replace (U). The mapper keeps its own index of live orders (ref → side, remaining shares) and erases an entry on delete, replace or full execution. It mirrors the engine's acceptance rules (duplicate ref, bad quantity or price, over-execution), so the index tracks the engine's book even on an inconsistent feed.
  - Tested to produce the same stream as `Replayer` on the fixture, including a hand-built inconsistent feed.
  - Checked on the full AAPL day: **identical 1,779,560 messages**, index peak 42,774 entries (the live book), empty at the end.
- **Matching mode stays in `replay_cli`.** Deciding whether an execution is at the front of the visible queue needs the whole live book, which only the matching thread has. The alternative was to queue raw ITCH messages and run the full `Replayer` on the matching thread. That moves validation logic into the hot path and leaves the intake thread almost nothing to do. M4.1 showed the engine costs the same on both streams, so throughput comparisons lose nothing.
- **Back-pressure: `Backoff`.** It spins 64 times with a CPU pause hint (`yield` on ARM, `pause` on x86), then calls `std::this_thread::yield()`. Spinning first because the other side is usually nanoseconds away; yielding afterwards so a stalled side doesn't burn a core forever. Nothing is dropped: a full queue makes the producer wait.
- **Shutdown.** The intake thread sets `done` with release after its last push, or after `produce` throws. The consumer exits only when it has seen `done` with acquire and then finds the queue empty. Because every push happened before the release, an empty queue after the acquire really is drained. An intake exception is rethrown on the caller after the messages emitted before it are processed.
- **Stats.** The number of times the producer found the queue full and the consumer found it empty. On AAPL the queue was full ~700k times and empty ~15 times: the matching thread is the bottleneck, so the intake side waits.

**Tests.**
- The pipeline gives the same events (accept, trade, cancel, reduce, reject, top-of-book, in order) and book as the single-threaded engine on 100k random messages, at capacities 2 and 1024.
- Back-pressure with a deliberately slow consumer loses nothing.
- Intake exceptions are rethrown after the queue is drained, and empty input works.
- Golden outputs for the ITCH and CSV fixtures run at capacity 2, so the queue is full or empty on almost every message.
- All pass under TSan and ASan.

**A bug ASan caught.** `for (const OrderMsg& m : mapper.map(e).view())` read a dead stack object: a range-for keeps only the returned `span` alive, not the temporary `BookOps` it points into (C++23 extends the lifetime; C++20 does not). Release builds happened to work. Fixed by naming the result, and `BookOps::view()` is now `&`-qualified with the `&&` overload deleted, so the mistake no longer compiles.

**Alternatives.**
- **Matching on a new thread and intake on the caller.** Equivalent; keeping the engine on the caller means its sink callbacks run where the caller expects, with no extra synchronisation.
- **Condition variable instead of spinning.** Sleeping costs microseconds to wake up, which is longer than processing a message. Spin-then-yield keeps latency low and still cedes the core under a long stall.
- **Blocking `push`/`pop` inside the queue.** Keeping the queue `try_*` only means the waiting policy lives in one place, the pipeline, and the queue stays wait-free.

### M4.6 Pipeline vs single-threaded, and queue latency

**Chosen.**
- **Comparable work on both sides.** Single-threaded and pipeline runs do exactly the same work: decode, `OrderMapper`, `process`, on the AAPL day held in memory. The pipeline only moves decode and map to the intake thread. A second pair (pre-mapped messages, one thread vs two) isolates the cost of the queue itself.
- **Wall time** (`UseRealTime`): the main thread's CPU time would hide the intake thread's work.
- **`run_spsc<T>(capacity, produce, consume)` extracted from `run_pipeline`.** The latency harness sends a `{OrderMsg, push_time}` struct through exactly the same thread, back-off and shutdown code, and `run_pipeline` is now a three-line wrapper. The existing pipeline tests cover the core.
- **Paced and saturated latency.** Saturated runs alone would only measure queue depth (Little's law); paced runs show the handoff cost and how delay grows with load. The producer spins to fixed deadlines (`start + k·period`), so a late message does not shift the schedule.
- **Cross-core timestamps.** `steady_clock` is one system-wide counter, and the push happens-before the pop (release/acquire), so `pop − push` is never negative.

**Findings that drive later choices.**
- **The pipeline gains 1.10–1.17×** because matching is the bottleneck (Amdahl). It cannot be faster than matching alone.
- **The handoff costs the consumer ~20–30 ns per message** when the queue stays full. The suspected cause is the producer re-reading the consumer's `head_` while waiting, so that line moves between cores on almost every pop. Candidate fix: publish `head_` in batches, or have the producer wait for a batch of free slots before re-reading. Left for the profile (M4.7) to confirm.
- **Back-off policy: kept spin-then-yield, with the trade-off measured.** Pure spinning cuts the low-load handoff p99 from 5–16 µs to ~230 ns, and lets the consumer keep up with 8M msg/s instead of 7.7–7.8M. The cost is a core at 100% even when idle. Real matching engines usually busy-poll a dedicated, isolated core; a laptop app that may run alongside other work should not. The spin budget is a single constant (`Backoff::kSpins`); making it a runtime option is a small change if wanted.
- **Queue size: small for latency.** Once full, every message waits capacity × service time (4096 × 126 ns ≈ 0.5 ms). The default 4096 suits throughput runs. A latency-sensitive deployment wants the smallest queue that absorbs normal bursts, with back-pressure beyond that.

**Alternatives.**
- **Time `apps/pipeline` from the shell.** Includes file I/O and process start-up; fine as a sanity check (0.22 s on AAPL), not as a measurement.
- **Measure latency only saturated.** That reports queue depth, not the queue.
- **Stamp in the engine's `ts` field.** No new type would be needed, but it would change engine input; a wrapper struct through the generic core keeps the engine's input untouched.

### M4.7 Profiling method

**Chosen.**
- **Instruments Time Profiler through `xctrace`**, on the existing benchmark binaries built with the new `profile` preset (release flags plus `-g`). The profile then covers exactly the loops behind the M4.1 and M4.6 numbers. Apple's arm64 ABI always keeps frame pointers, so call stacks are complete without extra flags.
- **Command-line export plus `bench/profile_summary.py`** (stdlib only). Totals are restricted to samples whose stack contains the function being studied (e.g. `MatchingEngine::process`), with self time by function and library, inclusive time, and direct callees. That makes the numbers reproducible and quotable instead of screenshots. Raw traces stay in gitignored `results/raw/profiles/`: they record the device, user and date.
- **Every hypothesis tested by an experiment, not read off a profile.** A profile says where samples land; it doesn't say why, and an out-of-order CPU attributes a stall to the instruction that consumes the data rather than to the one that caused the miss. Allocation counts, rehash timing with and without `reserve`, and a co-busy core experiment turned "probably" into numbers, and rejected two of the three earlier hypotheses.
- **Interleaving for any comparison.** The fanless test machine drifts under sustained load (92 → 180 ns per message). Conditions are interleaved round by round and compared within each round, or run with `--benchmark_enable_random_interleaving`.

**Alternatives.**
- **The Instruments GUI.** Fine for exploring, but its results can't be diffed, scripted or quoted.
- **`sample`** (built-in, no Xcode needed). Coarser, and the output is harder to aggregate.
- **CPU Counters / Processor Trace templates.** These would confirm the pipeline's cross-core miss directly, but configuring Apple's PMU events through `xctrace` is fiddly; the per-thread profile plus the co-busy experiment narrowed it enough for this milestone.
- **Recording traces at the default timestamped file names.** Kept out of the repo by design (CLAUDE.md: no dates in committed files).

### M4.8 Pooled order-book nodes

**Chosen.** A per-book `NodeArena` with a standard `PoolAllocator<T>` (`include/lob/node_pool.hpp`), plugged into the three existing containers: the `std::list` in each `PriceLevel`, the `unordered_map` ID index, and the `std::map` of levels.

- **Why this one.** The M4.7 profile put ~49% of engine time in `operator new`/`delete`, and counting showed two allocations per resting order. Pooling attacks exactly that, and changes neither the data structures, nor the algorithms and their complexity, nor any test. The differential test against the reference engine, the invariant checks, the AAPL replay (0 violations, books identical in both modes, 98.759% matched) and the golden outputs are the evidence nothing else changed.
- **Arena design.**
  - One LIFO free list per 16-byte size class (up to 512 bytes), carved from 64 KiB chunks by a bump pointer.
  - Allocate = pop the list or bump the pointer. Free = push. No locks (the book is single-threaded) and no system calls in steady state.
  - LIFO means the next add reuses the node the last cancel just freed, which is probably still in cache.
  - Size classes rather than one pool per type: the allocator only stores an arena pointer, so copies and rebinds are trivially `noexcept` (an allocator requirement), and finding the pool is an array index.
- **`PoolAllocator` details.**
  - Only single objects (`n == 1`, the nodes) are pooled. Arrays, such as the hash table's bucket array, go to `operator new`, as do over-aligned or >512-byte types and an allocator without an arena (so a standalone `PriceLevel` in tests still works).
  - Equality means the same arena. `propagate_on_container_move_assignment`/`swap` are true, so nodes never cross to a container whose allocator can't free them.
- **Ownership.** The book owns its arena through a `unique_ptr`, declared before the containers so it is destroyed after they return their nodes. The book is non-copyable (a copy's nodes would come from the source's arena) but movable: the arena's address doesn't change, so the moved-to containers' allocators stay valid.
- **ASan still works.** Pooled memory is never returned to the system, which would hide use-after-free from AddressSanitizer. Free and never-used blocks are therefore poisoned (`ASAN_POISON_MEMORY_REGION`) and unpoisoned when handed out; a death test proves a write to a freed node is reported.
- **Cost: memory is held at its peak** until the book is destroyed (4.5 MiB for AAPL's 42,774-order peak, ~110 bytes per order). There is no trim; a book whose size collapses permanently would want one.

**Result** (interleaved before/after, BENCHMARKS.md): the engine on the AAPL day is 1.84–1.96× faster (93 → 47 ns per message on a cool machine), cancels −73%, sweeps −77–85%, adds across 10k levels only −31% (that's the map search), p50 83 → 42 ns, random-mix p99.99 3.2 µs → 0.6 µs.

**Alternatives.**
- **Intrusive list + open-addressing index.** Removes both allocations *and* the pointer-chasing and the libc++ prime-modulo bucket division. More gain, but it rewrites `PriceLevel` and `OrderBook` and their iterator-based `Location`. Left as the next step.
- **Flat price array indexed by tick.** Attacks the `std::map` (~11% before, now the dominant cost of adds across many levels). AAPL rests orders over a wide price range, so it needs a sliding window or a sparse fallback.
- **`std::pmr::unsynchronized_pool_resource`.** The same idea from the standard library, but `std::pmr` containers are different types throughout the API, and availability in Apple's libc++ depends on the deployment target. The hand-rolled arena is ~100 lines and fully under test.
- **A faster general allocator (jemalloc, mimalloc).** Would need a new dependency and would still be a general-purpose `malloc`.
- **`reserve()` on the index.** Rejected in M4.7: it removes rehashes, but they aren't what drives the tail, and the tail got slightly worse.

### Also fixed: lazy error strings in `check_book`

`check_book` built a description string for every level and order on every check (M4.7: 75% of `replay_cli`'s time). It now builds them in lambdas that run only on failure; messages are unchanged. The same applies to `ConservationChecker::end`. `replay_cli` on AAPL: 0.80 s → 0.27 s per mode.

## M5: Python and the market-making backtest

### M5.1 pybind11 module `lob`

**Chosen.** `python/bindings.cpp` builds the module `lob` (pybind11 2.13 via FetchContent), behind the `LOB_BUILD_PYTHON` option and a `python` preset that points CMake's FindPython at `.venv/bin/python`, so the extension is built for exactly the interpreter that will import it.

- **API mirrors the C++ engine.** The types are `Side`, `MsgType`, `RejectReason`, `CancelReason`, `OrderMsg`, `Trade`, `BookLevel`, `TopOfBook` and `RestingOrder`, all read-only from Python. `Engine` has `limit`, `market`, `cancel`, `reduce` and `process(OrderMsg)`, plus book queries (`best_bid`/`best_ask` return `None` for an empty side, `depth`, `order(id)`, `len`, `in`). Nothing is added to the engine itself; the binding is just one more `EventSink`, as the M1 design intended.
- **Callbacks: duck-typed sink, methods resolved once.** The sink is any object with any subset of `on_accepted`, `on_trade`, `on_cancelled`, `on_reduced`, `on_rejected` and `on_top_of_book`. A C++ `PySink` looks the methods up when the `Engine` is created, so an event without a handler costs nothing per message, and a non-callable handler is a `TypeError` up front rather than mid-replay.
- **Exceptions are held, then raised.** A Python exception thrown through `MatchingEngine::process` would unwind out of the middle of a match loop: a fill applied but its index entry not erased, a level not removed. The engine isn't written to be exception-safe against its sink, and shouldn't need to be. So `PySink` catches the first exception, skips the remaining callbacks for that message, lets the engine finish, and then rethrows from the Python call that sent it. The book is always consistent and the error still surfaces where the user expects it.
- **Re-entrancy guard.** The C++ contract says sinks must not call back into the engine. In Python that is easy to do by accident (cancel a quote from inside `on_trade`), so the wrapper turns it into a `RuntimeError` instead of undefined behaviour.
- **Lifetime.** The `Engine` holds a reference to its sink object, so the sink lives as long as the engine.
- **Tests:** a stdlib `unittest` suite (`python/tests`) run by ctest under the `python` preset. It covers:
  - events for every message type and reject reason
  - book queries, sink variants, and both safety rules
  - a cross-check that the CSV fixture gives exactly `csv_driver`'s summary

  Removing the deferred rethrow fails two tests.
- **Cost of crossing the boundary:** ~270 ns per engine call from a Python loop (vs ~45 ns of engine work), and ~200 ns more per Python callback that fires. So the M5.2 replay should run the historical stream through the engine in C++, in bulk, with Python only handling strategy decisions.

**Alternatives.**
- **Subclassing a bound `EventSink` with a pybind11 trampoline.** It's the idiomatic pybind11 pattern, but every event then does an override lookup, and exceptions propagate straight through the engine's loops.
- **Returning a list of events from each call.** Simple, but it allocates a list per call even when nobody needs the events, and it isn't the callback interface the spec asks for.
- **nanobind, or the Python C API directly.** nanobind is faster to compile and call but isn't on the approved list; the raw C API means far more code for the same thing.
- **pytest.** Nicer, but not an approved dependency; `unittest` is enough.
- **Building the module in every preset.** The default presets stay Python-free so a fresh clone builds without a venv.

### M5.2 Driving the replay from Python

**Chosen.** `lob.ItchReplay(path, symbol, mode, check, sink)` binds the existing `Replayer` together with the C++ frame reader. Python steers it with `run_until(ts)`, which applies every message up to a time of day **in C++** and then returns, and inspects the book between calls (`best_bid`/`best_ask`/`top`/`depth`/`order`). `run()` goes to the end of the file. Engine events reach a duck-typed sink exactly as with `Engine`.

- **Why the loop stays in C++.** M5.1 measured ~270 ns per call from Python. Decoding and sending 1.7M messages one by one from Python would cost seconds; `run_until` costs one boundary crossing per step. The AAPL day stepped once per second (23,401 stops) plus ~88k trade callbacks takes **0.52 s** end to end, with the same statistics as `replay_cli` (88,621 executions matched exactly, 98.759%, 0 violations).
- **Time-based stepping is what the backtest needs.** A strategy wakes up on a timer (requote every N ms or s) or on its own fills (callbacks). `run_until` gives the timer, and the sink gives the fills. The message after `ts` is read but held back (`next_time`), so stepping never skips or reorders messages; a test checks that stepping a minute at a time gives the same stats and book as one `run()`.
- **Validation and reporting come along unchanged.** `check="none"|"fast"|"full"|"strict"` matches `replay_cli`; `stats()` returns a dict and `report()` returns the same text `replay_cli` prints (tested byte for byte against its golden output, in both modes).
- **Errors.**
  - A missing file is `FileNotFoundError`, and a bad check level is `ValueError`.
  - A callback exception stops the run right after the current message, so the book is consistent. The replay can then be resumed, and a test does so.
  - Calling the replay from inside its own callback raises `RuntimeError` (the same busy guard as `Engine`, now an RAII class shared by both).
- **The example (`python/examples/replay_day.py`) is the backtest's skeleton:** step through the session, sample the top of book, collect trades through the sink, summarise with pandas. A ctest runs it on the committed fixture so it can't rot.

**Caveat on the numbers it prints.** The book is Nasdaq's own displayed book, not the consolidated national best bid and offer (NBBO), so its spread (median 2 cents for AAPL) is wider than the market-wide quote. Hidden-order executions (`P`) and cross prints (`Q`) aren't engine trades, so the "engine trades" are the visible executions only.

**Alternatives.**
- **Decode in Python and call `Engine` per message.** Slow (see above), and it would duplicate the C++ replay mapping and validation.
- **A Python iterator over events (`for ev in replay`).** Natural in Python, but it pays the boundary cost per message, and the backtest only needs a timer and fills.
- **Callback-driven timer inside C++ (call Python every N ns of feed time).** Equivalent, but it inverts control; `run_until` keeps the strategy loop in plain Python, where it's easy to read and debug.
- **Load the whole day into a NumPy array first.** Useful for analysis, but not needed to replay, and the replay already streams the file.

### M5.3 Market-making strategy

**Chosen.** `python/lob_backtest/strategy.py`: a pure quoting function plus a small order manager, independent of where fills come from (an `Engine` in tests, the replay in M5.4).

- **Quotes.** reservation `r = mid − skew × inventory`; bid = floor-to-tick(`r − half_spread`), ask = ceil-to-tick(`r + half_spread`). All parameters are integers in ITCH price units except `skew` (price units per share).
  - *Skew direction:* long inventory lowers both quotes, so the ask becomes more likely to fill and the bid less, which pulls inventory back toward zero. This is Avellaneda–Stoikov's reservation price with a constant coefficient instead of γσ²(T − t). It's simpler, has one parameter to sweep in M5.6, and the time-to-close term matters little for an intraday strategy that's flat-limited anyway.
  - *Rounding outward:* floor the bid and ceil the ask, so tick rounding never quotes tighter than asked.
  - *Post-only:* bid ≤ best ask − tick and ask ≥ best bid + tick. A market maker's edge is the spread it earns as liquidity provider; crossing would pay the spread instead. It also means the strategy is never the aggressor, which keeps the M5.4 fill model to one case: our resting orders being hit.
  - *Hard limits:* quote sizes are clipped to `max_inventory − q` (bid) and `max_inventory + q` (ask), so even a complete fill of every live quote can't breach the limit. At the limit that side isn't quoted.
  - *No two-sided market, no quotes:* without a mid there's no reference price.
- **Order manager (`MarketMaker.requote`).** Diffs targets against live orders:
  - same price → keep, so the order keeps its **queue position**, which is valuable under price-time priority
  - same price, smaller allowed size → `reduce`, which also keeps the position (M3.2's `Reduce` message)
  - new price → cancel and new order
  - side not allowed → cancel

  A partly filled order isn't topped up at the same price: re-adding size would mean a new order at the back of the queue.
- **State from what it sends and the fills it receives.** The engine is synchronous, so the strategy updates live orders when it emits messages and listens only to `on_trade` (fills: inventory, cash, remaining) and `on_rejected` (defensive; never expected). It deliberately doesn't subscribe to `on_accepted`/`on_cancelled`: on a replay those fire for every one of ~1.7M feed messages, ~0.3–0.5 s of Python callbacks for no information.
- **Strategy order IDs from 2⁶²**, disjoint from ITCH reference numbers (far smaller on any real day) and the replay's synthetic aggressors (2⁶³ | match). `owns(id)` is a range check.
- **Tests:**
  - quote arithmetic (symmetry, rounding, skew direction, post-only, limits, empty market, parameter validation)
  - every `requote` diff case
  - fills from a real `lob.Engine` updating inventory and cash
  - a seeded run of 3,000 rounds of random aggressive flow, often larger than the quote size, checking |inventory| ≤ limit after every round and that the strategy's view of its orders matches the engine's book

  Removing the size clipping fails four tests.

**Alternatives.**
- **Full Avellaneda–Stoikov** (reservation price and optimal spread from γ, σ, k and time to close). More parameters to estimate, and the volatility estimate adds model risk; the linear skew captures the inventory effect that M5.5 measures.
- **Quote at the touch (join the best bid/ask) instead of mid ± spread.** Simpler, but the spread would be set by the market, not by the strategy, which removes the main parameter to study.
- **Soft limits only (stronger skew near the limit).** It doesn't *guarantee* the bound; a hard clip does.
- **Cancel/replace on every requote.** Simpler, but it would throw away queue priority every time, and in a price-time book that decides whether you get filled at all.

### M5.4 Fill model: strategy orders in the replay's engine

**Chosen.** `Replayer::submit(OrderMsg)` (Python: `ItchReplay.submit`) puts strategy orders (IDs in [2⁶², 2⁶³)) into the same engine as the replayed feed, in matching mode. Full description and assumptions: [BACKTEST.md](BACKTEST.md#fill-model).

- **Executions:** the feed execution's market order now meets strategy quotes first when they are better priced or earlier in the queue. The executed feed order is then reduced by what the strategy took, so it executes exactly what the feed says. **Our fill is additional volume (no market impact)**, and the feed's book stays identical to Nasdaq's.
- **Priority among feed orders only:** the "front of the queue / best price" test for an execution skips strategy orders. Without that, any quote inside the spread would turn every later execution on that side into a priority exception and the strategy would never be filled. Cost without a strategy: the loops stop at their first step.
- **Feed orders priced through a quote:** a synthetic aggressor (`2⁶³ | ref`, sized at most the quotes' total so it never rests) fills the crossed quotes best-first; any remainder of those quotes is cancelled (it's priced through the market); the feed order then rests in full. Ignoring these would drop exactly the fills a market maker regrets most (the price moving through its quote), biasing P&L upward: 3,045 of 10,493 AAPL fills are of this kind.
- **Guard rails in `submit`:** matching mode only; strategy ID range; no market orders; a limit that would cross the book is rejected (post-only). Any of those would let the strategy take the feed's liquidity and desynchronise the replay. Rejects of strategy messages (e.g. cancelling a quote that just filled) are counted separately and aren't violations. The report gets a strategy section only when a strategy took part, so existing golden outputs are unchanged.
- **Python side:**
  - `MarketMaker.requote` now sends all cancels before any new order (after a jump, a new bid could otherwise meet the strategy's own stale ask), and can `reconcile` against the book (`lookup=replay.order`) to drop quotes the replay cancelled.
  - The driver computes the market from the feed's orders only (`feed_best`): quoting around a mid that includes your own quotes would be self-referential.
- **Evidence:**
  - Strategy-free and strategy runs of the AAPL day have identical feed statistics.
  - Stepping both side by side, the feed's top 10 levels (strategy quantity removed) were identical at all 46,802 one-second comparisons. A first run showed 31 differences; the cause was the *comparison* reading the strategy's view before reconciling, not the replay.
  - Ten C++ unit tests (behind/ahead in the queue, better price, exceptions, crossing adds and replaces, validation, report) and five Python tests on the fixture.
  - Removing the top-up, or restoring the old priority check, fails two and four tests respectively.

**Alternatives.**
- **Strategy fills consume the feed order's execution** (the aggressor's size is fixed, so our fill takes from the historical counterparty). More conservative about volume, but the replayed book then diverges from Nasdaq's (the feed order keeps shares the feed says are gone), and later messages stop making sense.
- **A rule-based fill model in Python** ("filled when the market trades through my price", optionally with a queue estimate). Ignores the engine, which the spec requires, and has to approximate queue position that the engine knows exactly.
- **Ignoring feed orders priced through a quote.** Simpler, but biased: it drops the adverse fills.
- **Letting the strategy take liquidity.** Not supported: the replay can't express an aggressor that wasn't in the data without inventing impact. A market-making strategy is passive by design.

### M5.5 Backtest metrics

**Chosen.** `python/lob_backtest/metrics.py`; definitions in [BACKTEST.md](BACKTEST.md#metrics).

- **Average-cost P&L accounting** (realised on reduction, unrealised against average cost). Its sum equals cash + inventory × mid by construction, which a test asserts on a random fill sequence. The split matters for reading results: realised P&L alone would hide a losing position still open, and mark-to-market alone wouldn't show whether losses came from round trips or from the final inventory.
- **Spread capture vs inventory P&L.** Edge per fill = signed distance from the mid *just before* the fill. This separates "did the strategy earn the spread?" from "did holding inventory cost it?", which is the question a market maker's P&L is about.
- **Exact markouts from a second, strategy-free replay.** The backtest only stops every `step_ms`, so the mid one second after a fill isn't available there. A reconstruction replay with checks off, stepped to each `t − 1 ns` and `t + h` in sorted order, gives the exact feed mid at every query (31k queries for AAPL in 0.25 s). It's valid because M5.4 showed the strategy-free book equals the feed side of the backtest's book.
- **Share-weighted per-share figures** (edge, markouts, P&L per share), so a 5-share fill doesn't count as much as a 100-share one.
- **Tests:**
  - average cost through adds, reductions and flips
  - realised + unrealised = mark-to-market for several marks
  - max drawdown
  - mids at known fixture times
  - edge and markouts of hand-built buy and sell fills worked out from the fixture's book by hand
  - the accounting identities on a fixture backtest

  Dropping the average-cost reset on a flip, or the markout sign, fails tests.

**Alternatives.**
- **FIFO lot accounting.** It gives the same total but different realised/unrealised splits. Average cost is standard for market-making inventory, where the order of lots has no meaning.
- **Markouts from the 1 s samples** (`merge_asof` to the next step). Simpler, but ±1 s error on a 1 s horizon is meaningless.
- **Markouts against the next trade price.** Noisy (bid/ask bounce); the mid is the standard reference.
- **Sharpe ratio.** One trading day of intraday P&L isn't a meaningful sample for an annualised ratio. Drawdown and inventory statistics describe this day's risk without pretending otherwise.

### M5.6 Experiments

**Chosen.** `lob_backtest/experiments.py` (one full-day backtest → one row of metrics), `lob_backtest/plots.py` (matplotlib, headless) and `python/experiments/run_experiments.py`, which runs every experiment and writes `results/*.csv` plus experiment-named PNGs. 26 backtests in ~22 s, byte-identical tables on rerun.

- **Grid: half-spread {1, 2, 3, 5}¢ × limit {250, 500, 1,000, 2,000}**, as the spec asks, with the **skew scaled to the limit** (a fixed $0.01 reservation shift at the limit). With a fixed per-share skew, a bigger limit would also mean a much stronger maximum skew, and the grid would mix two effects. The M5.5 default (0.02 per share) was so small that the limit did all the work, so skew also gets its own sweep.
- **Two one-parameter sweeps around a base fixed in advance** (1¢, limit 1,000): skew, and requote interval. The base is the default, not the grid's best cell. Picking the best of 16 on the same day and then tuning around it would be overfitting one day of data.
- **Charts follow one visual system**:
  - a validated colour-blind-safe categorical order, plus marker shapes as a second cue
  - legends below the plot area and direct labels where the lines are furthest apart
  - one y-axis per chart: inventory and P&L are two stacked panels, not a dual axis
  - true minus signs on money (−$1,000)
  - every chart checked by eye for collisions after rendering; two layouts were fixed that way

  Every chart's data is committed as CSV next to it. PNG metadata carries only the matplotlib version; there are no dates anywhere in `results/`.
- **A ctest runs the whole pipeline on the fixture** (`--quick`, 9 tiny backtests) so the scripts and plotting can't rot.

**Alternatives.**
- **Optimising parameters (search for the best cell).** One day, in-sample: the "optimum" would describe noise. The grid is for understanding the trade-offs, not for picking a winner.
- **Interactive charts (HTML).** The deliverable is committed plots referenced from Markdown; static PNGs render on GitHub and in PDFs.
- **Parallel runs (multiprocessing).** 22 s doesn't need it.

### M5.7 Backtest write-up

**Chosen.** [BACKTEST.md](BACKTEST.md) leads with a summary and the most explanatory chart (spread capture vs inventory P&L). Then it gives setup, fill model, assumptions, metrics, every experiment with its table and chart, a reasoned "why it lost money", suggestions for what would change it, and the limitations of the study.

- **Every number in the write-up comes from a committed table** in `results/`, regenerated by one script. The time-of-day breakdown was added as a table (`pnl_by_time_of_day.csv`) rather than stated from eyeballing the chart.
- **Rebates are shown as separate arithmetic, not folded into the P&L.** The fee schedule is tier-dependent and wasn't modelled. Mixing an assumed credit into the backtest would make the main number depend on a guess; a side table shows that it changes break-even only for the widest setting.
- **Negative results reported as found.** No parameter was profitable; the write-up explains why with measured evidence (edge vs markouts, crossing-fill share, time-of-day concentration) instead of searching the grid for a winner.
- **Suggestions are listed, not built** (signals, event-aware quoting, multi-day evaluation), per the project's scope rule.

## M6: Polish

### M6.1 README

**Chosen.** The README follows the ten-part structure set at the start: overview, features, architecture, milestones, build and run, benchmarks, backtest results, design decisions, data, limitations. It's written as the front page, so each section leads with a result or command and links to the detailed doc.

- **Only measured numbers.** The benchmark table shows final values with the configuration, throughput, p50, p99 and p99.9 columns. An earlier estimated throughput for the matching stream was replaced by a fresh interleaved measurement (21.1M msg/s, the same as the reconstruction stream). Ranges are given where repeated runs differ, and the two queue rows say when they were measured.
- **Design decisions as one-line bullets with deep links** into DESIGN.md (a script generated the GitHub anchors).
- **Limitations separated from "what I'd add next",** including what a production engine would need that this one deliberately doesn't have (multi-symbol routing, amend, self-trade prevention, gateway, persistence).
- **Checked mechanically:** all 39 relative links in the README and docs resolve (files and anchors), and there are no dates.

### M6.2 Formatting, dead code, naming, warnings

**Chosen.**
- **clang-format 23 over all 62 C++ files** with the repo's `.clang-format` (LLVM-based, 100 columns, 4-space indent, regrouped includes). 47 files changed, layout only.
  - All five presets rebuild warning-free and pass every test, which also shows that every header includes what it uses: regrouping reorders includes, and nothing broke.
  - An earlier `--dry-run` check had reported nothing to change; the check itself was wrong. Diffing clang-format's output against each file found the real count.
- **Dead code:** a script counted references to every function, type and constant declared in the library, and separately listed public API used only by tests.
  - The one genuinely dead piece, `LatencyHistogram::merge` (no harness merges histograms), was removed with its test.
  - Kept deliberately: `OrderBook::pool_bytes_reserved` and `OrderMapper::live_orders`, diagnostics used to measure documented results (the pool's 4.5 MiB footprint, the mapper's 42,774-order peak).
  - An AST scan of the Python code found no unused imports or functions; the scan was first checked to catch a planted unused import.
- **Naming:**
  - Scans for camelCase functions, non-PascalCase types and non-`k` constants found two test constants (`S1`, `S2` → `kQuote1`, `kQuote2`).
  - Private class members already use a trailing underscore; fields of small nested structs don't, by convention.
- **Warnings:** zero under the project's `-Wall -Wextra -Wpedantic` in debug, release, asan, tsan and python. A one-off full build with `-Wshadow` also reported zero in the project's own code. It wasn't added to the permanent flags, which stay as specified.

### M6.3 Continuous integration

**Chosen.** `.github/workflows/ci.yml`: on every push and pull request, Ubuntu 24.04 builds and tests the `debug` and `tsan` presets with GCC and Clang (four jobs, `fail-fast: false` so one failure doesn't hide the others). Tests that need the non-redistributed ITCH day skip themselves; the rest run on committed fixtures.

- **TSan on recent Ubuntu kernels** needs `vm.mmap_rnd_bits=28`: newer kernels randomise mmap addresses with more bits than TSan's shadow layout allows, and every TSan binary would abort with "unexpected memory mapping".
- **Checked before any push.** The workflow's steps were replayed in Ubuntu 24.04 containers with Ubuntu's own GCC 13.3 and Clang 18.1, on ARM64 natively and on x86-64 under emulation (GitHub's runners are x86-64). Until then the project had only been built with Apple Clang. That surfaced four real issues:
  1. **`-Wmissing-field-initializers`** (GCC 13, Clang 18): a designated initializer omitted `std::optional` fields that had no default member initializer. Fixed by giving them `{}` defaults.
  2. **`-Wcomment`** (GCC): a usage example in a `//` comment ended lines with `\`, which splices the next line into the comment.
  3. **`-Wunused-result`** (GCC with glibc): glibc marks `fread` must-use, and GCC deliberately ignores a `(void)` cast. The test now asserts on the result.
  4. **A platform-dependent "deterministic" random stream (x86-64 only).** The differential test's generator built messages as `limit(id, side(), uniform(...), qty(), ts)`, with several random draws as arguments of one call. **C++ leaves argument evaluation order unspecified**: Clang and GCC on ARM64 evaluated left to right, GCC on x86-64 right to left, so the same seed gave different streams. The differential tests still passed (engine and reference saw the same stream), but the test pinning the stream's hash, written for exactly this, failed on x86-64. Every draw is now its own statement in left-to-right order, so the pinned stream is unchanged and identical on all platforms.

  After the fixes, 0 warnings and every test passes in all four CI combinations on ARM64, in debug with GCC and Clang on x86-64, and in every local preset.
- **No status badge in the README:** it needs the repository's GitHub URL, which the repo doesn't know. It's a one-line addition once the repo is pushed.

**Alternatives.**
- **macOS runners as well.** Already covered locally on every change; Linux runners are faster and cheaper, and Linux is where the portability risk was.
- **A clang-format check in CI.** Different clang-format versions format slightly differently: the local version is 23, Ubuntu 24.04 ships 18. Enforcing format in CI would need a pinned clang-format, so it's left as a suggestion.
- **Release and asan presets in CI.** The spec asks for debug and tsan; release adds `-march=native`, which is meaningless on shared runners, and asan is covered locally.
