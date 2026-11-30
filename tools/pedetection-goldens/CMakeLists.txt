# Legacy PEDetection (Sangmin Park, 2006), built from a transfix/volrover checkout at the pinned sha
# (volrover.sha), for V11a's feasibility run (README.md). Never part of libcvc's build:
# run_pedetection.py configures this directory on its own. PEDetection is UT LGPL-2.1, as libcvc is;
# nothing built here is linked into libcvc. Research code; not for clinical use.
cmake_minimum_required(VERSION 3.16)
project(pedetection_goldens CXX)

set(VOLROVER_DIR "" CACHE PATH "A transfix/volrover checkout at the sha in volrover.sha")
set(_src "${VOLROVER_DIR}/src/PEDetection")
if(NOT EXISTS "${_src}/VesselSeg.cpp" OR NOT EXISTS "${VOLROVER_DIR}/inc/PEDetection/VesselSeg.h")
  message(FATAL_ERROR "VOLROVER_DIR (${VOLROVER_DIR}) is not a volrover checkout with PEDetection")
endif()
# C++14: the legacy code uses `register` and string literals as char*.
set(CMAKE_CXX_STANDARD 14)

# The compiled set of src/PEDetection/CMakeLists.txt, as it is.
set(_files main.cpp Control.cpp GVF.cpp Initialization.cpp EM.cpp Geometric.cpp TFGeneration.cpp
           Evaluation.cpp Stack.cpp PEDetection.cpp MarchingCubes.cpp Skeleton.cpp Thinning.cpp
           FrontPlane.cpp MembraneSeg.cpp Octree.cpp OctreeCell.cpp VesselSeg.cpp
           CriticalPoints.cpp STree.cpp)
set(_sources "")
foreach(_f IN LISTS _files)
  list(APPEND _sources "${_src}/${_f}")
endforeach()

# VesselSeg.cpp, from a copy in the build tree with two patches that change no behaviour, each of
# which must apply. Both are GNU extensions that MSVC rejects:
#   - two empty arrays of radiologist-marked PE spheres (patient 41's and "all other patients'"),
#     which GCC takes as zero-length: each gets one unused element, and its count stays 0;
#   - LastZ_i, a variable-length array of Width*Height ints on the stack in LungBinarySegment2,
#     goes to the heap.
set(_patched_dir "${CMAKE_CURRENT_BINARY_DIR}/patched")
file(MAKE_DIRECTORY "${_patched_dir}")
set(_vs_in "${_src}/VesselSeg.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_vs_in}")
file(READ "${_vs_in}" _text)
function(_pedetection_patch from to)
  string(FIND "${_text}" "${from}" _first)
  string(FIND "${_text}" "${from}" _last REVERSE)
  if(_first EQUAL -1 OR NOT _first EQUAL _last)
    message(FATAL_ERROR "pedetection-goldens: a VesselSeg.cpp patch does not apply: ${from}")
  endif()
  string(REPLACE "${from}" "${to}" _text "${_text}")
  set(_text "${_text}" PARENT_SCOPE)
endfunction()
_pedetection_patch("int	P41_PESpIDs_i[] = {	};" "int	P41_PESpIDs_i[1] = {-1};")
_pedetection_patch("Size_i = sizeof(P41_PESpIDs_i)/sizeof(int);" "Size_i = 0;")
_pedetection_patch("int	PAl_PESpIDs_i[] = {	};" "int	PAl_PESpIDs_i[1] = {-1};")
_pedetection_patch("Size_i = sizeof(PAl_PESpIDs_i)/sizeof(int);" "Size_i = 0;")
_pedetection_patch("int				LastZ_i[WtimesH_mi];" "int				*LastZ_i = new int[WtimesH_mi];")
file(WRITE "${_patched_dir}/VesselSeg.cpp" "${_text}")
list(REMOVE_ITEM _sources "${_vs_in}")
list(APPEND _sources "${_patched_dir}/VesselSeg.cpp")

# Control.cpp, from a copy with one opt-in hook. Unless PEDETECTION_RANGES is set (the driver reads
# it), the code computes what it did. When it is set, VesselExtraction gets those eight material
# ranges instead of the EM clusters at fixed indices, as the 2006 runs set them by hand for each
# patient (the commented calls after this one in Control.cpp). It tests the stages after the
# classification on their own.
set(_ctl_in "${_src}/Control.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ctl_in}")
file(READ "${_ctl_in}" _text)
set(_two_lungs "		printf (\"Two Lungs    : %3d %3d\\n\", (int)RangeMin[1], (int)RangeMax[2]);")
_pedetection_patch("${_two_lungs}"
  "		{ int pedetection_override_ranges(int*); int o_[8]; if (pedetection_override_ranges(o_)) { RangeMin[1]=(T)o_[0]; RangeMax[2]=(T)o_[1]; RangeMin[3]=(T)o_[2]; RangeMax[3]=(T)o_[3]; RangeMin[4]=(T)o_[4]; RangeMax[4]=(T)o_[5]; RangeMin[5]=(T)o_[6]; RangeMax[6]=(T)o_[7]; } }\n${_two_lungs}")
file(WRITE "${_patched_dir}/Control.cpp" "${_text}")
list(REMOVE_ITEM _sources "${_ctl_in}")
list(APPEND _sources "${_patched_dir}/Control.cpp")

add_executable(pedetection_legacy pedetection_driver.cpp ${_sources})
# The shims first, so the pre-standard headers (<map.h>, <iostream.h>, ...) and <VolMagick/...>
# resolve to them (shim/*.h say why).
target_include_directories(pedetection_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim)
if(WIN32)
  # <unistd.h> and <sys/time.h>, which the CRT lacks.
  target_include_directories(pedetection_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim-win32)
  # GVF.cpp and others include <unistd.h> only #ifndef _WIN32 and call open/read/write anyway.
  target_compile_options(pedetection_legacy PRIVATE
                         "/FI${CMAKE_CURRENT_SOURCE_DIR}/shim-win32/unistd.h")
  target_compile_definitions(pedetection_legacy PRIVATE _CRT_SECURE_NO_WARNINGS
                                                        _CRT_NONSTDC_NO_WARNINGS NOMINMAX)
  # The driver's crash report walks the stack with DbgHelp.
  target_link_libraries(pedetection_legacy PRIVATE dbghelp)
endif()
target_include_directories(pedetection_legacy PRIVATE ${VOLROVER_DIR}/inc)
# Legacy code as it is: its warnings off, never -Werror, and no floating-point contraction.
if(MSVC)
  # C4716 (an error by default): PEDetection.cpp's FindBranches and VesselTracking_Auto, two stubs
  # nothing calls, end without returning their double.
  target_compile_options(pedetection_legacy PRIVATE /w /wd4716 /bigobj /fp:precise /permissive)
  # VesselSeg's recursion and its stack arrays; the 2006 runs raised the stack limit too (main.cpp).
  target_link_options(pedetection_legacy PRIVATE /STACK:268435456)
else()
  target_compile_options(pedetection_legacy PRIVATE -w -ffp-contract=off -fpermissive)
endif()
