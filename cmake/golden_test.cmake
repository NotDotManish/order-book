# Runs EXE on INPUT and compares stdout with the EXPECTED file byte for byte.
# Usage: cmake -DEXE=... -DINPUT=... -DEXPECTED=... -P golden_test.cmake

execute_process(
  COMMAND ${EXE} ${INPUT}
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
