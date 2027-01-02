# Ariadne documents' tests in ctest (docs/ARIADNE.md §13, "Registering a document's tests").
#
# A document's tests: block runs under `ari test`, `arix test` or `arigl test`. These functions
# register those runs with ctest, and a check at configure time makes sure no tracked document's
# tests are left out. The document coverage lane (ACV-6) measures over the registered tests, so a
# document nobody registered would drop out of its figure without anyone noticing.
#
#   ari_add_document_tests(GLOB <pattern>... [EXCLUDE <pattern>...] [HOST <host>]
#                          [ARGS <arg>...] [PREFIX <prefix>] [NAME <name>]
#                          [WORKING_DIRECTORY <dir>] [LABELS <label>...] [OUT_VAR <var>])
#     One ctest per document the patterns match that has a top-level tests: block, or is a test
#     suite (a top-level target:), running `<host> test <arg>... <document>`. HOST is a target or
#     a path (default ari). A document with neither is skipped, so a pattern may take a whole
#     directory, and one given tests: later is registered at the next build (the glob is
#     CONFIGURE_DEPENDS). The test is named <prefix><stem>, the prefix being the host's name and
#     "_" unless PREFIX is given, or NAME when the patterns match exactly one document. It runs
#     in WORKING_DIRECTORY (default this directory's binary directory). OUT_VAR receives the
#     names, for set_tests_properties. It is an error when the patterns match no document with
#     tests:.
#
#   ari_document_tests_cover(<document>... BY <name>...)
#     Other registrations run these documents' tests: a relay pair, a gtest. Each name must be a
#     test of this directory or a target.
#
#   ari_document_tests_exclude(<document>... REASON <text>)
#     These documents' tests are not run as ctests, for the reason given: a fixture whose tests
#     fail on purpose, say.
#
# Patterns and documents are relative to the calling CMakeLists.txt's directory, or start with
# ${CMAKE_CURRENT_SOURCE_DIR}, and the call has no ")" in it (a comment's included). The check
# reads the calls from the files themselves, in any configuration: a document registered only
# where arix is built counts as registered in a build without arix too.
#
#   ari_check_document_tests(ROOT <dir>)
#     The check. Every .ari file under ROOT that git tracks (every .ari file outside a git work
#     tree) and has a top-level tests: block must be matched by an ari_add_document_tests call,
#     or named by an ari_document_tests_cover or ari_document_tests_exclude call, in a
#     CMakeLists.txt under ROOT. Otherwise it is a fatal error naming each document. It also
#     fails on a call that matches or names a document with no tests: (a typo, or a block since
#     removed), a path it cannot read, and a document both excluded and run. Without configuring:
#
#       cmake -DARI_DOCUMENT_TESTS_CHECK_ROOT=<libcvc> -P CMake/AriDocumentTests.cmake

include_guard(GLOBAL)
cmake_policy(PUSH)
cmake_policy(VERSION 3.15)

# OUT is TRUE when FILE has a top-level tests: key, or is a test suite, whose top-level target:
# names the document whose tests it runs with its own (docs/ARIADNE.md §13): a line that starts
# "tests:" or "target:". Each counts below as a document with tests:.
function(_ari_doc_tests_has_tests file out)
  set(_hits "")
  if(EXISTS "${file}" AND NOT IS_DIRECTORY "${file}")
    file(STRINGS "${file}" _hits REGEX "^(tests|target):([ \t{#]|$)" LIMIT_COUNT 1
         ENCODING UTF-8)
  endif()
  list(LENGTH _hits _n)
  if(_n GREATER 0)
    set(${out} TRUE PARENT_SCOPE)
  else()
    set(${out} FALSE PARENT_SCOPE)
  endif()
endfunction()

# The files the patterns (relative to DIR, or absolute) match, absolute and with no "..", sorted.
function(_ari_doc_tests_glob dir depends out)
  set(_all "")
  foreach(_p IN LISTS ARGN)
    if(NOT IS_ABSOLUTE "${_p}")
      set(_p "${dir}/${_p}")
    endif()
    if(depends)
      file(GLOB _m LIST_DIRECTORIES false CONFIGURE_DEPENDS "${_p}")
    else()
      file(GLOB _m LIST_DIRECTORIES false "${_p}")
    endif()
    foreach(_f IN LISTS _m)
      get_filename_component(_f "${_f}" ABSOLUTE)
      list(APPEND _all "${_f}")
    endforeach()
  endforeach()
  if(_all)
    list(REMOVE_DUPLICATES _all)
    list(SORT _all)
  endif()
  set(${out} "${_all}" PARENT_SCOPE)
