# pycvc — SWIG Python bindings for libcvc (Phase-13 modernization deliverable).
#
# Two independently-selectable modules that ship as SEPARATE, side-by-side
# cvcpkg packages (installable together):
#   * pycvc     (CORE=ON,  GL=OFF) — the numpy bindings, no VTK.
#   * pycvc-gl  (CORE=OFF, GL=ON)  — only the scene module; depends on the
#                                    `pycvc` package for the core at runtime.
# In-tree / dev builds default both ON, so one build produces both modules.
#
# Dual-mode:
#   * In-tree  — add_subdirectory(bindings/pycvc) from libcvc with
#                -DCVC_BUILD_PYCVC=ON; links the in-tree `cvc` target.
#   * Standalone — `cmake -S bindings/pycvc -B build
#                   -DCMAKE_PREFIX_PATH="<cvcpkg-prefix>;<installed-libcvc-sdk>"`
#                consumes libcvc via find_package(cvc CONFIG), like volrover3.
#                The bindings pick up CUDA automatically when the resolved
#                libcvc is the CUDA variant (cvc::cvc carries CVC_USING_CUDA in
#                its interface compile defs), so pycvc/pycvc-gl work against
#                both libcvc and libcvc-cuda.
cmake_minimum_required(VERSION 3.16)

# Standalone iff this directory is the top of the CMake build.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(pycvc LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  find_package(cvc CONFIG REQUIRED)
  set(_PYCVC_CVC_TARGET cvc::cvc)
else()
  # Part of the libcvc build: the `cvc` library target already exists.
  set(_PYCVC_CVC_TARGET cvc)
  # Re-import the Boost targets cvc links PUBLIC so its transitive link evaluates in
  # this directory scope, and in the cvcGL added below it (src/arisrv/CMakeLists.txt
  # explains why).
  if(NOT TARGET Boost::filesystem)
    find_package(Boost REQUIRED COMPONENTS thread date_time regex filesystem program_options
                 OPTIONAL_COMPONENTS system chrono)
  endif()
endif()

# ── Which SWIG ───────────────────────────────────────────────────────────────
# The bindings are generated with the cvcpkg `swig` (a host_tool of every pycvc
# recipe), never a system one. Name it explicitly whenever you can:
#   -DSWIG_EXECUTABLE=<prefix>/bin/swig -DSWIG_DIR=<prefix>/share/swig/<ver>
# and add -DCVC_PYCVC_REQUIRE_SWIG_VERSION=<major.minor> (the CI lanes do) to
# turn any other SWIG into a configure error instead of a different wrapper.
#
# Left to itself FindSWIG is NOT prefix-first: it hands find_program the
# versioned names (swig4.0, swig3.0, ...) BEFORE plain `swig`, and find_program
# tries one name in every directory before the next. So a distro
# /usr/bin/swig4.0 beats <prefix>/bin/swig even when that prefix leads
# CMAKE_PREFIX_PATH -- which is how the publish lanes quietly generated pycvc
# with Ubuntu's SWIG 4.0.2. Look for a plain `swig` in the CMake prefixes first,
# so a cvcpkg prefix wins; only if none has one does FindSWIG search the system.
if(NOT SWIG_EXECUTABLE)
  find_program(SWIG_EXECUTABLE NAMES swig NAMES_PER_DIR
    NO_SYSTEM_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
endif()
# The packaged swig reports its BUILDER's library dir (`swig -swiglib` prints
# /tmp/cvcpkg-builder/...), so FindSWIG cannot derive SWIG_DIR from it and every
# swig run would die with "Unable to find 'swig.swg'". Use the share/swig/<ver>
# installed beside the executable instead; UseSWIG passes SWIG_DIR to each swig
# run as SWIG_LIB.
if(SWIG_EXECUTABLE AND NOT SWIG_DIR AND NOT DEFINED ENV{SWIG_LIB})
  get_filename_component(_pycvc_swig_prefix "${SWIG_EXECUTABLE}" DIRECTORY)
  get_filename_component(_pycvc_swig_prefix "${_pycvc_swig_prefix}" DIRECTORY)
  file(GLOB _pycvc_swig_libs "${_pycvc_swig_prefix}/share/swig/*/swig.swg")
  list(LENGTH _pycvc_swig_libs _pycvc_swig_nlibs)
  if(_pycvc_swig_nlibs EQUAL 1)
    list(GET _pycvc_swig_libs 0 _pycvc_swig_lib)
    get_filename_component(_pycvc_swig_lib "${_pycvc_swig_lib}" DIRECTORY)
    set(SWIG_DIR "${_pycvc_swig_lib}" CACHE PATH "SWIG runtime library (swig.swg) directory")
  elseif(_pycvc_swig_nlibs GREATER 1)
    # Several share/swig/<ver> trees (e.g. left over from an upgrade): pairing the binary with
    # another version's runtime library would generate wrong code silently, so make the caller pick.
    message(FATAL_ERROR "pycvc: ${_pycvc_swig_prefix}/share/swig holds several SWIG libraries "
                        "(${_pycvc_swig_libs}); pass -DSWIG_DIR=<the one matching ${SWIG_EXECUTABLE}>.")
  endif()
endif()
find_package(SWIG 4.0 REQUIRED COMPONENTS python)
set(CVC_PYCVC_REQUIRE_SWIG_VERSION "" CACHE STRING
  "Fail configure unless SWIG is this version (e.g. 4.4 or 4.4.1). Empty accepts any SWIG >= 4.0.")
message(STATUS "pycvc: SWIG ${SWIG_VERSION}: ${SWIG_EXECUTABLE} (library: ${SWIG_DIR})")
if(CVC_PYCVC_REQUIRE_SWIG_VERSION)
  # Ask the executable itself: FindSWIG caches SWIG_VERSION and does not re-run `swig -version`
  # when SWIG_EXECUTABLE changes in a reused build directory, so the cached value can describe a
  # different binary than the one that will generate the wrappers.
  execute_process(COMMAND "${SWIG_EXECUTABLE}" -version OUTPUT_VARIABLE _pycvc_swig_out
                  ERROR_QUIET RESULT_VARIABLE _pycvc_swig_rc)
  string(REGEX MATCH "SWIG Version ([0-9]+(\\.[0-9]+)*)" _pycvc_swig_m "${_pycvc_swig_out}")
  set(_pycvc_swig_actual "${CMAKE_MATCH_1}")
  string(REPLACE "." "\\." _pycvc_swig_want "${CVC_PYCVC_REQUIRE_SWIG_VERSION}")
  if(NOT _pycvc_swig_rc EQUAL 0 OR NOT _pycvc_swig_actual MATCHES "^${_pycvc_swig_want}(\\.|$)")
    message(FATAL_ERROR
      "pycvc: SWIG '${_pycvc_swig_actual}' at ${SWIG_EXECUTABLE} is not the required "
      "${CVC_PYCVC_REQUIRE_SWIG_VERSION}. Build the bindings with the cvcpkg swig: "
      "-DSWIG_EXECUTABLE=<prefix>/bin/swig -DSWIG_DIR=<prefix>/share/swig/<ver>.")
  endif()
endif()
include(UseSWIG)
find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module NumPy)

