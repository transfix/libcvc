cmake_minimum_required(VERSION 3.15...3.28)

# Check for CUDA availability early to add it to project languages
# Default ON - will auto-disable if CUDA not found
option(CVC_ENABLE_CUDA "Enable CUDA support for GPU acceleration" ON)

# Auto-detect CUDA availability before defining project
if(CVC_ENABLE_CUDA)
  # Require CMake 3.17+ for native CUDA support
  cmake_minimum_required(VERSION 3.17...3.28)
endif()

# First declare project with C and CXX to initialize CMake properly
project(libcvc
  VERSION 4.0.24
  DESCRIPTION "Computational Visualization Center library from VolumeRover package"
  LANGUAGES C CXX
)

# Now check if CUDA is actually available and enable it if found
if(CVC_ENABLE_CUDA)
  include(CheckLanguage)
  check_language(CUDA)
  
  if(CMAKE_CUDA_COMPILER)
    # The architecture list MUST be set before enable_language(CUDA).
    #
    # Under CMP0104 — NEW for any CMake >= 3.18, which this file's
    # `cmake_minimum_required(VERSION 3.15...3.28)` range selects —
    # enable_language(CUDA) DEFINES CMAKE_CUDA_ARCHITECTURES itself, from
    # nvcc's own default of sm_52. The "if(NOT DEFINED ...)" block further
    # down then saw it as already-defined and never fired, so the intended
    # multi-arch list was dead code and every CUDA build silently produced a
    # single-arch sm_52 fatbin.
    #
    # That is not a cosmetic loss. cubins are only forward-compatible within
    # one major compute capability, and nothing here emits PTX to JIT from, so
    # an sm_52-only libcvc-cuda fails to launch on any sm_6x+ GPU with
    # "no kernel image is available for execution on the device" — including
    # the fleet's own sm_86 cards. Verified by unpacking the built bundle:
    # `cuobjdump -lelf` listed exactly one target, sm_52.
    if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
      # Maxwell, Pascal, Volta, Turing, Ampere — accepted by every CUDA
      # toolkit we support (50/60/70 warn as deprecated on 12.9).
      set(_cvc_cuda_arch 50 60 70 75 80)

      # Newer generations are added only when THIS nvcc knows them, so a source
      # build on an older toolkit still configures instead of dying with
      # "Unsupported gpu architecture 'compute_100'". The version has to be
      # probed directly: enable_language(CUDA) has not run yet, so
      # CMAKE_CUDA_COMPILER_VERSION does not exist at this point.
      #
      # These are REAL targets, not virtual ones, and that is deliberate: the
      # shipped bundles contain no PTX to JIT from, because SetupCUDA.cmake
      # sets CUDA_RESOLVE_DEVICE_SYMBOLS and the device-link step emits SASS
      # only (measured — adding an `-virtual` entry changes nothing). So an
      # architecture that is not compiled in simply cannot run, and this list
      # is the package's entire compatibility surface.
      execute_process(COMMAND "${CMAKE_CUDA_COMPILER}" --version
                      OUTPUT_VARIABLE _cvc_nvcc_version ERROR_QUIET)
      if(_cvc_nvcc_version MATCHES "release ([0-9]+)\\.([0-9]+)")
        set(_cvc_cuda_ver "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}")
        if(_cvc_cuda_ver VERSION_GREATER_EQUAL 11.8)
          list(APPEND _cvc_cuda_arch 90)        # Hopper
        endif()
        if(_cvc_cuda_ver VERSION_GREATER_EQUAL 12.8)
          list(APPEND _cvc_cuda_arch 100 120)   # Blackwell (datacenter, consumer)
        endif()
      endif()

      # CACHE, not a plain variable: a plain `set` here leaves CMakeCache.txt
      # with no CMAKE_CUDA_ARCHITECTURES entry at all, which silently defeats
      # anything inspecting the cache to confirm what was built (the publish
      # workflow's multi-arch guard does exactly that).
      set(CMAKE_CUDA_ARCHITECTURES "${_cvc_cuda_arch}" CACHE STRING
          "CUDA architectures libcvc compiles device code for")
    endif()
    enable_language(CUDA)
  else()
    message(STATUS "CUDA compiler not found - disabling CUDA support")
    set(CVC_ENABLE_CUDA OFF)
  endif()
