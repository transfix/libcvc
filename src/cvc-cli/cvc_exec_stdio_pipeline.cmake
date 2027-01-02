# cvc exec in a pipeline (docs/roadmap/ARIADNE_STDIO.md 5.4, IO-2d): proc_echo (src/cvc/tests) at
# either end, piped as a shell would pipe them, but with no shell, so it runs the same everywhere.
#
#   cmake -DCVC=<cvc> -DECHO=<proc_echo> -DWORK=<dir> -DCASE=<case> -P cvc_exec_stdio_pipeline.cmake
#
# lines        proc_echo print ... | cvc exec (a cat by read-line) | proc_echo count: every byte
#              through, as the lines were written
# bytes        proc_echo out 200000 | cvc exec --stdin bytes (the same cat) | proc_echo count
# gone         cvc exec (printing forever) | proc_echo exit 0: the print raises once the reader
#              has gone, and cvc exec ends with status 1, not a signal
# gone-result  cvc exec (sleeps, then its result) | proc_echo exit 0: the result line finds the
#              reader gone, and the status is 1
# spawn        proc_echo out 2000000 | cvc exec (a program it starts, with its own stdin and stdout:
#              proc-spawn's "inherit", IO-9b) | proc_echo count: every byte through, past every
#              queue on the way, each of which is bounded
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

# A cat: each line read goes to stdout as it came. Its value at the end is nil, so cvc exec
# writes no result line after the input.
set(cat "${WORK}/cat.sx")
file(WRITE "${cat}" "(begin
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
                  COMMAND "${CVC}" exec -f "${cat}"
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  if(NOT codes STREQUAL "0;0")
    fail("a stage failed")
  endif()
  if(NOT out STREQUAL want)
    fail("the lines came out changed: want [${want}]")
  endif()
  execute_process(COMMAND "${ECHO}" ${say}
                  COMMAND "${CVC}" exec -f "${cat}"
                  COMMAND "${ECHO}" count
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 60)
  string(STRIP "${out}" out)
  if(NOT codes STREQUAL "0;0;0" OR NOT out STREQUAL "${want_bytes}")
    fail("want ${want_bytes} bytes through the pipeline")
  endif()
elseif(CASE STREQUAL "bytes")
  execute_process(COMMAND "${ECHO}" out 200000
                  COMMAND "${CVC}" exec --stdin bytes -f "${cat}"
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
elseif(CASE STREQUAL "spawn")
  # One line of 2000000 bytes would be cut by read-line's bound, so stdin comes as bytes. The
  # script's value is nil: nothing is written after what the program wrote.
  file(WRITE "${WORK}/spawn.sx" "(begin
  (set p (proc-spawn \"${ECHO}\" (list \"echo\")
           (dict \"binary\" #t \"stdio\" (dict \"stdin\" \"inherit\" \"stdout\" \"inherit\"))))
  (set x (msg-recv (get-attr p \"exit\")))
  (if (= (get-attr x \"code\") 0) nil (str x)))
")
  execute_process(COMMAND "${ECHO}" out 2000000
                  COMMAND "${CVC}" exec --stdin bytes --proc-allow "${ECHO} echo" -f "${WORK}/spawn.sx"
                  COMMAND "${ECHO}" count
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULTS_VARIABLE codes TIMEOUT 120)
  string(STRIP "${out}" out)
  if(NOT codes STREQUAL "0;0;0" OR NOT out STREQUAL "2000000")
    fail("want 2000000 bytes through the script's program")
  endif()
else()
  message(FATAL_ERROR "cvc_exec_stdio_pipeline: no case ${CASE}")
endif()