# ── SWIG regeneration dependencies (derived, never hand-listed) ──────────────
# swig parses every file a .i pulls in with %include / %import, so all of them
# have to be dependencies of the GENERATE step. A missing one is invisible: the
# stale <module>_wrap.cxx still compiles and links, and the only symptom is a
# Python API that silently reflects the PREVIOUS version of the header. Being
# an ordinary compile dependency of the generated wrapper is NOT enough — that
# recompiles the stale wrapper, it does not regenerate it.
#
# So scan the set out of the interface files rather than hand-listing it: the
# hand-written list drifted, and every directly-wrapped libcvc/cvcGL header
# (geometry.h, volume.h, cvc/gl/*.h, ...) was missing from it.

# cvc_swig_interface_deps(<out-var> <entry .i> [SEARCH_DIRS <dir>...])
#   Absolute paths of the project files <entry .i> pulls in via %include /
#   %import (and quoted #include, for the headers pasted into the wrapper's
#   %{ %} block), following nested .i files. Every scanned file also becomes a
#   CMAKE_CONFIGURE_DEPENDS, so adding a %include re-runs the scan by itself.
function(cvc_swig_interface_deps outvar entry)
  cmake_parse_arguments(PARSE_ARGV 2 _arg "" "" "SEARCH_DIRS")
  set(_pending "${entry}")
  set(_scanned "")
  set(_deps "")
  while(_pending)
    list(POP_FRONT _pending _file)
    if("${_file}" IN_LIST _scanned)
      continue()
    endif()
    list(APPEND _scanned "${_file}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_file}")
    # %include "x.h" / %import(module="m") "x.i" / #include "x.h"
    file(STRINGS "${_file}" _refs REGEX "^[ \t]*[%#](include|import)[^\"]*\"[^\"]+\"")
    foreach(_ref IN LISTS _refs)
      # the LAST quoted token on the line is the file (%import may carry
      # quoted options ahead of it).
      string(REGEX MATCH "\"([^\"]+)\"[^\"]*$" _match "${_ref}")
      set(_rel "${CMAKE_MATCH_1}")
      set(_resolved "")
      foreach(_dir IN LISTS _arg_SEARCH_DIRS)
        if(EXISTS "${_dir}/${_rel}")
          get_filename_component(_resolved "${_dir}/${_rel}" ABSOLUTE)
          break()
        endif()
      endforeach()
      if(NOT _resolved)
        # Not one of ours (VTK, Python, ...) — the compiler tracks those for
        # the wrapper's own compilation. A %include'd one is a real gap though,
        # since swig reads it to build the wrapper.
        if(_ref MATCHES "^[ \t]*%")
          message(AUTHOR_WARNING
            "pycvc: '${_rel}' (pulled in by ${_file}) is outside the SWIG search "
            "dirs, so editing it will not regenerate the wrapper.")
        endif()
        continue()
      endif()
      if(NOT "${_resolved}" IN_LIST _deps)
        list(APPEND _deps "${_resolved}")
        if(_resolved MATCHES "\\.i$")
          list(APPEND _pending "${_resolved}")
        endif()
      endif()
    endforeach()
  endwhile()
  list(REMOVE_ITEM _deps "${entry}")  # already swig's MAIN_DEPENDENCY
  set(${outvar} "${_deps}" PARENT_SCOPE)
endfunction()

# Header roots of the resolved libcvc/cvcGL targets, so the scan finds the
# wrapped headers in a standalone build (installed SDK) too. In-tree targets
# carry $<BUILD_INTERFACE:...> genexes; unwrap those and drop anything else
# that is still a genex.
function(cvc_target_header_dirs outvar)
  set(_dirs "")
  foreach(_tgt IN LISTS ARGN)
    if(NOT TARGET ${_tgt})
      continue()
    endif()
    get_target_property(_inc ${_tgt} INTERFACE_INCLUDE_DIRECTORIES)
    foreach(_dir IN LISTS _inc)
      string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" _dir "${_dir}")
      if(NOT _dir MATCHES "\\$<" AND IS_DIRECTORY "${_dir}")
        list(APPEND _dirs "${_dir}")
      endif()
    endforeach()
  endforeach()
  set(${outvar} "${_dirs}" PARENT_SCOPE)
endfunction()

# pycvc_*.h/.i sit next to this file; the wrapped libcvc headers come from the
# source tree in-tree and from the installed SDK standalone.
cvc_target_header_dirs(_PYCVC_CVC_HEADER_DIRS ${_PYCVC_CVC_TARGET})
set(_PYCVC_SWIG_SEARCH_DIRS "${CMAKE_CURRENT_SOURCE_DIR}" ${_PYCVC_CVC_HEADER_DIRS})
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  list(INSERT _PYCVC_SWIG_SEARCH_DIRS 1 "${CMAKE_CURRENT_SOURCE_DIR}/../../inc")
endif()