endif()

# C++20 is the committed floor (not just a default): std::format and other C++20
# features are used in place of deprecated APIs like sprintf, and the Ariadne
# terminal backend (FTXUI) requires C++20. Callers may raise to 23 via
# -DCMAKE_CXX_STANDARD=23, but NOT below 20 — a lower override is raised with a
# warning. C++20 is supported by GCC 13+, Clang 17+, and MSVC 19.29+, all of
# which the project's CI already exercises.
if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 20)
elseif(CMAKE_CXX_STANDARD LESS 20)
  message(WARNING "libcvc requires C++20 or newer; raising CMAKE_CXX_STANDARD "
                  "${CMAKE_CXX_STANDARD} -> 20.")
  set(CMAKE_CXX_STANDARD 20)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Emscripten disables C++ exception catching by default; cvc throws and catches
# as part of its normal API surface, so exceptions stay on everywhere. They are
# wasm's own (-fwasm-exceptions, which also makes setjmp/longjmp wasm's), as every
# cvcpkg wasm package is built (cy-pca/cvcpkg#624). Emscripten's JS exceptions put a
# JS invoke_* frame under every call past a destructor, which JSPI can't suspend
# through, and the two kinds of object don't link together
# (docs/roadmap/WASM_JSPI_EXCEPTIONS.md, JX2).
if(EMSCRIPTEN)
  add_compile_options(-fwasm-exceptions)
  add_link_options(-fwasm-exceptions)
  # Boost's config only detects threading under -pthread, but a single-threaded
  # wasm build must not use -pthread (SharedArrayBuffer + COOP/COEP). Emscripten
  # ships the pthread API as single-threaded stubs, so force Boost onto it —
  # the same define the wasm Boost bundle itself was compiled with
  # (libcvc-deps recipes/boost/build-wasm.sh).
  add_compile_definitions(BOOST_HAS_PTHREADS)
  # Threaded variant: real std::thread/SharedArrayBuffer. Every static lib in
  # the link must also be -pthread (a deps prefix built with CVC_WASM_THREADS=1)
  # and the hosting page needs COOP/COEP headers (src/cvcGL/wasm/devtools/serve.py).
  option(CVC_WASM_PTHREADS "Emscripten: build with -pthread (needs -pthread deps + COOP/COEP hosting)" OFF)
  if(CVC_WASM_PTHREADS)
    add_compile_options(-pthread)
    add_link_options(-pthread)
  endif()
elseif(WASI)
  # wasm32-wasip1 (wasi-sdk's toolchain file sets WASI): a WASI command for an engine
  # such as Wasmtime, single-threaded, no sockets, no processes, no terminal control.
  # Exceptions are wasm's own here too, in the standard (exnref) encoding the engines
  # run; clang 22 still defaults to the legacy one. -wasm-enable-sjlj makes
  # setjmp/longjmp wasm exceptions as well, as libpng/libjpeg need. It is the flavour
  # of the whole cvcpkg wasi column (cy-pca/cvcpkg recipes/_common/env-wasi.sh), so
  # every static library in the link agrees. The cvc target hands the same flags and
  # wasi-sdk's eh runtime (unwind, setjmp) to whatever links it (src/cvc/CMakeLists.txt).
  # Run the result with `wasmtime run -W exceptions=y`.
  set(CVC_WASI_EH_OPTIONS -fwasm-exceptions "SHELL:-mllvm -wasm-enable-sjlj"
                          "SHELL:-mllvm -wasm-use-legacy-eh=false")
  add_compile_options(${CVC_WASI_EH_OPTIONS})
  add_link_options(${CVC_WASI_EH_OPTIONS})
  # wasm-ld's default stack is 64 KiB, below the data; a few PATH_MAX buffers per frame
  # overrun it and the stack pointer wraps. Native programs assume about 8 MiB.
  add_link_options("LINKER:-z,stack-size=8388608")
endif()

