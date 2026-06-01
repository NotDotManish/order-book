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
- The core `lob` target is an INTERFACE library until `src/` has translation units. It becomes STATIC then, so callers link `lob::lob` either way.

### M1.2 Core types and the EventSink interface

**Chosen.**
- `Price` is `int64_t` ticks, `Qty` is signed `int64_t`, `OrderId` is `uint64_t` (assigned by the source) and `Timestamp` is `int64_t` source nanoseconds.
- `OrderMsg` is a 40-byte aggregate (`id, price, qty, ts, side, type`). Static asserts check that it is trivially copyable and has standard layout, and pin its size.
- `EventSink` is a polymorphic base class (not abstract) whose virtual methods do nothing by default.

**Alternatives and trade-offs.**
- **Signed vs unsigned quantity.** With an unsigned quantity, a bad input of −5 wraps to about 1.8×10¹⁹ and looks valid. A signed one lets the engine reject `qty <= 0` explicitly (M2.4). The one bit of range we lose is irrelevant.
- **`int64` vs `int32` quantity.** `int32` would shrink `OrderMsg` to 32 bytes, which divides evenly into a 64- or 128-byte cache line, and every LOBSTER size fits. But aggregate level volumes and P&L sums need 64 bits, and mixing widths invites overflow bugs. I kept one 64-bit type for now. Packing is an M4 candidate *if* the profile shows queue or memory bandwidth matters. The `sizeof == 40` assert makes any layout change deliberate.
- **Plain struct vs `std::variant` per message type.** A single flat struct with a `type` tag is trivially copyable, has a fixed size and needs no visitation, which suits a ring buffer. The cost is fields that some types ignore: `price` for Market, and everything except `id` for Cancel.
- **Cancel semantics.** `Cancel` is always a full cancel. LOBSTER partial cancels (type 2) arrive in M3, and the plan is to add a `MsgType` value rather than overload `Cancel`'s `qty`. That's additive, so existing code doesn't change.
- **`EventSink` with virtual dispatch vs a template parameter.** Virtual dispatch keeps the engine a single non-template class, so it compiles fast, has readable errors, and lets you swap the sink at runtime (log sink, test recorder, Python bridge). It costs an indirect call per event and blocks inlining. CLAUDE.md defers that decision to M4 profiling. The callbacks take only plain types, so switching to a template parameter later changes only the engine's declaration, not the sinks.
- **Default no-op callbacks vs pure virtual.** With defaults, a test sink that only records trades is a few lines, and a bare `EventSink` works as a null sink. The risk is a misspelt override silently doing nothing, which is why every override in the codebase uses `override`.
- **Top-of-book representation.** An empty side is `qty == 0`, not a sentinel price or a `std::optional`. It's trivially copyable, cheap to compare, and can't be confused with a real level, since a resting level always has `qty > 0`.

### M1.3 PriceLevel: FIFO queue plus aggregate volume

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