set_property(SOURCE pycvc.i PROPERTY CPLUSPLUS ON)
cvc_swig_interface_deps(_PYCVC_SWIG_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/pycvc.i"
  SEARCH_DIRS ${_PYCVC_SWIG_SEARCH_DIRS})
set_property(SOURCE pycvc.i PROPERTY DEPENDS ${_PYCVC_SWIG_DEPS})

# Shared by both modules — defined before either option block so the scene
# module can install/test even when the core module isn't built in this run.
enable_testing()
# site-packages of the prefix interpreter (where python_sdist recipes install).
#
# ASK the interpreter; do not assume a layout. The POSIX scheme is
# lib/pythonX.Y/site-packages, but Windows CPython uses Lib/site-packages and
# searches ONLY that. Hardcoding the POSIX form meant a Windows install landed
# in a directory sys.path never contains: `import pycvc` failed even though the
# files were sitting in the prefix, which reads as a missing package rather
# than a misfiled one.
#
# Except on Emscripten: the target there is the wasm CPython, whose layout is the POSIX one
# (lib/pythonX.Y/site-packages, as the deps prefix's wasm python312 has it), but the interpreter
# CMake was given is the build host's native one (the wasm one cannot run), and a Windows host's
# would answer Lib/site-packages. So a wasm build stages the same tree on every build host.
if(EMSCRIPTEN)
  set(_PYCVC_SITEDIR "lib/python${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}/site-packages")
  set(_pycvc_sitedir_rc 0)
else()
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c
      "import os,sys,sysconfig;print(os.path.relpath(sysconfig.get_paths()['platlib'],sys.prefix).replace(os.sep,'/'))"
    OUTPUT_VARIABLE _PYCVC_SITEDIR
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _pycvc_sitedir_rc)
endif()
if(NOT _pycvc_sitedir_rc EQUAL 0 OR _PYCVC_SITEDIR STREQUAL "" OR _PYCVC_SITEDIR MATCHES "^\\.\\.")
  if(WIN32)
    set(_PYCVC_SITEDIR "Lib/site-packages")
  else()
    set(_PYCVC_SITEDIR
      "lib/python${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}/site-packages")
  endif()
endif()
message(STATUS "pycvc: installing python modules to \${CMAKE_INSTALL_PREFIX}/${_PYCVC_SITEDIR}")
# The installed extension modules find libcvc, VTK and the rest of the prefix's
# lib/ through a RUNPATH relative to their site-packages directory, so `import
# pycvc` works without LD_LIBRARY_PATH (CMake/CvcInstallRpath.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
# libcvc.so must be on the loader path for the tests; the dual-mode cvc target's
# output dir works both in-tree (built target) and standalone (imported target).
set(_PYCVC_TEST_LIBPATH "$<TARGET_FILE_DIR:${_PYCVC_CVC_TARGET}>")
# The environment of a pycvc ctest entry: PYTHONPATH (the PYTHONPATH dirs, in order) and
# the loader path to the LIBDIRS (libcvc's, cvcGL's).
#   * POSIX: PYTHONPATH and LD_LIBRARY_PATH (followed by the configuring shell's).
#   * Windows: Python 3.8+ ignores PATH when it loads an extension module's DLLs, and
#     PYTHONPATH is ;-separated. CVC_DLL_DIRS lists the LIBDIRS and the bin/ of every
#     CMAKE_PREFIX_PATH entry (the dependencies' DLLs); ctest_site/sitecustomize.py, first
#     on PYTHONPATH, passes each to os.add_dll_directory in every interpreter the test
#     starts. Output is UTF-8, so a test can print any character with stdout redirected
#     (ctest's pipe would otherwise be the ANSI code page, cp1252 here).
set(_PYCVC_PREFIX_BIN_DIRS "")
if(WIN32)
  foreach(_p IN LISTS CMAKE_PREFIX_PATH)
    file(TO_CMAKE_PATH "${_p}" _p)
    if(IS_DIRECTORY "${_p}/bin")
      list(APPEND _PYCVC_PREFIX_BIN_DIRS "${_p}/bin")
    endif()
  endforeach()
endif()
function(cvc_pycvc_test_env outvar)
  cmake_parse_arguments(PARSE_ARGV 1 _arg "" "" "PYTHONPATH;LIBDIRS")
  if(WIN32)
    set(_dll_dirs ${_arg_LIBDIRS} ${_PYCVC_PREFIX_BIN_DIRS})
    # An entry's own ';' is escaped: ENVIRONMENT is a ;-list of NAME=value entries.
    list(JOIN _arg_PYTHONPATH "\\;" _pythonpath)
    list(JOIN _dll_dirs "\\;" _dll_dirs)
    set(_env "PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}/ctest_site\\;${_pythonpath}"
             "CVC_DLL_DIRS=${_dll_dirs}" "PYTHONIOENCODING=utf-8")
  else()
    list(JOIN _arg_PYTHONPATH ":" _pythonpath)
    list(JOIN _arg_LIBDIRS ":" _libpath)
    set(_env "PYTHONPATH=${_pythonpath}" "LD_LIBRARY_PATH=${_libpath}:$ENV{LD_LIBRARY_PATH}")
  endif()
  set(${outvar} "${_env}" PARENT_SCOPE)
endfunction()

# On Emscripten there are no shared (dlopen'd) Python extension modules: build
# the SWIG wrappers as STATIC archives whose `PyInit__<mod>` symbols the wasm
# host launcher registers via PyImport_AppendInittab before Py_Initialize (see
# wasm/pycvc_host.cpp and §2.1 of docs/roadmap/static-single-binary-python.md).
# SWIG marks PyInit_ as PyMODINIT_FUNC (visibility default), so it survives in the
# archive; the launcher references it (and force-loads the archive) to pull it in.
set(_PYCVC_SWIG_TYPE MODULE)
if(EMSCRIPTEN)
  set(_PYCVC_SWIG_TYPE STATIC)
