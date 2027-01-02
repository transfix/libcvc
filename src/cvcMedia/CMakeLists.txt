cmake_minimum_required(VERSION 3.15)

# ---------------------------------------------------------------------------
# cvcMedia — libcvc's GL-free media library (docs/roadmap/ARIADNE_MEDIA.md §5). It holds the SDL3
# audio output that used to live in cvcGL (cvc::media::playback, cvc/media/playback/*.h), and is
# where the decoders behind Ariadne's video: and audio: widgets go. It links cvc and, where found,
# SDL3 for its AUDIO subsystem only: no GL, VTK, ImGui or SDL video, so a terminal host plays sound
# with no window or display (ari-media). Without SDL3 it still builds: open_audio_output() is then
# always empty, the graceful absence cvcGL had.
#
# Like cvcGL it is its own library with its own export set and package (find_package(cvcMedia)),
# so the cvc package's single-target contract (cvc::cvc) is untouched and a lean consumer of libcvc
# never links SDL. Dual-mode:
#   In-tree    (src/CMakeLists.txt adds it before ari, and cvcGL links it).
#   Standalone (the ari-media cvcpkg recipe builds it beside src/ari against an installed libcvc,
#              statically, so bin/ari-media carries it; bin/ari-sandbox-media, below, is installed
#              beside it).
# ---------------------------------------------------------------------------
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  project(cvcMedia LANGUAGES C CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()
if(NOT TARGET cvc AND NOT TARGET cvc::cvc)
  find_package(cvc CONFIG REQUIRED)
endif()

get_filename_component(_CVCMEDIA_INC "${CMAKE_CURRENT_SOURCE_DIR}/../../inc" ABSOLUTE)

add_library(cvcMedia playback/audio_output.cpp playback/audio_stream_player.cpp
                     player/ffmpeg_player.cpp player/media_decoder.cpp player/speech_decoder.cpp
                     record/video_writer.cpp web_audio.cpp)
add_library(cvc::cvcMedia ALIAS cvcMedia)
# The decoder alone (cvc/media/decoder.h): cvc and FFmpeg, no SDL3 and no sound device, for a
# process that decodes for another to present (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-7).
# The same source cvcMedia carries, so a binary links one or the other, never both. Built in-tree
# only (no install, no export set): it is linked statically into what uses it.
set(_cvcmedia_decode OFF)
if(NOT EMSCRIPTEN AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(_cvcmedia_decode ON)
  add_library(cvcMediaDecode STATIC player/media_decoder.cpp)
  set_target_properties(cvcMediaDecode PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(cvcMediaDecode PUBLIC "${_CVCMEDIA_INC}")
  if(TARGET cvc::cvc)
    target_link_libraries(cvcMediaDecode PUBLIC cvc::cvc)
  else()
    target_link_libraries(cvcMediaDecode PUBLIC cvc)
  endif()
endif()
# A browser's mic and speaker through AudioWorklets (cvc/media/web_audio.h). The worklets are
# web/cvc-audio-worklet.js, which a page serves beside itself; web_audio.cpp also carries a copy,
# for a page that does not.
if(EMSCRIPTEN)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/web/cvc-audio-worklet.js" CVC_AUDIO_WORKLET_JS)
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/web/cvc_audio_worklet_js.h.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/generated/cvc_audio_worklet_js.h" @ONLY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
               "${CMAKE_CURRENT_SOURCE_DIR}/web/cvc-audio-worklet.js")
  target_include_directories(cvcMedia PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()
set_target_properties(cvcMedia PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(cvcMedia PUBLIC $<BUILD_INTERFACE:${_CVCMEDIA_INC}>
                                           $<INSTALL_INTERFACE:include>)
if(TARGET cvc::cvc)
  target_link_libraries(cvcMedia PUBLIC cvc::cvc)
else()
  target_link_libraries(cvcMedia PUBLIC cvc)
endif()
if(MSVC)
  set_target_properties(cvcMedia PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

# SDL3 (optional): its audio subsystem only. The same SDL3::SDL3 cvcGL links for its window and
# input, so a process with both (arigl) has one SDL.
set(CVCMEDIA_SDL_DEP "")
find_package(SDL3 CONFIG QUIET)
if(TARGET SDL3::SDL3)
  target_link_libraries(cvcMedia PUBLIC SDL3::SDL3)
  target_compile_definitions(cvcMedia PRIVATE CVC_MEDIA_SDL=1)
  set(CVCMEDIA_SDL_DEP "find_dependency(SDL3 CONFIG)")
  message(STATUS "cvcMedia: SDL3 audio output ENABLED (SDL3::SDL3, audio subsystem only)")
else()
  message(STATUS "cvcMedia: SDL3 not found -- no audio output (open_audio_output is empty)")
endif()

# FFmpeg (optional): the decoders behind Ariadne's video: and audio: widgets (cvc/media/player.h),
# and the encoder arigl snapshot --mp4 records with (cvc/media/video_writer.h: H.264 where this
# FFmpeg has libx264 or libopenh264, else its own MPEG-4 Part 2 encoder). Linked as SHARED
# libraries only (cvcpkg's ffmpeg-lgpl: LGPL-2.1, no H.264 encoder), so the LGPL is kept by dynamic
# linking. Found through pkg-config (FFmpeg's own .pc files), else by name. Without it the player
# is absent and the widgets say `unsupported`, and the video writer needs an ffmpeg program on PATH.
#
# An FFmpeg named by CVC_FFMPEG_INCLUDE_DIR and the CVC_FFMPEG_<lib>_LIBRARY paths is used as given:
# pkg-config is asked only when none is named, so a host FFmpeg's .pc cannot stand in for it.
# CVC_MEDIA_WITH_FFMPEG=OFF builds no player at all: a STATIC cvcMedia exports what it links, and
# FFmpeg's pkg-config target or library paths would not resolve in a consumer's prefix.
option(CVC_MEDIA_WITH_FFMPEG "Build cvcMedia's FFmpeg player where FFmpeg is found" ON)
set(CVCMEDIA_FFMPEG_DEP "")
set(_ffmpeg_libs "")
# Never in a browser build: the pages play through the browser's own <video> / <audio>
# (media_browser.cpp), and a cross build's pkg-config could find the host's FFmpeg.
if(NOT EMSCRIPTEN AND CVC_MEDIA_WITH_FFMPEG AND NOT CVC_FFMPEG_INCLUDE_DIR)
  find_package(PkgConfig QUIET)
endif()
if(PKG_CONFIG_FOUND AND NOT EMSCRIPTEN AND CVC_MEDIA_WITH_FFMPEG AND NOT CVC_FFMPEG_INCLUDE_DIR)
  pkg_check_modules(CVC_FFMPEG QUIET IMPORTED_TARGET libavformat libavcodec libswscale
                    libswresample libavutil)
  if(CVC_FFMPEG_FOUND)
    set(_ffmpeg_libs PkgConfig::CVC_FFMPEG)
  endif()
endif()
if(NOT _ffmpeg_libs AND NOT EMSCRIPTEN AND CVC_MEDIA_WITH_FFMPEG)
  find_path(CVC_FFMPEG_INCLUDE_DIR libavformat/avformat.h)
  set(_ffmpeg_all TRUE)
  foreach(_lib avformat avcodec swscale swresample avutil)
    find_library(CVC_FFMPEG_${_lib}_LIBRARY NAMES ${_lib})
    if(NOT CVC_FFMPEG_${_lib}_LIBRARY)
      set(_ffmpeg_all FALSE)
    endif()
  endforeach()
  if(CVC_FFMPEG_INCLUDE_DIR AND _ffmpeg_all)
    target_include_directories(cvcMedia PRIVATE "${CVC_FFMPEG_INCLUDE_DIR}")
    if(_cvcmedia_decode)
      target_include_directories(cvcMediaDecode PRIVATE "${CVC_FFMPEG_INCLUDE_DIR}")
    endif()
    foreach(_lib avformat avcodec swscale swresample avutil)
      list(APPEND _ffmpeg_libs "${CVC_FFMPEG_${_lib}_LIBRARY}")
    endforeach()
  endif()
endif()
set(CVC_MEDIA_HAVE_FFMPEG OFF CACHE INTERNAL "cvcMedia was built with its FFmpeg player")
if(_ffmpeg_libs)
  target_link_libraries(cvcMedia PRIVATE ${_ffmpeg_libs})
  target_compile_definitions(cvcMedia PRIVATE CVC_MEDIA_FFMPEG=1)
  if(_cvcmedia_decode)
    target_link_libraries(cvcMediaDecode PRIVATE ${_ffmpeg_libs})
    target_compile_definitions(cvcMediaDecode PRIVATE CVC_MEDIA_FFMPEG=1)
  endif()
  set(CVC_MEDIA_HAVE_FFMPEG ON CACHE INTERNAL "cvcMedia was built with its FFmpeg player")
  message(STATUS "cvcMedia: FFmpeg player ENABLED (${_ffmpeg_libs})")
else()
  message(STATUS "cvcMedia: FFmpeg not found -- no player for video: / audio: (they say unsupported)")
endif()

# ari-sandbox-media (docs/roadmap/ARIADNE_SHELL_SH17.md SH17-Q17, SH17d-7b): ari-sandbox with
# players, which decode a sandboxed application's video: and audio: media for the shell to present.
# The same program as src/ari-sandbox's, with the decoder (cvcMediaDecode: FFmpeg, no SDL3); a
# shell with a player starts it in place of ari-sandbox where it is installed beside it. On Windows
# FFmpeg is delay-loaded, as libcvc's own (src/cvc/CMakeLists.txt), and loaded in the process's
# warm-up (cvc::media::warm_up_media_decoder): once it is confined (SH17e) it can load no library.
# Built in-tree beside ari-sandbox, or standalone from src/ari against an installed libcvc that has
# ari-sandbox (the ari-media recipe, ARI_WITH_SANDBOX_MEDIA), which installs it in the component
# CVC_MEDIA_SANDBOX_COMPONENT names. confine.cpp (SH17e, its side of the OS sandbox) uses system
# headers alone and nothing of libcvc's, so it builds standalone too.
if(_cvcmedia_decode AND _ffmpeg_libs AND (TARGET ari-sandbox OR CVC_MEDIA_SANDBOX_COMPONENT))
  add_executable(ari-sandbox-media ../ari-sandbox/main.cpp ../ari-sandbox/confine.cpp)
  target_compile_features(ari-sandbox-media PRIVATE cxx_std_20)
  target_compile_definitions(ari-sandbox-media PRIVATE CVC_SANDBOX_MEDIA=1)
  cvc_set_install_rpath(ari-sandbox-media bin)
  # Delay-loading needs MSVC import libraries. An MSVC one names its DLL as a member (lib /LIST)
  # and is used as it is. A GNU one (cvcpkg's ffmpeg-lgpl: dlltool's, whose members are objects)
  # cannot be delay-loaded, so one is made from the .def beside it (lib /DEF) and linked right
  # after cvcMediaDecode, ahead of the GNU one it carries: MSVC's linker resolves what an object
  # pulled from a library needs from the libraries after that one. With no .def, it loads at start.
  set(_ffmpeg_delay_libs)
  set(_ffmpeg_dlls)
  if(MSVC)
    set(_ffmpeg_implibs)
    foreach(_l IN LISTS _ffmpeg_libs)
      if(TARGET "${_l}")
        get_target_property(_ll "${_l}" INTERFACE_LINK_LIBRARIES)
        foreach(_x IN LISTS _ll)
          if(_x MATCHES "\\.[lL][iI][bB]$")
            list(APPEND _ffmpeg_implibs "${_x}")
          endif()
        endforeach()
      elseif(_l MATCHES "\\.[lL][iI][bB]$")
        list(APPEND _ffmpeg_implibs "${_l}")
      endif()
    endforeach()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
      set(_machine ARM64)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
      set(_machine X64)
    else()
      set(_machine X86)
    endif()
    foreach(_l IN LISTS _ffmpeg_implibs)
      execute_process(COMMAND "${CMAKE_AR}" /NOLOGO /LIST "${_l}"
                      OUTPUT_VARIABLE _members ERROR_QUIET RESULT_VARIABLE _r)
      string(REGEX MATCH "[^\r\n\\\\/]+\\.[dD][lL][lL]" _dll "${_members}")
      if(_r EQUAL 0 AND _dll)
        list(APPEND _ffmpeg_dlls "${_dll}")
        continue()
      endif()
      file(STRINGS "${_l}" _dll REGEX "^[A-Za-z0-9_.+-]+\\.[dD][lL][lL]$" LIMIT_COUNT 1)
      if(NOT _dll)
        continue()
      endif()
      get_filename_component(_stem "${_dll}" NAME_WE)
      get_filename_component(_dir "${_l}" DIRECTORY)
      set(_out "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg-delay/${_stem}.lib")
      if(EXISTS "${_dir}/${_stem}.def")
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg-delay")
        execute_process(COMMAND "${CMAKE_AR}" /NOLOGO "/DEF:${_dir}/${_stem}.def" "/NAME:${_dll}"
                                "/OUT:${_out}" "/MACHINE:${_machine}"
                        OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE _r)
        if(_r EQUAL 0 AND EXISTS "${_out}")
          list(APPEND _ffmpeg_delay_libs "${_out}")
          list(APPEND _ffmpeg_dlls "${_dll}")
          continue()
        endif()
      endif()
      message(STATUS "ari-sandbox-media: ${_dll} loads at start (no MSVC import library for it)")
    endforeach()
    list(REMOVE_DUPLICATES _ffmpeg_dlls)
    foreach(_dll IN LISTS _ffmpeg_dlls)
      target_link_options(ari-sandbox-media PRIVATE "/DELAYLOAD:${_dll}")
    endforeach()
    message(STATUS "ari-sandbox-media: FFmpeg delay-loaded: ${_ffmpeg_dlls}")
  endif()
  if(TARGET cvc::cvc)
    set(_cvc_lib cvc::cvc)
  else()
    set(_cvc_lib cvc)
  endif()
  target_link_libraries(ari-sandbox-media PRIVATE ${_cvc_lib} cvcMediaDecode ${_ffmpeg_delay_libs})
  if(_ffmpeg_dlls)
    target_link_libraries(ari-sandbox-media PRIVATE delayimp)
  endif()
  if(CVC_MEDIA_SANDBOX_COMPONENT)
    install(TARGETS ari-sandbox-media RUNTIME DESTINATION bin
            COMPONENT ${CVC_MEDIA_SANDBOX_COMPONENT})
  elseif(NOT CVC_MEDIA_NO_INSTALL)
    install(TARGETS ari-sandbox-media RUNTIME DESTINATION bin)
  endif()
  # A move starts it as an open does (SH17d): libcvc's move test runs it, so it is built first.
  if(TARGET ariadne_sandbox_move_test)
    add_dependencies(ariadne_sandbox_move_test ari-sandbox-media)
  endif()
endif()

include(CMakePackageConfigHelpers)
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
cvc_set_install_rpath(cvcMedia lib)
# Standalone (the ari-media recipe): linked into bin/ari-media, nothing to install of its own.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND NOT CVC_MEDIA_NO_INSTALL)
  install(TARGETS cvcMedia EXPORT cvcMediaTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin)
  install(DIRECTORY "${_CVCMEDIA_INC}/cvc/media/playback" DESTINATION include/cvc/media
          FILES_MATCHING PATTERN "*.h")
  install(FILES "${_CVCMEDIA_INC}/cvc/media/player.h" "${_CVCMEDIA_INC}/cvc/media/decoder.h"
                "${_CVCMEDIA_INC}/cvc/media/speech_decoder.h"
                "${_CVCMEDIA_INC}/cvc/media/video_writer.h" "${_CVCMEDIA_INC}/cvc/media/web_audio.h"
          DESTINATION include/cvc/media)
  install(EXPORT cvcMediaTargets NAMESPACE cvc:: FILE cvcMediaTargets.cmake
          DESTINATION lib/cmake/cvcMedia)
  configure_package_config_file("${CMAKE_CURRENT_SOURCE_DIR}/cvcMediaConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/cvcMediaConfig.cmake" INSTALL_DESTINATION lib/cmake/cvcMedia)
  write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/cvcMediaConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cvcMediaConfig.cmake"
                "${CMAKE_CURRENT_BINARY_DIR}/cvcMediaConfigVersion.cmake"
          DESTINATION lib/cmake/cvcMedia)
endif()

# A terminal program plays sound: SDL's audio subsystem with no video subsystem, no window and no
# display (SDL's dummy driver in CI). Linked to cvc and cvcMedia only, and the test checks it pulls
# in no GL.
if(CVC_BUILD_TESTS AND NOT EMSCRIPTEN AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  add_executable(cvcmedia_audio_output test/cvcmedia_audio_output.cpp)
  target_link_libraries(cvcmedia_audio_output PRIVATE cvcMedia)
  if(TARGET SDL3::SDL3)
    target_compile_definitions(cvcmedia_audio_output PRIVATE CVC_MEDIA_TEST_SDL=1)
  endif()
  add_test(NAME cvcmedia_audio_output COMMAND cvcmedia_audio_output)
  set_tests_properties(cvcmedia_audio_output PROPERTIES ENVIRONMENT
                       "SDL_AUDIO_DRIVER=dummy;SDL_VIDEO_DRIVER=dummy" TIMEOUT 60)
  # The FFmpeg player on a 2 s clip and a tone beside the ari tests (src/ari/tests/media).
  add_executable(cvcmedia_player test/cvcmedia_player.cpp)
  target_link_libraries(cvcmedia_player PRIVATE cvcMedia)
  target_compile_definitions(cvcmedia_player PRIVATE
    CVC_MEDIA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/../ari/tests/media")
  add_test(NAME cvcmedia_player COMMAND cvcmedia_player)
  set_tests_properties(cvcmedia_player PROPERTIES TIMEOUT 60)
  # The presenter on a feed the test scripts (SH17d-7): no FFmpeg and no device needed.
  add_executable(cvcmedia_feed_player test/cvcmedia_feed_player.cpp)
  target_link_libraries(cvcmedia_feed_player PRIVATE cvcMedia)
  add_test(NAME cvcmedia_feed_player COMMAND cvcmedia_feed_player)
  set_tests_properties(cvcmedia_feed_player PROPERTIES TIMEOUT 60)
  # The decoder alone, linked without cvcMedia: no SDL3 (SH17d-7).
  add_executable(cvcmedia_decoder test/cvcmedia_decoder.cpp)
  target_link_libraries(cvcmedia_decoder PRIVATE cvcMediaDecode)
  target_compile_definitions(cvcmedia_decoder PRIVATE
    CVC_MEDIA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/../ari/tests/media")
  add_test(NAME cvcmedia_decoder COMMAND cvcmedia_decoder)
  set_tests_properties(cvcmedia_decoder PROPERTIES TIMEOUT 60)
  # The speech service's decoder (cvc/media/speech_decoder.h) on the same media: their sound alone,
  # one channel at 48 kHz.
  add_executable(cvcmedia_speech_decoder test/cvcmedia_speech_decoder.cpp)
  target_link_libraries(cvcmedia_speech_decoder PRIVATE cvcMedia)
  target_compile_definitions(cvcmedia_speech_decoder PRIVATE
    CVC_MEDIA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/../ari/tests/media")
  add_test(NAME cvcmedia_speech_decoder COMMAND cvcmedia_speech_decoder)
  set_tests_properties(cvcmedia_speech_decoder PROPERTIES TIMEOUT 60)
  # The decoder in ari-sandbox-media, presented here (SH17d-7b): what it decodes there equals what
  # it decodes here, and a player plays it.
  if(TARGET ari-sandbox-media)
    add_executable(cvcmedia_sandbox_player test/cvcmedia_sandbox_player.cpp)
    target_link_libraries(cvcmedia_sandbox_player PRIVATE cvcMedia)
    target_compile_features(cvcmedia_sandbox_player PRIVATE cxx_std_20)
    target_compile_definitions(cvcmedia_sandbox_player PRIVATE
      CVC_MEDIA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/../ari/tests/media")
    add_dependencies(cvcmedia_sandbox_player ari-sandbox-media)
    add_test(NAME cvcmedia_sandbox_player COMMAND cvcmedia_sandbox_player)
    set_tests_properties(cvcmedia_sandbox_player PROPERTIES TIMEOUT 120)
  endif()
endif()