# MSVC-specific: enable M_PI, silence deprecated POSIX / CRT names, and
# force-include a tiny header that undoes UCRT's `snprintf -> _snprintf`
# macro remap (see inc/cvc/utility/msvc_compat.h for rationale).
if(MSVC)
  add_compile_definitions(
    _USE_MATH_DEFINES
    _CRT_SECURE_NO_WARNINGS
    _CRT_NONSTDC_NO_WARNINGS
    _CRT_NONSTDC_NO_DEPRECATE
    # Silence Boost.Asio/WinAPI "Please define _WIN32_WINNT" notice.
    # 0x0601 = Windows 7, matching Boost's own auto-assumed default.
    _WIN32_WINNT=0x0601
  )
  # Force-include the compatibility shim in every translation unit so that
  # third-party headers (Boost.Core, Boost.Asio) see `std::snprintf` rather
  # than the macro-mangled `std::_snprintf`.
  #
  # Use string(APPEND CMAKE_CXX_FLAGS ...) rather than add_compile_options()
  # because the VS generator silently drops /FI"path-with-spaces" entries
  # supplied via add_compile_options, but respects them via the global
  # flags variable. Keep quoting so paths with spaces work.
  set(_CVC_MSVC_FI_HDR "${PROJECT_SOURCE_DIR}/inc/cvc/utility/msvc_compat.h")
  string(APPEND CMAKE_CXX_FLAGS " /FI\"${_CVC_MSVC_FI_HDR}\"")
  # Compile each target's sources in parallel under the VS generators.
  include("${PROJECT_SOURCE_DIR}/CMake/CvcMsvcParallelCompile.cmake")
endif()

# Use modern CMake policies
if(POLICY CMP0074)
  cmake_policy(SET CMP0074 NEW) # Use <Package>_ROOT variables
endif()
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW) # MSVC runtime library flags
endif()

# Only build what's being actively developed
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CMake Modules
# Use PROJECT_SOURCE_DIR so libcvc's vendored CMake modules are found first
# even when libcvc is consumed as a subproject (FetchContent/add_subdirectory).
list(PREPEND CMAKE_MODULE_PATH
  "${PROJECT_SOURCE_DIR}/CMake"
)

# Use modern output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