endif()

# ── Core pycvc — cvc::geometry/volume facades + zero-copy numpy views ──
option(CVC_BUILD_PYCVC_CORE "Build the core pycvc numpy bindings module" ON)
if(CVC_BUILD_PYCVC_CORE)
  swig_add_library(pycvc
    TYPE ${_PYCVC_SWIG_TYPE}
    LANGUAGE python
    SOURCES pycvc.i pycvc_context.cpp pycvc_algorithm.cpp pycvc_state.cpp pycvc_exec.cpp
            pycvc_exec_pool.cpp
  )
  target_include_directories(pycvc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(pycvc PRIVATE ${_PYCVC_CVC_TARGET} Python3::Module Python3::NumPy)
  set_target_properties(pycvc PROPERTIES
    SWIG_USE_TARGET_INCLUDE_DIRECTORIES ON
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  )
  cvc_set_install_rpath(pycvc "${_PYCVC_SITEDIR}")
  # LIBRARY covers the shared (native) module; ARCHIVE the static wasm archive.
  install(TARGETS pycvc
    LIBRARY DESTINATION "${_PYCVC_SITEDIR}" COMPONENT pycvc
    ARCHIVE DESTINATION "${_PYCVC_SITEDIR}" COMPONENT pycvc)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pycvc.py"
    DESTINATION "${_PYCVC_SITEDIR}" COMPONENT pycvc)
  # pycvc.ariadne (Host, serve_asgi: Python services beside the relay), pure Python: the module
  # arisrvx builds in (src/ariadne_python/ariadne_server.py), beside pycvc.py as _pycvc_ariadne.py,
  # which pycvc imports as pycvc.ariadne. Copied into the build tree too, for the tests there.
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../../src/ariadne_python/ariadne_server.py"
                 "${CMAKE_CURRENT_BINARY_DIR}/_pycvc_ariadne.py" COPYONLY)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/_pycvc_ariadne.py"
    DESTINATION "${_PYCVC_SITEDIR}" COMPONENT pycvc)
  # pycvc.ari (Host: an Ariadne document run from a Python program), pure Python: pymod/ari.py,
  # beside pycvc.py as _pycvc_ari.py, which pycvc imports as pycvc.ari. Only a window or offscreen
  # Host imports pycvc_gl, so arix's programs need pycvc alone; pycvc_gl.ariadne is this module.
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/pymod/ari.py"
                 "${CMAKE_CURRENT_BINARY_DIR}/_pycvc_ari.py" COPYONLY)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/_pycvc_ari.py"
    DESTINATION "${_PYCVC_SITEDIR}" COMPONENT pycvc)
  # ctest: facades + zero-copy numpy views end-to-end.
  cvc_pycvc_test_env(_pycvc_test_env
    PYTHONPATH "${CMAKE_CURRENT_BINARY_DIR}" LIBDIRS "${_PYCVC_TEST_LIBPATH}")
  foreach(_t pycvc_smoke:test_pycvc.py pycvc_numpy:test_pycvc_numpy.py
             pycvc_memory:test_pycvc_memory.py pycvc_threading:test_pycvc_threading.py
             pycvc_app:test_pycvc_app.py pycvc_filters:test_pycvc_filters.py
             pycvc_algorithm:test_pycvc_algorithm.py
             pycvc_params:test_pycvc_params.py
             pycvc_jobs:test_pycvc_jobs.py
             pycvc_skeleton:test_pycvc_skeleton.py
             pycvc_tight_cocone:test_pycvc_tight_cocone.py
             pycvc_pocket_tunnel:test_pycvc_pocket_tunnel.py
             pycvc_secondary_structures:test_pycvc_secondary_structures.py
             pycvc_surface_curation:test_pycvc_surface_curation.py
             pycvc_super_secondary:test_pycvc_super_secondary.py
             pycvc_hls_surface:test_pycvc_hls_surface.py
             pycvc_level_set:test_pycvc_level_set.py
             pycvc_contours:test_pycvc_contours.py
             pycvc_point_classes:test_pycvc_point_classes.py
             pycvc_segmentation:test_pycvc_segmentation.py
             pycvc_material_classes:test_pycvc_material_classes.py
             pycvc_tiler:test_pycvc_tiler.py
             pycvc_volume_slice:test_pycvc_volume_slice.py
             pycvc_volume_filter:test_pycvc_volume_filter.py
             pycvc_volume_grid:test_pycvc_volume_grid.py
             pycvc_volume_grid_segment:test_pycvc_volume_grid_segment.py
             pycvc_volume_grid_contours:test_pycvc_volume_grid_contours.py
             pycvc_mol:test_pycvc_mol.py
             pycvc_image:test_pycvc_image.py
             pycvc_model:test_pycvc_model.py
             pycvc_state:test_pycvc_state.py
             pycvc_distributed_state:test_pycvc_distributed_state.py
             pycvc_async:test_pycvc_async.py
             pycvc_exec:test_pycvc_exec.py
             pycvc_exec_async:test_pycvc_exec_async.py
             pycvc_exec_coro:test_pycvc_exec_coro.py
             pycvc_exec_pool:test_pycvc_exec_pool.py
             pycvc_ariadne:test_pycvc_ariadne.py
             pycvc_ariadne_server:test_pycvc_ariadne_server.py
             pycvc_gym:test_pycvc_gym.py
             pycvc_ariadne_harness:test_pycvc_ariadne_harness.py
             pycvc_ariadne_harness_world:test_pycvc_ariadne_harness_world.py
             pycvc_ari_coverage:test_pycvc_ari_coverage.py
             pycvc_ariadne_bridge:test_pycvc_ariadne_bridge.py
             pycvc_net:test_pycvc_net.py
             pycvc_net_connect:test_pycvc_net_connect.py
             pycvc_http:test_pycvc_http.py
             pycvc_process:test_pycvc_process.py
             pycvc_world_entities:test_pycvc_world_entities.py
             pycvc_world_trace:test_pycvc_world_trace.py
             pycvc_world_poses:test_pycvc_world_poses.py
             pycvc_state_exec:test_pycvc_state_exec.py
             pycvc_state_exec_sched:test_pycvc_state_exec_sched.py
             pycvc_state_exec_eval:test_pycvc_state_exec_eval.py
             pycvc_state_exec_data:test_pycvc_state_exec_data.py
             pycvc_state_exec_exceptions:test_pycvc_state_exec_exceptions.py
             pycvc_state_exec_async:test_pycvc_state_exec_async.py
             pycvc_state_exec_locks:test_pycvc_state_exec_locks.py
             pycvc_world_clock:test_pycvc_world_clock.py
             pycvc_input_trace:test_pycvc_input_trace.py
             pycvc_nav_lab:test_pycvc_nav_lab.py
             pycvc_ph:test_pycvc_ph.py
             pycvc_nav_coph:test_pycvc_nav_coph.py
             pycvc_world_units:test_pycvc_world_units.py
             pycvc_dataprep:test_pycvc_dataprep.py
             pycvc_volslice:test_pycvc_volslice.py
             pycvc_nav_train:test_pycvc_nav_train.py
             pycvc_nav_belief:test_pycvc_nav_belief.py
             pycvc_nav_belief_controller:test_pycvc_nav_belief_controller.py
             pycvc_nav_routes:test_pycvc_nav_routes.py
             pycvc_nav_override:test_pycvc_nav_override.py
             pycvc_nav_agents:test_pycvc_nav_agents.py
             pycvc_plant_host:test_pycvc_plant_host.py
             pycvc_nav_telemetry:test_pycvc_nav_telemetry.py
             pycvc_nav_fog:test_pycvc_nav_fog.py
             pycvc_nav_governor:test_pycvc_nav_governor.py
             pycvc_nav_cuda:test_pycvc_nav_cuda.py
             pycvc_integration:test_pycvc_integration.py
             pycvc_proxy_hooks:test_pycvc_proxy_hooks.py
             pycvc_lod:test_pycvc_lod.py
             pycvc_world_geometry:test_pycvc_world_geometry.py
             pycvc_world_spec:test_pycvc_world_spec.py
             pycvc_world_family:test_pycvc_world_family.py
             pycvc_nav_train_worlds:test_pycvc_nav_train_worlds.py
             pycvc_nav_runs:test_pycvc_nav_runs.py
             pycvc_data:test_pycvc_data.py
             pycvc_raster:test_pycvc_raster.py)
    string(REPLACE ":" ";" _pair "${_t}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _script)
    add_test(NAME ${_name}
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/${_script})
    set_tests_properties(${_name} PROPERTIES ENVIRONMENT "${_pycvc_test_env}")
  endforeach()
  # The physics world, its vehicles and the navigator's plant (NAV-VEHICLE-PHYSICS-ROADMAP.md,
  # P6). With the tests built, physics_parity_test is the C++ reference Python must match bit
  # for bit; without it the test checks the cross-platform golden hash alone.
  set(_pycvc_physics_env "${_pycvc_test_env}")
  if(TARGET physics_parity_test)
    list(APPEND _pycvc_physics_env "CVC_PHYSICS_PARITY_EXE=$<TARGET_FILE:physics_parity_test>")
  endif()
  add_test(NAME pycvc_physics
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_physics.py)
  set_tests_properties(pycvc_physics PROPERTIES ENVIRONMENT "${_pycvc_physics_env}")
  # The water physics' knobs (OCEAN-AND-WEATHER-ROADMAP.md): the wake, wading, the wind and boats,
  # against C++'s pinned hashes and its tests' scenarios.
  add_test(NAME pycvc_physics_water
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_physics_water.py)
  set_tests_properties(pycvc_physics_water PROPERTIES ENVIRONMENT "${_pycvc_test_env}")
  # cvc::physics::mujoco_robot (docs/MUJOCO.md). With CVC_WITH_MUJOCO the test drives the Go2 from
  # cvcpkg's mujoco-menagerie, whose directory it gets in CVC_MUJOCO_MENAGERIE_DIR; without it, it
  # checks that the robot refuses.
  set(_pycvc_mujoco_env "${_pycvc_test_env}")
  if(CVC_WITH_MUJOCO)
    find_path(CVC_MUJOCO_MENAGERIE_DIR unitree_go2/scene.xml PATH_SUFFIXES share/mujoco-menagerie
              NO_SYSTEM_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
    if(CVC_MUJOCO_MENAGERIE_DIR)
      list(APPEND _pycvc_mujoco_env "CVC_MUJOCO_MENAGERIE_DIR=${CVC_MUJOCO_MENAGERIE_DIR}")
    endif()
  endif()
  add_test(NAME pycvc_mujoco
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_mujoco.py)
  set_tests_properties(pycvc_mujoco PROPERTIES ENVIRONMENT "${_pycvc_mujoco_env}")
  # The Go2 lab (legged_robot, legged_plant, policy files): the policy files in every build, the
  # robot with CVC_WITH_MUJOCO and the Menagerie.
  add_test(NAME pycvc_legged
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_legged.py)
  set_tests_properties(pycvc_legged PROPERTIES ENVIRONMENT "${_pycvc_mujoco_env}")
endif() # CVC_BUILD_PYCVC_CORE

# ── pycvc_gl — direct wrap of the cvcGL scene graph (scriptable; needs VTK) ──
# pycvc_gl `%import`s pycvc.i for cross-module types and `import pycvc` at
# runtime, so the pycvc-gl package depends on the pycvc package. It wraps the
# REAL cvcGL classes (SceneGraph + the node hierarchy) directly — no facade — so
# it does not need the core module built here.
option(CVC_BUILD_PYCVC_GL "Build the pycvc.gl scene bindings (needs cvcGL + VTK)" ON)
# The VTK-Python bridge (live vtkmodules objects <-> C++ vtkProp*/vtkRenderer*)
# needs the vtk-python package (vtkWrappingPythonCore, a shared cp-ABI lib). Turn
# OFF to drop the bridge so pycvc_gl links against CORE VTK + libpython only —
# e.g. a static wasm build, where vtk-python does not exist. The scene surface
# (nodes, transforms, camera, lights, transfer functions) is unaffected; only
# Python<->vtkmodules object marshaling is dropped (vtk pointers become opaque).
option(CVC_PYCVCGL_VTK_BRIDGE "Wrap the VTK-Python bridge in pycvc_gl (needs vtk-python)" ON)
if(CVC_BUILD_PYCVC_GL)
  # cvcGL (the sibling scene-graph library) is dual-mode like cvc above:
  #   * Standalone — consume the installed cvcGL via find_package(cvcGL CONFIG)
  #                  and link the imported cvc::cvcGL (the `cvcgl` cvcpkg pkg).
  #   * In-tree    — build it here via add_subdirectory and link the `cvcGL`
  #                  target (which also aliases cvc::cvcGL).
  if(TARGET cvcGL)
    # Already built in-tree (e.g. top-level CVC_BUILD_CVCGL) — reuse that target.
    set(_PYCVC_CVCGL_TARGET cvcGL)
    set(_PYCVC_GL_TEST_LIBPATH "$<TARGET_FILE_DIR:cvcGL>")
  elseif(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    find_package(cvcGL CONFIG REQUIRED)
    set(_PYCVC_CVCGL_TARGET cvc::cvcGL)
    # Imported cvcGL is a static archive — no runtime dir to add to the loader
    # path, so the scene test relies only on the cvc/VTK dirs.
    set(_PYCVC_GL_TEST_LIBPATH "")
  else()
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../src/cvcGL
                     ${CMAKE_CURRENT_BINARY_DIR}/cvcGL)
    set(_PYCVC_CVCGL_TARGET cvcGL)
    set(_PYCVC_GL_TEST_LIBPATH "$<TARGET_FILE_DIR:cvcGL>")
  endif()
  set_property(SOURCE pycvc_gl.i PROPERTY CPLUSPLUS ON)
  # Same derived dependency scan as the core module (see above). Recursing
  # through the %import'd pycvc.i means the cvcGL headers wrapped here AND the
  # core headers whose types cross the module boundary all retrigger swig.
  cvc_target_header_dirs(_PYCVC_CVCGL_HEADER_DIRS ${_PYCVC_CVCGL_TARGET})
  cvc_swig_interface_deps(_PYCVC_GL_SWIG_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/pycvc_gl.i"
    SEARCH_DIRS ${_PYCVC_SWIG_SEARCH_DIRS} ${_PYCVC_CVCGL_HEADER_DIRS})
  set_property(SOURCE pycvc_gl.i PROPERTY DEPENDS ${_PYCVC_GL_SWIG_DEPS})
  # Pass the bridge flag to SWIG's own preprocessor so the #ifdef'd bridge
  # typemaps in pycvc_gl.i are (or aren't) emitted. The matching C++ define for
  # the generated wrapper TU is set via target_compile_definitions below.
  if(CVC_PYCVCGL_VTK_BRIDGE)
    set_property(SOURCE pycvc_gl.i APPEND PROPERTY COMPILE_OPTIONS -DCVC_PYCVCGL_VTK_BRIDGE)
  endif()
  # pycvc_scene.cpp holds only the standalone VTK render helpers + the Python
  # vtkProp bridge (free functions); the scene model itself is the directly
  # %include'd cvcGL headers, which cross cvc::geometry/cvc::volume in via %import.
  swig_add_library(pycvc_gl
    TYPE ${_PYCVC_SWIG_TYPE}
    LANGUAGE python
    SOURCES pycvc_gl.i pycvc_scene.cpp
  )
  target_include_directories(pycvc_gl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(pycvc_gl PRIVATE ${_PYCVC_CVCGL_TARGET} ${_PYCVC_CVC_TARGET} Python3::Module Python3::NumPy)
  find_package(VTK REQUIRED COMPONENTS RenderingCore RenderingOpenGL2 IOImage InteractionStyle)
  include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcVtkWasmExceptions.cmake")
  cvc_vtk_wasm_exceptions()
  target_link_libraries(pycvc_gl PRIVATE ${VTK_LIBRARIES})
  vtk_module_autoinit(TARGETS pycvc_gl MODULES ${VTK_LIBRARIES})
  if(CVC_PYCVCGL_VTK_BRIDGE)
    # C++ define for the generated wrapper TU (matches the SWIG -D above) so the
    # vtkPythonUtil include + bridge typemap code compile in.
    target_compile_definitions(pycvc_gl PRIVATE CVC_PYCVCGL_VTK_BRIDGE)
    # VTK Python bridge (F3): link the wrapping-core lib that defines
    # vtkPythonUtil::* (from the vtk-python cvcpkg package — installs side-by-side
    # with vtk in the same prefix). vtkPythonUtil.h is already on the include path
    # via VTK::CommonCore. VTK's monolithic CMake config doesn't enumerate the
    # Python modules, so find the plain shared lib directly rather than as a
    # find_package COMPONENT.
    # The wrapping-core lib carries the Python-ABI suffix, e.g.
    # libvtkWrappingPythonCore3.12-9.5.so — construct that exact name (plus
    # unsuffixed fallbacks for other VTK packagings).
    find_library(VTK_WRAPPING_PYTHONCORE
      NAMES vtkWrappingPythonCore${Python3_VERSION_MAJOR}.${Python3_VERSION_MINOR}-9.5
            vtkWrappingPythonCore-9.5 vtkWrappingPythonCore
      HINTS ${CMAKE_PREFIX_PATH} PATH_SUFFIXES lib)
    if(NOT VTK_WRAPPING_PYTHONCORE)
      message(FATAL_ERROR
        "libvtkWrappingPythonCore not found — install the `vtk-python` cvcpkg "
        "package (VTK built with VTK_WRAP_PYTHON=ON) into the prefix, or "
        "configure with -DCVC_PYCVCGL_VTK_BRIDGE=OFF to build without it.")
    endif()
    target_link_libraries(pycvc_gl PRIVATE ${VTK_WRAPPING_PYTHONCORE} Python3::Module)
  else()
    message(STATUS "pycvc_gl: VTK-Python bridge OFF — core VTK + libpython only "
                   "(no vtk-python); vtk pointer types marshal as opaque handles.")
  endif()
  set_target_properties(pycvc_gl PROPERTIES
    SWIG_USE_TARGET_INCLUDE_DIRECTORIES ON
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  )
  # pycvc_gl installs as a PACKAGE: the SWIG proxy becomes the package
  # __init__.py, the extension module lives inside it, and the pure-Python scene
  # helpers (pymod_gl/{camera,vehicle,lab,scenes}.py) ship as submodules — so a
  # consumer gets BOTH the bindings (pycvc_gl.SceneGraph) and the reusable scene
  # utilities (pycvc_gl.camera.ChaseCamera, pycvc_gl.vehicle.VehiclePose,
  # pycvc_gl.lab.Lab, pycvc_gl.scenes.*) from one import, with no external package.
  cvc_set_install_rpath(pycvc_gl "${_PYCVC_SITEDIR}/pycvc_gl")
  install(TARGETS pycvc_gl
    LIBRARY DESTINATION "${_PYCVC_SITEDIR}/pycvc_gl" COMPONENT pycvc_gl
    ARCHIVE DESTINATION "${_PYCVC_SITEDIR}/pycvc_gl" COMPONENT pycvc_gl)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pycvc_gl.py"
    DESTINATION "${_PYCVC_SITEDIR}/pycvc_gl" RENAME __init__.py COMPONENT pycvc_gl)
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/pymod_gl/"
    DESTINATION "${_PYCVC_SITEDIR}/pycvc_gl" COMPONENT pycvc_gl
    FILES_MATCHING PATTERN "*.py" PATTERN "*.ari")  # *.ari: pycvc_gl.cars' template document
  # Mirror that INSTALLED package layout in the build tree (pkg/pycvc_gl/: the proxy as
  # __init__.py, the extension inside, pymod_gl/*.py as submodules) and run the pycvc_gl
  # tests against it, so they import pycvc_gl exactly as a consumer does. The flat
  # pycvc_gl.py beside _pycvc_gl.so is a plain module, not a package, so
  # `pycvc_gl.camera` et al. could never resolve from the build tree.
  set(_PYCVC_GL_PKGROOT "${CMAKE_CURRENT_BINARY_DIR}/pkg")
  set(_PYCVC_GL_PKG "${_PYCVC_GL_PKGROOT}/pycvc_gl")
  file(GLOB _PYCVC_GL_PYMODS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/pymod_gl/*.py"
       "${CMAKE_CURRENT_SOURCE_DIR}/pymod_gl/*.ari")
  add_custom_command(
    OUTPUT "${_PYCVC_GL_PKGROOT}/pycvc_gl.staged"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_PYCVC_GL_PKG}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:pycvc_gl>" "${_PYCVC_GL_PKG}/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_BINARY_DIR}/pycvc_gl.py"
            "${_PYCVC_GL_PKG}/__init__.py"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_PYCVC_GL_PYMODS} "${_PYCVC_GL_PKG}/"
    COMMAND ${CMAKE_COMMAND} -E touch "${_PYCVC_GL_PKGROOT}/pycvc_gl.staged"
    DEPENDS pycvc_gl ${_PYCVC_GL_PYMODS}
    COMMENT "Staging the pycvc_gl package layout for the build-tree tests"
    VERBATIM)
  add_custom_target(pycvc_gl_pkg ALL DEPENDS "${_PYCVC_GL_PKGROOT}/pycvc_gl.staged")
  # Every test below gets this environment: the package root first on PYTHONPATH (so
  # `pycvc_gl` is the package), then the binary dir (pycvc). Sync-to-vblank off as for the
  # cvcgl_* tests (see src/cvcGL/CMakeLists.txt): NVIDIA throttles an offscreen window's swaps
  # to ~1/s with it on.
  cvc_pycvc_test_env(_PYCVC_GL_TEST_ENV
    PYTHONPATH "${_PYCVC_GL_PKGROOT}" "${CMAKE_CURRENT_BINARY_DIR}"
    LIBDIRS ${_PYCVC_GL_TEST_LIBPATH} "${_PYCVC_TEST_LIBPATH}")
  list(APPEND _PYCVC_GL_TEST_ENV "__GL_SYNC_TO_VBLANK=0" "vblank_mode=0")
  add_test(NAME pycvc_gl_smoke
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl.py)
  set_tests_properties(pycvc_gl_smoke PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # AriRuntime: load demo.ari + run the frame loop from Python. Skips (exit 0) without a GL context.
  add_test(NAME pycvc_ari
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_ari.py)
  set_tests_properties(pycvc_ari PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # pycvc.ari.Host, the Python host: data both ways, callbacks, errors and re-entrancy
  # headless, then (in a child; skipped without GL unless CVC_REQUIRE_RENDER) a published picture and
  # a stream in the frame, and the examples/ariadne/python programs offscreen.
  add_test(NAME pycvc_gl_ariadne_host
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_ariadne_host.py)
  set_tests_properties(pycvc_gl_ariadne_host PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # The GIL both ways: AriRuntime.run() with an async Python function, re-entrant frames, other
  # threads, and teardown with a call in flight; each case in its own process with a timeout.
  add_test(NAME pycvc_gl_ariadne_gil
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_ariadne_gil.py)
  set_tests_properties(pycvc_gl_ariadne_gil PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # pycvc_gl.cars: N Ackermann cars a Python controller drives (worlds, plants, settings in the
  # state tree, rasters, the log) and its template, run headless.
  add_test(NAME pycvc_gl_cars
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_cars.py)
  set_tests_properties(pycvc_gl_cars PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # pycvc_gl.cars.HostCars: the template's cars in the world the host's own document runs.
  add_test(NAME pycvc_gl_host_cars
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_host_cars.py)
  set_tests_properties(pycvc_gl_host_cars PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # pycvc_gl.nav_lab: libcvc's policies side by side (arms, the Stats and Ledger windows, the run
  # log) and a run log played back, headless; offscreen when GL is there.
  add_test(NAME pycvc_gl_nav_lab
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_nav_lab.py)
  set_tests_properties(pycvc_gl_nav_lab PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # VTK Python bridge test — skips gracefully unless the vtk-python wrappers
  # (vtkmodules) are importable; runs the vtkProp<->vtkActor round trip when they are.
  add_test(NAME pycvc_vtk
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_vtk.py)
  set_tests_properties(pycvc_vtk PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # Phase-5 zero-copy texture: node.set_texture + image.numpy() live edit +
  # texture_modified (the strong VTK-inspection check self-skips without vtkmodules).
  add_test(NAME pycvc_texture
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_texture.py)
  set_tests_properties(pycvc_texture PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # CameraController: navigation + full cvc::state config (both directions),
  # construct from an injected app OR a SceneRenderer, canonical viewer path.
  add_test(NAME pycvc_gl_camera
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_camera.py)
  set_tests_properties(pycvc_gl_camera PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # world_units scene surface: GraphicsNode dimensions through the transform
  # chain, the built-in grid/axis nodes, lights, VolRenNode + volren value types.
  add_test(NAME pycvc_gl_world
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_world.py)
  set_tests_properties(pycvc_gl_world PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # The Lab draws a pycvc.height_field's own mesh; scenes.py loads bundles through
  # the C++ loader (WORLD-GEOMETRY-ROADMAP.md, G4b). Headless.
  add_test(NAME pycvc_gl_world_geometry
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_world_geometry.py)
  set_tests_properties(pycvc_gl_world_geometry PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # Dear ImGui overlay + state-bound ui panels: binding presence + an offscreen
  # overlay round-trip (self-skips without offscreen GL).
  add_test(NAME pycvc_gl_imgui
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_imgui.py)
  set_tests_properties(pycvc_gl_imgui PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # ViewportManager / Viewport: picture-in-picture from Python — N viewports over
  # separate scenes + a mirror, the input router (viewportAt, focus-follows-click
  # into cvc::state, per-viewport camera), region tuples, frameRGB bytes
  # (self-skips without offscreen GL).
  add_test(NAME pycvc_gl_viewport
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_viewport.py)
  set_tests_properties(pycvc_gl_viewport PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # LOD from Python: LodGraphicsNode (setPyramid / progressive setBase+appendRungs /
  # a Python rung style), SceneGraph.selectLOD + lod_stats + setLODEnabled, and
  # the examples/lod_city.py feature-on run (loader-thread build, bytes bake,
  # open_verified reload, camera fly-out: drawn triangles drop >= 3x). Headless;
  # the make_view_params check self-skips without offscreen GL.
  add_test(NAME pycvc_gl_lod
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_lod.py)
  set_tests_properties(pycvc_gl_lod PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # ChaseCamera parity: the native (C++ Track) chase camera returns the same pose
  # as the pure-Python ChaseCamera on one position stream — the Python side of
  # "the cameras work the same" (its C++ side is cvcgl_track_parity).
  add_test(NAME pycvc_gl_chase_parity
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_chase_parity.py)
  set_tests_properties(pycvc_gl_chase_parity PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # Streaming overlays from Python: the SceneGraph factories (ribbon / draped
  # link / generic streaming mesh), numpy or list point data, the capacity
  # contract, the height field's CPU twin, post_event_coalesced, and -- with
  # offscreen GL -- the upload accounting (self-skips without it).
  add_test(NAME pycvc_gl_streaming
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_streaming.py)
  set_tests_properties(pycvc_gl_streaming PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # GraphicsNode.setClipChildren from Python: the wrapped getter/setter and --
  # with offscreen GL -- children inside / straddling / outside a parent's box
  # drawn whole / cut / gone, through an off-and-on-again cycle (self-skips
  # without it; cvcgl_clip_children is the pixel-exact C++ side).
  add_test(NAME pycvc_gl_clip
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_clip.py)
  set_tests_properties(pycvc_gl_clip PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # Keep-alives the cycle collector cannot undo: what a SceneRenderer / ViewportManager /
  # StageLighting / CameraController / ScreenTextHud / ImGuiOverlay / AriRuntime borrows by C++
  # reference is stashed as its untracked `this` (pycvc._keepalive), and a ViewportManager keeps
  # every scene added to it. StageLighting is headless; the rest self-skip without offscreen GL.
  add_test(NAME pycvc_gl_keepalive
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_keepalive.py)
  set_tests_properties(pycvc_gl_keepalive PROPERTIES ENVIRONMENT "${_PYCVC_GL_TEST_ENV}")
  # matplotlib in a headless Host (pycvc_gl.ariadne_mpl, pycvc_gl.ariadne_display): draws
  # published as pictures, a window per figure, timers and a blocking plt.show() on the frames,
  # display(). Skips without matplotlib; its font cache goes in the build tree.
  set(_PYCVC_GL_MPL_ENV "${_PYCVC_GL_TEST_ENV}")
  list(APPEND _PYCVC_GL_MPL_ENV "MPLCONFIGDIR=${CMAKE_CURRENT_BINARY_DIR}/mplconfig")
  add_test(NAME pycvc_gl_ariadne_mpl
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_pycvc_gl_ariadne_mpl.py)
  set_tests_properties(pycvc_gl_ariadne_mpl PROPERTIES ENVIRONMENT "${_PYCVC_GL_MPL_ENV}"
                       SKIP_REGULAR_EXPRESSION "SKIP: no matplotlib")
endif() # CVC_BUILD_PYCVC_GL
