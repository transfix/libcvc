# cvcGL — shared graphics library (Phase-11 modernization).
#
# The Qt-free VTK scene graph extracted from volrover3: a reactive
# SceneGraph of GraphicsNode/GeometryNode/VolumeNode/... over cvc::state,
# rendering cvc::geometry / cvc::volume via VTK. No Qt — so it is
# SWIG-wrappable (pycvc.gl) and drivable from a non-Qt loop
# (SceneGraph::processEvents() is the re-pumpable pump).
#
# Standalone build (consumes the cvc SDK like volrover3):
#   cmake -S src/cvcGL -B build \
#     -DCMAKE_PREFIX_PATH="<cvcpkg-prefix>;<installed-libcvc-sdk>"
cmake_minimum_required(VERSION 3.16)

# cvcGL ships in lockstep with libcvc, so its version IS libcvc's: in-tree it reads the
# enclosing project(libcvc VERSION ...); standalone (the cvcgl recipe builds -S src/cvcGL
# from the same source tree) it parses that line out of the top-level CMakeLists.txt,
# the same single source of truth the cvc package and the recipe-version CI gate use.
# This used to be hardcoded 3.0, so every bundle's cvcGLConfigVersion.cmake reported
# 3.0 and a consumer's find_package(cvcGL 3.5) rejected a 3.5 cvcGL. SOVERSION is the major
# version, as libcvc's is (src/cvc/CMakeLists.txt): libcvcGL.so.4 from 4.0, whose ABI breaks
# with libcvc's, so a 4.x cvcGL never loads where a 3.x one was linked.
if(DEFINED libcvc_VERSION)
  set(_cvcgl_version "${libcvc_VERSION}")
else()
  file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../../CMakeLists.txt" _cvcgl_version
       REGEX "^[ \t]*VERSION[ \t]+[0-9]+\\.[0-9]+\\.[0-9]+" LIMIT_COUNT 1)
  string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" _cvcgl_version "${_cvcgl_version}")
endif()
if(NOT _cvcgl_version)
  message(FATAL_ERROR "cvcGL: cannot determine the libcvc version (no project(libcvc VERSION "
                      "...) in scope and none parsed from ${CMAKE_CURRENT_SOURCE_DIR}/../../"
                      "CMakeLists.txt)")