# The version number (now using project VERSION)
set(libcvc_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(libcvc_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(libcvc_VERSION ${PROJECT_VERSION})
message(STATUS "libcvc version: ${libcvc_VERSION}")

# Configure CUDA if enabled
if(CVC_ENABLE_CUDA)
  # Set CUDA standard to match C++ standard
  if(NOT DEFINED CMAKE_CUDA_STANDARD)
    set(CMAKE_CUDA_STANDARD ${CMAKE_CXX_STANDARD})
    set(CMAKE_CUDA_STANDARD_REQUIRED ON)
  endif()
  
  # Enable CUDA separable compilation for device code
  set(CMAKE_CUDA_SEPARABLE_COMPILATION ON)
  
  # NOTE: CMAKE_CUDA_ARCHITECTURES is deliberately NOT set here — by this point
  # enable_language(CUDA) has already defined it, so a default applied here can
  # never take effect. It is set just before enable_language() above; see the
  # comment there. Overriding on the command line still works from either spot.

  message(STATUS "CUDA support enabled")
  message(STATUS "CUDA compiler: ${CMAKE_CUDA_COMPILER}")
  message(STATUS "CUDA architectures: ${CMAKE_CUDA_ARCHITECTURES}")
  message(STATUS "CUDA standard: ${CMAKE_CUDA_STANDARD}")
else()
  message(STATUS "CUDA support disabled")
endif()

# Build options
# Kept so existing build scripts that pass it still configure cleanly. libcvc no longer uses CGAL
# (its only uses were CGAL's GPL Spatial Searching; nanoflann replaces them), so it does nothing.
option(DISABLE_CGAL "Ignored: libcvc no longer uses CGAL" OFF)
option(USING_STANDARD_INSTALL_LOCATION "Use standard installation paths instead of libcvc subdirectory" ON)
option(BUILD_SHARED_LIBS "Build shared libraries" ON)
option(CVC_BUILD_TESTS "Build unit tests with Google Test" ON)
# The `cvc` CLI is packaged SEPARATELY (the cvc-cli / cvc-cli-cuda cvcpkg
# recipes) so it lands deliberately in a user's PATH rather than riding along
# with the libcvc SDK bundle. The libcvc recipe builds with CVC_BUILD_CLI=OFF;
# a plain in-tree build still builds it by default.
option(CVC_BUILD_CLI "Build the cvc command-line executable" ON)
# `ari` (src/ari) runs a .ari document in the terminal through the FTXUI backend. Like the CLI it
# ships as its own cvcpkg package (cvcpkg/recipes/ari); the libcvc recipe builds with it OFF.
option(CVC_BUILD_ARI "Build the ari terminal runner for Ariadne documents" ON)
# `arigl` (src/arigl) is the GL runtime: a .ari document in a real window, or in the terminal with
# its scene rendered behind the widgets. It needs cvcGL, so it builds only with CVC_BUILD_CVCGL.
option(CVC_BUILD_ARIGL "Build the arigl GL runtime for Ariadne documents (needs CVC_BUILD_CVCGL)" ON)
# `arisrv` (src/arisrv) is the headless Ariadne conference relay (room-state relay + media SFU +
# WS<->gRPC bridge). Its planes are gRPC, so src/CMakeLists.txt adds it only when CVC_ENABLE_GRPC is
# on; CVC_ENABLE_WS adds its browser clients. cvcpkg has gRPC: cvcpkg install grpc protobuf.
option(CVC_BUILD_ARISRV "Build the arisrv Ariadne conference relay (needs CVC_ENABLE_GRPC)" ON)
option(CVC_ENABLE_COVERAGE "Enable code coverage analysis (requires GCC or Clang)" OFF)
option(CVC_ENABLE_OPENMP "Enable OpenMP for parallel CPU processing" ON)

# Include macros for setting up library dependencies
include(SetupFFTW)
include(SetupBoost)
include(SetupGSL)

if(CVC_ENABLE_CUDA)
  include(SetupCUDA)
endif()

# Setup OpenMP if enabled
if(CVC_ENABLE_OPENMP)
  # AppleClang has no OpenMP runtime of its own. FindOpenMP then looks for a
  # libomp and omp.h on CMAKE_PREFIX_PATH (or OpenMP_ROOT), which cvcpkg's
  # `openmp` bundle provides; the libcvc recipe lists it for macOS.
  find_package(OpenMP)
  if(OpenMP_CXX_FOUND)
    message(STATUS "OpenMP support enabled")
    message(STATUS "OpenMP version: ${OpenMP_CXX_VERSION}")
    message(STATUS "OpenMP flags: ${OpenMP_CXX_FLAGS}")
    if(OpenMP_CXX_LIBRARIES)
      message(STATUS "OpenMP libraries: ${OpenMP_CXX_LIBRARIES}")
    endif()
  elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    message(WARNING "OpenMP not found - disabling OpenMP support. AppleClang ships "
                    "no OpenMP runtime: put cvcpkg's `openmp` bundle (lib/libomp.dylib, "
                    "include/omp.h) on CMAKE_PREFIX_PATH, or set OpenMP_ROOT, to build "
                    "libcvc's parallel loops.")
    set(CVC_ENABLE_OPENMP OFF)
  else()
    message(STATUS "OpenMP not found - disabling OpenMP support")
    set(CVC_ENABLE_OPENMP OFF)
  endif()
else()
  message(STATUS "OpenMP support disabled")
endif()

# Platform-specific settings
if(APPLE)
  # Possibly prevent crashing on OSX (historical fix from 05/11/2012)
  add_compile_definitions(_GLIBCXX_FULLY_DYNAMIC_STRING)
endif()

# Installation prefix handling
if(USING_STANDARD_INSTALL_LOCATION)
  set(ADDED_PREFIX ".")
else()
  set(ADDED_PREFIX "libcvc")
endif()

# Include GNUInstallDirs for standard installation paths
include(GNUInstallDirs)

# Code coverage support
if(CVC_ENABLE_COVERAGE)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(STATUS "Code coverage enabled")
    
    # Add coverage flags to all targets
    set(COVERAGE_COMPILE_FLAGS "--coverage -fprofile-arcs -ftest-coverage")
    # Plain counter updates, not atomic ones. GCC's driver makes them atomic (a lock add per block)
    # whenever -pthread is on a compile line, and -fopenmp brings -pthread to nearly every source
    # here. Atomic counters stall when threads write the same cache lines, and how much depends on
    # where the link puts each object's counters, so the same machine code ran the debug tests at
    # different speeds from one tree to the next: SH15 (transfix/libcvc#1677) took 13,400-15,600 s
    # of ctest against master's 5,128 (median test 3x slower), and cvcgl_ari_golden failed its
    # 300 s limit; with this flag the same tree took 4,901 s. A plain update can lose an increment
    # when threads run the same block at once, so counts can only come out low: a rare line may
    # read 0, and lcov's capture already ignores the negative counts that can leave.
    # GCC only: it is GCC's driver that picks atomic updates for -pthread.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      string(APPEND COVERAGE_COMPILE_FLAGS " -fprofile-update=single")
    endif()
    set(COVERAGE_LINK_FLAGS "--coverage")
    
    # Apply to C and C++ compilation
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${COVERAGE_COMPILE_FLAGS}")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${COVERAGE_COMPILE_FLAGS}")
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} ${COVERAGE_LINK_FLAGS}")
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} ${COVERAGE_LINK_FLAGS}")
    
    # Find required coverage tools
    find_program(GCOV_PATH gcov)
    find_program(LCOV_PATH lcov)
    find_program(GENHTML_PATH genhtml)
    
    if(LCOV_PATH AND GENHTML_PATH)
      message(STATUS "Found lcov: ${LCOV_PATH}")
      message(STATUS "Found genhtml: ${GENHTML_PATH}")
      
      # Add custom target for generating coverage report
      add_custom_target(coverage
        COMMAND ${CMAKE_COMMAND} -E echo "Clearing previous coverage data..."
        COMMAND ${LCOV_PATH} --directory . --zerocounters
        
        COMMAND ${CMAKE_COMMAND} -E echo "Running tests..."
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
        
        COMMAND ${CMAKE_COMMAND} -E echo "Capturing coverage data..."
        # --ignore-errors negative,gcov,mismatch mirrors ci.yml: geninfo can
        # emit a spurious negative count for an inlined STL symbol and gcov can
        # fail on version skew; neither should abort a local coverage run.
        COMMAND ${LCOV_PATH} --directory . --capture --output-file coverage.info --ignore-errors negative,gcov,mismatch
        
        COMMAND ${CMAKE_COMMAND} -E echo "Filtering coverage data..."
        # Mirror ci.yml's "Generate coverage report" filter exactly, so
        # local numbers are comparable to the CI coverage gate: an
        # allowlist of repo sources (a blocklist still counts dep-prefix
        # Boost/CGAL headers inlined into our TUs), minus test code and
        # the vendored XmlRpc++ / contour-spectrum trees
        # (docs/roadmap/COVERAGE_IMPROVEMENT_PLAN.md §4, Option A).
        COMMAND ${LCOV_PATH} --extract coverage.info
          '${CMAKE_SOURCE_DIR}/src/*'
          '${CMAKE_SOURCE_DIR}/inc/*'
          --output-file coverage_filtered.info
          --ignore-errors unused
        COMMAND ${LCOV_PATH} --remove coverage_filtered.info
          '*/test/*'
          '*/tests/*'
          '*_test.cpp'
          '${CMAKE_SOURCE_DIR}/src/xmlrpc/*'
          '*/geometry/cvc-mesher/contour/*'
          '*/cvc/image/third_party/*'
          --output-file coverage_filtered.info
          --ignore-errors unused

        COMMAND ${CMAKE_COMMAND} -E echo "Generating HTML report..."
        COMMAND ${GENHTML_PATH} coverage_filtered.info 
          --output-directory coverage_html
          --title "libcvc Code Coverage"
          --legend
          --demangle-cpp
          --ignore-errors source
        
        COMMAND ${CMAKE_COMMAND} -E echo ""
        COMMAND ${CMAKE_COMMAND} -E echo "Coverage report generated in: ${CMAKE_BINARY_DIR}/coverage_html/index.html"
        
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Generating code coverage report"
      )
      
      # Add target to just view the report
      add_custom_target(coverage-view
        COMMAND ${CMAKE_COMMAND} -E echo "Opening coverage report..."
        COMMAND xdg-open coverage_html/index.html || open coverage_html/index.html || start coverage_html/index.html
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Opening code coverage report in browser"
      )
      
    else()
      message(WARNING "lcov or genhtml not found. Install cvcpkg's lcov "
                      "(cvcpkg install lcov --prefix <dir>) and put <dir>/bin on PATH, "
                      "or pass -DLCOV_PATH=<dir>/bin/lcov -DGENHTML_PATH=<dir>/bin/genhtml")
      message(WARNING "Coverage target will not be available")
    endif()
  else()
    message(WARNING "Code coverage only supported with GCC or Clang compilers")
  endif()
