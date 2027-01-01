# arigl run in a window, in a pipe (ctest arigl_run_stdio_pipe):
#   cmake -DARIGL=<arigl> -DDOCS=<dir> -DWORK=<dir> -P window_stdio.cmake
# The document's bytes and nothing else reach stdout, its input comes from stdin, and a mounted
# module's lines go to stderr, labelled. Files, so that no line end is translated on the way.
if(CMAKE_HOST_UNIX AND NOT CMAKE_HOST_APPLE AND "$ENV{DISPLAY}" STREQUAL "")
  message(STATUS "SKIP: no DISPLAY to open a window on")
  return()
endif()
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/in.txt" "one\ntwo; no newline")
execute_process(COMMAND "${ARIGL}" run --width 320 --height 240 "${DOCS}/window_stdio.ari"
                INPUT_FILE "${WORK}/in.txt" OUTPUT_FILE "${WORK}/out.txt"
                ERROR_FILE "${WORK}/err.txt" RESULT_VARIABLE status TIMEOUT 90)
file(READ "${WORK}/err.txt" err)
if(NOT status EQUAL 3)
  message(FATAL_ERROR "arigl ended with ${status}\n${err}")
endif()
file(READ "${WORK}/out.txt" out HEX)
string(HEX "\"from init\" 1\n" want)
file(READ "${WORK}/in.txt" in HEX) # as it was written: file(WRITE) gives Windows a CRLF
string(APPEND want "${in}")
if(NOT out STREQUAL want)
  file(READ "${WORK}/out.txt" text)
  message(FATAL_ERROR "stdout has\n${text}\n(${out})\nnot\n${want}\nstderr:\n${err}")
endif()
foreach(line "\"an error\"\n" "[includes.kid] a module's\n" "[includes.kid] \"from init\" 1\n")
  string(FIND "${err}" "${line}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "stderr has no ${line} in\n${err}")
  endif()
endforeach()
message(STATUS "arigl's window passes its document's bytes through")

# A reader that leaves closes the document's stdout, not its window: the document ends by itself.
execute_process(COMMAND "${ARIGL}" run --width 320 --height 240 "${DOCS}/window_reader_left.ari"
                COMMAND "${CMAKE_COMMAND}" -E true
                RESULTS_VARIABLE statuses OUTPUT_QUIET ERROR_VARIABLE err TIMEOUT 90)
if(NOT statuses STREQUAL "4;0")
  message(FATAL_ERROR "with its reader gone, arigl and the reader ended with ${statuses}\n${err}")
endif()
