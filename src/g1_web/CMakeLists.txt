# g1_web: the G1 walking in a browser by itself, on cvcpkg's wasm `mujoco` (g1_web.cpp says what it
# is; docs/MUJOCO.md, "In a browser"). An Emscripten build with CVC_WITH_MUJOCO and
# CVC_BUILD_G1_WEB makes bin/g1_web/: the page (index.html, g1_web_page.js), the module
# (g1_web.js, g1_web.wasm), the Menagerie's G1 (mujoco-menagerie/unitree_g1/: the scene, its MJCF,
# the meshes the MJCF names and its LICENSE, with unitree_g1.preload.json listing them),
# humanoid_gate_test's trace, and MuJoCo's licences. Serve the directory and open index.html; the
# single-threaded build needs no special headers, a threaded one (CVC_WASM_PTHREADS) a page served
# cross-origin isolated.
if(NOT EMSCRIPTEN)
  message(STATUS "g1_web: only an Emscripten build makes the page")
  return()
endif()
if(NOT CVC_WITH_MUJOCO)
  message(STATUS "g1_web: needs CVC_WITH_MUJOCO (cvcpkg's wasm mujoco); not built")
  return()
endif()

find_path(CVC_G1_WEB_MENAGERIE unitree_g1/scene.xml PATH_SUFFIXES share/mujoco-menagerie
          NO_SYSTEM_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
if(NOT CVC_G1_WEB_MENAGERIE)
  message(FATAL_ERROR "g1_web: the page ships the Menagerie's G1: "
                      "cvcpkg install mujoco-menagerie --platform wasm --prefix <deps>")
endif()

set(_g1w_out "${CMAKE_BINARY_DIR}/bin/g1_web")
add_executable(g1_web g1_web.cpp)
target_link_libraries(g1_web PRIVATE cvc)
target_compile_features(g1_web PRIVATE cxx_std_17)
set_target_properties(g1_web PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_g1w_out}" SUFFIX ".js")
# No main(): the page calls the g1w_* functions. The model goes into MEMFS from the page (FS).
set(_g1w_exports
    _g1w_open _g1w_error _g1w_version _g1w_reset _g1w_command _g1w_push _g1w_step _g1w_state
    _g1w_bones _g1w_bone_count _g1w_digest _g1w_standing _g1w_save _g1w_restore)
list(JOIN _g1w_exports "," _g1w_exports)
target_link_options(g1_web PRIVATE
  --no-entry
  "-sEXPORTED_FUNCTIONS=${_g1w_exports}"
  "-sEXPORTED_RUNTIME_METHODS=ccall,cwrap,FS,UTF8ToString,HEAPF64,HEAPF32"
  -sFORCE_FILESYSTEM=1
  -sALLOW_MEMORY_GROWTH=1
  -sSTACK_SIZE=4mb
  -sENVIRONMENT=web,worker,node)
if(CVC_WASM_PTHREADS OR "${CMAKE_CXX_FLAGS}" MATCHES "(^| )-pthread($| )")
  target_link_options(g1_web PRIVATE -pthread)
endif()

# The page, the G1 the MJCF names, the gate's trace and the licences, beside the module.
set(_g1w_src "${CVC_G1_WEB_MENAGERIE}/unitree_g1")
file(STRINGS "${_g1w_src}/g1.xml" _g1w_lines REGEX "file=\"[^\"]+\"")
set(_g1w_files scene.xml g1.xml)
foreach(_l IN LISTS _g1w_lines)
  string(REGEX MATCHALL "file=\"[^\"]+\"" _ms "${_l}")
  foreach(_m IN LISTS _ms)
    string(REGEX REPLACE "^file=\"([^\"]+)\"$" "assets/\\1" _f "${_m}")
    list(APPEND _g1w_files "${_f}")
  endforeach()
endforeach()
list(REMOVE_DUPLICATES _g1w_files)
set(_g1w_copies)
set(_g1w_json "{\"preload\": [")
set(_sep "")
foreach(_f IN LISTS _g1w_files)
  set(_dst "${_g1w_out}/mujoco-menagerie/unitree_g1/${_f}")
  add_custom_command(OUTPUT "${_dst}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_g1w_src}/${_f}" "${_dst}"
    DEPENDS "${_g1w_src}/${_f}" VERBATIM)
  list(APPEND _g1w_copies "${_dst}")
  string(APPEND _g1w_json "${_sep}\n  \"mujoco-menagerie/unitree_g1/${_f}\"")
  set(_sep ",")
endforeach()
string(APPEND _g1w_json "\n]}\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/unitree_g1.preload.json" "${_g1w_json}")
foreach(_pair
    "${CMAKE_CURRENT_SOURCE_DIR}/index.html|index.html"
    "${CMAKE_CURRENT_SOURCE_DIR}/g1_web_page.js|g1_web_page.js"
    "${CMAKE_CURRENT_BINARY_DIR}/unitree_g1.preload.json|mujoco-menagerie/unitree_g1.preload.json"
    "${_g1w_src}/LICENSE|mujoco-menagerie/unitree_g1/LICENSE"
    "${PROJECT_SOURCE_DIR}/src/cvc/tests/data/humanoid_gate_trace.json|humanoid_gate_trace.json"
    "${PROJECT_SOURCE_DIR}/LICENSE|LICENSE"
    "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md|THIRD_PARTY_NOTICES.md")
  string(REPLACE "|" ";" _pair "${_pair}")
  list(GET _pair 0 _from)
  list(GET _pair 1 _to)
  add_custom_command(OUTPUT "${_g1w_out}/${_to}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_from}" "${_g1w_out}/${_to}"
    DEPENDS "${_from}" VERBATIM)
  list(APPEND _g1w_copies "${_g1w_out}/${_to}")
endforeach()
# MuJoCo is linked into the module: its licence and the notices of what its bundle carries.
get_filename_component(_g1w_prefix "${CVC_G1_WEB_MENAGERIE}/../.." ABSOLUTE)
if(EXISTS "${_g1w_prefix}/share/licenses/mujoco")
  add_custom_command(OUTPUT "${_g1w_out}/licenses/mujoco/.copied"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${_g1w_prefix}/share/licenses/mujoco"
            "${_g1w_out}/licenses/mujoco"
    COMMAND ${CMAKE_COMMAND} -E touch "${_g1w_out}/licenses/mujoco/.copied" VERBATIM)
  list(APPEND _g1w_copies "${_g1w_out}/licenses/mujoco/.copied")
endif()
add_custom_target(g1_web_files DEPENDS ${_g1w_copies})
add_dependencies(g1_web g1_web_files)