endif()

# Enable testing with Google Test
if(CVC_BUILD_TESTS)
  enable_testing()

  # GTest::gtest / GTest::gtest_main: an installed GoogleTest package when
  # CMAKE_PREFIX_PATH has one (the cvcpkg catalog's googletest, which
  # `cvcpkg install-deps cvcpkg/recipes/libcvc` installs), else the same release
  # built from source via FetchContent. See CMake/SetupGTest.cmake.
  include(SetupGTest)
  cvc_setup_gtest()

  message(STATUS "Google Test enabled - tests will be built")
endif()

# Ariadne documents' tests in ctest (CMake/AriDocumentTests.cmake, docs/ARIADNE.md §13). In a build
# of libcvc's own tests, configure fails when a tracked document with a tests: block is neither
# registered, nor run by a test named for it, nor excluded with a reason: the document coverage
# lane measures what the registered tests run. ari_document_tests_check runs the check on
# fixtures, a registration missing among them.
include(AriDocumentTests)
if(CVC_BUILD_TESTS AND CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  ari_check_document_tests(ROOT "${PROJECT_SOURCE_DIR}")
  add_test(NAME ari_document_tests_check
           COMMAND "${CMAKE_COMMAND}"
                   "-DMODULE=${PROJECT_SOURCE_DIR}/CMake/AriDocumentTests.cmake"
                   "-DWORK_DIR=${CMAKE_BINARY_DIR}/ari_document_tests_check"
                   -P "${PROJECT_SOURCE_DIR}/CMake/tests/ari_document_tests_check.cmake")
endif()

add_subdirectory(src)

# ************* cvcGL scene-graph library (opt-in, standalone) *************
# cvcGL is normally pulled in by the pycvc bindings (add_subdirectory below), but
# a pure-C++ consumer — an example, a demo, an app — should not have to build SWIG
# and Python just to link the scene graph. This builds cvcGL (and, with
# CVC_BUILD_EXAMPLES, its examples) in-tree against the just-built cvc core, no
# pycvc required. Guarded on the target so it composes with the pycvc path, which
# reuses this target when it is already defined.
option(CVC_BUILD_CVCGL "Build the cvcGL scene-graph library in-tree (no pycvc needed)" OFF)
if(CVC_BUILD_CVCGL AND NOT TARGET cvcGL)
  add_subdirectory(src/cvcGL)
endif()
if(CVC_BUILD_CVCGL AND CVC_BUILD_ARIGL AND TARGET cvcGL)
  add_subdirectory(src/arigl)
endif()

# ************* g1_web: the G1 walking in a browser by itself (opt-in, Emscripten) *************
# humanoid@1's robot (the Menagerie's G1 and its walk policy, cvc::physics::g1_walker) as a page of
# its own, on cvcpkg's wasm `mujoco`: what it costs a browser to run the robot, and how far it goes
# apart from a native build (src/g1_web/CMakeLists.txt). Needs CVC_WITH_MUJOCO and the Menagerie.
option(CVC_BUILD_G1_WEB "Build the g1_web page (Emscripten with CVC_WITH_MUJOCO)" OFF)
if(CVC_BUILD_G1_WEB)
  add_subdirectory(src/g1_web)
endif()

# ************* pycvc Python bindings (opt-in) *************
# Off by default so a plain libcvc build needs neither SWIG nor Python.
# Enabled by the cvcpkg recipe so the published bundle carries `import pycvc`.
option(CVC_BUILD_PYCVC "Build and install the pycvc Python bindings" OFF)
if(CVC_BUILD_PYCVC)
  add_subdirectory(bindings/pycvc)
endif()

# ************* Install documentation & resources *************
install(FILES README.md USAGE.md LICENSE THIRD_PARTY_NOTICES.md
  DESTINATION ${CMAKE_INSTALL_DOCDIR}
  COMPONENT libcvc)

# ************* CPack configuration *************
include(GNUInstallDirs)

# Ship Microsoft's MSVC CRT redist alongside our binaries, plus the classic
# OpenMP runtime (vcomp140.dll) via CMAKE_INSTALL_OPENMP_LIBRARIES; consumers
# that compile their own code with MSVC's /openmp load vcomp140.
#
# cvc itself is compiled with -openmp:llvm and links LLVM's redistributable
# libomp.dll from cvcpkg's `openmp` bundle (src/cvc/CMakeLists.txt), never MSVC's
# libomp140.<arch>.dll, which Microsoft does not allow redistributing. The SDK
# ships libomp.dll from that bundle, not from here.
set(CMAKE_INSTALL_OPENMP_LIBRARIES TRUE)
# InstallRequiredSystemLibraries installs into bin/ by default, which
# is what we want next to cvc.exe / cvc.dll.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT libcvc)
include(InstallRequiredSystemLibraries)

# Compute architecture tag for archive file names.
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "(arm|aarch)64|ARM64")
    set(_CVC_ARCH "arm64")
  else()
    set(_CVC_ARCH "x86_64")
  endif()
