cmake_minimum_required(VERSION 3.15)

# ---------------------------------------------------------------------------
# `arisrv` — the headless Ariadne conference RELAY (room-state relay + media SFU + WS<->gRPC
# bridge). Clients connect ONLY to this server, not to each other, so a conference works across
# home NAT. Core libcvc only (NO cvcGL/VTK/GL), so it runs on a plain headless VM. Its room-tree
# and media planes are gRPC, so it needs the gRPC transport; WebSocket (for browser, wasm, clients)
# is added on top when it is there, bridged onto them. The parent only adds this directory when
# CVC_ENABLE_GRPC is on. gRPC comes from cvcpkg: cvcpkg install grpc protobuf.
#
#   In-tree    (add_subdirectory(arisrv) from the libcvc build): the cvc target already exists.
#   Standalone (a cvcpkg recipe builds ONLY this dir): find the installed libcvc SDK via
#              find_package(cvc CONFIG); the recipe points CMAKE_PREFIX_PATH at the deps prefix.
# ---------------------------------------------------------------------------
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  # Standalone (the `arisrv` cvcpkg recipe builds ONLY this dir): the installed cvc SDK pulls its
  # Boost dependency in via find_dependency, so the Boost imported targets exist in this scope.
  project(arisrv LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  find_package(cvc CONFIG REQUIRED)
  # The relay needs the gRPC transport, as in-tree (src/CMakeLists.txt adds this directory only
  # with it): its planes are gRPC, and a WebSocket-only libcvc does not link it. Here the SDK
  # decides: CVC_ENABLE_GRPC and CVC_ENABLE_WS are PUBLIC definitions on cvc, so they are in its
  # exported interface when that libcvc was built with them. Every libcvc through 3.7.8 was
  # published without either (#943); every one since has both.
  get_target_property(_arisrv_cvc_defs cvc::cvc INTERFACE_COMPILE_DEFINITIONS)
  if(NOT "CVC_ENABLE_GRPC" IN_LIST _arisrv_cvc_defs)
    message(FATAL_ERROR "arisrv: the libcvc SDK in ${cvc_DIR} was built without CVC_ENABLE_GRPC, "
                        "and the relay's planes are gRPC. Build it against a libcvc with gRPC "
                        "(cvcpkg's has it; for your own, cvcpkg install grpc protobuf and "
                        "-DCVC_ENABLE_GRPC=ON)")
  endif()
  set(_arisrv_transports gRPC)
  if("CVC_ENABLE_WS" IN_LIST _arisrv_cvc_defs)
    list(APPEND _arisrv_transports WebSocket)
  endif()
  string(REPLACE ";" " and " _arisrv_transports "${_arisrv_transports}")
  message(STATUS "arisrv: the libcvc SDK carries the ${_arisrv_transports} transports")
else()
  # In-tree: cvc links Boost PUBLIC (CMake/SetupBoost.cmake), so cvc's INTERFACE_LINK_LIBRARIES
  # references the Boost:: imported targets. find_package created those in src/cvc's directory
  # scope, which does NOT reach this sibling directory, and SetupBoost does not promote them to
  # GLOBAL (that find_package keyword needs CMake 3.24+; the glibc-floor relay builder has 3.22).
  # Re-import the same components here so cvc's transitive link evaluates. find_package is
  # idempotent and resolves to the same deps prefix. (gRPC/protobuf are PRIVATE on cvc, so the
  # relay never needs them re-imported.)
  if(NOT TARGET Boost::filesystem)
    find_package(Boost REQUIRED COMPONENTS thread date_time regex filesystem program_options
                 OPTIONAL_COMPONENTS system chrono)
  endif()
endif()

add_executable(arisrv main.cpp)
target_compile_features(arisrv PRIVATE cxx_std_17)
if(TARGET cvc::cvc)
  target_link_libraries(arisrv PRIVATE cvc::cvc)
else()
  target_link_libraries(arisrv PRIVATE cvc)
endif()
# Installed bin/arisrv finds libcvc and its dependencies in ../lib (CMake/CvcInstallRpath.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
cvc_set_install_rpath(arisrv bin)
# A server document's load: an 8 MB stack on Windows, as on Linux (CMake/CvcHostStack.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcHostStack.cmake")
cvc_document_host_stack(arisrv)
# The client documents' tests: blocks run against a relay by the tests below, each named for its
# document with ari_document_tests_cover (docs/ARIADNE.md §13, CMake/AriDocumentTests.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/AriDocumentTests.cmake")
install(TARGETS arisrv RUNTIME DESTINATION bin COMPONENT arisrv)

# arisrvx: the same relay with an embedded Python (src/ariadne_python, its SERVER part): the
# operator's program beside the relay on a script thread with an asyncio loop, ASGI apps served on
# it, and pycvc.ariadne built in (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §6.5). Its Python needs no
# pycvc, so in-tree it is built with the bindings (CVC_BUILD_PYCVC) or on its own with
# -DARISRV_WITH_PYTHON=ON, as standalone (the arisrvx cvcpkg recipe). The stock arisrv above stays
# Python-free.
option(ARISRV_WITH_PYTHON "Also build arisrvx, arisrv with an embedded Python" OFF)
if(NOT EMSCRIPTEN AND (CVC_BUILD_PYCVC OR ARISRV_WITH_PYTHON))
  include("${CMAKE_CURRENT_LIST_DIR}/../ariadne_python/ariadne_python.cmake")
  cvc_find_ariadne_python(ARISRV_WITH_PYTHON)
  if(CVC_ARIADNE_PYTHON_FOUND)
    add_executable(arisrvx main.cpp)
    target_compile_features(arisrvx PRIVATE cxx_std_17)
    if(TARGET cvc::cvc)
      target_link_libraries(arisrvx PRIVATE cvc::cvc)
    else()
      target_link_libraries(arisrvx PRIVATE cvc)
    endif()
    cvc_ariadne_python_host(arisrvx SERVER)
    # ... and clients' WebAssembly guests (client_guests:, roadmap §6.3 and §8.6, G4) where
    # a runtime is found (src/ariadne_wasm: wasmtime's C API, or WAMR's where there is no wasmtime);
    # with -DARISRV_WITH_WASM=ON a missing one is a configure error. Stock arisrv carries no wasm
    # runtime.
    option(ARISRV_WITH_WASM "arisrvx requires WebAssembly guests (wasmtime's or WAMR's C API)" OFF)
    include("${CMAKE_CURRENT_LIST_DIR}/../ariadne_wasm/ariadne_wasm.cmake")
    cvc_find_ariadne_wasm(ARISRV_WITH_WASM)
    set(ARISRVX_WASM ${CVC_ARIADNE_WASM_FOUND})
    if(CVC_ARIADNE_WASM_FOUND)
      cvc_ariadne_wasm_host(arisrvx INSTALL)
    endif()
    cvc_set_install_rpath(arisrvx bin)
    install(TARGETS arisrvx RUNTIME DESTINATION bin COMPONENT arisrvx)
  else()
    message(STATUS "arisrvx: not built (no Python embedding files: Python3 Development.Embed)")
  endif()
endif()

# `arisrv_aoi_bench`: a headless load bench for the relay's area of interest — a relay built as
# arisrv builds it plus N synthetic clients in one process on loopback, reporting what each
# receiver got by kind, per-link rates, the journal, a late joiner's bootstrap and the probes. A
# development tool, built in-tree only (never by the standalone relay recipe) and not installed. It
# runs on the transports the build has: gRPC (the parent adds this directory only with it), and
# WebSocket when that is on too.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  add_executable(arisrv_aoi_bench aoi_bench.cpp)
  target_compile_features(arisrv_aoi_bench PRIVATE cxx_std_17)
  target_link_libraries(arisrv_aoi_bench PRIVATE cvc)
endif()

# ctest, in-tree: a server document on the relay (--doc, docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md
# §6.5.3), on loopback ports no client joins. tests/echo_server.ari publishes echo and stops the
# relay with (quit 0) after five room steps; (quit 3) is arisrv's exit status; a document that
# would publish the room tree, or publish without bound writes, stops arisrv before it listens.
# What clients receive is RoomRelayLoopbackTest.ServerDocumentPublishesItsNamespaceOnly
# (src/cvc/tests/room_relay_integration_test.cpp). A libcvc without yaml-cpp skips.
if(CVC_BUILD_TESTS AND NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(_srv_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  set(_srv_listen "--room@@ctest@@--state-listen@@127.0.0.1:0@@--media-listen@@127.0.0.1:0@@--ws-listen@@127.0.0.1:0")
  # The schemes a client dials the relay by: gRPC always, and the WebSocket only with
  # CVC_ENABLE_WS. Without it the relay has no WebSocket, and a ws pair would only fail.
  set(_srv_schemes grpc)
  if(CVC_ENABLE_WS)
    list(APPEND _srv_schemes ws)
  endif()
  # The wss:// ctests (transfix/libcvc#2093) skip on a host that refuses wss:// for want of TLS
  # under its WebSocket; with CVC_REQUIRE_WSS (CI's lanes, whose libcurl has it) that fails them.
  set(_wss_skip ";no TLS for a relay's WebSocket")
  if(CVC_REQUIRE_WSS)
    set(_wss_skip "")
  endif()
  add_test(NAME arisrv_doc_echo
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/echo_server.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=binds under ui\\.docs\\.arisrv[^\n]*publishes echo \\(to every client\\)"
                   "-DEXPECT2=the server document asked to stop \\(quit 0\\)"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_doc_quit_code
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/quit_code.ari@@${_srv_listen}" -DSTATUS=3
                   "-DEXPECT1=asked to stop \\(quit 3\\)" -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_doc_publish_conf
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/publish_conf.ari@@${_srv_listen}" -DSTATUS=2
                   "-DEXPECT1=server: publish: 'conf' is under conf, the relay's room tree"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_doc_needs_bound_writes
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/echo_server.ari@@--bind-writes@@off@@${_srv_listen}"
                   -DSTATUS=2 "-DEXPECT1=publishes namespaces, which needs bound writes"
                   -P "${_srv_tests}/run_arisrv.cmake")
  # What a server document writes to stdout and stderr (docs/ARIADNE.md 9.7, IO-3c): from init: on,
  # each line labelled, escaped and capped in the relay's log. A newline in it can't start a line
  # that passes for one of the relay's own, such as IO-9a's "[arisrv] proc:" lines. A document that
  # floods it loses lines, counted at the end, and neither waits nor fills the log.
  set(_srv_doc "\\[arisrv\\] server document: ")
  add_test(NAME arisrv_doc_stdout_labelled
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/stdout_server.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=${_srv_doc}stdout: from init\n"
                   "-DEXPECT2=${_srv_doc}stderr: \"init's error\"\n"
                   "-DEXPECT3=${_srv_doc}stdout: tick\\\\x0d\\\\x1b\\[2Jcleared\n"
                   "-DEXPECT4=${_srv_doc}stdout: \"stdin is at its end\"\n"
                   "-DEXPECT5=${_srv_doc}stderr: err\n"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_doc_stdout_cannot_forge_a_label
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/stdout_server.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=${_srv_doc}stdout: \\[arisrv\\] proc:1 start"
                   "-DEXPECT2=${_srv_doc}stdout: \\[arisrv\\] proc:2 start forged"
                   "-DEXPECT3=${_srv_doc}stderr: \\[arisrv\\] proc:3 start forged"
                   "-DREJECT=(^|\n)\\[arisrv\\] proc:" -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_doc_stdout_is_capped
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/stdout_flood_server.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=${_srv_doc}stdout: \"row 0\"\n"
                   "-DEXPECT2=${_srv_doc}[0-9]+ lines? of its output dropped: more than 100 lines or 64 KiB in one step"
                   "-DEXPECT3=${_srv_doc}stdout: \"after the flood\"\n"
                   "-DEXPECT4=shutting down \\([^\n]*, [0-9]+ of the document's lines dropped\\)"
                   "-DREJECT=\"row 4999\"" -P "${_srv_tests}/run_arisrv.cmake")
  # The server document's network (--net-allow, --net-policy): off unless given, the allowlist's
  # origins only when given, and an error without a --doc or with an origin that does not parse.
  add_test(NAME arisrv_net_allow_doc
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/net_doc.ari@@--net-allow@@https://cvcpkg.org@@${_srv_listen}"
                   -DSTATUS=5 "-DEXPECT1=asked to stop \\(quit 5\\)"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_net_off_doc
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/net_doc.ari@@${_srv_listen}" -DSTATUS=6
                   "-DEXPECT1=asked to stop \\(quit 6\\)" -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_net_allow_needs_doc
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--net-allow@@https://cvcpkg.org@@${_srv_listen}" -DSTATUS=2
                   "-DEXPECT1=--net-allow and --net-policy are the --doc's network"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_net_allow_bad_origin
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/net_doc.ari@@--net-allow@@ftp://cvcpkg.org@@${_srv_listen}"
                   -DSTATUS=2 "-DEXPECT1=arisrv: --net-allow: " -P "${_srv_tests}/run_arisrv.cmake")
  # proc-run on a relay (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a): the server document runs
  # proc_echo through a bounded line and a `*` line and is refused a third call; arisrv warns of
  # the `*` line before it listens and again at shutdown, says programs= in its relay up line, and
  # logs each start (an unbounded one with its arguments), exit and refusal. --proc-allow-any is
  # one more warning and programs=any; a --proc-* flag without --doc stops arisrv.
  if(TARGET proc_echo)
    set(_echo "$<TARGET_FILE:proc_echo>")
    add_test(NAME arisrv_doc_proc_run
             COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                     "-DARGS=--doc@@${_srv_tests}/proc_server.ari@@--set@@ui.docs.arisrv.proc_echo=${_echo}@@--proc-allow@@${_echo} print {word}@@--proc-allow@@${_echo} *@@${_srv_listen}"
                     -DSTATUS=0
                     "-DEXPECT1=\\[arisrv\\] WARNING: --proc-allow '[^'\n]*proc_echo[^'\n]* \\*': the server document [^\n]*proc_server\\.ari may run [^\n]* with any arguments; text that clients send can reach them unchecked"
                     "-DEXPECT2=relay up [^\n]*\\| programs=2 lines, 1 unbounded"
                     "-DEXPECT3=\\[arisrv\\] proc:1 start [^\n]*proc_echo[^\n]* \\(2 args\\) by ui\\.docs\\.arisrv pid [0-9]+ via [^\n]*print \\{word\\}\n"
                     "-DEXPECT4=\\[arisrv\\] proc:2 start [^\n]*\\(2 args\\)[^\n]* via [^\n]*proc_echo[^\n]* \\* args: \"print\" \"two words\""
                     "-DEXPECT5=\\[arisrv\\] proc:1 exit 0 after [0-9]+ ms"
                     "-DEXPECT6=\\[arisrv\\] proc refused: no-such-tool \\(0 args\\) by ui\\.docs\\.arisrv: "
                     "-DEXPECT7=proc_server: bounded.*proc_server: two words.*proc_server: refused"
                     "-DEXPECT8=shutting down \\([^\n]*2 programs run, 1 through unbounded lines\\)"
                     "-DEXPECT9=WARNING: --proc-allow '[^\n]*\\*'.*WARNING: --proc-allow '[^\n]*\\*'"
                     -P "${_srv_tests}/run_arisrv.cmake")
    add_dependencies(arisrv proc_echo)
  endif()
  add_test(NAME arisrv_doc_proc_allow_any
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/quit_code.ari@@--proc-allow-any@@${_srv_listen}"
                   -DSTATUS=3
                   "-DEXPECT1=\\[arisrv\\] WARNING: --proc-allow-any: the server document [^\n]*quit_code\\.ari may run any program on this host, with any arguments; text that clients send can reach them unchecked"
                   "-DEXPECT2=relay up [^\n]*\\| programs=any"
                   "-DEXPECT3=shutting down \\([^\n]*0 programs run, 0 through unbounded lines\\)"
                   "-DEXPECT4=WARNING: --proc-allow-any.*WARNING: --proc-allow-any"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_proc_needs_doc
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--proc-allow@@git status@@${_srv_listen}" -DSTATUS=2
                   "-DEXPECT1=arisrv: --proc-allow: programs run only from a server document \\(--doc\\)"
                   "-DREJECT=relay up" -P "${_srv_tests}/run_arisrv.cmake")
  # Clients' guests (client_guests:, G4) need the WebAssembly engine, which only arisrvx carries.
  add_test(NAME arisrv_doc_client_guests_need_arisrvx
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/client_guests_server.ari@@${_srv_listen}"
                   -DSTATUS=2 "-DEXPECT1=which arisrvx built with wasmtime runs"
                   -P "${_srv_tests}/run_arisrv.cmake")
  # The room's world (ARIADNE_WORLDS.md WD1): a --doc with a scene: is it, published before init:
  # runs; --scene and such a --doc both naming it stop arisrv; and --set comes after the stock
  # world (WD0), which the relay finds as cvc://worlds/default.ari in this source tree.
  add_test(NAME arisrv_world_from_doc
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/world_doc.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=world: [^\n]*world_doc\\.ari for room 'ctest': 2 objects, 1 light, shadows on"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_world_doc_and_scene
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/world_doc.ari@@--scene@@large@@${_srv_listen}"
                   -DSTATUS=2 "-DEXPECT1=both name the room's world"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_set_after_world
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/set_after_world.ari@@--set@@conf.rooms.ctest.scene.rev=7@@--set@@conf.rooms.ctest.scene.objects.ref.transform.pos.z=2@@${_srv_listen}"
                   -DSTATUS=0
                   "-DEXPECT1=world: cvc://worlds/default\\.ari for room 'ctest': 2 objects, 1 light, shadows on"
                   "-DEXPECT2=rules: cvc://worlds/default\\.ari: avatars are person \\(70 kg, 0\\.50 x 0\\.50 x 1\\.70 m\\) on walker@2, at most 4\\.0 m/s, gravity 9\\.81 m/s\\^2; energy on; an empty reserve rests"
                   -P "${_srv_tests}/run_arisrv.cmake")
  set_tests_properties(arisrv_set_after_world PROPERTIES
                       ENVIRONMENT "CVC_ARIADNE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
  # The world's rules (WD2): a --doc's world: block sets them, published before init: runs; the
  # energy flags override its policy; a kernel this build does not run stops arisrv.
  add_test(NAME arisrv_rules_from_doc
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/world_rules.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=rules: [^\n]*world_rules\\.ari: avatars are pilot \\(90 kg, 0\\.60 x 0\\.60 x 1\\.90 m\\) on walker@1, at most 6\\.0 m/s, gravity 9\\.81 m/s\\^2; energy on; an empty reserve stops"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_rules_flags_override
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/world_rules.ari@@--avatar-energy@@off@@${_srv_listen}"
                   -DSTATUS=0 "-DEXPECT1=rules: [^\n]*world_rules\\.ari: [^\n]*; energy off"
                   -P "${_srv_tests}/run_arisrv.cmake")
  add_test(NAME arisrv_rules_unknown_kernel
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/world_rules_bad.ari@@${_srv_listen}" -DSTATUS=2
                   "-DEXPECT1=this build has no kernel runner@1"
                   -P "${_srv_tests}/run_arisrv.cmake")
  set_tests_properties(arisrv_rules_from_doc arisrv_rules_flags_override PROPERTIES
                       ENVIRONMENT "CVC_ARIADNE_PATH=${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
  # A server document's world runs on the relay (ARIADNE_WORLDS.md WD3): its vehicles start, and go
  # to every client as the room's entities (RoomRelayLoopbackTest.AClientSeesTheServerWorldsVehicles
  # Move is what a client sees). A build without Jolt skips: its world places bodies but runs none.
  add_test(NAME arisrv_doc_vehicles
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--doc@@${_srv_tests}/vehicles_doc.ari@@${_srv_listen}" -DSTATUS=0
                   "-DEXPECT1=server document's world: 4 vehicles of 1 archetypes running"
                   -P "${_srv_tests}/run_arisrv.cmake")
  set_tests_properties(arisrv_doc_vehicles PROPERTIES
                       SKIP_REGULAR_EXPRESSION "built without yaml-cpp;this build has no Jolt"
                       TIMEOUT 90)
  set_tests_properties(arisrv_doc_echo arisrv_doc_quit_code arisrv_doc_publish_conf
                       arisrv_doc_needs_bound_writes arisrv_world_from_doc arisrv_world_doc_and_scene
                       arisrv_set_after_world arisrv_rules_from_doc arisrv_rules_flags_override
                       arisrv_rules_unknown_kernel arisrv_net_allow_doc arisrv_net_off_doc
                       arisrv_net_allow_needs_doc arisrv_net_allow_bad_origin PROPERTIES
                       SKIP_REGULAR_EXPRESSION "built without yaml-cpp" TIMEOUT 90)
  # A host that is not the relay ignores a server: block, and says so; a document that requires
  # the relay does not run there, and the error says where it does.
  if(TARGET ari)
    add_test(NAME ari_server_block_ignored COMMAND ari check "${_srv_tests}/server_block.ari")
    set_tests_properties(ari_server_block_ignored PROPERTIES
                         PASS_REGULAR_EXPRESSION "server: block is for the relay that runs it")
    add_test(NAME ari_server_document_needs_relay COMMAND ari check "${_srv_tests}/echo_server.ari")
    set_tests_properties(ari_server_document_needs_relay PROPERTIES
                         PASS_REGULAR_EXPRESSION "a server document runs on the relay: arisrv --doc")
    set_tests_properties(ari_server_block_ignored ari_server_document_needs_relay PROPERTIES
                         SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp")
    # A relay: block's optional: (relay_session.h, ARIADNE.md §9.8.3, transfix/libcvc#2031). With
    # it and no URL, the document runs without a relay (relay.status "none" before init:, room-call
    # unavailable); without it, no URL or a relay nothing answers at fails the load, as before.
    # Port 9 (discard) has nothing listening on a test machine. The joins are below, with a relay.
    add_test(NAME arisrv_relay_optional_none
             COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:ari>
                     "-DARGS=test@@${_srv_tests}/relay_optional.ari" -DSTATUS=0
                     "-DEXPECT1=relay: no URL given: running without a relay"
                     "-DEXPECT2=relay_optional: at init relay.status none"
                     "-DEXPECT3=relay_optional: relay.status none" -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrv_relay_required_no_url
             COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:ari>
                     "-DARGS=test@@${_srv_tests}/relay_required.ari" -DSTATUS=1
                     "-DEXPECT1=relay: names no url" "-DREJECT=relay_required: at init"
                     -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrv_relay_required_unreachable
             COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:ari>
                     "-DARGS=test@@--relay@@grpc://127.0.0.1:9@@${_srv_tests}/relay_required.ari"
                     -DSTATUS=1 "-DEXPECT1=relay: could not reach grpc://127\\.0\\.0\\.1:9"
                     "-DREJECT=relay_required: at init" -P "${_srv_tests}/run_arisrv.cmake")
    set_tests_properties(arisrv_relay_optional_none arisrv_relay_required_no_url
                         arisrv_relay_required_unreachable PROPERTIES
                         SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp"
                         TIMEOUT 90)
  endif()

  # The ServerLink (src/ariadne_python/server_link.h), with no Python: the queue's coalescing,
  # order and budget, its subtree writes against a real tree, the events and the startup states.
  add_executable(arisrvx_server_link_test tests/server_link_test.cpp
                                          ../ariadne_python/server_link.cpp)
  target_include_directories(arisrvx_server_link_test PRIVATE ../ariadne_python)
  target_link_libraries(arisrvx_server_link_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  include(GoogleTest)
  gtest_discover_tests(arisrvx_server_link_test DISCOVERY_TIMEOUT 120)
  # Stock arisrv refuses the Python flags, and names the host that takes them.
  add_test(NAME arisrv_python_needs_arisrvx
           COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                   "-DARGS=--python@@main.py@@${_srv_listen}" -DSTATUS=2
                   "-DEXPECT1=--python is for arisrvx" -P "${_srv_tests}/run_arisrv.cmake")

  # arisrvx end to end, on loopback ports no client joins, with the Python it was built against:
  # tests/service.py serves a FastAPI app beside tests/service_server.ari, drives itself (requests,
  # writes the relay applies and the document reads back, a stop raised in-process as Ctrl-C would
  # be, a request in flight that finishes first), and exits 0; tests/program.py writes without an
  # ASGI app (it needs nothing installed) and stops the relay itself; --http-listen serves a program's
  # `app`; a lifespan startup that fails stops arisrvx before the relay listens; check runs a
  # program without serving and reports a missing module; a server document's python: block runs
  # on the script thread with no program, its exports called from the document's programs, typed
  # values both ways (S2), and check runs it too. The FastAPI ones skip where fastapi or uvicorn is
  # not installed, the python: block ones where pycvc is not built.
  if(TARGET arisrvx)
    set(_x "-DARISRV=$<TARGET_FILE:arisrvx>")
    set(_svc "--python@@${_srv_tests}/service.py@@--doc@@${_srv_tests}/service_server.ari")
    add_test(NAME arisrvx_serve
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=${_svc}@@--script-write-budget@@256@@${_srv_listen}" -DSTATUS=0
                     "-DEXPECT1=selftest: the server document read the 40 items"
                     "-DEXPECT2=service: /slow finished.*service: shutdown"
                     "-DEXPECT3=python program ended \\(status 0\\): [0-9]+ write\\(s\\) applied"
                     "-DREJECT=selftest: FAILED" -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_program
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=--python@@${_srv_tests}/program.py@@${_srv_listen}" -DSTATUS=0
                     "-DEXPECT1=program: the relay applied \\{'state': 'done', 'steps': \\['1', '2', '3'\\]\\}"
                     "-DEXPECT2=python program stopped \\(status 0\\)"
                     -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_http_listen
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=--python@@${_srv_tests}/http_listen.py@@--http-listen@@127.0.0.1:0@@${_srv_listen}"
                     -DSTATUS=0 "-DEXPECT1=selftest: GET /ping 200"
                     "-DEXPECT2=python program stopped \\(status 0\\)"
                     -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_startup_fails
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=--python@@${_srv_tests}/startup_fails.py@@${_srv_listen}" -DSTATUS=1
                     "-DEXPECT1=the database is not there \\(on purpose\\)"
                     "-DEXPECT2=did not start: serve_asgi on 127\\.0\\.0\\.1:0: its startup failed"
                     "-DREJECT=relay up" -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_check
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=check@@${_srv_tests}/service.py@@--doc@@${_srv_tests}/service_server.ari@@${_srv_listen}"
                     -DSTATUS=0 "-DEXPECT1=service\\.py: ok: 1 ASGI app\\(s\\) to serve"
                     "-DREJECT=relay up|selftest" -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_check_missing_module
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=check@@${_srv_tests}/missing_module.py" -DSTATUS=1
                     "-DEXPECT1=No module named 'arisrvx_no_such_module'"
                     -P "${_srv_tests}/run_arisrv.cmake")
    # A server document whose init: fails fails the check (ACV-9), alone and beside a program,
    # whose report then names the failure instead of saying ok.
    add_test(NAME arisrvx_check_init_fails
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=check@@--doc@@${_srv_tests}/init_fails_server.ari@@${_srv_listen}"
                     -DSTATUS=1
                     "-DEXPECT1=init: script failed: AssertionError: assertion failed: the seed is missing"
                     "-DEXPECT2=arisrvx check: --doc [^\n]*init_fails_server\\.ari: its init: failed"
                     "-DREJECT=relay up" -P "${_srv_tests}/run_arisrv.cmake")
    # arisrvx check loads the document too, so its init:'s lines are labelled there as well.
    add_test(NAME arisrvx_check_doc_stdout
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=check@@--doc@@${_srv_tests}/stdout_server.ari@@${_srv_listen}"
                     -DSTATUS=0 "-DEXPECT1=arisrvx check: --doc: stdout: from init\n"
                     "-DEXPECT2=arisrvx check: --doc: stdout: \\[arisrv\\] proc:1 start"
                     "-DREJECT=(^|\n)\\[arisrv\\] proc:" -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_check_program_init_fails
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=check@@${_srv_tests}/program.py@@--doc@@${_srv_tests}/init_fails_server.ari@@${_srv_listen}"
                     -DSTATUS=1
                     "-DEXPECT1=init: script failed: AssertionError: assertion failed: the seed is missing"
                     "-DEXPECT2=arisrvx check: --doc [^\n]*init_fails_server\\.ari: its init: failed"
                     "-DREJECT=relay up|: ok: " -P "${_srv_tests}/run_arisrv.cmake")
    # pycvc from this build, which converts the values (--python-path, as arix's tests name it).
    string(JOIN "@@" _x_path ${CVC_ARIADNE_PYTHON_TEST_PATH})
    add_test(NAME arisrvx_doc_python
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=--doc@@${_srv_tests}/doc_python.ari@@${_x_path}@@${_srv_listen}" -DSTATUS=0
                     "-DEXPECT1=\"doc_python: init score\" 42 \"int\" \"symbol\""
                     "-DEXPECT2=\"doc_python: later\" \"int\" \"float\" 4\\.5 \"float score:\" \"float\""
                     "-DEXPECT3=\"doc_python: caught\" \"PythonError\" \"ok\""
                     -P "${_srv_tests}/run_arisrv.cmake")
    # host.entities (ARIADNE_WORLDS.md section 18.11): the program spawns a vehicle in the server
    # document's world, which the relay's holon drives on the relay's thread, pushes it with a
    # force, and reads the world from a second thread; each call holds the world between steps.
    add_test(NAME arisrvx_entities
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=--python@@${_srv_tests}/entities_program.py@@--doc@@${_srv_tests}/entities_server.ari@@${_x_path}@@${_srv_listen}"
                     -DSTATUS=0
                     "-DEXPECT1=entities: the relay drove [0-9]+ from x -[56][0-9.]+ to"
                     "-DEXPECT2=entities: the force pushed it from y"
                     "-DEXPECT3=entities: another thread read the world [1-9][0-9]* times, errors \\[\\]"
                     -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_check_doc_python
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=check@@--doc@@${_srv_tests}/doc_python.ari@@${_x_path}@@${_srv_listen}"
                     -DSTATUS=0
                     "-DEXPECT1=\"doc_python: init score\" 42"
                     "-DEXPECT2=arisrvx check: the server document: ok"
                     "-DREJECT=relay up" -P "${_srv_tests}/run_arisrv.cmake")
    # host.net (ARIADNE_NET_ENGINE.md §2.7, N2): the relay's connection engine, made on the
    # program's first use with --net-threads I/O threads, its listener's callbacks on the loop.
    add_test(NAME arisrvx_net
             COMMAND ${CMAKE_COMMAND} ${_x}
                     "-DARGS=--python@@${_srv_tests}/net_program.py@@--net-threads@@3@@${_x_path}@@${_srv_listen}"
                     -DSTATUS=0 "-DEXPECT1=net: the connection engine runs 3 I/O thread"
                     "-DEXPECT2=net_program: ok: .*3 I/O threads"
                     "-DEXPECT3=net_program: closed peer_closed"
                     "-DEXPECT4=net_program: tls (ok|skipped)" "-DREJECT=FAILED"
                     -P "${_srv_tests}/run_arisrv.cmake")
    add_test(NAME arisrvx_python_interpreter
             COMMAND arisrvx python -c "import _arihost; print(_arihost.host(), _arihost.attached())")
    set_tests_properties(arisrvx_python_interpreter PROPERTIES PASS_REGULAR_EXPRESSION
                         "arisrvx False")
    set(_x_tests arisrvx_serve arisrvx_program arisrvx_http_listen arisrvx_startup_fails arisrvx_check
                 arisrvx_check_missing_module arisrvx_check_init_fails
                 arisrvx_check_program_init_fails arisrvx_doc_python arisrvx_check_doc_python
                 arisrvx_net arisrvx_python_interpreter)

    # room-call (S2, ARIADNE_SCRIPTING_HOSTS.md §6.5.5, §6.5.7): tests/relay_pair.py starts the relay
    # on loopback ports, reads its port, and runs `ari test --relay URL` with tests/call_client.ari
    # against tests/call_service.py beside tests/call_server.ari. The client checks each call's
    # value and type, keyword arguments, its pid as the principal, idempotency keys, progress in
    # its tree, the role gate, CallError, internal, the deadline, the result cap and the
    # client-only gate, and mirrors the published svc; its last call stops the relay. Over gRPC,
    # gRPC with TLS (tests/tls: a test CA and its localhost certificate) and the WebSocket, the last
    # with arix (an x host joins as ari does). A grpcs:// client without the relay's CA is refused,
    # and stock arisrv answers every call unavailable.
    set(_pair "${Python3_EXECUTABLE}" "${_srv_tests}/relay_pair.py")
    set(_call_relay --relay-arg=--python "--relay-arg=${_srv_tests}/call_service.py"
                    --relay-arg=--doc "--relay-arg=${_srv_tests}/call_server.ari"
                    --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                    --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                    --relay-arg=--ws-listen --relay-arg=127.0.0.1:0 --relay-arg=--call-result-max
                    --relay-arg=1024)
    foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
      list(APPEND _call_relay "--relay-arg=${_a}")
    endforeach()
    set(_tls --relay-arg=--tls-cert "--relay-arg=${_srv_tests}/tls/localhost.pem"
             --relay-arg=--tls-key "--relay-arg=${_srv_tests}/tls/localhost.key")
    set(_call_expect "--expect=blocking: a sync function ran [0-9]+ ms, over --script-slow-ms 50"
                     "--expect=room-call explode from ari[a-z]*_[a-z0-9]+ raised")
    set(_call_tests)
    if(TARGET ari)
      add_test(NAME arisrvx_room_call_grpc
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_call_relay} ${_call_expect} --client-arg=--relay-room
                       --client-arg=ctest "--client-arg=${_srv_tests}/call_client.ari")
      add_test(NAME arisrvx_room_call_grpcs
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpcs --host localhost ${_call_relay} ${_tls} ${_call_expect}
                       --client-arg=--relay-room --client-arg=ctest --client-arg=--relay-ca
                       "--client-arg=${_srv_tests}/tls/ca.pem"
                       "--client-arg=${_srv_tests}/call_client.ari")
      # A link a document opens at run time serves its scope (relay-open's calls and subscribe):
      # tests/call_link_client.ari, joined by --relay with no relay: block, against the same
      # program.
      add_test(NAME arisrvx_room_call_link
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_call_relay} --client-arg=--relay-room --client-arg=ctest
                       --client-arg=--set "--client-arg=link.url={url}"
                       "--client-arg=${_srv_tests}/call_link_client.ari")
      add_test(NAME arisrvx_room_call_tls_needs_its_ca
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpcs --host localhost ${_call_relay} ${_tls} --client-only
                       --client-status 1 "--client-expect=relay: could not reach grpcs://"
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/call_client.ari")
      add_test(NAME arisrv_room_call_unavailable
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       --scheme grpc --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                       --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                       --relay-arg=--ws-listen --relay-arg=127.0.0.1:0 --client-only
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/call_unavailable.ari")
      # Client programs (S3, roadmap §6.3 tier 2): a stock arisrv whose --doc opts in runs a
      # client's (room-run ...) as its own, chrooted to its participant, and refuses what that
      # client could not write itself.
      add_test(NAME arisrv_room_call_program
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       --scheme grpc --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                       --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                       --relay-arg=--ws-listen --relay-arg=127.0.0.1:0 --relay-arg=--doc
                       "--relay-arg=${_srv_tests}/client_programs_server.ari" --client-only
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/client_programs.ari")
      list(APPEND _call_tests arisrvx_room_call_grpc arisrvx_room_call_grpcs arisrvx_room_call_link
           arisrvx_room_call_tls_needs_its_ca arisrv_room_call_unavailable
           arisrv_room_call_program)
      # The same calls over wss:// (transfix/libcvc#2093): tests/relay_pair.py --scheme wss puts a
      # TLS proxy with the test certificate in front of the relay's WebSocket port, upgrading
      # /relay-ws, as a site publishes a relay behind its 443. The client checks it against
      # --relay-ca.
      if(CVC_ENABLE_WS)
        add_test(NAME arisrvx_room_call_wss
                 COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                         --scheme wss --host localhost "--wss-cert=${_srv_tests}/tls/localhost.pem"
                         "--wss-key=${_srv_tests}/tls/localhost.key" ${_call_relay} ${_call_expect}
                         --client-arg=--relay-room --client-arg=ctest --client-arg=--relay-ca
                         "--client-arg=${_srv_tests}/tls/ca.pem"
                         "--client-arg=${_srv_tests}/call_client.ari")
        list(APPEND _call_tests arisrvx_room_call_wss)
      endif()
      # Mounted applications' relays (transfix/libcvc#1683, ARIADNE.md §9.8.3): two catalog
      # applications in tests/mounted_apps.ari, one sharing the host's connection and one with its
      # own (a token of its own), each mirroring its own namespace from
      # tests/mounted_apps_server.ari under its own scope and calling through its own connection; a
      # sandboxed one's env: token is refused. Over gRPC and the WebSocket.
      set(_mounted_relay --relay-arg=--python "--relay-arg=${_srv_tests}/call_service.py"
                         --relay-arg=--doc "--relay-arg=${_srv_tests}/mounted_apps_server.ari"
                         --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                         --relay-arg=127.0.0.1:0 --relay-arg=--media-listen
                         --relay-arg=127.0.0.1:0 --relay-arg=--ws-listen --relay-arg=127.0.0.1:0)
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _mounted_relay "--relay-arg=${_a}")
      endforeach()
      set(_mounted_schemes grpc)
      if(CVC_ENABLE_WS)
        list(APPEND _mounted_schemes ws)
      endif()
      foreach(_scheme IN LISTS _mounted_schemes)
        add_test(NAME arisrvx_mounted_apps_relay_${_scheme}
                 COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                         --scheme ${_scheme} ${_mounted_relay} --client-only
                         --client-env=MOUNTED_BETA_TOKEN=beta-token-0123456789
                         --client-arg=--relay-room --client-arg=ctest
                         "--client-arg=${_srv_tests}/mounted_apps.ari")
        list(APPEND _call_tests arisrvx_mounted_apps_relay_${_scheme})
      endforeach()
      # Clients' WebAssembly guests (G4, roadmap §6.3 and §8.6): arisrvx built with wasmtime, whose
      # --doc opts in with client_guests:, runs a client's (room-run module ...) as its program,
      # chrooted to its participant, and refuses what that may not do.
      if(ARISRVX_WASM)
        add_test(NAME arisrvx_room_call_guest
                 COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                         --scheme grpc --relay-arg=--room --relay-arg=ctest
                         --relay-arg=--state-listen --relay-arg=127.0.0.1:0
                         --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                         --relay-arg=--ws-listen --relay-arg=127.0.0.1:0 --relay-arg=--doc
                         "--relay-arg=${_srv_tests}/client_guests_server.ari" --client-only
                         --client-arg=--relay-room --client-arg=ctest
                         "--client-arg=${_srv_tests}/client_guests.ari")
        list(APPEND _call_tests arisrvx_room_call_guest)
        ari_document_tests_cover(tests/client_guests.ari BY arisrvx_room_call_guest)
      endif()

      # The authenticate hook (S5, §6.5.4): tests/auth_service.py admits two test tokens as alice
      # (staff) and bob. alice's calls carry her principal, pass the role gate, are limited to 2 in
      # flight and stay unavailable once she is revoked (the hook refuses her, and host.disconnect
      # closes her connection); bob's staff call is forbidden. A wrong token, one the hook stalls on past --auth-timeout and one it raises on
      # are refused at once, unauthenticated.
      set(_auth_relay --relay-arg=--python "--relay-arg=${_srv_tests}/auth_service.py"
                      --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                      --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                      --relay-arg=--ws-listen --relay-arg=127.0.0.1:0
                      --relay-arg=--call-concurrency --relay-arg=2 --relay-arg=--auth-timeout
                      --relay-arg=1)
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _auth_relay "--relay-arg=${_a}")
      endforeach()
      set(_auth_client --client-only --client-arg=--relay-room --client-arg=ctest)
      add_test(NAME arisrvx_auth_staff
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_auth_relay} ${_auth_client}
                       --client-env=CVC_ARIADNE_ROOM_TOKEN=staff-token-0123456789
                       "--client-arg=${_srv_tests}/auth_staff.ari")
      if(CVC_ENABLE_WS)
        add_test(NAME arisrvx_auth_user_ws
                 COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                         --scheme ws ${_auth_relay} ${_auth_client}
                         --client-env=CVC_ARIADNE_ROOM_TOKEN=user-token-0123456789
                         "--client-arg=${_srv_tests}/auth_user.ari")
        list(APPEND _call_tests arisrvx_auth_user_ws)
      endif()
      foreach(_case wrong:nope-token-0123456789 slow:slow-token-0123456789
                    raises:boom-token-0123456789)
        string(REPLACE ":" ";" _case "${_case}")
        list(GET _case 0 _name)
        list(GET _case 1 _token)
        add_test(NAME arisrvx_auth_refuses_${_name}
                 COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                         --scheme grpc ${_auth_relay} ${_auth_client} --client-status 1
                         "--client-expect=refused this host \\(unauthenticated"
                         --client-env=CVC_ARIADNE_ROOM_TOKEN=${_token}
                         "--client-arg=${_srv_tests}/auth_user.ari")
        list(APPEND _call_tests arisrvx_auth_refuses_${_name})
      endforeach()
      # A client that joins with a host credential (--relay-credential: an OIDC sign-in's, here one
      # --credential-env supplies, bound to the relay's origin by a policy line relay_pair.py
      # writes), and dials again when the relay closes its connection.
      add_test(NAME arisrvx_auth_credential
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_auth_relay} ${_auth_client}
                       --client-credential=relaytok=staff-token-0123456789
                       "--client-arg=${_srv_tests}/auth_credential.ari")
      list(APPEND _call_tests arisrvx_auth_staff arisrvx_auth_credential)

      # The read_scope hook (S6, §6.5.6): tests/scope_service.py admits bob, who reads svc.public
      # and his projects; tests/scope_user.ari sees a project's subtree arrive as he joins it, go
      # as he leaves it, and only the renames of what he reads. Over each plane.
      set(_scope_relay --relay-arg=--python "--relay-arg=${_srv_tests}/scope_service.py"
                       --relay-arg=--doc "--relay-arg=${_srv_tests}/scope_server.ari"
                       --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                       --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                       --relay-arg=--ws-listen --relay-arg=127.0.0.1:0)
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _scope_relay "--relay-arg=${_a}")
      endforeach()
      foreach(_scheme IN LISTS _srv_schemes)
        set(_name arisrvx_read_scope)
        if(_scheme STREQUAL "ws")
          set(_name arisrvx_read_scope_ws)
        endif()
        add_test(NAME ${_name}
                 COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                         --scheme ${_scheme} ${_scope_relay} ${_auth_client}
                         "--expect=read_scope hook bounds what each principal reads"
                         "--expect=re-scoped principal 'bob' \\(1 connection"
                         --client-env=CVC_ARIADNE_ROOM_TOKEN=user-token-0123456789
                         "--client-arg=${_srv_tests}/scope_user.ari")
        list(APPEND _call_tests ${_name})
      endforeach()
      ari_document_tests_cover(tests/call_client.ari BY arisrvx_room_call_grpc)
      ari_document_tests_cover(tests/call_link_client.ari BY arisrvx_room_call_link)
      ari_document_tests_cover(tests/call_unavailable.ari BY arisrv_room_call_unavailable)
      ari_document_tests_cover(tests/client_programs.ari BY arisrv_room_call_program)
      ari_document_tests_cover(tests/mounted_apps.ari BY arisrvx_mounted_apps_relay_grpc)
      ari_document_tests_cover(tests/auth_staff.ari BY arisrvx_auth_staff)
      ari_document_tests_cover(tests/auth_user.ari BY arisrvx_auth_refuses_wrong)
      ari_document_tests_cover(tests/auth_credential.ari BY arisrvx_auth_credential)
      ari_document_tests_cover(tests/scope_user.ari BY arisrvx_read_scope)
    endif()
    # The end-to-end test (S7, §6.5.8): tests/echo_service.py is a whole service, an HTTP route
    # and an export over one function, an authenticate hook with a fixed test token, the echo
    # subtree its document publishes, and a read scope of echo.public. tests/echo_client.ari joins
    # with the token, calls the export (its reply and progress), reads what it wrote, is not sent
    # echo.private, and fetches the route (--client-net-asgi).
    set(_echo_client ari)
    if(TARGET arix)
      set(_echo_client arix)
    endif()
    if(TARGET ${_echo_client})
      set(_echo_relay --relay-arg=--python "--relay-arg=${_srv_tests}/echo_service.py"
                      --relay-arg=--doc "--relay-arg=${_srv_tests}/echo_service.ari"
                      --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                      --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                      --relay-arg=--ws-listen --relay-arg=127.0.0.1:0)
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _echo_relay "--relay-arg=${_a}")
      endforeach()
      add_test(NAME arisrvx_echo_service
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx>
                       --client $<TARGET_FILE:${_echo_client}> --scheme grpc ${_echo_relay}
                       --client-only --client-net-asgi --client-arg=--relay-room
                       --client-arg=ctest --client-env=CVC_ARIADNE_ROOM_TOKEN=echo-token-0123456789
                       "--client-arg=${_srv_tests}/echo_client.ari")
      list(APPEND _call_tests arisrvx_echo_service)
      ari_document_tests_cover(tests/echo_client.ari BY arisrvx_echo_service)
    endif()
    if(TARGET arix AND CVC_ENABLE_WS)
      add_test(NAME arisrvx_room_call_ws_arix
               COMMAND ${_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:arix>
                       --scheme ws ${_call_relay} "--expect=room-call explode from arix_[a-z0-9]+ raised"
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/call_client.ari")
      list(APPEND _call_tests arisrvx_room_call_ws_arix)
    endif()
    cvc_ariadne_python_test_properties(${_x_tests} ${_call_tests})
    set(_call_skip "No module named '(fastapi|uvicorn|starlette)';built without yaml-cpp;needs pycvc beside arisrvx;no pycvc to convert")
    set_tests_properties(${_x_tests} ${_call_tests} PROPERTIES
                         SKIP_REGULAR_EXPRESSION "${_call_skip}" TIMEOUT 120)
    if(TEST arisrvx_room_call_wss)
      set_tests_properties(arisrvx_room_call_wss PROPERTIES
                           SKIP_REGULAR_EXPRESSION "${_call_skip}${_wss_skip}")
    endif()
  endif()

  # Client identity (docs/roadmap/ARISRV_IDENTITY.md, ID1): stock arisrv keeps a record of each
  # client, answers server.whoami and server.set itself, owns profile.name (room-join asks for
  # it), and never sends a client arisrv.clients. tests/relay_pair.py runs the relay and the
  # client, as the room-call tests do; it needs only a Python to run it, not arisrvx. Only pycvc
  # and arisrvx look Python up, so a build with neither (CI's gRPC job) finds an interpreter here,
  # or these tests, rcon's among them, would silently not exist.
  if(TARGET ari AND NOT Python3_EXECUTABLE)
    find_package(Python3 QUIET COMPONENTS Interpreter)
  endif()
  if(TARGET ari AND NOT Python3_EXECUTABLE)
    message(STATUS "arisrv: the client identity and rcon tests are off: no Python interpreter "
                   "to run tests/relay_pair.py")
  endif()
  if(TARGET ari AND Python3_EXECUTABLE)
    set(_id_pair "${Python3_EXECUTABLE}" "${_srv_tests}/relay_pair.py")
    set(_id_relay --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                  --relay-arg=127.0.0.1:0 --relay-arg=--media-listen --relay-arg=127.0.0.1:0
                  --relay-arg=--ws-listen --relay-arg=127.0.0.1:0)
    foreach(_scheme IN LISTS _srv_schemes)
      add_test(NAME arisrv_identity_${_scheme}
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       --scheme ${_scheme} ${_id_relay} --client-only --client-arg=--relay-room
                       --client-arg=ctest "--client-arg=${_srv_tests}/identity_client.ari")
      set_tests_properties(arisrv_identity_${_scheme} PROPERTIES
                           ENVIRONMENT "PYTHONIOENCODING=utf-8"
                           SKIP_REGULAR_EXPRESSION "built without yaml-cpp" TIMEOUT 120)
    endforeach()
    # wss:// natively (transfix/libcvc#2093). tests/relay_pair.py --scheme wss ends TLS in front of
    # the relay's WebSocket port with the test certificate (tests/tls), upgrading /relay-ws alone,
    # as a site's reverse proxy publishes a relay behind its 443.
    # - arisrv_identity_wss: with the relay's CA (--relay-ca) the client joins at the path and its
    #   calls and their answers cross as over ws://.
    # - arisrv_relay_wss_needs_its_ca: without it the system's roots refuse the certificate, and
    #   the join fails the load saying why.
    # - arisrv_relay_wss_optional_untrusted: an optional block (tests/relay_wss_untrusted.ari) runs
    #   on, its relay.status saying why the relay is unreachable.
    # - arisrv_relay_wss_block_ca: a relay: block's own url: and ca: join, with no --relay
    #   (tests/relay_wss_block.ari.in, written with the relay's port).
    # - arisrv_relay_ca_empty: an empty --relay-ca is refused, as a block's empty ca: is (for
    #   wss:// it would be the system's roots).
    if(CVC_ENABLE_WS)
      set(_id_wss --scheme wss --host localhost "--wss-cert=${_srv_tests}/tls/localhost.pem"
                  "--wss-key=${_srv_tests}/tls/localhost.key")
      set(_untrusted "could not reach wss://localhost:[0-9]+/relay-ws: the relay's certificate failed verification: SSL certificate problem")
      add_test(NAME arisrv_identity_wss
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       ${_id_wss} ${_id_relay} --client-only --client-arg=--relay-room
                       --client-arg=ctest --client-arg=--relay-ca
                       "--client-arg=${_srv_tests}/tls/ca.pem"
                       "--client-arg=${_srv_tests}/identity_client.ari")
      add_test(NAME arisrv_relay_wss_needs_its_ca
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       ${_id_wss} ${_id_relay} --client-only --client-status 1
                       "--client-expect=relay: ${_untrusted}" --client-arg=--relay-room
                       --client-arg=ctest "--client-arg=${_srv_tests}/identity_client.ari")
      add_test(NAME arisrv_relay_wss_optional_untrusted
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       ${_id_wss} ${_id_relay} --client-only
                       "--client-expect=relay: ${_untrusted}.*: running without a relay; dialing again"
                       "--client-expect=relay_wss_untrusted: at init relay.status unreachable: ${_untrusted}"
                       "--client-expect=relay_wss_untrusted: room-call is unavailable"
                       "--client-arg=${_srv_tests}/relay_wss_untrusted.ari")
      add_test(NAME arisrv_relay_wss_block_ca
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                       ${_id_wss} ${_id_relay} --client-only
                       "--client-doc=${_srv_tests}/relay_wss_block.ari.in"
                       "--client-expect=relay_wss_block: at init relay.status joined"
                       "--client-expect=relay_wss_block: joined, relay.joins 1, and the relay answered the call")
      set_tests_properties(arisrv_identity_wss arisrv_relay_wss_needs_its_ca
                           arisrv_relay_wss_optional_untrusted arisrv_relay_wss_block_ca PROPERTIES
                           ENVIRONMENT "PYTHONIOENCODING=utf-8"
                           SKIP_REGULAR_EXPRESSION "built without yaml-cpp${_wss_skip}"
                           TIMEOUT 120)
      file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/empty_ca.pem" "")
      add_test(NAME arisrv_relay_ca_empty
               COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:ari>
                       "-DARGS=test@@--relay@@wss://127.0.0.1:9/relay-ws@@--relay-ca@@${CMAKE_CURRENT_BINARY_DIR}/empty_ca.pem@@${_srv_tests}/relay_required.ari"
                       -DSTATUS=1 "-DEXPECT1=--relay-ca: cannot read '[^']*empty_ca\\.pem'"
                       "-DREJECT=relay_required: at init" -P "${_srv_tests}/run_arisrv.cmake")
      set_tests_properties(arisrv_relay_ca_empty PROPERTIES
                           SKIP_REGULAR_EXPRESSION "built without FTXUI;built without yaml-cpp"
                           TIMEOUT 90)
    endif()
    # The guest password (ID2): a relay with --guest-password-file admits a client that sends the
    # password's hash (CVC_ARIADNE_GUEST_PASSWORD, here with spaces in it) and refuses one that
    # doesn't, before it is sent anything.
    set(_id_guest --relay-arg=--guest-password-file
                  "--relay-arg=${_srv_tests}/guest_password.txt")
    add_test(NAME arisrv_guest_password
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} ${_id_guest} --client-only
                     "--client-env=CVC_ARIADNE_GUEST_PASSWORD=correct horse battery staple"
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/guest_client.ari")
    add_test(NAME arisrv_guest_password_refuses
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} ${_id_guest} --client-only --client-status 1
                     "--client-expect=refused this host \\(unauthenticated"
                     "--client-env=CVC_ARIADNE_GUEST_PASSWORD=wrong horse battery staple"
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/guest_client.ari")
    # Ids and names across a restart (2.10, D9): a relay given --identity-salt-file and
    # --clients-file saves a client's name; a second relay with the same files restores it. Three
    # tests in order: clear the files, the first run, the second.
    set(_id_kept "${CMAKE_CURRENT_BINARY_DIR}/identity_kept")
    set(_id_kept_files "--relay-arg=--identity-salt-file" "--relay-arg=${_id_kept}/salt"
                       "--relay-arg=--clients-file" "--relay-arg=${_id_kept}/clients")
    add_test(NAME arisrv_identity_kept_clear COMMAND ${CMAKE_COMMAND} -E rm -rf "${_id_kept}")
    set_tests_properties(arisrv_identity_kept_clear PROPERTIES
                         FIXTURES_SETUP arisrv_identity_kept_clear)
    add_test(NAME arisrv_identity_kept_save
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} ${_id_kept_files} --client-only
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/identity_kept_save.ari")
    set_tests_properties(arisrv_identity_kept_save PROPERTIES
                         FIXTURES_REQUIRED arisrv_identity_kept_clear
                         FIXTURES_SETUP arisrv_identity_kept
                         ENVIRONMENT "PYTHONIOENCODING=utf-8" TIMEOUT 120)
    add_test(NAME arisrv_identity_kept_restore
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} ${_id_kept_files} --relay-arg=--rcon-password-file
                     "--relay-arg=${_srv_tests}/rcon_password.txt" --client-only
                     "--expect=clients: 1 restored from" --client-arg=--relay-room
                     --client-arg=ctest "--client-arg=${_srv_tests}/identity_kept_restore.ari")
    set_tests_properties(arisrv_identity_kept_restore PROPERTIES
                         FIXTURES_REQUIRED arisrv_identity_kept
                         ENVIRONMENT "PYTHONIOENCODING=utf-8" TIMEOUT 120)
    # rcon (ID3): server.rcon makes the caller's connection an admin (on the loopback, without
    # TLS), and only then do the admin's server.* calls answer.
    add_test(NAME arisrv_rcon
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} --relay-arg=--rcon-password-file
                     "--relay-arg=${_srv_tests}/rcon_password.txt" --client-only
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/rcon_client.ari")
    # A world's rate changed while the relay runs (ARIADNE_WORLDS.md section 18.9): an admin's
    # server.sim-hz 60 builds the holon again at 60 Hz at the next pass, the client staying joined.
    add_test(NAME arisrv_sim_hz
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} --relay-arg=--rcon-password-file
                     "--relay-arg=${_srv_tests}/rcon_password.txt" --client-only
                     "--expect=clock: 60 Hz \\(was 120; server.sim-hz\\): the world restarted"
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/sim_hz_client.ari")
    # Each client's limits (ID4): an admin's server.limits for a client refuses it programs, or
    # lowers their steps, from its next program on (the relay's document caps them at 5000).
    add_test(NAME arisrv_client_limits
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} --relay-arg=--rcon-password-file
                     "--relay-arg=${_srv_tests}/rcon_password.txt" --relay-arg=--doc
                     "--relay-arg=${_srv_tests}/client_programs_server.ari" --client-only
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/client_limits.ari")
    # An admin regenerates the relay's world (ARIADNE_WORLDS section 18.8, GB5): server.regenerate
    # is refused before server.rcon, and after it the relay's generated world is made again.
    add_test(NAME arisrv_world_regenerate
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} --relay-arg=--rcon-password-file
                     "--relay-arg=${_srv_tests}/rcon_password.txt" --relay-arg=--doc
                     "--relay-arg=${_srv_tests}/world_regen_server.ari" --client-only
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/world_regen_client.ari")
    # An admin changes the room's rules while it runs (ARIADNE_WORLDS section 3, WD2):
    # server.rules is refused before server.rcon; after it, a world: block that holds is taken on
    # top of the rules in force, at an activation tick, and reaches the client's tree.
    add_test(NAME arisrv_rules
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} --relay-arg=--rcon-password-file
                     "--relay-arg=${_srv_tests}/rcon_password.txt" --client-only
                     --client-arg=--relay-room --client-arg=ctest
                     "--client-arg=${_srv_tests}/rules_client.ari")
    # relay.status is set before init: runs (transfix/libcvc#2031): "joined" for a join made at
    # the load (a room token's, optional or not), "dialing" for one begun there and made from the
    # frames (a credential's). And an optional block's relay that is not there
    # yet: the host warns and runs the document, which finds it unreachable and room-call
    # unavailable; once the host has warned, tests/relay_after.py starts the relay on that port,
    # and the host dials it again and joins.
    set(_relay_token --relay-arg=--room-token-file "--relay-arg=${_srv_tests}/relay_room_token.txt")
    add_test(NAME arisrv_relay_required_joined
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} ${_relay_token} --client-only
                     --client-env=CVC_ARIADNE_ROOM_TOKEN=relay-test-token-0123456789
                     "--client-expect=relay_required: at init relay.status joined"
                     "--client-expect=relay_required: joined, relay.joins 1"
                     "--client-arg=${_srv_tests}/relay_required.ari")
    add_test(NAME arisrv_relay_required_credential
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} ${_relay_token} --client-only
                     --client-credential=relaytok=relay-test-token-0123456789
                     "--client-expect=relay_required: at init relay.status dialing"
                     "--client-expect=relay_required: joined, relay.joins 1"
                     "--client-arg=${_srv_tests}/relay_required.ari")
    add_test(NAME arisrv_relay_optional_joined
             COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     --scheme grpc ${_id_relay} --client-only
                     "--client-expect=relay_optional: at init relay.status joined"
                     "--client-expect=relay_optional: joined, relay.joins 1"
                     "--client-arg=${_srv_tests}/relay_optional.ari")
    add_test(NAME arisrv_relay_optional_late
             COMMAND "${Python3_EXECUTABLE}" "${_srv_tests}/relay_after.py"
                     --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:ari>
                     "--after=relay: could not reach grpc://127\\.0\\.0\\.1:[0-9]+: running without a relay"
                     --relay-arg=--room --relay-arg=ctest --relay-arg=--state-listen
                     "--relay-arg=127.0.0.1:{port}" --relay-arg=--media-listen
                     --relay-arg=127.0.0.1:0 --relay-arg=--ws-listen --relay-arg=127.0.0.1:0
                     --client-arg=--timeout --client-arg=100
                     "--client-arg=${_srv_tests}/relay_optional.ari"
                     "--client-expect=relay: could not reach grpc://127\\.0\\.0\\.1:[0-9]+: running without a relay; dialing again"
                     "--client-expect=relay_optional: at init relay.status unreachable: could not reach"
                     "--client-expect=relay: joined grpc://127\\.0\\.0\\.1:[0-9]+ \\(room ctest\\)"
                     "--client-expect=relay_optional: joined, relay.joins 1, and the relay answered"
                     --timeout 110)
    set_tests_properties(arisrv_guest_password arisrv_guest_password_refuses arisrv_rcon
                         arisrv_sim_hz arisrv_client_limits arisrv_world_regenerate arisrv_rules
                         arisrv_relay_required_joined arisrv_relay_required_credential
                         arisrv_relay_optional_joined arisrv_relay_optional_late PROPERTIES
                         ENVIRONMENT "PYTHONIOENCODING=utf-8"
                         SKIP_REGULAR_EXPRESSION "built without yaml-cpp" TIMEOUT 120)
    # rcon's role in arisrvx (ID3): a connection rcon made an admin has the role admin in
    # ctx.principal, so tests/rcon_service.py's @export(roles=["admin"]) answers it; before rcon,
    # and from the same client's next connection, it is forbidden.
    if(TARGET arisrvx)
      set(_id_rcon_relay --relay-arg=--python "--relay-arg=${_srv_tests}/rcon_service.py"
                         --relay-arg=--rcon-password-file
                         "--relay-arg=${_srv_tests}/rcon_password.txt")
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _id_rcon_relay "--relay-arg=${_a}")
      endforeach()
      add_test(NAME arisrvx_rcon_admin_role
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_id_relay} ${_id_rcon_relay} --client-only
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/rcon_admin.ari")
      cvc_ariadne_python_test_properties(arisrvx_rcon_admin_role)
      set_tests_properties(arisrvx_rcon_admin_role PROPERTIES
                           SKIP_REGULAR_EXPRESSION "No module named '(fastapi|uvicorn|starlette)';built without yaml-cpp;needs pycvc beside arisrvx;no pycvc to convert"
                           TIMEOUT 120)
      # A program's connections in the client list (ID5b, ID4c): tests/clients_program_service.py
      # opens them through host.clients as an NMDC hub would, the admin lists them, and
      # server.kick and server.ban reach them through the program's closer.
      set(_id_clients_relay --relay-arg=--python
                            "--relay-arg=${_srv_tests}/clients_program_service.py"
                            --relay-arg=--rcon-password-file
                            "--relay-arg=${_srv_tests}/rcon_password.txt")
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _id_clients_relay "--relay-arg=${_a}")
      endforeach()
      add_test(NAME arisrvx_clients_program
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_id_relay} ${_id_clients_relay} --client-only
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/clients_program.ari")
      cvc_ariadne_python_test_properties(arisrvx_clients_program)
      set_tests_properties(arisrvx_clients_program PROPERTIES
                           SKIP_REGULAR_EXPRESSION "No module named '(fastapi|uvicorn|starlette)';built without yaml-cpp;needs pycvc beside arisrvx;no pycvc to convert"
                           TIMEOUT 120)
      # A guest password through the authenticate hook (ID4c): tests/guest_hook_service.py admits a
      # connection whose bearer host.guest_password_ok accepts (the relay compares it), and
      # refuses a wrong one.
      set(_id_guest_hook --relay-arg=--python "--relay-arg=${_srv_tests}/guest_hook_service.py")
      foreach(_a IN LISTS CVC_ARIADNE_PYTHON_TEST_PATH)
        list(APPEND _id_guest_hook "--relay-arg=${_a}")
      endforeach()
      add_test(NAME arisrvx_guest_password_hook
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_id_relay} ${_id_guest} ${_id_guest_hook} --client-only
                       "--client-env=CVC_ARIADNE_GUEST_PASSWORD=correct horse battery staple"
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/guest_hook.ari")
      add_test(NAME arisrvx_guest_password_hook_refuses
               COMMAND ${_id_pair} --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:ari>
                       --scheme grpc ${_id_relay} ${_id_guest} ${_id_guest_hook} --client-only
                       --client-status 1 "--client-expect=refused this host \\(unauthenticated"
                       "--client-env=CVC_ARIADNE_GUEST_PASSWORD=wrong horse battery staple"
                       --client-arg=--relay-room --client-arg=ctest
                       "--client-arg=${_srv_tests}/guest_hook.ari")
      cvc_ariadne_python_test_properties(arisrvx_guest_password_hook)
      cvc_ariadne_python_test_properties(arisrvx_guest_password_hook_refuses)
      set_tests_properties(arisrvx_guest_password_hook arisrvx_guest_password_hook_refuses
                           PROPERTIES
                           SKIP_REGULAR_EXPRESSION "No module named '(fastapi|uvicorn|starlette)';built without yaml-cpp;needs pycvc beside arisrvx;no pycvc to convert"
                           TIMEOUT 120)
      ari_document_tests_cover(tests/rcon_admin.ari BY arisrvx_rcon_admin_role)
      ari_document_tests_cover(tests/clients_program.ari BY arisrvx_clients_program)
      ari_document_tests_cover(tests/guest_hook.ari BY arisrvx_guest_password_hook)
    endif()
    ari_document_tests_cover(tests/identity_client.ari BY arisrv_identity_grpc)
    ari_document_tests_cover(tests/identity_kept_save.ari BY arisrv_identity_kept_save)
    ari_document_tests_cover(tests/identity_kept_restore.ari BY arisrv_identity_kept_restore)
    ari_document_tests_cover(tests/guest_client.ari BY arisrv_guest_password)
    ari_document_tests_cover(tests/rcon_client.ari BY arisrv_rcon)
    ari_document_tests_cover(tests/sim_hz_client.ari BY arisrv_sim_hz)
    ari_document_tests_cover(tests/client_limits.ari BY arisrv_client_limits)
    ari_document_tests_cover(tests/world_regen_client.ari BY arisrv_world_regenerate)
    ari_document_tests_cover(tests/rules_client.ari BY arisrv_rules)
  endif()

  # Call rooms (docs/roadmap/ARIADNE_CALLS.md §2, CR1) end to end through stock arisrv:
  # tests/calls_e2e.py has tests/calls_e2e.cpp write a test TX.WTF key set, starts arisrv with
  # --call-keys on loopback ports, and runs the client against it: two members of one call (one
  # over gRPC, one over the WebSocket) and one of another, admitted by tokens it mints, and a client
  # of the main room. Nothing crosses between the rooms; an expired and a forged token are refused;
  # server.calls and server.clients show the calls; a room is dropped after its grace; SIGHUP
  # reloads the keys; and the relay never logs a token.
  if(NOT Python3_EXECUTABLE)
    find_package(Python3 QUIET COMPONENTS Interpreter)
  endif()
  if(CVC_ENABLE_WS AND Python3_EXECUTABLE)
    add_executable(arisrv_calls_e2e tests/calls_e2e.cpp)
    target_link_libraries(arisrv_calls_e2e PRIVATE cvc)
    # With ari, an ari document then opens call links itself (CR2, ARIADNE_CALLS.md §3.1):
    # tests/relay_links_client.ari.
    set(_calls_ari)
    if(TARGET ari)
      set(_calls_ari --ari $<TARGET_FILE:ari> --ari-doc "${_srv_tests}/relay_links_client.ari")
    endif()
    add_test(NAME arisrv_calls
             COMMAND "${Python3_EXECUTABLE}" "${_srv_tests}/calls_e2e.py"
                     --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:arisrv_calls_e2e>
                     ${_calls_ari})
    set_tests_properties(arisrv_calls PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
    if(TARGET ari)
      ari_document_tests_cover(tests/relay_links_client.ari BY arisrv_calls)
    endif()
    # Under arisrvx a call room's byte streams are not the program's: tests/call_stream_hooks.py
    # refuses every stream but one tag, and its hooks hear the main room's streams and never the
    # one between two members of a call.
    if(TARGET arisrvx)
      add_test(NAME arisrvx_calls_stream_hooks
               COMMAND "${Python3_EXECUTABLE}" "${_srv_tests}/calls_e2e.py"
                       --relay $<TARGET_FILE:arisrvx> --client $<TARGET_FILE:arisrv_calls_e2e>
                       --program "${_srv_tests}/call_stream_hooks.py")
      set_tests_properties(arisrvx_calls_stream_hooks PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
    endif()
    # With --call-keys, call-* names the call rooms: a main room of that name is refused.
    # tests/call_keys.json is the test-only key of the TX.WTF interop vector.
    add_test(NAME arisrv_calls_room_name
             COMMAND ${CMAKE_COMMAND} -DARISRV=$<TARGET_FILE:arisrv>
                     "-DARGS=--room@@call-x@@--call-keys@@${_srv_tests}/call_keys.json@@--call-issuer@@https://txwtf.test@@--call-audience@@wss://relay.test"
                     -DSTATUS=2 "-DEXPECT1=call-[*] names the call rooms"
                     -P "${_srv_tests}/run_arisrv.cmake")
  endif()

  # --tls-cert and --tls-key replaced while the relay serves (transfix/libcvc#1656):
  # tests/tls_reload.py starts arisrv with tests/tls' first pair and --call-keys, and
  # tests/tls_reload_client.cpp's two clients join over grpcs:// and stay. SIGHUP after the files
  # are replaced, and a change to them with no signal, each give new handshakes on both planes the
  # new certificate (the relay naming its expiry) and keep the clients' links; the same SIGHUP
  # reloads --call-keys. A key that is not the certificate's, and a certificate cut short, keep the
  # pair in use, with a line saying why. arisrvx_tls_reload: the same through arisrvx.
  if(Python3_EXECUTABLE)
    add_executable(arisrv_tls_reload_client tests/tls_reload_client.cpp)
    target_link_libraries(arisrv_tls_reload_client PRIVATE cvc)
    set(_tls_reload_ws)
    if(CVC_ENABLE_WS)
      set(_tls_reload_ws --ws)
    endif()
    add_test(NAME arisrv_tls_reload
             COMMAND "${Python3_EXECUTABLE}" "${_srv_tests}/tls_reload.py"
                     --relay $<TARGET_FILE:arisrv> --client $<TARGET_FILE:arisrv_tls_reload_client>
                     --tls "${_srv_tests}/tls" --call-keys "${_srv_tests}/call_keys.json"
                     ${_tls_reload_ws})
    set_tests_properties(arisrv_tls_reload PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
    if(TARGET arisrvx)
      add_test(NAME arisrvx_tls_reload
               COMMAND "${Python3_EXECUTABLE}" "${_srv_tests}/tls_reload.py"
                       --relay $<TARGET_FILE:arisrvx>
                       --client $<TARGET_FILE:arisrv_tls_reload_client> --tls "${_srv_tests}/tls"
                       --call-keys "${_srv_tests}/call_keys.json" ${_tls_reload_ws})
      set_tests_properties(arisrvx_tls_reload PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
    endif()
  endif()
endif()
