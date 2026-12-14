#pragma once

// Platform constants.

#include <cstddef>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace lob {

// Cache-line size used for padding and alignment, to stop data written by
// different threads from sharing a line (false sharing).
//
// A project constant rather than std::hardware_destructive_interference_size,
// which is missing from some standard libraries, may differ between compiler
// versions (an ABI hazard), and reports 64 on Apple Silicon where the L2 line
// that cores exchange is 128 bytes.
#if defined(__APPLE__) && defined(__aarch64__)
inline constexpr std::size_t kCacheLine = 128;
#else
inline constexpr std::size_t kCacheLine = 64;
#endif

// CPU hint inside a spin-wait loop: tells the core this is a busy-wait, so it
// can save power and yield pipeline resources to a sibling hardware thread
// (x86 `pause`, ARM `yield`). Not a thread yield; the OS is not involved.
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#elif defined(__aarch64__) || defined(__arm__)
    asm volatile("yield" ::: "memory");
#endif
}

} // namespace lob
