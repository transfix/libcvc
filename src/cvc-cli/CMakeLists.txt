cmake_minimum_required(VERSION 3.15)

# ---------------------------------------------------------------------------
# Dual-mode build.
#
#   In-tree  (add_subdirectory(cvc-cli) from the libcvc build): the cvc target
#            already exists, so we just link cvc::cvc.
#   Standalone (the cvc-cli / cvc-cli-cuda cvcpkg recipes build ONLY this dir):
#            no libcvc tree is present, so we project() and find the installed
#            libcvc SDK via find_package(cvc CONFIG). The recipe points
#            CMAKE_PREFIX_PATH at the deps prefix that holds libcvc's SDK.
# ---------------------------------------------------------------------------
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(cvc-cli LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  if(MSVC)
    # The libcvc tree's top-level CMakeLists.txt sets these for every target; built alone (the
    # cvc-cli recipe's build.ps1), this project must too. Without _USE_MATH_DEFINES, <cmath> has no
    # M_PI and main.cpp does not compile (publish-cvcpkg's first Windows cvc-cli build, C2065).
    add_compile_definitions(_USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS
                            _CRT_NONSTDC_NO_DEPRECATE _WIN32_WINNT=0x0601)
  endif()
  find_package(cvc CONFIG REQUIRED)
else()
  # In-tree: re-import the Boost targets cvc links PUBLIC so its transitive link
  # evaluates in this directory scope (src/arisrv/CMakeLists.txt explains why).
  if(NOT TARGET Boost::filesystem)
    find_package(Boost REQUIRED COMPONENTS thread date_time regex filesystem program_options
                 OPTIONAL_COMPONENTS system chrono)
  endif()
endif()

# Unified CVC CLI executable
add_executable(cvc-cli main.cpp)

# Link against the libcvc library (brings in Boost::filesystem, etc.)
target_link_libraries(cvc-cli PRIVATE cvc::cvc)

# Boost::program_options, which cvc::cvc links too (its hosts' command line); named here because
# main.cpp uses it directly.
find_package(Boost REQUIRED COMPONENTS program_options)
target_link_libraries(cvc-cli PRIVATE Boost::program_options)

# Install the executable as "cvc". COMPONENT lets the libcvc bundle exclude the
# CLI (it is CVC_BUILD_CLI=OFF there); the cvc-cli recipe installs this
# component into a user's PATH deliberately.
set_target_properties(cvc-cli PROPERTIES OUTPUT_NAME cvc)
# MSVC writes an import library for an executable that exports symbols, named
# after OUTPUT_NAME and placed in CMAKE_ARCHIVE_OUTPUT_DIRECTORY. Linked against a
# STATIC libcvc the executable does export some, so it tried to write
# build/lib/<config>/cvc.lib, which is the static library it was linking:
# "LNK1149: output filename matches input filename" (release.yml's Windows
# -static lane). Give the executable's import library its own name.
set_target_properties(cvc-cli PROPERTIES ARCHIVE_OUTPUT_NAME cvc-cli)
# Installed bin/cvc finds libcvc and its dependencies in ../lib (CMake/CvcInstallRpath.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
cvc_set_install_rpath(cvc-cli bin)
install(TARGETS cvc-cli RUNTIME DESTINATION bin COMPONENT cvc-cli)

# ---------------------------------------------------------------------------
# Integration tests (exercise the CLI as a subprocess). In-tree only: they link
# the raw cvc target and need GTest from the libcvc superbuild.
# ---------------------------------------------------------------------------
if(CVC_BUILD_TESTS AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  add_executable(cvc_cli_test cvc_cli_test.cpp)
  target_link_libraries(cvc_cli_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(cvc_cli_test PRIVATE cxx_std_17)
  # cvc pockets' and cvc secondary's tests read tools/volrover-goldens' committed inputs.
  target_compile_definitions(cvc_cli_test PRIVATE
    CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../..")

  # Make sure cvc-cli is built before the test runs
  add_dependencies(cvc_cli_test cvc-cli)

  include(GoogleTest)
  # macOS: defer discovery to test time (PRE_TEST) with a generous timeout so the
  # debug build's slow cold dyld-load of libcvc's dylib closure can't blow the
  # 5 s POST_BUILD DISCOVERY_TIMEOUT (empty --gtest_list_tests → ParseTestList
  # aborts the build). Windows and Linux keep POST_BUILD with the same timeout:
  # the 5 s default failed cvc_cli_test's discovery under the parallel CUDA build
  # on package-windows (TEST_DISCOVERY_TIMEOUT=5 in the failing step), and
  # thread_pool_test's under asan-ubsan on Linux. See the full note in
  # src/cvc/tests/CMakeLists.txt, whose test targets already do both.
  # _gtest_discover_tests is the shadowed original module command.
  if(APPLE)
    macro(gtest_discover_tests)
      _gtest_discover_tests(${ARGV} DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)
    endmacro()
  else()
    macro(gtest_discover_tests)
      _gtest_discover_tests(${ARGV} DISCOVERY_TIMEOUT 120)
    endmacro()
  endif()
  gtest_discover_tests(cvc_cli_test
    PROPERTIES ENVIRONMENT "CVC_CLI_BINARY=$<TARGET_FILE:cvc-cli>"
  )

  # DSL coverage of .sx scripts end to end (cvc_coverage_test.cpp, ACV-3): cvc exec --coverage,
  # CVC_ARI_COVERAGE, and cvc coverage report over sx_coverage/'s scripts.
  add_executable(cvc_coverage_test cvc_coverage_test.cpp)
  target_link_libraries(cvc_coverage_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_definitions(cvc_coverage_test PRIVATE
    SX_COVERAGE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/sx_coverage")
  add_dependencies(cvc_coverage_test cvc-cli)
  gtest_discover_tests(cvc_coverage_test
    PROPERTIES ENVIRONMENT "CVC_BINARY=$<TARGET_FILE:cvc-cli>"
  )

  # cvc exec's programs (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a): a script runs proc_echo
  # (src/cvc/tests) through a --proc-allow line and gets its output; with no such flag it has no
  # proc-run; --proc-allow-any is said on stderr, before and after. What each expects is built by
  # str-concat, so an error that quotes the script cannot pass for it.
  if(NOT EMSCRIPTEN) # proc_echo is built wherever the tests are, but in a browser build
    set(_echo "$<TARGET_FILE:proc_echo>")
    add_test(NAME cvc_exec_proc_run
             COMMAND cvc-cli exec --proc-allow "${_echo} print {word}"
                     -e "(str-concat \"got:\" (get-attr (proc-run \"${_echo}\" (list \"print\" \"from-proc-echo\")) \"stdout\"))")
    set_tests_properties(cvc_exec_proc_run PROPERTIES PASS_REGULAR_EXPRESSION "got:from-proc-echo")
    add_test(NAME cvc_exec_proc_run_refused
             COMMAND cvc-cli exec --proc-allow "${_echo} print {word}"
                     -e "(try (proc-run \"${_echo}\" (list \"print\" \"-x\")) (catch (PermissionError e) (str-concat \"re\" \"fused\")))")
    set_tests_properties(cvc_exec_proc_run_refused PROPERTIES PASS_REGULAR_EXPRESSION "refused")
    add_test(NAME cvc_exec_proc_run_off
             COMMAND cvc-cli exec -e "(try (proc-run \"x\") (catch (Exception e) (str-concat \"un\" \"bound\")))")
    set_tests_properties(cvc_exec_proc_run_off PROPERTIES PASS_REGULAR_EXPRESSION "unbound")
    add_test(NAME cvc_exec_proc_allow_any_warns
             COMMAND cvc-cli exec --proc-allow-any -e "(get-attr (proc-run \"${_echo}\" (list \"print\" \"x\")) \"code\")")
    set_tests_properties(cvc_exec_proc_allow_any_warns PROPERTIES PASS_REGULAR_EXPRESSION
      "cvc exec: --proc-allow-any: the script may run any program on this computer, with any arguments.*cvc exec: the script: 1 program run, 1 through unbounded lines")
    # proc-spawn (IO-9b): the script uses the program while it runs, and the run waits for it; one
    # the script leaves running is stopped, so the command ends.
    add_test(NAME cvc_exec_proc_spawn
             COMMAND cvc-cli exec --proc-allow "${_echo} echo"
                     -e "(let ((p (proc-spawn \"${_echo}\" (list \"echo\")))) (msg-send (get-attr p \"stdin\") \"from-a-channel\") (msg-close (get-attr p \"stdin\")) (let ((m (msg-recv (get-attr p \"stdout\")))) (str-concat \"got:\" (get-attr m \"payload\") \":\" (str (get-attr (msg-recv (get-attr p \"exit\")) \"code\")))))")
    set_tests_properties(cvc_exec_proc_spawn PROPERTIES PASS_REGULAR_EXPRESSION "got:from-a-channel:0")
    add_test(NAME cvc_exec_proc_spawn_left_running
             COMMAND cvc-cli exec --proc-allow "${_echo} sleep {int}"
                     -e "(begin (proc-spawn \"${_echo}\" (list \"sleep\" \"600000\")) (str-concat \"le\" \"ft\"))")
    set_tests_properties(cvc_exec_proc_spawn_left_running PROPERTIES
      PASS_REGULAR_EXPRESSION "left" TIMEOUT 60)
    if(WIN32)
      # A host's own command line on Windows (5.10) is read by the C runtime's rules, as its
      # narrow argv was: a batch file's partly quoted program path and '""' inside quotes start
      # as written, and a --proc-env value holding '""' arrives as given. An argument that reads
      # as a --proc-* flag only in the ANSI code page (U+FF0D as '-'), a value that two
      # arguments read the same in it (both '??'), or one that it splits in two (U+3000 as a
      # space) stops the host.
      file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}" _here)
      file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cvc_exec_proc_cmd_$<CONFIG>.bat"
           CONTENT "@\"$<TARGET_FILE_DIR:cvc-cli>\"\\$<TARGET_FILE_NAME:cvc-cli> exec --proc-allow \"${_echo} env {word}\" --proc-env \"CVC_PROC_MSG=say \"\"hi there\"\"\" -e \"(str-concat \"\"got:\"\" (get-attr (proc-run \"\"${_echo}\"\" (list \"\"env\"\" \"\"CVC_PROC_MSG\"\")) \"\"stdout\"\"))\"\r\n")
      # The batch file is the test's command, and Windows runs it through cmd itself. Not
      # `cmd /c FILE`: CTest starts cmd as C:/Windows/System32/cmd.exe, unquoted, and cmd reads
      # /Windows and /System32 on its own command line as switches and stops.
      add_test(NAME cvc_exec_proc_cmd_quoting
               COMMAND "${_here}\\cvc_exec_proc_cmd_$<CONFIG>.bat")
      # One or two characters before "hi" ('"', or '""' under older C runtime rules). CMake's
      # regular expressions have no {m,n}, so it is "..?".
      set_tests_properties(cvc_exec_proc_cmd_quoting PROPERTIES PASS_REGULAR_EXPRESSION
        "got:say ..?hi there")
      # The refusals need a code page that best-fits as 1252 does, read from the build machine's
      # registry (its tests run there): U+FF0D as '-' and 日本, 中国 both as '??' in 874 and
      # 1250-1258; U+3000 as ' ' in 1250, 1252 and 1254 only. Elsewhere (932, 936, 949, 950,
      # 65001) the narrow argv keeps them apart, there is nothing to refuse, and these are left out.
      execute_process(COMMAND reg query "HKLM\\SYSTEM\\CurrentControlSet\\Control\\Nls\\CodePage" /v ACP
                      OUTPUT_VARIABLE _acp_out ERROR_QUIET)
      string(REGEX MATCH "ACP[ \t]+REG_SZ[ \t]+([0-9]+)" _acp_match "${_acp_out}")
      set(_acp "${CMAKE_MATCH_1}")
      if(_acp MATCHES "^(874|125[0-8])$")
        add_test(NAME cvc_exec_proc_flag_only_in_the_code_page
                 COMMAND cvc-cli exec -e "(+ 1 2)" "－－proc-allow-any")
        set_tests_properties(cvc_exec_proc_flag_only_in_the_code_page PROPERTIES
          PASS_REGULAR_EXPRESSION "reads as the flag '--proc-allow-any' only in the ANSI code page")
        add_test(NAME cvc_exec_proc_env_read_two_ways
                 COMMAND cvc-cli exec --proc-allow "${_echo} env {word}" --proc-env "X_T=日本"
                         -e "X_T=中国")
        set_tests_properties(cvc_exec_proc_env_read_two_ways PROPERTIES
          PASS_REGULAR_EXPRESSION "is how two different arguments read")
      endif()
      if(_acp MATCHES "^(1250|1252|1254)$")
        # U+3000 inside one argument, unquoted: the C runtime splits it there, so a flag would be
        # text the caller passed as part of the expression.
        add_test(NAME cvc_exec_proc_split_in_the_code_page
                 COMMAND cvc-cli exec -e "x　--proc-allow-any")
        set_tests_properties(cvc_exec_proc_split_in_the_code_page PROPERTIES
          PASS_REGULAR_EXPRESSION "which the C runtime read as")
      endif()
    endif()
    # cvc exec in pipelines (IO-2d): proc_echo writes its stdin or reads its stdout, or leaves
    # before it is done (cvc_exec_stdio_pipeline.cmake says what each case checks).
    foreach(_case lines bytes gone gone-result spawn)
      add_test(NAME cvc_exec_stdio_pipeline_${_case}
               COMMAND ${CMAKE_COMMAND} "-DCVC=$<TARGET_FILE:cvc-cli>" "-DECHO=${_echo}"
                       "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/cvc_exec_stdio_pipeline/${_case}"
                       "-DCASE=${_case}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cvc_exec_stdio_pipeline.cmake")
      set_tests_properties(cvc_exec_stdio_pipeline_${_case} PROPERTIES TIMEOUT 240)
    endforeach()
    # cvc_cli_test runs proc_echo at the other end of a shell's pipe too.
    target_compile_definitions(cvc_cli_test PRIVATE CVC_PROC_ECHO="$<TARGET_FILE:proc_echo>")
    add_dependencies(cvc_cli_test proc_echo) # so `check` builds what these run
  endif()
endif()
