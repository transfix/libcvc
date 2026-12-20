cmake_minimum_required(VERSION 3.15)

# ---------------------------------------------------------------------------
# ari-sandbox: a sandboxed application's own process (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2,
# SH17a). The shell starts it (cvc/ariadne/sandbox_process.h) and finds it next to the libcvc
# library it loaded (or in ../bin beside it), never on PATH, so it is built and installed with
# libcvc: bin/, beside cvc.dll on Windows and above lib/ elsewhere.
#
# It links libcvc alone: no GL, no UI toolkit, no cvcMedia (so no SDL3, and no player until SH17d's
# variants). On Windows libcvc delay-loads what would load user32 or gdi32 (src/cvc/CMakeLists.txt),
# which win32k lockdown (SH17e) forbids; the ari_sandbox_imports test checks its import closure.
#
# ari-sandbox-test is the same program with test hooks (CVC_SANDBOX_TEST_HOOKS): a crash at start
# or on request, another build id, no Hello, a pipe it stops reading. Only the tests start it. It
# also has the probes (CVC_SH17_PROBES, SH17e): what a confined process must be refused, tried
# from inside it.
#
# confine.cpp is its side of the OS sandbox (SH17e): its warm-up's last loads, and what it drops
# before its Hello.
# ---------------------------------------------------------------------------

# Re-import the Boost targets cvc links PUBLIC so its transitive link evaluates in this directory
# scope (src/arisrv/CMakeLists.txt explains why).
if(NOT TARGET Boost::filesystem)
  find_package(Boost REQUIRED COMPONENTS thread date_time regex filesystem program_options
               OPTIONAL_COMPONENTS system chrono)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")

add_executable(ari-sandbox main.cpp confine.cpp)
target_link_libraries(ari-sandbox PRIVATE cvc)
target_compile_features(ari-sandbox PRIVATE cxx_std_20)
cvc_set_install_rpath(ari-sandbox bin)
install(TARGETS ari-sandbox RUNTIME DESTINATION bin COMPONENT libcvc)

if(CVC_BUILD_TESTS)
  add_executable(ari-sandbox-test main.cpp confine.cpp)
  target_link_libraries(ari-sandbox-test PRIVATE cvc)
  if(WIN32)
    target_link_libraries(ari-sandbox-test PRIVATE ws2_32) # the socket probe
  endif()
  target_compile_features(ari-sandbox-test PRIVATE cxx_std_20)
  target_compile_definitions(ari-sandbox-test PRIVATE CVC_SANDBOX_TEST_HOOKS=1 CVC_SH17_PROBES=1)
endif()
