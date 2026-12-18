# ari_document_tests_check (ctest, the root CMakeLists.txt): CMake/AriDocumentTests.cmake's check
# on fixture trees written under WORK_DIR, each run with `cmake -P` as a configure runs it.
#
#   cmake -DMODULE=<CMake/AriDocumentTests.cmake> -DWORK_DIR=<dir> -P ari_document_tests_check.cmake
#
# The cases: a tree whose every document with tests: is registered, run by a named test or
# excluded passes; a document no call takes fails, by name; so do an exclusion of a document with
# no tests:, a pattern that matches nothing, a path the check cannot read, and a document both
# excluded and registered. Under git, only tracked documents count.
cmake_minimum_required(VERSION 3.15)

foreach(_v MODULE WORK_DIR)
  if(NOT DEFINED ${_v})
    message(FATAL_ERROR "ari_document_tests_check: -D${_v}=... is required")
  endif()
endforeach()

set(_root "${WORK_DIR}/tree")
set(_failed "")

set(_doc "meta: { min_libcvc: 4.0.0 }\ntests:\n  passes: (assert true)\n")
set(_root_cml [=[
# ari_add_document_tests(GLOB commented/*.ari): a comment, which the check skips
ari_add_document_tests(GLOB docs/*.ari EXCLUDE docs/by_hand.ari  # (a trailing comment)
                       ARGS --component-path "${CMAKE_CURRENT_SOURCE_DIR}/components"
                       OUT_VAR _names)
add_test(NAME by_hand COMMAND ari test --mounted "${CMAKE_CURRENT_SOURCE_DIR}/docs/by_hand.ari")
ari_document_tests_cover(docs/by_hand.ari BY by_hand)
ari_document_tests_exclude(fixtures/fails.ari
                           REASON "its tests fail on purpose")
add_subdirectory(sub)
]=])
set(_sub_cml [=[
ari_add_document_tests(HOST arix NAME arix_one
                       GLOB "${CMAKE_CURRENT_SOURCE_DIR}/../more/one.ari")
]=])

# The tree every case starts from: five documents with tests: (one with CRLF line ends, one
# with its tests: on one line), each claimed, and two without (one has a tests: key that is not
# top-level).
function(write_tree)
  file(REMOVE_RECURSE "${_root}")
  file(WRITE "${_root}/docs/a.ari" "${_doc}")
  file(WRITE "${_root}/docs/crlf.ari"
       "meta: { min_libcvc: 4.0.0 }\r\ntests:\r\n  passes: (assert true)\r\n")
  file(WRITE "${_root}/docs/by_hand.ari" "${_doc}")
  file(WRITE "${_root}/docs/plain.ari"
       "meta: { min_libcvc: 4.0.0 }\nunits:\n  u:\n    tests: not a document's\n")
  file(WRITE "${_root}/fixtures/fails.ari" "${_doc}")
  file(WRITE "${_root}/more/one.ari" "meta: { min_libcvc: 4.0.0 }\ntests: { passes: (assert true) }\n")
  file(WRITE "${_root}/components/lib.ari" "meta: { min_libcvc: 4.0.0 }\n")
  file(WRITE "${_root}/CMakeLists.txt" "${_root_cml}")
  file(WRITE "${_root}/sub/CMakeLists.txt" "${_sub_cml}")
endfunction()

# Runs the check on the tree. NAME: the case; PASS: TRUE when it should pass; the rest: regular
# expressions its output must match.
function(expect name pass)
  execute_process(COMMAND "${CMAKE_COMMAND}" "-DARI_DOCUMENT_TESTS_CHECK_ROOT=${_root}"
                          -P "${MODULE}"
                  WORKING_DIRECTORY "${WORK_DIR}" RESULT_VARIABLE _rc
                  OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  set(_text "${_out}${_err}")
  set(_why "")
  if(pass AND NOT _rc EQUAL 0)
    set(_why "failed (exit ${_rc}), and should pass")
  elseif(NOT pass AND _rc EQUAL 0)
    set(_why "passed, and should fail")
  endif()
  foreach(_re IN LISTS ARGN)
    if(NOT _text MATCHES "${_re}")
      string(APPEND _why " [no match for '${_re}']")
    endif()
  endforeach()
  if(_why STREQUAL "")
    message(STATUS "ok   ${name}")
  else()
    message(STATUS "FAIL ${name}: ${_why}\n${_text}")
    set(_failed ${_failed} "${name}" PARENT_SCOPE)
  endif()
endfunction()

file(MAKE_DIRECTORY "${WORK_DIR}")

write_tree()
expect("every document claimed" TRUE
       "5 documents with tests:, 3 registered by pattern, 1 run by other tests, 1 excluded")

write_tree()
file(WRITE "${_root}/orphan/new.ari" "${_doc}")
expect("a document no registration takes" FALSE
       "1 of the 6 documents with a tests: block are run by no ctest"
       "\n +orphan/new\\.ari\n")

write_tree()
file(APPEND "${_root}/CMakeLists.txt"
     "ari_document_tests_exclude(docs/plain.ari REASON \"no tests at all\")\n")
expect("an exclusion of a document with no tests:" FALSE
       "names docs/plain\\.ari, which is not a document with a tests: block")

write_tree()
file(WRITE "${_root}/sub/CMakeLists.txt" "ari_add_document_tests(GLOB ../mroe/one.ari)\n")
expect("a pattern that matches nothing" FALSE
       "GLOB \\.\\./mroe/one\\.ari\\) matches no document" "\n +more/one\\.ari\n")

write_tree()
file(WRITE "${_root}/sub/CMakeLists.txt" "ari_add_document_tests(GLOB \"\${_more}/one.ari\")\n")
expect("a path the check cannot read" FALSE "names '\\\${_more}/one\\.ari', which the check")

write_tree()
file(APPEND "${_root}/CMakeLists.txt"
     "ari_document_tests_exclude(docs/a.ari REASON \"left out\")\n")
expect("a document excluded and registered" FALSE "docs/a\\.ari is excluded")

# Under git: a document nobody has added is not tracked, so it is not checked; once added, it is.
find_package(Git QUIET)
if(GIT_EXECUTABLE)
  write_tree()
  set(_git "${GIT_EXECUTABLE}" -c core.autocrlf=false -c init.defaultBranch=main)
  execute_process(COMMAND ${_git} init -q WORKING_DIRECTORY "${_root}" RESULT_VARIABLE _rc)
  execute_process(COMMAND ${_git} add -A WORKING_DIRECTORY "${_root}" RESULT_VARIABLE _rc2)
  if(_rc EQUAL 0 AND _rc2 EQUAL 0)
    file(WRITE "${_root}/orphan/new.ari" "${_doc}")
    expect("git: an untracked document" TRUE "5 documents with tests:")
    execute_process(COMMAND ${_git} add orphan/new.ari WORKING_DIRECTORY "${_root}")
    expect("git: the same document tracked" FALSE "\n +orphan/new\\.ari\n")
  else()
    message(STATUS "skip git cases: git init or add failed in ${_root}")
  endif()
else()
  message(STATUS "skip git cases: no git")
endif()

if(_failed)
  message(FATAL_ERROR "ari_document_tests_check: failed: ${_failed}")
endif()
message(STATUS "ari_document_tests_check: every case as expected")
