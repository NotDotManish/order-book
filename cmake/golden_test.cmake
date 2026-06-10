# Runs EXE on INPUT (or with the argument list ARGS) and compares stdout with
# the EXPECTED file byte for byte.
# Usage: cmake -DEXE=... -DINPUT=...|-DARGS=a;b;c -DEXPECTED=... -P golden_test.cmake

if(NOT DEFINED ARGS)
  set(ARGS ${INPUT})
endif()

execute_process(
  COMMAND ${EXE} ${ARGS}
  OUTPUT_VARIABLE actual
  ERROR_VARIABLE stderr
  RESULT_VARIABLE rc)

if(NOT rc EQUAL 0)
  message(FATAL_ERROR "${EXE} exited with ${rc}\n${stderr}")
endif()

file(READ ${EXPECTED} expected)
if(NOT actual STREQUAL expected)
  message(FATAL_ERROR "Output differs from ${EXPECTED}\n--- actual ---\n${actual}")
endif()
