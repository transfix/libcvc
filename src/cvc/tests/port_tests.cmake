# The VolumeRover ports' tests (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.7, §1.8): googletest
# binaries that run natively, with the rest of the suite, and as wasm-mt binaries under node in
# ci.yml's `ports (wasm-mt, node)` lane. Included from tests/CMakeLists.txt (CVC_BUILD_TESTS) and,
# for the wasm lane, from ../CMakeLists.txt with CVC_BUILD_PORT_TESTS and the test tree off, so a
# wasm build compiles only these.
#
# A port adds its test here: its name to CVC_PORT_TESTS (the source is <name>.cpp beside this file),
# and any extra libraries with target_link_libraries after the include. Each test must pass under
# node: no files outside its own data, no threads beyond the app's pool, nothing the wasm-mt
# libcvc leaves out.

set(CVC_PORT_TESTS
  param_table_test
  port_parameters_doc_test
  param_panel_test
  result_job_test
  job_intrinsics_test
  tet_complex_test
  skeleton_test
  skeleton_intrinsics_test
  pocket_tunnel_test
  pocket_tunnel_intrinsics_test
  secondary_structures_test
  secondary_structures_intrinsics_test
  tight_cocone_test
  tight_cocone_intrinsics_test
  surface_curation_test
  surface_curation_intrinsics_test
  super_secondary_test
  super_secondary_intrinsics_test
  contour_stack_test
  point_classes_test
  molecule_test
  mmcif_test
  molecule_view_test
  molecule_groups_test
  molecule_intrinsics_test
  blur_test
  ses_test
  molecular_surface_test
  pockets_test
  surface_function_test
  skin_test
  f2d_test
  dock_test
  planar_test
  tiler_test
  tiler_legacy_test
  tiler_intrinsics_test
  segmentation_test
  segmentation_intrinsics_test
  gradient_vector_diffusion_test
  hls_surface_test
  hls_surface_intrinsics_test
  critical_points_test
  seed_generators_test
  volume_slice_test
  tabs_list_test
  volume_grid_test
  class_surfaces_test
  volume_grid_segment_test
  volume_filter_test
  volume_material_classes_test
  volume_grid_contours_test
  volume_grid_contour_intrinsics_test
  ariadne_dialogs_test
)

# One port test: cvc and googletest, and under Emscripten what node needs to run it (as
# physics_replay_test: the host's file system, main on a pthread so the app's workers can start,
# and the process exiting with main's status). -sFETCH: a test that reaches Ariadne links cvc::net's
# fetch backend (src/cvc/CMakeLists.txt: an executable adds it, with -pthread here).
function(cvc_setup_port_test target)
  target_link_libraries(${target} PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(${target} PRIVATE cxx_std_20)
  if(EMSCRIPTEN)
    target_link_options(${target} PRIVATE -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sPROXY_TO_PTHREAD=1 -sSTACK_SIZE=4mb -sFETCH=1)
  endif()
endfunction()

foreach(_cvc_port_test IN LISTS CVC_PORT_TESTS)
  add_executable(${_cvc_port_test} ${CMAKE_CURRENT_LIST_DIR}/${_cvc_port_test}.cpp)
  cvc_setup_port_test(${_cvc_port_test})
endforeach()

# tet_complex_test compares the incremental build with Qhull's batch build, and checks exact
# Delaunay with Shewchuk's predicates: both come with cvc_permissive_geometry (the test skips
# itself without CVC_WITH_SHEWCHUK).
target_link_libraries(tet_complex_test PRIVATE cvc_permissive_geometry)

# skeleton_test compares the port with the legacy library's goldens (tools/volrover-goldens): the
# committed inputs and goldens are read from the source tree.
target_compile_definitions(skeleton_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# pocket_tunnel_test compares the PocketTunnel port with the legacy library's goldens the same way,
# and pocket_tunnel_intrinsics_test reads their inputs and loads the pocket_tunnel component from the
# source tree.
target_compile_definitions(pocket_tunnel_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(pocket_tunnel_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# secondary_structures_test compares the SecondaryStructures port with the legacy library's goldens
# the same way, and secondary_structures_intrinsics_test reads their inputs and loads the
# secondary_structures component from the source tree.
target_compile_definitions(secondary_structures_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(secondary_structures_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# tight_cocone_test compares the TightCocone port with the legacy library's goldens the same way, and
# tight_cocone_intrinsics_test loads the tight_cocone component from the source tree.
target_compile_definitions(tight_cocone_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(tight_cocone_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# surface_curation_test compares the Curation port with the legacy library's goldens the same way,
# and surface_curation_intrinsics_test reads PocketTunnel's inputs and loads the curation component
# from the source tree.
target_compile_definitions(surface_curation_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(surface_curation_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# super_secondary_test compares the SuperSecondaryStructures port with the legacy library's goldens
# the same way, and super_secondary_intrinsics_test reads the skeleton's inputs and loads the
# super_secondary component from the source tree.
target_compile_definitions(super_secondary_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(super_secondary_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# hls_surface_test compares the HLevelSet port with the legacy library's goldens the same way: the
# points method with volrover's (tools/volrover-goldens), the atoms method with TexMol's
# (tools/texmol-goldens), on 1GRL from examples/data/molecules.
target_compile_definitions(hls_surface_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
# hls_surface_intrinsics_test reads 1GRL and loads the hls_surface component from the source tree.
target_compile_definitions(hls_surface_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# segmentation_test compares the GenSeg port with the legacy library's goldens the same way, and
# critical_points_test the paper mode with SegMed's.
target_compile_definitions(segmentation_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(critical_points_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# tiler_test also checks the vendored tiler's internals (src/cvc/geometry/tiler), as the legacy
# library's own tests did.
target_include_directories(tiler_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../geometry/tiler)
target_include_directories(tiler_legacy_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../geometry/tiler)
target_compile_definitions(tiler_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# molecule_test reads PDB entry 1GRL from the source tree (examples/data/molecules).
target_compile_definitions(molecule_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
# mmcif_test reads PDB entries in both formats from the source tree (tests/data/mmcif).
target_compile_definitions(mmcif_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(molecule_intrinsics_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(molecule_groups_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(molecule_view_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(blur_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(ses_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(molecular_surface_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
# pockets_test makes its own surfaces from atoms, so it needs no data of its own; the repo is for
# its component's document. It skips where the build has no distance fields or no isosurfacer (the
# wasm lanes), after checking that a run there says so.
target_compile_definitions(pockets_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# surface_function_test makes its own points and atoms, so it needs no data of its own either; the
# repo is for its component and that component's document.
target_compile_definitions(surface_function_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
target_compile_definitions(skin_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
# skin_test works out skin points' positions as skin.cpp does, which is built without contraction:
# so is it, or clang fuses them into FMAs on aarch64 (the macOS arm64 lanes) and a float may differ.
if(NOT MSVC)
  target_compile_options(skin_test PRIVATE -ffp-contract=off)
endif()
target_compile_definitions(f2d_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
# dock_test reads F2Dock's own .inp and pose tables under data/f2dock-goldens.
target_compile_definitions(dock_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# port_parameters_doc_test checks docs/PORT_PARAMETERS.md's tables against params_markdown<P>().
target_compile_definitions(port_parameters_doc_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")

# param_panel_test reads the shipped panels (src/cvc/ariadne/components/params) and the headers
# whose tables make them from the source tree, and loads the panels through cvc://.
target_compile_definitions(param_panel_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_LIST_DIR}/../../..")
