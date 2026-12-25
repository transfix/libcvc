# Run `ari snapshot` as a ctest checks it (src/ari/CMakeLists.txt): `cmake -DARI=<binary>
# -DARGS=<a@@b@@...> [-DEXPECT1=<text> ... -DEXPECT8=<text>] [-DREJECT1=<text> -DREJECT2=<text>]
# -P run_snapshot.cmake`. The run must exit 0, and its output hold each EXPECTn as written (not a
# regex: a screen is full of brackets and dots) and no REJECTn. With -DGOLDEN=<file> its standard
# output must be that file's text, whole, both without carriage returns (FTXUI ends a line with
# CRLF, which a Windows console stream makes CR CR LF); CVC_UPDATE_GOLDEN=1 in the environment
# writes the file instead. The output is printed either way, so the test's
# SKIP_REGULAR_EXPRESSION sees it. ARGS separates arguments with "@@", since a ";" would split
# the -D value.
cmake_minimum_required(VERSION 3.15)
string(REPLACE "@@" ";" _args "${ARGS}")
# ari writes UTF-8; on Windows execute_process would otherwise decode it as the console's code page.
execute_process(COMMAND "${ARI}" ${_args}
                RESULT_VARIABLE _status OUTPUT_VARIABLE _out ERROR_VARIABLE _err TIMEOUT 60
                ENCODING UTF-8)
set(_all "${_out}${_err}")
message("${_all}")
if(NOT "${_status}" STREQUAL "0")
  message(FATAL_ERROR "ari exited with '${_status}'")
endif()
foreach(_n RANGE 1 8)
  if(DEFINED EXPECT${_n})
    string(FIND "${_all}" "${EXPECT${_n}}" _at)
    if(_at EQUAL -1)
      message(FATAL_ERROR "the snapshot has no '${EXPECT${_n}}'")
    endif()
  endif()
endforeach()
if(DEFINED GOLDEN)
  string(REPLACE "\r" "" _got "${_out}")
  if("$ENV{CVC_UPDATE_GOLDEN}" STREQUAL "1")
    # file(WRITE) would end its lines with CRLF on Windows; CONFIGURE writes LF. Its @VAR@ and
    # #cmakedefine are kept off the text by writing each "@" and "#" as a variable that holds it.
    set(_atsign "@")
    set(_hash "#")
    string(REPLACE "@" "@_atsign@" _text "${_got}")
    string(REPLACE "#" "@_hash@" _text "${_text}")
    file(CONFIGURE OUTPUT "${GOLDEN}" CONTENT "${_text}" @ONLY NEWLINE_STYLE LF)
    message("wrote ${GOLDEN}")
  else()
    file(READ "${GOLDEN}" _want)
    string(REPLACE "\r" "" _want "${_want}")
    if(NOT _got STREQUAL _want)
      message(FATAL_ERROR "the snapshot is not ${GOLDEN} (CVC_UPDATE_GOLDEN=1 rewrites it)")
    endif()
  endif()
endif()
foreach(_n RANGE 1 2)
  if(DEFINED REJECT${_n})
    string(FIND "${_all}" "${REJECT${_n}}" _at)
    if(NOT _at EQUAL -1)
      message(FATAL_ERROR "the snapshot has '${REJECT${_n}}', which it must not")
    endif()
  endif()
endforeach()
