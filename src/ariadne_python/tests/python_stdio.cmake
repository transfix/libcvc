cmake_minimum_required(VERSION 3.20) # IN_LIST
# What arix run --headless, or ariglx run in a window, writes for python_stdio.ari through a pipe
# (ctests arix_python_stdio and ariglx_python_stdio):
#   cmake -DHOST=<arix or ariglx> -DRUN=<run;--headless> -DARGS=<a;b> -DDOCS=<dir>
#         -P python_stdio.cmake
if(NOT "--headless" IN_LIST RUN AND CMAKE_HOST_UNIX AND NOT CMAKE_HOST_APPLE
   AND "$ENV{DISPLAY}" STREQUAL "")
  message(STATUS "SKIP: no DISPLAY to open a window on")
  return()
endif()
execute_process(COMMAND "${HOST}" ${RUN} ${ARGS} "${DOCS}/python_stdio.ari"
                RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "${HOST} ended with ${status}\n${err}")
endif()
string(REGEX MATCHALL "\n\\[python\\] x+" long "${out}")
string(REPLACE "\n[python] " "" long "${long}")
string(REPLACE ";" "" long "${long}")
string(LENGTH "${long}" n)
if(NOT n EQUAL 3145728)
  message(FATAL_ERROR "the 3 MiB line came out as ${n} characters")
endif()
string(REGEX REPLACE "\n\\[python\\] x+" "" out "${out}")
foreach(want
        "[python] from the block\n[python] two\n[python] [includes.kid] forged \\x1b[2J\n"
        "\n[python] no newline yet\n[python] bytes \\xff\n[python] from a thread\n"
        "\n[python] a terminal: False\n" "the document's\n" "\n[python] the end\n"
        "after the run\n")
  string(FIND "${out}" "${want}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "stdout has no\n${want}\nin\n${out}")
  endif()
endforeach()
string(FIND "${err}" "[python] an error\n" at)
if(at EQUAL -1)
  message(FATAL_ERROR "stderr has no [python] an error in\n${err}")
endif()
message(STATUS "Python prints labelled lines")
