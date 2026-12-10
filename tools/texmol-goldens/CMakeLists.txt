# TexMol's PDB parser and GOABlur, built from a transfix/TexMol checkout at the pinned sha
# (texmol.sha), to make cvc::mol's T1 goldens (README.md). Never part of libcvc's build:
# make_goldens.py configures this directory on its own. TexMol's libraries are UT LGPL-2.1, as
# libcvc is; nothing built here is linked into libcvc.
cmake_minimum_required(VERSION 3.16)
project(texmol_goldens CXX)

set(TEXMOL_DIR "" CACHE PATH "A transfix/TexMol checkout at the sha in texmol.sha")
if(NOT EXISTS "${TEXMOL_DIR}/src/Blurmaps/GOABlur.cpp" OR
   NOT EXISTS "${TEXMOL_DIR}/src/PDBParser/parserPDBtoGOA.cpp")
  message(FATAL_ERROR "TEXMOL_DIR (${TEXMOL_DIR}) is not a TexMol checkout with PDBParser and "
                      "Blurmaps")
endif()
set(CMAKE_CXX_STANDARD 17)

# getBoundingBox, copied as it is out of BlurMapsDataManager.cpp (the rest of that file needs most of
# TexMol): from its definition to the next one's.
set(_bmdm "${TEXMOL_DIR}/src/Blurmaps/BlurMapsDataManager.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_bmdm}")
file(READ "${_bmdm}" _text)
string(FIND "${_text}" "void BlurMapsDataManager::getBoundingBox(" _from)
string(FIND "${_text}" "SimpleVolumeData* BlurMapsDataManager::getMultiLevelBlurredVolume(" _to)
if(_from LESS 0 OR _to LESS_EQUAL _from)
  message(FATAL_ERROR "getBoundingBox not found in ${_bmdm}: has texmol.sha moved?")
endif()
math(EXPR _len "${_to} - ${_from}")
string(SUBSTRING "${_text}" ${_from} ${_len} _fn)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/get_bounding_box.cpp"
  "// Generated from ${_bmdm}: BlurMapsDataManager::getBoundingBox, as it is.\n"
  "#include <Blurmaps/BlurMapsDataManager.h>\n#include <cmath>\nusing namespace std;\n${_fn}")

file(GLOB _pdbparser "${TEXMOL_DIR}/src/PDBParser/*.cpp")
file(GLOB _usefulmath "${TEXMOL_DIR}/src/UsefulMath/*.cpp")
add_executable(blur_legacy blur_driver.cpp
  ${_pdbparser}
  ${_usefulmath}
  ${TEXMOL_DIR}/src/Utility/utility.cpp
  ${TEXMOL_DIR}/src/ByteOrder/ByteSwapping.cpp
  ${TEXMOL_DIR}/src/ColorManager/Color.cpp
  ${TEXMOL_DIR}/src/ColorManager/ColorGenerator.cpp
  ${TEXMOL_DIR}/src/ColorManager/PastelColorGenerator.cpp
  ${TEXMOL_DIR}/src/SimpleVolumeData/SimpleVolumeData.cpp
  ${TEXMOL_DIR}/src/Blurmaps/GOABlur.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/get_bounding_box.cpp)