else()
  set(_CVC_ARCH "x86")
endif()

string(TOLOWER "${CMAKE_SYSTEM_NAME}" _CVC_OS)
if(_CVC_OS STREQUAL "darwin")
  set(_CVC_OS "macos")
endif()

string(TOLOWER "${CMAKE_BUILD_TYPE}" _CVC_BUILD_LC)
if(NOT _CVC_BUILD_LC)
  set(_CVC_BUILD_LC "release")
endif()

# Per-platform generator selection happens at cpack time via -G; the
# CMakeLists declares all viable generators so the user can pick.
if(WIN32)
  set(CPACK_GENERATOR "ZIP")
elseif(APPLE)
  set(CPACK_GENERATOR "DragNDrop;ZIP")
else()
  set(CPACK_GENERATOR "TGZ;DEB")
endif()

set(CPACK_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_VENDOR "Computational Visualization Center")
set(CPACK_PACKAGE_CONTACT "transfix@ices.utexas.edu")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/transfix/libcvc")
set(CPACK_PACKAGE_VERSION_MAJOR "${PROJECT_VERSION_MAJOR}")
set(CPACK_PACKAGE_VERSION_MINOR "${PROJECT_VERSION_MINOR}")
set(CPACK_PACKAGE_VERSION_PATCH "${PROJECT_VERSION_PATCH}")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "libcvc ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}")
set(CPACK_SOURCE_PACKAGE_FILE_NAME "libcvc-${PROJECT_VERSION}")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_RESOURCE_FILE_README "${PROJECT_SOURCE_DIR}/README.md")
set(CPACK_STRIP_FILES ON)

