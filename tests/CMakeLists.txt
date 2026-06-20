include(FetchContent)

FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
  URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# GoogleTest does not get our warning flags (they live on lob::options), but it
# must get the sanitizer flags so ASan/TSan see fully instrumented code.
if(LOB_SAN_FLAGS)
  foreach(t gtest gtest_main)
    target_compile_options(${t} PRIVATE ${LOB_SAN_FLAGS})
  endforeach()
endif()

add_executable(lob_tests
  price_level_test.cpp
  order_book_test.cpp
  matching_limit_test.cpp
  matching_market_test.cpp
  cancel_test.cpp
  csv_parser_test.cpp
  reference_engine_test.cpp
  differential_test.cpp
  invariants_test.cpp
  edge_cases_test.cpp
  itch_framing_test.cpp
  reduce_test.cpp
  itch_decoder_test.cpp
  replay_test.cpp
  replay_validation_test.cpp
  replay_fixture_test.cpp
  latency_histogram_test.cpp
  spsc_queue_test.cpp
  order_mapper_test.cpp
  pipeline_test.cpp
  node_pool_test.cpp
  replay_strategy_test.cpp
)
target_link_libraries(lob_tests PRIVATE lob::lob GTest::gtest_main)
target_compile_definitions(lob_tests PRIVATE LOB_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/data/fixtures")

include(GoogleTest)
gtest_discover_tests(lob_tests DISCOVERY_TIMEOUT 30)
