cmake_minimum_required(VERSION 3.24)

# Version follows milestones: M1 = 0.1.0 ... M6 = 1.0.0
project(lob
  VERSION 1.0.0
  DESCRIPTION "Low-latency limit order book and matching engine"
  LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
set(LOB_SANITIZER "" CACHE STRING "Sanitizer to enable: '', 'address', or 'thread'")
set_property(CACHE LOB_SANITIZER PROPERTY STRINGS "" address thread)

option(LOB_NATIVE_ARCH "Tune Release builds for the host CPU" ON)
option(LOB_BUILD_TESTS "Build unit tests (fetches GoogleTest)" ${PROJECT_IS_TOP_LEVEL})
option(LOB_BUILD_BENCHMARKS "Build benchmarks (fetches Google Benchmark)" ${PROJECT_IS_TOP_LEVEL})
option(LOB_BUILD_PYTHON "Build the pybind11 module 'lob' (fetches pybind11; see the python preset)" OFF)

# ---------------------------------------------------------------------------
# Shared compile settings (linked by every project target)
# ---------------------------------------------------------------------------
add_library(lob_options INTERFACE)
add_library(lob::options ALIAS lob_options)

# Propagate C++20 to every consumer (CMAKE_CXX_STANDARD alone is directory-scoped).
target_compile_features(lob_options INTERFACE cxx_std_20)
target_compile_options(lob_options INTERFACE -Wall -Wextra -Wpedantic)

# Release: -O3 plus a native-CPU flag. Apple Silicon/ARM uses -mcpu, x86 uses -march.
include(CheckCXXCompilerFlag)
if(LOB_NATIVE_ARCH)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64|ARM64)$")
    set(LOB_NATIVE_FLAG -mcpu=native)
  else()
    set(LOB_NATIVE_FLAG -march=native)
  endif()
  check_cxx_compiler_flag(${LOB_NATIVE_FLAG} LOB_HAS_NATIVE_FLAG)
  if(LOB_HAS_NATIVE_FLAG)
    target_compile_options(lob_options INTERFACE $<$<CONFIG:Release>:${LOB_NATIVE_FLAG}>)
  else()
    message(WARNING "${LOB_NATIVE_FLAG} not supported by this compiler; skipping")
  endif()
endif()
target_compile_options(lob_options INTERFACE $<$<CONFIG:Release>:-O3>)

# Sanitizers: applied to compile and link so test binaries get the runtime.
if(LOB_SANITIZER STREQUAL "address")
  set(LOB_SAN_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
elseif(LOB_SANITIZER STREQUAL "thread")
  set(LOB_SAN_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
elseif(NOT LOB_SANITIZER STREQUAL "")
  message(FATAL_ERROR "Unknown LOB_SANITIZER='${LOB_SANITIZER}' (use '', 'address' or 'thread')")
endif()
if(LOB_SAN_FLAGS)
  target_compile_options(lob_options INTERFACE ${LOB_SAN_FLAGS})
  target_link_options(lob_options INTERFACE ${LOB_SAN_FLAGS})
endif()

# ---------------------------------------------------------------------------
# Core library
# ---------------------------------------------------------------------------
add_library(lob STATIC
  src/order_book.cpp
  src/matching_engine.cpp
  src/csv_parser.cpp
  src/invariants.cpp
  src/itch_framing.cpp
  src/itch_decoder.cpp
  src/replay.cpp
  src/order_mapper.cpp
  src/node_pool.cpp
)
add_library(lob::lob ALIAS lob)
target_include_directories(lob PUBLIC ${PROJECT_SOURCE_DIR}/include)
# PUBLIC so consumers (apps, tests) get the same standard, warnings and sanitizer flags.
target_link_libraries(lob PUBLIC lob::options)

# ---------------------------------------------------------------------------
# Apps, tests, benchmarks and the Python module.
# ---------------------------------------------------------------------------
enable_testing()
add_subdirectory(apps)
if(LOB_BUILD_TESTS)
  add_subdirectory(tests)
endif()
if(LOB_BUILD_BENCHMARKS)
  add_subdirectory(bench)
endif()
if(LOB_BUILD_PYTHON)
  add_subdirectory(python)
endif()

message(STATUS "lob ${PROJECT_VERSION} | build type: ${CMAKE_BUILD_TYPE} | sanitizer: '${LOB_SANITIZER}'")