# Default file-name stem (callers / CI may override CPACK_PACKAGE_FILE_NAME
# to inject a commit SHA for non-tag CI artifacts).
set(CPACK_PACKAGE_FILE_NAME
  "${PROJECT_NAME}-${PROJECT_VERSION}-${_CVC_OS}-${_CVC_ARCH}-${_CVC_BUILD_LC}")

# Component-based packaging: the libcvc SDK is the only component.
# (The volrover3 end-user application moved to the volrover repository:
# https://github.com/transfix/volrover)
set(CPACK_COMPONENTS_ALL libcvc)
set(CPACK_COMPONENT_LIBCVC_DISPLAY_NAME "libcvc Library")
set(CPACK_COMPONENT_LIBCVC_DESCRIPTION "CVC library, headers, and CMake config files")
set(CPACK_COMPONENT_LIBCVC_REQUIRED ON)

# Archive component packaging (TGZ, ZIP) — keep component-style archive
# naming so libcvc-*.tar.gz continues to be produced the same way CI
# expects (cpack -D CPACK_COMPONENTS_ALL=libcvc).
set(CPACK_ARCHIVE_COMPONENT_INSTALL ON)

# DEB component packaging (Linux): produce the libcvc .deb.
set(CPACK_DEB_COMPONENT_INSTALL ON)
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Joe Rivera")
set(CPACK_DEBIAN_PACKAGE_SECTION "libs")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_LIBCVC_PACKAGE_NAME "libcvc")
set(CPACK_DEBIAN_LIBCVC_PACKAGE_SECTION "libs")

include(CPack)

# Per-component CPack groupings. Configured AFTER include(CPack) so the
# cpack_add_component / cpack_add_component_group commands are defined.
cpack_add_component(libcvc
  DISPLAY_NAME "libcvc Library"
  DESCRIPTION  "CVC library, headers, and CMake config files"
  REQUIRED)
