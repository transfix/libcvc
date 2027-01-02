# cvc exec in a pipeline (docs/roadmap/ARIADNE_STDIO.md 5.4, IO-2d): proc_echo (src/cvc/tests) at
# either end, piped as a shell would pipe them, but with no shell, so it runs the same everywhere.
#
#   cmake -DCVC=<cvc> -DECHO=<proc_echo> -DWORK=<dir> -DCASE=<case> -P cvc_exec_stdio_pipeline.cmake
#
# lines        proc_echo print ... | cvc exec (a cat by msg-recv) | proc_echo count: every byte
#              through, as the lines were written, their line ends included
# bytes        proc_echo out 200000 | cvc exec --stdin bytes (a cat by read-line) | proc_echo count
# gone         cvc exec (printing forever) | proc_echo exit 0: the print raises once the reader
#              has gone, and cvc exec ends with status 1, not a signal
# gone-result  cvc exec (sleeps, then its result) | proc_echo exit 0: the result line finds the
#              reader gone, and the status is 1
# gone-help    cvc exec (sleeps, then parse-args gives its usage) | proc_echo exit 0: the same, for
#              the usage --help asked for
foreach(v CVC ECHO WORK CASE)
  if(NOT DEFINED ${v})
    message(FATAL_ERROR "cvc_exec_stdio_pipeline: -D${v}= is required")
  endif()
endforeach()
file(MAKE_DIRECTORY "${WORK}")

# What each stage exited with, and its stderr, when a check fails.
function(fail what)
  message(FATAL_ERROR "cvc_exec_stdio_pipeline ${CASE}: ${what}\n"
                      "exit codes: ${codes}\nstdout: [${out}]\nstderr: [${err}]")
endfunction()

# Two cats: what is read goes to stdout as it came. read-line drops a line's end and leaves a chunk
# of bytes alone; msg-recv gives a line with its end. Their value at the end is nil, so cvc exec
# writes no result line after the input.
set(cat_lines "${WORK}/cat_lines.sx")
file(WRITE "${cat_lines}" "(begin
  (set m (msg-recv \"stdin\"))
  (while m (begin (msg-send \"stdout\" (get-attr m \"payload\")) (set m (msg-recv \"stdin\"))))
  m)
")
set(cat_bytes "${WORK}/cat_bytes.sx")
file(WRITE "${cat_bytes}" "(begin
  (set l (read-line))
  (while l (begin (msg-send \"stdout\" l) (set l (read-line))))
  l)
")

if(CASE STREQUAL "lines")
  set(say print "one line" print "and another, with a tab:\there")
  execute_process(COMMAND "${ECHO}" ${say} OUTPUT_VARIABLE want RESULT_VARIABLE code TIMEOUT 60)
  if(NOT code EQUAL 0 OR want STREQUAL "")
    message(FATAL_ERROR "proc_echo print failed: ${code}")
  endif()
  string(LENGTH "${want}" want_bytes)
  execute_process(COMMAND "${ECHO}" ${say}
                  COMMAND "${CVC}" exec -f "${cat_lines}"
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  if(NOT codes STREQUAL "0;0")
    fail("a stage failed")
  endif()
  if(NOT out STREQUAL want)
    fail("the lines came out changed: want [${want}]")
  endif()
  execute_process(COMMAND "${ECHO}" ${say}
                  COMMAND "${CVC}" exec -f "${cat_lines}"
                  COMMAND "${ECHO}" count
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  string(STRIP "${out}" out)
  if(NOT codes STREQUAL "0;0;0" OR NOT out STREQUAL "${want_bytes}")
    fail("want ${want_bytes} bytes through the pipeline")
  endif()
elseif(CASE STREQUAL "bytes")
  execute_process(COMMAND "${ECHO}" out 200000
                  COMMAND "${CVC}" exec --stdin bytes -f "${cat_bytes}"
                  COMMAND "${ECHO}" count
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  string(STRIP "${out}" out)
  if(NOT codes STREQUAL "0;0;0" OR NOT out STREQUAL "200000")
    fail("want 200000 bytes through the pipeline")
  endif()
elseif(CASE STREQUAL "gone")
  file(WRITE "${WORK}/forever.sx" "(begin (set i 0) (while #t (begin (print i) (set i (+ i 1)))))\n")
  execute_process(COMMAND "${CVC}" exec -f "${WORK}/forever.sx"
                  COMMAND "${ECHO}" exit 0
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  if(NOT codes STREQUAL "1;0")
    fail("want cvc exec to end with status 1 once its reader has gone")
  endif()
  if(NOT err MATCHES "cvc exec: .*gone")
    fail("want the print's error, naming the gone stdout, on stderr")
  endif()
elseif(CASE STREQUAL "gone-result")
  file(WRITE "${WORK}/late.sx" "(begin (sleep 0.5) \"the result\")\n")
  execute_process(COMMAND "${CVC}" exec -f "${WORK}/late.sx"
                  COMMAND "${ECHO}" exit 0
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  if(NOT codes STREQUAL "1;0")
    fail("want cvc exec to end with status 1 when its result line finds the reader gone")
  endif()
  if(NOT err MATCHES "cvc exec: stdout")
    fail("want a line on stderr saying stdout's reader has gone")
  endif()
elseif(CASE STREQUAL "gone-help")
  file(WRITE "${WORK}/late_help.sx" "(begin (sleep 0.5) (parse-args '(n int)))\n")
  execute_process(COMMAND "${CVC}" exec -f "${WORK}/late_help.sx" --help
                  COMMAND "${ECHO}" exit 0
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  if(NOT codes STREQUAL "1;0")
    fail("want cvc exec to end with status 1 when its usage finds the reader gone")
  endif()
  if(NOT err MATCHES "cvc exec: stdout")
    fail("want a line on stderr saying stdout's reader has gone")
  endif()
else()
  message(FATAL_ERROR "cvc_exec_stdio_pipeline: no case ${CASE}")
endif()
