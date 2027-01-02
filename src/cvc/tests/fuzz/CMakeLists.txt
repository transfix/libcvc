# Fuzz harnesses for the native readers a sandboxed document's bytes reach (docs/roadmap/
# ARIADNE_SHELL.md 4.12, SH12; fuzz_harness.h), in the order of their exposure: the media player
# (FFmpeg, where it is found), the image decoders, the glTF and mesh readers, the volume readers,
# the YAML parser with the .ari loader, and the archive reader; then what the shell parses from a
# sandbox process (ARIADNE_SHELL_SH17.md 4.13: its pipe's frames and the write gate, and the
# buffers it sends); a canvas's display list (ARIADNE_CANVAS.md section 7); a UI theme document
# (ARIADNE_THEMES.md 10); a rich text's layout (ARIADNE_CANVAS.md 13.3); and the Tierwall arena's
# snapshot and hand-made level rows (ARIADNE_CANVAS_CV10.md 6.6 and 9.5).
#
# Without libFuzzer each harness links the standalone driver (fuzz_driver.cpp) and ctest runs a
# short smoke pass of it, fuzz_<name>_smoke (label `fuzz`): its own seeds, then
# CVC_FUZZ_SMOKE_RUNS mutations, the same every run. With CVC_FUZZ_LIBFUZZER=ON (clang) each one
# is a libFuzzer target built with AddressSanitizer, to run by hand or by a fuzzing service:
#
#   fuzz_image_decode --write-seeds corpus/   (a standalone build writes the seeds)
#   fuzz_image_decode corpus/ -max_total_time=600
option(CVC_FUZZ_LIBFUZZER "Build the fuzz harnesses as libFuzzer targets (clang only)" OFF)
# The FFmpeg harness is opt-in until a build with FFmpeg's headers has compiled it: the one it was
# written on (Windows, cvcpkg's ffmpeg tools without the libav* headers) could not.
option(CVC_FUZZ_FFMPEG "Build the FFmpeg (media player) fuzz harness where FFmpeg is found" OFF)
set(CVC_FUZZ_SMOKE_RUNS 200 CACHE STRING "Mutations each fuzz harness's ctest smoke pass runs")

set(CVC_FUZZERS "")
function(cvc_add_fuzzer name)
  cmake_parse_arguments(F "" "" "LIBS;INCLUDES" ${ARGN})
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE cvc ${F_LIBS})
  if(F_INCLUDES)
    target_include_directories(${name} PRIVATE ${F_INCLUDES})
  endif()
  if(CVC_FUZZ_LIBFUZZER)
    target_compile_options(${name} PRIVATE -fsanitize=fuzzer,address)
    target_link_options(${name} PRIVATE -fsanitize=fuzzer,address)
  else()
    target_sources(${name} PRIVATE fuzz_driver.cpp)
    add_test(NAME ${name}_smoke COMMAND ${name} --runs ${CVC_FUZZ_SMOKE_RUNS})
    set_tests_properties(${name}_smoke PROPERTIES TIMEOUT 600 LABELS fuzz)
  endif()
  set(CVC_FUZZERS ${CVC_FUZZERS} ${name} PARENT_SCOPE)
endfunction()

# 1. The media player's FFmpeg, found as cvcMedia finds it (pkg-config, else by name), with
# CVC_FUZZ_FFMPEG.
set(_cvc_fuzz_ffmpeg "")
set(_cvc_fuzz_ffmpeg_inc "")
if(CVC_FUZZ_FFMPEG AND NOT EMSCRIPTEN)
  if(NOT CVC_FFMPEG_INCLUDE_DIR)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
      pkg_check_modules(CVC_FUZZ_AV QUIET IMPORTED_TARGET libavformat libavcodec libavutil)
      if(CVC_FUZZ_AV_FOUND)
        set(_cvc_fuzz_ffmpeg PkgConfig::CVC_FUZZ_AV)
      endif()
    endif()
  endif()
  if(NOT _cvc_fuzz_ffmpeg)
    find_path(CVC_FFMPEG_INCLUDE_DIR libavformat/avformat.h)
    set(_cvc_fuzz_ffmpeg_all TRUE)
    foreach(_lib avformat avcodec avutil)
      find_library(CVC_FFMPEG_${_lib}_LIBRARY NAMES ${_lib})
      if(NOT CVC_FFMPEG_${_lib}_LIBRARY)
        set(_cvc_fuzz_ffmpeg_all FALSE)
      endif()
    endforeach()
    if(CVC_FFMPEG_INCLUDE_DIR AND _cvc_fuzz_ffmpeg_all)
      set(_cvc_fuzz_ffmpeg_inc "${CVC_FFMPEG_INCLUDE_DIR}")
      foreach(_lib avformat avcodec avutil)
        list(APPEND _cvc_fuzz_ffmpeg "${CVC_FFMPEG_${_lib}_LIBRARY}")
      endforeach()
    endif()
  endif()
