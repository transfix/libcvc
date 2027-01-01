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
foreach(how "ends" "raise")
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
if("--headless" IN_LIST RUN)
  execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_tail.ari"
                  COMMAND "${CMAKE_COMMAND}" -E true
                  RESULTS_VARIABLE statuses OUTPUT_QUIET ERROR_VARIABLE err TIMEOUT 60)
  if(NOT statuses STREQUAL "141;0" OR NOT err STREQUAL "")
    message(FATAL_ERROR "with its reader gone, it ended with ${statuses} and said\n${err}")
  endif()
endif()
message(STATUS "a Python program's last lines come out")
