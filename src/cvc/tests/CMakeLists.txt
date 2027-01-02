# Unit tests for libcvc library
cmake_minimum_required(VERSION 3.15)

# Test executables
add_executable(app_test app_test.cpp)
add_executable(thread_pool_test thread_pool_test.cpp)
# The OS thread and process classes (PR-9): an executable of its own, since a process class can't
# be undone unprivileged on Linux.
add_executable(thread_class_test thread_class_test.cpp)
add_executable(text_test text_test.cpp)
add_executable(ariadne_loader_test ariadne_loader_test.cpp)
add_executable(ariadne_schema_test ariadne_schema_test.cpp)
# UI themes, the model (docs/roadmap/ARIADNE_THEMES.md, TH1).
add_executable(ariadne_ui_theme_test ariadne_ui_theme_test.cpp)
# The look in the core (ARIADNE_THEMES.md section 4, TH2).
add_executable(ariadne_appearance_test ariadne_appearance_test.cpp)
# ACV-4 document coverage, parse layer (doc_coverage.h): the loader's records, the static walk, lcov.
add_executable(ariadne_doc_coverage_test ariadne_doc_coverage_test.cpp)
# ari fmt (fmt.h, docs/CLEW.md): a document's programs written again, or converted to or from clew.
add_executable(ariadne_fmt_test ariadne_fmt_test.cpp)
add_executable(ariadne_doc_fetch_test ariadne_doc_fetch_test.cpp)
add_executable(ariadne_scene_tf_test ariadne_scene_tf_test.cpp)
add_executable(ariadne_runtime_test ariadne_runtime_test.cpp)
add_executable(ariadne_scene_world_test ariadne_scene_world_test.cpp)
# AriadneWorldGym.ThePlantsAreModelsATwinReplays replays the dynamic4w plant (built with
# -ffp-contract=off) with its model called inline here, bit for bit: build it the same way, or clang
# contracts this copy into FMAs on aarch64 (the macOS arm64 lanes) and the last bits differ.
if(NOT MSVC)
  set_source_files_properties(ariadne_scene_world_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(ariadne_scene_world_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(ariadne_scene_quality_test ariadne_scene_quality_test.cpp)
# The scene as a neutral node tree for a renderer with no cvcGL (scene_mirror.h), and the camera
# rig (camera_rig.h) and pose binding (physics/pose_binding.h) it shares with cvcGL.
add_executable(ariadne_scene_mirror_test ariadne_scene_mirror_test.cpp)
add_executable(ariadne_camera_rig_test ariadne_camera_rig_test.cpp)
add_executable(physics_pose_binding_test physics_pose_binding_test.cpp)
# A document's swarm of navigating vehicles, run headless (scene_swarm.h).
add_executable(ariadne_scene_swarm_test ariadne_scene_swarm_test.cpp)
add_executable(ariadne_server_document_test ariadne_server_document_test.cpp)
add_executable(ariadne_bind_test ariadne_bind_test.cpp)
add_executable(ariadne_ftxui_test ariadne_ftxui_test.cpp)
add_executable(ariadne_deep_nesting_test ariadne_deep_nesting_test.cpp)
# Asks and grants, input, signals and argv of mounted documents (ARIADNE_SHELL.md 4.5, 4.6).
add_executable(ariadne_grants_test ariadne_grants_test.cpp)
# What a mount adds to the menus that load it, shared settings, asking and withdrawing (4.5, 4.7, 4.8).
add_executable(ariadne_contributes_test ariadne_contributes_test.cpp)
add_executable(ariadne_chart_test ariadne_chart_test.cpp)
add_executable(ariadne_heatmap_test ariadne_heatmap_test.cpp)
# The canvas widget in the core (docs/roadmap/ARIADNE_CANVAS.md, CV2): its list read where it was
# written, the pointer in canvas units, pick: and pointer:, the text form, the loader.
add_executable(ariadne_canvas_test ariadne_canvas_test.cpp)
# The canvas's geometry layer (docs/roadmap/ARIADNE_CANVAS.md, CV1), with its raster goldens:
# built without FMA contraction, as the library's canvas sources are.
add_executable(ariadne_canvas_geometry_test ariadne_canvas_geometry_test.cpp)
if(NOT MSVC)
  set_source_files_properties(ariadne_canvas_geometry_test.cpp
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
# canvas_bench (plain main()): the canvas builder's work and time a frame (ARIADNE_CANVAS.md 13.4,
# CV1b): times printed, never asserted.
add_executable(canvas_bench canvas_bench.cpp)
# Tierwall's arena kernel (docs/roadmap/ARIADNE_CANVAS_CV10.md 7.9, BK1): the rules, the step, the
# codec and the levels. Built without FMA contraction, as the kernel's sources are.
add_executable(arena_test arena_test.cpp)
add_executable(arena_levels_test arena_levels_test.cpp)
if(NOT MSVC)
  set_source_files_properties(arena_test.cpp arena_levels_test.cpp
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(arena_test.cpp arena_levels_test.cpp
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
# arena_bench (plain main()): the arena step's time with 8 balls, 96 bricks and 4 paddles, and a
# 16-step replay (ARIADNE_CANVAS_CV10.md 10.4, BK1): times printed, never asserted.
add_executable(arena_bench arena_bench.cpp)
add_executable(ariadne_settings_test ariadne_settings_test.cpp)
add_executable(ariadne_term_graphics_test ariadne_term_graphics_test.cpp)
add_executable(ariadne_media_test ariadne_media_test.cpp)
add_executable(ariadne_files_test ariadne_files_test.cpp)
add_executable(ariadne_host_test ariadne_host_test.cpp)
add_executable(ariadne_requires_test ariadne_requires_test.cpp)
add_executable(ariadne_registries_test ariadne_registries_test.cpp)
add_executable(multi_app_integration_test multi_app_integration_test.cpp)
add_executable(ariadne_script_engine_test ariadne_script_engine_test.cpp)
add_executable(ariadne_stream_view_test ariadne_stream_view_test.cpp)
add_executable(x11_macro_headers_test x11_macro_headers_test.cpp)
add_executable(net_http_client_test net_http_client_test.cpp)
# Ariadne data (cvc/ariadne/data.h) and the archive reader it unpacks with (cvc/utility/archive.h).
add_executable(ariadne_data_test ariadne_data_test.cpp)
add_executable(ariadne_world_dataset_test ariadne_world_dataset_test.cpp)
add_executable(net_ws_client_test net_ws_client_test.cpp)
add_executable(net_policy_test net_policy_test.cpp)
# End-to-end encrypted DMs (cvc/net/e2ee.h): e2ee.js's vectors replayed, and the e2ee-* verbs.
add_executable(e2ee_test e2ee_test.cpp)
add_executable(ariadne_e2ee_test ariadne_e2ee_test.cpp)
# Relay byte streams in a client (cvc/ariadne/conference/room_streams.h, RELAY_STREAMS.md X8b).
add_executable(ariadne_room_streams_test ariadne_room_streams_test.cpp)
# Their end-to-end encryption (cvc/state/relay_stream_e2ee.h, X9); also built as plain wasm for node
# (../CMakeLists.txt, CVC_BUILD_WASM_GUEST_TESTS).
add_executable(relay_stream_e2ee_test relay_stream_e2ee_test.cpp)
add_executable(call_frame_test call_frame_test.cpp)
add_executable(call_e2ee_test call_e2ee_test.cpp)
# The relay's stream table and its host's hooks (cvc/state/relay_streams.h, X8c).
add_executable(relay_streams_test relay_streams_test.cpp)
add_executable(net_oidc_test net_oidc_test.cpp)
# Call tokens and call rooms (docs/roadmap/ARIADNE_CALLS.md §2, CR1): the token, the relay's rooms
# without transports, and on both transports (gRPC and WebSocket, bridged).
add_executable(call_token_test call_token_test.cpp)
add_executable(call_rooms_test call_rooms_test.cpp)
# The network, credentials, end-to-end keys and sign-ins per principal (ARIADNE_SHELL.md 4.12).
add_executable(ariadne_net_principal_test ariadne_net_principal_test.cpp)
# A document's TCP and TLS sockets, the net-* verbs (ARIADNE_NET_ENGINE.md N5).
add_executable(ariadne_net_socket_test ariadne_net_socket_test.cpp)
# Application settings: the main window, taking it over, applications' pages (ARIADNE_SHELL.md 4.14).
add_executable(ariadne_main_window_test ariadne_main_window_test.cpp)
# The shell's settings kept across runs: the format, the owner-only file, a restart (ARIADNE_SHELL.md
# 4.13, SH16). The browser's store is ariadne_saved_settings_web_test (Emscripten, node).
add_executable(ariadne_saved_settings_test ariadne_saved_settings_test.cpp)
# An application's scene in the main view, without GL: front:, its menu, Escape held (ARIADNE_SHELL.md
# 4.4, SH6). cvcGL's side is cvcgl_ariadne_main_view.
add_executable(ariadne_main_view_test ariadne_main_view_test.cpp)
# Documents from links into the shell: .aria archives, pins, signatures, the cache (4.12, SH13).
add_executable(ariadne_aria_test ariadne_aria_test.cpp)
add_executable(ariadne_doc_link_test ariadne_doc_link_test.cpp)
# ... and opening them (4.12, 4.13, SH14): the sheet, the badge, the settings, request.open.
add_executable(ariadne_opening_test ariadne_opening_test.cpp)
# The RCSB component (cvc://components/mol/rcsb.ari) against a localhost stand-in for RCSB's
# services: searching, paging, looking an ID up and opening an entry into a dataset.
add_executable(mol_rcsb_test mol_rcsb_test.cpp)
# ... and the golden (4.12, SH15): the real shell opens signed archives a fixture feed links to,
# fetched over https from a localhost server with a certificate the test makes, GL-free and on
# FTXUI (cvcGL's cvcgl_shell_remote_golden draws the opened scene window).
add_executable(shell_remote_golden shell_remote_golden_test.cpp)
# docs/roadmap/ARIADNE_SHELL.md SH12: the sandbox around a document from a file or the network.
add_executable(ariadne_sandbox_test ariadne_sandbox_test.cpp)
# The connection engine (cvc/net/net_engine.h): it listens, so native only.
if(NOT EMSCRIPTEN)
  add_executable(net_engine_test net_engine_test.cpp)
  # SH17h (ARIADNE_SHELL_SH17.md 4.15): an application moved to another ari, over a TCP port on
  # loopback, so native only.
  add_executable(ariadne_ari_move_test ariadne_ari_move_test.cpp)
endif()
# docs/roadmap/ARIADNE_SHELL_SH17.md SH17a: a sandboxed application's own process (ari-sandbox and
# its launcher); SH17b: its pipe (state_transport_pipe) and the mount's state on it (the replica,
# the write gate, the latency test and the sh17.roundtrip bench). They start processes, so native
# only, and only where libcvc has sandbox processes (protobuf, src/cvc/CMakeLists.txt): without
# them ariadne_sandbox_test checks that a sandboxed document runs in process, "not isolated".
if(NOT EMSCRIPTEN AND CVC_SANDBOX_PROCESSES_ENABLED)
  add_executable(ariadne_sandbox_process_test ariadne_sandbox_process_test.cpp)
  add_executable(ariadne_sandbox_replica_test ariadne_sandbox_replica_test.cpp)
  add_executable(state_transport_pipe_test state_transport_pipe_test.cpp)
  # SH17c: its programs in its process (define/start, ticks, the call gate, has?, ps and kill).
  add_executable(ariadne_sandbox_programs_test ariadne_sandbox_programs_test.cpp)
  # SH17d: buffers in chunks across the pipe, both ways (4.6).
  add_executable(ariadne_sandbox_buffers_test ariadne_sandbox_buffers_test.cpp)
  # SH17d: a sandboxed mount's data decoded in its process, and what the shell refuses of it.
  add_executable(ariadne_sandbox_readers_test ariadne_sandbox_readers_test.cpp)
  # SH17d-7b: its players' media decoded in its process (ari-sandbox-test's scripted feed).
  add_executable(ariadne_sandbox_players_test ariadne_sandbox_players_test.cpp)
  # SH17f: a running application moved out to its own process (4.14).
  add_executable(ariadne_sandbox_move_test ariadne_sandbox_move_test.cpp)
  # The canvas of an application in its own process (ARIADNE_CANVAS.md section 7, CV2).
  add_executable(ariadne_sandbox_canvas_test ariadne_sandbox_canvas_test.cpp)
  # The arena of an application in its own process (ARIADNE_CANVAS_CV10.md 10.3, BK3b).
  add_executable(ariadne_sandbox_arena_test ariadne_sandbox_arena_test.cpp)
  # SH17e: the OS sandbox, and the probes that show what a confined process is refused (4.7).
  add_executable(ariadne_sandbox_confine_test ariadne_sandbox_confine_test.cpp)
  # SH17d-8: SH1's check of the shipped examples, each in a process of its own.
  add_executable(ariadne_sandbox_examples_test ariadne_sandbox_examples_test.cpp)
endif()
add_executable(uri_http_cache_test uri_http_cache_test.cpp)
add_executable(state_test state_test.cpp)
add_executable(state_lifetime_stress_test state_lifetime_stress_test.cpp)
add_executable(state_change_journal_test state_change_journal_test.cpp)
add_executable(state_subscription_router_test state_subscription_router_test.cpp)
add_executable(state_sync_adapter_test state_sync_adapter_test.cpp)
add_executable(state_blob_store_test state_blob_store_test.cpp)
add_executable(state_chunked_blob_test state_chunked_blob_test.cpp)
add_executable(state_compression_registry_test state_compression_registry_test.cpp)
add_executable(state_codec_registry_test state_codec_registry_test.cpp)
add_executable(state_replica_test state_replica_test.cpp)
add_executable(state_authority_map_test state_authority_map_test.cpp)
add_executable(state_cluster_shard_test state_cluster_shard_test.cpp)
add_executable(state_message_bus_test state_message_bus_test.cpp)
add_executable(state_peer_registry_test state_peer_registry_test.cpp)
add_executable(state_write_policy_test state_write_policy_test.cpp)
add_executable(state_identity_test state_identity_test.cpp)
add_executable(state_device_key_test state_device_key_test.cpp)
add_executable(media_rungs_test media_rungs_test.cpp)
add_executable(voice_mixer_test voice_mixer_test.cpp)
add_executable(voice_monitor_test voice_monitor_test.cpp)
add_executable(room_media_client_test room_media_client_test.cpp)
add_executable(fast_lane_test fast_lane_test.cpp)
add_executable(state_distributed_metrics_test state_distributed_metrics_test.cpp)
add_executable(state_delegation_manager_test state_delegation_manager_test.cpp)
add_executable(state_distributed_admin_test state_distributed_admin_test.cpp)
add_executable(state_cluster_membership_test state_cluster_membership_test.cpp)
add_executable(state_distributed_bench_test state_distributed_bench_test.cpp)
add_executable(state_message_test state_message_test.cpp)
add_executable(state_bounded_queue_test state_bounded_queue_test.cpp)
add_executable(state_transport_inproc_test state_transport_inproc_test.cpp)
add_executable(room_intrinsics_test room_intrinsics_test.cpp)
# state_transport_ipc is POSIX-only (UDS + poll); skip on Windows.
if(NOT WIN32)
  add_executable(state_transport_ipc_test state_transport_ipc_test.cpp)
  add_executable(state_reconnect_resilience_test state_reconnect_resilience_test.cpp)
endif()
add_executable(state_blob_transport_integration_test state_blob_transport_integration_test.cpp)
add_executable(state_distributed_delegation_integration_test state_distributed_delegation_integration_test.cpp)
add_executable(state_link_test state_link_test.cpp)
add_executable(state_send_message_test state_send_message_test.cpp)
add_executable(stream_test stream_test.cpp)
add_executable(stream_raster_test stream_raster_test.cpp)
add_executable(stream_to_image_test stream_to_image_test.cpp)
add_executable(state_link_cycles_test state_link_cycles_test.cpp)
add_executable(state_expiry_test state_expiry_test.cpp)
add_executable(state_interest_filter_test state_interest_filter_test.cpp)
add_executable(state_link_mode_test state_link_mode_test.cpp)
add_executable(state_writable_link_test state_writable_link_test.cpp)
add_executable(state_transparent_link_index_test state_transparent_link_index_test.cpp)
add_executable(state_sync_adapter_link_forwarding_test state_sync_adapter_link_forwarding_test.cpp)
add_executable(state_cross_cluster_link_test state_cross_cluster_link_test.cpp)
add_executable(state_link_bench_test state_link_bench_test.cpp)
add_executable(state_list_test state_list_test.cpp)
add_executable(state_deep_tree_test state_deep_tree_test.cpp)
if(CVC_STATE_MEMORY_MANAGER)
  add_executable(state_memory_manager_test state_memory_manager_test.cpp)
endif()
add_executable(state_exec_types_test state_exec_types_test.cpp)
add_executable(state_exec_parser_test state_exec_parser_test.cpp)
add_executable(state_exec_builtins_test state_exec_builtins_test.cpp)
add_executable(state_exec_evaluator_test state_exec_evaluator_test.cpp)
add_executable(state_exec_stackless_evaluator_test state_exec_stackless_evaluator_test.cpp)
add_executable(state_exec_codec_test state_exec_codec_test.cpp)
add_executable(state_exec_unicode_test state_exec_unicode_test.cpp)
add_executable(state_exec_stdlib_test state_exec_stdlib_test.cpp)
add_executable(state_exec_heap_test state_exec_heap_test.cpp)
add_executable(state_exec_grammar_test state_exec_grammar_test.cpp)
add_executable(state_exec_corpus_test state_exec_corpus_test.cpp)
add_executable(state_exec_coverage_test state_exec_coverage_test.cpp
                                         state_exec_coverage_report_test.cpp)
add_executable(state_exec_pegtl_test state_exec_pegtl_test.cpp)
add_executable(state_exec_async_test state_exec_async_test.cpp)
add_executable(async_lane_test async_lane_test.cpp)
add_executable(state_exec_scheduler_test state_exec_scheduler_test.cpp)
add_executable(state_exec_locks_test state_exec_locks_test.cpp)
add_executable(state_exec_priority_test state_exec_priority_test.cpp)
# The lock manager's table: its directed cases (state_exec_lock_table_test.cpp) and the model check
# (state_exec_locks_model_test.cpp), one executable with two authors (locks plan L1.2, L1.3).
add_executable(state_exec_locks_model_test state_exec_locks_model_test.cpp
                                           state_exec_lock_table_test.cpp)
# The intrinsics, and the snapshot verbs (state_exec_snapshot_verbs_test.cpp).
add_executable(state_exec_intrinsics_test state_exec_intrinsics_test.cpp
                                          state_exec_snapshot_verbs_test.cpp)
add_executable(state_exec_channel_flow_test state_exec_channel_flow_test.cpp)
add_executable(state_exec_stdio_test state_exec_stdio_test.cpp)
add_executable(stdio_edge_test stdio_edge_test.cpp)
add_executable(state_exec_coordinator_test state_exec_coordinator_test.cpp)
add_executable(state_exec_bench_test state_exec_bench_test.cpp)
add_executable(state_exec_integration_test state_exec_integration_test.cpp)
add_executable(state_exec_advanced_integration_test state_exec_advanced_integration_test.cpp)
add_executable(state_exec_gaps_test state_exec_gaps_test.cpp)
add_executable(state_exec_exceptions_test state_exec_exceptions_test.cpp)
add_executable(state_exec_async_calls_test state_exec_async_calls_test.cpp)
add_executable(state_exec_deep_data_test state_exec_deep_data_test.cpp)
add_executable(state_exec_data_steps_test state_exec_data_steps_test.cpp)
add_executable(state_exec_hazards_test state_exec_hazards_test.cpp)
# Threaded execution, Stage 1 (docs/STATE_EXEC_THREADED.md 8.2): execution groups and the pool.
add_executable(state_exec_groups_test state_exec_groups_test.cpp)
add_executable(exec_pool_test exec_pool_test.cpp)
add_executable(state_exec_router_test state_exec_router_test.cpp)
add_executable(state_exec_stress_test state_exec_stress_test.cpp)
add_executable(state_exec_moves_test state_exec_moves_test.cpp)
if(NOT WIN32)
  add_executable(state_exec_multiprocess_test state_exec_multiprocess_test.cpp)
endif()
# state_exec_bench (plain main()): the state_exec benchmark suite (docs/STATE_EXEC_BENCH.md). Its
# scenarios start OS threads (the app's pools, async lanes), which a single-threaded wasm build
# can't, so it is native-only.
if(NOT EMSCRIPTEN)
  add_executable(state_exec_bench state_exec_bench.cpp)
endif()
# relay_world_bench (plain main()): what the relay's world costs at its rate, as arisrv steps it
# (ARIADNE_WORLDS.md section 18.7). A relay never runs in a browser, so it is native-only.
if(NOT EMSCRIPTEN)
  add_executable(relay_world_bench relay_world_bench.cpp)
endif()
add_executable(state_delta_codec_test state_delta_codec_test.cpp)
add_executable(state_volume_codec_test state_volume_codec_test.cpp)
add_executable(state_brick_manifest_test state_brick_manifest_test.cpp)
add_executable(state_data_hydrator_test state_data_hydrator_test.cpp)
add_executable(state_node_telemetry_test state_node_telemetry_test.cpp)
add_executable(state_telemetry_aggregator_test state_telemetry_aggregator_test.cpp)
add_executable(file_state_blob_store_test file_state_blob_store_test.cpp)
add_executable(distributed_state_session_test distributed_state_session_test.cpp)
add_executable(state_large_tree_bench_test state_large_tree_bench_test.cpp)
add_executable(state_hash_partition_test state_hash_partition_test.cpp)
add_executable(state_hybrid_time_test state_hybrid_time_test.cpp)
add_executable(world_clock_test world_clock_test.cpp)
add_executable(clock_driver_test clock_driver_test.cpp)
add_executable(world_units_test world_units_test.cpp)
add_executable(physics_world_test physics_world_test.cpp)
add_executable(avatar_sim_test avatar_sim_test.cpp)
add_executable(holon_test holon_test.cpp)
add_executable(holon_sync_test holon_sync_test.cpp)
add_executable(arena_world_test arena_world_test.cpp)
# A document's arena, played alone (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.10, BK3b): on a bare app,
# and under a document's runtime.
add_executable(arena_host_test arena_host_test.cpp arena_host_runtime_test.cpp)
add_executable(arena_player_test arena_player_test.cpp)
add_executable(pose_stream_test pose_stream_test.cpp)
add_executable(state_link_stats_test state_link_stats_test.cpp)
add_executable(room_scene_test room_scene_test.cpp)
add_executable(world_rules_test world_rules_test.cpp)
add_executable(room_avatar_test room_avatar_test.cpp)
add_executable(room_chat_test room_chat_test.cpp)
add_executable(client_registry_test client_registry_test.cpp)
add_executable(room_aoi_test room_aoi_test.cpp)
add_executable(room_aoi_relay_test room_aoi_relay_test.cpp)
add_executable(physics_codec_test physics_codec_test.cpp)
add_executable(physics_field_test physics_field_test.cpp)
# The wake goldens (PhysicsFieldWake and PhysicsFieldWakeShore's CrossPlatformGoldenHash) take
# inputs computed here, such as the coast's distance 7 - x - 0.2 |y|. Under clang's default
# contraction on aarch64 (the macOS arm64 lanes) that distance fuses into an FMA and the golden
# moves. Build it without contraction, as the physics sources are. (In a Debug build the
# executable's own copy of an inline function is the one a shared libcvc calls: dyld keeps the
# first weak definition it loads. cvc/physics/types.h's dot(), which this file calls, rounds its
# products itself, so its copy here gives the field step's bits under any flags.)
if(NOT MSVC)
  set_source_files_properties(physics_field_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(physics_field_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(physics_hull_test physics_hull_test.cpp)
add_executable(physics_immersion_test physics_immersion_test.cpp)
# ImmersionDigest pins the columns of bodies whose poses are computed here: build without FMA
# contraction, as ocean_ewave_test.
if(NOT MSVC)
  set_source_files_properties(physics_immersion_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(physics_immersion_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(physics_boat_test physics_boat_test.cpp)
add_executable(physics_vehicle_test physics_vehicle_test.cpp)
add_executable(physics_energy_test physics_energy_test.cpp)
add_executable(nav_plant_test nav_plant_test.cpp)
add_executable(physics_plant_log_test physics_plant_log_test.cpp)
add_executable(physics_jolt_rollout_test physics_jolt_rollout_test.cpp)
add_executable(nav_dyn_bike_test nav_dyn_bike_test.cpp)
add_executable(nav_dyn_bike_dg_test nav_dyn_bike_dg_test.cpp)
add_executable(nav_dyn_4w_test nav_dyn_4w_test.cpp)
add_executable(nav_dyn_spin_test nav_dyn_spin_test.cpp)
add_executable(physics_dyn_contact_test physics_dyn_contact_test.cpp)
add_executable(nav_dyn_ph_full_test nav_dyn_ph_full_test.cpp)
add_executable(nav_potential_test nav_potential_test.cpp)
# nav_potential_test compares U logged by the material rollouts (built with -ffp-contract=off)
# with the same inline evaluator called here, bit for bit: build it the same way, or clang
# contracts this copy into FMAs on aarch64 and the last bits differ.
if(NOT MSVC)
  set_source_files_properties(nav_potential_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(nav_potential_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(ph_compose_test ph_compose_test.cpp)
add_executable(ph_compose_parity_test ph_compose_parity_test.cpp)
add_executable(ph_microgrid_test ph_microgrid_test.cpp)
add_executable(ph_query_test ph_query_test.cpp)
add_executable(ph_train_test ph_train_test.cpp)
# TheTapesDerivativesMatchFiniteDifferences holds the tape's value, rounded once per operation, to
# the same expression over double here (EXPECT_DOUBLE_EQ, 4 ulps). Under clang's default contraction
# on aarch64, x * y + 2 x and 1.5 + x * x fuse into FMAs on the double side only, and it lands 5 to
# 8 ulps away. Build it without contraction, so both sides do the same operations.
if(NOT MSVC)
  set_source_files_properties(ph_train_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(ph_train_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(ph_mech_test ph_mech_test.cpp)
add_executable(ph_floating_test ph_floating_test.cpp)
add_executable(ph_go2_push_test ph_go2_push_test.cpp)
add_executable(ph_convoy_test ph_convoy_test.cpp)
add_executable(ph_se2_test ph_se2_test.cpp)
add_executable(ph_se2_train_test ph_se2_train_test.cpp)
add_executable(nav_terrain_test nav_terrain_test.cpp)
add_executable(nav_binding_test nav_binding_test.cpp)
add_executable(nav_trace_test nav_trace_test.cpp)
add_executable(nav_arms_test nav_arms_test.cpp)
add_executable(nav_scrub_test nav_scrub_test.cpp)
add_executable(nav_run_collection_test nav_run_collection_test.cpp)
add_executable(nav_runs_view_test nav_runs_view_test.cpp)
add_executable(nav_coef_train_worlds_test nav_coef_train_worlds_test.cpp)
add_executable(input_trace_test input_trace_test.cpp)
add_executable(nav_sim_world_agents_test nav_sim_world_agents_test.cpp)
add_executable(physics_parity_test physics_parity_test.cpp)
add_executable(physics_replay_test physics_replay.cpp) # plain main(); see ../CMakeLists.txt
cvc_setup_physics_replay(physics_replay_test)
add_executable(plant_gate_test plant_gate.cpp) # plain main(), as physics_replay_test
cvc_setup_physics_replay(plant_gate_test)
add_executable(arena_gate_test arena_gate_test.cpp) # plain main(), as plant_gate_test
cvc_setup_physics_replay(arena_gate_test)
add_executable(world_identity_golden_test world_identity_golden_test.cpp) # plain main()
cvc_setup_world_golden(world_identity_golden_test)
add_executable(permissive_libs_test permissive_libs_test.cpp) # plain main(); see ../CMakeLists.txt
cvc_setup_permissive_libs_test(permissive_libs_test)
add_executable(physics_pose_tracker_test physics_pose_tracker_test.cpp)
add_executable(physics_plant_host_test physics_plant_host_test.cpp)
add_executable(physics_dyn_bike_plant_test physics_dyn_bike_plant_test.cpp)
add_executable(physics_dyn_4w_plant_test physics_dyn_4w_plant_test.cpp)
add_executable(physics_dyn_boat_plant_test physics_dyn_boat_plant_test.cpp)
# StepsAsTheDynamicPlantDoes (and the four-wheel StepsAsTheFourWheelPlantDoes) hold the plant
# (built with -ffp-contract=off) to its model called inline here, bit for bit: build them the same
# way, or clang contracts this copy into FMAs on aarch64 (the macOS arm64 lanes) and the last bits
# differ. The boat test is here because its contracted copy of cvc/physics/types.h's dot(), the one
# a Debug build's shared libcvc calls (see physics_field_test above), moved
# DynBoatPlant.CrossPlatformGoldenHash on the macOS Debug lane; dot() now rounds its products
# itself, whatever this file's flags.
if(NOT MSVC)
  set_source_files_properties(physics_dyn_bike_plant_test.cpp physics_dyn_4w_plant_test.cpp
                              physics_dyn_boat_plant_test.cpp
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(physics_dyn_bike_plant_test.cpp physics_dyn_4w_plant_test.cpp
                              physics_dyn_boat_plant_test.cpp
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
# cvc::physics::mujoco_robot on the Menagerie's Go2. Built in every lane: without CVC_WITH_MUJOCO it
# checks that the constructor refuses and skips the rest. With it, the tests need cvcpkg's
# mujoco-menagerie in the deps prefix, and configure fails without it rather than skip them all.
add_executable(physics_mujoco_robot_test physics_mujoco_robot_test.cpp)
set(_cvc_menagerie "")
if(CVC_WITH_MUJOCO)
  find_path(CVC_MUJOCO_MENAGERIE_DIR unitree_go2/scene.xml PATH_SUFFIXES share/mujoco-menagerie
            NO_SYSTEM_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)
  if(NOT CVC_MUJOCO_MENAGERIE_DIR)
    message(FATAL_ERROR "CVC_WITH_MUJOCO's tests need the Menagerie's robots: "
                        "cvcpkg install mujoco-menagerie --prefix <deps>")
  endif()
  set(_cvc_menagerie "${CVC_MUJOCO_MENAGERIE_DIR}")
endif()
target_compile_definitions(physics_mujoco_robot_test
  PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
# The G1's walking policy and walker (walk_policy.h, g1_walker.h) on the Menagerie's G1: the parity
# check against mjchar's numpy walker (data/g1_rlgym_walk_trace.json) and the walk tests. Built in
# every lane; without CVC_WITH_MUJOCO the constructors refuse and the rest skips.
add_executable(physics_g1_walk_test physics_g1_walk_test.cpp)
target_compile_definitions(physics_g1_walk_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
# The Go2 lab (legged_policy.h, go2_gait.h, legged_robot.h, legged_plant.h): the checkpoint format
# against torch (data/legged_policies, tools/legged_policies) in every lane; the Go2 on the
# Menagerie's model with CVC_WITH_MUJOCO (skipped without). CVC_LEGGED_MEASURE=1 adds the
# push-recovery table.
add_executable(physics_legged_test physics_legged_test.cpp)
target_compile_definitions(physics_legged_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
# holon_test walks humanoid@1's G1 avatars when it has MuJoCo (skipped without).
target_compile_definitions(holon_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
target_compile_definitions(holon_sync_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
target_compile_definitions(pose_stream_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
target_compile_definitions(ariadne_scene_world_test
  PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
# ph_mech_test checks the Go2 legs' chains against MuJoCo's Go2 when it has it (skipped without).
target_compile_definitions(ph_mech_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
# ph_floating_test checks the floating Go2 against MuJoCo's free-joint Go2 when it has it.
target_compile_definitions(ph_floating_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
# ph_go2_push_test runs the Go2 push study on MuJoCo's Go2 when it has it.
target_compile_definitions(ph_go2_push_test PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
add_executable(geometry_height_field_test geometry_height_field_test.cpp)
add_executable(world_geometry_test world_geometry_test.cpp)
add_executable(nav_world_planes_test nav_world_planes_test.cpp)
add_executable(nav_world_grid_test nav_world_grid_test.cpp)
add_executable(nav_vehicle_route_test nav_vehicle_route_test.cpp)
add_executable(nav_route_follower_test nav_route_follower_test.cpp)
add_executable(system_macro_headers_test system_macro_headers_test.cpp)
add_executable(state_brick_frustum_test state_brick_frustum_test.cpp)
add_executable(state_conflict_ring_test state_conflict_ring_test.cpp)
add_executable(state_zstd_round_trip_test state_zstd_round_trip_test.cpp)
add_executable(state_session_status_test state_session_status_test.cpp)
if(NOT WIN32)
  add_executable(state_multiprocess_ipc_test state_multiprocess_ipc_test.cpp)
  add_executable(state_snapshot_protocol_test state_snapshot_protocol_test.cpp)
endif()
if(CVC_ENABLE_GRPC)
  add_executable(state_transport_grpc_test state_transport_grpc_test.cpp)
  add_executable(state_stream_transport_grpc_test state_stream_transport_grpc_test.cpp)
  add_executable(stream_bridge_test stream_bridge_test.cpp)
  add_executable(stream_relay_test stream_relay_test.cpp)
  add_executable(room_media_test room_media_test.cpp)
endif()
if(CVC_ENABLE_WS)
  add_executable(state_transport_ws_test state_transport_ws_test.cpp)
endif()
# The S7 relay end to end on loopback (spatial interest, media gate, pushes): its WebSocket cases
# need CVC_ENABLE_WS, its gRPC cases CVC_ENABLE_GRPC.
if(CVC_ENABLE_GRPC OR CVC_ENABLE_WS)
  add_executable(room_relay_integration_test room_relay_integration_test.cpp)
endif()
if(CVC_ENABLE_GRPC AND CVC_ENABLE_WS)
  add_executable(call_rooms_relay_test call_rooms_relay_test.cpp)
endif()
add_executable(voxels_test voxels_test.cpp)
add_executable(volume_test volume_test.cpp)
add_executable(volren_math_test volren_math_test.cpp)
add_executable(volren_camera_test volren_camera_test.cpp)
add_executable(volren_tf_test volren_tf_test.cpp)
add_executable(volren_kernels_test volren_kernels_test.cpp)
add_executable(volren_render_test volren_render_test.cpp)
add_executable(volren_pass_test volren_pass_test.cpp)
add_executable(volren_state_test volren_state_test.cpp)
add_executable(volren_cuda_test volren_cuda_test.cpp)
add_executable(volslice_test volslice_test.cpp)
add_executable(volslice_state_test volslice_state_test.cpp)
add_executable(procedural_geometry_test procedural_geometry_test.cpp)
add_executable(volume_ops_test volume_ops_test.cpp)
add_executable(contour_tree_test contour_tree_test.cpp)
add_executable(contour_spectrum_test contour_spectrum_test.cpp)
add_executable(mesh_contour_test mesh_contour_test.cpp)
add_executable(tf_model_test tf_model_test.cpp)
add_executable(tf_editor_test tf_editor_test.cpp)
add_executable(tf_overlays_test tf_overlays_test.cpp)
add_executable(tf_overlay_tasks_test tf_overlay_tasks_test.cpp)
add_executable(volume_io_test volume_io_test.cpp)
# DICOM series and MATLAB MAT-files as volumes (cvc/volume/dicom.h, mat_file.h), and zlib streams.
add_executable(volume_dicom_mat_test volume_dicom_mat_test.cpp)
add_executable(volume_io_extra_test volume_io_extra_test.cpp)
add_executable(image_test image_test.cpp)
add_executable(magick_bootstrap_test magick_bootstrap_test.cpp)
add_executable(model_test model_test.cpp)
add_executable(geometry_attributes_test geometry_attributes_test.cpp)
add_executable(utility_test utility_test.cpp)
add_executable(file_io_registry_test file_io_registry_test.cpp)
add_executable(nav_test nav_test.cpp)
add_executable(nav_coef_train_test nav_coef_train_test.cpp)
add_executable(nav_drive_refinements_test nav_drive_refinements_test.cpp)
add_executable(nav_stats_test nav_stats_test.cpp)
add_executable(nav_material_raster_test nav_material_raster_test.cpp)
add_executable(nav_clearance_cost_test nav_clearance_cost_test.cpp)
add_executable(nav_material_test nav_material_test.cpp)
add_executable(nav_belief_material_test nav_belief_material_test.cpp)
add_executable(nav_belief_material_net_test nav_belief_material_net_test.cpp)
add_executable(nav_belief_material_controller_test nav_belief_material_controller_test.cpp)
add_executable(nav_coph_test nav_coph_test.cpp)
add_executable(nav_coph_model_test nav_coph_model_test.cpp)
add_executable(nav_coph_learner_test nav_coph_learner_test.cpp)
add_executable(nav_coph_exchange_test nav_coph_exchange_test.cpp)
add_executable(nav_coph_fleet_test nav_coph_fleet_test.cpp)
add_executable(nav_coph_cars_test nav_coph_cars_test.cpp)
add_executable(nav_coph_driver_test nav_coph_driver_test.cpp)
add_executable(nav_material_deploy_test nav_material_deploy_test.cpp)
add_executable(nav_coef_energy_test nav_coef_energy_test.cpp)
add_executable(nav_material_rollout_grad_test nav_material_rollout_grad_test.cpp)
add_executable(nav_material_bike_rollout_test nav_material_bike_rollout_test.cpp)
add_executable(nav_material_ext_test nav_material_ext_test.cpp)
add_executable(nav_coef_energy_grad_test nav_coef_energy_grad_test.cpp)
add_executable(nav_material_rollout_cuda_test nav_material_rollout_cuda_test.cpp)
add_executable(nav_drive_cuda_parity_test nav_drive_cuda_parity_test.cpp)
add_executable(nav_coef_energy_cuda_test nav_coef_energy_cuda_test.cpp)
add_executable(nav_material_adam_cuda_test nav_material_adam_cuda_test.cpp)
add_executable(nav_material_train_cuda_test nav_material_train_cuda_test.cpp)
add_executable(nav_material_train_test nav_material_train_test.cpp)
add_executable(nav_material_optim_test nav_material_optim_test.cpp)
add_executable(nav_geom_rollout_grad_test nav_geom_rollout_grad_test.cpp)
add_executable(nav_sim_world_test nav_sim_world_test.cpp)
add_executable(nav_yield_test nav_yield_test.cpp)
add_executable(lod_select_test lod_select_test.cpp)
add_executable(lod_select_bench_test lod_select_bench_test.cpp)
add_executable(geometry_simplify_test geometry_simplify_test.cpp)
add_executable(lod_pyramid_test lod_pyramid_test.cpp)
add_executable(lod_tiles_test lod_tiles_test.cpp)
add_executable(vis_frustum_test vis_frustum_test.cpp)
add_executable(vis_oracle_test vis_oracle_test.cpp)
add_executable(vis_grid_test vis_grid_test.cpp)
add_executable(vis_tiler_test vis_tiler_test.cpp)
add_executable(lsys_rng_test lsys_rng_test.cpp)
add_executable(lsys_expr_test lsys_expr_test.cpp)
add_executable(lsys_parse_test lsys_parse_test.cpp)
add_executable(lsys_derive_test lsys_derive_test.cpp)
add_executable(lsys_interp_test lsys_interp_test.cpp)
add_executable(lsys_recipes_test lsys_recipes_test.cpp)
add_executable(lsys_svg_test lsys_svg_test.cpp)
add_executable(lsys_forest_test lsys_forest_test.cpp)
add_executable(lsys_fields_test lsys_fields_test.cpp)
add_executable(world_surface_test world_surface_test.cpp)
add_executable(world_heightfield_test world_heightfield_test.cpp)
add_executable(world_terrain_test world_terrain_test.cpp)
add_executable(world_scatter_test world_scatter_test.cpp)
add_executable(world_roads_test world_roads_test.cpp)
add_executable(world_buildings_test world_buildings_test.cpp)
add_executable(world_theme_test world_theme_test.cpp)
add_executable(world_sites_test world_sites_test.cpp)
add_executable(world_road_mesh_test world_road_mesh_test.cpp)
add_executable(world_road_raster_test world_road_raster_test.cpp)
add_executable(world_raster_test world_raster_test.cpp)
add_executable(world_generated_test world_generated_test.cpp)
add_executable(world_spec_test world_spec_test.cpp)
add_executable(world_family_test world_family_test.cpp)
add_executable(world_bundle_v2_test world_bundle_v2_test.cpp)
add_executable(world_real_place_test world_real_place_test.cpp)
add_executable(world_cloud_test world_cloud_test.cpp)
add_executable(world_weather_test world_weather_test.cpp)
add_executable(world_water_bodies_test world_water_bodies_test.cpp)
add_executable(algo_distance_transform_test algo_distance_transform_test.cpp)
add_executable(algo_det_math_test algo_det_math_test.cpp)
add_executable(ocean_spectrum_test ocean_spectrum_test.cpp)
add_executable(ocean_shore_test ocean_shore_test.cpp)
add_executable(ocean_sea_test ocean_sea_test.cpp)
# IsTheSameOnEveryPlatform digests a sea built from inputs computed here: the beach grid through
# shore_grid::x() (min_x + c * cell, inline) and the sample points (5.0 + 2.6 * i). cvc::ocean is
# built with -ffp-contract=off; build this the same way, or clang contracts those into FMAs on
# aarch64 (the macOS arm64 lanes), the sea gets other inputs, and the digest differs.
if(NOT MSVC)
  set_source_files_properties(ocean_sea_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(ocean_sea_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(ocean_ewave_test ocean_ewave_test.cpp)
add_executable(ocean_wind_test ocean_wind_test.cpp)
# The gusts', the current's and the fetch map's golden hashes are of values computed from inputs
# computed here: build without FMA contraction, as ocean_sea_test.
if(NOT MSVC)
  set_source_files_properties(ocean_wind_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(ocean_wind_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
# EwaveDigest pins a window's digest after a fixed scenario whose inputs (the drops' points, the
# wall's mask) are computed here: build without FMA contraction, as ocean_sea_test.
if(NOT MSVC)
  set_source_files_properties(ocean_ewave_test.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(ocean_ewave_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
add_executable(world_bundle_test world_bundle_test.cpp)

# Every test target `check` should build. Keep this in the same order as the
# add_executable() calls above so the two blocks can be diffed by eye; the
# guard at the bottom of this file turns any omission into a configure error.
set(TEST_TARGETS
  app_test
  thread_pool_test
  thread_class_test
  text_test
  ariadne_loader_test
  ariadne_schema_test
  ariadne_ui_theme_test
  ariadne_appearance_test
  ariadne_doc_coverage_test
  ariadne_fmt_test
  ariadne_doc_fetch_test
  ariadne_scene_tf_test
  ariadne_runtime_test
  ariadne_scene_world_test
  ariadne_scene_quality_test
  ariadne_scene_mirror_test
  ariadne_camera_rig_test
  physics_pose_binding_test
  ariadne_scene_swarm_test
  ariadne_server_document_test
  ariadne_bind_test
  ariadne_ftxui_test
  ariadne_deep_nesting_test
  ariadne_grants_test
  ariadne_contributes_test
  ariadne_chart_test
  ariadne_heatmap_test
  ariadne_canvas_test
  ariadne_canvas_geometry_test
  canvas_bench
  arena_test
  arena_levels_test
  arena_bench
  ariadne_settings_test
  ariadne_term_graphics_test
  ariadne_media_test
  ariadne_files_test
  ariadne_host_test
  ariadne_requires_test
  ariadne_registries_test
  multi_app_integration_test
  ariadne_script_engine_test
  ariadne_stream_view_test
  x11_macro_headers_test
  net_http_client_test
  ariadne_data_test
  ariadne_world_dataset_test
  net_ws_client_test
  net_policy_test
  e2ee_test
  ariadne_e2ee_test
  ariadne_room_streams_test
  relay_stream_e2ee_test
  call_frame_test
  call_e2ee_test
  relay_streams_test
  net_oidc_test
  call_token_test
  call_rooms_test
  ariadne_net_principal_test
  ariadne_net_socket_test
  ariadne_main_window_test
  ariadne_saved_settings_test
  ariadne_main_view_test
  ariadne_aria_test
  ariadne_doc_link_test
  ariadne_opening_test
  mol_rcsb_test
  shell_remote_golden
  ariadne_sandbox_test
  uri_http_cache_test
  state_test
  state_lifetime_stress_test
  state_change_journal_test
  state_subscription_router_test
  state_sync_adapter_test
  state_blob_store_test
  state_chunked_blob_test
  state_compression_registry_test
  state_codec_registry_test
  state_replica_test
  state_authority_map_test
  state_cluster_shard_test
  state_message_bus_test
  state_peer_registry_test
  state_write_policy_test
  state_identity_test
  state_device_key_test
  media_rungs_test
  voice_mixer_test
  voice_monitor_test
  room_media_client_test
  fast_lane_test
  state_distributed_metrics_test
  state_delegation_manager_test
  state_distributed_admin_test
  state_cluster_membership_test
  state_distributed_bench_test
  state_message_test
  state_bounded_queue_test
  state_transport_inproc_test
  room_intrinsics_test
  state_blob_transport_integration_test
  state_distributed_delegation_integration_test
  state_link_test
  state_send_message_test
  stream_test
  stream_raster_test
  stream_to_image_test
  state_link_cycles_test
  state_expiry_test
  state_interest_filter_test
  state_link_mode_test
  state_writable_link_test
  state_transparent_link_index_test
  state_sync_adapter_link_forwarding_test
  state_cross_cluster_link_test
  state_link_bench_test
  state_list_test
  state_deep_tree_test
  state_delta_codec_test
  state_volume_codec_test
  state_brick_manifest_test
  world_clock_test
  clock_driver_test
  world_units_test
  physics_world_test
  avatar_sim_test
  holon_test
  holon_sync_test
  arena_world_test
  arena_host_test
  arena_player_test
  pose_stream_test
  state_link_stats_test
  room_scene_test
  world_rules_test
  room_avatar_test
  room_chat_test
  client_registry_test
  room_aoi_test
  room_aoi_relay_test
  physics_codec_test
  physics_field_test
  physics_hull_test
  physics_immersion_test
  physics_boat_test
  physics_vehicle_test
  physics_energy_test
  nav_plant_test
  physics_plant_log_test
  physics_jolt_rollout_test
  nav_dyn_bike_test
  nav_dyn_bike_dg_test
  nav_dyn_4w_test
  nav_dyn_spin_test
  physics_dyn_contact_test
  nav_dyn_ph_full_test
  nav_potential_test
  ph_compose_test
  ph_compose_parity_test
  ph_microgrid_test
  ph_query_test
  ph_train_test
  ph_mech_test
  ph_floating_test
  ph_go2_push_test
  ph_convoy_test
  ph_se2_test
  ph_se2_train_test
  nav_terrain_test
  nav_binding_test
  nav_trace_test
  nav_arms_test
  nav_scrub_test
  nav_run_collection_test
  nav_runs_view_test
  nav_coef_train_worlds_test
  input_trace_test
  nav_sim_world_agents_test
  physics_parity_test
  physics_replay_test
  plant_gate_test
  arena_gate_test
  world_identity_golden_test
  permissive_libs_test
  physics_pose_tracker_test
  physics_plant_host_test
  physics_dyn_bike_plant_test
  physics_dyn_4w_plant_test
  physics_dyn_boat_plant_test
  physics_mujoco_robot_test
  physics_g1_walk_test
  physics_legged_test
  geometry_height_field_test
  world_geometry_test
  nav_world_planes_test
  nav_world_grid_test
  nav_vehicle_route_test
  nav_route_follower_test
  system_macro_headers_test
  state_data_hydrator_test
  state_node_telemetry_test
  state_telemetry_aggregator_test
  file_state_blob_store_test
  distributed_state_session_test
  state_large_tree_bench_test
  state_hash_partition_test
  state_hybrid_time_test
  state_brick_frustum_test
  state_conflict_ring_test
  state_zstd_round_trip_test
  state_session_status_test
  voxels_test
  volume_test
  procedural_geometry_test
  volume_ops_test
  contour_tree_test
  contour_spectrum_test
  mesh_contour_test
  tf_model_test
  tf_editor_test
  tf_overlays_test
  tf_overlay_tasks_test
  volume_io_test
  volume_dicom_mat_test
  volume_io_extra_test
  image_test
  magick_bootstrap_test
  model_test
  geometry_attributes_test
  utility_test
  file_io_registry_test
  nav_test
  nav_coef_train_test
  nav_drive_refinements_test
  nav_stats_test
  nav_clearance_cost_test
  nav_material_test
  nav_belief_material_test
  nav_belief_material_net_test
  nav_belief_material_controller_test
  nav_coph_test
  nav_coph_model_test
  nav_coph_learner_test
  nav_coph_exchange_test
  nav_coph_fleet_test
  nav_coph_cars_test
  nav_coph_driver_test
  nav_material_deploy_test
  nav_material_raster_test
  nav_coef_energy_test
  nav_material_rollout_grad_test
  nav_material_bike_rollout_test
  nav_material_ext_test
  nav_coef_energy_grad_test
  nav_material_train_test
  nav_material_optim_test
  nav_geom_rollout_grad_test
  nav_sim_world_test
  nav_yield_test
  nav_material_rollout_cuda_test
  nav_drive_cuda_parity_test
  nav_coef_energy_cuda_test
  nav_material_adam_cuda_test
  nav_material_train_cuda_test
  lod_select_test
  lod_select_bench_test
  geometry_simplify_test
  lod_pyramid_test
  lod_tiles_test
  vis_frustum_test
  vis_oracle_test
  vis_grid_test
  vis_tiler_test
  lsys_rng_test
  lsys_expr_test
  lsys_parse_test
  lsys_derive_test
  lsys_interp_test
  lsys_recipes_test
  lsys_svg_test
  lsys_forest_test
  lsys_fields_test
  world_surface_test
  world_heightfield_test
  world_terrain_test
  world_scatter_test
  world_roads_test
  world_buildings_test
  world_theme_test
  world_sites_test
  world_road_mesh_test
  world_road_raster_test
  world_raster_test
  world_generated_test
  world_spec_test
  world_family_test
  world_bundle_v2_test
  world_real_place_test
  world_cloud_test
  world_weather_test
  world_water_bodies_test
  algo_distance_transform_test
  algo_det_math_test
  ocean_spectrum_test
  ocean_shore_test
  ocean_sea_test
  ocean_ewave_test
  ocean_wind_test
  world_bundle_test
  volren_math_test
  volren_camera_test
  volren_tf_test
  volren_kernels_test
  volren_render_test
  volren_pass_test
  volren_state_test
  volren_cuda_test
  volslice_test
  volslice_state_test
)

# The VolumeRover ports' tests, which the wasm lane builds on their own (port_tests.cmake).
include(${CMAKE_CURRENT_SOURCE_DIR}/port_tests.cmake)
list(APPEND TEST_TARGETS ${CVC_PORT_TESTS})

# POSIX-only targets, declared under the matching if(NOT WIN32) guards above.
if(NOT WIN32)
  list(APPEND TEST_TARGETS
    state_transport_ipc_test
    state_reconnect_resilience_test
    state_multiprocess_ipc_test
    state_snapshot_protocol_test
  )
endif()

list(APPEND TEST_TARGETS
  state_exec_types_test
  state_exec_parser_test
  state_exec_builtins_test
  state_exec_evaluator_test
  state_exec_stackless_evaluator_test
  state_exec_codec_test
  state_exec_unicode_test
  state_exec_stdlib_test
  state_exec_heap_test
  state_exec_grammar_test
  state_exec_corpus_test
  state_exec_coverage_test
  state_exec_pegtl_test
  state_exec_async_test
  async_lane_test
  state_exec_scheduler_test
  state_exec_locks_test
  state_exec_locks_model_test
  state_exec_priority_test
  state_exec_intrinsics_test
  state_exec_channel_flow_test
  state_exec_stdio_test
  stdio_edge_test
  state_exec_coordinator_test
  state_exec_bench_test
  state_exec_integration_test
  state_exec_advanced_integration_test
  state_exec_gaps_test
  state_exec_exceptions_test
  state_exec_async_calls_test
  state_exec_deep_data_test
  state_exec_data_steps_test
  state_exec_hazards_test
  state_exec_groups_test
  exec_pool_test
  state_exec_router_test
  state_exec_stress_test
  state_exec_moves_test
)
if(NOT WIN32)
  list(APPEND TEST_TARGETS state_exec_multiprocess_test)
endif()
if(TARGET ariadne_ari_move_test)
  list(APPEND TEST_TARGETS ariadne_ari_move_test)
endif()
if(TARGET net_engine_test)
  list(APPEND TEST_TARGETS net_engine_test)
endif()
if(TARGET ariadne_sandbox_process_test)
  list(APPEND TEST_TARGETS ariadne_sandbox_process_test ariadne_sandbox_replica_test
       state_transport_pipe_test ariadne_sandbox_programs_test ariadne_sandbox_buffers_test
       ariadne_sandbox_readers_test ariadne_sandbox_players_test ariadne_sandbox_move_test
       ariadne_sandbox_confine_test ariadne_sandbox_canvas_test ariadne_sandbox_arena_test
       ariadne_sandbox_examples_test)
endif()
if(TARGET state_exec_bench)
  list(APPEND TEST_TARGETS state_exec_bench)
endif()
if(TARGET relay_world_bench)
  list(APPEND TEST_TARGETS relay_world_bench)
endif()

if(CVC_STATE_MEMORY_MANAGER)
  list(APPEND TEST_TARGETS state_memory_manager_test)
endif()

# geometry_test exercises sdf(), iso(), tetrahedralize(), and
# geometry::quality_improve(), which are only available when SDF and
# Mesher are enabled. Skip it otherwise so core CI stays green.
if(CVC_ENABLE_SDF AND CVC_ENABLE_MESHER)
  add_executable(geometry_test geometry_test.cpp)
  list(APPEND TEST_TARGETS geometry_test)
else()
  message(STATUS "SDF/Mesher disabled; skipping geometry_test")
endif()

# tiler_bunny_test: the contour tiler end to end on the Stanford bunny's signed distance field
# (cvc::sdf, declared only with CVC_ENABLE_SDF). It skips at run time without libigl or
# cvc::planar.
if(CVC_ENABLE_SDF)
  add_executable(tiler_bunny_test tiler_bunny_test.cpp)
  list(APPEND TEST_TARGETS tiler_bunny_test)
endif()

# algorithm_test drives cvc::iso/tetrahedralize/hexahedralize which require
# the Mesher.
if(CVC_ENABLE_MESHER)
  add_executable(algorithm_test algorithm_test.cpp)
  list(APPEND TEST_TARGETS algorithm_test)

  # Deep-drive tests for the LBIE octree mesher and the FastContouring
  # module. These include mesher-internal headers (LBIE/, Mesher/,
  # FastContouring/), which are PRIVATE include dirs of the cvc target,
  # so the test targets add them explicitly.
  add_executable(lbie_mesher_test lbie_mesher_test.cpp)
  target_include_directories(lbie_mesher_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/cvc/geometry/cvc-mesher
    ${PROJECT_SOURCE_DIR}/src/cvc/geometry/cvc-mesher/LBIE
    ${PROJECT_SOURCE_DIR}/src/cvc/geometry/cvc-mesher/Mesher
    ${PROJECT_SOURCE_DIR}/src/cvc/geometry/cvc-mesher/FastContouring)
  list(APPEND TEST_TARGETS lbie_mesher_test)

  add_executable(fastcontouring_math_test fastcontouring_math_test.cpp)
  target_include_directories(fastcontouring_math_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/cvc/geometry/cvc-mesher/FastContouring)
  list(APPEND TEST_TARGETS fastcontouring_math_test)
else()
  message(STATUS "Mesher disabled; skipping algorithm_test")
endif()

# mesh_ops/fem (libigl). Without CVC_ENABLE_LIBIGL every entry point just throws
# mesh_ops_unavailable, so there is nothing to test.
if(CVC_ENABLE_LIBIGL)
  add_executable(mesh_ops_test mesh_ops_test.cpp)
  add_executable(fem_test fem_test.cpp)
  list(APPEND TEST_TARGETS mesh_ops_test fem_test)
else()
  message(STATUS "libigl disabled; skipping mesh_ops_test and fem_test")
endif()

# mtxlib (SDF V2's self-contained vector/matrix library) and the other
# SignDistanceFunction_v2 internals are compiled whenever SDF is enabled;
# their headers are PRIVATE to the cvc target, so add the dir explicitly.
if(CVC_ENABLE_SDF)
  add_executable(mtxlib_test mtxlib_test.cpp)
  target_include_directories(mtxlib_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src/cvc/geometry/SDF/SignDistanceFunction_v2)
  list(APPEND TEST_TARGETS mtxlib_test)
else()
  message(STATUS "SDF disabled; skipping mtxlib_test")
endif()

# Link against the CVC library and Google Test
target_link_libraries(app_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(thread_pool_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(thread_class_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(text_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_doc_coverage_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_fmt_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_loader_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

# The .ari schema's tests (docs/ARIADNE.md §14) read the source tree's documents and schema file.
# Those that look inside the schema itself need a JSON parser: nlohmann_json, which a build with
# the validator has (its config finds it).
target_link_libraries(ariadne_schema_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_definitions(ariadne_schema_test
  PRIVATE CVC_SCHEMA_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
find_package(nlohmann_json CONFIG QUIET)
if(TARGET nlohmann_json::nlohmann_json)
  target_link_libraries(ariadne_schema_test PRIVATE nlohmann_json::nlohmann_json)
  target_compile_definitions(ariadne_schema_test PRIVATE CVC_SCHEMA_TEST_HAVE_JSON)
endif()
# The UI theme tests read the built-in themes from the source tree (cvc://themes/).
target_link_libraries(ariadne_ui_theme_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_definitions(ariadne_ui_theme_test
  PRIVATE CVC_UI_THEME_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(ariadne_appearance_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_definitions(ariadne_appearance_test
  PRIVATE CVC_APPEARANCE_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

target_link_libraries(ariadne_doc_fetch_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_scene_tf_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_runtime_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_scene_world_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_scene_mirror_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_camera_rig_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_pose_binding_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_scene_quality_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_scene_swarm_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_server_document_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_ftxui_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

# Deep documents drawn on a 256 KiB stack: the walk keeps its place on the heap.
target_link_libraries(ariadne_deep_nesting_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(ariadne_deep_nesting_test PRIVATE cxx_std_20)

# Asks and grants: the loader, the Runtime's mounts, their input, signals and command lines.
target_link_libraries(ariadne_grants_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(ariadne_grants_test PRIVATE cxx_std_20)

# contributes:, shares:, grants: { ask } and Permissions...: the loader and the Runtime.
target_link_libraries(ariadne_contributes_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(ariadne_contributes_test PRIVATE cxx_std_20)

target_link_libraries(ariadne_chart_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_heatmap_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_canvas_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_canvas_geometry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(canvas_bench PRIVATE cvc)
target_link_libraries(arena_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(arena_levels_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(arena_bench PRIVATE cvc)
# It reads and (with CVC_UPDATE_GOLDEN=1) writes its goldens in src/cvc/tests/data/canvas-goldens.
target_compile_definitions(ariadne_canvas_geometry_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../..")

target_link_libraries(ariadne_settings_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# Three tests load GL-free documents from the repo's examples/ tree.
target_compile_definitions(ariadne_ftxui_test PRIVATE
  CVC_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../examples")
# ariadne_scene_world_test runs terrain_lab.ari's world headless (its boat on the lake).
target_compile_definitions(ariadne_scene_world_test PRIVATE
  CVC_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../examples")
# ariadne_scene_mirror_test runs the nav documents (nav_city_drive, nav_fleet_swarm, nav_city_swarm)
# headless into a scene mirror.
target_compile_definitions(ariadne_scene_mirror_test PRIVATE
  CVC_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../examples")
# room_scene_test pins the stock world documents to their C++ twins.
target_compile_definitions(room_scene_test PRIVATE
  CVC_ARIADNE_WORLDS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../ariadne/worlds")
# world_rules_test pins the stock worlds' world: blocks to default_world_rules().
target_compile_definitions(world_rules_test PRIVATE
  CVC_ARIADNE_WORLDS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../ariadne/worlds")

target_link_libraries(ariadne_media_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_files_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_term_graphics_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_host_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_requires_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# CVC_REQUIRE_WSS: relay.wss must hold, rather than only agree with the transport.
if(CVC_REQUIRE_WSS AND CVC_ENABLE_WS AND NOT EMSCRIPTEN)
  target_compile_definitions(ariadne_requires_test PRIVATE CVC_REQUIRE_WSS=1)
endif()

# Ariadne's registries are each app's own (P0a step 2): two apps, order, apps on threads.
target_link_libraries(ariadne_registries_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

# Several apps in one process never collide: whole workloads alone, at once on threads, and in
# reverse order give the same answers (libcvc keeps no process-wide state).
target_link_libraries(multi_app_integration_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(multi_app_integration_test PRIVATE cxx_std_20)

target_link_libraries(ariadne_script_engine_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

# The wasm engine (src/ariadne_wasm; docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §8, phases G1-G3),
# where a native runtime is found (cvc_find_ariadne_wasm: the cvcpkg `wasmtime` package, or `wamr`
# where there is none or with -DCVC_ARIADNE_WASM_RUNTIME=wamr): WebAssembly guests in documents,
# from WAT text the test writes.
include("${PROJECT_SOURCE_DIR}/src/ariadne_wasm/ariadne_wasm.cmake")
cvc_find_ariadne_wasm(OFF)
# Native only: under Emscripten the macro finds the browser backend, which compiles no .wat (these
# guests' format), and the browser's suite is ../CMakeLists.txt's CVC_BUILD_WASM_GUEST_TESTS. On
# WAMR the guests' text and their transform need binaryen (the cvcpkg `binaryen` package).
if(CVC_ARIADNE_WASM_FOUND AND NOT EMSCRIPTEN AND
   (NOT CVC_ARIADNE_WASM_BACKEND STREQUAL "wamr" OR TARGET binaryen::binaryen))
  add_executable(ariadne_wasm_test ariadne_wasm_test.cpp)
  cvc_ariadne_wasm_host(ariadne_wasm_test)
  target_link_libraries(ariadne_wasm_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  list(APPEND TEST_TARGETS ariadne_wasm_test)
endif()
if(CVC_ARIADNE_WASM_FOUND AND NOT EMSCRIPTEN)
  # The guests transformed for the browser (G2), here on wasmtime or WAMR: the file the browser
  # backend's ariadne_wasm_browser_test is under Emscripten (../CMakeLists.txt,
  # CVC_BUILD_WASM_GUEST_TESTS). The guests are transformed where wasm-opt is found (CVC_WASM_OPT);
  # the memory cap's cases run either way.
  add_executable(ariadne_wasm_transform_test ariadne_wasm_browser_test.cpp)
  cvc_ariadne_wasm_host(ariadne_wasm_transform_test)
  cvc_ariadne_wasm_test_guests(ariadne_wasm_transform_test)
  target_link_libraries(ariadne_wasm_transform_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  list(APPEND TEST_TARGETS ariadne_wasm_transform_test)
endif()

target_link_libraries(ariadne_stream_view_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(net_http_client_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# Its own-CA cases serve https with a certificate made as they run (local_https_server.h, OpenSSL);
# without libssl they are left out.
find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
if(NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
  target_link_libraries(net_http_client_test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(net_http_client_test PRIVATE CVC_HTTP_TEST_TLS=1)
endif()

target_link_libraries(ariadne_data_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_world_dataset_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(net_oidc_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(call_token_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(call_rooms_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(net_ws_client_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(net_policy_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# https://* against loopback https servers (local_https_server.h, OpenSSL's); without libssl those
# cases are left out.
find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
if(NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
  target_link_libraries(net_policy_test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(net_policy_test PRIVATE CVC_NET_POLICY_HAVE_TLS=1)
endif()

if(TARGET ariadne_sandbox_process_test)
  # Its own main (gtest_main left out): run with --sh17-helper it is the tests' stand-in shell.
  target_link_libraries(ariadne_sandbox_process_test PRIVATE cvc GTest::gtest)
  target_compile_features(ariadne_sandbox_process_test PRIVATE cxx_std_20)
  # It starts ari-sandbox-test (test hooks) and ari-sandbox, both built beside it. A copy of it
  # runs from a prefix whose lib/ links libcvc's directory.
  add_dependencies(ariadne_sandbox_process_test ari-sandbox ari-sandbox-test)
  target_compile_definitions(ariadne_sandbox_process_test PRIVATE
                             CVC_TEST_LIBCVC_DIR="$<TARGET_FILE_DIR:cvc>")
  target_link_libraries(ariadne_sandbox_replica_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_replica_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_replica_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_programs_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_programs_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_programs_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_move_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_move_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_move_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_canvas_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_canvas_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_canvas_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_arena_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_arena_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_arena_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_examples_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_examples_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_examples_test ari-sandbox ari-sandbox-test)
  target_link_libraries(state_transport_pipe_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(state_transport_pipe_test PRIVATE cxx_std_20)
  target_link_libraries(ariadne_sandbox_buffers_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_buffers_test PRIVATE cxx_std_20)
  target_link_libraries(ariadne_sandbox_readers_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_readers_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_readers_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_players_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_sandbox_players_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_players_test ari-sandbox ari-sandbox-test)
  target_link_libraries(ariadne_sandbox_confine_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  if(WIN32)
    target_link_libraries(ariadne_sandbox_confine_test PRIVATE ws2_32) # its socket probe's listener
  endif()
  target_compile_features(ariadne_sandbox_confine_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_sandbox_confine_test ari-sandbox-test)
  # SH17g: the nicotina golden's applications run in processes of their own, ari-sandbox-test's.
  add_dependencies(shell_remote_golden ari-sandbox ari-sandbox-test)
endif()

if(TARGET ariadne_ari_move_test)
  target_link_libraries(ariadne_ari_move_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_ari_move_test PRIVATE cxx_std_20)
endif()
if(TARGET net_engine_test)
  target_link_libraries(net_engine_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  # TLS (N3): the test's clients and certificates are OpenSSL's, as the engine's TLS is; the
  # certificates beside arisrv's tests (src/arisrv/tests/tls) are its fixed ones.
  get_property(_net_tls GLOBAL PROPERTY CVC_NET_HAVE_TLS)
  find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
  if(_net_tls AND TARGET OpenSSL::SSL)
    target_link_libraries(net_engine_test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(net_engine_test PRIVATE CVC_NET_TEST_TLS=1
      "CVC_NET_TEST_TLS_DIR=\"${CMAKE_SOURCE_DIR}/src/arisrv/tests/tls\"")
  endif()
endif()

target_link_libraries(e2ee_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_e2ee_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_room_streams_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(relay_stream_e2ee_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(call_frame_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(call_e2ee_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(relay_streams_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_net_principal_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_net_socket_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# Its TLS hub serves arisrv's test certificate (src/arisrv/tests/tls).
target_compile_definitions(ariadne_net_socket_test PRIVATE
  "CVC_NET_TEST_TLS_DIR=\"${CMAKE_SOURCE_DIR}/src/arisrv/tests/tls\"")

target_link_libraries(ariadne_main_window_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_saved_settings_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_main_view_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_aria_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(ariadne_aria_test PRIVATE cxx_std_20)

target_link_libraries(ariadne_doc_link_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(ariadne_doc_link_test PRIVATE cxx_std_20)

target_link_libraries(ariadne_opening_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(ariadne_opening_test PRIVATE cxx_std_20)

target_link_libraries(mol_rcsb_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(mol_rcsb_test PRIVATE cxx_std_20)
# It reads the component and PDB entry 1GRL (examples/data/molecules) from the source tree.
target_compile_definitions(mol_rcsb_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../..")

target_link_libraries(shell_remote_golden
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(shell_remote_golden PRIVATE cxx_std_20)
# Its https server and the certificate it makes as it runs are OpenSSL's (local_https_server.h);
# without libssl the golden skips.
find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
if(NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
  target_link_libraries(shell_remote_golden PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(shell_remote_golden PRIVATE CVC_SH15_HAVE_TLS=1)
endif()

target_link_libraries(ariadne_sandbox_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(uri_http_cache_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ariadne_bind_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(x11_macro_headers_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# x11_macro_headers_test includes every public Ariadne header (and, with cvcGL, every public cvcGL
# header) after X11's headers. The lists are written here from inc/ at configure time, and
# CONFIGURE_DEPENDS re-globs at build time, so a header added later is checked without an edit.
# A list file is rewritten only when it changes, so the test does not rebuild on every configure.
function(cvc_x11_write_list path)
  list(JOIN ARGN "\n" _text)
  set(_text "${_text}\n")
  set(_old "")
  if(EXISTS "${path}")
    file(READ "${path}" _old)
  endif()
  if(NOT _old STREQUAL _text)
    file(WRITE "${path}" "${_text}")
  endif()
endfunction()
set(_x11_dir "${CMAKE_CURRENT_BINARY_DIR}/x11_macro_headers")
file(GLOB_RECURSE _x11_ariadne CONFIGURE_DEPENDS RELATIVE "${PROJECT_SOURCE_DIR}/inc"
     "${PROJECT_SOURCE_DIR}/inc/cvc/ariadne/*.h")
list(SORT _x11_ariadne)
list(TRANSFORM _x11_ariadne REPLACE "^(.+)$" "#include <\\1>")
cvc_x11_write_list("${_x11_dir}/x11_macro_headers_ariadne.inc" ${_x11_ariadne})
target_include_directories(x11_macro_headers_test PRIVATE "${_x11_dir}")
if(CVC_BUILD_CVCGL)
  # cvcGL's headers come after the VTK headers they include, as in VTK's X11 render window
  # (x11_macro_headers_gl_test.cpp says why). Those VTK includes are read at configure time: a
  # local tree picks up a new one at its next configure; CI configures afresh every run.
  file(GLOB_RECURSE _x11_gl CONFIGURE_DEPENDS RELATIVE "${PROJECT_SOURCE_DIR}/inc"
       "${PROJECT_SOURCE_DIR}/inc/cvc/gl/*.h")
  list(SORT _x11_gl)
  set(_x11_vtk "")
  foreach(_h IN LISTS _x11_gl)
    file(STRINGS "${PROJECT_SOURCE_DIR}/inc/${_h}" _h_vtk
         REGEX "^[ \t]*#[ \t]*include[ \t]*<vtk[^>]*>")
    foreach(_line IN LISTS _h_vtk)
      string(REGEX REPLACE "^[ \t]*#[ \t]*include[ \t]*(<vtk[^>]*>).*$" "#include \\1"
             _line "${_line}")
      list(APPEND _x11_vtk "${_line}")
    endforeach()
  endforeach()
  list(REMOVE_DUPLICATES _x11_vtk)
  list(SORT _x11_vtk)
  list(TRANSFORM _x11_gl REPLACE "^(.+)$" "#include <\\1>")
  cvc_x11_write_list("${_x11_dir}/x11_macro_headers_gl_vtk.inc" ${_x11_vtk})
  cvc_x11_write_list("${_x11_dir}/x11_macro_headers_gl.inc" ${_x11_gl})
  target_sources(x11_macro_headers_test PRIVATE x11_macro_headers_gl_test.cpp)
  target_link_libraries(x11_macro_headers_test PRIVATE cvcGL)
endif()
# Where CMake finds an X11 header (Linux, and emscripten's sysroot), the test requires it: the
# macros it defines must be in effect after every libcvc header (x11_macro_headers_required.h),
# so a build that lost X11 from the include path fails instead of passing unchecked. macOS is
# left out: its builds do not use X11, and a Homebrew libx11 need not be on the include path.
if(UNIX AND NOT APPLE)
  foreach(_x11_h IN ITEMS X Xlib Xutil)
    string(TOUPPER "${_x11_h}" _x11_id)
    find_path(CVC_X11_${_x11_id}_H_DIR "X11/${_x11_h}.h"
              DOC "Where x11_macro_headers_test requires <X11/${_x11_h}.h> from")
    if(CVC_X11_${_x11_id}_H_DIR)
      target_compile_definitions(x11_macro_headers_test PRIVATE CVC_X11_REQUIRE_${_x11_id}_H)
      message(STATUS "x11_macro_headers_test: requires <X11/${_x11_h}.h> "
                     "(found in ${CVC_X11_${_x11_id}_H_DIR})")
    else()
      message(STATUS "x11_macro_headers_test: <X11/${_x11_h}.h> not found, not required")
    endif()
  endforeach()
endif()

target_link_libraries(state_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_lifetime_stress_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(voxels_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(volume_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(volren_math_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_math_test PRIVATE cxx_std_17)

target_link_libraries(volslice_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volslice_test PRIVATE cxx_std_17)

target_link_libraries(volslice_state_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volslice_state_test PRIVATE cxx_std_17)

target_link_libraries(volren_camera_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_camera_test PRIVATE cxx_std_17)

target_link_libraries(volren_tf_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_tf_test PRIVATE cxx_std_17)

target_link_libraries(volren_kernels_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_kernels_test PRIVATE cxx_std_17)

target_link_libraries(volren_render_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_render_test PRIVATE cxx_std_17)

target_link_libraries(volren_pass_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(volren_state_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_state_test PRIVATE cxx_std_17)

target_link_libraries(volren_cuda_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_compile_features(volren_cuda_test PRIVATE cxx_std_17)

if(TARGET geometry_test)
  target_link_libraries(geometry_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
endif()

if(TARGET tiler_bunny_test)
  target_link_libraries(tiler_bunny_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(tiler_bunny_test PRIVATE cxx_std_20)
endif()

if(TARGET algorithm_test)
  target_link_libraries(algorithm_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(algorithm_test PRIVATE cxx_std_17)
endif()

if(TARGET lbie_mesher_test)
  target_link_libraries(lbie_mesher_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(lbie_mesher_test PRIVATE cxx_std_17)
endif()

if(TARGET fastcontouring_math_test)
  target_link_libraries(fastcontouring_math_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(fastcontouring_math_test PRIVATE cxx_std_17)
endif()

if(TARGET mtxlib_test)
  target_link_libraries(mtxlib_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(mtxlib_test PRIVATE cxx_std_17)
endif()

foreach(_igl_test mesh_ops_test fem_test)
  if(TARGET ${_igl_test})
    target_link_libraries(${_igl_test}
      PRIVATE
        cvc
        GTest::gtest
        GTest::gtest_main
    )
  endif()
endforeach()

target_link_libraries(volume_io_extra_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

if(TARGET state_exec_gaps_test)
  target_link_libraries(state_exec_gaps_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
endif()

target_link_libraries(state_exec_exceptions_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_async_calls_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(procedural_geometry_test
  PRIVATE
    cvc
)

target_link_libraries(volume_ops_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(contour_tree_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(contour_spectrum_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(mesh_contour_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(tf_model_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(tf_editor_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(tf_overlays_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(tf_overlay_tasks_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(volume_io_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(volume_dicom_mat_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(image_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(magick_bootstrap_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(model_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(geometry_attributes_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(utility_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

# The file handler tables are each app's own (P0a): two apps, and the order of reads and apps.
target_link_libraries(file_io_registry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coef_train_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_drive_refinements_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_stats_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_raster_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_clearance_cost_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_belief_material_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_belief_material_net_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_belief_material_controller_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coph_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coph_model_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coph_learner_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coph_exchange_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coph_fleet_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_coph_cars_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_coph_driver_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_deploy_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coef_energy_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_rollout_grad_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_bike_rollout_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_ext_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# Its patch_callback samples the force patch with detail/material_rollout.h's inline sampler, and
# ACallbackGivingThePatchIsThePatch holds it to the patch source bit for bit. The rollouts sample
# in TUs built with -ffp-contract=off, so this one is too. Under the compiler's default (on for
# Clang, fast for GCC) the sampler's bilinear sums fuse into FMAs where the ISA has them (aarch64:
# the macOS arm64 lanes), and the callback's F and J move by an ulp.
if(NOT MSVC)
  set_source_files_properties(nav_material_ext_test.cpp
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(nav_material_ext_test.cpp PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

target_link_libraries(nav_coef_energy_grad_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_rollout_cuda_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_drive_cuda_parity_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_coef_energy_cuda_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_adam_cuda_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_train_cuda_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_train_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_material_optim_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_geom_rollout_grad_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_sim_world_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_yield_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(lod_select_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(lod_select_bench_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(geometry_simplify_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(lod_pyramid_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(lod_tiles_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(vis_frustum_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(vis_oracle_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(vis_grid_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(vis_tiler_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

foreach(_lsys_test lsys_rng_test lsys_expr_test lsys_parse_test lsys_derive_test
                   lsys_interp_test lsys_recipes_test lsys_svg_test lsys_forest_test
                   lsys_fields_test world_surface_test world_heightfield_test world_terrain_test world_scatter_test world_roads_test world_buildings_test world_theme_test world_sites_test world_road_mesh_test world_road_raster_test
                   world_raster_test world_bundle_test world_bundle_v2_test world_real_place_test world_generated_test world_spec_test world_family_test world_cloud_test world_weather_test world_water_bodies_test algo_distance_transform_test algo_det_math_test ocean_spectrum_test ocean_shore_test ocean_sea_test ocean_ewave_test ocean_wind_test)
  target_link_libraries(${_lsys_test} PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(${_lsys_test} PRIVATE cxx_std_17)
endforeach()

target_link_libraries(state_change_journal_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_subscription_router_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_sync_adapter_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_blob_store_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_chunked_blob_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_compression_registry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_codec_registry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_replica_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_authority_map_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_cluster_shard_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_message_bus_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_peer_registry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_write_policy_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_identity_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_device_key_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(media_rungs_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(voice_mixer_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(voice_monitor_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(room_media_client_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(fast_lane_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_distributed_metrics_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_delegation_manager_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_distributed_admin_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_cluster_membership_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_distributed_bench_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_message_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_bounded_queue_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_transport_inproc_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(room_intrinsics_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

if(NOT WIN32)
  target_link_libraries(state_transport_ipc_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_link_libraries(state_reconnect_resilience_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
endif()

target_link_libraries(state_blob_transport_integration_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_distributed_delegation_integration_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_link_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_send_message_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(stream_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(stream_raster_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(stream_to_image_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_link_cycles_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_expiry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_interest_filter_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_link_mode_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_writable_link_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_transparent_link_index_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_sync_adapter_link_forwarding_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_cross_cluster_link_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_link_bench_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_volume_codec_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_node_telemetry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_brick_manifest_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_data_hydrator_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_telemetry_aggregator_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_parser_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_types_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_deep_data_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_data_steps_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_hazards_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_groups_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(exec_pool_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_router_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_stress_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_moves_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_builtins_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_evaluator_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_stackless_evaluator_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_codec_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_exec_unicode_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_exec_stdlib_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_exec_heap_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_exec_grammar_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_exec_corpus_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(state_exec_coverage_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

# PEGTL is cvc's build-only dependency (not in cvc's exported interface), so the
# check links it directly; taocpp::pegtl comes from src/cvc/CMakeLists.txt.
target_link_libraries(state_exec_pegtl_test
  PRIVATE
    taocpp::pegtl
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_async_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(async_lane_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_scheduler_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_locks_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_locks_model_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_priority_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_intrinsics_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_channel_flow_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_stdio_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(stdio_edge_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_coordinator_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_bench_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_integration_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_exec_advanced_integration_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
if(TARGET state_exec_multiprocess_test)
  target_link_libraries(state_exec_multiprocess_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
endif()

if(CVC_STATE_MEMORY_MANAGER)
  target_link_libraries(state_memory_manager_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
endif()

target_link_libraries(state_list_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_deep_tree_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_delta_codec_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(file_state_blob_store_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(distributed_state_session_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_large_tree_bench_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_hash_partition_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_hybrid_time_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(world_clock_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(clock_driver_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(world_units_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_world_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(avatar_sim_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(holon_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(holon_sync_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(arena_world_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
# It reads arena.h, to know every tick count in the kernel's state.
target_compile_definitions(arena_world_test PRIVATE
  CVC_REPO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../..")

target_link_libraries(arena_host_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(arena_player_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(pose_stream_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_link_stats_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(room_scene_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(world_rules_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(room_avatar_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(room_chat_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(client_registry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(room_aoi_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(room_aoi_relay_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_codec_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_vehicle_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_energy_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_plant_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_plant_log_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_jolt_rollout_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_dyn_bike_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_dyn_spin_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_dyn_contact_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_dyn_ph_full_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_dyn_4w_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_dyn_bike_dg_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_potential_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_compose_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_convoy_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_compose_parity_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_microgrid_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_query_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_train_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(ph_mech_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(ph_floating_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(ph_go2_push_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_se2_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(ph_se2_train_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_terrain_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_sim_world_agents_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_binding_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_trace_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_arms_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_scrub_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_run_collection_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_runs_view_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(nav_coef_train_worlds_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(input_trace_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_parity_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_field_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_boat_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_hull_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_immersion_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_plant_host_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(physics_dyn_bike_plant_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(physics_dyn_4w_plant_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(physics_dyn_boat_plant_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(physics_mujoco_robot_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(physics_g1_walk_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)
target_link_libraries(physics_legged_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(physics_pose_tracker_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(geometry_height_field_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(world_geometry_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_route_follower_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_vehicle_route_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_world_planes_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(nav_world_grid_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(system_macro_headers_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_brick_frustum_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_conflict_ring_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_zstd_round_trip_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

target_link_libraries(state_session_status_test
  PRIVATE
    cvc
    GTest::gtest
    GTest::gtest_main
)

if(NOT WIN32)
  target_link_libraries(state_multiprocess_ipc_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_link_libraries(state_snapshot_protocol_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
endif()

if(TARGET state_transport_grpc_test)
  target_link_libraries(state_transport_grpc_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(state_transport_grpc_test PRIVATE cxx_std_17)
  list(APPEND TEST_TARGETS state_transport_grpc_test)
endif()

# arisrv's --tls-cert reload (state_tls_identity.h): which pairs the identity takes, and both gRPC
# planes serving a replaced pair to new handshakes while open connections keep theirs. Its
# certificates are OpenSSL's, made as it runs.
if(CVC_ENABLE_GRPC)
  find_package(OpenSSL QUIET COMPONENTS Crypto)
  if(TARGET OpenSSL::Crypto)
    add_executable(state_tls_identity_test state_tls_identity_test.cpp)
    target_link_libraries(state_tls_identity_test
      PRIVATE
        cvc
        OpenSSL::Crypto
        GTest::gtest
        GTest::gtest_main
    )
    target_compile_features(state_tls_identity_test PRIVATE cxx_std_17)
    # The library loads a pair into an SSL context where it has libssl (src/cvc/CMakeLists.txt):
    # its case runs where the same find_package finds it.
    find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
    if(NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
      target_compile_definitions(state_tls_identity_test PRIVATE CVC_TLS_TEST_SSL=1)
    endif()
    list(APPEND TEST_TARGETS state_tls_identity_test)
  endif()
endif()

if(TARGET state_transport_ws_test)
  target_link_libraries(state_transport_ws_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(state_transport_ws_test PRIVATE cxx_std_17)
  # Its wss:// cases end TLS in front of the relay with OpenSSL, under a certificate made as they
  # run (local_https_server.h). Without libssl they are left out; without libcvc's wss:// (libcurl)
  # they skip. With CVC_REQUIRE_WSS (CI's lanes) they fail rather than skip, and a configure that
  # would leave them out stops.
  find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
  if(NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
    target_link_libraries(state_transport_ws_test PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(state_transport_ws_test PRIVATE CVC_WS_TEST_TLS=1)
  elseif(NOT EMSCRIPTEN AND CVC_REQUIRE_WSS)
    message(FATAL_ERROR "CVC_REQUIRE_WSS: state_transport_ws_test's wss:// cases need OpenSSL's "
                        "libssl, which this configure did not find")
  endif()
  if(NOT EMSCRIPTEN AND CVC_REQUIRE_WSS)
    target_compile_definitions(state_transport_ws_test PRIVATE CVC_REQUIRE_WSS=1)
  endif()
  list(APPEND TEST_TARGETS state_transport_ws_test)
endif()

if(TARGET room_relay_integration_test)
  target_link_libraries(room_relay_integration_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(room_relay_integration_test PRIVATE cxx_std_17)
  # humanoid@1's G1 over the wire, when it has MuJoCo (skipped without).
  target_compile_definitions(room_relay_integration_test
    PRIVATE CVC_MUJOCO_MENAGERIE_DIR="${_cvc_menagerie}")
  list(APPEND TEST_TARGETS room_relay_integration_test)
endif()

if(TARGET call_rooms_relay_test)
  target_link_libraries(call_rooms_relay_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(call_rooms_relay_test PRIVATE cxx_std_17)
  list(APPEND TEST_TARGETS call_rooms_relay_test)
endif()

if(TARGET state_stream_transport_grpc_test)
  target_link_libraries(state_stream_transport_grpc_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(state_stream_transport_grpc_test PRIVATE cxx_std_17)
  list(APPEND TEST_TARGETS state_stream_transport_grpc_test)
endif()

if(TARGET stream_bridge_test)
  target_link_libraries(stream_bridge_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(stream_bridge_test PRIVATE cxx_std_17)
  list(APPEND TEST_TARGETS stream_bridge_test)
endif()

if(TARGET stream_relay_test)
  target_link_libraries(stream_relay_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(stream_relay_test PRIVATE cxx_std_17)
  list(APPEND TEST_TARGETS stream_relay_test)
endif()

if(TARGET room_media_test)
  target_link_libraries(room_media_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
  )
  target_compile_features(room_media_test PRIVATE cxx_std_17)
  list(APPEND TEST_TARGETS room_media_test)
endif()

# Set C++ standard to match the library
target_compile_features(app_test PRIVATE cxx_std_14)
target_compile_features(state_test PRIVATE cxx_std_14)
target_compile_features(voxels_test PRIVATE cxx_std_14)
target_compile_features(volume_test PRIVATE cxx_std_14)
if(TARGET geometry_test)
  target_compile_features(geometry_test PRIVATE cxx_std_14)
endif()
target_compile_features(procedural_geometry_test PRIVATE cxx_std_14)
target_compile_features(volume_ops_test PRIVATE cxx_std_14)
target_compile_features(volume_io_test PRIVATE cxx_std_17)
target_compile_features(volume_dicom_mat_test PRIVATE cxx_std_17)
target_compile_features(image_test PRIVATE cxx_std_17)
target_compile_features(magick_bootstrap_test PRIVATE cxx_std_17)
target_compile_features(model_test PRIVATE cxx_std_17)
target_compile_features(geometry_attributes_test PRIVATE cxx_std_17)
target_compile_features(utility_test PRIVATE cxx_std_17)
target_compile_features(nav_test PRIVATE cxx_std_17)
target_compile_features(nav_coef_train_test PRIVATE cxx_std_17)
target_compile_features(nav_material_test PRIVATE cxx_std_17)
target_compile_features(nav_belief_material_test PRIVATE cxx_std_17)
target_compile_features(nav_belief_material_net_test PRIVATE cxx_std_17)
target_compile_features(nav_belief_material_controller_test PRIVATE cxx_std_17)
target_compile_features(nav_material_deploy_test PRIVATE cxx_std_17)
target_compile_features(nav_coef_energy_test PRIVATE cxx_std_17)
target_compile_features(nav_material_rollout_grad_test PRIVATE cxx_std_17)
target_compile_features(nav_material_bike_rollout_test PRIVATE cxx_std_17)
target_compile_features(nav_material_ext_test PRIVATE cxx_std_17)
target_compile_features(nav_coef_energy_grad_test PRIVATE cxx_std_17)
target_compile_features(nav_material_rollout_cuda_test PRIVATE cxx_std_17)
target_compile_features(nav_drive_cuda_parity_test PRIVATE cxx_std_17)
target_compile_features(nav_coef_energy_cuda_test PRIVATE cxx_std_17)
target_compile_features(nav_material_adam_cuda_test PRIVATE cxx_std_17)
target_compile_features(nav_material_train_cuda_test PRIVATE cxx_std_17)
target_compile_features(nav_material_train_test PRIVATE cxx_std_17)
target_compile_features(nav_material_optim_test PRIVATE cxx_std_17)
target_compile_features(nav_geom_rollout_grad_test PRIVATE cxx_std_17)
target_compile_features(nav_sim_world_test PRIVATE cxx_std_17)
target_compile_features(nav_yield_test PRIVATE cxx_std_17)
# Let the sim_world gtest load the shipped reference policy from the source tree.
if(EXISTS "${PROJECT_SOURCE_DIR}/share/cvc/nav/coef_mlp.cvcnav")
  target_compile_definitions(nav_test PRIVATE
    CVC_NAV_SHIPPED_WEIGHTS="${PROJECT_SOURCE_DIR}/share/cvc/nav/coef_mlp.cvcnav")
  target_compile_definitions(nav_plant_test PRIVATE
    CVC_NAV_SHIPPED_WEIGHTS="${PROJECT_SOURCE_DIR}/share/cvc/nav/coef_mlp.cvcnav")
endif()
# Enable the CUDA parity tests (device-resident sim_world + CUDA trainer) when built.
if(CVC_ENABLE_CUDA)
  target_compile_definitions(nav_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_coef_train_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_drive_refinements_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_material_rollout_cuda_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_drive_cuda_parity_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_coef_energy_cuda_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_material_adam_cuda_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(nav_material_train_cuda_test PRIVATE CVC_ENABLE_CUDA)
  target_compile_definitions(volren_cuda_test PRIVATE CVC_ENABLE_CUDA)
endif()
target_compile_features(state_change_journal_test PRIVATE cxx_std_17)
target_compile_features(state_subscription_router_test PRIVATE cxx_std_17)
target_compile_features(state_sync_adapter_test PRIVATE cxx_std_17)
target_compile_features(state_blob_store_test PRIVATE cxx_std_17)
target_compile_features(state_chunked_blob_test PRIVATE cxx_std_17)
target_compile_features(state_compression_registry_test PRIVATE cxx_std_17)
target_compile_features(state_codec_registry_test PRIVATE cxx_std_17)
target_compile_features(state_replica_test PRIVATE cxx_std_17)
target_compile_features(state_authority_map_test PRIVATE cxx_std_17)
target_compile_features(state_cluster_shard_test PRIVATE cxx_std_17)
target_compile_features(state_message_bus_test PRIVATE cxx_std_17)
target_compile_features(state_peer_registry_test PRIVATE cxx_std_17)
target_compile_features(state_write_policy_test PRIVATE cxx_std_17)
target_compile_features(state_identity_test PRIVATE cxx_std_17)
target_compile_features(state_device_key_test PRIVATE cxx_std_17)
target_compile_features(media_rungs_test PRIVATE cxx_std_17)
target_compile_features(voice_mixer_test PRIVATE cxx_std_17)
target_compile_features(voice_monitor_test PRIVATE cxx_std_17)
target_compile_features(room_media_client_test PRIVATE cxx_std_17)
target_compile_features(fast_lane_test PRIVATE cxx_std_17)
target_compile_features(state_distributed_metrics_test PRIVATE cxx_std_17)
target_compile_features(state_delegation_manager_test PRIVATE cxx_std_17)
target_compile_features(state_distributed_admin_test PRIVATE cxx_std_17)
target_compile_features(state_cluster_membership_test PRIVATE cxx_std_17)
target_compile_features(state_distributed_bench_test PRIVATE cxx_std_17)
target_compile_features(state_message_test PRIVATE cxx_std_17)
target_compile_features(state_bounded_queue_test PRIVATE cxx_std_17)
target_compile_features(state_transport_inproc_test PRIVATE cxx_std_17)
target_compile_features(room_intrinsics_test PRIVATE cxx_std_17)
if(NOT WIN32)
  target_compile_features(state_transport_ipc_test PRIVATE cxx_std_17)
  target_compile_features(state_reconnect_resilience_test PRIVATE cxx_std_17)
endif()
target_compile_features(state_blob_transport_integration_test PRIVATE cxx_std_17)
target_compile_features(state_distributed_delegation_integration_test PRIVATE cxx_std_17)
target_compile_features(state_link_test PRIVATE cxx_std_17)
target_compile_features(state_send_message_test PRIVATE cxx_std_17)
target_compile_features(stream_test PRIVATE cxx_std_17)
target_compile_features(stream_to_image_test PRIVATE cxx_std_17)
target_compile_features(state_link_cycles_test PRIVATE cxx_std_17)
target_compile_features(state_expiry_test PRIVATE cxx_std_17)
target_compile_features(state_interest_filter_test PRIVATE cxx_std_17)
target_compile_features(state_link_mode_test PRIVATE cxx_std_17)
target_compile_features(state_writable_link_test PRIVATE cxx_std_17)
target_compile_features(state_transparent_link_index_test PRIVATE cxx_std_17)
target_compile_features(state_sync_adapter_link_forwarding_test PRIVATE cxx_std_17)
target_compile_features(state_cross_cluster_link_test PRIVATE cxx_std_17)
target_compile_features(state_link_bench_test PRIVATE cxx_std_17)
target_compile_features(state_exec_parser_test PRIVATE cxx_std_20)
target_compile_features(state_exec_types_test PRIVATE cxx_std_20)
target_compile_features(state_exec_deep_data_test PRIVATE cxx_std_20)
target_compile_features(state_exec_exceptions_test PRIVATE cxx_std_20)
target_compile_features(state_exec_async_calls_test PRIVATE cxx_std_20)
target_compile_features(state_exec_data_steps_test PRIVATE cxx_std_20)
target_compile_features(state_exec_hazards_test PRIVATE cxx_std_20)
target_compile_features(state_exec_groups_test PRIVATE cxx_std_20)
target_compile_features(exec_pool_test PRIVATE cxx_std_20)
target_compile_features(state_exec_router_test PRIVATE cxx_std_20)
target_compile_features(state_exec_stress_test PRIVATE cxx_std_20)
target_compile_features(state_exec_moves_test PRIVATE cxx_std_20)
target_compile_features(state_exec_builtins_test PRIVATE cxx_std_20)
target_compile_features(state_exec_evaluator_test PRIVATE cxx_std_20)
target_compile_features(state_exec_stackless_evaluator_test PRIVATE cxx_std_20)
target_compile_features(state_exec_codec_test PRIVATE cxx_std_20)
target_compile_features(state_exec_unicode_test PRIVATE cxx_std_20)
target_compile_features(state_exec_stdlib_test PRIVATE cxx_std_20)
target_compile_features(state_exec_heap_test PRIVATE cxx_std_20)
target_compile_features(state_exec_grammar_test PRIVATE cxx_std_20)
target_compile_features(state_exec_corpus_test PRIVATE cxx_std_20)
target_compile_features(state_exec_coverage_test PRIVATE cxx_std_20)
target_compile_features(state_exec_pegtl_test PRIVATE cxx_std_20)
target_compile_features(state_exec_async_test PRIVATE cxx_std_20)
target_compile_features(async_lane_test PRIVATE cxx_std_20)
target_compile_features(state_exec_scheduler_test PRIVATE cxx_std_20)
target_compile_features(state_exec_locks_test PRIVATE cxx_std_20)
target_compile_features(state_exec_locks_model_test PRIVATE cxx_std_20)
target_compile_features(state_exec_priority_test PRIVATE cxx_std_20)
target_compile_features(state_exec_intrinsics_test PRIVATE cxx_std_20)
target_compile_features(state_exec_channel_flow_test PRIVATE cxx_std_20)
target_compile_features(state_exec_stdio_test PRIVATE cxx_std_20)
target_compile_features(stdio_edge_test PRIVATE cxx_std_20)
target_compile_features(state_exec_coordinator_test PRIVATE cxx_std_20)
target_compile_features(state_exec_bench_test PRIVATE cxx_std_20)
target_compile_features(state_exec_integration_test PRIVATE cxx_std_20)
target_compile_features(state_exec_advanced_integration_test PRIVATE cxx_std_20)
if(TARGET state_exec_multiprocess_test)
  target_compile_features(state_exec_multiprocess_test PRIVATE cxx_std_20)
endif()
if(TARGET relay_world_bench)
  target_link_libraries(relay_world_bench PRIVATE cvc)
  target_compile_features(relay_world_bench PRIVATE cxx_std_20)
endif()
if(TARGET state_exec_bench)
  target_link_libraries(state_exec_bench PRIVATE cvc)
  target_compile_features(state_exec_bench PRIVATE cxx_std_20)
endif()
if(CVC_STATE_MEMORY_MANAGER)
  target_compile_features(state_memory_manager_test PRIVATE cxx_std_17)
endif()
target_compile_features(state_list_test PRIVATE cxx_std_17)
target_compile_features(state_deep_tree_test PRIVATE cxx_std_17)
target_compile_features(state_delta_codec_test PRIVATE cxx_std_17)
target_compile_features(state_volume_codec_test PRIVATE cxx_std_17)
target_compile_features(state_brick_manifest_test PRIVATE cxx_std_17)
target_compile_features(state_data_hydrator_test PRIVATE cxx_std_17)
target_compile_features(state_node_telemetry_test PRIVATE cxx_std_17)
target_compile_features(state_telemetry_aggregator_test PRIVATE cxx_std_17)
target_compile_features(file_state_blob_store_test PRIVATE cxx_std_17)
target_compile_features(distributed_state_session_test PRIVATE cxx_std_17)
target_compile_features(state_large_tree_bench_test PRIVATE cxx_std_17)
target_compile_features(state_hash_partition_test PRIVATE cxx_std_17)
target_compile_features(state_hybrid_time_test PRIVATE cxx_std_17)
target_compile_features(world_clock_test PRIVATE cxx_std_17)
target_compile_features(clock_driver_test PRIVATE cxx_std_17)
target_compile_features(world_units_test PRIVATE cxx_std_17)
target_compile_features(physics_world_test PRIVATE cxx_std_17)
target_compile_features(avatar_sim_test PRIVATE cxx_std_17)
target_compile_features(holon_test PRIVATE cxx_std_17)
target_compile_features(holon_sync_test PRIVATE cxx_std_17)
target_compile_features(arena_world_test PRIVATE cxx_std_20)
target_compile_features(arena_host_test PRIVATE cxx_std_20)
target_compile_features(arena_player_test PRIVATE cxx_std_20)
target_compile_features(pose_stream_test PRIVATE cxx_std_17)
target_compile_features(state_link_stats_test PRIVATE cxx_std_17)
target_compile_features(room_scene_test PRIVATE cxx_std_17)
target_compile_features(world_rules_test PRIVATE cxx_std_20)
target_compile_features(room_avatar_test PRIVATE cxx_std_17)
target_compile_features(room_chat_test PRIVATE cxx_std_20)
target_compile_features(client_registry_test PRIVATE cxx_std_20)
target_compile_features(room_aoi_test PRIVATE cxx_std_17)
target_compile_features(room_aoi_relay_test PRIVATE cxx_std_17)
target_compile_features(physics_codec_test PRIVATE cxx_std_17)
target_compile_features(physics_field_test PRIVATE cxx_std_17)
target_compile_features(physics_hull_test PRIVATE cxx_std_17)
target_compile_features(physics_immersion_test PRIVATE cxx_std_17)
target_compile_features(physics_boat_test PRIVATE cxx_std_17)
target_compile_features(physics_vehicle_test PRIVATE cxx_std_17)
target_compile_features(physics_energy_test PRIVATE cxx_std_17)
target_compile_features(nav_plant_test PRIVATE cxx_std_17)
target_compile_features(physics_plant_log_test PRIVATE cxx_std_17)
target_compile_features(physics_jolt_rollout_test PRIVATE cxx_std_17)
target_compile_features(nav_dyn_bike_test PRIVATE cxx_std_17)
target_compile_features(nav_dyn_bike_dg_test PRIVATE cxx_std_17)
target_compile_features(nav_dyn_4w_test PRIVATE cxx_std_17)
target_compile_features(nav_dyn_spin_test PRIVATE cxx_std_17)
target_compile_features(physics_dyn_contact_test PRIVATE cxx_std_17)
target_compile_features(nav_dyn_ph_full_test PRIVATE cxx_std_17)
target_compile_features(nav_potential_test PRIVATE cxx_std_17)
target_compile_features(ph_compose_test PRIVATE cxx_std_17)
target_compile_features(ph_compose_parity_test PRIVATE cxx_std_17)
target_compile_features(ph_microgrid_test PRIVATE cxx_std_17)
target_compile_features(ph_query_test PRIVATE cxx_std_17)
target_compile_features(ph_train_test PRIVATE cxx_std_17)
target_compile_features(ph_mech_test PRIVATE cxx_std_17)
target_compile_features(ph_floating_test PRIVATE cxx_std_17)
target_compile_features(ph_go2_push_test PRIVATE cxx_std_17)
target_compile_features(ph_convoy_test PRIVATE cxx_std_17)
target_compile_features(ph_se2_test PRIVATE cxx_std_17)
target_compile_features(ph_se2_train_test PRIVATE cxx_std_17)
target_compile_features(nav_terrain_test PRIVATE cxx_std_17)
target_compile_features(nav_binding_test PRIVATE cxx_std_17)
target_compile_features(nav_trace_test PRIVATE cxx_std_17)
target_compile_features(nav_arms_test PRIVATE cxx_std_20)
target_compile_features(nav_scrub_test PRIVATE cxx_std_20)
target_compile_features(nav_run_collection_test PRIVATE cxx_std_20)
target_compile_features(nav_runs_view_test PRIVATE cxx_std_20)
target_compile_features(nav_coef_train_worlds_test PRIVATE cxx_std_17)
target_compile_features(input_trace_test PRIVATE cxx_std_17)
target_compile_features(nav_sim_world_agents_test PRIVATE cxx_std_17)
target_compile_features(physics_parity_test PRIVATE cxx_std_17)
target_compile_features(physics_pose_tracker_test PRIVATE cxx_std_17)
target_compile_features(physics_plant_host_test PRIVATE cxx_std_20)
target_compile_features(physics_dyn_bike_plant_test PRIVATE cxx_std_17)
target_compile_features(physics_dyn_4w_plant_test PRIVATE cxx_std_17)
target_compile_features(physics_dyn_boat_plant_test PRIVATE cxx_std_17)
target_compile_features(physics_mujoco_robot_test PRIVATE cxx_std_17)
target_compile_features(physics_g1_walk_test PRIVATE cxx_std_20)
target_compile_features(physics_legged_test PRIVATE cxx_std_17)
target_compile_features(geometry_height_field_test PRIVATE cxx_std_17)
target_compile_features(world_geometry_test PRIVATE cxx_std_17)
target_compile_features(nav_world_planes_test PRIVATE cxx_std_17)
target_compile_features(nav_world_grid_test PRIVATE cxx_std_17)
target_compile_features(nav_vehicle_route_test PRIVATE cxx_std_17)
target_compile_features(nav_route_follower_test PRIVATE cxx_std_17)
target_compile_features(system_macro_headers_test PRIVATE cxx_std_20)
target_compile_features(state_brick_frustum_test PRIVATE cxx_std_17)
target_compile_features(state_conflict_ring_test PRIVATE cxx_std_17)
target_compile_features(state_zstd_round_trip_test PRIVATE cxx_std_17)
target_compile_features(state_session_status_test PRIVATE cxx_std_17)
if(NOT WIN32)
  target_compile_features(state_multiprocess_ipc_test PRIVATE cxx_std_17)
  target_compile_features(state_snapshot_protocol_test PRIVATE cxx_std_17)
endif()

# Only build HDF5-dependent tests when HDF5 support is enabled
if(CVC_USING_HDF5 AND NOT CVC_HDF5_DISABLED)
  # Mirror src/cvc/CMakeLists.txt: prefer CONFIG (vcpkg), fall back to
  # MODULE (apt/brew). The cvc target already links against HDF5, so
  # this lookup is just to populate HDF5_LIBRARIES / HDF5_INCLUDE_DIRS
  # for hdf5_test.cpp.
  set(_hdf5_config_targets "")
  find_package(hdf5 CONFIG QUIET)
  if(hdf5_FOUND)
    foreach(_cand
        hdf5::hdf5-shared hdf5::hdf5-static hdf5::hdf5
        hdf5::hdf5_cpp-shared hdf5::hdf5_cpp-static hdf5::hdf5_cpp)
      if(TARGET ${_cand})
        list(APPEND _hdf5_config_targets ${_cand})
      endif()
    endforeach()
  endif()
  if(_hdf5_config_targets)
    set(HDF5_LIBRARIES ${_hdf5_config_targets})
    set(HDF5_INCLUDE_DIRS "")
  else()
    find_package(HDF5 REQUIRED COMPONENTS C CXX)
  endif()
  add_executable(hdf5_test hdf5_test.cpp)
  target_link_libraries(hdf5_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
      ${HDF5_LIBRARIES}
  )
  target_include_directories(hdf5_test PRIVATE ${HDF5_INCLUDE_DIRS})
  target_compile_features(hdf5_test PRIVATE cxx_std_14)
  list(APPEND TEST_TARGETS hdf5_test)

  # Volume-level HDF5 backend tests (hdf5_io.cpp via volume::read/write,
  # volume_file_info, |object addressing) — separate target so hdf5_test
  # stays the low-level hdf5_utils suite.
  add_executable(hdf5_volume_test hdf5_volume_test.cpp)
  target_link_libraries(hdf5_volume_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
      ${HDF5_LIBRARIES}
  )
  target_include_directories(hdf5_volume_test PRIVATE ${HDF5_INCLUDE_DIRS})
  target_compile_features(hdf5_volume_test PRIVATE cxx_std_14)
  list(APPEND TEST_TARGETS hdf5_volume_test)

  # LOD pyramid persistence (cvc::lod::write/read_*_pyramid + read_lod_index) —
  # scene.cvch5 round-trip; needs HDF5 like the rest of this block.
  add_executable(lod_store_test lod_store_test.cpp)
  target_link_libraries(lod_store_test
    PRIVATE
      cvc
      GTest::gtest
      GTest::gtest_main
      ${HDF5_LIBRARIES}
  )
  target_include_directories(lod_store_test PRIVATE ${HDF5_INCLUDE_DIRS})
  target_compile_features(lod_store_test PRIVATE cxx_std_14)
  list(APPEND TEST_TARGETS lod_store_test)
else()
  message(STATUS "HDF5 disabled; skipping hdf5_test")
endif()

# Register tests with CTest
include(GoogleTest)

# ── macOS test-discovery robustness ───────────────────────────────────────
# gtest_discover_tests defaults to POST_BUILD mode: it runs each freshly-built
# test executable at BUILD time to enumerate its cases. On the macOS *debug* CI
# that is fragile — every launch dyld-loads the full libcvc-deps dylib closure
# (~30 libs: boost, Magick++, hdf5, tiff, gmp/mpfr, …) and, under parallel-build
# CPU contention, intermittently exceeds the 5 s default DISCOVERY_TIMEOUT. The
# exe is killed before it prints its --gtest_list_tests JSON, so CMake's
# ParseTestList aborts the *build* with "Syntax error: value, object or array
# expected". The offending test varied run to run — the signature of a timeout,
# not a real per-test crash. Release binaries load fast enough to stay under
# 5 s, which is why only macos-debug failed.
#
# Fix (macOS only, so Linux/Windows POST_BUILD behavior — including Windows'
# build-time DLL-PATH setup for discovery — is left untouched): run discovery at
# TEST time (PRE_TEST), moving it off the build critical path, and give cold
# dyld loads a generous timeout. macOS binaries resolve their deps via embedded
# @rpath, so test-time discovery needs no extra environment. _gtest_discover_tests
# is the original module command, shadowed here by a same-named macro so every
# bare gtest_discover_tests(<target>) call below inherits these options.
if(APPLE)
  macro(gtest_discover_tests)
    _gtest_discover_tests(${ARGV} DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)
  endmacro()
else()
  # Windows and Linux: the same 5 s-timeout failure mode as macOS, from CPU
  # contention on a saturated runner. POST_BUILD discovery runs each
  # freshly-built test exe at build time to list its cases, and the exe
  # finishes printing its --gtest_list_tests output but is killed before it
  # *exits* within the 5 s default — a timeout, not a real per-test hang; those
  # exes exit promptly on an unloaded runner. Observed:
  #  - Windows, under nvcc contention from the CUDA nav translation units
  #    (drive.cu / coef_train.cu): state_write_policy_test and
  #    state_brick_manifest_test.
  #  - Linux, sanitizers / asan-ubsan on transfix/libcvc#1712 (2026-12-07, run
  #    47733368026): thread_pool_test at build step 702/780 while the runner
  #    linked many ASan binaries ("Process terminated due to timeout").
  # Keep POST_BUILD (Windows relies on its build-time DLL-PATH setup for
  # discovery) and just give it the same generous timeout.
  macro(gtest_discover_tests)
    _gtest_discover_tests(${ARGV} DISCOVERY_TIMEOUT 120)
  endmacro()
endif()

# ── Discovery drift guard, registration side ──────────────────────────────
# nav_coef_train_test sat in TEST_TARGETS, compiled green, and never ran:
# nothing called gtest_discover_tests() on it, and the TEST_TARGETS guard at
# the bottom of this file only proves a target *builds* under `check`, not
# that CTest knows about it. Route every discovery through this wrapper so
# the guard can also prove each TEST_TARGETS entry is registered with CTest.
# Plain-main() targets registered via add_test() append themselves to
# CVC_REGISTERED_TESTS directly.
function(cvc_discover_tests target)
  gtest_discover_tests(${target} ${ARGN})
  set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS ${target})
endfunction()

# docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a: OS programs run to completion (cvc/core/process.h,
# cvc/core/proc_policy.h). The test runs proc_echo, built beside it, instead of cat or sh, so it runs
# the same on every platform; proc_echo needs nothing but the C library at run time, since the
# programs it is run as get a clean environment (no LD_LIBRARY_PATH).
if(NOT EMSCRIPTEN)
  add_executable(proc_echo proc_echo.cpp)
  target_compile_features(proc_echo PRIVATE cxx_std_17)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND NOT APPLE)
    target_link_options(proc_echo PRIVATE -static-libstdc++ -static-libgcc)
  endif()
  if(WIN32)
    target_link_libraries(proc_echo PRIVATE shell32) # CommandLineToArgvW
  endif()
  add_executable(ariadne_proc_test ariadne_proc_test.cpp)
  target_link_libraries(ariadne_proc_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  if(WIN32)
    target_link_libraries(ariadne_proc_test PRIVATE shell32) # CommandLineToArgvW
  endif()
  target_compile_features(ariadne_proc_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_proc_test proc_echo)
  list(APPEND TEST_TARGETS ariadne_proc_test)
  cvc_discover_tests(ariadne_proc_test)
  # ... and the host side, proc-run itself (cvc/ariadne/proc_host.h): the --proc-* flags, the
  # warnings and log lines, the verb from a script and from a document's programs.
  add_executable(ariadne_proc_host_test ariadne_proc_host_test.cpp)
  target_link_libraries(ariadne_proc_host_test PRIVATE cvc GTest::gtest GTest::gtest_main)
  target_compile_features(ariadne_proc_host_test PRIVATE cxx_std_20)
  add_dependencies(ariadne_proc_host_test proc_echo)
  list(APPEND TEST_TARGETS ariadne_proc_host_test)
  cvc_discover_tests(ariadne_proc_host_test)
endif()

cvc_discover_tests(app_test)
foreach(_cvc_port_test IN LISTS CVC_PORT_TESTS)
  if(_cvc_port_test STREQUAL "segmentation_intrinsics_test" OR
     _cvc_port_test STREQUAL "tiler_intrinsics_test")
    # AnActionStartsItUnderTheDefaultLimits runs a 160^3 segmentation (a 30-slice tube's tiling)
    # through an action's frame loop: 93-101 s (109-111 s) in a Debug job, and past ctest's 300 s on
    # a loaded runner (three times over in one job; the tiler's on transfix/libcvc#1351's run
    # 44274032889, where the segmentation took 548 s). The test's own loop allows 900 s too.
    cvc_discover_tests(${_cvc_port_test} PROPERTIES TIMEOUT 900)
  else()
    cvc_discover_tests(${_cvc_port_test})
  endif()
endforeach()
cvc_discover_tests(thread_pool_test)
cvc_discover_tests(thread_class_test)
cvc_discover_tests(text_test)
cvc_discover_tests(ariadne_loader_test)
cvc_discover_tests(ariadne_schema_test)
cvc_discover_tests(ariadne_ui_theme_test)
cvc_discover_tests(ariadne_appearance_test)
cvc_discover_tests(ariadne_doc_coverage_test)
cvc_discover_tests(ariadne_fmt_test)
cvc_discover_tests(ariadne_doc_fetch_test)
cvc_discover_tests(ariadne_scene_tf_test)
cvc_discover_tests(ariadne_runtime_test)
# The boat node's tests drive a boat across a lake on the physics world's fluid (76 and 156 s in a
# Debug job before #1318's inertial fluid; past ctest's 300 s after it), and the crate drifting in
# the scene's wind runs as long: 900 s each, as the segmentation action test has.
cvc_discover_tests(ariadne_scene_world_test PROPERTIES TIMEOUT 900)
cvc_discover_tests(ariadne_scene_quality_test)
# Its nav documents run a swarm of 800 and a fleet of 240 for a few hundred frames (seconds in a
# Release build; the sanitizer lanes are slower).
cvc_discover_tests(ariadne_scene_mirror_test PROPERTIES TIMEOUT 900)
cvc_discover_tests(ariadne_camera_rig_test)
cvc_discover_tests(physics_pose_binding_test)
cvc_discover_tests(ariadne_scene_swarm_test)
cvc_discover_tests(ariadne_server_document_test)
cvc_discover_tests(ariadne_ftxui_test)
cvc_discover_tests(ariadne_deep_nesting_test)
cvc_discover_tests(ariadne_grants_test)
cvc_discover_tests(ariadne_contributes_test)
cvc_discover_tests(ariadne_chart_test)
cvc_discover_tests(ariadne_heatmap_test)
cvc_discover_tests(ariadne_canvas_test)
# The terminals' canvas cases again under NO_COLOR (FTXUI then has no colours, read once): a
# headless draw sets its palette for its own walk, and a press's walk must build what it drew. The
# charts and plots drawn as pictures (CV8a) are among them.
add_test(NAME ariadne_canvas_test_no_color
         COMMAND ariadne_canvas_test --gtest_filter=AriadneCanvasTerminal.*)
set_tests_properties(ariadne_canvas_test_no_color PROPERTIES ENVIRONMENT "NO_COLOR=1")
cvc_discover_tests(ariadne_canvas_geometry_test)
# arena_test's bot runs (test 7) play 10 minutes at 60, 120 and 240 Hz.
cvc_discover_tests(arena_test PROPERTIES TIMEOUT 900)
cvc_discover_tests(arena_levels_test)
cvc_discover_tests(ariadne_settings_test)
cvc_discover_tests(ariadne_term_graphics_test)
cvc_discover_tests(ariadne_media_test)
cvc_discover_tests(ariadne_files_test)
cvc_discover_tests(ariadne_host_test)
cvc_discover_tests(ariadne_requires_test)
cvc_discover_tests(ariadne_registries_test)
cvc_discover_tests(multi_app_integration_test)
cvc_discover_tests(ariadne_script_engine_test)
if(TARGET ariadne_wasm_test)
  cvc_discover_tests(ariadne_wasm_test)
  cvc_discover_tests(ariadne_wasm_transform_test)
endif()
cvc_discover_tests(ariadne_stream_view_test)
cvc_discover_tests(ariadne_bind_test)
cvc_discover_tests(x11_macro_headers_test)
cvc_discover_tests(net_http_client_test)
cvc_discover_tests(ariadne_data_test)
cvc_discover_tests(ariadne_world_dataset_test PROPERTIES TIMEOUT 900)
cvc_discover_tests(net_ws_client_test)
cvc_discover_tests(net_policy_test)
cvc_discover_tests(e2ee_test)
cvc_discover_tests(ariadne_e2ee_test)
# A build with libsodium and OpenSSL has end-to-end encrypted streams: there their cases must run,
# not skip (CVC_REQUIRE_E2EE turns a skip into a failure).
if(CVC_HAVE_SODIUM AND TARGET OpenSSL::Crypto)
  cvc_discover_tests(ariadne_room_streams_test PROPERTIES ENVIRONMENT "CVC_REQUIRE_E2EE=1")
  cvc_discover_tests(relay_stream_e2ee_test PROPERTIES ENVIRONMENT "CVC_REQUIRE_E2EE=1")
else()
  cvc_discover_tests(ariadne_room_streams_test)
  cvc_discover_tests(relay_stream_e2ee_test)
endif()
# A call's frames need libsodium alone: a build with it must run them (call_frame.h).
if(CVC_HAVE_SODIUM)
  cvc_discover_tests(call_frame_test PROPERTIES ENVIRONMENT "CVC_REQUIRE_E2EE=1")
else()
  cvc_discover_tests(call_frame_test)
endif()
# A call's session needs device keys (OpenSSL) as well.
if(CVC_HAVE_SODIUM AND TARGET OpenSSL::Crypto)
  cvc_discover_tests(call_e2ee_test PROPERTIES ENVIRONMENT "CVC_REQUIRE_E2EE=1")
else()
  cvc_discover_tests(call_e2ee_test)
endif()
cvc_discover_tests(relay_streams_test)
cvc_discover_tests(net_oidc_test)
cvc_discover_tests(call_token_test)
cvc_discover_tests(call_rooms_test)
cvc_discover_tests(ariadne_net_principal_test)
cvc_discover_tests(ariadne_net_socket_test)
cvc_discover_tests(ariadne_main_window_test)
cvc_discover_tests(ariadne_saved_settings_test)
cvc_discover_tests(ariadne_main_view_test)
cvc_discover_tests(ariadne_aria_test)
cvc_discover_tests(ariadne_doc_link_test)
cvc_discover_tests(ariadne_opening_test)
cvc_discover_tests(mol_rcsb_test)
cvc_discover_tests(shell_remote_golden)
cvc_discover_tests(ariadne_sandbox_test)
if(TARGET ariadne_sandbox_process_test)
  # 16 processes at once in The17thIsRefusedNamingTheLimit, each loading libcvc.
  cvc_discover_tests(ariadne_sandbox_process_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_replica_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_programs_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_move_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_canvas_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_arena_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_examples_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(state_transport_pipe_test)
  cvc_discover_tests(ariadne_sandbox_buffers_test)
  cvc_discover_tests(ariadne_sandbox_readers_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_players_test PROPERTIES TIMEOUT 600)
  cvc_discover_tests(ariadne_sandbox_confine_test PROPERTIES TIMEOUT 600)
endif()
if(TARGET ariadne_ari_move_test)
  # NoAnswerRollsItBack waits out kAriMoveAckSeconds (15 s).
  cvc_discover_tests(ariadne_ari_move_test PROPERTIES TIMEOUT 300)
endif()
if(TARGET net_engine_test)
  # The fan-out case connects 6000 loopback clients (12000 descriptors; it lowers N to fit the
  # limit): seconds in a Release build, longer in Debug or under a sanitizer.
  cvc_discover_tests(net_engine_test PROPERTIES TIMEOUT 600)
endif()
cvc_discover_tests(uri_http_cache_test)
cvc_discover_tests(state_test)
cvc_discover_tests(state_lifetime_stress_test)
cvc_discover_tests(voxels_test)
cvc_discover_tests(volume_test)
cvc_discover_tests(volren_math_test)
cvc_discover_tests(volren_camera_test)
cvc_discover_tests(volren_tf_test)
cvc_discover_tests(volren_kernels_test)
cvc_discover_tests(volren_render_test)
cvc_discover_tests(volren_pass_test)
cvc_discover_tests(volren_state_test)
cvc_discover_tests(volren_cuda_test)
cvc_discover_tests(volslice_test)
cvc_discover_tests(volslice_state_test)
if(TARGET geometry_test)
  cvc_discover_tests(geometry_test)
endif()
if(TARGET tiler_bunny_test)
  # About 13 s in Release; a Debug job runs the SDF and the tiling many times slower, so in Debug
  # its suite is TilerBunnyIntegration, a heavy suite PRs skip (tiler_bunny_test.cpp). 900 s, as
  # tiler_intrinsics_test has, for the Release pushes that run the heavy suites.
  cvc_discover_tests(tiler_bunny_test PROPERTIES TIMEOUT 900)
endif()
if(TARGET algorithm_test)
  cvc_discover_tests(algorithm_test)
endif()
cvc_discover_tests(volume_ops_test)
cvc_discover_tests(contour_tree_test)
cvc_discover_tests(contour_spectrum_test)
cvc_discover_tests(mesh_contour_test)
cvc_discover_tests(tf_model_test)
cvc_discover_tests(tf_editor_test)
cvc_discover_tests(tf_overlays_test)
# RUN_SERIAL: these tests bound how long one scheduler pump takes (a frame must stay near its
# slice), and parallel ctest jobs preempting the thread would stretch a pump past the bound.
cvc_discover_tests(tf_overlay_tasks_test PROPERTIES RUN_SERIAL TRUE)
cvc_discover_tests(volume_io_test)
cvc_discover_tests(volume_dicom_mat_test)
cvc_discover_tests(image_test)
cvc_discover_tests(magick_bootstrap_test)
cvc_discover_tests(model_test)
cvc_discover_tests(geometry_attributes_test)
cvc_discover_tests(utility_test)
cvc_discover_tests(file_io_registry_test)
cvc_discover_tests(nav_test)
cvc_discover_tests(nav_coef_train_test)
cvc_discover_tests(nav_drive_refinements_test)
cvc_discover_tests(nav_stats_test)
cvc_discover_tests(nav_clearance_cost_test)
cvc_discover_tests(nav_material_test)
cvc_discover_tests(nav_belief_material_test)
cvc_discover_tests(nav_belief_material_net_test)
cvc_discover_tests(nav_belief_material_controller_test)
cvc_discover_tests(nav_coph_test)
cvc_discover_tests(nav_coph_model_test)
cvc_discover_tests(nav_coph_learner_test)
cvc_discover_tests(nav_coph_exchange_test)
# The fleet's long run (CophFleet.TheEnergyAccountStaysAtRoundOffOverALongRun: the crossing until
# both agents are at their goals, about 780 ticks each) takes about 4 s in Release and 70 s in a
# Debug job, mostly in the learner's updates, and a PR's Debug ctest gives a test without a TIMEOUT
# of its own 300 s (ci.yml), which a slow runner misses: it timed out on all three tries on
# transfix/libcvc#1452's run 45049798289, where this executable's other cases ran 4.2-4.7 times
# slower than usual. Its own budget, as the segmentation action test has, so a slow box fails on a
# real hang only.
cvc_discover_tests(nav_coph_fleet_test PROPERTIES TIMEOUT 900)
# G13's five cases (CophCarsGolden: each replays both cars' learners over the 120 ticks) take
# about 21 s each in a Debug job and 116 s on the slow runner of transfix/libcvc#1461's first run,
# where the fleet's goldens took 25 s against 5. The same budget as the fleet's.
cvc_discover_tests(nav_coph_cars_test PROPERTIES TIMEOUT 900)
# The driver's runs (CophDriver: two cars crossing the field, about 485 ticks; a car stopped by a
# block until it has stood still for 6 s) take about 2 s each in Release. On the slow runner of
# transfix/libcvc#1461's first run the crossing took 298 s in a Debug job. The same budget as the
# fleet's.
cvc_discover_tests(nav_coph_driver_test PROPERTIES TIMEOUT 900)
cvc_discover_tests(nav_material_deploy_test)
cvc_discover_tests(nav_material_raster_test)
cvc_discover_tests(nav_coef_energy_test)
cvc_discover_tests(nav_material_rollout_grad_test)
cvc_discover_tests(nav_material_bike_rollout_test)
cvc_discover_tests(nav_material_ext_test)
cvc_discover_tests(nav_coef_energy_grad_test)
cvc_discover_tests(nav_material_rollout_cuda_test)
cvc_discover_tests(nav_drive_cuda_parity_test)
cvc_discover_tests(nav_coef_energy_cuda_test)
cvc_discover_tests(nav_material_adam_cuda_test)
cvc_discover_tests(nav_material_train_cuda_test)
cvc_discover_tests(nav_material_train_test)
cvc_discover_tests(nav_material_optim_test)
cvc_discover_tests(nav_geom_rollout_grad_test)
cvc_discover_tests(nav_sim_world_test)
cvc_discover_tests(nav_yield_test)
cvc_discover_tests(lod_select_test)
cvc_discover_tests(lod_select_bench_test)
cvc_discover_tests(geometry_simplify_test)
cvc_discover_tests(lod_pyramid_test)
cvc_discover_tests(lod_tiles_test)
cvc_discover_tests(vis_frustum_test)
cvc_discover_tests(vis_oracle_test)
cvc_discover_tests(vis_grid_test)
cvc_discover_tests(vis_tiler_test)
foreach(_lsys_test lsys_rng_test lsys_expr_test lsys_parse_test lsys_derive_test
                   lsys_interp_test lsys_recipes_test lsys_svg_test lsys_forest_test
                   lsys_fields_test world_surface_test world_heightfield_test world_terrain_test world_scatter_test world_roads_test world_buildings_test world_theme_test world_sites_test world_road_mesh_test world_road_raster_test
                   world_raster_test world_bundle_test world_bundle_v2_test world_real_place_test world_generated_test world_spec_test world_family_test world_cloud_test world_weather_test world_water_bodies_test algo_distance_transform_test algo_det_math_test ocean_spectrum_test ocean_shore_test ocean_sea_test ocean_wind_test)
  cvc_discover_tests(${_lsys_test})
endforeach()
# The water's long runs (a channel's walls, a thin wall, a moving source's wake) take 105-195 s
# each in a Debug build, and a PR's Debug ctest gives a test without a TIMEOUT of its own 300 s
# (ci.yml), which a busy runner misses: three of them timed out on two unrelated PRs on
# 2026-11-14. Their own budget, so a slow box fails on a real hang only.
cvc_discover_tests(ocean_ewave_test PROPERTIES TIMEOUT 1200)
cvc_discover_tests(volume_io_extra_test)
if(TARGET lbie_mesher_test)
  cvc_discover_tests(lbie_mesher_test)
endif()
if(TARGET fastcontouring_math_test)
  cvc_discover_tests(fastcontouring_math_test)
endif()
if(TARGET mtxlib_test)
  cvc_discover_tests(mtxlib_test)
endif()
if(TARGET mesh_ops_test)
  cvc_discover_tests(mesh_ops_test)
endif()
if(TARGET fem_test)
  cvc_discover_tests(fem_test)
endif()

# cvc_igl packaging (see the libigl block in ../CMakeLists.txt). A CMake script,
# not an executable, so it runs on the build host for every target, wasm too.
#  - The igl TUs reach cvc by cvc's ACTUAL type: a STATIC helper inside a shared
#    cvc, an OBJECT helper whose objects are members of a static libcvc.a. (A
#    BUILD_SHARED_LIBS test sent the static wasm cvc down the shared path, which
#    would install a libcvc.a whose mesh_ops.o / fem.o reference igl_detail::
#    symbols that no installed file defines.)
#  - Neither cvc_igl nor igl::/Eigen3:: targets leak into cvcTargets.cmake.
#  - MSVC: cvc.dll's generated export table names no igl:: or Eigen:: symbol.
#    (cvc::igl_detail:: names may appear: mesh_ops.cpp / fem.cpp compile the
#    boundary types' inline members and RTTI into cvc's own objects.)
#  - cvc_igl's parallel_for backend equals igl::core's (adding
#    IGL_PARALLEL_FOR_FORCE_SERIAL only to cvc_igl is an ODR violation in any
#    static link that also uses igl::core), except that single-threaded wasm
#    must run serially.
if(CVC_ENABLE_LIBIGL AND TARGET cvc_igl)
  get_target_property(_cvc_igl_cvc_type cvc TYPE)
  get_target_property(_cvc_igl_helper_type cvc_igl TYPE)
  get_target_property(_cvc_igl_cvc_bindir cvc BINARY_DIR)
  get_target_property(_cvc_igl_export_def cvc CVC_EXPORT_DEF)
  if(NOT _cvc_igl_export_def)
    set(_cvc_igl_export_def "")
  endif()
  get_target_property(_cvc_igl_defs cvc_igl COMPILE_DEFINITIONS)
  get_target_property(_cvc_igl_core_defs igl::core INTERFACE_COMPILE_DEFINITIONS)
  set(_cvc_igl_serial_private OFF)
  set(_cvc_igl_serial_core OFF)
  set(_cvc_igl_serial_required OFF)
  if(_cvc_igl_defs AND "IGL_PARALLEL_FOR_FORCE_SERIAL" IN_LIST _cvc_igl_defs)
    set(_cvc_igl_serial_private ON)
  endif()
  if(_cvc_igl_core_defs AND "IGL_PARALLEL_FOR_FORCE_SERIAL" IN_LIST _cvc_igl_core_defs)
    set(_cvc_igl_serial_core ON)
  endif()
  if(EMSCRIPTEN AND NOT _cvc_igl_pthreads)
    set(_cvc_igl_serial_required ON)
  endif()
  set(_cvc_igl_check "${CMAKE_CURRENT_BINARY_DIR}/cvc_igl_packaging_check.cmake")
  file(WRITE "${_cvc_igl_check}" [=[
# Generated by src/cvc/tests/CMakeLists.txt for the cvc_igl_packaging test.
set(_fail "")
if(CVC_TYPE STREQUAL "SHARED_LIBRARY")
  if(NOT HELPER_TYPE STREQUAL "STATIC_LIBRARY")
    string(APPEND _fail "shared cvc: cvc_igl must be a private STATIC archive, is ${HELPER_TYPE}\n")
  endif()
elseif(CVC_TYPE STREQUAL "STATIC_LIBRARY")
  if(NOT HELPER_TYPE STREQUAL "OBJECT_LIBRARY")
    string(APPEND _fail "static cvc: cvc_igl must be an OBJECT library, is ${HELPER_TYPE}\n")
  endif()
  if(AR_IS_LIB_EXE)
    set(_list "${AR}" /nologo /list "${CVC_FILE}")
  else()
    set(_list "${AR}" t "${CVC_FILE}")
  endif()
  execute_process(COMMAND ${_list} RESULT_VARIABLE _rc OUTPUT_VARIABLE _members
                  ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    string(APPEND _fail "cannot list the members of ${CVC_FILE}: ${_err}\n")
  else()
    foreach(_tu igl_surface igl_locator igl_tet igl_fem)
      if(NOT _members MATCHES "${_tu}\\.cpp\\.o")
        string(APPEND _fail "${CVC_FILE} has no ${_tu} object: the installed archive "
                            "would leave igl_detail:: undefined\n")
      endif()
    endforeach()
  endif()
else()
  string(APPEND _fail "unexpected cvc target type ${CVC_TYPE}\n")
endif()

file(GLOB_RECURSE _exports "${EXPORT_DIR}/cvcTargets*.cmake")
foreach(_f IN LISTS _exports)
  file(READ "${_f}" _txt)
  if(_txt MATCHES "cvc_igl|igl::|Eigen3::")
    string(APPEND _fail "${_f} names cvc_igl, igl:: or Eigen3:: (none is installed or "
                        "required downstream)\n")
  endif()
endforeach()

if(EXPORT_DEF)
  file(STRINGS "${EXPORT_DEF}" _leaks REGEX "@igl@@|@Eigen@@")
  if(_leaks)
    list(LENGTH _leaks _n)
    string(APPEND _fail "${EXPORT_DEF} exports ${_n} igl:: or Eigen:: symbols\n")
  endif()
endif()

if(SERIAL_REQUIRED)
  if(NOT SERIAL_PRIVATE AND NOT SERIAL_CORE)
    string(APPEND _fail "single-threaded wasm: libigl's thread pool cannot start, but neither "
                        "cvc_igl nor igl::core defines IGL_PARALLEL_FOR_FORCE_SERIAL\n")
  endif()
elseif(SERIAL_PRIVATE AND NOT SERIAL_CORE)
  string(APPEND _fail "cvc_igl defines IGL_PARALLEL_FOR_FORCE_SERIAL but igl::core does not: "
                      "igl::parallel_for would get two bodies in one static link (ODR)\n")
endif()

if(_fail)
  message(FATAL_ERROR "cvc_igl packaging:\n${_fail}")
endif()
message(STATUS "cvc_igl packaging OK: cvc ${CVC_TYPE}, cvc_igl ${HELPER_TYPE}, serial "
               "(cvc_igl/igl::core/required) "
               "${SERIAL_PRIVATE}/${SERIAL_CORE}/${SERIAL_REQUIRED}")
]=])
  add_test(NAME cvc_igl_packaging
    COMMAND ${CMAKE_COMMAND}
      -DCVC_TYPE=${_cvc_igl_cvc_type}
      -DHELPER_TYPE=${_cvc_igl_helper_type}
      "-DCVC_FILE=$<TARGET_FILE:cvc>"
      "-DAR=${CMAKE_AR}"
      "-DAR_IS_LIB_EXE=${MSVC}"
      "-DEXPORT_DIR=${_cvc_igl_cvc_bindir}/CMakeFiles/Export"
      "-DEXPORT_DEF=${_cvc_igl_export_def}"
      -DSERIAL_PRIVATE=${_cvc_igl_serial_private}
      -DSERIAL_CORE=${_cvc_igl_serial_core}
      -DSERIAL_REQUIRED=${_cvc_igl_serial_required}
      -P "${_cvc_igl_check}")
endif()

if(TARGET hdf5_volume_test)
  cvc_discover_tests(hdf5_volume_test)
endif()
if(TARGET lod_store_test)
  cvc_discover_tests(lod_store_test)
endif()
if(TARGET state_exec_gaps_test)
  cvc_discover_tests(state_exec_gaps_test)
endif()
cvc_discover_tests(state_exec_exceptions_test)
cvc_discover_tests(state_exec_async_calls_test)
cvc_discover_tests(state_change_journal_test)
cvc_discover_tests(state_subscription_router_test)
cvc_discover_tests(state_sync_adapter_test)
cvc_discover_tests(state_blob_store_test)
cvc_discover_tests(state_chunked_blob_test)
cvc_discover_tests(state_compression_registry_test)
cvc_discover_tests(state_codec_registry_test)
cvc_discover_tests(state_replica_test)
cvc_discover_tests(state_authority_map_test)
cvc_discover_tests(state_cluster_shard_test)
cvc_discover_tests(state_message_bus_test)
cvc_discover_tests(state_peer_registry_test)
cvc_discover_tests(state_write_policy_test)
cvc_discover_tests(state_identity_test)
cvc_discover_tests(state_device_key_test)
cvc_discover_tests(media_rungs_test)
cvc_discover_tests(voice_mixer_test)
cvc_discover_tests(voice_monitor_test)
cvc_discover_tests(room_media_client_test)
cvc_discover_tests(fast_lane_test)
cvc_discover_tests(state_distributed_metrics_test)
cvc_discover_tests(state_delegation_manager_test)
cvc_discover_tests(state_distributed_admin_test)
cvc_discover_tests(state_cluster_membership_test)
cvc_discover_tests(state_distributed_bench_test)
cvc_discover_tests(state_message_test)
cvc_discover_tests(state_bounded_queue_test)
cvc_discover_tests(state_transport_inproc_test)
cvc_discover_tests(room_intrinsics_test)
if(NOT WIN32)
  # Same fork()+IPC timing profile as state_exec_multiprocess_test and
  # state_multiprocess_ipc_test, both of which #121 moved off the parallel
  # scheduler for exactly this reason. This suite was missed: it drives real
  # Unix-domain sockets with poll() timeouts, so a loaded scheduler can starve
  # a connect/replication window and fail an assertion that has nothing wrong
  # with it. TwoEndpointConvergence is the one that surfaces it most often.
  cvc_discover_tests(state_transport_ipc_test PROPERTIES RUN_SERIAL TRUE)
  cvc_discover_tests(state_reconnect_resilience_test)
endif()
cvc_discover_tests(state_blob_transport_integration_test)
cvc_discover_tests(state_distributed_delegation_integration_test)
cvc_discover_tests(state_link_test)
cvc_discover_tests(state_send_message_test)
cvc_discover_tests(stream_test)
cvc_discover_tests(stream_raster_test)
cvc_discover_tests(stream_to_image_test)
cvc_discover_tests(state_link_cycles_test)
cvc_discover_tests(state_expiry_test)
cvc_discover_tests(state_interest_filter_test)
cvc_discover_tests(state_link_mode_test)
cvc_discover_tests(state_writable_link_test)
cvc_discover_tests(state_transparent_link_index_test)
cvc_discover_tests(state_sync_adapter_link_forwarding_test)
cvc_discover_tests(state_cross_cluster_link_test)
cvc_discover_tests(state_link_bench_test)
cvc_discover_tests(state_exec_parser_test)
cvc_discover_tests(state_exec_types_test)
cvc_discover_tests(state_exec_deep_data_test)
cvc_discover_tests(state_exec_data_steps_test)
cvc_discover_tests(state_exec_hazards_test)
cvc_discover_tests(state_exec_groups_test)
cvc_discover_tests(exec_pool_test)
cvc_discover_tests(state_exec_router_test)
# ST-1 and ST-2 (S2.md 4): the short form; the nightly lane sets CVC_EXEC_STRESS_MINUTES and
# CVC_EXEC_STRESS_SEEDS for the long ones.
cvc_discover_tests(state_exec_stress_test PROPERTIES TIMEOUT 900)
cvc_discover_tests(state_exec_moves_test)
cvc_discover_tests(state_exec_builtins_test)
cvc_discover_tests(state_exec_evaluator_test)
cvc_discover_tests(state_exec_stackless_evaluator_test)
cvc_discover_tests(state_exec_codec_test)
cvc_discover_tests(state_exec_unicode_test)
cvc_discover_tests(state_exec_stdlib_test)
cvc_discover_tests(state_exec_heap_test)
cvc_discover_tests(state_exec_grammar_test)
cvc_discover_tests(state_exec_corpus_test)
cvc_discover_tests(state_exec_coverage_test)
cvc_discover_tests(state_exec_pegtl_test)
cvc_discover_tests(state_exec_async_test)
# Stage S (S2-Q12): the async suite again with every scheduler's runs at 256 steps
# (CVC_EXEC_SLICE_STEPS, read as a scheduler is made), the whole suite: sync_step() stays one
# step (runs are run_loop's), so the cases that step a program one sync_step() at a time are
# unchanged. The Slices.* cases set their own slices and run here too.
add_test(NAME state_exec_async_test_slice256 COMMAND state_exec_async_test)
set_tests_properties(state_exec_async_test_slice256 PROPERTIES ENVIRONMENT "CVC_EXEC_SLICE_STEPS=256")
# Ariadne's runtime the same way: its actions and residents on schedulers whose runs are 256 steps
# (those with max_memory or max_step_time still take one step a pick). RUN_SERIAL: an action's
# time cap (ariadne.limits.action_max_time, 0.1 s) counts its first half on the wall clock, so
# parallel ctest jobs preempting the suite use it up. In a Debug build next to
# state_exec_async_test_slice256, the cap cases' loop and nav-step actions ran out of time.
add_test(NAME ariadne_runtime_test_slice256 COMMAND ariadne_runtime_test)
set_tests_properties(ariadne_runtime_test_slice256 PROPERTIES ENVIRONMENT "CVC_EXEC_SLICE_STEPS=256"
                                                              RUN_SERIAL TRUE)
# Threaded Stage 3's S3c (S3.md section 5; td 4.13, 7): the groups, router, exec_pool and Ariadne
# runtime suites again, whole, with CVC_EXEC_FORCE_PROCESS_MOVE=1 (read as a pool is made): every
# 10 pumps of a spawn group of a set of two or more, each movable ready process moves on to the
# next group of its set. Results and step counts must not change (S3c's exit; no suite asserts
# what depends on the schedule). The process half alone: CVC_EXEC_FORCE_MOVE, the group half (each
# pump on another thread), defeats td 4.4's small-frame rule, which GR-9 and three exec_pool_test
# cases assert. The groups and router suites each have a sentinel, S3cF_ForcedMovesHappenExactly-
# UnderTheProcessKnob, which fails a leg where nothing moved (and a default run where something
# did). exec_pool_test's PoolMove cases turn the trigger on themselves and skip their zero checks
# under the variable, which also moves their unforced runs' children. ariadne_runtime_test's leg
# moves nothing: Ariadne's spawn context has a hook, so its children are not movable (S3-Q5), and
# the suite builds no set of its own; it checks only that the variable disturbs nothing.
# Ariadne's RUN_SERIAL as its slice-256 leg's: its time caps count the wall clock. Plain CTest
# legs: the sanitizer jobs run each binary once.
add_test(NAME state_exec_groups_test_force_process_move COMMAND state_exec_groups_test)
add_test(NAME state_exec_router_test_force_process_move COMMAND state_exec_router_test)
add_test(NAME exec_pool_test_force_process_move COMMAND exec_pool_test)
add_test(NAME ariadne_runtime_test_force_process_move COMMAND ariadne_runtime_test)
set_tests_properties(state_exec_groups_test_force_process_move
                     state_exec_router_test_force_process_move
                     exec_pool_test_force_process_move
                     ariadne_runtime_test_force_process_move
                     PROPERTIES ENVIRONMENT "CVC_EXEC_FORCE_PROCESS_MOVE=1" TIMEOUT 1800)
set_tests_properties(ariadne_runtime_test_force_process_move PROPERTIES RUN_SERIAL TRUE)
cvc_discover_tests(async_lane_test)
cvc_discover_tests(state_exec_scheduler_test)
cvc_discover_tests(state_exec_locks_test)
cvc_discover_tests(state_exec_locks_model_test)
cvc_discover_tests(state_exec_priority_test)
cvc_discover_tests(state_exec_intrinsics_test)
cvc_discover_tests(state_exec_channel_flow_test)
cvc_discover_tests(state_exec_stdio_test)
cvc_discover_tests(stdio_edge_test)
cvc_discover_tests(state_exec_coordinator_test)
cvc_discover_tests(state_exec_bench_test)
cvc_discover_tests(state_exec_integration_test)
cvc_discover_tests(state_exec_advanced_integration_test)
if(TARGET state_exec_multiprocess_test)
  # Forks real OS processes and replicates state over Unix-domain-socket IPC
  # with internal pump deadlines. Under `ctest --parallel` on a loaded CI
  # runner the forked children get starved and miss those windows, so
  # StateTreeReplication intermittently fails all `until-pass` retries.
  # RUN_SERIAL keeps this suite off the shared parallel scheduler.
  cvc_discover_tests(state_exec_multiprocess_test PROPERTIES RUN_SERIAL TRUE)
endif()
if(CVC_STATE_MEMORY_MANAGER)
  cvc_discover_tests(state_memory_manager_test)
endif()
cvc_discover_tests(state_list_test)
cvc_discover_tests(state_deep_tree_test)
cvc_discover_tests(state_delta_codec_test)
cvc_discover_tests(state_volume_codec_test)
cvc_discover_tests(state_brick_manifest_test)
cvc_discover_tests(state_data_hydrator_test)
cvc_discover_tests(state_node_telemetry_test)
cvc_discover_tests(state_telemetry_aggregator_test)
cvc_discover_tests(file_state_blob_store_test)
cvc_discover_tests(distributed_state_session_test)
cvc_discover_tests(state_large_tree_bench_test)
cvc_discover_tests(state_hash_partition_test)
cvc_discover_tests(state_hybrid_time_test)
cvc_discover_tests(world_clock_test)
cvc_discover_tests(clock_driver_test)
cvc_discover_tests(world_units_test)
cvc_discover_tests(physics_world_test)
cvc_discover_tests(avatar_sim_test)
cvc_discover_tests(holon_test)
cvc_discover_tests(holon_sync_test)
cvc_discover_tests(arena_world_test)
cvc_discover_tests(arena_host_test)
cvc_discover_tests(arena_player_test)
cvc_discover_tests(pose_stream_test)
cvc_discover_tests(state_link_stats_test)
cvc_discover_tests(room_scene_test)
cvc_discover_tests(world_rules_test)
cvc_discover_tests(room_avatar_test)
cvc_discover_tests(room_chat_test)
cvc_discover_tests(client_registry_test)
cvc_discover_tests(room_aoi_test)
cvc_discover_tests(room_aoi_relay_test)
cvc_discover_tests(physics_codec_test)
# The wake's long runs (packed crates settling for 120 s, the cost on a three-cascade sea) take
# 12-15 s each in a Release build and many times that in a Debug or sanitizer build (not measured
# here), which may pass the 300 s a test without a TIMEOUT of its own gets there (ci.yml): their
# own budget, as the water's.
cvc_discover_tests(physics_field_test PROPERTIES TIMEOUT 1200)
# One of them needs more: PhysicsFieldWake.PackedBodiesStayBoundedAndSleep took 747 s of its 1200
# on a Debug coverage runner (#1548's package-linux libcvc-debug) and timed out on a runner about
# 2.9x slower (#1551's first run of the same lane, where its sibling took 784 s against 271). The
# discovered tests' own file sets the 1200 above; this file, included after it, gives that one
# test 3600, the cap ci.yml gives the heavy Debug lanes. ctest ignores the line if the test is
# not there.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/physics_field_test_timeouts.cmake"
  "set_tests_properties(PhysicsFieldWake.PackedBodiesStayBoundedAndSleep PROPERTIES TIMEOUT 3600)\n")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
  "${CMAKE_CURRENT_BINARY_DIR}/physics_field_test_timeouts.cmake")
cvc_discover_tests(physics_hull_test)
cvc_discover_tests(physics_immersion_test)
cvc_discover_tests(physics_boat_test)
cvc_discover_tests(physics_vehicle_test)
cvc_discover_tests(physics_energy_test)
cvc_discover_tests(nav_plant_test)
cvc_discover_tests(physics_plant_log_test)
cvc_discover_tests(physics_jolt_rollout_test)
cvc_discover_tests(nav_dyn_bike_test)
cvc_discover_tests(nav_dyn_bike_dg_test)
cvc_discover_tests(nav_dyn_4w_test)
cvc_discover_tests(nav_dyn_spin_test)
cvc_discover_tests(physics_dyn_contact_test)
cvc_discover_tests(nav_dyn_ph_full_test)
cvc_discover_tests(nav_potential_test)
cvc_discover_tests(ph_compose_test)
cvc_discover_tests(ph_compose_parity_test)
cvc_discover_tests(ph_microgrid_test)
# The candidate query and the history fit roll out RK4 references (about 4.5 s and 3 s in Release):
# the same budget as the convoy's, below, so a slow Debug runner fails on a real hang only.
cvc_discover_tests(ph_query_test PROPERTIES TIMEOUT 1200)
# A short training run through the tape (a few seconds in Release).
cvc_discover_tests(ph_train_test PROPERTIES TIMEOUT 1200)
cvc_discover_tests(ph_mech_test PROPERTIES TIMEOUT 1200)
# The MuJoCo rollouts are RK4 at 50 us (a few seconds in Release).
cvc_discover_tests(ph_floating_test PROPERTIES TIMEOUT 1200)
# Two pushes, each 0.48 s of forecast at 0.5 ms (about 8 s in Release), and the standing Go2.
cvc_discover_tests(ph_go2_push_test PROPERTIES TIMEOUT 1200)
# The convoy's two full runs (the composite against the formation; the follow laws on a step and
# a stop) take ~95 s each in a Debug build, and a PR's Debug ctest gives a test without a TIMEOUT
# of its own 300 s (ci.yml), which a busy runner misses: both timed out on #1288's run on
# 2026-11-16. Their own budget, as ocean_ewave_test has, so a slow box fails on a real hang only.
cvc_discover_tests(ph_convoy_test PROPERTIES TIMEOUT 1200)
cvc_discover_tests(ph_se2_test)
cvc_discover_tests(ph_se2_train_test)
cvc_discover_tests(nav_terrain_test)
cvc_discover_tests(nav_binding_test)
cvc_discover_tests(nav_trace_test)
cvc_discover_tests(nav_arms_test)
cvc_discover_tests(nav_scrub_test)
cvc_discover_tests(nav_run_collection_test)
cvc_discover_tests(nav_runs_view_test)
cvc_discover_tests(nav_coef_train_worlds_test)
cvc_discover_tests(input_trace_test)
cvc_discover_tests(nav_sim_world_agents_test)
cvc_discover_tests(physics_parity_test)
cvc_discover_tests(physics_pose_tracker_test)
cvc_discover_tests(physics_plant_host_test)
cvc_discover_tests(physics_dyn_bike_plant_test)
cvc_discover_tests(physics_dyn_4w_plant_test)
cvc_discover_tests(physics_dyn_boat_plant_test)
cvc_discover_tests(physics_mujoco_robot_test)
cvc_discover_tests(physics_g1_walk_test)
cvc_discover_tests(physics_legged_test)
cvc_discover_tests(geometry_height_field_test)
cvc_discover_tests(world_geometry_test)
cvc_discover_tests(nav_world_planes_test)
cvc_discover_tests(nav_world_grid_test)
cvc_discover_tests(nav_vehicle_route_test)
cvc_discover_tests(nav_route_follower_test)
cvc_discover_tests(system_macro_headers_test)
cvc_discover_tests(state_brick_frustum_test)
cvc_discover_tests(state_conflict_ring_test)
cvc_discover_tests(state_zstd_round_trip_test)
cvc_discover_tests(state_session_status_test)
if(NOT WIN32)
  # Same fork()+IPC timing profile as state_exec_multiprocess_test — serialize
  # so the parallel scheduler can't starve its socket/replication windows.
  cvc_discover_tests(state_multiprocess_ipc_test PROPERTIES RUN_SERIAL TRUE)
  cvc_discover_tests(state_snapshot_protocol_test)
endif()
if(TARGET state_transport_grpc_test)
  cvc_discover_tests(state_transport_grpc_test)
endif()
if(TARGET state_tls_identity_test)
  cvc_discover_tests(state_tls_identity_test)
endif()
if(TARGET state_transport_ws_test)
  cvc_discover_tests(state_transport_ws_test)
endif()
# A libcurl whose TLS can't take a CA from memory (transfix/libcvc#2098): with the system's GnuTLS
# libcurl in place of the build's (with_gnutls_curl.py; Linux, through LD_LIBRARY_PATH), a wss://
# dial and an https request with a CA of their own fail, saying why, and never verify against the
# default roots instead. A machine without that libcurl skips, unless CVC_REQUIRE_WSS (CI's
# lanes, on Ubuntu, where git's libcurl3t64-gnutls is it).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
  if(NOT Python3_EXECUTABLE)
    find_package(Python3 QUIET COMPONENTS Interpreter)
  endif()
  if(Python3_EXECUTABLE)
    set(_gnutls_tests)
    set(_with_gnutls "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/with_gnutls_curl.py")
    if(CVC_REQUIRE_WSS)
      list(APPEND _with_gnutls --require) # no GnuTLS libcurl fails the run
    endif()
    if(TARGET state_transport_ws_test)
      add_test(NAME state_transport_ws_gnutls_ca
               COMMAND ${_with_gnutls} $<TARGET_FILE:state_transport_ws_test>
                       --gtest_filter=*CantTakeIt*)
      list(APPEND _gnutls_tests state_transport_ws_gnutls_ca)
    endif()
    add_test(NAME net_http_client_gnutls_ca
             COMMAND ${_with_gnutls} $<TARGET_FILE:net_http_client_test> --gtest_filter=*CantTakeIt*)
    list(APPEND _gnutls_tests net_http_client_gnutls_ca)
    set_tests_properties(${_gnutls_tests} PROPERTIES TIMEOUT 120
                         SKIP_REGULAR_EXPRESSION "no GnuTLS libcurl on this machine")
  endif()
endif()
if(TARGET call_rooms_relay_test)
  cvc_discover_tests(call_rooms_relay_test)
endif()
if(TARGET room_relay_integration_test)
  # Its suite is RoomRelayLoopbackTest, not *Integration*: CI's PR and recipe runs exclude names
  # matching "Integration" (the slow CLI suites), and these are S7's only end-to-end checks.
  cvc_discover_tests(room_relay_integration_test)
endif()
if(TARGET state_stream_transport_grpc_test)
  cvc_discover_tests(state_stream_transport_grpc_test)
endif()
if(TARGET stream_bridge_test)
  cvc_discover_tests(stream_bridge_test)
endif()
if(TARGET stream_relay_test)
  cvc_discover_tests(stream_relay_test)
endif()
if(TARGET room_media_test)
  cvc_discover_tests(room_media_test)
endif()
# procedural_geometry_test uses plain main(), not gtest, so register it with
# a direct add_test() and record it for the registration guard below.
add_test(NAME procedural_geometry_test COMMAND procedural_geometry_test)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS procedural_geometry_test)
# physics_replay_test (plain main()): the checked-in trace, step by step; 77 is its skip when
# the build has no cross-platform-deterministic Jolt.
add_test(NAME physics_replay_test COMMAND physics_replay_test ${CVC_PHYSICS_REPLAY_TRACE})
set_tests_properties(physics_replay_test PROPERTIES SKIP_RETURN_CODE 77)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS physics_replay_test)
# plant_gate_test (plain main()): each vehicle plant as a client runs it against the checked-in
# trace: an `exact` kernel step for step, a `bounded` one within its bounds; every kernel prints
# its drift ([plant-gate] lines). 77 is its skip when no kernel can run.
add_test(NAME plant_gate_test COMMAND plant_gate_test ${CVC_PLANT_GATE_TRACE})
set_tests_properties(plant_gate_test PROPERTIES SKIP_RETURN_CODE 77)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS plant_gate_test)
# arena_gate_test (plain main()): the Tierwall kernel against its checked-in trace, the chain of
# every step's hash at 60, 120 and 240 Hz every 120 ticks, and copies decoded mid-run
# (ARIADNE_CANVAS_CV10.md 7.8, BK1). `arena_gate_test --record <trace>` records it.
add_test(NAME arena_gate_test COMMAND arena_gate_test ${CVC_ARENA_GATE_TRACE})
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS arena_gate_test)
# world_identity_golden_test (plain main()): every spec in data/world_identity_golden.json makes
# its recorded id and digests (docs/roadmap/WORLD_IDENTITY.md section 4.4).
add_test(NAME world_identity_golden_test COMMAND world_identity_golden_test
         ${CVC_WORLD_IDENTITY_GOLDEN})
set_tests_properties(world_identity_golden_test PROPERTIES TIMEOUT 900)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS world_identity_golden_test)
# permissive_libs_test (plain main()): Qhull, Clipper2, CDT and Shewchuk's predicates on known
# answers, against each other, and on two threads at once.
add_test(NAME permissive_libs_test COMMAND permissive_libs_test)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS permissive_libs_test)
# Threaded Stage 1's AR-1: the two Ariadne suites whole, again, with CVC_EXEC_THREADS=auto, so the
# app's pool has workers and its lock manager is shared. With no document opted in, nothing may
# change. AppLockManager.* is left out: it asserts the single manager CVC_EXEC_THREADS turns off.
# One entry per binary, so each gets its own timeout, above ctest's default for one case.
foreach(_cvc_ari_suite ariadne_runtime_test ariadne_host_test)
  add_test(NAME ${_cvc_ari_suite}_threads_auto
           COMMAND ${_cvc_ari_suite} --gtest_filter=-AppLockManager.*)
  set_tests_properties(${_cvc_ari_suite}_threads_auto PROPERTIES
                       ENVIRONMENT "CVC_EXEC_THREADS=auto" TIMEOUT 1800)
endforeach()
# state_exec_bench (plain main()): --smoke runs every scenario once at tiny sizes and fails on a
# program that returned the wrong thing, so the benchmarks can't rot between real runs.
if(TARGET state_exec_bench)
  add_test(NAME state_exec_bench_smoke COMMAND state_exec_bench --smoke)
  set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS state_exec_bench)
endif()
# canvas_bench (plain main()): --smoke runs each case for 2 frames at a tenth of its size and fails
# on a build that did not do what its case expects (ARIADNE_CANVAS.md 13.4, CV1b).
add_test(NAME canvas_bench_smoke COMMAND canvas_bench --smoke)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS canvas_bench)
# arena_bench (plain main()): --smoke runs each case briefly and fails when the scene is not what
# it claims (8 balls, 4 paddles, 96 bricks, no K-limit stop) (ARIADNE_CANVAS_CV10.md 10.4, BK1).
add_test(NAME arena_bench_smoke COMMAND arena_bench --smoke)
set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS arena_bench)
# relay_world_bench: --smoke runs one small scenario (20 kinematic vehicles, 2 people, 1 s) and
# fails on implausible numbers, so the bench can't rot between real runs; 77 without yaml-cpp.
if(TARGET relay_world_bench)
  add_test(NAME relay_world_bench_smoke COMMAND relay_world_bench --smoke)
  set_tests_properties(relay_world_bench_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
  set_property(DIRECTORY APPEND PROPERTY CVC_REGISTERED_TESTS relay_world_bench)
endif()
# The bench runner's own rules (tools/bench/test_state_exec_bench.py, standard library only):
# compare's implicit defaults, --pair, the noise and change rules, and gate, which the state_exec
# lock gates are decided by. Registered when a working Python 3 is found: find_program can return
# a stub (Windows' app-execution alias), so the candidate is run once before it is trusted.
if(Python3_EXECUTABLE)
  set(_cvc_bench_python "${Python3_EXECUTABLE}")
else()
  find_program(CVC_BENCH_PYTHON NAMES python3 python)
  set(_cvc_bench_python "${CVC_BENCH_PYTHON}")
endif()
if(_cvc_bench_python)
  execute_process(COMMAND "${_cvc_bench_python}" -I -c "import sys; sys.exit(sys.version_info < (3, 8))"
                  RESULT_VARIABLE _cvc_bench_python_rc OUTPUT_QUIET ERROR_QUIET)
  if(_cvc_bench_python_rc EQUAL 0)
    add_test(NAME state_exec_bench_tool_test
             COMMAND "${_cvc_bench_python}" -I
                     "${PROJECT_SOURCE_DIR}/tools/bench/test_state_exec_bench.py")
    # The continuous pool's state-word model (tools/locks_model/test_state_word.py; S2a PL-1):
    # its quick suite and checks of its explorer, about 30 s, standard library only.
    add_test(NAME state_exec_state_word_model_test
             COMMAND "${_cvc_bench_python}" -I
                     "${PROJECT_SOURCE_DIR}/tools/locks_model/test_state_word.py")
    # The router protocol's model (tools/locks_model/test_router.py; S2b, S2-Q15): its quick
    # suite and checks of its explorer, about 30 s, standard library only.
    add_test(NAME state_exec_router_model_test
             COMMAND "${_cvc_bench_python}" -I
                     "${PROJECT_SOURCE_DIR}/tools/locks_model/test_router.py")
  endif()
endif()
# The deterministic bench gates (state_exec_bench_gates.cmake): 0 steps and 0 allocations per
# uncontended lock, and pinned steps_total for two sched.single.* programs, read from short runs
# with the runner's `gate`. Same Python rule as the tool test. Release and RelWithDebInfo only:
# MSVC's Debug STL allocates for its iterator debugging, so the allocation count is a Release
# number; on a single-config generator the build type decides, on a multi-config one ctest's -C.
get_property(_cvc_bench_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(TARGET state_exec_bench AND _cvc_bench_python AND _cvc_bench_python_rc EQUAL 0
   AND (_cvc_bench_multi_config OR CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo)$"))
  add_test(NAME state_exec_bench_gates
           COMMAND "${CMAKE_COMMAND}"
                   "-DBENCH=$<TARGET_FILE:state_exec_bench>"
                   "-DPYTHON=${_cvc_bench_python}"
                   "-DRUNNER=${PROJECT_SOURCE_DIR}/tools/bench/state_exec_bench.py"
                   "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/state_exec_bench_gates"
                   -P "${CMAKE_CURRENT_SOURCE_DIR}/state_exec_bench_gates.cmake"
           CONFIGURATIONS Release RelWithDebInfo)
endif()
if(TARGET hdf5_test)
  cvc_discover_tests(hdf5_test)
endif()

# ── TEST_TARGETS drift guard ──────────────────────────────────────────────
# `check` builds exactly what TEST_TARGETS names, so a test declared with
# add_executable() but never added to the list quietly stops being built by
# `make check` / `ninja check`. It keeps *passing* under a bare `ctest` for as
# long as a stale binary survives in the build tree, which is what let 20
# targets drift off the list unnoticed.
#
# Fail at configure time instead. Every executable defined in this directory
# must be reachable from TEST_TARGETS; list a target in
# TEST_TARGETS_INTENTIONALLY_EXCLUDED (with a reason) to opt out.
set(TEST_TARGETS_INTENTIONALLY_EXCLUDED
  # The gas pass as a command (src/ariadne_wasm/meter_main.cpp): a tool the transform of the wasm
  # test guests runs (cvc_ariadne_wasm_transform), not a test. The tests whose guests it meters
  # depend on it, so `check` builds it anyway.
  ari_wasm_meter
  # The program ariadne_proc_test runs (proc_echo.cpp), not a test. ariadne_proc_test depends on
  # it, so `check` builds it anyway.
  proc_echo
)

get_property(_cvc_dir_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(_cvc_untracked_tests "")
foreach(_cvc_target IN LISTS _cvc_dir_targets)
  get_target_property(_cvc_target_type ${_cvc_target} TYPE)
  if(_cvc_target_type STREQUAL "EXECUTABLE"
     AND NOT _cvc_target IN_LIST TEST_TARGETS
     AND NOT _cvc_target IN_LIST TEST_TARGETS_INTENTIONALLY_EXCLUDED)
    list(APPEND _cvc_untracked_tests ${_cvc_target})
  endif()
endforeach()

if(_cvc_untracked_tests)
  string(REPLACE ";" "\n  - " _cvc_untracked_pretty "${_cvc_untracked_tests}")
  message(FATAL_ERROR
    "These test executables are not in TEST_TARGETS, so `check` would not "
    "build them:\n  - ${_cvc_untracked_pretty}\n"
    "Add them to TEST_TARGETS in ${CMAKE_CURRENT_LIST_FILE} (under the same "
    "if() guard as their add_executable), or to "
    "TEST_TARGETS_INTENTIONALLY_EXCLUDED with a reason.")
endif()

# The converse: a name in TEST_TARGETS that no longer exists as a target makes
# `check` fail late with an opaque dependency error.
foreach(_cvc_target IN LISTS TEST_TARGETS)
  if(NOT TARGET ${_cvc_target})
    message(FATAL_ERROR
      "TEST_TARGETS names '${_cvc_target}', but no such target is defined in "
      "${CMAKE_CURRENT_LIST_FILE}. Remove it, or move it under the if() guard "
      "that declares it.")
  endif()
endforeach()

# Registration side: building under `check` is not enough — a target that no
# one passes to cvc_discover_tests()/add_test() never runs under ctest, and
# nothing else notices (nav_coef_train_test compiled green for weeks while
# ctest ran none of its cases). Every TEST_TARGETS entry must be registered.
get_property(_cvc_registered DIRECTORY PROPERTY CVC_REGISTERED_TESTS)
foreach(_cvc_target IN LISTS TEST_TARGETS)
  if(NOT _cvc_target IN_LIST _cvc_registered)
    message(FATAL_ERROR
      "Test target '${_cvc_target}' is never registered with CTest. Call "
      "cvc_discover_tests(${_cvc_target}) (gtest binaries), or add_test() + "
      "append to the CVC_REGISTERED_TESTS directory property (plain main()), "
      "in ${CMAKE_CURRENT_LIST_FILE}.")
  endif()
endforeach()

# A deep document's load and draw: an 8 MB stack on Windows, as the hosts have
# (CMake/CvcHostStack.cmake); ariadne_loader_test loads one nested 40 levels deep.
include("${CMAKE_CURRENT_LIST_DIR}/../../../CMake/CvcHostStack.cmake")
cvc_document_host_stack(${TEST_TARGETS})

# docs/roadmap/ARIADNE_SHELL.md SH12: fuzz harnesses for the readers a sandboxed document's bytes
# reach, each with a ctest smoke pass (fuzz/CMakeLists.txt).
if(NOT EMSCRIPTEN)
  add_subdirectory(fuzz)
endif()

# Optional: Add a custom target to run all tests
add_custom_target(check
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
  DEPENDS ${TEST_TARGETS}
  COMMENT "Running all unit tests"
)
