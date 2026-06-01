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
