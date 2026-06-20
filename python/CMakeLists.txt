include(FetchContent)

FetchContent_Declare(pybind11
  URL https://github.com/pybind/pybind11/archive/refs/tags/v2.13.6.tar.gz
  URL_HASH SHA256=e08cb87f4773da97fa7b5f035de8763abc656d87d5773e62f6da0587d1f0ec20
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
# Find Python with CMake's modern FindPython, honouring Python_EXECUTABLE (the
# python preset points it at .venv), so the module matches the venv's ABI.
set(PYBIND11_FINDPYTHON ON CACHE BOOL "" FORCE)
# (pybind11 2.13's own CMakeLists prints a cmake_minimum_required deprecation
# notice at configure time; it is upstream and harmless.)
FetchContent_MakeAvailable(pybind11)

# The module links the static lob library into a shared object.
set_target_properties(lob PROPERTIES POSITION_INDEPENDENT_CODE ON)

pybind11_add_module(lob_python bindings.cpp)
set_target_properties(lob_python PROPERTIES
  OUTPUT_NAME lob
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(lob_python PRIVATE lob::lob)
target_compile_definitions(lob_python PRIVATE LOB_VERSION="${PROJECT_VERSION}")

if(LOB_BUILD_TESTS)
  add_test(NAME python.unittest
    COMMAND ${Python_EXECUTABLE} -m unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}/tests -v)
  set_tests_properties(python.unittest PROPERTIES
    # The compiled module (build dir) and the lob_backtest package (source dir).
    ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}:${CMAKE_CURRENT_SOURCE_DIR};LOB_FIXTURE_DIR=${PROJECT_SOURCE_DIR}/data/fixtures"
    DEPENDS lob_python)
  # The example script must keep working (on the committed fixture).
  add_test(NAME python.example_replay_day
    COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/examples/replay_day.py
      ${PROJECT_SOURCE_DIR}/data/fixtures/itch/basic_session.itch --symbol TEST)
  set_tests_properties(python.example_replay_day PROPERTIES
    ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}"
    PASS_REGULAR_EXPRESSION "matched exactly by the engine 4 \\(100.000%\\)")
  add_test(NAME python.example_backtest_day
    COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/examples/backtest_day.py
      ${PROJECT_SOURCE_DIR}/data/fixtures/itch/basic_session.itch --symbol TEST --size 50 --max-inventory 200)
  set_tests_properties(python.example_backtest_day PROPERTIES
    ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}:${CMAKE_CURRENT_SOURCE_DIR}"
    PASS_REGULAR_EXPRESSION " 0 violations")
  # The experiment pipeline (grid, sweeps, plots) on the fixture, written to the build dir.
  add_test(NAME python.experiments_quick
    COMMAND ${Python_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/experiments/run_experiments.py
      ${PROJECT_SOURCE_DIR}/data/fixtures/itch/basic_session.itch --symbol TEST --quick
      --out ${CMAKE_CURRENT_BINARY_DIR}/experiments_quick)
  set_tests_properties(python.experiments_quick PROPERTIES
    ENVIRONMENT "PYTHONPATH=${CMAKE_CURRENT_BINARY_DIR}:${CMAKE_CURRENT_SOURCE_DIR}"
    PASS_REGULAR_EXPRESSION "9 backtests")
endif()
