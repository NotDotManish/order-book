#pragma once

// Platform constants.

#include <cstddef>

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

} // namespace lob