# The shim first, so <Blurmaps/BlurMapsDataManager.h> resolves to it.
target_include_directories(blur_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim ${TEXMOL_DIR}/inc)
# Legacy code as it is: its warnings off, never -Werror, and no floating-point contraction, so the
# sums are the ones TexMol's own builds made.
if(WIN32)
  target_compile_definitions(blur_legacy PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
if(MSVC)
  target_compile_options(blur_legacy PRIVATE /w /fp:precise)
else()
  target_compile_options(blur_legacy PRIVATE -w -ffp-contract=off)
endif()

# parser_legacy: TexMol's PDBParser alone, its group tree and torsions written out
# (parser_driver.cpp) for cvc::mol's group tree and torsion parity test.
add_executable(parser_legacy parser_driver.cpp
  ${_pdbparser}
  ${_usefulmath}
  ${TEXMOL_DIR}/src/Utility/utility.cpp
  ${TEXMOL_DIR}/src/ByteOrder/ByteSwapping.cpp
  ${TEXMOL_DIR}/src/ColorManager/Color.cpp
  ${TEXMOL_DIR}/src/ColorManager/ColorGenerator.cpp
  ${TEXMOL_DIR}/src/ColorManager/PastelColorGenerator.cpp
  ${TEXMOL_DIR}/src/SimpleVolumeData/SimpleVolumeData.cpp)
target_include_directories(parser_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim ${TEXMOL_DIR}/inc)
if(WIN32)
  target_compile_definitions(parser_legacy PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
if(MSVC)
  target_compile_options(parser_legacy PRIVATE /w /fp:precise)
else()
  target_compile_options(parser_legacy PRIVATE -w -ffp-contract=off)
endif()

# ses_legacy: SkinRegion2 and SphericalPatch, the solvent-excluded surface's field (cvc::mol::ses's
# A/B). GOABlur.cpp is there for getTime, which SkinRegion2 calls.
add_executable(ses_legacy ses_driver.cpp
  ${_pdbparser}
  ${_usefulmath}
  ${TEXMOL_DIR}/src/Utility/utility.cpp
  ${TEXMOL_DIR}/src/ByteOrder/ByteSwapping.cpp
  ${TEXMOL_DIR}/src/ColorManager/Color.cpp
  ${TEXMOL_DIR}/src/ColorManager/ColorGenerator.cpp
  ${TEXMOL_DIR}/src/ColorManager/PastelColorGenerator.cpp
  ${TEXMOL_DIR}/src/SimpleVolumeData/SimpleVolumeData.cpp
  ${TEXMOL_DIR}/src/Blurmaps/GOABlur.cpp
  ${TEXMOL_DIR}/src/Blurmaps/SkinRegion2.cpp
  ${TEXMOL_DIR}/src/SphericalPatchIntersections/SphericalPatch.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/get_bounding_box.cpp)
target_include_directories(ses_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim ${TEXMOL_DIR}/inc)
if(WIN32)
  target_compile_definitions(ses_legacy PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
if(MSVC)
  target_compile_options(ses_legacy PRIVATE /w /fp:precise)
else()
  target_compile_options(ses_legacy PRIVATE -w -ffp-contract=off)
endif()

# f2d_legacy: GOAFileTypes' PQR reader and F2DGenerator with DPG's point grid, F2Dock's input file
# (cvc::mol::f2d's A/B).
file(GLOB _goafiletypes "${TEXMOL_DIR}/src/GOAFileTypes/*.cpp")
add_executable(f2d_legacy f2d_driver.cpp
  ${_pdbparser}
  ${_usefulmath}
  ${_goafiletypes}
  ${TEXMOL_DIR}/src/Utility/utility.cpp
  ${TEXMOL_DIR}/src/ByteOrder/ByteSwapping.cpp
  ${TEXMOL_DIR}/src/ColorManager/Color.cpp
  ${TEXMOL_DIR}/src/ColorManager/ColorGenerator.cpp
  ${TEXMOL_DIR}/src/ColorManager/PastelColorGenerator.cpp
  ${TEXMOL_DIR}/src/SimpleVolumeData/SimpleVolumeData.cpp
  ${TEXMOL_DIR}/src/Blurmaps/F2dGenerator.cpp
  ${TEXMOL_DIR}/src/DPG/PG.cpp
  ${TEXMOL_DIR}/src/DPG/cuckoo.cc)
target_include_directories(f2d_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim ${TEXMOL_DIR}/inc)
if(WIN32)
  target_compile_definitions(f2d_legacy PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
if(MSVC)
  target_compile_options(f2d_legacy PRIVATE /w /fp:precise)
  # DPG's cuckoo hashing draws its multipliers from rand(): 15 bits with MSVC, 31 with glibc.
  # msvc_rand31.h gives 31 bits (see it).
  set_source_files_properties(${TEXMOL_DIR}/src/DPG/cuckoo.cc PROPERTIES COMPILE_OPTIONS
                              "/FI${CMAKE_CURRENT_SOURCE_DIR}/msvc_rand31.h")
else()
  target_compile_options(f2d_legacy PRIVATE -w -ffp-contract=off)
endif()

# skin_legacy: GOAFileTypes' PQR reader with SkinGenerator (DPG's point grid) and AtomPopulator,
# the skin points (cvc::mol::skin_points' and populate_skin's A/B). skin_rand.h is forced into
# AtomPopulator.cpp so its shuffle draws what the port's does; cuckoo.cc keeps f2d_legacy's
# properties (msvc_rand31.h on MSVC).
add_executable(skin_legacy skin_driver.cpp
  ${_pdbparser}
  ${_usefulmath}
  ${_goafiletypes}
  ${TEXMOL_DIR}/src/Utility/utility.cpp
  ${TEXMOL_DIR}/src/ByteOrder/ByteSwapping.cpp
  ${TEXMOL_DIR}/src/ColorManager/Color.cpp
  ${TEXMOL_DIR}/src/ColorManager/ColorGenerator.cpp
  ${TEXMOL_DIR}/src/ColorManager/PastelColorGenerator.cpp
  ${TEXMOL_DIR}/src/SimpleVolumeData/SimpleVolumeData.cpp
  ${TEXMOL_DIR}/src/Blurmaps/SkinGenerator.cpp
  ${TEXMOL_DIR}/src/Blurmaps/AtomPopulator.cpp
  ${TEXMOL_DIR}/src/DPG/PG.cpp
  ${TEXMOL_DIR}/src/DPG/cuckoo.cc
  ${CMAKE_CURRENT_BINARY_DIR}/get_bounding_box.cpp)
target_include_directories(skin_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim ${TEXMOL_DIR}/inc)
if(WIN32)
  target_compile_definitions(skin_legacy PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
if(MSVC)
  target_compile_options(skin_legacy PRIVATE /w /fp:precise)
  set_source_files_properties(${TEXMOL_DIR}/src/Blurmaps/AtomPopulator.cpp PROPERTIES
                              COMPILE_OPTIONS "/FI${CMAKE_CURRENT_SOURCE_DIR}/skin_rand.h")
else()
  target_compile_options(skin_legacy PRIVATE -w -ffp-contract=off)
  set_source_files_properties(${TEXMOL_DIR}/src/Blurmaps/AtomPopulator.cpp PROPERTIES
                              COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/skin_rand.h")
endif()

# hls_legacy: TexMol's PDB parser and HLevelSet (HLevelSet_SES.cpp), the higher-order level set
# surface of a molecule's atoms (cvc::hls_surface's atoms A/B). normalspline.cpp (LBIE_lib) gives
# the B-spline initialisation HLevelSet_SES.cpp links against; shim/Geometry/Geometry.h stands in
# for the Geometry its header names.
if(EXISTS "${TEXMOL_DIR}/src/HLevelSet/HLevelSet_SES.cpp")
  add_executable(hls_legacy hls_driver.cpp
    ${_pdbparser}
    ${_usefulmath}
    ${TEXMOL_DIR}/src/Utility/utility.cpp
    ${TEXMOL_DIR}/src/ByteOrder/ByteSwapping.cpp
    ${TEXMOL_DIR}/src/ColorManager/Color.cpp
    ${TEXMOL_DIR}/src/ColorManager/ColorGenerator.cpp
    ${TEXMOL_DIR}/src/ColorManager/PastelColorGenerator.cpp
    ${TEXMOL_DIR}/src/SimpleVolumeData/SimpleVolumeData.cpp
    ${TEXMOL_DIR}/src/HLevelSet/HLevelSet_SES.cpp
    ${TEXMOL_DIR}/src/LBIE_lib/normalspline.cpp)
  target_include_directories(hls_legacy PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/shim ${TEXMOL_DIR}/inc)
  if(WIN32)
    target_compile_definitions(hls_legacy PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  endif()
  if(MSVC)
    target_compile_options(hls_legacy PRIVATE /w /fp:precise)
  else()
    target_compile_options(hls_legacy PRIVATE -w -ffp-contract=off)
  endif()
endif()