endfunction()

# The check reads the calls from CMakeLists.txt files, so they must be in one.
function(_ari_doc_tests_require_cmakelists fn)
  if(NOT CMAKE_CURRENT_LIST_FILE MATCHES "(^|/)CMakeLists\\.txt$")
    message(FATAL_ERROR "${fn}: call it from a CMakeLists.txt, not ${CMAKE_CURRENT_LIST_FILE}: "
                        "the document tests check reads the calls from those files")
  endif()
endfunction()

function(ari_add_document_tests)
  cmake_parse_arguments(PARSE_ARGV 0 _a "" "HOST;PREFIX;NAME;WORKING_DIRECTORY;OUT_VAR"
                        "GLOB;EXCLUDE;ARGS;LABELS")
  if(_a_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "ari_add_document_tests: unexpected arguments: ${_a_UNPARSED_ARGUMENTS}")
  endif()
  if(NOT _a_GLOB)
    message(FATAL_ERROR "ari_add_document_tests: GLOB <pattern>... is required")
  endif()
  _ari_doc_tests_require_cmakelists(ari_add_document_tests)
  if(NOT _a_HOST)
    set(_a_HOST ari)
  endif()
  if(NOT DEFINED _a_PREFIX)
    get_filename_component(_host "${_a_HOST}" NAME_WE)
    set(_a_PREFIX "${_host}_")
  endif()
  if(NOT _a_WORKING_DIRECTORY)
    set(_a_WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  endif()

  _ari_doc_tests_glob("${CMAKE_CURRENT_SOURCE_DIR}" TRUE _docs ${_a_GLOB})
  if(_a_EXCLUDE AND _docs)
    _ari_doc_tests_glob("${CMAKE_CURRENT_SOURCE_DIR}" FALSE _skip ${_a_EXCLUDE})
    if(_skip)
      list(REMOVE_ITEM _docs ${_skip})
    endif()
  endif()
  set(_with "")
  foreach(_d IN LISTS _docs)
    _ari_doc_tests_has_tests("${_d}" _has)
    if(_has)
      list(APPEND _with "${_d}")
    endif()
  endforeach()
  if(NOT _with)
    message(FATAL_ERROR "ari_add_document_tests(GLOB ${_a_GLOB}): no document there has a "
                        "tests: block")
  endif()
  list(LENGTH _with _count)
  if(DEFINED _a_NAME AND NOT _count EQUAL 1)
    message(FATAL_ERROR "ari_add_document_tests(NAME ${_a_NAME}): the patterns match "
                        "${_count} documents with tests:, and a NAME is for one")
  endif()

  set(_names "")
  foreach(_d IN LISTS _with)
    if(DEFINED _a_NAME)
      set(_n "${_a_NAME}")
    else()
      get_filename_component(_stem "${_d}" NAME_WLE)
      set(_n "${_a_PREFIX}${_stem}")
    endif()
    if(TEST "${_n}")
      message(FATAL_ERROR "ari_add_document_tests: a test named ${_n} (for ${_d}) is already in "
                          "this directory: EXCLUDE the document, or give it a NAME or PREFIX")
    endif()
    add_test(NAME "${_n}" COMMAND ${_a_HOST} test ${_a_ARGS} "${_d}"
             WORKING_DIRECTORY "${_a_WORKING_DIRECTORY}")
    if(_a_LABELS)
      set_tests_properties("${_n}" PROPERTIES LABELS "${_a_LABELS}")
    endif()
    list(APPEND _names "${_n}")
  endforeach()
  if(_a_OUT_VAR)
    set(${_a_OUT_VAR} "${_names}" PARENT_SCOPE)
  endif()
endfunction()

function(ari_document_tests_cover)
  cmake_parse_arguments(PARSE_ARGV 0 _a "" "" "BY")
  if(NOT _a_UNPARSED_ARGUMENTS OR NOT _a_BY)
    message(FATAL_ERROR "usage: ari_document_tests_cover(<document>... BY <test-or-target>...)")
  endif()
  _ari_doc_tests_require_cmakelists(ari_document_tests_cover)
  foreach(_d IN LISTS _a_UNPARSED_ARGUMENTS)
    if(NOT IS_ABSOLUTE "${_d}")
      set(_d "${CMAKE_CURRENT_SOURCE_DIR}/${_d}")
    endif()
    _ari_doc_tests_has_tests("${_d}" _has)
    if(NOT _has)
      message(FATAL_ERROR "ari_document_tests_cover: ${_d} is not a document with a tests: block")
    endif()
  endforeach()
  foreach(_b IN LISTS _a_BY)
    if(NOT TEST "${_b}" AND NOT TARGET "${_b}")
      message(FATAL_ERROR "ari_document_tests_cover(${_a_UNPARSED_ARGUMENTS} BY ...): ${_b} is "
                          "neither a test of this directory nor a target")
    endif()
  endforeach()
endfunction()

function(ari_document_tests_exclude)
  cmake_parse_arguments(PARSE_ARGV 0 _a "" "REASON" "")
  if(NOT _a_UNPARSED_ARGUMENTS OR _a_REASON STREQUAL "")
    message(FATAL_ERROR "usage: ari_document_tests_exclude(<document>... REASON <text>)")
  endif()
  _ari_doc_tests_require_cmakelists(ari_document_tests_exclude)
  foreach(_d IN LISTS _a_UNPARSED_ARGUMENTS)
    if(NOT IS_ABSOLUTE "${_d}")
      set(_d "${CMAKE_CURRENT_SOURCE_DIR}/${_d}")
    endif()
    _ari_doc_tests_has_tests("${_d}" _has)
    if(NOT _has)
      message(FATAL_ERROR "ari_document_tests_exclude: ${_d} is not a document with a tests: "
                          "block")
    endif()
  endforeach()
endfunction()

# The .ari files and CMakeLists.txt files under ROOT, relative to it: those git tracks when ROOT
# is the top of a git work tree, else every one there (outside the build tree).
function(_ari_doc_tests_files root out_aris out_cmakes)
  set(_files "")
  set(_listed FALSE)
  find_package(Git QUIET)
  if(GIT_EXECUTABLE)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --show-prefix
                    WORKING_DIRECTORY "${root}" RESULT_VARIABLE _rc OUTPUT_VARIABLE _prefix
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_rc EQUAL 0 AND _prefix STREQUAL "")
      execute_process(COMMAND "${GIT_EXECUTABLE}" -c core.quotepath=off ls-files -- "*.ari"
                              "*CMakeLists.txt"
                      WORKING_DIRECTORY "${root}" RESULT_VARIABLE _rc OUTPUT_VARIABLE _out
                      ERROR_QUIET)
      if(_rc EQUAL 0)
        string(REGEX REPLACE "\n$" "" _out "${_out}")
        string(REPLACE "\n" ";" _files "${_out}")
        set(_listed TRUE)
      endif()
    endif()
  endif()
  if(NOT _listed)
    file(GLOB_RECURSE _files LIST_DIRECTORIES false RELATIVE "${root}"
         "${root}/*.ari" "${root}/CMakeLists.txt")
    if(NOT CMAKE_SCRIPT_MODE_FILE AND NOT CMAKE_BINARY_DIR STREQUAL root)
      file(RELATIVE_PATH _bin "${root}" "${CMAKE_BINARY_DIR}")
      if(NOT _bin MATCHES "^\\.\\./")
        list(FILTER _files EXCLUDE REGEX "^${_bin}/")
      endif()
    endif()
  endif()
  set(_aris "")
  set(_cmakes "")
  foreach(_f IN LISTS _files)
    if(_f MATCHES "\\.ari$")
      list(APPEND _aris "${_f}")
    elseif(_f MATCHES "(^|/)CMakeLists\\.txt$")
      list(APPEND _cmakes "${_f}")
    endif()
  endforeach()
  set(${out_aris} "${_aris}" PARENT_SCOPE)
  set(${out_cmakes} "${_cmakes}" PARENT_SCOPE)
