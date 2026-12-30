# ari run --headless in real pipelines (docs/roadmap/ARIADNE_STDIO.md 5.4, IO-3), run by CMake so
# that it needs no shell on any system:
#   cmake -DARI=<ari> -DDOCS=<src/ari/tests> -DWORK=<a folder> -P stdio_pipeline.cmake
#   - a file through two of ari's cat, byte for byte;
#   - a writer that never ends, into a reader that leaves after a line: the writer ends too, with
#     128 + SIGPIPE's 13 on every system;
#   - an empty stdin.
cmake_minimum_required(VERSION 3.20)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

execute_process(COMMAND "${ARI}" info OUTPUT_VARIABLE _info ERROR_QUIET)
if(NOT _info MATCHES "terminal backend \\(FTXUI\\) +yes" OR
   NOT _info MATCHES ".ari loader \\(yaml-cpp\\) +yes")
  message(STATUS "skipped: ari was built without FTXUI or yaml-cpp")
  return()
endif()

# Some 180 KB, more than a pipe and a stdout hold: UTF-8, an empty line, a CRLF, an escape
# sequence, and a last line with no newline.
string(ASCII 27 _esc)
string(ASCII 13 _cr)
set(_block "")
foreach(_i RANGE 1 100)
  string(APPEND _block "line ${_i} of a block, café 日本 ${_esc}[31mred${_esc}[0m\n\ncrlf${_cr}\n")
endforeach()
string(REPEAT "${_block}" 30 _text)
file(WRITE "${WORK}/in.txt" "${_text}the end")

set(_cat "${ARI}" run --headless "${DOCS}/stdio_cat.ari")
execute_process(COMMAND ${_cat} COMMAND ${_cat} INPUT_FILE "${WORK}/in.txt"
                OUTPUT_FILE "${WORK}/out.txt" ERROR_VARIABLE _err RESULTS_VARIABLE _ended
                TIMEOUT 240)
if(NOT _ended STREQUAL "0;0")
  message(FATAL_ERROR "cat | cat ended with ${_ended}: ${_err}")
endif()
file(SHA256 "${WORK}/in.txt" _in)
file(SHA256 "${WORK}/out.txt" _out)
if(NOT _in STREQUAL _out)
  file(SIZE "${WORK}/in.txt" _in_size)
  file(SIZE "${WORK}/out.txt" _out_size)
  message(FATAL_ERROR "cat | cat changed its input (${_in_size} bytes in, ${_out_size} out)")
endif()

# The binary mode: the same through a cat that reads chunks rather than lines.
execute_process(COMMAND "${ARI}" run --headless --stdin-bytes "${DOCS}/stdio_cat.ari"
                INPUT_FILE "${WORK}/in.txt" OUTPUT_FILE "${WORK}/bytes.txt" ERROR_VARIABLE _err
                RESULT_VARIABLE _ended TIMEOUT 240)
file(SHA256 "${WORK}/bytes.txt" _out)
if(NOT _ended STREQUAL "0" OR NOT _in STREQUAL _out)
  message(FATAL_ERROR "--stdin-bytes: ended with ${_ended}, ${_err}")
endif()

execute_process(COMMAND "${ARI}" run --headless "${DOCS}/stdio_yes.ari"
                COMMAND "${ARI}" run --headless "${DOCS}/stdio_head1.ari"
                OUTPUT_VARIABLE _head ERROR_VARIABLE _err RESULTS_VARIABLE _ended TIMEOUT 240)
if(NOT _head STREQUAL "y\n" OR NOT _ended STREQUAL "141;0")
  message(FATAL_ERROR "yes | head -1 gave '${_head}' and ended with ${_ended}: ${_err}")
endif()

file(WRITE "${WORK}/empty.txt" "")
execute_process(COMMAND ${_cat} INPUT_FILE "${WORK}/empty.txt" OUTPUT_VARIABLE _none
                ERROR_VARIABLE _err RESULT_VARIABLE _ended TIMEOUT 240)
if(NOT _none STREQUAL "" OR NOT _ended STREQUAL "0")
  message(FATAL_ERROR "an empty stdin gave '${_none}' and ended with ${_ended}: ${_err}")
endif()
message(STATUS "pipelines passed")
