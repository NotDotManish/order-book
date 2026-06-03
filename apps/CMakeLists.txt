add_executable(csv_driver csv_driver.cpp)
target_link_libraries(csv_driver PRIVATE lob::lob)

# Golden test: hand-written order file -> exact expected output.
set(LOB_ORDER_FIXTURES ${PROJECT_SOURCE_DIR}/data/fixtures/orders)
add_test(NAME csv_driver.basic
  COMMAND ${CMAKE_COMMAND}
    -DEXE=$<TARGET_FILE:csv_driver>
    -DINPUT=${LOB_ORDER_FIXTURES}/basic.csv
    -DEXPECTED=${LOB_ORDER_FIXTURES}/basic.expected
    -P ${PROJECT_SOURCE_DIR}/cmake/golden_test.cmake)