endif()
project(cvcGL VERSION ${_cvcgl_version} LANGUAGES CXX)
message(STATUS "cvcGL version: ${PROJECT_VERSION}")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Standalone (the cvcgl recipe, the Windows publish lane), take libcvc's MSVC /MP
# setting. In-tree it already comes from the top-level CMakeLists.txt.
if(NOT DEFINED libcvc_VERSION AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../CMake/CvcMsvcParallelCompile.cmake")
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../CMake/CvcMsvcParallelCompile.cmake")
endif()

if(NOT TARGET cvc::cvc)
  find_package(cvc CONFIG REQUIRED)
else()
  # In-tree: re-import the Boost targets cvc links PUBLIC so its transitive link
  # evaluates in this directory scope, and in examples/ below it
  # (src/arisrv/CMakeLists.txt explains why).
  if(NOT TARGET Boost::filesystem)
    find_package(Boost REQUIRED COMPONENTS thread date_time regex filesystem program_options
                 OPTIONAL_COMPONENTS system chrono)
  endif()
endif()

# The VTK modules cvcGL links. Kept in one variable so the exact same component
# list is used for find_package here and re-found by find_dependency(VTK) in the
# generated cvcGLConfig.cmake (consumers get the same VTK closure).
set(CVCGL_VTK_COMPONENTS
  CommonCore CommonDataModel CommonExecutionModel CommonTransforms
  CommonSystem # vtkTimerLog (ImGuiOverlay frame timing) — MSVC link needs it explicit
  FiltersSources FiltersGeneral
  RenderingCore RenderingVolume RenderingVolumeOpenGL2 RenderingOpenGL2
  RenderingAnnotation RenderingFreeType
  InteractionStyle
)
find_package(VTK REQUIRED COMPONENTS ${CVCGL_VTK_COMPONENTS})
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcVtkWasmExceptions.cmake")
cvc_vtk_wasm_exceptions()

file(GLOB CVCGL_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
# Ariadne — the cvcGL UI & scene DSL (cvc::gl::ariadne). Sources live in a
# subdirectory, so the non-recursive top-level glob above does not pick them up.
file(GLOB CVCGL_ARIADNE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ariadne/*.cpp")
list(APPEND CVCGL_SOURCES ${CVCGL_ARIADNE_SOURCES})
# Phase-3 peripheral capture (SDL3 camera / audio-device sources). SDL-gated internally; with no SDL
# the sources compile to graceful no-ops (open_camera returns an empty result).
file(GLOB CVCGL_CAPTURE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/capture/*.cpp")
list(APPEND CVCGL_SOURCES ${CVCGL_CAPTURE_SOURCES})
# The GPU ocean (OCEAN-AND-WEATHER-ROADMAP.md): OceanFFT's cascades and its butterfly IFFT, the
# eWave wake window (EWave) and the bodies' sources into it (WakeSource), ported from ABYSSAL
# (THIRD_PARTY_NOTICES.md). In the library so an Ariadne node can draw the sea (O15); their
# headers stay in ocean/, private to cvcGL and its in-tree consumers.
file(GLOB CVCGL_OCEAN_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ocean/*.cpp")
list(APPEND CVCGL_SOURCES ${CVCGL_OCEAN_SOURCES})
# Phase-3 peripheral playback (the SDL3 audio-output sink) moved to cvcMedia, the GL-free media
# library (src/cvcMedia), so a terminal program plays sound without GL; cvcGL links it (below) and
# keeps the cvc::gl::playback names as aliases (cvc/gl/playback/*.h).
# Header root is <repo>/inc  (headers under inc/cvc/gl/).
get_filename_component(_CVCGL_INC "${CMAKE_CURRENT_SOURCE_DIR}/../../inc" ABSOLUTE)

# Library type follows BUILD_SHARED_LIBS: STATIC by default (a copy embedded in
# each consumer), or a single shared libcvcGL.so with -DBUILD_SHARED_LIBS=ON
# (one in-process copy shared by volrover3 + pycvc_gl — avoids the two-copies
# hazard). Both builds are supported.
add_library(cvcGL ${CVCGL_SOURCES})
# Namespaced alias so in-tree consumers (e.g. pycvc-gl via add_subdirectory) can
# link cvc::cvcGL — the same name find_package(cvcGL CONFIG) exports.
add_library(cvc::cvcGL ALIAS cvcGL)
target_include_directories(cvcGL PUBLIC
  $<BUILD_INTERFACE:${_CVCGL_INC}>
  $<INSTALL_INTERFACE:include>
)
target_link_libraries(cvcGL PUBLIC cvc::cvc ${VTK_LIBRARIES})
target_include_directories(cvcGL PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ocean")

# VTK's GPU volume ray caster ends every render with glFinish(), for a timer only an
# auto-adjusting render uses; cvcpkg's VTK (vtk 9.5.0+cvc.5, written for upstream) adds an opt-in
# vtkSmartVolumeMapper::FinishEveryRender to skip it. VolumeNode turns it off per mapper where the
# VTK found has it (RENDER_PERF_ROADMAP.md Phase 6); an unpatched VTK builds and renders as before.
#
# The check compiles only (the header declares the property; a static-library try_compile links
# nothing), so a link that fails for another reason, a wasm one say, cannot turn it off. It runs
# at every configure: VTK's version stays 9.5.0 across cvcpkg's revisions, so a cached answer from
# before the prefix's VTK changed would stick.
include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
unset(CVC_VTK_HAS_FINISH_EVERY_RENDER CACHE)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES VTK::RenderingVolumeOpenGL2)
set(CMAKE_REQUIRED_QUIET ON)
set(_cvc_try_compile_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
check_cxx_source_compiles("
#include <vtkNew.h>
#include <vtkSmartVolumeMapper.h>
int main() {
  vtkNew<vtkSmartVolumeMapper> m;
  m->FinishEveryRenderOff();
  return m->GetFinishEveryRender() ? 1 : 0;
}" CVC_VTK_HAS_FINISH_EVERY_RENDER)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_cvc_try_compile_target_type}")
unset(_cvc_try_compile_target_type)
cmake_pop_check_state()
if(CVC_VTK_HAS_FINISH_EVERY_RENDER)
  target_compile_definitions(cvcGL PRIVATE CVC_VTK_HAS_FINISH_EVERY_RENDER=1)
  message(STATUS "cvcGL: VTK has FinishEveryRender; VolumeNode turns it off")
else()
  message(STATUS "cvcGL: VTK has no FinishEveryRender; volume renders keep VTK's glFinish")
endif()

# The renderers of a window share its shader programs, and VTK keeps a program's light uniforms
# with only the time they were set, not whose lights they are, so one renderer can draw with
# another's lights: the main view with a view's (docs/ARIADNE.md §5.18). cvcpkg's VTK
# (vtk 9.5.0+cvc.7, written for upstream, cy-pca/cvcpkg#636) adds an opt-in
# vtkOpenGLRenderer::UpdateLightingUniformsEveryRender, which ViewportManager turns on for every
# renderer of a window once it has two. Compile-only and run at every configure, as the check above.
unset(CVC_VTK_HAS_LIGHTING_UNIFORMS_EVERY_RENDER CACHE)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES VTK::RenderingOpenGL2)
set(CMAKE_REQUIRED_QUIET ON)
set(_cvc_try_compile_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
check_cxx_source_compiles("
#include <vtkNew.h>
#include <vtkOpenGLRenderer.h>
int main() {
  vtkNew<vtkOpenGLRenderer> r;
  r->UpdateLightingUniformsEveryRenderOn();
  return r->GetUpdateLightingUniformsEveryRender() ? 0 : 1;
}" CVC_VTK_HAS_LIGHTING_UNIFORMS_EVERY_RENDER)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_cvc_try_compile_target_type}")
unset(_cvc_try_compile_target_type)
cmake_pop_check_state()
if(CVC_VTK_HAS_LIGHTING_UNIFORMS_EVERY_RENDER)
  target_compile_definitions(cvcGL PRIVATE CVC_VTK_HAS_LIGHTING_UNIFORMS_EVERY_RENDER=1)
  message(STATUS "cvcGL: VTK has UpdateLightingUniformsEveryRender; a window with two or more "
                 "viewports turns it on")
else()
  message(STATUS "cvcGL: VTK has no UpdateLightingUniformsEveryRender; a view can light the main "
                 "view's props with its own lights")
endif()

# A GPU volume mapper keeps one record per input, made for the vtkVolume it drew last: another
# vtkVolume makes it upload the volume again and rebuild its transfer-function tables (and keep a
# shader that may not fit). cvcpkg's VTK (vtk 9.5.0+cvc.8, written for upstream) adds an opt-in
# vtkGPUVolumeRayCastMapper::TransferFunctionsPerProperty (and vtkSmartVolumeMapper's): the volume
# uploaded once and each property's tables kept, so a view that restyles a `type: volume` node draws
# it over the node's own mapper (scene_views). Without it a restyled view gets a mapper of its own,
# a second copy of the volume. Compile-only and run at every configure, as the checks above.
unset(CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY CACHE)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES VTK::RenderingVolumeOpenGL2)
set(CMAKE_REQUIRED_QUIET ON)
set(_cvc_try_compile_target_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
check_cxx_source_compiles("
#include <vtkNew.h>
#include <vtkSmartVolumeMapper.h>
int main() {
  vtkNew<vtkSmartVolumeMapper> m;
  m->TransferFunctionsPerPropertyOn();
  return m->GetTransferFunctionsPerProperty() ? 0 : 1;
}" CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY)
set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_cvc_try_compile_target_type}")
unset(_cvc_try_compile_target_type)
cmake_pop_check_state()
if(CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY)
  target_compile_definitions(cvcGL PRIVATE CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY=1)
  message(STATUS "cvcGL: VTK has TransferFunctionsPerProperty; a restyled volume shares its mapper")
else()
  message(STATUS "cvcGL: VTK has no TransferFunctionsPerProperty; a restyled volume in a view gets "
                 "a mapper of its own")
endif()

# libjpeg-turbo: conference video compression (jpeg_codec.cpp / jpeg_encode_source.cpp / the mjpeg
# stream_view decode path). Optional at build time — where the prefix has no turbojpeg the codec
# compiles to a no-op (the "mjpeg" path then yields no video); native builds that need it ship it.
find_package(libjpeg-turbo CONFIG QUIET)
# Shared/native prefixes expose libjpeg-turbo::turbojpeg; static-only prefixes (e.g. the
# wasm dep closure) expose only libjpeg-turbo::turbojpeg-static. The config being FOUND does
# not guarantee a particular target exists, so pick whichever one it actually defined.
set(_cvc_turbojpeg_tgt "")
if(TARGET libjpeg-turbo::turbojpeg)
  set(_cvc_turbojpeg_tgt libjpeg-turbo::turbojpeg)
elseif(TARGET libjpeg-turbo::turbojpeg-static)
  set(_cvc_turbojpeg_tgt libjpeg-turbo::turbojpeg-static)
endif()
if(_cvc_turbojpeg_tgt)
  target_link_libraries(cvcGL PRIVATE ${_cvc_turbojpeg_tgt})
  target_compile_definitions(cvcGL PRIVATE CVC_HAVE_TURBOJPEG=1)
  message(STATUS "cvcGL: libjpeg-turbo found (${_cvc_turbojpeg_tgt}) -- conference video (mjpeg) enabled")
else()
  message(STATUS "cvcGL: libjpeg-turbo turbojpeg target NOT found -- mjpeg video disabled (no-op codec)")
endif()

# LowMemoryPolyDataMapper carries a replica of VTK 9.5.0's private low-memory
# cell-type agents, valid only against an UNPATCHED 9.5.0 (the contract is in
# inc/cvc/gl/LowMemoryPolyDataMapper.h). The version number cannot tell a
# libcvc-deps recipe patch from pristine 9.5.0, so: a patch to that code must
# define VTK_CVC_LOWMEM_PATCHLEVEL in the installed
# vtkOpenGLLowMemoryPolyDataMapper.h (checked in the source), and here the
# installed headers the replica builds on are hashed against v9.5.0's (line
# endings normalised) -- any difference builds the replica off.
if(VTK_VERSION VERSION_EQUAL "9.5.0")
  set(_cvc_lowmem_pristine
    "vtkOpenGLLowMemoryPolyDataMapper.h=a4100d6d90f72861ce4eacd6e29506bbab727fd28fe60d6fdb319d2695d61c1a"
    "vtkDrawTexturedElements.h=07df517fba54da88b2ac1b1ad4ca847aea7b2eda72422bbeeafe0f8d20a520af"
    "vtkGLSLModCoincidentTopology.h=708637ca8dc0695a60c1bb71269220b726cfe7f37af54c214430d4f8f2b42033")
  set(_cvc_lowmem_inc "${VTK_PREFIX_PATH}/include/vtk-${VTK_VERSION_MAJOR}.${VTK_VERSION_MINOR}")
  set(_cvc_lowmem_changed "")
  set(_cvc_lowmem_missing "")
  foreach(_entry IN LISTS _cvc_lowmem_pristine)
    string(REPLACE "=" ";" _pair "${_entry}")
    list(GET _pair 0 _hdr)
    list(GET _pair 1 _want)
    if(EXISTS "${_cvc_lowmem_inc}/${_hdr}")
      # A VTK re-installed into the same prefix (a patched recipe) re-runs the
      # configure, and with it this check, on the next build.
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_cvc_lowmem_inc}/${_hdr}")
      file(READ "${_cvc_lowmem_inc}/${_hdr}" _text)
      string(REPLACE "\r\n" "\n" _text "${_text}")
      string(SHA256 _have "${_text}")
      if(NOT _have STREQUAL _want)
        list(APPEND _cvc_lowmem_changed "${_hdr}")
      endif()
    else()
      list(APPEND _cvc_lowmem_missing "${_hdr}")
    endif()
  endforeach()
  if(_cvc_lowmem_changed)
    target_compile_definitions(cvcGL PRIVATE CVC_GL_LOWMEM_REPLICA_DISABLED=1)
    message(WARNING "cvcGL: VTK 9.5.0 headers differ from upstream v9.5.0 (${_cvc_lowmem_changed}); "
                    "LowMemoryPolyDataMapper's replica is OFF (stock draw). Re-validate it with "
                    "cvcgl_lowmem_fastdraw against the patched VTK before re-enabling.")
  elseif(_cvc_lowmem_missing)
    message(STATUS "cvcGL: could not find ${_cvc_lowmem_missing} under ${_cvc_lowmem_inc}; "
                   "LowMemoryPolyDataMapper relies on VTK_CVC_LOWMEM_PATCHLEVEL alone")
  else()
    message(STATUS "cvcGL: VTK 9.5.0 low-memory mapper headers are pristine; replica enabled")
  endif()
endif()

# ---------------------------------------------------------------------------
# Dear ImGui overlay (optional): real menus/panels/widgets drawn inside the VTK
# render, native AND WebAssembly. The cvcpkg imgui bundle ships no CMake config,
# so locate it by header/lib like the other config-less deps, and compile the
# stock imgui_impl_opengl3 backend (shipped as SOURCE in the bundle's
# include/imgui/backends) straight into cvcGL — there is no ImGui platform
# backend: ImGuiOverlay feeds ImGuiIO from the VTK interactor itself, which is
# what lets the same code path work in the browser (VTK owns the canvas).
option(CVC_ENABLE_IMGUI "Build the cvcGL Dear ImGui overlay (ImGuiOverlay)" ON)
set(CVC_IMGUI_VIA_CONFIG OFF)  # set when linked via an imgui cmake target (_cvc_imgui_tgt)
set(CVC_IMGUI_VIA_FIND OFF)    # set when located by header/lib (config-less imgui bundle)
if(CVC_ENABLE_IMGUI)
  # Prefer a cmake package (an imported target — relocatable, carries its own include + lib). A
  # consumer of the installed cvcGL then re-finds it via find_dependency in cvcGLConfig.cmake, so
  # nothing has to hand-wire -limgui or an -L path. First imgui-w32 (the cvcpkg package of Dear
  # ImGui with a 32-bit ImWchar, the imgui-w32::imgui target), whose text holds emoji and every
  # other character past U+FFFF; then imgui (imgui::imgui, a 16-bit ImWchar: those draw as '?').
  # They are separate packages because ImWchar's size changes ImGui's ABI. Falls back to
  # header/lib discovery for an older imgui bundle that ships no cmake config.
  set(_cvc_imgui_tgt "")
  set(_cvc_imgui_pkg "")
  find_package(imgui-w32 CONFIG QUIET)
  if(TARGET imgui-w32::imgui)
    set(_cvc_imgui_tgt imgui-w32::imgui)
    set(_cvc_imgui_pkg imgui-w32)
  else()
    find_package(imgui CONFIG QUIET)
    if(TARGET imgui::imgui)
      set(_cvc_imgui_tgt imgui::imgui)
      set(_cvc_imgui_pkg imgui)
    endif()
  endif()
  set(_cvc_imgui_inc "")
  if(_cvc_imgui_tgt)
    get_target_property(_cvc_imgui_inc ${_cvc_imgui_tgt} INTERFACE_INCLUDE_DIRECTORIES)
  endif()
  if(_cvc_imgui_tgt AND _cvc_imgui_inc
     AND EXISTS "${_cvc_imgui_inc}/backends/imgui_impl_opengl3.cpp")
    target_sources(cvcGL PRIVATE "${_cvc_imgui_inc}/backends/imgui_impl_opengl3.cpp")
    target_link_libraries(cvcGL PUBLIC ${_cvc_imgui_tgt})  # PUBLIC: consumers write ImGui::*
    target_compile_definitions(cvcGL PUBLIC CVC_ENABLE_IMGUI)
    if(EMSCRIPTEN) # WebGL2 loader for the browser build
      set_source_files_properties("${_cvc_imgui_inc}/backends/imgui_impl_opengl3.cpp"
                                  PROPERTIES COMPILE_DEFINITIONS IMGUI_IMPL_OPENGL_ES3)
    endif()
    set(CVC_IMGUI_VIA_CONFIG ON)
    message(STATUS "cvcGL: Dear ImGui overlay ENABLED (${_cvc_imgui_tgt} target)")
  else()
    # Fallback: a config-less imgui bundle (the cvcpkg windows + wasm builds ship
    # no imguiConfig.cmake) — locate by header/lib. find_path/find_library return
    # absolute BUILDER paths, so they stay $<BUILD_INTERFACE>-only; the export
    # names the imgui::imgui target instead, which cvcGLConfig.cmake re-creates
    # from the CONSUMER's own prefix (see cvcGLConfig.cmake.in). It used to export
    # $<INSTALL_INTERFACE:include/imgui> + a bare imgui: that assumed imgui was
    # co-installed in cvcGL's prefix (a split prefix failed configure with
    # "non-existent path .../include/imgui"), and a bare imgui has no -L/LIBPATH.
    find_path(CVC_IMGUI_INCLUDE_DIR imgui.h PATH_SUFFIXES imgui)
    find_library(CVC_IMGUI_LIBRARY NAMES imgui)
    if(CVC_IMGUI_INCLUDE_DIR AND CVC_IMGUI_LIBRARY
       AND EXISTS "${CVC_IMGUI_INCLUDE_DIR}/backends/imgui_impl_opengl3.cpp")
      target_sources(cvcGL PRIVATE "${CVC_IMGUI_INCLUDE_DIR}/backends/imgui_impl_opengl3.cpp")
      target_include_directories(cvcGL PUBLIC
        "$<BUILD_INTERFACE:${CVC_IMGUI_INCLUDE_DIR}>")
      target_link_libraries(cvcGL PUBLIC
        "$<BUILD_INTERFACE:${CVC_IMGUI_LIBRARY}>"
        "$<INSTALL_INTERFACE:imgui::imgui>")
      set(CVC_IMGUI_VIA_FIND ON)
      target_compile_definitions(cvcGL PUBLIC CVC_ENABLE_IMGUI)
      if(EMSCRIPTEN) # WebGL2 loader for the browser build
        set_source_files_properties("${CVC_IMGUI_INCLUDE_DIR}/backends/imgui_impl_opengl3.cpp"
                                    PROPERTIES COMPILE_DEFINITIONS IMGUI_IMPL_OPENGL_ES3)
      endif()
      message(STATUS "cvcGL: Dear ImGui overlay ENABLED (${CVC_IMGUI_LIBRARY}, no cmake config)")
    else()
      set(CVC_ENABLE_IMGUI OFF)
      message(STATUS "cvcGL: imgui not found -- ImGuiOverlay compiles to no-ops")
    endif()
  endif()
endif()

# Dear ImGui's FreeType font loader, which the cvcpkg imgui-w32 bundle ships as source
# (include/imgui-w32/misc/freetype), compiled against the FreeType the hosts link anyway
# (VTK's text): it draws colour glyphs, so the bundled emoji font (Twemoji, COLR) shows in colour.
# Without it ImGui keeps stb_truetype, which has none, and the overlay merges no emoji font.
set(CVC_IMGUI_FREETYPE OFF)
if(CVC_ENABLE_IMGUI)
  if(CVC_IMGUI_VIA_FIND)
    set(_cvc_imgui_ft "${CVC_IMGUI_INCLUDE_DIR}/misc/freetype/imgui_freetype.cpp")
  else()
    set(_cvc_imgui_ft "${_cvc_imgui_inc}/misc/freetype/imgui_freetype.cpp")
  endif()
  if(EXISTS "${_cvc_imgui_ft}")
    find_package(Freetype QUIET)
    if(TARGET Freetype::Freetype)
      target_sources(cvcGL PRIVATE "${_cvc_imgui_ft}")
      target_link_libraries(cvcGL PRIVATE Freetype::Freetype)
      target_compile_definitions(cvcGL PRIVATE CVC_IMGUI_FREETYPE)
      set(CVC_IMGUI_FREETYPE ON)
      message(STATUS "cvcGL: ImGui draws with FreeType (colour emoji)")
    else()
      message(STATUS "cvcGL: no FreeType -- ImGui keeps stb_truetype (no colour emoji)")
    endif()
  else()
    message(STATUS "cvcGL: this imgui ships no FreeType loader -- no colour emoji")
  endif()
endif()

# The fonts the overlay falls back on (fonts/README.md): DejaVu Sans Mono, for the symbols a UI
# font lacks and as the browser builds' UI font, and Twemoji's colour emoji. Installed beside the
# library's data; copied into the build tree too, where a program in <build>/bin finds them the
# same way (<bin>/../share/libcvc/fonts).
include(GNUInstallDirs)
set(CVCGL_FONT_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/fonts/DejaVuSansMono.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/fonts/Twemoji.Mozilla.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/fonts/LICENSE.DejaVu"
    "${CMAKE_CURRENT_SOURCE_DIR}/fonts/LICENSE.Twemoji.md"
    "${CMAKE_CURRENT_SOURCE_DIR}/fonts/README.md")
install(FILES ${CVCGL_FONT_FILES} DESTINATION ${CMAKE_INSTALL_DATADIR}/libcvc/fonts)
file(COPY ${CVCGL_FONT_FILES} DESTINATION "${CMAKE_BINARY_DIR}/share/libcvc/fonts")
target_compile_definitions(cvcGL PRIVATE
                           CVC_GL_FONT_DIR="${CMAKE_INSTALL_FULL_DATADIR}/libcvc/fonts")

# Liberation Sans and Liberation Mono (OFL-1.1), from cvcpkg's liberation-fonts (noarch, in
# <prefix>/share/fonts/truetype/liberation, its licence in <prefix>/share/doc/liberation-fonts):
# the UI font where the system has none of its own (a browser build's) and the monospace font
# after the system's (fonts/README.md). The first of CVC_LIBERATION_FONT_DIR, the package under
# CMAKE_PREFIX_PATH or CMAKE_FIND_ROOT_PATH, and the system's. Optional: without it the overlay
# keeps the bundled DejaVu Sans Mono. Not installed with cvcGL: the package sits in the same
# prefix, where the overlay finds it beside cvcGL; a build tree gets a copy beside the bundled
# fonts, and the program built here the directory it was found in.
set(_cvcgl_liberation_dirs "")
if(CVC_LIBERATION_FONT_DIR)
  list(APPEND _cvcgl_liberation_dirs "${CVC_LIBERATION_FONT_DIR}")
endif()
foreach(_p IN LISTS CMAKE_PREFIX_PATH CMAKE_FIND_ROOT_PATH)
  list(APPEND _cvcgl_liberation_dirs "${_p}/share/fonts/truetype/liberation")
endforeach()
if(NOT EMSCRIPTEN)
  list(APPEND _cvcgl_liberation_dirs /usr/share/fonts/truetype/liberation
       /usr/share/fonts/liberation-sans /usr/local/share/fonts/liberation)
endif()
set(CVCGL_LIBERATION_FONT_DIR "")
foreach(_d IN LISTS _cvcgl_liberation_dirs)
  if(EXISTS "${_d}/LiberationSans-Regular.ttf" AND EXISTS "${_d}/LiberationMono-Regular.ttf")
    set(CVCGL_LIBERATION_FONT_DIR "${_d}")
    break()
  endif()
endforeach()
if(CVCGL_LIBERATION_FONT_DIR)
  set(_cvcgl_liberation_files "")
  foreach(_family LiberationSans LiberationMono)
    foreach(_face Regular Bold Italic BoldItalic)
      if(EXISTS "${CVCGL_LIBERATION_FONT_DIR}/${_family}-${_face}.ttf")
        list(APPEND _cvcgl_liberation_files "${CVCGL_LIBERATION_FONT_DIR}/${_family}-${_face}.ttf")
      endif()
    endforeach()
  endforeach()
  file(COPY ${_cvcgl_liberation_files} DESTINATION "${CMAKE_BINARY_DIR}/share/libcvc/fonts")
  if(EXISTS "${CVCGL_LIBERATION_FONT_DIR}/../../../doc/liberation-fonts/LICENSE")
    configure_file("${CVCGL_LIBERATION_FONT_DIR}/../../../doc/liberation-fonts/LICENSE"
                   "${CMAKE_BINARY_DIR}/share/libcvc/fonts/LICENSE.Liberation" COPYONLY)
  endif()
  target_compile_definitions(cvcGL
                             PRIVATE CVC_GL_LIBERATION_FONT_DIR="${CVCGL_LIBERATION_FONT_DIR}")
  message(STATUS "cvcGL: Liberation Sans and Mono from ${CVCGL_LIBERATION_FONT_DIR}")
else()
  message(STATUS "cvcGL: no liberation-fonts (cvcpkg) -- the UI falls back on DejaVu Sans Mono")
endif()
# The fonts in the build tree (the bundled ones, and Liberation's where it was found), for the wasm
# hosts to embed at /usr/share/libcvc/fonts.
set(CVCGL_FONT_DIR "${CMAKE_BINARY_DIR}/share/libcvc/fonts" CACHE INTERNAL
    "cvcGL's fonts, for the wasm hosts to embed at /usr/share/libcvc/fonts")

# ---------------------------------------------------------------------------
# SDL3 (optional): the input + peripheral seam — keyboard/mouse/gamepad and later
# audio/microphone/camera — native AND WebAssembly (wasm/wasm-mt, verified with VTK).
# Found via its own CMake config (SDL3::SDL3 imported target, relocatable — a consumer
# of the installed cvcGL re-finds it via find_dependency(SDL3) in cvcGLConfig.cmake, so
# nothing hand-wires -lSDL3 or an -L path). When present, CVC_ENABLE_SDL is defined so
# cvc::gl code (the §4.6 input backend / on_key etc.) can use SDL. GRACEFULLY ABSENT: with
# no SDL3 in the prefix, CVC_ENABLE_SDL is off and the SDL-backed paths compile to no-ops
# (input falls back to the VTK interactor, as today). The sdl3 cvcpkg dependency (declared
# in the cvcgl recipe) is what puts SDL3 in the build + consumer prefix.
option(CVC_ENABLE_SDL "Build the cvcGL SDL3 input/peripheral seam (keyboard/mouse/gamepad/audio)" ON)
set(CVC_SDL_VIA_CONFIG OFF)  # set when linked via the SDL3::SDL3 cmake target
if(CVC_ENABLE_SDL)
  find_package(SDL3 CONFIG QUIET)
  if(TARGET SDL3::SDL3)
    target_link_libraries(cvcGL PUBLIC SDL3::SDL3)
    target_compile_definitions(cvcGL PUBLIC CVC_ENABLE_SDL)
    set(CVC_SDL_VIA_CONFIG ON)
    message(STATUS "cvcGL: SDL3 input/peripheral seam ENABLED (SDL3::SDL3)")
  else()
    set(CVC_ENABLE_SDL OFF)
    message(STATUS "cvcGL: SDL3 not found -- input seam falls back to the VTK interactor")
  endif()
endif()

# cvcMedia: in-tree it exists already (src/CMakeLists.txt); a standalone cvcGL build (the cvcgl
# recipe) builds it here and installs it with cvcGL, its package beside cvcGL's.
if(NOT TARGET cvcMedia)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../cvcMedia" "${CMAKE_CURRENT_BINARY_DIR}/cvcMedia")
endif()
target_link_libraries(cvcGL PUBLIC cvcMedia)

vtk_module_autoinit(TARGETS cvcGL MODULES ${VTK_LIBRARIES})

# X11 is used under VTK's own X11 window ($CVCGL_SDL_WINDOW=0, or a cvcGL without SDL3): by the
# clipboard (X11 selections), and by CameraController for Quake-style pointer capture (warp the
# cursor to centre each frame so mouse-look is continuous; VTK's X11 window has no
# SetCursorPosition). Optional: without it, captured look degrades to cursor-delta. Linux/X11 only.
#
# cvcGL is a STATIC archive, so its PRIVATE link deps propagate to consumers through
# the exported INTERFACE_LINK_LIBRARIES. find_package(X11)'s ${X11_LIBRARIES} are
# ABSOLUTE builder paths (e.g. .../py/lib/libX11.so) — baking those into
# cvcGLTargets.cmake breaks any downstream consumer (volrover3) on another machine
# with "missing and no known rule to make it". cvcGL only calls Xlib (selections, XWarpPointer,
# XFlush), so link the X11::X11 imported TARGET (libX11 alone): the export carries the
# relocatable name $<LINK_ONLY:X11::X11>, and cvcGLConfig.cmake's find_dependency(X11)
# re-resolves it to the CONSUMER's own libX11 (the same FindX11 pass VTK's config
# already runs). A bare "-lX11" (the previous fix) only resolved where libX11.so sat
# on the default linker path — e.g. the GitHub images' system libx11-dev — and failed
# in a clean container ("cannot find -lX11") even with the hermetic libX11 present.
set(CVCGL_X11_DEP "")
if(UNIX AND NOT APPLE)
  find_package(X11)
  if(X11_FOUND)
    target_link_libraries(cvcGL PRIVATE X11::X11)
    target_include_directories(cvcGL PRIVATE ${X11_INCLUDE_DIR})
    get_target_property(_cvcgl_type cvcGL TYPE)
    if(_cvcgl_type STREQUAL "STATIC_LIBRARY") # a shared cvcGL resolves libX11 itself
      set(CVCGL_X11_DEP "find_dependency(X11)")
    endif()
  endif()
endif()

# macOS clipboard backend. Named EXPLICITLY because the file(GLOB "*.cpp") above
# cannot see Objective-C++ — which is how Clipboard.cpp's __APPLE__ branch ended
# up calling two extern "C" symbols that nothing defined, leaving libcvcGL
# unlinkable on macOS until cvcGL was first built in CI. Link AppKit here rather
# than relying on the -framework Cocoa that VTK's RenderingUI happens to drag
# in, so this does not silently break if that transitive dependency changes.
if(APPLE)
  target_sources(cvcGL PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Clipboard_mac.mm")
  target_link_libraries(cvcGL PRIVATE "-framework AppKit" "-framework Foundation")
endif()

set_target_properties(cvcGL PROPERTIES POSITION_INDEPENDENT_CODE ON
  VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})

# Same reason as src/cvc/CMakeLists.txt:795-801, which cvcGL was missing: the
# sources carry no __declspec(dllexport), so a SHARED Windows build emits a
# .dll with an empty export table and NO import .lib. Every consumer then dies
# with "LNK1181: cannot open input file 'cvcGL.lib'" — including this
# directory's own test executables, which is how it was found: cvcpkg builds
# windows/release/SHARED, and the test targets restored by #182 plus the new
# SceneRenderer tests from #184 were the first things to link cvcGL in that
# configuration. The static default had hidden it.
if(WIN32)
  set_target_properties(cvcGL PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

# ── WebAssembly app support: cvcgl_wasm_app() ──
# The browser-side half of cvcGL: webgl_state_shadow.js (a --pre-js that answers the GL state
# queries ImGuiOverlay's imgui_impl_opengl3 and VTK make every frame without a synchronous
# GPU-process round-trip) and the CMake function that links it, plus mimalloc, into an app. See
# wasm/cvcGLWasm.cmake and docs/CVCGL_WASM.md. In-tree consumers (the repo's examples/) get the function
# from the include below; installed consumers from cvcGLConfig.cmake. Two GLOBAL properties tell
# it where the JS is and whether this cvcGL is -pthread (wasm-mt: Emscripten forbids mixing
# pthread and non-pthread objects, so a consumer of a -pthread libcvcGL.a is -pthread too).
set(CVCGL_WASM_PTHREADS OFF)
if(EMSCRIPTEN)
  if(CVC_WASM_PTHREADS) # in-tree (top-level CMakeLists.txt option)
    set(CVCGL_WASM_PTHREADS ON)
  else() # standalone: whatever made this build -pthread
    get_directory_property(_cvcgl_dir_copts COMPILE_OPTIONS)
    set(_cvcgl_pt_flags "${_cvcgl_dir_copts};${CMAKE_CXX_FLAGS};${CMAKE_EXE_LINKER_FLAGS}")
    foreach(_p INTERFACE_COMPILE_OPTIONS INTERFACE_LINK_OPTIONS)
      get_target_property(_v cvc::cvc ${_p})
      if(_v)
        string(APPEND _cvcgl_pt_flags ";${_v}")
      endif()
    endforeach()
    if(_cvcgl_pt_flags MATCHES "(^|[; ])-pthread($|[; ])")
      set(CVCGL_WASM_PTHREADS ON)
    endif()
  endif()
endif()
set_property(GLOBAL PROPERTY CVCGL_WASM_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/wasm")
set_property(GLOBAL PROPERTY CVCGL_WASM_PTHREADS ${CVCGL_WASM_PTHREADS})
include("${CMAKE_CURRENT_SOURCE_DIR}/wasm/cvcGLWasm.cmake")

# ── Install + export a package config so consumers can find_package(cvcGL) ──
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# A shared libcvcGL finds libcvc, VTK, imgui and SDL3 beside it in lib/ through
# its own RUNPATH ($ORIGIN, or @loader_path on macOS): CMake/CvcInstallRpath.cmake.
# No effect on the static archive.
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
cvc_set_install_rpath(cvcGL lib)

install(TARGETS cvcGL EXPORT cvcGLTargets
  ARCHIVE DESTINATION lib   # static libcvcGL.a
  LIBRARY DESTINATION lib   # shared libcvcGL.so
  RUNTIME DESTINATION bin)  # cvcGL.dll (Windows)
install(DIRECTORY "${_CVCGL_INC}/cvc/gl" DESTINATION include/cvc
        FILES_MATCHING PATTERN "*.h")

install(EXPORT cvcGLTargets
  NAMESPACE cvc::
  FILE cvcGLTargets.cmake
  DESTINATION lib/cmake/cvcGL
)

# @CVCGL_IMGUI_DEP@ — a find_dependency(imgui-w32) (or imgui) line iff cvcGL linked that
# package's target this build (so consumers re-find it); empty otherwise.
if(CVC_IMGUI_VIA_CONFIG)
  set(CVCGL_IMGUI_DEP "find_dependency(${_cvc_imgui_pkg} CONFIG)")
else()
  set(CVCGL_IMGUI_DEP "")
endif()

# @CVCGL_SDL_DEP@ — a find_dependency(SDL3) line iff cvcGL linked SDL3::SDL3 this build
# (so a consumer re-finds it); empty otherwise.
if(CVC_SDL_VIA_CONFIG)
  set(CVCGL_SDL_DEP "find_dependency(SDL3 CONFIG)")
else()
  set(CVCGL_SDL_DEP "")
endif()

# @CVCGL_TURBOJPEG_DEP@ — a find_dependency(libjpeg-turbo) line iff a STATIC cvcGL linked
# turbojpeg: its export then names that target ($<LINK_ONLY:...>); a shared cvcGL keeps it private.
get_target_property(_cvcgl_type cvcGL TYPE)
if(_cvc_turbojpeg_tgt AND _cvcgl_type STREQUAL "STATIC_LIBRARY")
  set(CVCGL_TURBOJPEG_DEP "find_dependency(libjpeg-turbo CONFIG)")
else()
  set(CVCGL_TURBOJPEG_DEP "")
endif()

# @CVCGL_FREETYPE_DEP@ — a find_dependency(Freetype) line iff a STATIC cvcGL linked FreeType for
# ImGui's font loader: its export then names Freetype::Freetype; a shared cvcGL keeps it private.
if(CVC_IMGUI_FREETYPE AND _cvcgl_type STREQUAL "STATIC_LIBRARY")
  set(CVCGL_FREETYPE_DEP "find_dependency(Freetype)")
else()
  set(CVCGL_FREETYPE_DEP "")
endif()

# Substitutes @CVCGL_VTK_COMPONENTS@ (the list cvcGL links) into the config so
# find_dependency(VTK COMPONENTS ...) re-finds the same modules for consumers.
# PATH_VARS: @PACKAGE_CVCGL_WASM_DATADIR@ is computed from the INSTALLED config's own location
# (PACKAGE_PREFIX_DIR) when a consumer configures -- relocatable, no builder path baked in.
set(CVCGL_WASM_DATADIR share/cvcGL/wasm)
configure_package_config_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cvcGLConfig.cmake.in"
  "${CMAKE_CURRENT_BINARY_DIR}/cvcGLConfig.cmake"
  INSTALL_DESTINATION lib/cmake/cvcGL
  PATH_VARS CVCGL_WASM_DATADIR
)
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/cvcGLConfigVersion.cmake"
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/cvcGLConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/cvcGLConfigVersion.cmake"
  "${CMAKE_CURRENT_SOURCE_DIR}/wasm/cvcGLWasm.cmake"
  DESTINATION lib/cmake/cvcGL
)
# Installed on every platform (the bundle layout stays uniform, and cvcgl_wasm_app is a no-op
# outside Emscripten): the state shim cvcgl_wasm_app() links.
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/wasm/webgl_state_shadow.js"
        DESTINATION ${CVCGL_WASM_DATADIR})
# libcvcGL carries code derived from VTK 9.5.0 (BSD-3-Clause, in
# LowMemoryPolyDataMapper.cpp) and from ABYSSAL (MIT, the ocean/ port), whose notices a binary
# redistribution must reproduce in its documentation: the standalone cvcGL package ships them too.
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../THIRD_PARTY_NOTICES.md"
  DESTINATION ${CMAKE_INSTALL_DOCDIR})

# ── functional smoke test ──
enable_testing()
add_executable(cvcgl_smoke test/cvcgl_smoke.cpp)
target_link_libraries(cvcgl_smoke PRIVATE cvcGL)
add_test(NAME cvcgl_smoke COMMAND cvcgl_smoke)

# LodGraphicsNode + SceneGraph::selectLOD (the cvc::lod -> scene-graph seam):
# distance selection, user visibility vs the drawn rung (a hidden parent stays
# hidden; re-showing it shows ONE rung), rungs kept registered across switches,
# setPyramid/appendRungs re-population and the rung style, make_view_params from
# a real vtkCamera (vertical ViewAngle, ParallelScale), setLODEnabled + lod_stats
# and a feature-on synthetic tiled city. All headless (bare vtkRenderer) except a
# final offscreen section -- rung colours, a pixel-identical zero-error switch and
# the shadow-bake hook -- which skips itself when the build cannot rasterise.
add_executable(cvcgl_lod_node test/cvcgl_lod_node.cpp)
target_link_libraries(cvcgl_lod_node PRIVATE cvcGL)
add_test(NAME cvcgl_lod_node COMMAND cvcgl_lod_node)

# LodPyramidCache: one QEM pyramid build per (mesh content, params) on an async lane (deferred,
# one build per poll, where wasm has no threads), rung 0 drawn before the build lands, the build
# cap, and a prompt teardown with builds still queued. Offscreen.
add_executable(cvcgl_lod_cache test/cvcgl_lod_cache.cpp)
target_link_libraries(cvcgl_lod_cache PRIVATE cvcGL)
add_test(NAME cvcgl_lod_cache COMMAND cvcgl_lod_cache)

# Ariadne §5.4 Level of detail: a document's textured, shaded and clipped mesh as a LOD ladder
# (`lod: true`), each rung styled as the node is (one shared texture, its splices, its opacity, its
# clip, its uv: block); tick_scene's selection (RealizeOptions::lod_select) and the node's lod.rung
# keys; the world-scale fix in LodGraphicsNode::select; and offscreen, the ladder's picture against
# the whole mesh's at four distances and a far field's triangles and frame time.
add_executable(cvcgl_ariadne_lod test/cvcgl_ariadne_lod.cpp)
target_link_libraries(cvcgl_ariadne_lod PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_lod COMMAND cvcgl_ariadne_lod)

# GraphicsNode::setMetadata's read-only state mirror: it follows the node (it
# used to keep the first value forever, each later write throwing a swallowed
# read_only_error), stays locked to other writers, costs nothing for an
# unchanged value, mirrors Python ints, and asks for no redraw. Headless.
add_executable(cvcgl_metadata_mirror test/cvcgl_metadata_mirror.cpp)
target_link_libraries(cvcgl_metadata_mirror PRIVATE cvcGL)
add_test(NAME cvcgl_metadata_mirror COMMAND cvcgl_metadata_mirror)

# Spectral GPU FFT ocean (the ABYSSAL port used by lsystem_coast). Checks the
# invariants a broken butterfly IFFT / bit-reversal / conjugate-symmetry would
# violate: zero-mean height, unit-mean Jacobian, determinism, time evolution and
# live wind-knob response. OceanFFT is in the library (ocean/, its headers private, so the
# ocean tests add the directory) and runs against an offscreen GL context. SKIPs (rc 0) if the
# context has no float render targets.
add_executable(cvcgl_ocean_fft test/cvcgl_ocean_fft.cpp)
target_include_directories(cvcgl_ocean_fft PRIVATE ocean)
target_link_libraries(cvcgl_ocean_fft PRIVATE cvcGL)
add_test(NAME cvcgl_ocean_fft COMMAND cvcgl_ocean_fft)

# The physics band residual (OCEAN-AND-WEATHER-ROADMAP.md B2/B6, O7b): lsystem_coast's three
# cascades on the GPU (OceanFFT, read back) against the sea physics feels (cvc::ocean::sea_surface,
# the CPU) at several band sizes; prints the table the roadmap records and holds the default band
# to its bound. SKIPs (rc 0) without float render targets.
add_executable(cvcgl_ocean_band test/cvcgl_ocean_band.cpp)
target_include_directories(cvcgl_ocean_band PRIVATE ocean)
target_link_libraries(cvcgl_ocean_band PRIVATE cvcGL)
add_test(NAME cvcgl_ocean_band COMMAND cvcgl_ocean_band)

# The GPU eWave window (OCEAN-AND-WEATHER-ROADMAP.md C1/C3, O8b): EWave against the CPU window
# cvc::ocean::ewave in the same scenario (a drop beside a wall, a beach, the sponge, a field
# source), a still window's steps rendering nothing, the ring's reflection on the GPU, and the
# passes and GPU time per step at 256^2. Also times one OceanFFT cascade beside it. SKIPs (rc 0)
# without float render targets.
add_executable(cvcgl_ewave test/cvcgl_ewave.cpp)
target_include_directories(cvcgl_ewave PRIVATE ocean)
target_link_libraries(cvcgl_ewave PRIVATE cvcGL)
add_test(NAME cvcgl_ewave COMMAND cvcgl_ewave)

# Bodies make waves (OCEAN-AND-WEATHER-ROADMAP.md C2/C3, O9): the shared immersion code
# (cvc/physics/immersion.h) as EWave's sources (WakeSource), the window's shift pass, a box
# footprint's Kelvin wake read from the GPU, and a masked rock's wave shadow. SKIPs (rc 0)
# without float render targets.
add_executable(cvcgl_wake test/cvcgl_wake.cpp)
target_include_directories(cvcgl_wake PRIVATE ocean)
target_link_libraries(cvcgl_wake PRIVATE cvcGL)
add_test(NAME cvcgl_wake COMMAND cvcgl_wake)
# Both step 256^2 and 512^2 windows for hundreds of steps of 34-71 passes each. On macOS CI the
# renderer is Apple's software one, on the CPU: cvcgl_ewave takes 255 s in Release and 287-299 s
# in Debug, and cvcgl_wake 631 s in Release (CI runs of 2026-11-14 and -15). A Debug or PR ctest
# gives a test with no TIMEOUT of its own 300 s (ci.yml), so the macOS Debug lane timed out
# cvcgl_wake on every attempt and cvcgl_ewave on a busy runner. As for cvcgl_volren_node, each
# gets its own budget with headroom, so only a real hang fails.
set_tests_properties(cvcgl_ewave PROPERTIES TIMEOUT 1200)
set_tests_properties(cvcgl_wake PROPERTIES TIMEOUT 1800)

# GeometryNode::updateNormals — the in-place normal fast path the FFT ocean uses
# to shade its CPU-deformed surface. Renders a lit quad re-normal'd toward vs away
# from the light and checks the brightness responds, plus the no-op-on-mismatch guard.
add_executable(cvcgl_update_normals test/cvcgl_update_normals.cpp)
target_link_libraries(cvcgl_update_normals PRIVATE cvcGL)
add_test(NAME cvcgl_update_normals COMMAND cvcgl_update_normals)

# GeometryNode scalar-field colouring (setScalarField, the color_by / colormap /
# scalar_min / scalar_max state keys): the uchar colours equal
# cvc::colormap_rgb, survive use_single_color and render-mode rebuilds, change
# in place for a range/colormap change, and a size mismatch no-ops. Headless
# except a last section that reads a rendered colour back (skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1).
add_executable(cvcgl_scalar_field test/cvcgl_scalar_field.cpp)
target_link_libraries(cvcgl_scalar_field PRIVATE cvcGL)
add_test(NAME cvcgl_scalar_field COMMAND cvcgl_scalar_field)

# GeometryNode TETS mode: the tets' boundary surface (12 n^2 outward triangles on
# an n^3 tet cube, every point kept so per-vertex fields line up) when libcvc has
# libigl, the tet edges otherwise or for tets it rejects. Headless.
add_executable(cvcgl_tet_surface test/cvcgl_tet_surface.cpp)
target_link_libraries(cvcgl_tet_surface PRIVATE cvcGL)
add_test(NAME cvcgl_tet_surface COMMAND cvcgl_tet_surface)

# Guards the "solid opaque block" volume bug: a stale cached min/max after an
# in-place voxel edit, and a degenerate range collapsing the transfer function.
add_executable(cvcgl_volume_range test/cvcgl_volume_range.cpp)
target_link_libraries(cvcgl_volume_range PRIVATE cvcGL)
add_test(NAME cvcgl_volume_range COMMAND cvcgl_volume_range)

add_executable(cvcgl_volume_half_float test/cvcgl_volume_half_float.cpp)
target_link_libraries(cvcgl_volume_half_float PRIVATE cvcGL)
add_test(NAME cvcgl_volume_half_float COMMAND cvcgl_volume_half_float)

# VolumeNode's mapper with VTK's FinishEveryRender off (where the VTK has it), the same pixels.
add_executable(cvcgl_volume_finish test/cvcgl_volume_finish.cpp)
target_link_libraries(cvcgl_volume_finish PRIVATE cvcGL)
if(CVC_VTK_HAS_FINISH_EVERY_RENDER)
  target_compile_definitions(cvcgl_volume_finish PRIVATE CVC_VTK_HAS_FINISH_EVERY_RENDER=1)
endif()
add_test(NAME cvcgl_volume_finish COMMAND cvcgl_volume_finish)

# VolumeLook: a view's look on a volume's tables (its transfer function, one colour, an opacity
# scale, in that order), on flat tables and coupled points. No GL.
add_executable(cvcgl_volume_look test/cvcgl_volume_look.cpp)
target_link_libraries(cvcgl_volume_look PRIVATE cvcGL)
add_test(NAME cvcgl_volume_look COMMAND cvcgl_volume_look)

# The explicit traversal: state stack, ORDER-DEPENDENT property semantics,
# per-view divergence and teardown. Runs with a null renderer, so it exercises
# the whole walk without a GL context.
add_executable(cvcgl_traversal test/cvcgl_traversal.cpp)
target_link_libraries(cvcgl_traversal PRIVATE cvcGL)
add_test(NAME cvcgl_traversal COMMAND cvcgl_traversal)

# X11 <X11/X.h> macros (None, Success, ...) vs the cvc/gl headers, in the order VTK's X11
# render window produces (VTK first, then X11, then cvc/gl). Compile-time check; headless.
add_executable(cvcgl_x11_macros test/cvcgl_x11_macros.cpp)
target_link_libraries(cvcgl_x11_macros PRIVATE cvcGL)
add_test(NAME cvcgl_x11_macros COMMAND cvcgl_x11_macros)

# The world grid must enclose the geometry actually in the scene. It was sized
# only from GraphicsNode::transformChanged, so it tracked geometry that MOVED
# and ignored geometry that was merely ADDED — every static scene drew a
# degenerate grid at the origin while its bbox enclosed the real extent.
add_executable(cvcgl_grid_bounds test/cvcgl_grid_bounds.cpp)
target_link_libraries(cvcgl_grid_bounds PRIVATE cvcGL)
add_test(NAME cvcgl_grid_bounds COMMAND cvcgl_grid_bounds)

# The world-bounds walk (computeGraphicsBounds) through cached world matrices and
# plain flags instead of a matrix copy and two dynamic_casts per child: the same
# bounds bit for bit over random hierarchies (against the old walk, replicated),
# no grow-only walk while the grid and axis are hidden, and a catch-up when one
# is shown. Headless.
add_executable(cvcgl_bounds_walk test/cvcgl_bounds_walk.cpp)
target_link_libraries(cvcgl_bounds_walk PRIVATE cvcGL)
add_test(NAME cvcgl_bounds_walk COMMAND cvcgl_bounds_walk)

# Scene-wide diagnostic chrome: the setters reach every node (not just the root),
# and the getters are derived from the nodes so a checkbox can show real state.
add_executable(cvcgl_scene_chrome test/cvcgl_scene_chrome.cpp)
target_link_libraries(cvcgl_scene_chrome PRIVATE cvcGL)
add_test(NAME cvcgl_scene_chrome COMMAND cvcgl_scene_chrome)

# Scene-owned lighting: lights must survive setRenderer, so a second renderer
# (offscreen capture, second window) lights the scene identically.
add_executable(cvcgl_lighting test/cvcgl_lighting.cpp)
target_link_libraries(cvcgl_lighting PRIVATE cvcGL)
add_test(NAME cvcgl_lighting COMMAND cvcgl_lighting)

# Shadows must not hide volumes: the shadow pass draws only the opaque layer, so
# the sequence has to carry a volumetric pass or every VolumeNode vanishes the
# moment shadows switch on. Structural check (no GPU) + offscreen render.
add_executable(cvcgl_shadow_volume test/cvcgl_shadow_volume.cpp)
target_link_libraries(cvcgl_shadow_volume PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_volume COMMAND cvcgl_shadow_volume)

# Headless add + remove path (no VTK renderer). Guards SceneGraph::removeGraphics
# against the no-renderer teardown crash the Python lab would otherwise hit.
add_executable(cvcgl_remove test/cvcgl_remove.cpp)
target_link_libraries(cvcgl_remove PRIVATE cvcGL)
add_test(NAME cvcgl_remove COMMAND cvcgl_remove)

# Teardown-safety regression guard: stresses add/remove/destroy churn and asserts
# no state-handler threads are spawned (the invariant that makes teardown clean).
add_executable(cvcgl_teardown test/cvcgl_teardown.cpp)
target_link_libraries(cvcgl_teardown PRIVATE cvcGL)
add_test(NAME cvcgl_teardown COMMAND cvcgl_teardown)

# A LightNode must apply state only on its scene's owner thread -- the handler is
# reachable from the publisher's flush thread, where it used to race applyLights().
add_executable(cvcgl_light_state_thread test/cvcgl_light_state_thread.cpp)
target_link_libraries(cvcgl_light_state_thread PRIVATE cvcGL)
add_test(NAME cvcgl_light_state_thread COMMAND cvcgl_light_state_thread)

# A node with no scene must not run its handlers on another thread: the
# publisher's worker can flush a stale pose into a node that addGraphicsChild()
# has constructed but not yet attached.
add_executable(cvcgl_unattached_node_thread test/cvcgl_unattached_node_thread.cpp)
target_link_libraries(cvcgl_unattached_node_thread PRIVATE cvcGL)
add_test(NAME cvcgl_unattached_node_thread COMMAND cvcgl_unattached_node_thread)

# A node's own pose, published and flushed back from off the owner thread, must
# not rewind it. Guards the echo check in GraphicsNode::handleStateChanged.
add_executable(cvcgl_pose_echo test/cvcgl_pose_echo.cpp)
target_link_libraries(cvcgl_pose_echo PRIVATE cvcGL)
add_test(NAME cvcgl_pose_echo COMMAND cvcgl_pose_echo)

# GraphicsNode::setPoseMatrix, the per-frame pose path for many moving nodes:
# exact actor matrix, 100 poses between two pumps = ONE scene-bounds walk, an
# off-thread call marshalled to the owner thread (latest-wins), the pose reaching
# state without a second cascade, and pixel parity with setTransform (the render
# part SKIPs when the build cannot rasterise).
add_executable(cvcgl_pose_matrix test/cvcgl_pose_matrix.cpp)
target_link_libraries(cvcgl_pose_matrix PRIVATE cvcGL)
add_test(NAME cvcgl_pose_matrix COMMAND cvcgl_pose_matrix)

# A GraphicsNode's rotation and scale: T Rz Ry Rx S, the matrix the physics world and a view
# entry's transform: make; a rotation keeps the scale (0 and mirrors included) and a scale the
# rotation, after a whole matrix too; the rotation and scale keys do the same. Headless.
add_executable(cvcgl_node_transform test/cvcgl_node_transform.cpp)
target_link_libraries(cvcgl_node_transform PRIVATE cvcGL)
add_test(NAME cvcgl_node_transform COMMAND cvcgl_node_transform)

# physics_scene_binding: a cvc::physics world's bodies drawn between its last two
# states (setPoseMatrix per node, a pose sink per merged-mesh group). Headless.
add_executable(cvcgl_physics_scene_binding test/cvcgl_physics_scene_binding.cpp)
target_link_libraries(cvcgl_physics_scene_binding PRIVATE cvcGL)
add_test(NAME cvcgl_physics_scene_binding COMMAND cvcgl_physics_scene_binding)

# add_world_geometry: the world's geometry as nodes, sharing the items' arrays. Headless.
add_executable(cvcgl_world_geometry_nodes test/cvcgl_world_geometry_nodes.cpp)
target_link_libraries(cvcgl_world_geometry_nodes PRIVATE cvcGL)
add_test(NAME cvcgl_world_geometry_nodes COMMAND cvcgl_world_geometry_nodes)
add_executable(cvcgl_world_models test/cvcgl_world_models.cpp)
target_link_libraries(cvcgl_world_models PRIVATE cvcGL)
add_test(NAME cvcgl_world_models COMMAND cvcgl_world_models)

# A node can outlive the scene that made it (removeGraphics hands it back; a
# Python proxy or a viewer keeps holding it). Guards the raw back-pointers that
# used to dangle in that window -- SceneGraph* (a pose write locked the freed
# publisher's mutex) and the parent GraphicsNode*.
add_executable(cvcgl_node_outlives_scene test/cvcgl_node_outlives_scene.cpp)
target_link_libraries(cvcgl_node_outlives_scene PRIVATE cvcGL)
add_test(NAME cvcgl_node_outlives_scene COMMAND cvcgl_node_outlives_scene)

# SceneGraph::treeVersion() moves when a node joins or leaves the tree and only then: cloud_sky
# walks its receivers for new meshes when it moves, not on a timer.
add_executable(cvcgl_tree_version test/cvcgl_tree_version.cpp)
target_link_libraries(cvcgl_tree_version PRIVATE cvcGL)
add_test(NAME cvcgl_tree_version COMMAND cvcgl_tree_version)

# Phase-4 texture support: geometry UVs -> SetTCoords + setTexture(cvc::image).
add_executable(cvcgl_texture test/cvcgl_texture.cpp)
target_link_libraries(cvcgl_texture PRIVATE cvcGL)
add_test(NAME cvcgl_texture COMMAND cvcgl_texture)

# Phase-5 zero-copy texture: setTexture aliases the cvc::image buffer (no copy),
# in-place pixel edits are live, texture_modified() bumps the MTime.
add_executable(cvcgl_texture_zerocopy test/cvcgl_texture_zerocopy.cpp)
target_link_libraries(cvcgl_texture_zerocopy PRIVATE cvcGL)
add_test(NAME cvcgl_texture_zerocopy COMMAND cvcgl_texture_zerocopy)

# Phase-2 stream sink: StreamTextureBinding aliases a cvc::ariadne::stream video frame into
# a GeometryNode's texture zero-copy on each tick (end-to-end, headless).
add_executable(cvcgl_stream_texture test/cvcgl_stream_texture.cpp)
target_link_libraries(cvcgl_stream_texture PRIVATE cvcGL)
add_test(NAME cvcgl_stream_texture COMMAND cvcgl_stream_texture)

# Phase-2 PR7: the "stream" scene-node realizer (register_scene_node_type) builds a UV'd
# quad, resolves+subscribes the named stream, and wires a per-frame tick into the scene.
add_executable(cvcgl_stream_node test/cvcgl_stream_node.cpp)
target_link_libraries(cvcgl_stream_node PRIVATE cvcGL)
add_test(NAME cvcgl_stream_node COMMAND cvcgl_stream_node)

# Phase-2 PR8: the imperative (gl-bind-stream NODE-ID TOKEN) verb seam — registration, the
# per-document ictx.document routing, arg parsing and error paths (via a mock StreamBindingSink,
# no GL). The live GL binding is covered by cvcgl_stream_texture / cvcgl_stream_node.
add_executable(cvcgl_stream_bind test/cvcgl_stream_bind.cpp)
target_link_libraries(cvcgl_stream_bind PRIVATE cvcGL)
add_test(NAME cvcgl_stream_bind COMMAND cvcgl_stream_bind)

# Phase-3 video capture: cvc::gl::capture::camera_source (SDL3 camera -> stream frame_source).
# DEVICE-GATED — skips (passes) with no camera; the transport side is covered hardware-free by
# stream_test's StreamProducer.* (synthetic_source).
add_executable(cvcgl_camera_source test/cvcgl_camera_source.cpp)
target_link_libraries(cvcgl_camera_source PRIVATE cvcGL)
add_test(NAME cvcgl_camera_source COMMAND cvcgl_camera_source)

# Phase-3 audio capture: cvc::gl::capture::audio_source (SDL3 recording device -> stream
# frame_source). DEVICE-GATED — skips (passes) with no microphone / without CVC_TEST_AUDIO; the
# transport side and the pure audio sources (tone/gain/mix) are covered hardware-free by stream_test.
add_executable(cvcgl_audio_source test/cvcgl_audio_source.cpp)
target_link_libraries(cvcgl_audio_source PRIVATE cvcGL)
add_test(NAME cvcgl_audio_source COMMAND cvcgl_audio_source)

# Phase-3 audio playback: cvc::gl::playback::audio_output (f32 PCM -> SDL3 playback device).
# DEVICE-GATED — enumeration always; live playback behind CVC_TEST_AUDIO, skips (passes) with no
# output device / no SDL.
add_executable(cvcgl_audio_output test/cvcgl_audio_output.cpp)
target_link_libraries(cvcgl_audio_output PRIVATE cvcGL)
add_test(NAME cvcgl_audio_output COMMAND cvcgl_audio_output)

# Phase-0 (conference): cvc::gl::playback::audio_stream_player auto-pumps an f32 PCM stream into an
# audio_output sink on its own thread. Hardware-free via a FakeSink (no SDL / no device needed).
add_executable(cvcgl_audio_player test/cvcgl_audio_player.cpp)
target_link_libraries(cvcgl_audio_player PRIVATE cvcGL)
add_test(NAME cvcgl_audio_player COMMAND cvcgl_audio_player)

# Conference roadmap §4a media verb: (stream-capture-camera) attaches a producer to an open stream.
# Driven hardware-free through the Ariadne Runtime with a synthetic source (no camera, no GL), so it
# runs on CI; the SDL device path is compiled in (CVC_ENABLE_SDL) but not exercised here.
add_executable(cvcgl_media_capture test/cvcgl_media_capture.cpp)
target_link_libraries(cvcgl_media_capture PRIVATE cvcGL)
add_test(NAME cvcgl_media_capture COMMAND cvcgl_media_capture)

# §4a audio: (stream-open) extended for f32 audio streams + the (stream-capture-audio) verb with its
# composable tone/gain/mix graph. Headless (no SDL device, no GL) via a mix of synthetic tones.
add_executable(cvcgl_media_audio test/cvcgl_media_audio.cpp)
target_link_libraries(cvcgl_media_audio PRIVATE cvcGL)
add_test(NAME cvcgl_media_audio COMMAND cvcgl_media_audio)

# §4a playback: (stream-play-audio) wires an audio_stream_player (#634) onto an open f32 stream.
# Headless (no SDL device): the player plays nothing but still drains the stream — asserted as a
# live subscriber on the channel. The play()-to-a-sink mechanics are covered by cvcgl_audio_player.
add_executable(cvcgl_media_play test/cvcgl_media_play.cpp)
target_link_libraries(cvcgl_media_play PRIVATE cvcGL)
add_test(NAME cvcgl_media_play COMMAND cvcgl_media_play)

# Phase-3 Ariadne stream WIDGET: cvc::gl::ariadne stream_view — its render-thread stream->image
# pull step (next_stream_frame_image), exercised hardware-free with synthetic_source (no GL/ImGui).
add_executable(cvcgl_stream_view test/cvcgl_stream_view.cpp)
target_link_libraries(cvcgl_stream_view PRIVATE cvcGL)
add_test(NAME cvcgl_stream_view COMMAND cvcgl_stream_view)

# texture_modified_rows / _rect: a zero-copy texture patched on the GPU with
# glTexSubImage2D and nothing marked modified -- no whole-texture re-upload, no
# shadow re-bake. Reads the texture back (glGetTexImage), so desktop GL only;
# skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_texture_rows test/cvcgl_texture_rows.cpp)
  target_link_libraries(cvcgl_texture_rows PRIVATE cvcGL)
  add_test(NAME cvcgl_texture_rows COMMAND cvcgl_texture_rows)
endif()

# SceneRenderer: a render target held open across frames (one GL context for a
# whole sequence, a camera that survives the next render, live scene updates).
add_executable(cvcgl_renderer test/cvcgl_renderer.cpp)
target_link_libraries(cvcgl_renderer PRIVATE cvcGL)
add_test(NAME cvcgl_renderer COMMAND cvcgl_renderer)

# Physically based shading: GeometryNode::setPBR (the base colour made linear, the lights times
# pi, emissive without a texture) and SceneGraph's image-based lighting, checked by pixel against
# VTK's BRDF in closed form. Offscreen.
add_executable(cvcgl_pbr_material test/cvcgl_pbr_material.cpp)
target_link_libraries(cvcgl_pbr_material PRIVATE cvcGL)
add_test(NAME cvcgl_pbr_material COMMAND cvcgl_pbr_material)

# SceneRenderer is now a facade over ViewportManager: pin its state-footprint
# parity (no viewer camera/layout state) and the HostStyle host-input contract.
add_executable(cvcgl_scene_renderer_facade test/cvcgl_scene_renderer_facade.cpp)
target_link_libraries(cvcgl_scene_renderer_facade PRIVATE cvcGL)
add_test(NAME cvcgl_scene_renderer_facade COMMAND cvcgl_scene_renderer_facade)

# FrameYield: natively App is a no-op (DoubleBuffer stays on, the effective mode
# reads Vtk), SceneRenderer forwards to its ViewportManager, and the nested alias
# + CVC_GL_HAS_FRAME_YIELD consumers feature-detect with exist. Headless.
add_executable(cvcgl_frame_yield test/cvcgl_frame_yield.cpp)
target_link_libraries(cvcgl_frame_yield PRIVATE cvcGL)
add_test(NAME cvcgl_frame_yield COMMAND cvcgl_frame_yield)

add_executable(cvcgl_volren_node test/cvcgl_volren_node.cpp)
target_link_libraries(cvcgl_volren_node PRIVATE cvcGL)
add_test(NAME cvcgl_volren_node COMMAND cvcgl_volren_node)
# cvcgl_volren_node ray-marches a volume through the fragment shader -- the one
# genuinely heavy cvcGL render test. Under software GL (llvmpipe, the CI render
# path) it is ~31s in Release, but on the Debug+coverage lane it blew past the
# 300s PR ctest budget: the build is unoptimized AND gcov-instrumented, and it
# is starved for CPU because --parallel packs several llvmpipe renders at once
# and llvmpipe IS the CPU. RUN_SERIAL hands it the whole box (so it lands near a
# clean ~10x of Release instead of the contention-inflated >300s), and the
# explicit TIMEOUT overrides the lane's --timeout 300 with generous headroom.
# Every other cvcgl_* test finishes under 14s even in Debug -- this is the only
# outlier, so scope the override to it rather than loosening the lane budget.
set_tests_properties(cvcgl_volren_node PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)

# How that node's picture meets the scene: fog blended over what is behind it, by its alpha and
# whatever the order the two were added in; hidden by what stands in front; a solid volume against
# translucent geometry by depth; two volumes, far to near.
add_executable(cvcgl_volren_blend test/cvcgl_volren_blend.cpp)
target_link_libraries(cvcgl_volren_blend PRIVATE cvcGL)
add_test(NAME cvcgl_volren_blend COMMAND cvcgl_volren_blend)
set_tests_properties(cvcgl_volren_blend PROPERTIES TIMEOUT 900)

# The same node with no render thread (CVC_SLICED_THREADING=cooperative, the way single-threaded
# wasm runs it): tick() marches the raycast a slice at a time, the preview first, the job keys
# report it, a moving camera stops the fill-in, and the picture is the threaded node's. Its
# raycasts are single-threaded on purpose (so they span many slices): serial, with headroom.
add_executable(cvcgl_volren_stepped test/cvcgl_volren_stepped.cpp)
target_link_libraries(cvcgl_volren_stepped PRIVATE cvcGL)
add_test(NAME cvcgl_volren_stepped COMMAND cvcgl_volren_stepped)
set_tests_properties(cvcgl_volren_stepped PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)

add_executable(cvcgl_volslice_node test/cvcgl_volslice_node.cpp)
target_link_libraries(cvcgl_volslice_node PRIVATE cvcGL)
add_test(NAME cvcgl_volslice_node COMMAND cvcgl_volslice_node)

# The publisher keeps the state tree correct while keeping writes off the render
# path: the value arrives (after a flush), the last write wins, and an external
# write still drives the node.
add_executable(cvcgl_state_publisher test/cvcgl_state_publisher.cpp)
target_link_libraries(cvcgl_state_publisher PRIVATE cvcGL)
add_test(NAME cvcgl_state_publisher COMMAND cvcgl_state_publisher)

# Several apps in one process never collide in cvcGL: scene node types, shader presets, mapper
# settings, shadow marks, publisher flushes and UI fonts are each app's (alone, on threads at
# once, in reverse order; a later app starts clean). Headless.
add_executable(cvcgl_multi_app test/cvcgl_multi_app.cpp)
target_link_libraries(cvcgl_multi_app PRIVATE cvcGL)
add_test(NAME cvcgl_multi_app COMMAND cvcgl_multi_app)

# Every scene node type cvcGL registers, and the custom widget its basics bundle registers, has
# its entry in the .ari schema (docs/ARIADNE.md §14.5). Headless.
add_executable(cvcgl_ariadne_schema test/cvcgl_ariadne_schema.cpp)
target_link_libraries(cvcgl_ariadne_schema PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_schema COMMAND cvcgl_ariadne_schema)

add_executable(cvcgl_nav_stats_publish test/cvcgl_nav_stats_publish.cpp)
target_link_libraries(cvcgl_nav_stats_publish PRIVATE cvcGL)
add_test(NAME cvcgl_nav_stats_publish COMMAND cvcgl_nav_stats_publish)

add_executable(cvcgl_state_probe test/cvcgl_state_probe.cpp)
target_link_libraries(cvcgl_state_probe PRIVATE cvcGL)

# Not a test: prints what posing a deep hierarchy costs. The shape is the
# lsystem_forest example's (70 trees of ~21 nested modules), which is what
# exposed the O(nodes * depth) world-transform cascade.
add_executable(cvcgl_transform_bench test/cvcgl_transform_bench.cpp)
target_link_libraries(cvcgl_transform_bench PRIVATE cvcGL)

# Not a test: prints the per-frame cost of a held-open renderer against the
# one-shot-per-frame shape it replaces. Built so the number can be re-measured
# on any machine rather than quoted from a commit message.
add_executable(cvcgl_renderer_bench test/cvcgl_renderer_bench.cpp)
target_link_libraries(cvcgl_renderer_bench PRIVATE cvcGL)

# CameraController: orbit + Quake-fly navigation math (Z-up). Drives a bare
# vtkCamera and asserts framing, the seamless orbit<->fly toggle, WASD/strafe/
# vertical motion, mouse-look, and orbit-drag — no window needed.
add_executable(cvcgl_camera test/cvcgl_camera.cpp)
target_link_libraries(cvcgl_camera PRIVATE cvcGL)
add_test(NAME cvcgl_camera COMMAND cvcgl_camera)

# CameraController::update() on a still camera over a still scene: no clipping-
# range reset and no pose mirror, yet the range is re-fitted the moment the scene
# could have grown (node added/moved/re-meshed, prop shown) or the camera moved.
# Headless, plus a rendered section (shadows on) that skips without GL.
add_executable(cvcgl_camera_idle test/cvcgl_camera_idle.cpp)
target_link_libraries(cvcgl_camera_idle PRIVATE cvcGL)
add_test(NAME cvcgl_camera_idle COMMAND cvcgl_camera_idle)

# CameraController Map mode holds the map pose: frameMap + update() keep the eye
# straight above the framed point (update() used to re-apply the ORBIT pose),
# pans/zooms move the map pose, Orbit<->Map/Fly switches keep each mode's pose,
# and the state tree round-trips "mode" = 3 and "map.*". Bare vtkCamera; the
# resize re-fit section skips when the renderer reports no size.
add_executable(cvcgl_camera_map test/cvcgl_camera_map.cpp)
target_link_libraries(cvcgl_camera_map PRIVATE cvcGL)
add_test(NAME cvcgl_camera_map COMMAND cvcgl_camera_map)
# An authored viewpoint and lens: lookAt(eye, target) in Orbit and Fly, orthographic projection in
# the 3-D modes (the wheel still zooms; Map takes over and gives it back), a fixed clipping range,
# and a new controller as before. Bare vtkCamera.
add_executable(cvcgl_camera_viewpoint test/cvcgl_camera_viewpoint.cpp)
target_link_libraries(cvcgl_camera_viewpoint PRIVATE cvcGL)
add_test(NAME cvcgl_camera_viewpoint COMMAND cvcgl_camera_viewpoint)
# Slice mode: a parallel view down one axis with VolumeGridRover's screen axes, its state keys,
# its pan, and the wheel zooming about the pointer. Headless.
add_executable(cvcgl_camera_slice test/cvcgl_camera_slice.cpp)
target_link_libraries(cvcgl_camera_slice PRIVATE cvcGL)
add_test(NAME cvcgl_camera_slice COMMAND cvcgl_camera_slice)

# Numeric parity: the push-fed Track controller reproduces pymod_gl/camera.py's
# ChaseCamera (the two-stage EMA follow) to floating point, so the C++ and Python
# chase cameras genuinely "work the same". Headless (getPose reads trackEye/Focal
# directly); no renderer needed.
add_executable(cvcgl_track_parity test/cvcgl_track_parity.cpp)
target_link_libraries(cvcgl_track_parity PRIVATE cvcGL)
add_test(NAME cvcgl_track_parity COMMAND cvcgl_track_parity)

# World-units integration: GraphicsNode::localToWorld/worldToLocal (lazily
# cached inverse) and localPointToReal mapping a graphic's own-frame point to a
# real-world km/mile coordinate via cvc::world_units, plus SceneRenderer::
# pickWorld's miss contract (SKIPs without a GL context). The matrix math runs
# headless; no renderer needed.
add_executable(cvcgl_world_units test/cvcgl_world_units.cpp)
target_link_libraries(cvcgl_world_units PRIVATE cvcGL)
add_test(NAME cvcgl_world_units COMMAND cvcgl_world_units)

# FpsHud: the on-screen FPS readout's cvc::state surface (enabled/toggle key/
# update rate, two-way binding, key-sym normalization) — no window needed.
add_executable(cvcgl_fps_hud test/cvcgl_fps_hud.cpp)
target_link_libraries(cvcgl_fps_hud PRIVATE cvcGL)
add_test(NAME cvcgl_fps_hud COMMAND cvcgl_fps_hud)

# LightNode is a light that IS a scene node. The claim worth guarding is
# PARENTING: a light hung under another node inherits that node's transform, so
# a lamp on a vehicle travels with it. Also pins the two rules that are easy to
# regress — a hidden light contributes no vtkLight, and lights that exist but are
# hidden must NOT be papered over with the fallback headlight.
add_executable(cvcgl_light_node test/cvcgl_light_node.cpp)
target_link_libraries(cvcgl_light_node PRIVATE cvcGL)
add_test(NAME cvcgl_light_node COMMAND cvcgl_light_node)

# Ariadne §9 realize_scene: lights (batch position bake + kind routing), a rig, and
# nested-node LOCAL transforms — the realize invariants the core loader gtests can't
# reach (no VTK). Inspects the realized vtkLights + node world transforms offscreen.
add_executable(cvcgl_ariadne_realize test/cvcgl_ariadne_realize.cpp)
target_link_libraries(cvcgl_ariadne_realize PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_realize COMMAND cvcgl_ariadne_realize)
# The whole realize suite in one process: 71 s in a Windows Release job, 250.6 s in a Linux Debug
# job (Xvfb, llvmpipe; transfix/libcvc#1301, 2026-11-17), and past ctest's 300 s on all three
# attempts of a slower runner's Debug job (#1309, where PhConvoy and Ewave also ran ~1.3x longer).
# Its own budget, as cvcgl_ewave's and cvcgl_volren_node's, so only a real hang fails.
set_tests_properties(cvcgl_ariadne_realize PROPERTIES TIMEOUT 1200)

# The water and the cloud_sky in a frame and units not theirs (ariadne/node_frame.h): a node's
# transform, metres_per_unit and anchor (camera, tangent), checked by the numbers and by pictures
# that must match their untransformed twins, under both poly-data mappers.
add_executable(cvcgl_ariadne_node_frame test/cvcgl_ariadne_node_frame.cpp)
target_link_libraries(cvcgl_ariadne_node_frame PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_node_frame COMMAND cvcgl_ariadne_node_frame)
set_tests_properties(cvcgl_ariadne_node_frame PROPERTIES TIMEOUT 900)

# Ariadne §5.4 repeat: on a scene node: copies made and taken as the count (a number, a key, a
# read-lane expression) changes, with RealizedScene's lists kept in step. Part 2 runs a document in
# AriRuntime and skips without an ImGui overlay unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_repeat test/cvcgl_ariadne_repeat.cpp)
  target_link_libraries(cvcgl_ariadne_repeat PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_repeat COMMAND cvcgl_ariadne_repeat)
endif()

# A node's use: of a prototypes: entry, realized with no window: each instance its own node tree
# at its own transform, every mesh part read once for all instances (in the scene, repeat: copies
# and a scenes: entry) and drawn from one set of VTK arrays, an arg in a source read per instance.
add_executable(cvcgl_ariadne_prototypes test/cvcgl_ariadne_prototypes.cpp)
target_link_libraries(cvcgl_ariadne_prototypes PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_prototypes COMMAND cvcgl_ariadne_prototypes)

# A scene's animations: played with no window on a fixed clock step: the start pose at realize, a
# once animation's keyframes and its end, a loop's colour and state track, a paused pingpong played
# by its key and moving every repeat: copy's child, a script's seek, pause, play and speed, and a
# paused scene clock.
add_executable(cvcgl_ariadne_animation test/cvcgl_ariadne_animation.cpp)
target_link_libraries(cvcgl_ariadne_animation PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_animation COMMAND cvcgl_ariadne_animation)

# A model's own clip in an animation ({ node, clip }): a skinned glTF bar posed by realize_scene and
# tick_scene with no window, its fit: kept, a missing clip and a node with no model refused.
add_executable(cvcgl_ariadne_clip test/cvcgl_ariadne_clip.cpp)
target_link_libraries(cvcgl_ariadne_clip PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_clip COMMAND cvcgl_ariadne_clip)

# H1 slice 6: the conference room in 3D (room scene realize + avatar markers + key -> intent).
add_executable(cvcgl_room_view test/cvcgl_room_view.cpp)
target_link_libraries(cvcgl_room_view PRIVATE cvcGL)
add_test(NAME cvcgl_room_view COMMAND cvcgl_room_view)

# OW7f: walking without a relay -- the user a participant of the world's local holon, through
# AriRuntime (local_user.h): walks on W, followed by the camera, swims out of their depth.
add_executable(cvcgl_local_user test/cvcgl_local_user.cpp)
target_link_libraries(cvcgl_local_user PRIVATE cvcGL)
add_test(NAME cvcgl_local_user COMMAND cvcgl_local_user)
# The lake section runs a water node for 93 frames: three FFT cascades a frame (19 passes over
# 1536x256 atlases) and its draw. On macOS CI the renderer is Apple's software one, on the CPU,
# where that is 1.4-4.5 s a frame: the test took 284 s in Debug, 244 s of it the lake and 27 s of
# that its first frame (CI run of 2026-12-06), against about 22 s on Linux. Its wake, which nothing
# enters, renders nothing (EWave's still window); before that the test took 488 s in Release and
# timed out in Debug. A Debug or PR ctest gives a test 300 s (ci.yml), so like cvcgl_ewave it gets
# its own budget with headroom, and only a real hang fails.
set_tests_properties(cvcgl_local_user PROPERTIES TIMEOUT 900)

# OW7g: every world a drawn host draws in a local holon of its own -- the main scene's, a scenes:
# entry's, a mounted document's -- on the frame's thread and on threads of their own.
add_executable(cvcgl_scene_holons test/cvcgl_scene_holons.cpp)
target_link_libraries(cvcgl_scene_holons PRIVATE cvcGL)
add_test(NAME cvcgl_scene_holons COMMAND cvcgl_scene_holons)

# AriRuntime switching documents (arigl's gallery): each load clears the last one's scene.
add_executable(cvcgl_ari_switch test/cvcgl_ari_switch.cpp)
target_link_libraries(cvcgl_ari_switch PRIVATE cvcGL)
add_test(NAME cvcgl_ari_switch COMMAND cvcgl_ari_switch)

# arigl snapshot --mp4 / --seconds (record_frames): a falling ball recorded 1 s at 10 fps, the
# video decoded back and the scene clock and the body checked. Skips without a video encoder.
add_executable(cvcgl_ari_record test/cvcgl_ari_record.cpp)
target_link_libraries(cvcgl_ari_record PRIVATE cvcGL)
add_test(NAME cvcgl_ari_record COMMAND cvcgl_ari_record)
set_tests_properties(cvcgl_ari_record PROPERTIES SKIP_REGULAR_EXPRESSION "cvcgl_ari_record: SKIP")

# The terminal extension (TerminalScene, roadmap §16.6): a scene rendered offscreen becomes the
# terminal backend's background under the widgets, and a background drag turns the camera.
add_executable(cvcgl_terminal_scene test/cvcgl_terminal_scene.cpp)
target_link_libraries(cvcgl_terminal_scene PRIVATE cvcGL)
add_test(NAME cvcgl_terminal_scene COMMAND cvcgl_terminal_scene)

# ImGuiBackend's table-column persistence (tree.<id>.columns, §11.4) on a bare ImGui context: a
# resizable table seeds its widths from state and reports them back. No window, no GL.
add_executable(cvcgl_imgui_table_columns test/cvcgl_imgui_table_columns.cpp)
target_link_libraries(cvcgl_imgui_table_columns PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_table_columns COMMAND cvcgl_imgui_table_columns)
# A slider in a grid cell holds a steady width, even in an auto-width column (the conference
# roster's volume slider). No window, no GL.
add_executable(cvcgl_imgui_grid_slider test/cvcgl_imgui_grid_slider.cpp)
target_link_libraries(cvcgl_imgui_grid_slider PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_grid_slider COMMAND cvcgl_imgui_grid_slider)
# A window closed with its X comes back from the built-in Windows menu (§5.9), clicked through
# ImGui's own input, and takes a place among the others again. No window, no GL.
add_executable(cvcgl_imgui_windows_menu test/cvcgl_imgui_windows_menu.cpp)
target_link_libraries(cvcgl_imgui_windows_menu PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_windows_menu COMMAND cvcgl_imgui_windows_menu)
# request.open (docs/roadmap/ARIADNE_SHELL.md 4.12): an application already open comes to the
# front when another asks for it, and behind the opening sheet it is raised without the keys,
# clicked through ImGui's own input. No window, no GL.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_imgui_app_open_front test/cvcgl_imgui_app_open_front.cpp)
  target_link_libraries(cvcgl_imgui_app_open_front PRIVATE cvcGL)
  add_test(NAME cvcgl_imgui_app_open_front COMMAND cvcgl_imgui_app_open_front)
endif()
# Applications in processes of their own (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2): the one asked for
# first, whose process answers last, opens behind the others, its scene's window too, and leaves
# them the keyboard. No window, no GL; ari-sandbox-test holds that process for it.
if(TARGET ari-sandbox-test)
  add_executable(cvcgl_imgui_own_process_order test/cvcgl_imgui_own_process_order.cpp)
  target_link_libraries(cvcgl_imgui_own_process_order PRIVATE cvcGL)
  add_dependencies(cvcgl_imgui_own_process_order ari-sandbox-test)
  add_test(NAME cvcgl_imgui_own_process_order COMMAND cvcgl_imgui_own_process_order)
endif()
# A radio stacks its options and a radio_row lines them up; a click through ImGui's own input
# stores the option (or its mapped value) and runs the on:. No window, no GL.
# ImGuiBackend's tab bar and list (Kind::Tabs, Kind::List) through ImGui's own mouse input, on a
# bare context (no GL).
add_executable(cvcgl_imgui_tabs_list test/cvcgl_imgui_tabs_list.cpp)
target_link_libraries(cvcgl_imgui_tabs_list PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_tabs_list COMMAND cvcgl_imgui_tabs_list)
# ImGuiBackend's table (Kind::Table): its header row of TableHeaders, a click on one sorting (and
# toggling), every row in the one table, through ImGui's own mouse input on a bare context (no GL).
add_executable(cvcgl_imgui_table test/cvcgl_imgui_table.cpp)
target_link_libraries(cvcgl_imgui_table PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_table COMMAND cvcgl_imgui_table)
# ... a table whose columns and cells are from state (columns: {bind}, cells: {bind}): its headers
# and cells, a header's sort, and another set of columns drawn as a new ImGui table at its own
# widths, not the widths ImGui kept for the set before. Bare context (no GL).
add_executable(cvcgl_imgui_table_from_state test/cvcgl_imgui_table_from_state.cpp)
target_link_libraries(cvcgl_imgui_table_from_state PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_table_from_state COMMAND cvcgl_imgui_table_from_state)
# SDK-7: a table's selectable rows (a click, Ctrl, a double-click, a row's button keeping its
# click, a row's menu) and the tree (its arrow, a click, a double-click, a node's menu), through
# ImGui's own mouse input on a bare context (no GL).
add_executable(cvcgl_imgui_tree_table test/cvcgl_imgui_tree_table.cpp)
target_link_libraries(cvcgl_imgui_tree_table PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_tree_table COMMAND cvcgl_imgui_tree_table)
add_executable(cvcgl_imgui_radio test/cvcgl_imgui_radio.cpp)
target_link_libraries(cvcgl_imgui_radio PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_radio COMMAND cvcgl_imgui_radio)
# A group with on_click is one item (§5.19): a tap on its text is the group's, on its button the
# button's, and a press that drags is nobody's; on_hover / on_hover_end follow the pointer. Clicked
# through ImGui's own input. No window, no GL.
add_executable(cvcgl_imgui_group_click test/cvcgl_imgui_group_click.cpp)
target_link_libraries(cvcgl_imgui_group_click PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_group_click COMMAND cvcgl_imgui_group_click)
# A document's context_menu: (§5.30): a right-click opens the innermost menu under the pointer (a
# group's, else its window's, else the document's over no window), a right-drag none, a long press
# on a touch screen, the Menu key at the pointer; over a text the text's own Copy comes first; an
# item runs with the menu's event. Clicked through ImGui's own input. No window, no GL.
add_executable(cvcgl_imgui_document_menu test/cvcgl_imgui_document_menu.cpp)
target_link_libraries(cvcgl_imgui_document_menu PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_document_menu COMMAND cvcgl_imgui_document_menu)
# A text: with runs: (§5.20): it wraps at its size:, a tap on a link runs on_link (not the card's
# on_click around it), a tap on its plain text is the card's, a press that drags is nobody's, and
# Tab then Enter activates the link. Clicked through ImGui's own input. No window, no GL.
add_executable(cvcgl_imgui_rich_text test/cvcgl_imgui_rich_text.cpp)
target_link_libraries(cvcgl_imgui_rich_text PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_rich_text COMMAND cvcgl_imgui_rich_text)
# A picture with fullscreen: true (§5.13): a tap asks the host's handler for the window's
# fullscreen and shows the picture alone, as wide as the view; Esc puts both back. No window, no GL.
add_executable(cvcgl_imgui_fullscreen test/cvcgl_imgui_fullscreen.cpp)
target_link_libraries(cvcgl_imgui_fullscreen PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_fullscreen COMMAND cvcgl_imgui_fullscreen)
# A window's maximize button (§5.9): a tap on the square in its title bar fills it to the view and
# another puts it back; tree.<id>.maximized follows and drives it. No window, no GL.
add_executable(cvcgl_imgui_maximize test/cvcgl_imgui_maximize.cpp)
target_link_libraries(cvcgl_imgui_maximize PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_maximize COMMAND cvcgl_imgui_maximize)
# Tooltips (§10.2): a long one wraps to fit the viewport and stays inside it, by each corner and
# edge of the screen and when it is taller than the screen; a short one is as it was; a font: draws
# in its face (copies of the bundled font under faces' names) and at its size. No window, no GL.
add_executable(cvcgl_imgui_tooltip test/cvcgl_imgui_tooltip.cpp)
target_link_libraries(cvcgl_imgui_tooltip PRIVATE cvcGL)
target_compile_definitions(cvcgl_imgui_tooltip PRIVATE
  CVC_UI_FONTS_SRC="${CMAKE_CURRENT_SOURCE_DIR}/fonts")
add_test(NAME cvcgl_imgui_tooltip COMMAND cvcgl_imgui_tooltip)
# The main window's canvas's tooltip (§8.4): over a shape and no window, the canvas: widget's,
# for the document's own canvas and an application's in front; over a window, none; a map's font:
# in its face (copies of the bundled font under faces' names) and at its size. No GL.
add_executable(cvcgl_imgui_main_canvas_tooltip test/cvcgl_imgui_main_canvas_tooltip.cpp)
target_link_libraries(cvcgl_imgui_main_canvas_tooltip PRIVATE cvcGL)
target_compile_definitions(cvcgl_imgui_main_canvas_tooltip PRIVATE
  CVC_UI_FONTS_SRC="${CMAKE_CURRENT_SOURCE_DIR}/fonts")
add_test(NAME cvcgl_imgui_main_canvas_tooltip COMMAND cvcgl_imgui_main_canvas_tooltip)
# A picture's badge: (§5.11): the picture dimmed and the text centred on it, on the window's draw
# list, so a tap on the label is the picture's click. No window, no GL.
add_executable(cvcgl_imgui_badge test/cvcgl_imgui_badge.cpp)
target_link_libraries(cvcgl_imgui_badge PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_badge COMMAND cvcgl_imgui_badge)
# Scrolling with a finger (TouchScroll): a drag scrolls the window under it and a fling glides
# against ui.scroll_friction, while sliders, fields being edited and title bars keep their drags.
# Touches fed through ImGui's own input. No window, no GL.
add_executable(cvcgl_imgui_touch_scroll test/cvcgl_imgui_touch_scroll.cpp)
target_link_libraries(cvcgl_imgui_touch_scroll PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_touch_scroll COMMAND cvcgl_imgui_touch_scroll)
# Pictures by URI (§5.11): an image: widget's file:// picture reaches ImGuiBackend as an RGBA
# raster fitted to its box, with placeholders before and on failure. No window, no GL.
add_executable(cvcgl_imgui_media test/cvcgl_imgui_media.cpp)
target_link_libraries(cvcgl_imgui_media PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_media COMMAND cvcgl_imgui_media)
# A spinner's arc turns with the frame clock and comes round after a second; disabled, it stands
# still; visible_when hides it. No window, no GL.
add_executable(cvcgl_imgui_spinner test/cvcgl_imgui_spinner.cpp)
target_link_libraries(cvcgl_imgui_spinner PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_spinner COMMAND cvcgl_imgui_spinner)
# ImGuiBackend's chart: the canvas as the last item, a legend click hiding a series, the hover
# crosshair, and a pick (a bare ImGui context, no GL).
add_executable(cvcgl_imgui_chart test/cvcgl_imgui_chart.cpp)
target_link_libraries(cvcgl_imgui_chart PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_chart COMMAND cvcgl_imgui_chart)
# The heatmap on ImGuiBackend's canvas (the core's, CV8b), by its pixels (its draw data rasterized
# in the test): the ramp's colours, a mark's corner, the hover tooltip and the picked cell's
# outline (a bare ImGui context, no GL).
add_executable(cvcgl_imgui_heatmap test/cvcgl_imgui_heatmap.cpp)
target_link_libraries(cvcgl_imgui_heatmap PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_heatmap COMMAND cvcgl_imgui_heatmap)
# ImGuiBackend's canvas, by its pixels (its draw data rasterized in the test, pictures sampled as
# the renderer's sampler callbacks say): each kind of shape, a gradient's ends, a hairline at two
# scales, a turned text, sampling per picture, a click naming a shape, the draw calls a run of one
# picture and a sprite batch take, and a canvas past 65,535 vertices drawn whole by a renderer with
# no base vertex once ImGuiVtxSplit has split it (a bare ImGui context, no GL).
add_executable(cvcgl_imgui_canvas test/cvcgl_imgui_canvas.cpp)
target_link_libraries(cvcgl_imgui_canvas PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_canvas COMMAND cvcgl_imgui_canvas)
# ImGuiBackend's settings editor: a slider dragged writes its key, a reset puts its default back,
# and a text field applies on Enter only (a bare ImGui context, no GL).
add_executable(cvcgl_imgui_settings test/cvcgl_imgui_settings.cpp)
target_link_libraries(cvcgl_imgui_settings PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_settings COMMAND cvcgl_imgui_settings)
# The overlay's fonts: DejaVu Sans Mono's symbols under the UI font, and Twemoji's colour emoji
# where ImGui has 32-bit characters and FreeType (the cvcpkg imgui 1.92.9+cvc.4); the UI font's
# bold and italic faces found beside it (from copies of the bundled font). No window, no GL.
add_executable(cvcgl_imgui_fonts test/cvcgl_imgui_fonts.cpp)
target_link_libraries(cvcgl_imgui_fonts PRIVATE cvcGL)
target_compile_definitions(cvcgl_imgui_fonts PRIVATE
  CVC_UI_FONTS_SRC="${CMAKE_CURRENT_SOURCE_DIR}/fonts")
if(CVC_IMGUI_FREETYPE)
  target_compile_definitions(cvcgl_imgui_fonts PRIVATE CVC_IMGUI_FREETYPE)
endif()
add_test(NAME cvcgl_imgui_fonts COMMAND cvcgl_imgui_fonts)
# text_view and message_input (§5.15) driven by synthesized keys and the wheel: Enter sends and keeps
# the focus, Shift+Enter adds a line, the log's top asks for older lines and lines added above keep
# it in place. No window, no GL.
add_executable(cvcgl_imgui_chat_widgets test/cvcgl_imgui_chat_widgets.cpp)
target_link_libraries(cvcgl_imgui_chat_widgets PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_chat_widgets COMMAND cvcgl_imgui_chat_widgets)
# §5.10 Enter (and keypad Enter) in a form's field presses its default button; a message field
# keeps its own Enter. No window, no GL.
add_executable(cvcgl_imgui_default_button test/cvcgl_imgui_default_button.cpp)
target_link_libraries(cvcgl_imgui_default_button PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_default_button COMMAND cvcgl_imgui_default_button)
# The context menus (§5.28): Cut, Copy, Paste and Select all on a field, Copy and Select text... on
# a text, Copy line on a text view, a notification's whole message, a touch screen's long press.
# ImGui's own clipboard; no window, no GL.
add_executable(cvcgl_imgui_context_menu test/cvcgl_imgui_context_menu.cpp)
target_link_libraries(cvcgl_imgui_context_menu PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_context_menu COMMAND cvcgl_imgui_context_menu)
# Windows move by their title bar (ImGuiOverlay, cvc::gl::ui::DragWindowAnywhere, `drag_anywhere:`),
# and a drag over an Ariadne text, rich text or text view selects a part of it for Ctrl+C and the
# context menu's Copy (docs/ARIADNE.md §5.9, §5.28).
add_executable(cvcgl_imgui_text_select test/cvcgl_imgui_text_select.cpp)
target_link_libraries(cvcgl_imgui_text_select PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_text_select COMMAND cvcgl_imgui_text_select)
# The keys ImGuiOverlay hands ImGui under both of VTK's names for them: X11's (its own windows)
# and a browser's (KeyboardEvent.key: Enter, Backspace, ArrowLeft). No window, no GL.
add_executable(cvcgl_imgui_key_names test/cvcgl_imgui_key_names.cpp)
target_link_libraries(cvcgl_imgui_key_names PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_key_names COMMAND cvcgl_imgui_key_names)
# ImGuiOverlay's keys from VTK's own window, with ImGui's Mac behaviours forced on and off: the
# control flag (Cmd or Ctrl in VTK's Cocoa view) undoes and selects all in a field. No window, no
# GL: the overlay never renders and the test runs ImGui's frames itself.
add_executable(cvcgl_imgui_overlay_keys test/cvcgl_imgui_overlay_keys.cpp)
target_link_libraries(cvcgl_imgui_overlay_keys PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_overlay_keys COMMAND cvcgl_imgui_overlay_keys)

# The tf_editor transfer-function widget (the core's, drawn on ImGuiBackend::canvas, CV8c) on a bare
# ImGui context, driven by synthesized mouse input: drags, adds, deletes, the zoom strip, the
# context menu, commits.
add_executable(cvcgl_tf_editor test/cvcgl_tf_editor.cpp)
target_link_libraries(cvcgl_tf_editor PRIVATE cvcGL)
add_test(NAME cvcgl_tf_editor COMMAND cvcgl_tf_editor)

# The scene transfer-function bindings (tf_binding): a node's <id>.transfer_function model lowered
# into volren / volslice / VolumeNode / fe_lab keys, its range and overlays published.
add_executable(cvcgl_tf_binding test/cvcgl_tf_binding.cpp)
target_link_libraries(cvcgl_tf_binding PRIVATE cvcGL)
add_test(NAME cvcgl_tf_binding COMMAND cvcgl_tf_binding)
# RUN_SERIAL: it bounds how long one cooperative scheduler pump takes, which parallel ctest
# jobs preempting the thread would stretch.
set_tests_properties(cvcgl_tf_binding PROPERTIES RUN_SERIAL TRUE)

# fe_lab's interval mesher (mesh.region: interval): the shell between two isovalues of a ball SDF,
# its two boundary sheets and FEM solves, and the node's interval props and status.
add_executable(cvcgl_fe_interval test/cvcgl_fe_interval.cpp)
target_link_libraries(cvcgl_fe_interval PRIVATE cvcGL)
add_test(NAME cvcgl_fe_interval COMMAND cvcgl_fe_interval)
# mesh_lab's skeleton request (VOLROVER-LIBRARY-PORTS-ROADMAP.md P2): its keys, children, view
# tags, data channel, stop, bad values and two apps; headless. The second entry runs it the way
# single-threaded wasm runs it (cooperative slices on the scheduler thread), where it also bounds
# the frames the run spans (RUN_SERIAL: parallel ctest jobs preempting the thread would stretch
# them).
add_executable(cvcgl_mesh_skeleton test/cvcgl_mesh_skeleton.cpp)
target_link_libraries(cvcgl_mesh_skeleton PRIVATE cvcGL)
# Its molecule case reads PDB entry 1GRL from the source tree.
target_compile_definitions(cvcgl_mesh_skeleton PRIVATE CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_test(NAME cvcgl_mesh_skeleton COMMAND cvcgl_mesh_skeleton)
add_test(NAME cvcgl_mesh_skeleton_cooperative COMMAND cvcgl_mesh_skeleton)
set_tests_properties(cvcgl_mesh_skeleton_cooperative PROPERTIES
                     ENVIRONMENT CVC_SLICED_THREADING=cooperative RUN_SERIAL TRUE)
# mesh_lab's pocket_tunnel and secondary_structures requests (VOLROVER-TEXMOL-APPS-ROADMAP.md T5b):
# their keys, children, view tags, data channel, one request at a time, stop, bad values, a new mesh
# and two apps; headless. The meshes come from tools/volrover-goldens' committed inputs.
add_executable(cvcgl_mesh_features test/cvcgl_mesh_features.cpp)
target_link_libraries(cvcgl_mesh_features PRIVATE cvcGL)
target_compile_definitions(cvcgl_mesh_features PRIVATE CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_test(NAME cvcgl_mesh_features COMMAND cvcgl_mesh_features)
# mesh_lab's and fe_lab's dataset source (source: { data }, { state }, { node, key }) followed on the
# state tree: the wait, a new mesh or volume, a file in its place, what they refuse, the results on
# the data channel, two apps; headless.
add_executable(cvcgl_lab_datasets test/cvcgl_lab_datasets.cpp)
target_link_libraries(cvcgl_lab_datasets PRIVATE cvcGL)
add_test(NAME cvcgl_lab_datasets COMMAND cvcgl_lab_datasets)
# The `molecule` node type (cvc/gl/ariadne/molecule_nodes.h): 1GRL from the source tree followed on
# the state tree, its view built as a sliced job (and again cooperatively, as single-threaded wasm
# runs it), picks, two apps; then impostor and tessellated spheres drawn offscreen (skipped where
# nothing rasterises), so it renders and stays among the GL tests.
add_executable(cvcgl_molecule test/cvcgl_molecule.cpp)
target_link_libraries(cvcgl_molecule PRIVATE cvcGL)
target_compile_definitions(cvcgl_molecule PRIVATE CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_test(NAME cvcgl_molecule COMMAND cvcgl_molecule)
add_test(NAME cvcgl_molecule_cooperative COMMAND cvcgl_molecule)
set_tests_properties(cvcgl_molecule_cooperative PROPERTIES
                     ENVIRONMENT CVC_SLICED_THREADING=cooperative)
# Picking a molecule node in an `input: pick` viewport: its impostor spheres met exactly, the atom
# in SceneViews::pick, the view's pick key and the node's on_pick:. Renders offscreen.
add_executable(cvcgl_molecule_pick test/cvcgl_molecule_pick.cpp)
target_link_libraries(cvcgl_molecule_pick PRIVATE cvcGL)
add_test(NAME cvcgl_molecule_pick COMMAND cvcgl_molecule_pick)
# ImGuiBackend's window sizing and placement on a bare ImGui context: a window with no size fits
# its widgets, windows with no pos stack instead of overlapping (until the user moves one), and a
# sized window scrolls both ways. No window, no GL.
add_executable(cvcgl_imgui_window_fit test/cvcgl_imgui_window_fit.cpp)
target_link_libraries(cvcgl_imgui_window_fit PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_window_fit COMMAND cvcgl_imgui_window_fit)
# ImGuiBackend's tables that fill their window (fill:), and a window that fits its content resized
# by its corner: its columns share the window's width, its rows run to the window's bottom, and
# the rows that fit are written. No window, no GL.
add_executable(cvcgl_imgui_table_fill test/cvcgl_imgui_table_fill.cpp)
target_link_libraries(cvcgl_imgui_table_fill PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_table_fill COMMAND cvcgl_imgui_table_fill)
# The Processes window (components/dev/processes.ari, from the source tree) under ImGui: one
# type: table filling a sized window, a Kill a row, the rest counted on its last line; a header's
# click sorts, a row's click selects, a row's Kill kills. No window, no GL.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_imgui_processes test/cvcgl_imgui_processes.cpp)
  target_link_libraries(cvcgl_imgui_processes PRIVATE cvcGL)
  add_test(NAME cvcgl_imgui_processes COMMAND cvcgl_imgui_processes)
endif()
# ImGuiBackend at a phone's UI size: a document's px scale with the UI (its windows, columns and
# persisted geometry), and a window laid out for a laptop opens inside a phone's view. No window,
# no GL.
add_executable(cvcgl_imgui_ui_size test/cvcgl_imgui_ui_size.cpp)
target_link_libraries(cvcgl_imgui_ui_size PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_ui_size COMMAND cvcgl_imgui_ui_size)
# The overlay's panels start hidden on a phone's view and open on a laptop's browser canvas,
# offscreen windows of each size and pixel ratio.
add_executable(cvcgl_imgui_panels_start test/cvcgl_imgui_panels_start.cpp)
target_link_libraries(cvcgl_imgui_panels_start PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_panels_start COMMAND cvcgl_imgui_panels_start)
# ImGuiBackend when the view gets smaller after its windows opened: a window that showed in full
# moves back in, one the user left partly outside stays. No window, no GL.
add_executable(cvcgl_imgui_view_shrink test/cvcgl_imgui_view_shrink.cpp)
target_link_libraries(cvcgl_imgui_view_shrink PRIVATE cvcGL)
add_test(NAME cvcgl_imgui_view_shrink COMMAND cvcgl_imgui_view_shrink)

# Golden images of the Ariadne ImGui/VTK backend (roadmap §16.6 phase 1): each .ari in
# test/golden runs through AriRuntime + ImGuiBackend offscreen and its frame is compared with the
# PNG of the same name (made under Mesa llvmpipe, compared within a tolerance measured across
# rasterizers). A mismatch leaves <name>.actual.png + <name>.diff.png in ari_golden/ here;
# CVC_UPDATE_GOLDEN=1 rewrites the goldens. Adding one: docs/ARIADNE.md, "Golden-image tests".
# Skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ari_golden test/cvcgl_ari_golden.cpp)
  target_link_libraries(cvcgl_ari_golden PRIVATE cvcGL)
  add_test(NAME cvcgl_ari_golden
           COMMAND cvcgl_ari_golden ${CMAKE_CURRENT_SOURCE_DIR}/test/golden
                   ${CMAKE_CURRENT_BINARY_DIR}/ari_golden)
  # Every golden document rendered and compared in one process: 142-150 s in a Linux Debug job
  # (Xvfb, llvmpipe) on 2026-12-02, and more as goldens are added. On a runner about twice as
  # slow (cvcgl_ariadne_views 65 s instead of 30-34 s, cvcgl_volren_node 1028 s instead of
  # 346-362 s) it ran past ctest's 300 s on all three tries (#1623's and #1501's package-linux /
  # libcvc-debug jobs, 2026-12-02). Its own budget, as cvcgl_ariadne_volume_restyle's, so only a
  # real hang fails.
  set_tests_properties(cvcgl_ari_golden PROPERTIES TIMEOUT 1200)
  # scene_windows_own and main_view_own run their applications in ari-sandbox (SH17d-8).
  if(TARGET ari-sandbox)
    add_dependencies(cvcgl_ari_golden ari-sandbox)
  endif()
endif()

# The nicotina golden's picture (docs/roadmap/ARIADNE_SHELL.md 4.12, SH15): the real shell, offscreen
# with ImGui, opens the signed archive a fixture feed links to when the test clicks the link; the
# archive comes over https from a localhost server with a certificate the test makes, and the opened
# application's scene window is compared with test/golden/shell_remote.png (a mismatch leaves its
# .actual and .diff PNGs in ari_golden/ beside cvcgl_ari_golden's). The fixtures are
# shell_remote_golden's (src/cvc/tests/shell_remote_fixture.h), which checks the rest of the list
# GL-free. The server is OpenSSL's; without libssl it skips.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_shell_remote_golden test/cvcgl_shell_remote_golden.cpp)
  target_link_libraries(cvcgl_shell_remote_golden PRIVATE cvcGL)
  target_include_directories(cvcgl_shell_remote_golden
                             PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cvc/tests)
  find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
  if(TARGET OpenSSL::SSL)
    target_link_libraries(cvcgl_shell_remote_golden PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(cvcgl_shell_remote_golden PRIVATE CVC_SH15_HAVE_TLS=1)
  endif()
  add_test(NAME cvcgl_shell_remote_golden
           COMMAND cvcgl_shell_remote_golden ${CMAKE_CURRENT_SOURCE_DIR}/test/golden
                   ${CMAKE_CURRENT_BINARY_DIR}/ari_golden)
  # Its application runs in ari-sandbox where the platform confines it (SH17g).
  if(TARGET ari-sandbox)
    add_dependencies(cvcgl_shell_remote_golden ari-sandbox)
  endif()
endif()

# Ariadne `viewport` widgets and node `tags:` (scene_views.h): each widget's mirror viewport, the
# props a view's show: / hide: leave out, its pixels, and its hiding with its window. Offscreen;
# skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_views test/cvcgl_ariadne_views.cpp)
  target_link_libraries(cvcgl_ariadne_views PRIVATE cvcGL)
  if(CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY)
    target_compile_definitions(cvcgl_ariadne_views PRIVATE
                                                   CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY=1)
  endif()
  add_test(NAME cvcgl_ariadne_views COMMAND cvcgl_ariadne_views)
endif()

# Restyling volumes in views (ARIADNE_SHELL.md SH5): a viewport override's transfer_function, color
# and opacity on `type: volume`, volslice and volren nodes, the main view unchanged, one upload of a
# restyled `type: volume` node (with cvcpkg's VTK 9.5.0+cvc.8), a bound transfer function, and a
# volslice sample shader lit by a view's own camera. Offscreen; skips where nothing rasterises unless
# CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_volume_restyle test/cvcgl_ariadne_volume_restyle.cpp)
  target_link_libraries(cvcgl_ariadne_volume_restyle PRIVATE cvcGL)
  if(CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY)
    target_compile_definitions(cvcgl_ariadne_volume_restyle PRIVATE
                               CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY=1)
  endif()
  add_test(NAME cvcgl_ariadne_volume_restyle COMMAND cvcgl_ariadne_volume_restyle)
  # Two documents' volren raycasts settled frame by frame in six renderers: 4 s on a GPU, 45-81 s
  # in a Linux Release job (Xvfb, llvmpipe), 159-186 s in a Linux Debug job and 275-296 s in a
  # macOS Debug one (CI runs of 2026-11-29 and -30). On a slower runner's Linux Debug job (where
  # cvcgl_ariadne_views ran 58-68 s instead of 31-37 s and cvcgl_volren_node 870-999 s instead of
  # 347-426 s) it ran past ctest's 300 s on all three attempts, cut off later in the test the
  # faster the runner: a budget, not a hang. Its own, as cvcgl_ariadne_realize's, so only a real
  # hang fails.
  set_tests_properties(cvcgl_ariadne_volume_restyle PROPERTIES TIMEOUT 1200)
endif()

# A `viewport` widget's view drawn into a texture and shown as an image in its window (§5.18): a
# window in front covers it, its window in front of another shows it, its first frame is drawn, a
# clipped and a scrolled view show the matching part of the same picture, picks land through the
# scroll. Offscreen; skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_view_stacking test/cvcgl_ariadne_view_stacking.cpp)
  target_link_libraries(cvcgl_ariadne_view_stacking PRIVATE cvcGL)
  if(CVC_VTK_HAS_LIGHTING_UNIFORMS_EVERY_RENDER) # its lights check holds only then
    target_compile_definitions(cvcgl_ariadne_view_stacking
                               PRIVATE CVC_VTK_HAS_LIGHTING_UNIFORMS_EVERY_RENDER=1)
  endif()
  add_test(NAME cvcgl_ariadne_view_stacking COMMAND cvcgl_ariadne_view_stacking)
  # A viewport's fill: (docs/ARIADNE.md 5.18): views stacked in a grid's column share the window's
  # height (fill: 50%, then fill: true) and follow it as it is resized, with no scroll; a share
  # alone; a window that fits its content keeps a filling view at its px size.
  add_executable(cvcgl_ariadne_viewport_fill test/cvcgl_ariadne_viewport_fill.cpp)
  target_link_libraries(cvcgl_ariadne_viewport_fill PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_viewport_fill COMMAND cvcgl_ariadne_viewport_fill)
  # Scenes of mounted documents (docs/roadmap/ARIADNE_SHELL.md 4.3, 4.4): each mount's scene apart
  # at its sub-prefix, its binds there, its scene window and a further view of it, its world on a
  # clock of its own (its rate or the shell's), held in the background while its window is closed.
  add_executable(cvcgl_ariadne_mount_scenes test/cvcgl_ariadne_mount_scenes.cpp)
  target_link_libraries(cvcgl_ariadne_mount_scenes PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_mount_scenes COMMAND cvcgl_ariadne_mount_scenes)
  # The shell in place of arigl's gallery (docs/roadmap/ARIADNE_SHELL.md SH10): components/shell.ari
  # on three example documents, each opened from the Apps menu through ImGui's input, one closed
  # from its own menu and opened again.
  add_executable(cvcgl_ariadne_shell_apps test/cvcgl_ariadne_shell_apps.cpp)
  target_link_libraries(cvcgl_ariadne_shell_apps PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_shell_apps COMMAND cvcgl_ariadne_shell_apps)
  # An application's scene in the main view (docs/roadmap/ARIADNE_SHELL.md 4.4, SH6): its own
  # viewport into the window's frame, its camera kept and steered by the main view, its world kept;
  # promotion sends the other back to its window; given back, the document's main view returns.
  add_executable(cvcgl_ariadne_main_view test/cvcgl_ariadne_main_view.cpp)
  target_link_libraries(cvcgl_ariadne_main_view PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_main_view COMMAND cvcgl_ariadne_main_view)
  # A gamepad as state (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.4): SDL's virtual gamepad through
  # SdlGamepad and AriRuntime::set_gamepad to ariadne.input.pad. Exits 77 (skipped) without SDL,
  # or with a gamepad plugged in.
  add_executable(cvcgl_ariadne_gamepad test/cvcgl_ariadne_gamepad.cpp)
  target_link_libraries(cvcgl_ariadne_gamepad PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_gamepad COMMAND cvcgl_ariadne_gamepad)
  set_tests_properties(cvcgl_ariadne_gamepad PROPERTIES SKIP_RETURN_CODE 77)
  # Not a test: what a frame of a document costs offscreen, CPU and GPU, run by hand
  # (cvcgl_ari_frame_bench doc.ari ...).
  add_executable(cvcgl_ari_frame_bench test/cvcgl_ari_frame_bench.cpp)
  target_link_libraries(cvcgl_ari_frame_bench PRIVATE cvcGL)
endif()

# The main window behind every window (docs/roadmap/ARIADNE_SHELL.md 4.14): a colour, a gradient at
# three angles, a picture in each fit and a video's frame in the window's pixels, the main view not
# drawn under them and drawn again for the scene. Offscreen; skips where nothing rasterises unless
# CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_main_window test/cvcgl_ariadne_main_window.cpp)
  target_link_libraries(cvcgl_ariadne_main_window PRIVATE cvcGL)
  # local_http_server.h: a picture by a link on the host's network
  target_include_directories(cvcgl_ariadne_main_window
                             PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../cvc/tests)
  add_test(NAME cvcgl_ariadne_main_window COMMAND cvcgl_ariadne_main_window)
endif()

# Computed colours (docs/ARIADNE.md §5.26) in ImGui's pixels: grid cells filled from a palette in
# state, a text red past a threshold, a coloured button and radio. Offscreen; skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_imgui_colors test/cvcgl_imgui_colors.cpp)
  target_link_libraries(cvcgl_imgui_colors PRIVATE cvcGL)
  add_test(NAME cvcgl_imgui_colors COMMAND cvcgl_imgui_colors)
endif()

# A look as ImGui draws it (docs/roadmap/ARIADNE_THEMES.md 5.2, TH3): a row for every ImGuiCol_,
# `default` as ImGui's own style, the premade themes' text on ImGui's fills, a theme's imgui: table
# and metrics, the page's variables; then, offscreen, a look's pixels, its sizes at UI size 2 and a
# scale leaf. The built-in themes are read from the source tree. The offscreen half skips where
# nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_imgui_ui_theme test/cvcgl_imgui_ui_theme.cpp)
  target_link_libraries(cvcgl_imgui_ui_theme PRIVATE cvcGL)
  target_compile_definitions(cvcgl_imgui_ui_theme
                             PRIVATE CVCGL_UI_THEME_ARIADNE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
  add_test(NAME cvcgl_imgui_ui_theme COMMAND cvcgl_imgui_ui_theme)
endif()

# Click-to-world picking in a viewport: an `input: pick` view's left button picks what it draws,
# writes where it landed under its `pick:` key and raises `on_pick:`. Offscreen; skips where
# nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_pick test/cvcgl_ariadne_pick.cpp)
  target_link_libraries(cvcgl_ariadne_pick PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_pick COMMAND cvcgl_ariadne_pick)
endif()

# material: { pbr: } and the scene's environment: through AriRuntime (the main view and a
# viewport's mirror lit by the environment, an emissive node's glow) and realize_scene alone (the
# default environment, environment: false). Offscreen; the runtime half skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_pbr test/cvcgl_ariadne_pbr.cpp)
  target_link_libraries(cvcgl_ariadne_pbr PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_pbr COMMAND cvcgl_ariadne_pbr)
endif()

# A node's own on_pick: (its nearest ancestor's when it has none) run by a press that lands on it,
# and by that press's drags and release wherever they land, in the document's scope, beside the
# view's own. Offscreen; skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_node_pick test/cvcgl_ariadne_node_pick.cpp)
  target_link_libraries(cvcgl_ariadne_node_pick PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_node_pick COMMAND cvcgl_ariadne_node_pick)
endif()

# Authored viewpoints: a scene camera's position:, target:, fov:, near:, far: and orthographic:
# with height:, on the main view (a `cameras:` entry named main), a named camera and a viewport's
# own. Offscreen; skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_viewpoints test/cvcgl_ariadne_viewpoints.cpp)
  target_link_libraries(cvcgl_ariadne_viewpoints PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_viewpoints COMMAND cvcgl_ariadne_viewpoints)
endif()

# A viewport in mode: slice: its axis bound to a key, the other axes' volume_slice nodes left out,
# picks that name the voxel and its value, the wheel zooming about the pointer. Offscreen; skips
# where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_slice_view test/cvcgl_ariadne_slice_view.cpp)
  target_link_libraries(cvcgl_ariadne_slice_view PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_slice_view COMMAND cvcgl_ariadne_slice_view)
endif()

# The volume_slice node (VolumeSliceNode.h): its keys, region reads, pickRay, and (offscreen) its
# voxels' colours and an overlay drawn on top of it. The rendered part skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1.
add_executable(cvcgl_volume_slice test/cvcgl_volume_slice.cpp)
target_link_libraries(cvcgl_volume_slice PRIVATE cvcGL)
add_test(NAME cvcgl_volume_slice COMMAND cvcgl_volume_slice)

# The volume_grid node (VolumeGridNode.h, volume_grid_nodes.h), headless: its keys and planes, picks
# written as a slice view writes them (marks, a rubber band, a drag, navigate), its requests, rows,
# data channel and sessions, and two grids in one document sharing nothing (T6, T13).
add_executable(cvcgl_volume_grid test/cvcgl_volume_grid.cpp)
target_link_libraries(cvcgl_volume_grid PRIVATE cvcGL)
add_test(NAME cvcgl_volume_grid COMMAND cvcgl_volume_grid)

# The volume_grid node's Segmentation tab (VolumeGridSegmentation.h, roadmap P9): seeds by scripted
# picks, `segment` run as a sliced task (the scheduler pumped as a host does), its result on the
# data channel, the labels on the planes and the class surfaces in 3D, stop, a new volume, two apps;
# and (offscreen, skipped where nothing rasterises unless CVC_REQUIRE_RENDER=1) the labels drawn.
# Once more cooperatively, as single-threaded wasm runs it: the labels so far draw while it marches.
add_executable(cvcgl_volume_grid_segment test/cvcgl_volume_grid_segment.cpp)
target_link_libraries(cvcgl_volume_grid_segment PRIVATE cvcGL)
add_test(NAME cvcgl_volume_grid_segment COMMAND cvcgl_volume_grid_segment)
add_test(NAME cvcgl_volume_grid_segment_cooperative COMMAND cvcgl_volume_grid_segment)
set_tests_properties(cvcgl_volume_grid_segment_cooperative PROPERTIES
                     ENVIRONMENT CVC_SLICED_THREADING=cooperative)

# The volume_grid node's contours (VolumeGridContours.h, roadmap P10), headless: picks under the
# contours tool draw, close, move and select curves; requests; object rows; the contours on the
# data channel (followed by a contour_lab); tile as a sliced task into a surface per object, stop
# and auto_tile; the session; two grids sharing nothing (T6, T13).
add_executable(cvcgl_volume_grid_contours test/cvcgl_volume_grid_contours.cpp)
target_link_libraries(cvcgl_volume_grid_contours PRIVATE cvcGL)
add_test(NAME cvcgl_volume_grid_contours COMMAND cvcgl_volume_grid_contours)

# One volume on the state tree shown by a volren, a volume_grid and volume_slices (node_data.h,
# docs/roadmap/DATA_FROM_STATE_TREE.md D1), headless: one pointer, followed when a new volume is
# written or the dataset reloads; the volren's transfer function seeded on its first volume; two
# apps sharing nothing.
add_executable(cvcgl_shared_volume test/cvcgl_shared_volume.cpp)
target_link_libraries(cvcgl_shared_volume PRIVATE cvcGL)
add_test(NAME cvcgl_shared_volume COMMAND cvcgl_shared_volume)

# The shared-volume demo (examples/ariadne/documents/volume_shared.ari) through AriRuntime: the main
# scene's volren and a volume_grid show one volume; Filter > Smooth (volume.filter-start, then
# data-put) and Original (data-reload) are followed by both. Offscreen; skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_shared_volume test/cvcgl_ariadne_shared_volume.cpp)
  target_link_libraries(cvcgl_ariadne_shared_volume PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_shared_volume COMMAND cvcgl_ariadne_shared_volume)
endif()

# The volume_render node (VolumeRenderNode.h, volume_render_nodes.h) and the volume_grid's 3D volume
# (grid.display.render): the renderer (VTK's mapper, volren, volslice, none) switched by its key,
# one transfer-function model bound to whichever draws, the volume followed at its source's key
# (state, data, another node's), two apps (T6); offscreen, each renderer draws the volume (skips
# where nothing rasterises unless CVC_REQUIRE_RENDER=1).
add_executable(cvcgl_volume_render test/cvcgl_volume_render.cpp)
target_link_libraries(cvcgl_volume_render PRIVATE cvcGL)
add_test(NAME cvcgl_volume_render COMMAND cvcgl_volume_render)

# The volume_grid component over two grids in one document (switch and quad layouts), through
# AriRuntime and the mouse: the views follow grid.view, the pointer fills the probe, clicks mark and
# unmark, a drag selects, and each grid's views edit that grid alone. Offscreen; skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_volume_grid test/cvcgl_ariadne_volume_grid.cpp)
  target_link_libraries(cvcgl_ariadne_volume_grid PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_volume_grid COMMAND cvcgl_ariadne_volume_grid)
endif()

# The contour_lab node (contour_lab_nodes.h, roadmap P4): a contour stack from a file, another
# node or a state key, its rows and keys, and the tiler run as a sliced task (tile, untick, stop),
# its surfaces on the data channel; two apps. Headless.
add_executable(cvcgl_contour_lab test/cvcgl_contour_lab.cpp)
target_link_libraries(cvcgl_contour_lab PRIVATE cvcGL)
add_test(NAME cvcgl_contour_lab COMMAND cvcgl_contour_lab)

# A document's assets (read once, shared buffers) and its scenes: of their own (each a SceneGraph
# with its own viewport, mirrored by the viewports that name it), and main_view: show. Offscreen;
# the AriRuntime part skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_scenes test/cvcgl_ariadne_scenes.cpp)
  target_link_libraries(cvcgl_ariadne_scenes PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_scenes COMMAND cvcgl_ariadne_scenes)
endif()

# Ariadne physics: / body: (WORLD-GEOMETRY-ROADMAP.md, G5): a spec's crate lands where the
# heightfield node draws the ground. Headless; the dynamics need Jolt.
add_executable(cvcgl_ariadne_physics test/cvcgl_ariadne_physics.cpp)
target_link_libraries(cvcgl_ariadne_physics PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_physics COMMAND cvcgl_ariadne_physics)

# The Ariadne runtime frame's cost (GlSceneAdapter's sync_visibility + tick_scene) on a scene shaped
# like demo3-ari: 12 pose vehicles, their ribbons, links and bound visible:s. Headless; it prints a
# BENCH line and checks what the frame publishes. The dynamics need Jolt.
add_executable(cvcgl_ariadne_frame test/cvcgl_ariadne_frame.cpp)
target_link_libraries(cvcgl_ariadne_frame PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_frame COMMAND cvcgl_ariadne_frame)

# Scene node labels (scene_labels.h, LabelLayer.h): label: from a document, drawn for real -- the
# fade and cull rule, the text over its backdrop and edge, depth order, bound text, scale and
# focus, views, and entity_labels: on a world entity.
# Desktop GL (an offscreen render), like the streaming tests.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_ariadne_labels test/cvcgl_ariadne_labels.cpp)
  target_link_libraries(cvcgl_ariadne_labels PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_labels COMMAND cvcgl_ariadne_labels)
endif()

# Ariadne data in the scene (docs/roadmap/ARIADNE_DATA_ROADMAP.md): a source: { data } node draws its
# dataset once it loads, and again when the dataset is replaced. Headless.
add_executable(cvcgl_ariadne_data test/cvcgl_ariadne_data.cpp)
target_link_libraries(cvcgl_ariadne_data PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_data COMMAND cvcgl_ariadne_data)

# A world vehicle's parted look (vehicle_view.h; docs/ARIADNE.md, "A model in parts"): a chassis,
# a wheel and a rig, each wheel posed from its vehicle's speed and steer, headless; then the pixels
# of a wheel's spin and steer, offscreen.
add_executable(cvcgl_ariadne_wheeled_look test/cvcgl_ariadne_wheeled_look.cpp)
target_link_libraries(cvcgl_ariadne_wheeled_look PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_wheeled_look COMMAND cvcgl_ariadne_wheeled_look)

# material: { opacity } on Ariadne scene nodes (docs/ARIADNE.md §5.4): literal and bound, on a mesh,
# a LOD ladder's rungs and a data node's drawing, and the see-through pixels in the main view.
add_executable(cvcgl_ariadne_opacity test/cvcgl_ariadne_opacity.cpp)
target_link_libraries(cvcgl_ariadne_opacity PRIVATE cvcGL)
add_test(NAME cvcgl_ariadne_opacity COMMAND cvcgl_ariadne_opacity)

# Every cvcGL setting must be IN the state tree and bound BOTH ways. This caught
# cvc::state::SEPARATOR initialising to "" outside libcvc, which had been
# silently flattening every state_object key in cvcGL — so it stays a gate.
add_executable(cvcgl_state_binding test/cvcgl_state_binding.cpp)
target_link_libraries(cvcgl_state_binding PRIVATE cvcGL)
add_test(NAME cvcgl_state_binding COMMAND cvcgl_state_binding)

# Adding a shadow-casting light between frames used to index past the end of the
# baker's cached shadow-map vector and dereference garbage — which is why raising
# the wash-light count died while lowering it was fine. Renders for real, so it
# needs a working GL driver (CI supplies Mesa llvmpipe).
add_executable(cvcgl_shadow_caster_growth test/cvcgl_shadow_caster_growth.cpp)
target_link_libraries(cvcgl_shadow_caster_growth PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_caster_growth COMMAND cvcgl_shadow_caster_growth)

# GraphicsNode::setCastsShadow: a non-caster is left out of the shadow maps AND
# out of the re-bake decision -- moving or restyling one never bakes, while a
# caster, a light, or a node joining/leaving the casters still does. Checks the
# picture too (a non-caster throws no shadow). Renders; skips without GL.
add_executable(cvcgl_shadow_casters test/cvcgl_shadow_casters.cpp)
target_link_libraries(cvcgl_shadow_casters PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_casters COMMAND cvcgl_shadow_casters)

# SceneGraph::setShadowStaticCache: while only some casters move, a bake draws just those over a
# copy of the static casters' maps. A scene with the cache and one without, the same changes to
# both every frame: the same pictures byte for byte (a moving caster's shadow in the frame it
# moved, a building's shadow on it), and which bakes were whole. Renders; skips without GL.
add_executable(cvcgl_shadow_static_cache test/cvcgl_shadow_static_cache.cpp)
target_link_libraries(cvcgl_shadow_static_cache PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_static_cache COMMAND cvcgl_shadow_static_cache)

# Between bakes (an update interval over 1) a caster that moved is shaded as it stood at the last
# bake: lowered or tilted, its sunlit top is as bright as under fresh maps, and the props that did
# not move draw the same. Before, it shadowed itself where it had moved behind its baked surface,
# and a bobbing body flashed at the bake cadence. Renders; skips without GL.
add_executable(cvcgl_shadow_bake_pose test/cvcgl_shadow_bake_pose.cpp)
target_link_libraries(cvcgl_shadow_bake_pose PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_bake_pose COMMAND cvcgl_shadow_bake_pose)

# Under shadows each caster is drawn by the bake and by the shadow pass, and VTK rebuilt its shader
# at every switch; LowMemoryPolyDataMapper now keeps one per pass set. Pins no shader builds while
# a caster moves (two a caster a frame without), and frames identical to pass programs off --
# across a change of casting light, a shader-changing property and shadows off and on. The
# low-memory mapper forced, as on WebGL. And that a bake checks its framebuffer's status once per
# light's map, not every bake (counted at the driver, so desktop GL only). Renders; skips without
# GL.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_shadow_pass_programs test/cvcgl_shadow_pass_programs.cpp
                                            test/gl_call_counter.cpp)
  target_link_libraries(cvcgl_shadow_pass_programs PRIVATE cvcGL)
  add_test(NAME cvcgl_shadow_pass_programs COMMAND cvcgl_shadow_pass_programs)
endif()

# A low sun's shadows at a city's scale (a 3 km ground, the key 2.2 stage radii out, as cvcdbg's
# demo3 lights Austin): a building's and a 2 m vehicle's shadows read on the ground. Renders;
# skips without GL.
add_executable(cvcgl_city_sun_shadows test/cvcgl_city_sun_shadows.cpp)
target_link_libraries(cvcgl_city_sun_shadows PRIVATE cvcGL)
add_test(NAME cvcgl_city_sun_shadows COMMAND cvcgl_city_sun_shadows)

# A focus that follows a moving camera moves no shadow: each light's map keeps VTK's view and
# only its window moves onto the focus, by whole texels, at a size from a fixed ladder. Renders;
# skips without GL.
add_executable(cvcgl_shadow_focus_stable test/cvcgl_shadow_focus_stable.cpp)
target_link_libraries(cvcgl_shadow_focus_stable PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_focus_stable COMMAND cvcgl_shadow_focus_stable)

# A receiver crossing a shadow's edge shades continuously: each of the lookup's 16 taps blends its
# 2x2 texels, so no step of a receiver moving a thirty-second of a texel moves the shade by half a
# tap (one NEAREST texel a tap stepped it a sixteenth at a time). Renders; skips without GL.
add_executable(cvcgl_shadow_pcf_continuous test/cvcgl_shadow_pcf_continuous.cpp)
target_link_libraries(cvcgl_shadow_pcf_continuous PRIVATE cvcGL)
add_test(NAME cvcgl_shadow_pcf_continuous COMMAND cvcgl_shadow_pcf_continuous)

# SceneGraph::setShadowSupersampling: a vtkSSAAPass put around the shadow chain's camera pass and
# taken off in place (same chain and baker, the frame back as it was), through its setter,
# cvc::state and CVCGL_SSAA; edges anti-aliased under it; softness still reaching the lookup; no
# GL objects left behind; and a renderer off the window's origin drawn in its own rectangle.
# Renders; skips without GL. Desktop GL only (the GL counter swaps glad pointers).
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_shadow_supersample test/cvcgl_shadow_supersample.cpp
                                          test/gl_call_counter.cpp)
  target_link_libraries(cvcgl_shadow_supersample PRIVATE cvcGL)
  add_test(NAME cvcgl_shadow_supersample COMMAND cvcgl_shadow_supersample)
endif()

# Changing the shadow interval or resolution used to rebuild the whole pass chain
# (the state echo re-ran setShadowsEnabled(true)), dropping the old baker with its
# FBO and shadow maps still allocated; switching shadows off dropped it the same
# way. Pins in-place updates, maps re-made at a new resolution, and no VTK leak
# report and no growth in live GL objects (counted at the driver, so desktop GL
# only). Renders; skips without GL.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_shadow_pass_reuse test/cvcgl_shadow_pass_reuse.cpp
                                         test/gl_call_counter.cpp)
  target_link_libraries(cvcgl_shadow_pass_reuse PRIVATE cvcGL)
  add_test(NAME cvcgl_shadow_pass_reuse COMMAND cvcgl_shadow_pass_reuse)
endif()

# The rig used to advertise "2 shadow casters" while VTK baked seven: fill and
# wash were Spots with cones under 90, which LightCreatesShadow accepts. Pins the
# advertised count to the real one, and pins which roles may cast.
add_executable(cvcgl_stage_caster_truth test/cvcgl_stage_caster_truth.cpp)
target_link_libraries(cvcgl_stage_caster_truth PRIVATE cvcGL)
add_test(NAME cvcgl_stage_caster_truth COMMAND cvcgl_stage_caster_truth)

# Multi-field StageLighting setters (setStage/setKey/setWash/applyPreset) must keep
# EVERY field: the rig's own change callback re-reads all fields from state, so
# writing them one at a time with it live kept only the first. Headless.
add_executable(cvcgl_stage_setters test/cvcgl_stage_setters.cpp)
target_link_libraries(cvcgl_stage_setters PRIVATE cvcGL)
add_test(NAME cvcgl_stage_setters COMMAND cvcgl_stage_setters)

# ViewportManager composites N Viewports (each its own vtkRenderer + camera +
# scene) as SetViewport/SetLayer regions in ONE vtkRenderWindow (one GL context —
# mandatory under WASM). Pins the picture-in-picture path the SceneRenderer test
# documents as unsolvable there: a primary full-screen view + an inset over a
# SECOND scene both composite in one window (both rects draw non-empty), and a
# second viewport over an already-attached scene is a LOUD error, not a silently
# blanked first view. Renders for real, so it needs a working GL driver (CI
# supplies Mesa llvmpipe).
add_executable(cvcgl_viewport test/cvcgl_viewport.cpp)
target_link_libraries(cvcgl_viewport PRIVATE cvcGL)
add_test(NAME cvcgl_viewport COMMAND cvcgl_viewport)

# ViewportManager input router: routes one window's interactor events to the
# right viewport's CameraController (viewport-under-cursor for mouse/wheel, latch
# a drag to its origin viewport, keyboard to the active viewport). The routing
# DECISION and DISPATCH are public interactor-free methods, so this drives them
# with synthetic display coordinates offscreen — no live interactor — and reads
# each viewport's vtkCamera to confirm the effect. Renders for real, so it needs
# a working GL driver (CI supplies Mesa llvmpipe).
add_executable(cvcgl_viewport_input test/cvcgl_viewport_input.cpp)
target_link_libraries(cvcgl_viewport_input PRIVATE cvcGL)
add_test(NAME cvcgl_viewport_input COMMAND cvcgl_viewport_input)

# Viewport::setRefreshHz: a throttled inset draws its scene at most hz times a second and shows its
# last pixels in between, byte for byte, with and without a multisampled window; a move, being
# shown again, invalidate() and the time passing draw it, and a mirror is re-synced only when it
# draws. Offscreen; skips where nothing rasterises unless CVC_REQUIRE_RENDER=1.
add_executable(cvcgl_viewport_refresh test/cvcgl_viewport_refresh.cpp)
target_link_libraries(cvcgl_viewport_refresh PRIVATE cvcGL)
add_test(NAME cvcgl_viewport_refresh COMMAND cvcgl_viewport_refresh)

# Streaming geometry (StreamingGeometryNode / RibbonNode / DrapedLinkNode over the
# two streaming VTK mappers). Uploads are counted twice: by the node's own
# streamStats() and at the driver, by test/gl_upload_counter.cpp, which swaps
# VTK's glad function pointers for counting wrappers. Both mapper families run
# natively (the low-memory one forced), and the GLES texture-emulation upload is
# checked against a real 2-D texture. Renders for real; skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1.
#   cvcgl_streaming_geometry: coalesced events, mapper choice, the GLES row-span
#     upload, height-field sampling, partial uploads / draw ranges / uniforms,
#     capacity overflow, off-thread writes, ribbon growth.
#   cvcgl_streaming_overlays: track append, spine replan + visible range, draped
#     link, pixel parity against the equivalent wholesale GeometryNode, and all of
#     it under vtkShadowMapPass (one upload per frame, not per pass).
#   cvcgl_streaming_races: interleavings forced at chosen lock acquisitions (an
#     interposed pthread_mutex_lock, so Linux only): a producer posting while the
#     owner destroys the scene, and the draped link's bounds derive/commit races.
# Desktop GL only: gl_upload_counter.cpp swaps glad function pointers and the
# texture read-back uses glGetTexImage, neither of which exists on GLES/WebGL2
# (the wasm VTK includes <GLES3/gl3.h>, not glad).
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_streaming_geometry test/cvcgl_streaming_geometry.cpp
                                          test/gl_upload_counter.cpp)
  target_link_libraries(cvcgl_streaming_geometry PRIVATE cvcGL)
  add_test(NAME cvcgl_streaming_geometry COMMAND cvcgl_streaming_geometry)
  # Live textures (ARIADNE.md 5.4): a raster stream on a node's texture, uploaded a rectangle at a
  # time, counted at the driver.
  add_executable(cvcgl_live_texture test/cvcgl_live_texture.cpp test/gl_upload_counter.cpp)
  target_link_libraries(cvcgl_live_texture PRIVATE cvcGL)
  add_test(NAME cvcgl_live_texture COMMAND cvcgl_live_texture)
  add_executable(cvcgl_streaming_overlays test/cvcgl_streaming_overlays.cpp
                                          test/gl_upload_counter.cpp)
  target_link_libraries(cvcgl_streaming_overlays PRIVATE cvcGL)
  add_test(NAME cvcgl_streaming_overlays COMMAND cvcgl_streaming_overlays)
  # type: ribbon / type: draped_link from a document (ribbon_nodes.h): appends that upload the
  # new point alone, windows and links moved with no upload, value colours, pixels.
  add_executable(cvcgl_ariadne_ribbons test/cvcgl_ariadne_ribbons.cpp test/gl_upload_counter.cpp)
  target_link_libraries(cvcgl_ariadne_ribbons PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_ribbons COMMAND cvcgl_ariadne_ribbons)
  # type: nav_swarm / swarm_layer (swarm_nodes.h): a swarm on the synthetic city, every layer drawn,
  # the vehicles streamed, the model's LOD rungs, the follow node and the layers' keys.
  add_executable(cvcgl_ariadne_swarm test/cvcgl_ariadne_swarm.cpp)
  target_link_libraries(cvcgl_ariadne_swarm PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_swarm COMMAND cvcgl_ariadne_swarm)
  # The entity view (entity_view.h, FL2): a world's vehicles at scale, the nearest promoted to nodes,
  # an entity_layer of one fleet, the world on a local holon's worker, a relay's entities on a client.
  add_executable(cvcgl_ariadne_entities test/cvcgl_ariadne_entities.cpp)
  target_link_libraries(cvcgl_ariadne_entities PRIVATE cvcGL)
  add_test(NAME cvcgl_ariadne_entities COMMAND cvcgl_ariadne_entities)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(cvcgl_streaming_races test/cvcgl_streaming_races.cpp)
    target_link_libraries(cvcgl_streaming_races PRIVATE cvcGL ${CMAKE_DL_LIBS})
    add_test(NAME cvcgl_streaming_races COMMAND cvcgl_streaming_races)
  endif()
endif()

# GraphicsNode::setClipChildren: the six box planes face INTO the parent's box
# (checked without GL), and children fully inside / straddling / fully outside
# it render drawn / cut at the face / clipped -- unclipped first, after clipping
# is switched off again, and with the parent rotated and moved. Both mapper
# families, the low-memory one forced (VTK's has no clipping planes, so only
# "not wrongly clipped" is checked there). Renders for real; skips the render
# part where nothing rasterises unless CVC_REQUIRE_RENDER=1. Desktop GL only:
# on GLES/WebGL2 VTK's factory hands out the low-memory mapper for both.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_clip_children test/cvcgl_clip_children.cpp)
  target_link_libraries(cvcgl_clip_children PRIVATE cvcGL)
  add_test(NAME cvcgl_clip_children COMMAND cvcgl_clip_children)
endif()

# GraphicsNode::setClipPlanes: per-node half-spaces in the local frame, clipping
# the node and everything below it. Without GL: nearest-first accumulation down
# the tree, the per-renderer cap (6 poly-data / 8 volume + volren / 0 low-memory
# or prop-less), planes moving in place with their owner, children added and
# removed, the "clip_planes" state key, a VolRenNode's quad never clipped.
# Rendered: x >= 0 on a geometry quad, a VolumeNode, a VolSliceNode and a
# VolRenNode. Skips the render part where nothing rasterises unless
# CVC_REQUIRE_RENDER=1. Desktop GL only, like cvcgl_clip_children.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_clip_planes test/cvcgl_clip_planes.cpp)
  target_link_libraries(cvcgl_clip_planes PRIVATE cvcGL)
  add_test(NAME cvcgl_clip_planes COMMAND cvcgl_clip_planes)
endif()

# LowMemoryPolyDataMapper (the GLES3/WebGL2 mapper with empty cell types and the
# per-draw shader-cache lookup taken out of its draw), forced on natively. Records
# an ordered trace of every GL call at the driver -- entry point, bound program /
# texture unit, argument bytes, uniform values (test/gl_call_counter.cpp swaps
# VTK's glad function pointers) -- and asserts the VTK 9.5.0 replica's trace
# equals the stock draw's exactly and Fast's equals it with the empty cell-type
# blocks removed wherever removing them leaves every draw call's uniform state
# unchanged (derived by replaying the trace's glUniform* calls, not from the
# mapper's own decision) and that Fast's draw calls see that state; compares
# RGBA frames byte for byte -- shadows on and off, bake and steady frames, every
# representation / scalar / edge / line kind, the hardware selector, released
# resources, a re-opened window, the offset / picking / vertex-visibility guards,
# and shader replacements made after the first draw. This is the gate for any
# libcvc-deps VTK recipe change. Renders for real; skips where nothing
# rasterises unless CVC_REQUIRE_RENDER=1. CVCGL_LOWMEM_REPORT=1 prints per-draw
# breakdowns; CVCGL_LOWMEM_DUMP=<dir> writes the traces of a failing comparison.
# Desktop GL only: the wasm VTK calls GLES directly, not through glad.
#
# cvcgl_lowmem_bench (not a test) prints GL calls (counted pass) and draw-stage /
# frame CPU (timed pass, no GL wrappers) per frame and per draw, Stock vs Fast,
# for a city of single-colour box nodes on a textured ground with overlays,
# shadows on and off.
if(NOT EMSCRIPTEN)
  add_executable(cvcgl_lowmem_fastdraw test/cvcgl_lowmem_fastdraw.cpp test/gl_call_counter.cpp)
  target_link_libraries(cvcgl_lowmem_fastdraw PRIVATE cvcGL)
  add_test(NAME cvcgl_lowmem_fastdraw COMMAND cvcgl_lowmem_fastdraw)
  add_executable(cvcgl_lowmem_bench test/cvcgl_lowmem_bench.cpp test/gl_call_counter.cpp)
  target_link_libraries(cvcgl_lowmem_bench PRIVATE cvcGL)
endif()

# SdlInput: SDL3 event -> normalized cvc::gl::InputEvent translation (the §4.6 input seam's SDL
# source). Pushes synthetic SDL key/mouse events onto the queue and verifies poll() returns them.
# Headless (the SDL EVENTS subsystem needs no window). SKIPs (rc 0) in a build without SDL.
add_executable(cvcgl_sdl_input test/cvcgl_sdl_input.cpp)
target_link_libraries(cvcgl_sdl_input PRIVATE cvcGL)
add_test(NAME cvcgl_sdl_input COMMAND cvcgl_sdl_input)

# cvcGL's onscreen window on SDL3 (SdlWindow.h), on a real window: pushed SDL events reach VTK's
# interactor as VTK events (keysyms, CharEvent, clicks y up) and SdlInput in SDL's names; a resize
# sets VTK's size; VTK timers tick; two windows each get their own events; $CVCGL_SDL_WINDOW=0
# falls back to VTK's window (whose keys SdlInput reads, checked on Windows). Without SDL, or where
# SDL opens no window, it exits 77, which ctest reports as skipped (so a lane that should exercise
# the window cannot pass it silently).
add_executable(cvcgl_sdl_attach test/cvcgl_sdl_attach.cpp)
target_link_libraries(cvcgl_sdl_attach PRIVATE cvcGL)
add_test(NAME cvcgl_sdl_attach COMMAND cvcgl_sdl_attach)
set_tests_properties(cvcgl_sdl_attach PROPERTIES SKIP_RETURN_CODE 77)
# The camera on SDL's events, as arigl drives it: Tab, held W, the mouse, the wheel's glide.
add_executable(cvcgl_camera_sdl_fly test/cvcgl_camera_sdl_fly.cpp)
target_link_libraries(cvcgl_camera_sdl_fly PRIVATE cvcGL)
add_test(NAME cvcgl_camera_sdl_fly COMMAND cvcgl_camera_sdl_fly)
set_tests_properties(cvcgl_camera_sdl_fly PROPERTIES SKIP_RETURN_CODE 77)

# ── JavaScript tests (node) ──
# The browser-side pieces cvcgl_wasm_app() links into a wasm app are plain JS, tested under node
# against mock WebGL contexts -- no browser and no wasm build needed. node must come from the
# Emscripten SDK (the cvcpkg emsdk bundle ships it), never from PATH (hermetic toolchain): under
# emcmake that is CMAKE_CROSSCOMPILING_EMULATOR; otherwise $CVC_EMSDK_DIR/node/*/bin or the fleet's
# /opt/cvc-wasm/emsdk, searched with NO_DEFAULT_PATH (or -DCVCGL_EMSDK_NODE=<node> by hand). No
# emsdk node: the tests are not registered here, and CI runs them in its own job instead
# (src/cvcGL/wasm/run-js-tests.sh, cvcgl-wasm-js in ci.yml).
if(EMSCRIPTEN AND CMAKE_CROSSCOMPILING_EMULATOR)
  set(_cvcgl_node ${CMAKE_CROSSCOMPILING_EMULATOR})
else()
  # A different CVC_EMSDK_DIR than the cached node was found under: look again (a node given
  # with -D on the first configure is kept).
  if(NOT DEFINED _CVCGL_EMSDK_NODE_FROM)
    set(_CVCGL_EMSDK_NODE_FROM "$ENV{CVC_EMSDK_DIR}" CACHE INTERNAL
        "CVC_EMSDK_DIR that CVCGL_EMSDK_NODE was looked up under")
  elseif(DEFINED ENV{CVC_EMSDK_DIR} AND NOT "$ENV{CVC_EMSDK_DIR}" STREQUAL
                                        "${_CVCGL_EMSDK_NODE_FROM}")
    unset(CVCGL_EMSDK_NODE CACHE)
    set(_CVCGL_EMSDK_NODE_FROM "$ENV{CVC_EMSDK_DIR}" CACHE INTERNAL
        "CVC_EMSDK_DIR that CVCGL_EMSDK_NODE was looked up under")
  endif()
  file(GLOB _cvcgl_node_hints LIST_DIRECTORIES true "$ENV{CVC_EMSDK_DIR}/node/*/bin"
       "/opt/cvc-wasm/emsdk/node/*/bin")
  find_program(CVCGL_EMSDK_NODE NAMES node HINTS ${_cvcgl_node_hints} NO_DEFAULT_PATH
               DOC "the Emscripten SDK's node, for cvcGL's JS tests (never a PATH node)")
  set(_cvcgl_node ${CVCGL_EMSDK_NODE})
endif()
if(_cvcgl_node)
  # webgl_state_shadow.js (the state shim): fuzzed against a mock WebGL with real GL/WebGL
  # semantics, plus its mode precedence (URL > page > build > on).
  add_test(NAME cvcgl_webgl_state_shadow
           COMMAND ${_cvcgl_node} ${CMAKE_CURRENT_SOURCE_DIR}/test/webgl_state_shadow_test.js
                   ${CMAKE_CURRENT_SOURCE_DIR}/wasm/webgl_state_shadow.js)
  # glsync.js (wasm/devtools, the Firefox WebGL sync census dev tool): its flush model, frame
  # clocks and URL handling, against a mock WebGL2 + fake rAF.
  add_test(NAME cvcgl_glsync
           COMMAND ${_cvcgl_node} ${CMAKE_CURRENT_SOURCE_DIR}/wasm/devtools/tests/test_glsync.js)
  set_tests_properties(cvcgl_webgl_state_shadow cvcgl_glsync PROPERTIES LABELS js)
else()
  message(STATUS "cvcGL: no Emscripten SDK node (CVC_EMSDK_DIR, /opt/cvc-wasm/emsdk) -- the JS "
                 "tests (cvcgl_webgl_state_shadow, cvcgl_glsync) are NOT registered; "
                 "src/cvcGL/wasm/run-js-tests.sh runs them (CI: the cvcgl-wasm-js job)")
endif()

# ── GL tests: one at a time ──
# Every cvcGL test that renders through a GL context takes the CTest resource
# lock cvcgl_gl_context, so ctest never runs two of them at once; the headless
# tests listed below keep running in parallel. Why: on the macOS runners every
# failed attempt of cvcgl_shadow_casters (4 of 12 seen) ran alongside
# cvcgl_shadow_caster_growth and other GL tests under ctest --parallel, no
# passing attempt overlapped growth, and each retry passed. On every platform,
# on purpose: it costs only wall time (the GL tests run end to end instead of
# overlapped) and takes GL contention out of every run. A test added above is
# locked unless it is listed here as headless.
get_property(_cvcgl_gl_tests DIRECTORY PROPERTY TESTS)
list(REMOVE_ITEM _cvcgl_gl_tests
  cvcgl_tf_editor # a bare ImGui context, no GL
  cvcgl_tf_binding # scene nodes + state only, never renders
  cvcgl_fe_interval # LBIE + cvc::fem + an fe_lab node's state, never renders
  cvcgl_mesh_skeleton cvcgl_mesh_skeleton_cooperative # a mesh_lab node's state, never renders
  cvcgl_mesh_features # a mesh_lab node's state, never renders
  cvcgl_lab_datasets # the lab nodes' datasets on the state tree, never renders
  cvcgl_smoke cvcgl_metadata_mirror cvcgl_volume_range cvcgl_traversal cvcgl_x11_macros
  cvcgl_grid_bounds cvcgl_bounds_walk cvcgl_scene_chrome cvcgl_remove
  cvcgl_teardown cvcgl_light_state_thread cvcgl_unattached_node_thread cvcgl_pose_echo
  cvcgl_physics_scene_binding
  cvcgl_world_geometry_nodes cvcgl_world_models cvcgl_ariadne_physics cvcgl_ariadne_frame
  cvcgl_ariadne_data
  cvcgl_node_outlives_scene cvcgl_tree_version cvcgl_texture cvcgl_texture_zerocopy
  cvcgl_stream_texture cvcgl_state_publisher cvcgl_multi_app cvcgl_nav_stats_publish
  cvcgl_camera cvcgl_track_parity cvcgl_fps_hud cvcgl_stage_setters
  cvcgl_streaming_races cvcgl_sdl_input cvcgl_tet_surface
  cvcgl_webgl_state_shadow cvcgl_glsync
  # Stream channel/widget binding + SDL peripheral I/O: no GL context (the
  # device paths are skipped without CVC_TEST_AUDIO/CAMERA), so they need no
  # serialization and run alongside the GL tests.
  cvcgl_stream_bind cvcgl_stream_view
  cvcgl_camera_source cvcgl_audio_source cvcgl_audio_output)
set_tests_properties(${_cvcgl_gl_tests} PROPERTIES RESOURCE_LOCK cvcgl_gl_context)

# ── GL tests: sync-to-vblank off ──
# NVIDIA's GLX driver throttles buffer swaps of an unmapped (offscreen) window to
# about one per second while sync-to-vblank is on, which turns an offscreen GL
# test into minutes of wall time for seconds of CPU (cvcgl_streaming_overlays:
# 4m15s wall for 1.7 s CPU; 4.7 s with it off). Mesa reads vblank_mode; other
# drivers ignore both. Set on every test here (a headless one ignores it) rather
# than by each test before its first GL context: no test can miss it and no test
# needs setenv. ctest's ENVIRONMENT wins over the caller's, so to time a test
# with vsync on, run its binary directly.
get_property(_cvcgl_tests DIRECTORY PROPERTY TESTS)
set_property(TEST ${_cvcgl_tests} APPEND PROPERTY ENVIRONMENT __GL_SYNC_TO_VBLANK=0 vblank_mode=0)

# ── wasm: every executable here links -sFETCH ──
# A scene's vehicles load a fleet's weights through DataStore (ariadne/data.cpp), which can fetch
# over cvc::net, so an executable that realizes a scene links the Emscripten-fetch backend
# (net/http_client_fetch.cpp), and without -sFETCH=1 its emscripten_fetch* symbols are undefined.
# libcvc leaves the fetch flags to the executable (src/cvc/CMakeLists.txt). These never fetch, so
# -sFETCH alone links them; a blocking send would also need -sASYNCIFY or -pthread. Set on every
# executable defined above, so a new test cannot miss it.
if(EMSCRIPTEN)
  get_property(_cvcgl_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_t IN LISTS _cvcgl_targets)
    get_target_property(_type ${_t} TYPE)
    if(_type STREQUAL "EXECUTABLE")
      target_link_options(${_t} PRIVATE -sFETCH=1)
    endif()
  endforeach()
endif()

# ── examples (opt-in, OFF by default) ──
# Standalone C++ programs that drive cvcGL directly — SceneGraph + SceneRenderer
# (the onscreen "basic window") + CameraController (orbit / Quake-fly / cinematic
# track). What cvcGL-as-a-demo-toolkit is for: quick self-contained scenes that
# scale toward a real-time sim/game loop. Off by default; -DCVC_BUILD_EXAMPLES=ON.
# They live in the repo's top-level examples/ and are added from here, so every way
# of building cvcGL (top-level, pycvc, a standalone src/cvcGL configure) can build them.
option(CVC_BUILD_EXAMPLES "Build the libcvc example programs (examples/)" OFF)
if(CVC_BUILD_EXAMPLES)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../examples"
                   "${CMAKE_CURRENT_BINARY_DIR}/examples")
endif()

# The tests that load documents through AriRuntime: an 8 MB stack on Windows, as the hosts have
# (CMake/CvcHostStack.cmake). Names not built here are skipped.
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcHostStack.cmake")
cvc_document_host_stack(cvcgl_ariadne_realize cvcgl_ari_switch cvcgl_ari_golden cvcgl_ariadne_views
                        cvcgl_local_user cvcgl_scene_holons
                        cvcgl_shell_remote_golden
                        cvcgl_ariadne_volume_restyle
                        cvcgl_ariadne_view_stacking cvcgl_ariadne_viewport_fill
                        cvcgl_ariadne_mount_scenes cvcgl_ari_frame_bench
                        cvcgl_ariadne_shell_apps
                        cvcgl_ariadne_main_window cvcgl_ariadne_main_view
                        cvcgl_ariadne_gamepad
                        cvcgl_ariadne_scenes cvcgl_ariadne_repeat cvcgl_ariadne_animation
                        cvcgl_ariadne_clip
                        cvcgl_ariadne_prototypes cvcgl_ari_record
                        cvcgl_imgui_colors cvcgl_contour_lab cvcgl_ariadne_volume_grid
                        cvcgl_volume_grid cvcgl_volume_grid_contours cvcgl_ariadne_shared_volume
                        cvcgl_molecule_pick)
