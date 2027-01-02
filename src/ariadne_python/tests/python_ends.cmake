cmake_minimum_required(VERSION 3.20) # IN_LIST
# What a Python program wrote before it ended with its host's loop never run, or raised (ctests
# arix_python_ends and ariglx_python_ends), through pipes:
#   cmake -DHOST=<arix or ariglx> -DRUN=<run;--headless> -DARGS=<a;b> -DDOCS=<dir>
#         -P python_ends.cmake
if(NOT "--headless" IN_LIST RUN AND CMAKE_HOST_UNIX AND NOT CMAKE_HOST_APPLE
   AND "$ENV{DISPLAY}" STREQUAL "")
  message(STATUS "SKIP: no DISPLAY to open a window on")
  return()
endif()
foreach(how "ends" "raise" "rewrap")
  execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_ends.py" ${how}
                  RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
  set(want_status 0)
  set(want_err "[python] from a thread\n")
  if(how STREQUAL "raise")
    set(want_status 1)
    list(APPEND want_err "[python] Traceback (most recent call last):\n"
         "[python] RuntimeError: boom\n")
  endif()
  if(NOT status EQUAL want_status)
    message(FATAL_ERROR "${how}: ended with ${status}, not ${want_status}\n${out}\n${err}")
  endif()
  if(NOT out STREQUAL "[python] a line\n[python] no newline\n")
    message(FATAL_ERROR "${how}: stdout has\n${out}\nstderr:\n${err}")
  endif()
  foreach(want IN LISTS want_err)
    string(FIND "${err}" "${want}" at)
    if(at EQUAL -1)
      message(FATAL_ERROR "${how}: stderr has no\n${want}\nin\n${err}")
    endif()
  endforeach()
endforeach()
# What it flushed is out before it has ended, a prompt with no newline too.
execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_ends.py" prompt
                INPUT_FILE "${DOCS}/python_ends.py"
                RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
if(NOT status EQUAL 0 OR NOT out STREQUAL "[python] 50%\n[python] Map name: \n")
  message(FATAL_ERROR "prompt: ended with ${status}; stdout has\n${out}\nstderr:\n${err}")
endif()
# Output that could not all be written is no success in silence: with a reader that left, 141, as a
# document's run ends; with one that stopped reading, how much was lost; with a full disk, both.
execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_ends.py" flood
                COMMAND "${CMAKE_COMMAND}" -E true
                RESULTS_VARIABLE statuses OUTPUT_QUIET ERROR_VARIABLE err TIMEOUT 60)
if(NOT statuses STREQUAL "141;0" OR err MATCHES "bytes of output")
  message(FATAL_ERROR "flood, its reader gone: ended with ${statuses} and said\n${err}")
endif()
execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_ends.py" flood
                COMMAND "${CMAKE_COMMAND}" -E sleep 20
                RESULTS_VARIABLE statuses OUTPUT_QUIET ERROR_VARIABLE err TIMEOUT 60)
if(NOT statuses STREQUAL "0;0" OR
   NOT err MATCHES "(^|\n)[a-z]+: [1-9][0-9]* bytes of output not written: nothing read them\n$")
  message(FATAL_ERROR "flood, its reader stopped: ended with ${statuses} and said\n${err}")
endif()
if(EXISTS "/dev/full")
  execute_process(COMMAND sh -c "exec \"$@\" > /dev/full" sh
                          "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_ends.py" flood
                  RESULT_VARIABLE status ERROR_VARIABLE err TIMEOUT 60)
  if(NOT status EQUAL 141 OR NOT err MATCHES "stdout: [^\n]+\n[a-z]+: [1-9][0-9]* bytes of output")
    message(FATAL_ERROR "flood, a full disk: ended with ${status} and said\n${err}")
  endif()
endif()
if("--headless" IN_LIST RUN)
  execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_tail.ari"
                  COMMAND "${CMAKE_COMMAND}" -E true
                  RESULTS_VARIABLE statuses OUTPUT_QUIET ERROR_VARIABLE err TIMEOUT 60)
  if(NOT statuses STREQUAL "141;0" OR NOT err STREQUAL "")
    message(FATAL_ERROR "with its reader gone, it ended with ${statuses} and said\n${err}")
  endif()
endif()
message(STATUS "a Python program's last lines come out")
