cmake_minimum_required(VERSION 3.15)

# ---------------------------------------------------------------------------
# `ari` — run an Ariadne (.ari) document in the terminal (cvc::ariadne::FtxuiBackend). Dual-mode,
# like src/cvc-cli:
#
#   In-tree    (add_subdirectory(ari) from the libcvc build): the cvc target already exists.
#   Standalone (the `ari` cvcpkg recipe builds ONLY this dir): find the installed libcvc SDK via
#              find_package(cvc CONFIG); the recipe points CMAKE_PREFIX_PATH at the deps prefix.
#
# Without FTXUI or yaml-cpp in that libcvc it still builds, and says what is missing when run.
# ---------------------------------------------------------------------------
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(ari LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  find_package(cvc CONFIG REQUIRED)
else()
  # In-tree: re-import the Boost targets cvc links PUBLIC so its transitive link evaluates in
  # this directory scope (src/arisrv/CMakeLists.txt explains why).
  if(NOT TARGET Boost::filesystem)
    find_package(Boost REQUIRED COMPONENTS thread date_time regex filesystem program_options
                 OPTIONAL_COMPONENTS system chrono)
  endif()
endif()

add_executable(ari main.cpp)
if(TARGET cvc::cvc)
  target_link_libraries(ari PRIVATE cvc::cvc)
else()
  target_link_libraries(ari PRIVATE cvc)
endif()
# Installed bin/ari finds libcvc and its dependencies in ../lib (CMake/CvcInstallRpath.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
cvc_set_install_rpath(ari bin)
# A deep document's load and draw: an 8 MB stack on Windows, as on Linux (CMake/CvcHostStack.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcHostStack.cmake")
# Documents' tests: blocks as ctests (ari_add_document_tests, docs/ARIADNE.md §13).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/AriDocumentTests.cmake")
cvc_document_host_stack(ari)
install(TARGETS ari RUNTIME DESTINATION bin COMPONENT ari)

# ari-media: the same ari with cvcMedia linked, so it plays sound through SDL3's audio subsystem
# (no window, no display; no GL, VTK or ImGui). The lean `ari` above stays as it was. In-tree it is
# built wherever cvcMedia is (CVC_BUILD_ARI_MEDIA, or with cvcGL); standalone (the ari-media cvcpkg
# recipe, -DARI_WITH_MEDIA=ON) it builds cvcMedia from src/cvcMedia, statically, into the binary.
option(ARI_WITH_MEDIA "Also build ari-media, with cvcMedia (src/cvcMedia) linked in" OFF)
# ... and, standalone, ari-sandbox-media (docs/roadmap/ARIADNE_SHELL_SH17.md SH17d-7b): ari-sandbox
# with players, which ari-media's shell starts for a sandboxed application where it is installed
# beside the libcvc library (sandbox_binary). It needs FFmpeg, and an installed libcvc that runs
# sandbox processes: one with bin/ari-sandbox. Installed with ari-media (the ari component).
option(ARI_WITH_SANDBOX_MEDIA "Standalone with ARI_WITH_MEDIA: also build ari-sandbox-media" OFF)
if(NOT EMSCRIPTEN AND (TARGET cvcMedia OR ARI_WITH_MEDIA))
  if(NOT TARGET cvcMedia)
    set(CVC_MEDIA_NO_INSTALL ON)
    if(ARI_WITH_SANDBOX_MEDIA)
      get_filename_component(_ari_cvc_prefix "${cvc_DIR}/../../.." ABSOLUTE)
      if(NOT TARGET ari-sandbox AND
         NOT EXISTS "${_ari_cvc_prefix}/bin/ari-sandbox${CMAKE_EXECUTABLE_SUFFIX}")
        message(FATAL_ERROR "ARI_WITH_SANDBOX_MEDIA: the libcvc in ${_ari_cvc_prefix} has no "
                            "bin/ari-sandbox (it runs no sandbox processes), so a shell would "
                            "never start ari-sandbox-media")
      endif()
      set(CVC_MEDIA_SANDBOX_COMPONENT ari)
    endif()
    set(_ari_shared "${BUILD_SHARED_LIBS}")
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../cvcMedia" "${CMAKE_CURRENT_BINARY_DIR}/cvcMedia")
    set(BUILD_SHARED_LIBS "${_ari_shared}")
    if(ARI_WITH_SANDBOX_MEDIA AND NOT TARGET ari-sandbox-media)
      message(FATAL_ERROR "ARI_WITH_SANDBOX_MEDIA: cvcMedia found no FFmpeg, so there is no "
                          "ari-sandbox-media to build (name it with CVC_FFMPEG_INCLUDE_DIR and the "
                          "CVC_FFMPEG_<lib>_LIBRARY paths)")
    endif()
  endif()
  add_executable(ari-media main.cpp)
  target_link_libraries(ari-media PRIVATE cvcMedia)
  target_compile_definitions(ari-media PRIVATE ARI_MEDIA=1)
  cvc_set_install_rpath(ari-media bin)
  cvc_document_host_stack(ari-media)
  install(TARGETS ari-media RUNTIME DESTINATION bin COMPONENT ari)
endif()

# arix: the scripting host, the same ari with an embedded Python (src/ariadne_python): a document's
# python: block, a Python program in place of the document (arix run app.py), and arix python
# (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md). Its Python's exports cross through pycvc, so in-tree it
# is built with the bindings (CVC_BUILD_PYCVC); standalone (the arix cvcpkg recipe), with
# -DARI_WITH_PYTHON=ON. The lean `ari` above stays Python-free.
option(ARI_WITH_PYTHON "Also build arix, ari with an embedded Python" OFF)
if(NOT EMSCRIPTEN AND (CVC_BUILD_PYCVC OR ARI_WITH_PYTHON))
  include("${CMAKE_CURRENT_LIST_DIR}/../ariadne_python/ariadne_python.cmake")
  cvc_find_ariadne_python(ARI_WITH_PYTHON)
  if(CVC_ARIADNE_PYTHON_FOUND)
    add_executable(arix main.cpp)
    if(TARGET cvc::cvc)
      target_link_libraries(arix PRIVATE cvc::cvc)
    else()
      target_link_libraries(arix PRIVATE cvc)
    endif()
    cvc_ariadne_python_host(arix)
    # ... with WebAssembly guests where a runtime is found (src/ariadne_wasm: wasmtime's C API, or
    # WAMR's where there is no wasmtime); with -DARI_WITH_WASM=ON a missing one is a configure error.
    option(ARI_WITH_WASM "arix requires WebAssembly guests (wasmtime's or WAMR's C API)" OFF)
    include("${CMAKE_CURRENT_LIST_DIR}/../ariadne_wasm/ariadne_wasm.cmake")
    cvc_find_ariadne_wasm(ARI_WITH_WASM)
    if(CVC_ARIADNE_WASM_FOUND)
      cvc_ariadne_wasm_host(arix INSTALL)
    endif()
    cvc_set_install_rpath(arix bin)
    cvc_document_host_stack(arix)
    install(TARGETS arix RUNTIME DESTINATION bin COMPONENT arix)

    # ctest, in-tree: a document's python: block (arix test), a Python program in place of the
    # document, a block that raises at load, arix python, and stock ari's answer to a document that
    # needs Python.
    if(CVC_BUILD_TESTS AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
      set(_pyt "${CVC_ARIADNE_PYTHON_TESTS}")
      ari_add_document_tests(HOST arix GLOB ../ariadne_python/tests/python_block.ari
                             ARGS ${CVC_ARIADNE_PYTHON_TEST_PATH})
      # Two documents, each in an app of its own, lent in turn to the one interpreter: the
      # second's python: block runs in its own app, with nothing left of the first's.
      add_test(NAME arix_python_two_apps
               COMMAND arix test ${CVC_ARIADNE_PYTHON_TEST_PATH} "${_pyt}/python_block.ari"
                       "${_pyt}/python_block.ari")
      add_test(NAME arix_python_program
               COMMAND arix snapshot --frames 3 --width 40 --height 3 ${CVC_ARIADNE_PYTHON_TEST_PATH}
                       "${_pyt}/app.py" one two)
      set_tests_properties(arix_python_program PROPERTIES
                           PASS_REGULAR_EXPRESSION "app.py: result 14, frames [1-9].*'one', 'two'")
      # arix lends no window, so matplotlib keeps its own default backend (not pycvc_gl's). It
      # skips without matplotlib; its font cache goes in the build tree.
      add_test(NAME arix_matplotlib_backend
               COMMAND arix snapshot --frames 1 --width 40 --height 3
                       ${CVC_ARIADNE_PYTHON_TEST_PATH} "${_pyt}/mpl_backend.py")
      set_tests_properties(arix_matplotlib_backend PROPERTIES
                           PASS_REGULAR_EXPRESSION
                           "mpl_backend.py: backend (agg|tkagg|qtagg|gtk4agg|gtk3agg|wxagg|macosx)")
      add_test(NAME arix_python_error
               COMMAND arix check ${CVC_ARIADNE_PYTHON_TEST_PATH} "${_pyt}/python_error.ari")
      set_tests_properties(arix_python_error PROPERTIES
                           PASS_REGULAR_EXPRESSION "python_error.ari \\(python: source\\).*ZeroDivisionError")
      # Python's print and sys.stderr under --headless: labelled lines among the document's own, so
      # neither cuts the other's bytes in half (tests/python_stdio.cmake says what comes out).
      add_test(NAME arix_python_stdio
               COMMAND ${CMAKE_COMMAND} "-DHOST:STRING=$<TARGET_FILE:arix>"
                       "-DRUN:STRING=run;--headless" "-DARGS:STRING=${CVC_ARIADNE_PYTHON_TEST_PATH}" "-DDOCS:STRING=${_pyt}"
                       -P "${_pyt}/python_stdio.cmake")
      # What a Python program wrote before it ended, or raised, with the loop never run; and one
      # whose work is each frame's, which its document's having none doesn't end.
      add_test(NAME arix_python_ends
               COMMAND ${CMAKE_COMMAND} "-DHOST:STRING=$<TARGET_FILE:arix>"
                       "-DRUN:STRING=run;--headless" "-DARGS:STRING=${CVC_ARIADNE_PYTHON_TEST_PATH}" "-DDOCS:STRING=${_pyt}"
                       -P "${_pyt}/python_ends.cmake")
      add_test(NAME arix_python_frames
               COMMAND arix run --headless ${CVC_ARIADNE_PYTHON_TEST_PATH} "${_pyt}/python_frames.py"
                       on_frame)
      add_test(NAME arix_python_watch
               COMMAND arix run --headless ${CVC_ARIADNE_PYTHON_TEST_PATH} "${_pyt}/python_frames.py"
                       watch)
      add_test(NAME arix_python_interpreter
               COMMAND arix python -c "import _arihost; print(_arihost.host(), _arihost.attached())")
      set_tests_properties(arix_python_interpreter PROPERTIES PASS_REGULAR_EXPRESSION "arix False")
      add_test(NAME ari_python_needs_arix COMMAND ari check "${_pyt}/python_block.ari")
      set_tests_properties(ari_python_needs_arix PROPERTIES
                           PASS_REGULAR_EXPRESSION "scripting hosts, arix, ariglx or arisrvx")
      cvc_ariadne_python_test_properties(arix_python_block arix_python_two_apps arix_python_program
                                         arix_python_error arix_python_interpreter
                                         arix_matplotlib_backend arix_python_stdio
                                         arix_python_ends arix_python_frames arix_python_watch)
      set_property(TEST arix_matplotlib_backend APPEND PROPERTY
                   ENVIRONMENT "MPLCONFIGDIR=${CMAKE_CURRENT_BINARY_DIR}/mplconfig")
      # The py_console component over a document's console: true (arix test), the natives'
      # refusal without it, the console drawn in the terminal with what init: ran in it, and stock
      # ari's answer to the document. (A reload into a document with no python: block is
      # arix_engine_test's, below.)
      set(_comps --component-path "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
      # (py_console.ari exports an async function, which pycvc registers.)
      ari_add_document_tests(HOST arix GLOB ../ariadne_python/tests/py_console.ari
                             ARGS ${CVC_ARIADNE_PYTHON_TEST_PATH} ${_comps})
      ari_add_document_tests(HOST arix GLOB ../ariadne_python/tests/py_console_off.ari)
      add_test(NAME arix_py_console_terminal
               COMMAND arix snapshot --frames 3 --width 80 --height 16
                       ${CVC_ARIADNE_PYTHON_TEST_PATH} ${_comps} "${_pyt}/py_console.ari")
      # The output on the scrollback's row (padded to the window's border), not the echoed cell,
      # and not a line of the process's own stdout.
      set_tests_properties(arix_py_console_terminal PROPERTIES
                           PASS_REGULAR_EXPRESSION "hello from the console +[^ \r\n]"
                           FAIL_REGULAR_EXPRESSION "\nhello from the console")
      add_test(NAME ari_python_console_needs_arix
               COMMAND ari check ${_comps} "${_pyt}/py_console.ari")
      set_tests_properties(ari_python_console_needs_arix PROPERTIES
                           PASS_REGULAR_EXPRESSION "scripting hosts, arix, ariglx or arisrvx")
      cvc_ariadne_python_test_properties(arix_py_console arix_py_console_off
                                         arix_py_console_terminal)
      set_tests_properties(arix_py_console arix_py_console_off arix_py_console_terminal
                           ari_python_console_needs_arix PROPERTIES
                           SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp")
      # The engine with no host (arix_engine_test.cpp): a live reload under one AppRuntime, and
      # two documents on one app. A ctest entry per case, not discovery, which would run it, and
      # its Python's DLL, at build time; and each case boots an interpreter of its own, which a
      # process does once. The build's pycvc is on the second's sys.path, for export:.
      add_executable(arix_engine_test arix_engine_test.cpp)
      target_link_libraries(arix_engine_test PRIVATE cvc GTest::gtest GTest::gtest_main)
      cvc_ariadne_python_host(arix_engine_test)
      target_compile_definitions(arix_engine_test PRIVATE
        ARIX_ENGINE_TEST_PYCVC_PKG="${CMAKE_BINARY_DIR}/bindings/pycvc/pkg"
        ARIX_ENGINE_TEST_PYCVC="${CMAKE_BINARY_DIR}/bindings/pycvc")
      add_test(NAME arix_engine_test COMMAND arix_engine_test
               --gtest_filter=ArixEngine.AReloadIntoADocumentWithNoPythonBlockTakesTheConsoleAway)
      add_test(NAME arix_engine_two_documents COMMAND arix_engine_test
               --gtest_filter=ArixEngine.TwoDocumentsOnOneAppEachRunTheirOwnPython)
      cvc_ariadne_python_test_properties(arix_engine_test arix_engine_two_documents)
      # A document with a WebAssembly guest (arix test), one with a guest built for WASI on the
      # preview-1 stubs, and stock ari's answer to one.
      if(CVC_ARIADNE_WASM_FOUND)
        ari_add_document_tests(HOST arix GLOB ../ariadne_wasm/tests/wasm_block.ari)
        ari_add_document_tests(HOST arix NAME arix_wasi_stubs
                               GLOB ../ariadne_wasm/tests/wasi_block.ari)
        add_test(NAME ari_wasm_needs_arix COMMAND ari check "${CVC_ARIADNE_WASM_TESTS}/wasm_block.ari")
        set_tests_properties(ari_wasm_needs_arix PROPERTIES
                             PASS_REGULAR_EXPRESSION "scripting hosts, arix or ariglx")
        cvc_ariadne_python_test_properties(arix_wasm_block arix_wasi_stubs)
        set_tests_properties(arix_wasm_block arix_wasi_stubs ari_wasm_needs_arix PROPERTIES
                             SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp")
      endif()
      set_tests_properties(arix_python_block arix_python_two_apps arix_python_program
                           arix_python_error ari_python_needs_arix PROPERTIES
                           SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp")
      set_tests_properties(arix_matplotlib_backend PROPERTIES SKIP_REGULAR_EXPRESSION
                           "SKIP: no matplotlib;built without FTXUI;built without yaml-cpp")
    endif()
  else()
    message(STATUS "arix: not built (no Python embedding files: Python3 Development.Embed)")
  endif()
endif()

# ctest coverage of the binary, in-tree only. A document set as an app installs one
# (share/<app>/main.ari), run from another working directory: its relative imports, out of its own
# directory and its parent's, resolve against the importing file's directory, as in arigl
# (arigl_docset runs the same set). A libcvc without FTXUI or yaml-cpp skips rather than fails.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND NOT EMSCRIPTEN)
  add_test(NAME ari_docset
           COMMAND ari snapshot --width 90 --height 12 --component-path
                   "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne"
                   "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/tests/data/ariadne_docset/app/main.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(ari_docset PROPERTIES
                       PASS_REGULAR_EXPRESSION "from shared/note.ari"
                       FAIL_REGULAR_EXPRESSION "could not be resolved;unknown unit")
  # ari validate and ari schema (docs/ARIADNE.md §14): the example documents are valid (their
  # components included, from the source tree); a document with mistakes is not, each found where
  # it is, in text and in JSON. Exit 4 (built without json-schema-validator) skips.
  file(GLOB _ari_examples "${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/documents/*.ari")
  add_test(NAME ari_validate_examples
           COMMAND ari validate --component-path "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne"
                   ${_ari_examples})
  set(_ari_mistakes "${CMAKE_CURRENT_SOURCE_DIR}/tests/invalid/validate_mistakes.ari")
  add_test(NAME ari_validate_mistakes COMMAND ari validate "${_ari_mistakes}")
  set_tests_properties(ari_validate_mistakes PROPERTIES
                       PASS_REGULAR_EXPRESSION "validate_mistakes.ari:14:9: /windows/0/children/0: unknown key 'bnd'")
  add_test(NAME ari_validate_json COMMAND ari validate --json "${_ari_mistakes}")
  set_tests_properties(ari_validate_json PROPERTIES
                       PASS_REGULAR_EXPRESSION "\"pointer\": \"/windows/0\", \"message\": \"unknown key 'closeable'\"")
  # §6.7 a document nested deeper than the loader goes (256 levels; here 128 units, each an
  # include: entry and the unit's group a level) fails to load, reported at its deepest widget: the
  # include: entry past the limit, in the last unit's template (line 6 + 4 * 127, column 9).
  set(_ari_deep "${CMAKE_CURRENT_BINARY_DIR}/validate_too_deep.ari")
  set(_ari_deep_doc "meta: { min_libcvc: \"0.0.0\" }\nunits:\n")
  foreach(_i RANGE 127)
    math(EXPR _next "${_i} + 1")
    string(APPEND _ari_deep_doc
           "  level${_i}:\n    type: group\n    children:\n      - include: level${_next}\n")
  endforeach()
  string(APPEND _ari_deep_doc "  level128:\n    text: deepest\nwindows:\n  - include: level0\n")
  file(WRITE "${_ari_deep}" "${_ari_deep_doc}")
  add_test(NAME ari_validate_too_deep COMMAND ari validate "${_ari_deep}")
  set_tests_properties(ari_validate_too_deep PROPERTIES
                       PASS_REGULAR_EXPRESSION "validate_too_deep.ari:514:9: error: a widget nested deeper than 256 levels")
  set_tests_properties(ari_validate_examples ari_validate_mistakes ari_validate_json
                       ari_validate_too_deep PROPERTIES SKIP_RETURN_CODE 4)
  add_test(NAME ari_schema COMMAND ari schema)
  set_tests_properties(ari_schema PROPERTIES PASS_REGULAR_EXPRESSION "\"title\": \"Ariadne .ari document")
  # A URL names a document for the browser page; natively ari says so.
  add_test(NAME ari_url_document COMMAND ari check https://example.invalid/app/main.ari)
  set_tests_properties(ari_url_document PROPERTIES
                       PASS_REGULAR_EXPRESSION "ari runs a document from a path")
  # A recording runs a scene, which ari drops: it says arigl records one (exit 2).
  add_test(NAME ari_refuses_mp4
           COMMAND ari snapshot --mp4 "${CMAKE_CURRENT_BINARY_DIR}/ari_no.mp4" --seconds 1
                   "${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/documents/hello.ari")
  set_tests_properties(ari_refuses_mp4 PROPERTIES PASS_REGULAR_EXPRESSION "arigl can record one")
  # The documents' own tests (docs/ARIADNE.md §13): each document in tests/ and in the examples
  # with a tests: block, under `ari test` with the component library, as ari_<name> (the
  # components' DSL, the dev tools, the data browser...; each document's header says what it
  # tests). A document given tests: later is registered at the next build. Not these: the grants
  # and sandbox documents, run alone and mounted below, the sandboxed video, which ari-media runs
  # below, and the HLS demo, whose tests need its scene (arigl_test_command_test runs them).
  ari_add_document_tests(GLOB tests/*.ari ../../examples/ariadne/documents/*.ari
                         EXCLUDE tests/grants_component.ari tests/sandbox_component.ari
                                 tests/sandbox_media.ari tests/proc_run.ari tests/proc_spawn.ari
                                 ../../examples/ariadne/documents/hls_surface.ari
                         ARGS --component-path "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne"
                         OUT_VAR _ari_doc_tests)
  # The host-verb stub library (cvc://testing/stubs.ari, room.ari; docs/ARIADNE.md §13): the
  # pattern above runs tests/stubs_library.ari as ari_stubs_library; here it runs mounted too, and
  # `ari check`, which runs no tests, skips the test-only import.
  add_test(NAME ari_stubs_library_mounted
           COMMAND ari test --mounted --component-path "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne"
                   "${CMAKE_CURRENT_SOURCE_DIR}/tests/stubs_library.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME ari_stubs_refused
           COMMAND ari check --component-path "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne"
                   "${CMAKE_CURRENT_SOURCE_DIR}/tests/stubs_library.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(ari_stubs_refused PROPERTIES
                       PASS_REGULAR_EXPRESSION "is a test-only library \\(meta: test_only\\)")
  # Rich text (docs/ARIADNE.md §5.20): a post's runs from state wrapped inside a clickable card, a
  # list with a run's own on_click:, and max_lines: cutting a paragraph (tests/rich_text.ari).
  add_test(NAME ari_rich_text
           COMMAND "${CMAKE_COMMAND}" "-DARI=$<TARGET_FILE:ari>"
                   "-DARGS=snapshot@@--width@@70@@--height@@16@@${CMAKE_CURRENT_SOURCE_DIR}/tests/rich_text.ari"
                   "-DEXPECT1=Morning @ada, the mill is running"
                   "-DEXPECT2=https://example.org/mill and #mill."
                   "-DEXPECT3=Inline code() and italic words, then"
                   "-DEXPECT4=Retry as a link of its own."
                   "-DEXPECT5=two lines, so the rest of it, these las"
                   "-DEXPECT6=opened: nothing"
                   "-DREJECT1=last words here"
                   -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_snapshot.cmake")
  # CV9 (docs/roadmap/ARIADNE_CANVAS.md 13.3) the rich text conformance document, as FTXUI draws
  # it, compared whole with its golden (CVC_UPDATE_GOLDEN=1 rewrites it), after a click on a link
  # (tests/rich_text_conformance.ari; tvision's golden is ariadne_ftxui_test's). TERM is pinned:
  # "dumb" or "linux" would draw "..." for the ellipsis character.
  add_test(NAME ari_rich_text_conformance
           COMMAND "${CMAKE_COMMAND}" "-DARI=$<TARGET_FILE:ari>"
                   "-DARGS=snapshot@@--width@@64@@--height@@44@@--click@@#mill@@${CMAKE_CURRENT_SOURCE_DIR}/tests/rich_text_conformance.ari"
                   "-DGOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/tests/rich_text_conformance.ftxui.txt"
                   "-DREJECT1=OVER" "-DREJECT2=gone"
                   -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_snapshot.cmake")
  set_tests_properties(ari_rich_text_conformance PROPERTIES ENVIRONMENT "TERM=xterm-256color")
  # snapshot --click TEXT (host_cli.h): a link followed, then a button pressed, each where it is
  # drawn, as the mouse does (tests/snapshot_click.ari); a TEXT no frame shows fails the snapshot.
  add_test(NAME ari_snapshot_click
           COMMAND "${CMAKE_COMMAND}" "-DARI=$<TARGET_FILE:ari>"
                   "-DARGS=snapshot@@--width@@60@@--height@@12@@--click@@the link@@--click@@Press me@@${CMAKE_CURRENT_SOURCE_DIR}/tests/snapshot_click.ari"
                   "-DEXPECT1=Followed: https://example.org/notes"
                   "-DEXPECT2=Pressed: after the link"
                   -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_snapshot.cmake")
  # CV3 (docs/roadmap/ARIADNE_CANVAS.md) a canvas as the terminal draws it: half-blocks and its
  # text as cells, not the text form; a click on the text where it is drawn picks it
  # (tests/canvas_terminal.ari).
  add_test(NAME ari_canvas_terminal
           COMMAND "${CMAKE_COMMAND}" "-DARI=$<TARGET_FILE:ari>"
                   "-DARGS=snapshot@@--graphics@@color@@--width@@40@@--height@@10@@--click@@Kitchen@@${CMAKE_CURRENT_SOURCE_DIR}/tests/canvas_terminal.ari"
                   "-DEXPECT1=▀▀▀▀▀▀▀▀▀▀"
                   "-DEXPECT2=Kitchen"
                   "-DEXPECT3=Picked: kitchen"
                   "-DREJECT1=canvas 160x64,"
                   -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_snapshot.cmake")
  add_test(NAME ari_snapshot_click_missing
           COMMAND ari snapshot --width 60 --height 12 --settle 1 --click "nowhere at all"
                   "${CMAKE_CURRENT_SOURCE_DIR}/tests/snapshot_click.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(ari_snapshot_click_missing PROPERTIES
                       PASS_REGULAR_EXPRESSION "--click 'nowhere at all': no frame shows it")
  # Asks and grants, input and argv (docs/roadmap/ARIADNE_SHELL.md 4.5, 4.6): one document's tests
  # pass on its own and mounted as a shell's application (ari test --mounted), which grants it what
  # it would hold alone (tests/grants_component.ari).
  ari_add_document_tests(NAME ari_grants_alone GLOB tests/grants_component.ari)
  ari_add_document_tests(NAME ari_grants_mounted GLOB tests/grants_component.ari ARGS --mounted)
  # Mounted from a file, a document is sandboxed (docs/roadmap/ARIADNE_SHELL.md 4.12): it names
  # nothing at the app root, neither a lock nor a bind (tests/sandbox_component.ari).
  ari_add_document_tests(NAME ari_sandbox_mounted GLOB tests/sandbox_component.ari
                         ARGS --mounted)
  # ARIADNE_SHELL_SH17.md SH17d-7b a sandboxed application's video plays from its own process:
  # ari-media's shell starts ari-sandbox-media, built beside ari-sandbox, whose players decode it
  # (tests/sandbox_media.ari). Its clip is a cvc:// one, on the search path.
  if(TARGET ari-media AND TARGET ari-sandbox-media)
    ari_add_document_tests(NAME ari_media_sandboxed_video HOST ari-media
                           GLOB tests/sandbox_media.ari ARGS --media-play always)
    set_tests_properties(ari_media_sandboxed_video PROPERTIES TIMEOUT 90 ENVIRONMENT
      "SDL_AUDIO_DRIVER=dummy;CVC_ARIADNE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/tests/media")
  endif()
  # ARIADNE_SHELL.md 4.9 (SH19) the bar line: the shell's (app_menus: Apps) holds its own menus and
  # no application's, on each terminal backend; apps_demo.ari's (no app_menus:) is today's.
  set(_sh19_bars "")
  foreach(_backend ftxui tvision)
    if(_backend STREQUAL "tvision" AND NOT CVC_ARIADNE_TVISION_ENABLED)
      continue()
    endif()
    add_test(NAME ari_snapshot_shell_bar_${_backend}
             COMMAND "${CMAKE_COMMAND}" "-DARI=$<TARGET_FILE:ari>"
                     "-DARGS=snapshot@@--backend@@${_backend}@@--width@@100@@--height@@6@@--frames@@10@@--component-path@@${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne@@${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne/components/shell.ari@@--catalog@@${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/documents/shell_apps.json@@--open@@counter,json_feed"
                     "-DEXPECT1= Apps  Settings  Help  Windows                    "
                     "-DREJECT1= Windows  Counter"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_snapshot.cmake")
    add_test(NAME ari_snapshot_apps_demo_bar_${_backend}
             COMMAND "${CMAKE_COMMAND}" "-DARI=$<TARGET_FILE:ari>"
                     "-DARGS=snapshot@@--backend@@${_backend}@@--width@@100@@--height@@4@@--frames@@5@@${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/documents/apps_demo.ari"
                     "-DEXPECT1= File  tray demo  Counter (counter)  Counter (counter_2)  Windows "
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_snapshot.cmake")
    list(APPEND _sh19_bars ari_snapshot_shell_bar_${_backend} ari_snapshot_apps_demo_bar_${_backend})
  endforeach()
  set_tests_properties(ari_docset ari_url_document ${_ari_doc_tests}
                       ari_stubs_library_mounted ari_stubs_refused
                       ari_rich_text ari_rich_text_conformance ari_snapshot_click
                       ari_canvas_terminal
                       ari_grants_alone ari_grants_mounted
                       ari_sandbox_mounted ${_sh19_bars} PROPERTIES
                       SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp")
endif()

# The network flags end to end (ari_net_test.cpp): the built ari, run as a launcher would, against
# localhost servers (ari_run.h runs it). In-tree only, beside the GTest of the libcvc build, and not in a browser build.
if(CVC_BUILD_TESTS AND NOT EMSCRIPTEN AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  # proc-run (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a; tests/proc_run.ari): the outermost
  # document runs proc_echo (src/cvc/tests) under --proc-allow lines, and with no --proc-* flag
  # has no proc-run. proc_echo is the test build's, hence here. Two --proc-env values are outside
  # Windows' ANSI code page (1252 on CI): 'café 日本' reads 'caf\xe9 ??' in a narrow argv and
  # 'Łęczyca' plain 'Leczyca', and each must arrive as given.
  set(_echo "$<TARGET_FILE:proc_echo>")
  add_test(NAME ari_proc_run
           COMMAND ari test --set "proc_echo=${_echo}"
                   --proc-allow "${_echo} print {word}" --proc-allow "${_echo} echo"
                   --proc-allow "${_echo} exit {int}" --proc-allow "${_echo} sleep {int}"
                   --proc-allow "${_echo} env {word}" --proc-env CVC_PROC_RUN_TEST=yes
                   --proc-env "CVC_PROC_RUN_TEXT=café 日本" "--proc-env=CVC_PROC_RUN_JOIN=Łęczyca"
                   "${CMAKE_CURRENT_SOURCE_DIR}/tests/proc_run.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME ari_proc_run_off
           COMMAND ari test "${CMAKE_CURRENT_SOURCE_DIR}/tests/proc_run.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(ari_proc_run ari_proc_run_off PROPERTIES
                       SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp")
  # Without a flag `ari test` fails the document, whose tests call proc-run: the load warns.
  set_tests_properties(ari_proc_run_off PROPERTIES PASS_REGULAR_EXPRESSION
                       "calls \\(proc-run \\.\\.\\.\\), which this host does not provide")
  ari_document_tests_cover(tests/proc_run.ari BY ari_proc_run ari_proc_run_off)
  # proc-spawn and proc-kill (IO-9b; tests/proc_spawn.ari), the same way: proc_echo's streams are
  # channels of 4 KiB, so the back-pressure case needs few bytes.
  add_test(NAME ari_proc_spawn
           COMMAND ari test --set "proc_echo=${_echo}"
                   --proc-allow "${_echo} lines" --proc-allow "${_echo} count"
                   --proc-allow "${_echo} print {word}" --proc-allow "${_echo} sleep {int}"
                   --proc-allow "${_echo} out {int}" --proc-allow "${_echo} err {int}"
                   --proc-allow "${_echo} out {int} exit {int}"
                   --proc-channel-capacity 4KiB
                   "${CMAKE_CURRENT_SOURCE_DIR}/tests/proc_spawn.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  add_test(NAME ari_proc_spawn_off
           COMMAND ari test "${CMAKE_CURRENT_SOURCE_DIR}/tests/proc_spawn.ari"
           WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(ari_proc_spawn ari_proc_spawn_off PROPERTIES
                       SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp"
                       TIMEOUT 300)
  set_tests_properties(ari_proc_spawn_off PROPERTIES PASS_REGULAR_EXPRESSION
                       "calls \\(proc-spawn \\.\\.\\.\\), which this host does not provide")
  ari_document_tests_cover(tests/proc_spawn.ari BY ari_proc_spawn ari_proc_spawn_off)
  add_executable(ari_net_test ari_net_test.cpp)
  target_link_libraries(ari_net_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  # The sign-in tests' document and fake browser (tests/oidc_probe.ari, tests/fake_browser.py).
  target_compile_definitions(ari_net_test PRIVATE ARI_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
  add_dependencies(ari_net_test ari)
  # As src/cvc-cli/CMakeLists.txt does (its note explains): GoogleTest in this directory's scope,
  # discovery at test time on macOS and with a generous timeout on Windows and Linux (the full
  # note is in src/cvc/tests/CMakeLists.txt).
  include(GoogleTest)
  if(APPLE)
    macro(gtest_discover_tests)
      _gtest_discover_tests(${ARGV} DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)
    endmacro()
  else()
    macro(gtest_discover_tests)
      _gtest_discover_tests(${ARGV} DISCOVERY_TIMEOUT 120)
    endmacro()
  endif()
  gtest_discover_tests(ari_net_test PROPERTIES ENVIRONMENT "ARI_BINARY=$<TARGET_FILE:ari>")
  # The image: widget by URL end to end (ari_media_test.cpp, docs/ARIADNE.md §5.11).
  add_executable(ari_media_test ari_media_test.cpp)
  target_link_libraries(ari_media_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  add_dependencies(ari_media_test ari)
  if(TARGET ari-media) # the video:/audio: tests run ari-media, built beside ari
    add_dependencies(ari_media_test ari-media)
  endif()
  gtest_discover_tests(ari_media_test PROPERTIES ENVIRONMENT "ARI_BINARY=$<TARGET_FILE:ari>")
  # (quit code), assert and `ari test` end to end (ari_test_command_test.cpp).
  add_executable(ari_test_command_test ari_test_command_test.cpp)
  target_link_libraries(ari_test_command_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  add_dependencies(ari_test_command_test ari)
  gtest_discover_tests(ari_test_command_test
                       PROPERTIES ENVIRONMENT "ARI_BINARY=$<TARGET_FILE:ari>")
  # ari run --headless end to end (ari_stdio_test.cpp, ARIADNE_STDIO.md IO-3), and its pipelines,
  # which CMake runs so that they need no shell.
  add_executable(ari_stdio_test ari_stdio_test.cpp)
  target_link_libraries(ari_stdio_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_definitions(ari_stdio_test PRIVATE
                             ARI_TESTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
  add_dependencies(ari_stdio_test ari)
  gtest_discover_tests(ari_stdio_test PROPERTIES ENVIRONMENT "ARI_BINARY=$<TARGET_FILE:ari>")
  add_test(NAME ari_stdio_pipeline
           COMMAND ${CMAKE_COMMAND} -DARI=$<TARGET_FILE:ari>
                   -DDOCS=${CMAKE_CURRENT_SOURCE_DIR}/tests
                   -DWORK=${CMAKE_CURRENT_BINARY_DIR}/stdio_pipeline
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_pipeline.cmake)
  set_tests_properties(ari_stdio_pipeline PROPERTIES SKIP_REGULAR_EXPRESSION "skipped: ari was built")
  # Document coverage end to end (ari_coverage_test.cpp, ACV-5): ari test --coverage, the variable,
  # --mounted, shards adding up, and ari coverage report against its golden.
  add_executable(ari_coverage_test ari_coverage_test.cpp)
  target_link_libraries(ari_coverage_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_definitions(ari_coverage_test PRIVATE
    ARI_COVERAGE_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/../cvc/tests/ari_coverage")
  add_dependencies(ari_coverage_test ari)
  gtest_discover_tests(ari_coverage_test PROPERTIES ENVIRONMENT "ARI_BINARY=$<TARGET_FILE:ari>")
  # Its fixture's tests: one fails on purpose, and this test checks what that run leaves.
  ari_document_tests_exclude(../cvc/tests/ari_coverage/runtime.ari
                             REASON "a coverage fixture whose test fails on purpose")
  # The CI lane's plain-text report (tools/ari_coverage/ci_lane_test.sh): ci_lane.sh over that
  # fixture's shard, whose tests each have an lcov record, must give the summary's lines. Where
  # bash is; skipped (77) when ari lacks FTXUI or yaml-cpp.
  if(NOT WIN32)
    add_test(NAME ari_coverage_ci_lane
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/ari_coverage/ci_lane_test.sh"
              $<TARGET_FILE:ari>)
    set_tests_properties(ari_coverage_ci_lane PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  endif()
  # Sign-in in the hosts as a person runs them (tests/oidc_hosts_test.sh): ari (FTXUI, tvision) and
  # arigl --terminal in tmux, with a device code and through the loopback redirect, and arigl's
  # window snapshot where there is a display. No output may carry a token. Skipped (77) without
  # tmux or python3.
  if(NOT WIN32)
    add_test(NAME ari_oidc_hosts
      COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/oidc_hosts_test.sh $<TARGET_FILE:ari>
              "$<$<TARGET_EXISTS:arigl>:$<TARGET_FILE:arigl>>")
    set_tests_properties(ari_oidc_hosts PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
  endif()
endif()

# A spinner turns by the host's frame clock while the document's program is parked: `ari snapshot`
# frame 1 against frame 3, then `ari run` in tmux under each terminal backend this ari has
# (tests/spinner_test.sh). Where bash is; without tmux only the snapshots are checked.
if(CVC_BUILD_TESTS AND NOT EMSCRIPTEN AND NOT WIN32 AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  add_test(NAME ari_spinner
    COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/spinner_test.sh" $<TARGET_FILE:ari>
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/spinner.ari")
  set_tests_properties(ari_spinner PROPERTIES TIMEOUT 60)
endif()

# A document as each terminal backend really draws it: `ari run` in a 100x30 tmux pane, the text
# inside its window's borders compared with the rows expected (tests/run_in_tmux_test.sh). `ari
# snapshot` always lays out with FTXUI, so this is what checks the tvision desktop itself, and the
# live FTXUI screen. json_feed.ari's rows include accents, CJK and an emoji, so a wide glyph that
# took the wrong number of columns moves its row's right border. Linux, where tmux is; a backend
# this ari lacks is skipped (77).
if(CVC_BUILD_TESTS AND NOT EMSCRIPTEN AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  find_program(CVC_TMUX_EXECUTABLE tmux)
  if(CVC_TMUX_EXECUTABLE)
    foreach(_backend ftxui tvision)
      add_test(NAME ari_run_json_feed_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_in_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/documents/json_feed.ari"
                ${_backend} "${CMAKE_CURRENT_SOURCE_DIR}/tests/json_feed.rows")
      set_tests_properties(ari_run_json_feed_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
      # Pictures by URI (§5.11): a cover banner, a circle avatar and a missing file, drawn.
      add_test(NAME ari_run_media_images_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_in_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_images.ari" ${_backend}
                "banner ready avatar ready gone failed" 130 "background ready▀")
      set_tests_properties(ari_run_media_images_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
      # A call's window in a terminal (components/call.ari, ARIADNE_CALLS.md §5): no audio here, so
      # it shows who is in the call, who talks and the safety code on demand, and hangs up.
      add_test(NAME ari_run_call_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/call_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/call_terminal.ari" ${_backend}
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
      set_tests_properties(ari_run_call_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
      # Cards from the component library (§6.5): an avatar, a byline, a picture and a failed one.
      add_test(NAME ari_run_media_card_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_in_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_card.ari" ${_backend}
                "pic ready clip failed" 60 "@grace · 2h")
      set_tests_properties(ari_run_media_card_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
        ENVIRONMENT "ARI_FLAGS=--component-path ${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
      # ari-media plays a video: (and opens an audio:) on SDL's dummy sound driver (§5.13).
      if(TARGET ari-media AND CVC_MEDIA_HAVE_FFMPEG)
        add_test(NAME ari_run_media_player_${_backend}
          COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_in_tmux_test.sh"
                  $<TARGET_FILE:ari-media> "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_player.ari"
                  ${_backend} "video playing audio ready" 60)
        set_tests_properties(ari_run_media_player_${_backend} PROPERTIES SKIP_RETURN_CODE 77
          TIMEOUT 60 ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
        # Moving pictures: an animated GIF and WebP, a video avatar, a decorative video and a
        # video background, silent (no sound device opened).
        add_test(NAME ari_run_media_animated_${_backend}
          COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_in_tmux_test.sh"
                  $<TARGET_FILE:ari-media> "${CMAKE_CURRENT_SOURCE_DIR}/tests/media_animated.ari"
                  ${_backend} "vav playing decor playing bg playing" 60)
        set_tests_properties(ari_run_media_animated_${_backend} PROPERTIES SKIP_RETURN_CODE 77
          TIMEOUT 60)
      endif()
      # Windows that close and open again in one run (tests/reopen_refit.ari, driven by its keys):
      # each fits the rows it gained while closed, and on tvision one the user resized (Ctrl-F5)
      # comes back at their size.
      add_test(NAME ari_run_reopen_refit_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/reopen_refit_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reopen_refit.ari" ${_backend})
      set_tests_properties(ari_run_reopen_refit_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
      # A tooltip too long for a row (tests/tooltip_wrap.ari, ARIADNE_SPEC.md §10.2): wrapped to
      # the pane's columns, all of it shown, above tvision's status line; a short one is one row.
      add_test(NAME ari_run_tooltip_wrap_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooltip_wrap_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/tooltip_wrap.ari" ${_backend})
      set_tests_properties(ari_run_tooltip_wrap_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
      # The mouse wheel over a window whose content is taller than it (tests/wheel_scroll.ari),
      # beside the window in front: it scrolls the window under the pointer, and on tvision that
      # window has a scroll bar on its frame.
      add_test(NAME ari_run_wheel_scroll_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/wheel_scroll_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/wheel_scroll.ari" ${_backend})
      set_tests_properties(ari_run_wheel_scroll_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
      # ARIADNE_SHELL_SH20.md F3, F4 (tests/desktop_focus.ari): a click on a window gives it the
      # focus, a press on the bare desktop gives it to the main view, leaving no window focused, a
      # menu's item over the desktop moves none, and a closing window passes it back.
      add_test(NAME ari_run_desktop_focus_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/desktop_focus_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/desktop_focus.ari" ${_backend})
      set_tests_properties(ari_run_desktop_focus_${_backend} PROPERTIES SKIP_RETURN_CODE 77
                           TIMEOUT 90)
      # A right-click menu (§5.30, tests/context_menu.ari) opened by the key a terminal sends for
      # Shift+F10, worked with Down, Enter and Esc; an item runs with the menu's event. tvision
      # only: tvision draws the menu itself, while FTXUI's is the document's own tests: (ari
      # test, ari_context_menu above), with no terminal.
      if(_backend STREQUAL "tvision")
        add_test(NAME ari_run_context_menu_${_backend}
          COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/context_menu_test.sh" $<TARGET_FILE:ari>
                  "${CMAKE_CURRENT_SOURCE_DIR}/tests/context_menu.ari" ${_backend})
        set_tests_properties(ari_run_context_menu_${_backend} PROPERTIES SKIP_RETURN_CODE 77
                             TIMEOUT 60)
      endif()
      # A document's print of an OSC 2 title (tests/print_escape.ari) from init: and from on_tick:
      # leaves the terminal's title alone: escaped before the screen, to the log while it runs, and
      # listed escaped at exit (the ariadne-stdio design, F1).
      add_test(NAME ari_run_print_escape_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/print_escape_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/print_escape.ari" ${_backend})
      set_tests_properties(ari_run_print_escape_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
      # The Ariadne shell (cvc://components/shell.ari, ARIADNE.md §6.8) on the SH1 catalog with
      # two applications opened at start: their menus join the shell's bar and their windows draw.
      add_test(NAME ari_run_shell_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/shell_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne/components/shell.ari"
                "${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/documents/shell_apps.json"
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne" ${_backend})
      set_tests_properties(ari_run_shell_${_backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
      # ARIADNE_SHELL_SH17.md 4.12 (SH17c): the shell with a sandboxed application in a process of
      # its own: it works, what its process prints stays off the screen, and a Ctrl-C closes the
      # shell and its process. Skipped in a build without ari-sandbox.
      add_test(NAME ari_run_shell_sandboxed_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/shell_sandbox_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne/components/shell.ari"
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne" ${_backend})
      set_tests_properties(ari_run_shell_sandboxed_${_backend} PROPERTIES SKIP_RETURN_CODE 77
                           TIMEOUT 90)
      # The nicotina golden on a real terminal (ARIADNE_SHELL.md 4.12, SH15): a click on a fixture
      # feed's link opens the signed archive `ari pack` made, served from localhost, at once, with
      # its badge; a page comes back as kind other. shell_remote_golden checks the rest GL-free.
      add_test(NAME ari_run_shell_remote_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/shell_remote_tmux_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne/components/shell.ari"
                "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne" ${_backend})
      set_tests_properties(ari_run_shell_remote_${_backend} PROPERTIES SKIP_RETURN_CODE 77
        TIMEOUT 90)
      # A file picked in the Runtime's own Open file window (a tvision window on the desktop) and
      # sent in chunks to a probe server (tests/file_pick_upload.ari, docs/ARIADNE.md §10.8).
      add_test(NAME ari_run_file_pick_upload_${_backend}
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/file_pick_upload_test.sh" $<TARGET_FILE:ari>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/file_pick_upload.ari" ${_backend})
      set_tests_properties(ari_run_file_pick_upload_${_backend} PROPERTIES SKIP_RETURN_CODE 77
        TIMEOUT 60)
    endforeach()
    # transfix/libcvc#2030 a mounted application's own saved: keys last across runs: the issue's
    # child.ari alone and mounted under outer.ari, each `ari run --settings-dir DIR` twice, its
    # count kept in its own file alone, and in outer's record for it mounted
    # (tests/saved_mounted_test.sh). One backend: what is kept does not depend on it.
    add_test(NAME ari_run_saved_mounted
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/saved_mounted_test.sh" $<TARGET_FILE:ari>)
    set_tests_properties(ari_run_saved_mounted PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  endif()
endif()

if(EMSCRIPTEN)
  # The browser build: ari.js/ari.wasm plus ari.html, an xterm.js page wired to the module's
  # stdin/stdout, which is all FTXUI's Emscripten screen talks to. Opened on ?src= (or with a page
  # config naming a document), the page runs that document by URL: ari fetches it and the files
  # it imports into MEMFS at their URL paths (cvc/ariadne/web_document.h). Otherwise it runs the
  # one baked in (CVC_ARI_WASM_DOC). The shared component library is embedded where an install
  # keeps it (<prefix>/share/libcvc/ariadne), so cvc://components/... resolves with no download.
  # FTXUI's run loop yields to the browser with emscripten_sleep, hence -sJSPI (which
  # cvc::net's fetch backend needs as well, with -sFETCH). Single-threaded: it runs on the
  # page's main thread and needs no COOP/COEP headers. EXIT_RUNTIME so a document that quits
  # reaches the page's onExit.
  set(CVC_ARI_WASM_DOC "${CMAKE_CURRENT_SOURCE_DIR}/../../examples/ariadne/terminal/terminal_tour.ari"
      CACHE FILEPATH "The .ari document the ari browser build runs")
  get_filename_component(_ari_doc_name "${CVC_ARI_WASM_DOC}" NAME)
  # The page's document when its URL names none: empty for the baked one (the gallery's page);
  # the arigl-web package sets main.ari, so the page is a shell for the documents beside it.
  set(CVC_ARI_WASM_DEFAULT_SRC "" CACHE STRING
      "The document ari.html runs when its URL has no ?src= (relative to the page; empty: the baked one)")
  # xterm.js and its fit and WebGL addons, served beside the page (in xterm/) rather than from a CDN,
  # so the page needs no other origin and runs under a strict Content-Security-Policy. The first
  # found of:
  #   CVC_XTERM_DIR  a directory holding xterm.js, xterm.css, addon-fit.js, addon-webgl.js (and
  #                  LICENSE* files), for a build without the network
  #   the prefix     cvcpkg's xterm-js, xterm-js-addon-fit and xterm-js-addon-webgl packages, in
  #                  share/xterm.js/ (licences in share/doc/xterm-js*/) under CMAKE_PREFIX_PATH or
  #                  CMAKE_FIND_ROOT_PATH
  #   a download     the same pinned npm packages, checked by SHA-256, fetched once into the build
  #                  tree
  # All three are xterm.js 5.5.0, addon-fit 0.10.0 and addon-webgl 0.18.0: the files whose SRI
  # hashes the page pinned when it loaded them from jsDelivr. The image addon (below) is looked for
  # on its own, the same three ways.
  #
  # _ari_xterm_npm(SPEC): fetch a pinned @xterm npm package once into the build tree, checked by
  # SHA-256, and copy the files wanted from its package/ into xterm/. SPEC is
  # name|version|tarball SHA-256|from>to,from>to...
  function(_ari_xterm_npm spec)
    string(REPLACE "|" ";" spec "${spec}")
    list(GET spec 0 _name)
    list(GET spec 1 _ver)
    list(GET spec 2 _sha)
    list(GET spec 3 _files)
    set(_tgz "${CMAKE_CURRENT_BINARY_DIR}/_xterm-dl/${_name}-${_ver}.tgz")
    set(_unpacked "${CMAKE_CURRENT_BINARY_DIR}/_xterm-dl/${_name}-${_ver}")
    if(NOT EXISTS "${_unpacked}/package")
      file(DOWNLOAD "https://registry.npmjs.org/@xterm/${_name}/-/${_name}-${_ver}.tgz" "${_tgz}"
           EXPECTED_HASH SHA256=${_sha} TLS_VERIFY ON STATUS _st)
      list(GET _st 0 _code)
      if(NOT _code EQUAL 0)
        message(FATAL_ERROR "ari: could not download @xterm/${_name} ${_ver} for ari's page (${_st}); "
                            "install cvcpkg's xterm-js packages in the prefix, or set CVC_XTERM_DIR")
      endif()
      file(MAKE_DIRECTORY "${_unpacked}")
      execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xzf "${_tgz}"
                      WORKING_DIRECTORY "${_unpacked}" RESULT_VARIABLE _rc)
      if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "ari: could not unpack ${_tgz}")
      endif()
    endif()
    string(REPLACE "," ";" _files "${_files}")
    foreach(_map IN LISTS _files)
      string(REPLACE ">" ";" _map "${_map}")
      list(GET _map 0 _from)
      list(GET _map 1 _to)
      configure_file("${_unpacked}/package/${_from}" "${_ari_xterm}/${_to}" COPYONLY)
    endforeach()
  endfunction()
  set(CVC_XTERM_DIR "" CACHE PATH
      "xterm.js 5.5.0 + addon-fit 0.10.0 + addon-webgl 0.18.0 for ari's page (empty: the prefix, else download)")
  set(_ari_xterm "${CMAKE_CURRENT_BINARY_DIR}/xterm")
  set(_ari_xterm_files xterm.js xterm.css addon-fit.js addon-webgl.js)
  set(_ari_xterm_from "${CVC_XTERM_DIR}")
  set(_ari_xterm_licenses)
  if(_ari_xterm_from)
    file(GLOB _ari_xterm_licenses "${CVC_XTERM_DIR}/LICENSE*")
  else()
    foreach(_p IN LISTS CMAKE_PREFIX_PATH CMAKE_FIND_ROOT_PATH)
      set(_ok TRUE)
      foreach(_f IN LISTS _ari_xterm_files)
        if(NOT EXISTS "${_p}/share/xterm.js/${_f}")
          set(_ok FALSE)
        endif()
      endforeach()
      if(_ok)
        set(_ari_xterm_from "${_p}/share/xterm.js")
        # share/doc/xterm-js/LICENSE -> LICENSE.xterm, .../xterm-js-addon-fit/LICENSE -> LICENSE.addon-fit
        file(GLOB _docs LIST_DIRECTORIES true "${_p}/share/doc/xterm-js*")
        foreach(_d IN LISTS _docs)
          get_filename_component(_n "${_d}" NAME)
          string(REGEX REPLACE "^xterm-js-?" "" _n "${_n}")
          if(_n STREQUAL "")
            set(_n xterm)
          endif()
          if(EXISTS "${_d}/LICENSE")
            configure_file("${_d}/LICENSE" "${_ari_xterm}/LICENSE.${_n}" COPYONLY)
          endif()
        endforeach()
        break()
      endif()
    endforeach()
  endif()
  if(_ari_xterm_from)
    foreach(_f IN LISTS _ari_xterm_files)
      configure_file("${_ari_xterm_from}/${_f}" "${_ari_xterm}/${_f}" COPYONLY)
    endforeach()
    if(_ari_xterm_licenses)
      file(COPY ${_ari_xterm_licenses} DESTINATION "${_ari_xterm}")
    endif()
    message(STATUS "ari: xterm.js for the browser page from ${_ari_xterm_from}")
  else()
    # name | version | tarball SHA-256 | files wanted from its package/ (-> the name in xterm/)
    set(_ari_xterm_pkgs
        "xterm|5.5.0|bd954fa721872170188cc5d7e83e88db3c83c9a18a4e8d24c2783d26491f59d2|lib/xterm.js>xterm.js,css/xterm.css>xterm.css,LICENSE>LICENSE.xterm"
        "addon-fit|0.10.0|917ac44972453d5eed52edc1e50260c76398ce48cf2290c2e60671102bba0b33|lib/addon-fit.js>addon-fit.js,LICENSE>LICENSE.addon-fit"
        "addon-webgl|0.18.0|6229e5c0b66a9de0e155602e90586605c53b91d6af657a6cbe2b8377d6019370|lib/addon-webgl.js>addon-webgl.js,LICENSE>LICENSE.addon-webgl")
    foreach(_pkg IN LISTS _ari_xterm_pkgs)
      _ari_xterm_npm("${_pkg}")
    endforeach()
    message(STATUS "ari: xterm.js for the browser page downloaded from registry.npmjs.org")
  endif()
  # The xterm.js addons that came after those three, each the release for xterm.js 5.5:
  #   image 0.8.0       Sixel and iTerm2 inline images, which ari draws a document's pictures with
  #                     when the page config asks (--graphics iterm or sixel; see web/ari-web.js);
  #   unicode11 0.8.0   Unicode 11's character widths, which are ari's: an emoji takes two columns
  #                     (xterm.js's own table gives it one, and a line with one ended a column short).
  # Each from CVC_XTERM_DIR or a prefix's share/xterm.js (cvcpkg's xterm-js-addon-<name>) when it is
  # there, else its pinned npm package (the spec _ari_xterm_npm takes).
  set(_ari_addon_dirs "${CVC_XTERM_DIR}")
  foreach(_p IN LISTS CMAKE_PREFIX_PATH CMAKE_FIND_ROOT_PATH)
    list(APPEND _ari_addon_dirs "${_p}/share/xterm.js")
  endforeach()
  foreach(_spec IN ITEMS
      "addon-image|0.8.0|002f7492884300c0ed691bbe7381263d066b6b074d531b131466d8c774565fc0|lib/addon-image.js>addon-image.js,LICENSE>LICENSE.addon-image"
      "addon-unicode11|0.8.0|0202c50aaa686eceb13301875788f6465d35bd0d3304bf26a913a0278e434d0f|lib/addon-unicode11.js>addon-unicode11.js,LICENSE>LICENSE.addon-unicode11")
    string(REGEX REPLACE "\\|.*" "" _name "${_spec}")
    if(_name STREQUAL "addon-unicode11")
      set(_what "Unicode 11 addon")
    else()
      string(REGEX REPLACE "^addon-(.*)" "\\1 addon" _what "${_name}")
    endif()
    set(_from "")
    foreach(_d IN LISTS _ari_addon_dirs)
      if(_d AND EXISTS "${_d}/${_name}.js")
        set(_from "${_d}")
        break()
      endif()
    endforeach()
    if(_from)
      configure_file("${_from}/${_name}.js" "${_ari_xterm}/${_name}.js" COPYONLY)
      # A prefix keeps its licence in share/doc/xterm-js-<name>/; CVC_XTERM_DIR's LICENSE* files
      # were copied above.
      get_filename_component(_root "${_from}/../.." ABSOLUTE)
      if(EXISTS "${_root}/share/doc/xterm-js-${_name}/LICENSE")
        configure_file("${_root}/share/doc/xterm-js-${_name}/LICENSE"
                       "${_ari_xterm}/LICENSE.${_name}" COPYONLY)
      endif()
      message(STATUS "ari: xterm.js's ${_what} for the browser page from ${_from}")
    else()
      _ari_xterm_npm("${_spec}")
      message(STATUS "ari: xterm.js's ${_what} for the browser page downloaded from registry.npmjs.org")
    endif()
  endforeach()
  # The page goes next to <target>.js, with its names filled in by a plain replace (it has no
  # configure_file-style variables). Its loader and style sheet, and xterm/, go beside it; the
  # gallery's build-pages.py copies what <target>.page-files lists along with the page.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/web/ari.html")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/web/ari.html" _ari_html_in)
  # What every page shares, beside the modules: the loader, the style sheet and xterm/. The copy is a
  # target that always runs (cheap), so xterm/ is there whenever a page is built, even when its
  # module is up to date. (The directory is named outright: a $<TARGET_FILE_DIR> of a page here
  # would make the copy depend on the page, a cycle.)
  if(CMAKE_RUNTIME_OUTPUT_DIRECTORY)
    set(_ari_bin "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
  else()
    set(_ari_bin "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
  foreach(_f ari-web.js ari-web.css)
    file(GENERATE OUTPUT "${_ari_bin}/${_f}" INPUT "${CMAKE_CURRENT_SOURCE_DIR}/web/${_f}")
  endforeach()
  add_custom_target(ari_web_assets
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_ari_xterm}" "${_ari_bin}/xterm"
    VERBATIM)
  function(ari_wasm_page target label hint)
    target_compile_definitions(${target} PRIVATE CVC_ARIADNE_WASM_DOC="/${_ari_doc_name}"
                                                 CVC_ARI_COMPONENT_DIR="/usr/share/libcvc/ariadne")
    target_link_options(${target} PRIVATE
      "--embed-file=${CVC_ARI_WASM_DOC}@/${_ari_doc_name}"
      "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne/components@/usr/share/libcvc/ariadne/components"
      "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne/themes@/usr/share/libcvc/ariadne/themes"
      -sJSPI
      -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=2097152
      -sFETCH=1
      -sEXIT_RUNTIME=1
      # The page reports the xterm.js size through FTXUI's resize hook, and tvision's.
      ${ARGN})
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${CVC_ARI_WASM_DOC}")
    set(_html "${_ari_html_in}")
    string(REPLACE "@ARI_WASM_DOC_NAME@" "${_ari_doc_name}" _html "${_html}")
    string(REPLACE "@ARI_WASM_MODULE@" "${target}" _html "${_html}")
    string(REPLACE "@ARI_WASM_LABEL@" "${label}" _html "${_html}")
    string(REPLACE "@ARI_WASM_HINT@" "${hint}" _html "${_html}")
    string(REPLACE "@ARI_WASM_DEFAULT_SRC@" "${CVC_ARI_WASM_DEFAULT_SRC}" _html "${_html}")
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:${target}>/${target}.html" CONTENT "${_html}")
    add_dependencies(${target} ari_web_assets)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:${target}>/${target}.page-files"
         CONTENT "ari-web.js\nari-web.css\nxterm\n")
  endfunction()
  ari_wasm_page(ari "ari"
    "Tab / Enter / arrows · mouse · F10 menu · Ctrl-C asks, twice quits"
    -sEXPORTED_FUNCTIONS=_main,_ftxui_on_resize)
  # CI's network checks (ci.yml, "ari terminal backend (wasm, node)") run tests/net_probe.ari and
  # tests/l4_frames.ari against tests/net_probe_server.py, and tests/l4_ws.ari against
  # tests/ws_probe_server.py, under node, its canvas check tests/canvas_terminal.ari and its stdio
  # check tests/stdio_print.ari: the documents go into MEMFS at /tests. Off by default, so
  # the published page does not carry them.
  option(CVC_ARI_WASM_TEST_DOCS "Embed src/ari/tests at /tests in the wasm ari (CI)" OFF)
  if(CVC_ARI_WASM_TEST_DOCS)
    target_link_options(ari PRIVATE "--embed-file=${CMAKE_CURRENT_SOURCE_DIR}/tests@/tests")
    set_property(TARGET ari APPEND PROPERTY LINK_DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/net_probe.ari"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/oidc_probe.ari"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/l4_frames.ari"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/l4_ws.ari"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/canvas_terminal.ari"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/stdio_print.ari")
  endif()
  # ari_tvision: the same runner and document on the tvision desktop (movable, overlapping
  # windows, a menu bar and a status line), when libcvc has the tvision backend: on wasm that is
  # cvcpkg's tvision with its browser console (src/cvc/CMakeLists.txt). Out of ALL like the gallery
  # demos; examples/web/build-wasm-demo.sh builds it by name.
  if(CVC_ARIADNE_TVISION_ENABLED)
    add_executable(ari_tvision EXCLUDE_FROM_ALL main.cpp)
    if(TARGET cvc::cvc)
      target_link_libraries(ari_tvision PRIVATE cvc::cvc)
    else()
      target_link_libraries(ari_tvision PRIVATE cvc)
    endif()
    target_compile_definitions(ari_tvision PRIVATE CVC_ARI_WASM_BACKEND="tvision")
    cvc_document_host_stack(ari_tvision)
    ari_wasm_page(ari_tvision "ari · tvision"
      "drag a window by its title · F10 menu · F6 next window · Alt-X quits"
      -sEXPORTED_FUNCTIONS=_main,_ftxui_on_resize,_tvision_set_screen_size)
  endif()
endif()