endif()
if(_cvc_fuzz_ffmpeg)
  cvc_add_fuzzer(fuzz_media_ffmpeg LIBS ${_cvc_fuzz_ffmpeg} INCLUDES ${_cvc_fuzz_ffmpeg_inc})
elseif(CVC_FUZZ_FFMPEG)
  message(STATUS "fuzz: FFmpeg not found -- no fuzz_media_ffmpeg harness")
endif()

# 2-6. The image decoders, the glTF and mesh readers, the volume readers, the YAML parser and the
# .ari loader, the archive reader.
cvc_add_fuzzer(fuzz_image_decode)
cvc_add_fuzzer(fuzz_data_model)
cvc_add_fuzzer(fuzz_data_volume)
cvc_add_fuzzer(fuzz_ari_yaml)
cvc_add_fuzzer(fuzz_archive)

# 7. What the shell parses from a sandbox process (docs/roadmap/ARIADNE_SHELL_SH17.md 4.13): the
# buffers it sends, through their checks and decoders (SH17d, everywhere: no pipe needed); its
# pipe's frames through the transport and the write gate (SH17b), only where libcvc has sandbox
# processes (protobuf).
cvc_add_fuzzer(fuzz_sh17_buffers)
if(CVC_SANDBOX_PROCESSES_ENABLED)
  cvc_add_fuzzer(fuzz_sh17_pipe)
endif()

# 8. A canvas's display list (docs/roadmap/ARIADNE_CANVAS.md section 7, CV1): a stranger's
# shapes, which the shell reads, flattens, fills, hit tests and rasterizes on its frame thread.
# Its seeds are the raster goldens' lists (../canvas_cases.h).
cvc_add_fuzzer(fuzz_canvas_list)

# 9. A UI theme document (docs/roadmap/ARIADNE_THEMES.md 10): the YAML parser and read_ui_theme's
# caps, its bases among the built-ins, the look resolved, its contrast, its terminal colours.
# Seeded with the built-in themes, read from the source tree.
cvc_add_fuzzer(fuzz_ui_theme)
target_compile_definitions(
  fuzz_ui_theme PRIVATE CVC_FUZZ_ARIADNE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../ariadne")

# 10. What proc-run checks before a program starts (docs/roadmap/ARIADNE_STDIO.md 5.10, S16):
# the host's program lines and the arguments a document (under arisrv, a client) sends against them,
# and the command line a Windows program is given.
cvc_add_fuzzer(fuzz_proc_pattern)
cvc_add_fuzzer(fuzz_win_cmdline)
if(WIN32)
  target_link_libraries(fuzz_win_cmdline PRIVATE shell32) # CommandLineToArgvW
endif()

# A deep document parses on the hosts' stack (CMake/CvcHostStack.cmake), and so it does here.
include("${CMAKE_CURRENT_LIST_DIR}/../../../../CMake/CvcHostStack.cmake")
cvc_document_host_stack(${CVC_FUZZERS})

# 10. A rich text's layout (docs/roadmap/ARIADNE_CANVAS.md 13.3, CV9): the runs a stranger's
# document or feed hands a `text:`, laid out by grapheme cluster at random widths, with its
# malformed UTF-8, its caps and max_lines. Its layout runs on no deep stack, so it is after the
# list above.
cvc_add_fuzzer(fuzz_rich_text)

# 11. The Tierwall arena's snapshot (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.6, BK1): the `dyn` and
# `bricks` leaves a relay writes, decoded, checked against the rules and stepped. Seeds built in
# code from served, mid-play, paused, held and game-over states.
cvc_add_fuzzer(fuzz_arena_snapshot)

# 12. A hand-made level's rows (ARIADNE_CANVAS_CV10.md 9.5, BK1): rows to grid, its alphabet, its
# shape and its digest. Seeded with generated levels' rows and the fallbacks.
cvc_add_fuzzer(fuzz_arena_level)

# 13. What a host's stdio edge parses from the OS (docs/roadmap/ARIADNE_STDIO.md S9, IO-2b): its
# stdin splitter (lines, bytes, a console's CRLF and ^Z) and its terminal escaper over chunks.
cvc_add_fuzzer(fuzz_stdio_edge)