endfunction()

# ITEM as written in DIR's CMakeLists.txt, as an absolute path; "" when it names a variable the
# check cannot know without configuring.
function(_ari_doc_tests_static_path dir item out)
  string(REPLACE "\${CMAKE_CURRENT_SOURCE_DIR}" "${dir}" item "${item}")
  string(REPLACE "\${CMAKE_CURRENT_LIST_DIR}" "${dir}" item "${item}")
  if(item MATCHES "\\$[{<]")
    set(${out} "" PARENT_SCOPE)
    return()
  endif()
  if(NOT IS_ABSOLUTE "${item}")
    set(item "${dir}/${item}")
  endif()
  set(${out} "${item}" PARENT_SCOPE)
endfunction()

function(ari_check_document_tests)
  cmake_parse_arguments(PARSE_ARGV 0 _a "" "ROOT" "")
  if(NOT _a_ROOT)
    message(FATAL_ERROR "usage: ari_check_document_tests(ROOT <dir>)")
  endif()
  get_filename_component(_root "${_a_ROOT}" ABSOLUTE)
  _ari_doc_tests_files("${_root}" _aris _cmakes)

  set(_want "")
  foreach(_rel IN LISTS _aris)
    _ari_doc_tests_has_tests("${_root}/${_rel}" _has)
    if(_has)
      list(APPEND _want "${_rel}")
    endif()
  endforeach()

  set(_registered "")
  set(_covered "")
  set(_excluded "")
  set(_problems "")
  # The keywords of the three functions, which end a list of documents or patterns.
  set(_kw_re "GLOB|EXCLUDE|HOST|ARGS|PREFIX|NAME|WORKING_DIRECTORY|LABELS|OUT_VAR|BY|REASON")
  foreach(_cml IN LISTS _cmakes)
    file(READ "${_root}/${_cml}" _text)
    if(NOT _text MATCHES "ari_add_document_tests|ari_document_tests_cover|ari_document_tests_exclude")
      continue()
    endif()
    get_filename_component(_dir "${_root}/${_cml}" DIRECTORY)
    # Comments out: each comment line, then a comment after code with no quote in it.
    string(REGEX REPLACE "(^|\n)[ \t]*#[^\n]*" "\\1" _text "${_text}")
    string(REGEX REPLACE "[ \t]#[^\n\"]*(\n|$)" "\\1" _text "${_text}")
    set(_rest "${_text}")
    while(TRUE)
      string(REGEX MATCH
             "(^|\n)[ \t]*(ari_add_document_tests|ari_document_tests_cover|ari_document_tests_exclude)[ \t]*\\(([^)]*)\\)"
             _call "${_rest}")
      if(_call STREQUAL "")
        break()
      endif()
      set(_fn "${CMAKE_MATCH_2}")
      set(_args "${CMAKE_MATCH_3}")
      string(FIND "${_rest}" "${_call}" _at)
      string(LENGTH "${_call}" _len)
      math(EXPR _at "${_at} + ${_len}")
      string(SUBSTRING "${_rest}" ${_at} -1 _rest)

      # The call's arguments, by keyword: the documents come first (cover, exclude).
      string(REGEX MATCHALL "\"[^\"]*\"|[^ \t\r\n\"]+" _tokens "${_args}")
      set(_kw "")
      set(_globs "")
      set(_skips "")
      set(_docs "")
      foreach(_t IN LISTS _tokens)
        string(REGEX REPLACE "^\"(.*)\"$" "\\1" _t "${_t}")
        if(_t MATCHES "^(${_kw_re})$")
          set(_kw "${_t}")
        elseif(_kw STREQUAL "GLOB")
          list(APPEND _globs "${_t}")
        elseif(_kw STREQUAL "EXCLUDE")
          list(APPEND _skips "${_t}")
        elseif(_kw STREQUAL "")
          list(APPEND _docs "${_t}")
        endif()
      endforeach()
      if(_fn STREQUAL "ari_add_document_tests")
        set(_items ${_globs} ${_skips})
      else()
        set(_items ${_docs})
      endif()
      set(_paths "")
      set(_unreadable FALSE)
      foreach(_i IN LISTS _items)
        _ari_doc_tests_static_path("${_dir}" "${_i}" _p)
        if(_p STREQUAL "")
          list(APPEND _problems
               "${_cml}: ${_fn} names '${_i}', which the check cannot read without configuring: write it relative to the directory, or from \${CMAKE_CURRENT_SOURCE_DIR}")
          set(_unreadable TRUE)
        endif()
      endforeach()
      if(_unreadable)
        continue()
      endif()

      if(_fn STREQUAL "ari_add_document_tests")
        set(_abs_globs "")
        foreach(_g IN LISTS _globs)
          _ari_doc_tests_static_path("${_dir}" "${_g}" _p)
          list(APPEND _abs_globs "${_p}")
        endforeach()
        set(_abs_skips "")
        foreach(_s IN LISTS _skips)
          _ari_doc_tests_static_path("${_dir}" "${_s}" _p)
          list(APPEND _abs_skips "${_p}")
        endforeach()
        _ari_doc_tests_glob("${_dir}" FALSE _m ${_abs_globs})
        if(_abs_skips AND _m)
          _ari_doc_tests_glob("${_dir}" FALSE _x ${_abs_skips})
          if(_x)
            list(REMOVE_ITEM _m ${_x})
          endif()
        endif()
        set(_hits 0)
        foreach(_f IN LISTS _m)
          _ari_doc_tests_has_tests("${_f}" _has)
          if(_has)
            file(RELATIVE_PATH _rel "${_root}" "${_f}")
            list(APPEND _registered "${_rel}")
            math(EXPR _hits "${_hits} + 1")
          endif()
        endforeach()
        if(_hits EQUAL 0)
          list(APPEND _problems
               "${_cml}: ari_add_document_tests(GLOB ${_globs}) matches no document with a tests: block")
        endif()
      else()
        foreach(_d IN LISTS _docs)
          _ari_doc_tests_static_path("${_dir}" "${_d}" _p)
          get_filename_component(_p "${_p}" ABSOLUTE)
          _ari_doc_tests_has_tests("${_p}" _has)
          if(NOT _has)
            list(APPEND _problems
                 "${_cml}: ${_fn} names ${_d}, which is not a document with a tests: block")
            continue()
          endif()
          file(RELATIVE_PATH _rel "${_root}" "${_p}")
          if(_fn STREQUAL "ari_document_tests_cover")
            list(APPEND _covered "${_rel}")
          else()
            list(APPEND _excluded "${_rel}")
          endif()
        endforeach()
      endif()
    endwhile()
  endforeach()

  set(_missing "")
  set(_both "")
  set(_n_registered 0)
  set(_n_covered 0)
  set(_n_excluded 0)
  foreach(_d IN LISTS _want)
    set(_run FALSE)
    if(_d IN_LIST _registered)
      set(_run TRUE)
      math(EXPR _n_registered "${_n_registered} + 1")
    elseif(_d IN_LIST _covered)
      set(_run TRUE)
      math(EXPR _n_covered "${_n_covered} + 1")
    endif()
    if(_d IN_LIST _excluded)
      if(_run)
        list(APPEND _both "${_d}")
      else()
        math(EXPR _n_excluded "${_n_excluded} + 1")
      endif()
    elseif(NOT _run)
      list(APPEND _missing "${_d}")
    endif()
  endforeach()
  foreach(_d IN LISTS _both)
    list(APPEND _problems
         "${_d} is excluded (ari_document_tests_exclude) and run as a test too: drop the exclusion")
  endforeach()

  list(LENGTH _want _n_want)
  if(_missing OR _problems)
    set(_msg "Ariadne document tests (CMake/AriDocumentTests.cmake, docs/ARIADNE.md section 13):\n")
    if(_missing)
      list(LENGTH _missing _n_missing)
      string(APPEND _msg "${_n_missing} of the ${_n_want} documents with a tests: block are run by "
                         "no ctest:\n")
      foreach(_d IN LISTS _missing)
        string(APPEND _msg "  ${_d}\n")
      endforeach()
      string(APPEND _msg
             "Register each with ari_add_document_tests() in the CMakeLists.txt that holds its "
             "host's tests (a pattern there may already take its directory), name the tests that "
             "run it with ari_document_tests_cover(), or leave it out with "
             "ari_document_tests_exclude(<document> REASON \"<why>\").\n")
    endif()
    if(_problems)
      string(APPEND _msg "The registrations have problems:\n")
      foreach(_p IN LISTS _problems)
        string(APPEND _msg "  ${_p}\n")
      endforeach()
    endif()
    message(FATAL_ERROR "${_msg}")
  endif()
  message(STATUS "Ariadne document tests: ${_n_want} documents with tests:, ${_n_registered} "
                 "registered by pattern, ${_n_covered} run by other tests, ${_n_excluded} "
                 "excluded")
endfunction()

cmake_policy(POP)

# cmake -DARI_DOCUMENT_TESTS_CHECK_ROOT=<dir> -P CMake/AriDocumentTests.cmake: the check alone.
if(CMAKE_SCRIPT_MODE_FILE AND DEFINED ARI_DOCUMENT_TESTS_CHECK_ROOT)
  ari_check_document_tests(ROOT "${ARI_DOCUMENT_TESTS_CHECK_ROOT}")
endif()
