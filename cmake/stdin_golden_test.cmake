# Runs EXE ARG with INPUT on stdin and compares stdout with EXPECTED byte for byte
# (binary-safe). Usage: cmake -DEXE=... -DARG=... -DINPUT=... -DEXPECTED=... -DOUT=... -P stdin_golden_test.cmake

execute_process(
  COMMAND ${EXE} ${ARG}
  INPUT_FILE ${INPUT}
  OUTPUT_FILE ${OUT}
  ERROR_VARIABLE stderr
  RESULT_VARIABLE rc)

if(NOT rc EQUAL 0)
  message(FATAL_ERROR "${EXE} exited with ${rc}\n${stderr}")
endif()

execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${OUT} ${EXPECTED} RESULT_VARIABLE diff)
if(NOT diff EQUAL 0)
  message(FATAL_ERROR "Output ${OUT} differs from ${EXPECTED}\n${stderr}")
endif()
