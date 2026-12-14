include(FetchContent)

FetchContent_Declare(googlebenchmark
  URL https://github.com/google/benchmark/archive/refs/tags/v1.9.1.tar.gz
  URL_HASH SHA256=32131c08ee31eeff2c8968d7e874f3cb648034377dfc32a4c377fa8796d84981
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BENCHMARK_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googlebenchmark)

add_executable(engine_bench engine_bench.cpp)
target_link_libraries(engine_bench PRIVATE lob::lob benchmark::benchmark)
# Reuses the seeded generator from the differential test.
target_include_directories(engine_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(engine_bench PRIVATE
  LOB_DEFAULT_ITCH_FILE="${PROJECT_SOURCE_DIR}/data/raw/itch/AAPL.itch")

# Smoke test: every synthetic benchmark runs once and its workload checks pass,
# so the benchmark code cannot rot. (Not a performance test.)
add_test(NAME engine_bench.smoke
  COMMAND engine_bench --benchmark_filter=Synthetic --benchmark_min_time=1x)

add_executable(pipeline_bench pipeline_bench.cpp)
target_link_libraries(pipeline_bench PRIVATE lob::lob benchmark::benchmark)
target_compile_definitions(pipeline_bench PRIVATE
  LOB_DEFAULT_ITCH_FILE="${PROJECT_SOURCE_DIR}/data/raw/itch/AAPL.itch")

add_executable(latency_bench latency_bench.cpp)
target_link_libraries(latency_bench PRIVATE lob::lob)
target_include_directories(latency_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_definitions(latency_bench PRIVATE
  LOB_DEFAULT_ITCH_FILE="${PROJECT_SOURCE_DIR}/data/raw/itch/AAPL.itch")
# The latency harness refuses to run outside Release builds, so only test it there.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  add_test(NAME latency_bench.smoke COMMAND latency_bench --smoke)
endif()
