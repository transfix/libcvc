cmake_minimum_required(VERSION 3.15)

# Platform-specific definitions
if(WIN32)
  add_compile_definitions(__WINDOWS__)
endif()

# Header files
set(INCLUDE_FILES
  ../../inc/cvc/utility/composite_function.h
  ../../inc/cvc/core/types.h
  ../../inc/cvc/geometry/project_verts.h
  ../../inc/cvc/volume/hdf5_utils.h
  ../../inc/cvc/volume/volume_file_info.h
  ../../inc/cvc/core/exception.h
  ../../inc/cvc/volume/bounding_box.h
  ../../inc/cvc/core/namespace.h
  ../../inc/cvc/volume/volume_file_io.h
  ../../inc/cvc/volume/volume.h
  ../../inc/cvc/utility/algorithm.h
  ../../inc/cvc/volume/dimension.h
  ../../inc/cvc/volume/voxels.h
  ../../inc/cvc/geometry/geometry.h
  ../../inc/cvc/geometry/height_field.h
  ../../inc/cvc/geometry/simplify.h
  ../../inc/cvc/geometry/mesh_ops.h
  ../../inc/cvc/geometry/fem.h
  ../../inc/cvc/geometry/tet_complex.h
  ../../inc/cvc/geometry/skeleton.h
  ../../inc/cvc/geometry/skeleton_params.h
  ../../inc/cvc/geometry/skeleton_intrinsics.h
  ../../inc/cvc/geometry/pocket_tunnel.h
  ../../inc/cvc/geometry/pocket_tunnel_params.h
  ../../inc/cvc/geometry/pocket_tunnel_intrinsics.h
  ../../inc/cvc/geometry/secondary_structures.h
  ../../inc/cvc/geometry/secondary_structures_params.h
  ../../inc/cvc/geometry/secondary_structures_intrinsics.h
  ../../inc/cvc/geometry/tight_cocone.h
  ../../inc/cvc/geometry/tight_cocone_params.h
  ../../inc/cvc/geometry/tight_cocone_intrinsics.h
  ../../inc/cvc/geometry/surface_curation.h
  ../../inc/cvc/geometry/surface_curation_params.h
  ../../inc/cvc/geometry/surface_curation_intrinsics.h
  ../../inc/cvc/geometry/super_secondary.h
  ../../inc/cvc/geometry/super_secondary_params.h
  ../../inc/cvc/geometry/super_secondary_intrinsics.h
  ../../inc/cvc/geometry/tiler.h
  ../../inc/cvc/geometry/tiler_params.h
  ../../inc/cvc/geometry/tiler_intrinsics.h
  ../../inc/cvc/state/state.h
  ../../inc/cvc/state/state_key_meta.h
  ../../inc/cvc/state/state_change_journal.h
  ../../inc/cvc/state/state_subscription_router.h
  ../../inc/cvc/state/state_sync_adapter.h
  ../../inc/cvc/state/state_blob_store.h
  ../../inc/cvc/state/state_chunked_blob.h
  ../../inc/cvc/state/state_compression_registry.h
  ../../inc/cvc/state/state_delta_codec.h
  ../../inc/cvc/state/state_codec_registry.h
  ../../inc/cvc/state/state_replica.h
  ../../inc/cvc/state/state_authority_map.h
  ../../inc/cvc/state/state_cluster_shard.h
  ../../inc/cvc/state/state_bounded_queue.h
  ../../inc/cvc/state/state_message.h
  ../../inc/cvc/state/state_message_bus.h
  ../../inc/cvc/state/state_peer_registry.h
  ../../inc/cvc/state/state_link_stats.h
  ../../inc/cvc/state/state_write_policy.h
  ../../inc/cvc/state/state_inbound_gate.h
  ../../inc/cvc/state/state_call_gate.h
  ../../inc/cvc/state/relay_streams.h
  ../../inc/cvc/state/state_identity.h
  ../../inc/cvc/state/state_device_key.h
  ../../inc/cvc/state/state_tls_identity.h
  ../../inc/cvc/state/state_distributed_metrics.h
  ../../inc/cvc/state/state_delegation_manager.h
  ../../inc/cvc/state/state_distributed_admin.h
  ../../inc/cvc/state/state_volume_codec.h
  ../../inc/cvc/state/state_brick_manifest.h
  ../../inc/cvc/state/state_data_hydrator.h
  ../../inc/cvc/state/state_node_telemetry.h
  ../../inc/cvc/state/state_telemetry_aggregator.h
  ../../inc/cvc/state/state_cluster_membership.h
  ../../inc/cvc/state/state_hybrid_time.h
  ../../inc/cvc/core/world_clock.h
  ../../inc/cvc/core/sim_tick.h
  ../../inc/cvc/core/input_trace.h
  ../../inc/cvc/core/clock_follower.h
  ../../inc/cvc/core/clock_driver.h
  ../../inc/cvc/core/world_units.h
  ../../inc/cvc/core/scene_clocks.h
  ../../inc/cvc/core/unit_registry.h
  ../../inc/cvc/physics/types.h
  ../../inc/cvc/physics/shape.h
  ../../inc/cvc/physics/field.h
  ../../inc/cvc/physics/fluid_surface.h
  ../../inc/cvc/physics/flow_velocity.h
  ../../inc/cvc/physics/hull.h
  ../../inc/cvc/physics/immersion.h
  ../../inc/cvc/physics/ocean_surface.h
  ../../inc/cvc/physics/shore_mask.h
  ../../inc/cvc/physics/wake_replica.h
  ../../inc/cvc/physics/vehicle.h
  ../../inc/cvc/physics/boat.h
  ../../inc/cvc/physics/body.h
  ../../inc/cvc/physics/backend.h
  ../../inc/cvc/physics/world.h
  ../../inc/cvc/physics/world_binding.h
  ../../inc/cvc/physics/snapshot_json.h
  ../../inc/cvc/physics/world_geometry.h
  ../../inc/cvc/physics/plant_host.h
  ../../inc/cvc/physics/scrub_plant.h
  ../../inc/cvc/physics/pose_tracker.h
  ../../inc/cvc/physics/pose_binding.h
  ../../inc/cvc/physics/physics_codec.h
  ../../inc/cvc/physics/nav_plant.h
  ../../inc/cvc/physics/nav_eval.h
  ../../inc/cvc/physics/nav_es.h
  ../../inc/cvc/physics/plant_log.h
  ../../inc/cvc/physics/plant_log_scene.h
  ../../inc/cvc/physics/jolt_rollout.h
  ../../inc/cvc/physics/mujoco_robot.h
  ../../inc/cvc/physics/mujoco_contact.h
  ../../inc/cvc/physics/walk_policy.h
  ../../inc/cvc/physics/g1_walker.h
  ../../inc/cvc/physics/getup_policy.h
  ../../inc/cvc/physics/legged_policy.h
  ../../inc/cvc/physics/go2_gait.h
  ../../inc/cvc/physics/legged_robot.h
  ../../inc/cvc/physics/legged_plant.h
  ../../inc/cvc/state/state_hash_partition.h
  ../../inc/cvc/state/distributed_state_session.h
  ../../inc/cvc/state/state_transport.h
  ../../inc/cvc/state/pose_snapshot.h
  ../../inc/cvc/state/state_transport_inproc.h
  ../../inc/cvc/state/state_transport_ipc.h
  ../../inc/cvc/state/state_transport_grpc.h
  ../../inc/cvc/state/state_transport_ws.h
  ../../inc/cvc/state/state_stream_transport_grpc.h
  ../../inc/cvc/media/media_frame.h
  ../../inc/cvc/media/media_endpoint.h
  ../../inc/cvc/media/media_router.h
  ../../inc/cvc/media/media_rungs.h
  ../../inc/cvc/media/media_opus.h
  ../../inc/cvc/media/voice_mixer.h
  ../../inc/cvc/geometry/bunny.h
  ../../inc/cvc/volume/endians.h
  ../../inc/cvc/utility/archive.h
  ../../inc/cvc/utility/utility.h
  ../../inc/cvc/state/state_object.h
  ../../inc/cvc/state/state_list.h
  ../../inc/cvc/state/state_json.h
  ../../inc/cvc/state/state_eviction_store.h
  ../../inc/cvc/state/state_memory_manager.h
  ../../inc/cvc/state/state_exec/types.h
  ../../inc/cvc/state/state_exec/parser.h
  ../../inc/cvc/state/state_exec/printer.h
  ../../inc/cvc/state/state_exec/coverage.h
  ../../inc/cvc/state/state_exec/coverage_file.h
  ../../inc/cvc/state/state_exec/coverage_report.h
  ../../inc/cvc/state/state_exec/builtins.h
  ../../inc/cvc/state/state_exec/evaluator.h
  ../../inc/cvc/state/state_exec/stackless_evaluator.h
  ../../inc/cvc/state/state_exec/task.h
  ../../inc/cvc/state/state_exec/async_evaluator.h
  ../../inc/cvc/state/state_exec/async_stackless_evaluator.h
  ../../inc/cvc/state/state_exec/state_value_codec.h
  ../../inc/cvc/state/state_exec/snapshot_digest.h
  ../../inc/cvc/state/state_exec/data_job.h
  ../../inc/cvc/state/state_exec/data_kind.h
  ../../inc/cvc/state/state_exec/heap.h
  ../../inc/cvc/state/state_exec/process.h
  ../../inc/cvc/state/state_exec/process_snapshot.h
  ../../inc/cvc/state/state_exec/memory_tracker.h
  ../../inc/cvc/state/state_exec/scheduler_base.h
  ../../inc/cvc/state/state_exec/scheduler.h
  ../../inc/cvc/state/state_exec/async_call.h
  ../../inc/cvc/state/state_exec/async_host.h
  ../../inc/cvc/state/state_exec/async_scheduler.h
  ../../inc/cvc/state/state_exec/exec_group.h
  ../../inc/cvc/state/state_exec/group_scheduler_ref.h
  ../../inc/cvc/state/state_exec/channel_flow.h
  ../../inc/cvc/state/state_exec/stdio_binding.h
  ../../inc/cvc/state/state_exec/stdio_pump.h
  ../../inc/cvc/state/state_exec/detail/spawn_targets.h
  ../../inc/cvc/state/state_exec/intrinsics.h
  ../../inc/cvc/state/state_exec/resource_policy.h
  ../../inc/cvc/state/state_exec/stdlib.h
  ../../inc/cvc/state/state_exec/exec_coordinator.h
  ../../inc/cvc/state/state_exec/generator.h
  ../../inc/cvc/state/state_exec/utf8.h
  ../../inc/cvc/state/state_exec/lock_manager.h
  ../../inc/cvc/state/state_exec/detail/lock_table.h
  ../../inc/cvc/state/state_exec/detail/lock_home.h
  ../../inc/cvc/state/state_exec/detail/priority.h
  ../../inc/cvc/core/app.h
  ../../inc/cvc/core/async_task.h
  ../../inc/cvc/core/async_lane.h
  ../../inc/cvc/core/sliced_task.h
  ../../inc/cvc/core/param_table.h
  ../../inc/cvc/core/param_cli.h
  ../../inc/cvc/core/param_dsl.h
  ../../inc/cvc/core/param_panel.h
  ../../inc/cvc/core/result_job.h
  ../../inc/cvc/core/job_keys.h
  ../../inc/cvc/core/notify.h
  ../../inc/cvc/core/server_clock.h
  ../../inc/cvc/core/job_intrinsics.h
  ../../inc/cvc/core/process.h
  ../../inc/cvc/core/proc_policy.h
  ../../inc/cvc/core/text.h
  ../../inc/cvc/core/thread_pool.h
  ../../inc/cvc/core/thread_class.h
  ../../inc/cvc/core/thread_support.h
  ../../inc/cvc/core/exec_pool.h
  ../../inc/cvc/core/spawn_set.h
  ../../inc/cvc/core/cpu_placement.h
  ../../inc/cvc/volume/volmagick.h
  ../../inc/cvc/geometry/geometry_file_io.h
  ../../inc/cvc/geometry/contours.h
  ../../inc/cvc/geometry/contour_intrinsics.h
  ../../inc/cvc/mol/blur.h
  ../../inc/cvc/mol/cif.h
  ../../inc/cvc/mol/groups.h
  ../../inc/cvc/mol/molecule.h
  ../../inc/cvc/mol/molecule_intrinsics.h
  ../../inc/cvc/mol/surface.h
  ../../inc/cvc/mol/skin.h
  ../../inc/cvc/mol/torsions.h
  ../../inc/cvc/mol/view.h
  ../../inc/cvc/volume/point_classes.h
  ../../inc/cvc/volume/point_class_intrinsics.h
  ../../inc/cvc/volume/segmentation.h
  ../../inc/cvc/volume/segmentation_params.h
  ../../inc/cvc/volume/gradient_vector_diffusion.h
  ../../inc/cvc/volume/gradient_vector_diffusion_params.h
  ../../inc/cvc/volume/hls_surface.h
  ../../inc/cvc/volume/hls_surface_params.h
  ../../inc/cvc/volume/hls_surface_intrinsics.h
  ../../inc/cvc/volume/seed_generators.h
  ../../inc/cvc/volume/seed_generators_params.h
  ../../inc/cvc/volume/segmentation_intrinsics.h
  ../../inc/cvc/volume/volume_filter.h
  ../../inc/cvc/volume/volume_filter_intrinsics.h
  ../../inc/cvc/volume/material_classes.h
  ../../inc/cvc/volume/material_classes_intrinsics.h
  ../../inc/cvc/model/model.h
  ../../inc/cvc/model/model_file_io.h
  ../../inc/cvc/volume/volume_ops.h
  ../../inc/cvc/volume/contour_mesh.h
  ../../inc/cvc/volume/contour_tree.h
  ../../inc/cvc/volume/contour_tree_params.h
  ../../inc/cvc/volume/volume_jobs.h
  ../../inc/cvc/volume/contour_spectrum.h
  ../../inc/cvc/volume/resize_stepper.h
  ../../inc/cvc/volume/volume_slice.h
  ../../inc/cvc/volume/dicom.h
  ../../inc/cvc/volume/mat_file.h
  ../../inc/cvc/volume/volume_grid.h
  ../../inc/cvc/volume/volume_grid_segment.h
  ../../inc/cvc/volume/class_surfaces.h
  ../../inc/cvc/volume/volume_grid_contours.h
  ../../inc/cvc/volume/volume_grid_contour_intrinsics.h
  ../../inc/cvc/tf/model.h
  ../../inc/cvc/tf/vinay.h
  ../../inc/cvc/tf/overlays.h
  ../../inc/cvc/tf/editor.h
  ../../inc/cvc/tf/overlay_tasks.h
  ../../inc/cvc/nav/grid_nav.h
  ../../inc/cvc/nav/vehicle_route.h
  ../../inc/cvc/nav/route_follower.h
  ../../inc/cvc/nav/plant_types.h
  ../../inc/cvc/nav/plant_ledger.h
  ../../inc/cvc/nav/rollout_plant.h
  ../../inc/cvc/nav/dyn4_ledger.h
  ../../inc/cvc/nav/terrain.h
  ../../inc/cvc/nav/vehicle_plant.h
  ../../inc/cvc/ph/ad.h
  ../../inc/cvc/ph/compose.h
  ../../inc/cvc/ph/floating.h
  ../../inc/cvc/ph/go2_push.h
  ../../inc/cvc/ph/mat3.h
  ../../inc/cvc/ph/mechanical.h
  ../../inc/cvc/ph/microgrid.h
  ../../inc/cvc/ph/query.h
  ../../inc/cvc/ph/optim.h
  ../../inc/cvc/ph/rff.h
  ../../inc/cvc/ph/rng.h
  ../../inc/cvc/ph/train.h
  ../../inc/cvc/ph/se2_train.h
  ../../inc/cvc/ph/se2_vehicle.h
  ../../inc/cvc/lod/select.h
  ../../inc/cvc/lod/pyramid.h
  ../../inc/cvc/lod/tiles.h
  ../../inc/cvc/vis/types.h
  ../../inc/cvc/vis/scene_view.h
  ../../inc/cvc/vis/view_params.h
  ../../inc/cvc/vis/visible_set.h
  ../../inc/cvc/vis/reference.h
  ../../inc/cvc/vis/grid_index.h
  ../../inc/cvc/vis/mesh_tiler.h
  ../../inc/cvc/volren/volren.h
  ../../inc/cvc/volren/types.h
  ../../inc/cvc/volren/camera.h
  ../../inc/cvc/volren/transfer_function.h
  ../../inc/cvc/volren/settings.h
  ../../inc/cvc/volren/shadow.h
  ../../inc/cvc/volren/raycaster.h
  ../../inc/cvc/volren/raycaster_cuda.h
  ../../inc/cvc/volren/state_settings.h
  ../../inc/cvc/volren/detail/mc_tables.h
  ../../inc/cvc/volren/detail/sampler.h
  ../../inc/cvc/volren/detail/spline_gradient.h
  ../../inc/cvc/volren/detail/cell_intersect.h
  ../../inc/cvc/volren/detail/shading.h
  ../../inc/cvc/volren/detail/shadow_map.h
  ../../inc/cvc/lsys/rng.h
  ../../inc/cvc/lsys/module.h
  ../../inc/cvc/lsys/symbol.h
  ../../inc/cvc/lsys/expr.h
  ../../inc/cvc/lsys/grammar.h
  ../../inc/cvc/lsys/parse.h
  ../../inc/cvc/lsys/io.h
  ../../inc/cvc/lsys/context.h
  ../../inc/cvc/lsys/derive.h
  ../../inc/cvc/lsys/interp.h
  ../../inc/cvc/lsys/emit.h
  ../../inc/cvc/lsys/recipes.h
  ../../inc/cvc/lsys/forest.h
  ../../inc/cvc/lsys/cloud.h
  ../../inc/cvc/lsys/water.h
  ../../inc/cvc/world/surface.h
  ../../inc/cvc/world/terrain_source.h
  ../../inc/cvc/world/world_geometry.h
  ../../inc/cvc/world/city_bundle.h
  ../../inc/cvc/world/geo.h
  ../../inc/cvc/world/grid.h
  ../../inc/cvc/world/heightfield.h
  ../../inc/cvc/world/scatter.h
  ../../inc/cvc/world/roads.h
  ../../inc/cvc/world/building_archetypes.h
  ../../inc/cvc/world/model_assets.h
  ../../inc/cvc/world/world_theme.h
  ../../inc/cvc/world/sites.h
  ../../inc/cvc/world/road_mesh.h
  ../../inc/cvc/world/road_raster.h
  ../../inc/cvc/world/raster.h
  ../../inc/cvc/world/npy.h
  ../../inc/cvc/world/bundle.h
  ../../inc/cvc/world/generated_world.h
  ../../inc/cvc/world/world_spec.h
  ../../inc/cvc/world/world_family.h
  ../../inc/cvc/world/terrain_lod.h
  ../../inc/cvc/world/road_grade.h
  ../../inc/cvc/world/cloud_layer.h
  ../../inc/cvc/world/weather.h
  ../../inc/cvc/world/real_place.h
  ../../inc/cvc/world/water_bodies.h
  ../../inc/cvc/algo/distance_transform.h
  ../../inc/cvc/algo/det_math.h
  ../../inc/cvc/algo/rounded.h
  ../../inc/cvc/algo/wind_field.h
  ../../inc/cvc/ocean/spectrum.h
  ../../inc/cvc/ocean/h0.h
  ../../inc/cvc/ocean/shore.h
  ../../inc/cvc/ocean/fft.h
  ../../inc/cvc/ocean/sea_surface.h
  ../../inc/cvc/ocean/ewave.h
  ../../inc/cvc/ocean/whitecaps.h
  ../../inc/cvc/ocean/fetch.h
  ../../inc/cvc/ocean/sea_lag.h
  ../../inc/cvc/ocean/current.h
)

# Source files
set(SOURCE_FILES
  utility/algorithm.cpp
  processing/anisotropic_diffusion.cpp
  core/app.cpp
  core/async_task.cpp
  core/async_lane.cpp
  core/sliced_task.cpp
  core/param_dsl.cpp
  core/param_panel.cpp
  core/job_keys.cpp
  core/notify.cpp
  core/job_intrinsics.cpp
  core/process.cpp
  core/proc_policy.cpp
  core/text.cpp
  core/thread_pool.cpp
  core/thread_class.cpp
  core/exec_pool.cpp
  core/spawn_set.cpp
  core/cpu_placement.cpp
  processing/bilateral_filter.cpp
  processing/contrast_enhancement.cpp
  volume/cvcraw_io.cpp
  processing/gdtv_filter.cpp
  geometry/geometry.cpp
  geometry/project_verts.cpp
  geometry/height_field.cpp
  geometry/simplify.cpp
  geometry/mesh_ops.cpp
  geometry/fem.cpp
  geometry/tet_complex.cpp
  geometry/exact_predicates.cpp
  geometry/cocone/datastruct.cpp
  geometry/cocone/init.cpp
  geometry/cocone/util.cpp
  geometry/cocone/tcocone.cpp
  geometry/cocone/rcocone.cpp
  geometry/cocone/surface.cpp
  geometry/cocone/stable_manifolds.cpp
  geometry/skeleton/medax.cpp
  geometry/skeleton/u2.cpp
  geometry/skeleton/skel.cpp
  geometry/skeleton/skeleton.cpp
  geometry/skeleton/skeleton_intrinsics.cpp
  geometry/pocket_tunnel/pocket_tunnel.cpp
  geometry/pocket_tunnel/pocket_tunnel_intrinsics.cpp
  geometry/secondary/secondary_axis.cpp
  geometry/secondary/secondary_select.cpp
  geometry/secondary/secondary_structures.cpp
  geometry/secondary/secondary_structures_intrinsics.cpp
  geometry/tight_cocone/tight_cocone.cpp
  geometry/tight_cocone/tight_cocone_intrinsics.cpp
  geometry/curation/surface_curation.cpp
  geometry/curation/surface_curation_intrinsics.cpp
  geometry/super_secondary/super_secondary.cpp
  geometry/super_secondary/super_secondary_intrinsics.cpp
  geometry/tiler/tile_contours.cpp
  geometry/tiler/tiler_intrinsics.cpp
  geometry/sliced_ldlt.cpp
  geometry/geometry_file_io.cpp
  geometry/contours.cpp
  geometry/contour_formats.cpp
  geometry/contour_intrinsics.cpp
  utility/xml_lite.cpp
  mol/blur.cpp
  mol/cif.cpp
  mol/dock.cpp
  mol/dock_io.cpp
  mol/f2d.cpp
  mol/f2d_io.cpp
  mol/groups.cpp
  mol/molecule.cpp
  mol/molecule_intrinsics.cpp
  mol/ses.cpp
  mol/surface.cpp
  mol/skin.cpp
  mol/torsions.cpp
  mol/view.cpp
  volume/point_classes.cpp
  volume/point_class_intrinsics.cpp
  volume/segmentation/genseg.cpp
  volume/segmentation/critical_points.cpp
  volume/segmentation/seed_generators.cpp
  volume/segmentation/segmentation.cpp
  volume/gradient_vector_diffusion.cpp
  volume/hls/hls_surface.cpp
  volume/hls/points_kernels.cpp
  volume/hls/ses_kernels.cpp
  volume/hls/hls_surface_intrinsics.cpp
  volume/segmentation/segmentation_intrinsics.cpp
  volume/volume_filter.cpp
  volume/volume_filter_intrinsics.cpp
  volume/material_classes.cpp
  volume/material_classes_intrinsics.cpp
  image/image.cpp
  image/image_decode.cpp
  image/magick_io.cpp
  image/stb_io.cpp
  model/model.cpp
  model/model_file_io.cpp
  model/assimp_io.cpp
  volume/mrc_io.cpp
  volume/null_io.cpp
  geometry/off_io.cpp
  volume/rawiv_io.cpp
  volume/rawv_io.cpp
  processing/smoothing.cpp
  volume/spider_io.cpp
  state/state.cpp
  state/state_json.cpp
  state/state_key_meta.cpp
  state/state_list.cpp
  state/state_eviction_store.cpp
  state/state_memory_manager.cpp
  state/state_exec/types.cpp
  state/state_exec/parser.cpp
  state/state_exec/clew_reader.cpp
  state/state_exec/coverage.cpp
  state/state_exec/coverage_file.cpp
  state/state_exec/coverage_report.cpp
  state/state_exec/form_class.cpp
  state/state_exec/form_class.h
  state/state_exec/assign_forms.cpp
  state/state_exec/assign_forms.h
  state/state_exec/builtins.cpp
  state/state_exec/exceptions.cpp
  state/state_exec/evaluator.cpp
  state/state_exec/stackless_evaluator.cpp
  state/state_exec/async_evaluator.cpp
  state/state_exec/async_stackless_evaluator.cpp
  state/state_exec/state_value_codec.cpp
  state/state_exec/value_cbor.cpp
  state/state_exec/snapshot_digest.cpp
  state/state_exec/data_job.cpp
  state/state_exec/data_kind.cpp
  state/state_exec/json.cpp
  state/state_exec/parse_text.cpp
  state/state_exec/printer.cpp
  state/state_exec/native_stack.cpp
  state/state_exec/native_stack.h
  state/state_exec/heap.cpp
  state/state_exec/closure_natives.h
  state/state_exec/builtin_class.h
  state/state_exec/number_compare.h
  state/state_exec/process.cpp
  state/state_exec/memory_tracker.cpp
  state/state_exec/scheduler.cpp
  state/state_exec/async_host.cpp
  state/state_exec/async_scheduler.cpp
  state/state_exec/exec_group.cpp
  state/state_exec/group_scheduler_ref.cpp
  state/state_exec/channel_flow.cpp
  state/state_exec/stdio_binding.cpp
  state/state_exec/fd_terminal.cpp
  state/state_exec/stdio_edge.cpp
  state/state_exec/exec_router.cpp
  state/state_exec/exec_control.cpp
  state/state_exec/intrinsics.cpp
  state/state_exec/state_inspect.cpp
  state/state_exec/resource_policy.cpp
  state/state_exec/stdlib.cpp
  state/state_exec/exec_coordinator.cpp
  state/state_exec/lock_manager.cpp
  state/state_exec/lock_home.cpp
  state/state_exec/lock_intrinsics.cpp
  state/state_exec/process_snapshot.cpp
  state/state_exec/snapshot_intrinsics.cpp
  state/state_exec/snapshot_intrinsics.h
  state/state_exec/priority.cpp
  core/world_clock.cpp
  core/world_clock_binding.cpp
  core/scene_clocks.cpp
  core/input_trace.cpp
  core/input_trace_json.cpp
  core/clock_driver.cpp
  core/world_units.cpp
  core/unit_registry.cpp
  physics/world.cpp
  physics/field_step.cpp
  physics/hull.cpp
  physics/immersion.cpp
  physics/field_wake.cpp
  physics/wake_replica.cpp
  physics/fluid_surface.cpp
  physics/flow_velocity.cpp
  physics/ocean_surface.cpp
  physics/shore_mask.cpp
  physics/vehicle.cpp
  physics/boat.cpp
  physics/null_backend.cpp
  physics/world_binding.cpp
  physics/snapshot_json.cpp
  physics/world_geometry.cpp
  physics/plant_host.cpp
  physics/scrub_plant.cpp
  physics/pose_tracker.cpp
  physics/pose_binding.cpp
  physics/physics_codec.cpp
  physics/binding_meta.cpp
  physics/nav_plant.cpp
  physics/dyn_bike_plant.cpp
  physics/dyn_4w_plant.cpp
  physics/dyn_boat_plant.cpp
  physics/dyn_world.cpp
  physics/nav_eval.cpp
  physics/nav_es.cpp
  physics/plant_log.cpp
  physics/plant_log_scene.cpp
  physics/jolt_rollout.cpp
  physics/mujoco_robot.cpp
  physics/mujoco_contact.cpp
  # The G1's walking policy (docs/MUJOCO.md, "Walking"): its weights (unitree_rl_gym, BSD-3-Clause,
  # the notice in the file) compile to nothing without CVC_WITH_MUJOCO.
  physics/walk_policy.cpp
  physics/g1_rlgym_weights.cpp
  physics/g1_rough_weights.cpp # trained on from it (tools/walk_policies/gen_g1_trained_weights.py)
  physics/g1_arms_weights.cpp # and on from that to swing the arms
  physics/getup_policy.cpp # the G1 getting up after a fall, and its weights
  physics/g1_getup_weights.cpp
  physics/g1_walker.cpp
  # The Go2 lab (docs/LEGGED_POLICY.md): checkpoint-format policies, the stand-in trot, the robot.
  physics/legged_policy.cpp
  physics/go2_gait.cpp
  physics/legged_robot.cpp
  physics/legged_plant.cpp
  state/state_change_journal.cpp
  state/state_subscription_router.cpp
  state/state_sync_adapter.cpp
  state/state_blob_store.cpp
  state/state_chunked_blob.cpp
  state/state_compression_registry.cpp
  state/state_delta_codec.cpp
  state/state_codec_registry.cpp
  state/state_replica.cpp
  state/state_authority_map.cpp
  state/state_cluster_shard.cpp
  state/state_transport.cpp
  state/state_transport_inproc.cpp
  state/state_transport_ipc.cpp
  state/pose_snapshot_frame.cpp
  media/media_router.cpp
  media/media_rungs.cpp
  media/media_opus.cpp
  media/voice_mixer.cpp
  state/state_message_bus.cpp
  state/state_peer_registry.cpp
  state/state_link_stats.cpp
  state/state_write_policy.cpp
  state/state_inbound_gate.cpp
  state/state_call_gate.cpp
  state/relay_streams.cpp
  state/relay_stream_e2ee.cpp
  state/state_identity.cpp
  state/state_local_address.cpp
  state/state_device_key.cpp
  state/state_tls_identity.cpp
  state/state_distributed_metrics.cpp
  state/state_delegation_manager.cpp
  state/state_distributed_admin.cpp
  state/state_volume_codec.cpp
  state/state_brick_manifest.cpp
  state/state_data_hydrator.cpp
  state/state_node_telemetry.cpp
  state/state_telemetry_aggregator.cpp
  state/state_cluster_membership.cpp
  state/distributed_state_session.cpp
  state/state_message.cpp
  utility/archive.cpp
  utility/utility.cpp
  utility/cuda_utils.cpp
  volume/voxels.cpp
  volume/volume.cpp
  volume/volume_file_io.cpp
  volume/volume_file_info.cpp
  volume/volume_ops.cpp
  volume/contour_tree.cpp
  volume/contour_spectrum.cpp
  volume/resize_stepper.cpp
  volume/volume_slice.cpp
  volume/dicom.cpp
  volume/mat_file.cpp
  volume/volume_grid.cpp
  volume/volume_grid_segment.cpp
  volume/class_surfaces.cpp
  volume/volume_grid_contours.cpp
  volume/volume_grid_contour_intrinsics.cpp
  volume/mesh_contour_tree.cpp
  tf/model.cpp
  tf/vinay.cpp
  tf/overlays.cpp
  tf/editor.cpp
  tf/overlay_tasks.cpp
  volume/vtk_io.cpp
  algo/distance_transform.cpp
  algo/det_math.cpp
  algo/wind_field.cpp
  nav/grid_nav.cpp
  nav/vehicle_route.cpp
  nav/route_follower.cpp
  nav/spatial.cpp
  nav/drive.cpp
  nav/material.cpp
  nav/terrain.cpp
  nav/material_raster.cpp
  nav/world_planes.cpp
  nav/world_grid.cpp
  nav/land_cover.cpp
  nav/coef_energy_net.cpp
  nav/coef_energy_net_backward.cpp
  nav/coef_energy_net_io.cpp
  nav/material_rollout.cpp
  nav/material_bike_rollout.cpp
  nav/material_train.cpp
  nav/geom_rollout.cpp
  nav/coef_mlp.cpp
  nav/coef_train.cpp
  nav/coef_train_worlds.cpp
  nav/belief_occupancy.cpp
  nav/belief_material.cpp
  nav/policy_library.cpp
  nav/belief_material_controller.cpp
  nav/coph_config.cpp
  nav/coph_ledger.cpp
  nav/coph_model.cpp
  nav/coph_allocation.cpp
  nav/coph_learner.cpp
  nav/coph_packet.cpp
  nav/coph_exchange.cpp
  nav/coph_channel.cpp
  nav/coph_agent.cpp
  nav/coph_fleet.cpp
  nav/coph_driver.cpp
  nav/sim_world.cpp
  nav/yield.cpp
  nav/sim_world_binding.cpp
  nav/sim_world_trace.cpp
  nav/sim_thread.cpp
  nav/nav_stats.cpp
  nav/plant_ledger.cpp
  nav/nav_arms.cpp
  nav/nav_panels.cpp
  nav/nav_scrub.cpp
  nav/run_log.cpp
  nav/run_collection.cpp
  nav/runs_view.cpp
  nav/rollout_plant.cpp
  nav/dyn4_ledger.cpp
  ph/compose.cpp
  ph/floating.cpp
  ph/go2_push.cpp
  ph/mechanical.cpp
  ph/microgrid.cpp
  ph/query.cpp
  ph/train.cpp
  ph/se2_data.cpp
  ph/se2_model.cpp
  ph/se2_train.cpp
  lod/select.cpp
  lod/pyramid.cpp
  lod/tiles.cpp
  vis/types.cpp
  vis/reference.cpp
  vis/grid_index.cpp
  vis/mesh_tiler.cpp
  volren/types.cpp
  volren/camera.cpp
  volren/transfer_function.cpp
  volren/raycaster.cpp
  volren/raycaster_cuda_stub.cpp
  volren/state_settings.cpp
  volslice/slicer.cpp
  volslice/state_settings.cpp
  lsys/expr.cpp
  lsys/parse.cpp
  lsys/io.cpp
  lsys/derive.cpp
  lsys/interp.cpp
  lsys/emit.cpp
  lsys/recipes.cpp
  lsys/forest.cpp
  lsys/cloud.cpp
  lsys/water.cpp
  world/surface.cpp
  world/terrain_source.cpp
  world/world_geometry.cpp
  world/city_bundle.cpp
  world/world_bundle.cpp
  world/geo.cpp
  world/real_place.cpp
  world/real_place_fetch.cpp
  world/heightfield.cpp
  world/scatter.cpp
  world/roads.cpp
  world/building_archetypes.cpp
  world/model_assets.cpp
  world/world_theme.cpp
  world/sites.cpp
  world/road_mesh.cpp
  world/road_raster.cpp
  world/raster.cpp
  world/npy.cpp
  world/bundle.cpp
  world/generated_world.cpp
  world/world_spec.cpp
  world/world_family.cpp
  world/terrain_lod.cpp
  world/road_grade.cpp
  world/cloud_layer.cpp
  world/weather.cpp
  world/water_bodies.cpp
  ocean/spectrum.cpp
  ocean/h0.cpp
  ocean/shore.cpp
  ocean/fft.cpp
  ocean/sea_surface.cpp
  ocean/ewave.cpp
  ocean/whitecaps.cpp
  ocean/fetch.cpp
  ocean/sea_lag.cpp
  ocean/current.cpp
)

# cvc::algo holds algorithms more than one library needs (cvc::nav and cvc::world, which may not
# depend on each other, share its distance transform; cvc::physics and cvc::ocean share its
# cross-platform math), so it depends on no other libcvc library.
file(GLOB _cvc_algo_srcs "${CMAKE_CURRENT_SOURCE_DIR}/algo/*.cpp" "${PROJECT_SOURCE_DIR}/inc/cvc/algo/*.h")
foreach(_asrc ${_cvc_algo_srcs})
  file(READ "${_asrc}" _atext)
  string(REGEX MATCHALL "#[ \t]*include[ \t]*[<\"]cvc/[a-z_]+/" _aincs "${_atext}")
  foreach(_ainc ${_aincs})
    if(NOT _ainc MATCHES "cvc/algo/$")
      message(FATAL_ERROR "cvc::algo must depend on no other libcvc library (found ${_ainc} in ${_asrc}).")
    endif()
  endforeach()
endforeach()

# cvc::ocean, the sea's spectrum and the cascades' h0 (OCEAN-AND-WEATHER-ROADMAP.md, decision
# D1), is shared by every consumer of the ocean (cvcGL draws it; cvc::physics, pycvc and arisrv
# will read it) and belongs to none of them, so it depends on no other libcvc library but
# cvc::algo (its cross-platform math), which depends on none.
file(GLOB _cvc_ocean_srcs "${CMAKE_CURRENT_SOURCE_DIR}/ocean/*.cpp" "${PROJECT_SOURCE_DIR}/inc/cvc/ocean/*.h")
foreach(_osrc ${_cvc_ocean_srcs})
  file(READ "${_osrc}" _otext)
  string(REGEX MATCHALL "#[ \t]*include[ \t]*[<\"]cvc/[a-z_]+/" _oincs "${_otext}")
  foreach(_oinc ${_oincs})
    if(NOT _oinc MATCHES "cvc/(ocean|algo)/$")
      message(FATAL_ERROR "cvc::ocean must depend on no other libcvc library but cvc::algo (found ${_oinc} in ${_osrc}).")
    endif()
  endforeach()
endforeach()

# cvc::algo's det_math and cvc::ocean give the same bits on every platform: physics folds the
# sea into its state_hash (OCEAN-AND-WEATHER-ROADMAP.md B5), which a native run and a wasm run
# must agree on. They call det_math, never libm's transcendentals, and are built without FMA
# contraction, as for cvc::physics below.
# So do the models a client predicts its vehicle with (vehicle_kinematics, vehicle_dynamics;
# ARIADNE_WORLDS.md section 18.7's plant_gate_test holds their kernels to the bit).
# So does the Tierwall arena's kernel, its levels and its snapshot codec (ARIADNE_CANVAS_CV10.md
# 7.8, BK1): arena_gate_test checks every step's hash against its trace, natively and as wasm.
# arena_world.cpp turns an intent's steer into the kernel's axis: a client must get the same one.
set(_cvc_exact_math_sources algo/det_math.cpp algo/wind_field.cpp ocean/spectrum.cpp ocean/h0.cpp ocean/shore.cpp
                            ocean/fft.cpp ocean/sea_surface.cpp ocean/ewave.cpp
                            ocean/fetch.cpp ocean/sea_lag.cpp ocean/current.cpp
                            ariadne/vehicle_kinematics.cpp ariadne/vehicle_dynamics.cpp
                            ariadne/arena_step.cpp ariadne/arena_levels.cpp ariadne/arena_codec.cpp
                            ariadne/arena_world.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_exact_math_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_exact_math_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

# cvc::mol's blur is TexMol's GOABlur to the bit (blur_test's MolBlurLegacy compares it with
# TexMol's own maps): float grid positions and float sums of double kernels. FMA contraction
# (Clang's default on aarch64, macOS CI) rounds a grid point's position once instead of twice and
# moves densities by up to 5e-5 relative (on MSVC, /fp:contract /arch:AVX2 gives the same misses),
# so it is built without contraction. MSVC's /fp:strict, libcvc's default there, never contracts.
# So are the SES field and the skin points, TexMol's to the bit the same way.
if(NOT MSVC)
  set_source_files_properties(mol/blur.cpp mol/ses.cpp mol/skin.cpp PROPERTIES COMPILE_OPTIONS
                              "-ffp-contract=off")
endif()

# Architectural rule (roadmap §14.4): the cvc::world generator library is a FILE
# seam to the material consumer and MUST NOT reference cvc::nav — a change to
# material_build's blur/EDT/gradients must invalidate no generated bundle.
# Enforce it at configure time by grepping the world sources for a cvc/nav
# include; the demo/gym (which links cvc::nav to draw a contract preview) is a
# separate target and is unaffected.
file(GLOB _cvc_world_srcs "${CMAKE_CURRENT_SOURCE_DIR}/world/*.cpp"
                          "${PROJECT_SOURCE_DIR}/inc/cvc/world/*.h")
foreach(_wsrc ${_cvc_world_srcs})
  file(READ "${_wsrc}" _wtext)
  if(_wtext MATCHES "#[ \t]*include[ \t]*[<\"]cvc/nav/")
    message(FATAL_ERROR "cvc::world must not depend on cvc::nav (found a cvc/nav include in ${_wsrc}); "
                        "the material seam is a file format, not an ABI (roadmap §14.4).")
  endif()
endforeach()

# cvc::nav must not depend on cvc::physics (the nav vehicle physics roadmap, P4): nav knows only
# its vehicle_plant interface, and the physics plant (cvc/physics/nav_plant.h) depends on it, not
# the other way round. Both are in this one library, so the seam is enforced on the sources.
file(GLOB _cvc_nav_srcs "${CMAKE_CURRENT_SOURCE_DIR}/nav/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/nav/*.h"
                        "${PROJECT_SOURCE_DIR}/inc/cvc/nav/*.h" "${PROJECT_SOURCE_DIR}/inc/cvc/nav/detail/*.h")
foreach(_nsrc ${_cvc_nav_srcs})
  file(READ "${_nsrc}" _ntext)
  if(_ntext MATCHES "#[ \t]*include[ \t]*[<\"]cvc/physics/")
    message(FATAL_ERROR "cvc::nav must not depend on cvc::physics (found a cvc/physics include in ${_nsrc}); "
                        "nav reaches a physics plant through cvc/nav/vehicle_plant.h only.")
  endif()
endforeach()

# Determinism guard (roadmap §5.2): every random draw in cvc::lsys / cvc::world
# must go through the hashed RNG (rng::hash4). Fail the configure if any source
# reaches for a stateful/stream generator or wall-clock seed, which would make
# generation order-dependent and non-reproducible.
file(GLOB _cvc_rng_srcs "${CMAKE_CURRENT_SOURCE_DIR}/lsys/*.cpp"
                        "${CMAKE_CURRENT_SOURCE_DIR}/world/*.cpp"
                        "${PROJECT_SOURCE_DIR}/inc/cvc/lsys/*.h"
                        "${PROJECT_SOURCE_DIR}/inc/cvc/world/*.h")
foreach(_rsrc ${_cvc_rng_srcs})
  file(READ "${_rsrc}" _rtext)
  # Bans stateful/stream RNGs: mt19937 / random_device live in <random>, and a
  # std::rand() CALL is the other escape hatch. Matching the include + the call
  # (not the bare token) avoids false-positives on the doc comments in rng.h /
  # scatter.h that describe the predecessor's std::mt19937. steady_clock is fine
  # (only the derive_result.ms diagnostic, which never enters a golden).
  if(_rtext MATCHES "#[ \t]*include[ \t]*<random>" OR _rtext MATCHES "std::rand[ \t]*\\(")
    message(FATAL_ERROR "cvc::lsys/cvc::world determinism: ${_rsrc} pulls in <random> or calls "
                        "std::rand(); all randomness must go through cvc::lsys::rng::hash4 (§5.2).")
  endif()
endforeach()

# material.cpp is a BIT-identical twin of a Python reference whose gaussian
# blur accumulates float64 with exp-derived weights: the compiler default
# ffp-contract (fast on GCC, on for Clang) would FMA-contract it on targets
# with FMA ISA (aarch64 macOS CI) and flip the f32-stored planes against the
# cross-platform goldens. The other nav TUs rely on the no-flags convention;
# this one gets the explicit flag (the CPU analog of the nav .cu precise-math
# properties below).
if(NOT MSVC)
  set_source_files_properties(nav/material.cpp nav/terrain.cpp nav/coef_energy_net.cpp nav/coef_energy_net_backward.cpp nav/material_rollout.cpp nav/material_bike_rollout.cpp nav/material_train.cpp nav/geom_rollout.cpp nav/belief_material.cpp nav/belief_material_controller.cpp nav/coph_config.cpp nav/coph_ledger.cpp nav/coph_model.cpp nav/coph_allocation.cpp nav/coph_learner.cpp nav/coph_packet.cpp nav/coph_exchange.cpp nav/coph_channel.cpp nav/coph_agent.cpp nav/coph_fleet.cpp nav/coph_driver.cpp
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(nav/material.cpp nav/terrain.cpp nav/coef_energy_net.cpp nav/coef_energy_net_backward.cpp nav/material_rollout.cpp nav/material_bike_rollout.cpp nav/material_train.cpp nav/geom_rollout.cpp nav/belief_material.cpp nav/belief_material_controller.cpp nav/coph_config.cpp nav/coph_ledger.cpp nav/coph_model.cpp nav/coph_allocation.cpp nav/coph_learner.cpp nav/coph_packet.cpp nav/coph_exchange.cpp nav/coph_channel.cpp nav/coph_agent.cpp nav/coph_fleet.cpp nav/coph_driver.cpp
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

# cvc::lsys / cvc::world are deterministic: a world's spec makes the same bits on every platform
# (docs/roadmap/WORLD_IDENTITY.md section 4, WI2; world_identity_golden_test checks a list of
# specs' digests on every lane). Two of the three things that held that back are settled here:
#   * no FMA contraction anywhere on the generator's path: every world/, lsys/ and algo/ source and
#     the height field it builds (geometry/height_field.cpp). Inline header math (rng.h's uni,
#     grid.h's world_x) compiles into its caller, so the whole directory is listed, not the files
#     that looked like they needed it. GCC contracts by default and Clang does on aarch64; x86-64,
#     wasm and MSVC do not, so a missing file shows only on macOS arm64 or Linux arm64.
#   * no libm transcendental on the path: the guard below refuses std::sin, cos, tan, exp, log,
#     pow, atan, atan2, asin, acos, hypot, sinh, cosh and tanh in world/ and lsys/. Each libm
#     (glibc, Apple's, MSVC's CRT, emscripten's musl) misses the true value in its own last bits;
#     cvc::algo::det (cvc/algo/det_math.h) gives the same bits everywhere. A line that only draws
#     (a colour, a debug view, the sea's per-frame wave) may keep libm when it says so with a
#     "libm: render only" comment on the same line. The runtime weather and clouds (weather.cpp,
#     cloud_layer.cpp, lsys/cloud.cpp, lsys/water.cpp) are not part of a generated world and are
#     left out.
# The third, ties in roads.cpp's candidate queue, is a total order in the code.
file(GLOB _cvc_world_exact_sources RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
     "${CMAKE_CURRENT_SOURCE_DIR}/world/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/lsys/*.cpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/algo/*.cpp")
list(APPEND _cvc_world_exact_sources geometry/height_field.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_world_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_world_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()
file(GLOB _cvc_libm_srcs "${CMAKE_CURRENT_SOURCE_DIR}/world/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/lsys/*.cpp"
                         "${PROJECT_SOURCE_DIR}/inc/cvc/world/*.h" "${PROJECT_SOURCE_DIR}/inc/cvc/lsys/*.h")
list(FILTER _cvc_libm_srcs EXCLUDE REGEX "/(world/weather|world/cloud_layer|lsys/cloud|lsys/water)\\.(cpp|h)$")
foreach(_lsrc ${_cvc_libm_srcs})
  file(STRINGS "${_lsrc}" _llines
       REGEX "std::(sin|cos|tan|exp|exp2|expm1|log|log2|log10|log1p|pow|atan|atan2|asin|acos|hypot|sinh|cosh|tanh|cbrt)f?[ \t]*\\(")
  foreach(_lline IN LISTS _llines)
    if(NOT _lline MATCHES "^[ \t]*//" AND NOT _lline MATCHES "libm: render only")
      string(STRIP "${_lline}" _lline)
      message(FATAL_ERROR "cvc::lsys/cvc::world determinism: ${_lsrc} calls libm (${_lline}); use "
                          "cvc::algo::det (cvc/algo/det_math.h), or mark a line that only draws "
                          "with \"// libm: render only\" (WORLD_IDENTITY.md section 4.3, D2).")
    endif()
  endforeach()
endforeach()

# cvc::physics is deterministic by contract: a run's state_hash must reproduce on
# every target when the backend is cross-platform deterministic (physics_replay_test
# replays one trace natively and in wasm). No FMA contraction in the facade, the
# step's vehicle and field code and the null backend, as for nav and world above (the
# libm-free math they call, cvc/algo/det_math.h, gets it above); the Jolt backend TUs
# get the same flag on their own target (below).
set(_cvc_physics_exact_sources physics/world.cpp physics/vehicle.cpp physics/boat.cpp
    physics/field_step.cpp physics/field_wake.cpp physics/hull.cpp physics/immersion.cpp
    physics/fluid_surface.cpp physics/flow_velocity.cpp physics/ocean_surface.cpp
    physics/shore_mask.cpp physics/wake_replica.cpp physics/null_backend.cpp
    physics/nav_plant.cpp
    physics/dyn_bike_plant.cpp physics/dyn_4w_plant.cpp physics/dyn_boat_plant.cpp
    physics/dyn_world.cpp
    physics/jolt_rollout.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_physics_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_physics_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

# The VolumeRover GenSeg port (volume/segmentation/) matches the legacy library's labels voxel for
# voxel on every platform (VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.7 T1): its fast marches compare
# float arrival times, and an FMA-contracted step flips which front wins a tie.
# The paper mode's critical points (critical_points.cpp) and the shared gradient vector diffusion
# match SegMed's in the same way: the critical points are the signs of float dot products.
set(_cvc_genseg_exact_sources volume/segmentation/genseg.cpp volume/segmentation/segmentation.cpp
                              volume/segmentation/critical_points.cpp
                              volume/gradient_vector_diffusion.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_genseg_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_genseg_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

# The volume filter jobs (volume/volume_filter.cpp, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
# V0) match VolMagick's one-shot filters voxel for voxel: the same expressions, cut into rows. A
# compiler that contracts multiply-adds (GCC's default, and Clang's on aarch64) could fuse them
# differently on the two sides, so both are built without contraction. The legacy contrast filter's
# voxels::map stays in voxels.cpp with the default flags; the contrast engine calls that file's own
# map step (volume/voxel_map.h) instead of a copy.
set(_cvc_filter_exact_sources volume/volume_filter.cpp processing/bilateral_filter.cpp
                              processing/contrast_enhancement.cpp
                              processing/anisotropic_diffusion.cpp processing/gdtv_filter.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_filter_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_filter_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

# The HLS surface (volume/hls/, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md V4) keeps HLevelSet's
# float expressions, and its flow tests float thresholds (the narrow band, the shell's distance):
# a contracted multiply-add would move a voxel across one, so it is built without contraction, as
# tools/volrover-goldens and tools/texmol-goldens build the legacy code.
set(_cvc_hls_exact_sources volume/hls/hls_surface.cpp volume/hls/points_kernels.cpp
                           volume/hls/ses_kernels.cpp)
if(NOT MSVC)
  set_source_files_properties(${_cvc_hls_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
else()
  set_source_files_properties(${_cvc_hls_exact_sources}
                              PROPERTIES COMPILE_OPTIONS "/fp:precise")
endif()

# state_transport_ipc is POSIX-only (Unix domain sockets, poll()); the IPC
# header itself is portable but the implementation is not. Drop it on Windows,
# and on WASI: wasip1's sockets are only those the runtime hands in, with no
# socket(), bind() or connect().
if(WIN32 OR WASI)
  list(REMOVE_ITEM SOURCE_FILES state/state_transport_ipc.cpp)
endif()

# state_memory_manager feature flag
option(CVC_STATE_MEMORY_MANAGER "Enable state memory manager with LRU/LFU eviction" ON)

if(NOT CVC_STATE_MEMORY_MANAGER)
  list(REMOVE_ITEM SOURCE_FILES state/state_memory_manager.cpp state/state_eviction_store.cpp)
endif()

# The libcvc version number, derived from project(libcvc VERSION ...) in the
# top-level CMakeLists so the two cannot drift apart.
#
# They had: this was hardcoded 3.0 while the project said 3.3.0, so every
# published bundle exported a cvcConfigVersion.cmake reading
# PACKAGE_VERSION "3.0" with COMPATIBILITY SameMajorVersion. Any downstream
# find_package(cvc 3.x.y) with y > 0 therefore failed the version check no
# matter which bundle was installed -- e.g. transfix/F2Dock asked for 3.2.0,
# never matched, and silently fell back to building libcvc from source.
#
# SOVERSION stays CVC_VERSION_MAJOR, so within a major version the runtime link
# name (libcvc.so.3, libcvc.so.4 from 4.0) is unchanged and no consumer relinks.
# Only the full VERSION suffix (libcvc.so.3.0 -> libcvc.so.3.3.0) and the exported
# package version move.
set(CVC_VERSION       ${PROJECT_VERSION})
set(CVC_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(CVC_VERSION_MINOR ${PROJECT_VERSION_MINOR})
message(STATUS "libcvc version: ${CVC_VERSION}")

set(CVC_LINK_LIBS "")

# Build options
option(CVC_USING_XMLRPC "Enable cvc::state network sharing support" OFF)
option(CVC_USING_HDF5 "Enable HDF5 support for *.cvc file format" ON)
option(CVC_USING_IMOD_MRC "Use IMOD's MRC loading routines" ON)
option(CVC_LOG4CPLUS_DEFAULT "Use log4cplus output by default" OFF)
option(LOG4CPLUS_DISABLE_TRACE "Disable logging trace" OFF)
option(CVC_APP_XML_PROPERTY_TREE "Use XML for property map (otherwise Boost INFO format)" OFF)
option(CVC_GEOMETRY_ENABLE_BUNNY "Enable built-in bunny geometry test tri mesh" ON)
option(CVC_GEOMETRY_CORRECT_INDEX_START "Adjust indices if they start from 1 rather than 0" OFF)
option(CVC_ENABLE_MESHER "Enable isosurfacing/meshing capability" ON)
option(CVC_ENABLE_SDF "Enable signed distance function calculation capability" ON)
option(CVC_ENABLE_LIBIGL "libigl/Eigen geometry processing and P1 finite elements (mesh_ops.h, fem.h); OFF if the packages are missing" ON)
option(CVC_WITH_JOLT "Jolt Physics backend for cvc::physics (physics/world.h); OFF if the package is missing" ON)
option(CVC_WITH_MUJOCO "MuJoCo for cvc::physics::mujoco_robot (physics/mujoco_robot.h): articulated robots on the libcvc terrain; MuJoCo from cvcpkg (cvcpkg install mujoco)" OFF)
option(CVC_WITH_QHULL "Reentrant Qhull (libqhull_r) for 3D Delaunay, replacing CGAL's GPL triangulations; OFF if the package is missing" ON)
option(CVC_WITH_CLIPPER2 "Clipper2 for polygon Booleans, offsets and Minkowski sums, replacing CGAL's GPL packages; OFF if the package is missing" ON)
option(CVC_WITH_CDT "CDT for 2D constrained Delaunay, replacing CGAL's GPL 2D triangulations; OFF if the package is missing" ON)
option(CVC_WITH_SHEWCHUK "Shewchuk's exact geometric predicates, replacing CGAL's exact kernels; OFF if the package is missing" ON)
option(CVC_ENABLE_GRPC "Enable gRPC-based state_transport (Phase 3e)" OFF)
# WebSocket-based state_transport (browser/wasm interop). Needs only the generated Frame MESSAGES
# (protobuf) + Boost.Beast (native) — independent of CVC_ENABLE_GRPC. OFF by default so a build with
# no protobuf in its deps is unaffected; the wasm/conference builds turn it ON.
option(CVC_ENABLE_WS "Enable WebSocket-based state_transport (wasm interop)" OFF)
option(CVC_REQUIRE_WSS "With CVC_ENABLE_WS natively: the wss:// tests fail where they would skip, and configure stops without libcurl 7.77+ (CI's lanes)" OFF)
# A sandboxed Ariadne document (a file: or remote: one) in an OS process of its own, ari-sandbox,
# which talks to the shell over a private pipe carrying the state transport's protobuf Frame
# (state_transport_pipe; docs/roadmap/ARIADNE_SHELL_SH17.md 4.10, SH17b; Joe, 2026-12-01: "Keep
# Frame, need protobuf"). Built whenever protobuf is found: the Frame messages are then generated
# even with the gRPC and WebSocket transports off. Without protobuf, or with this OFF, a shell runs
# sandboxed documents in its own process under SH12's sandbox, badged "not isolated" (SH17-Q9).
option(CVC_SANDBOX_PROCESSES "Sandboxed Ariadne documents in processes of their own (ari-sandbox; needs protobuf)" ON)
# The conference's unreliable lane over WebRTC data channels (cvc/net/fast_lane_rtc.h):
# libdatachannel natively, datachannel-wasm under Emscripten (both cvcpkg packages). OFF: the lane's
# classes are inert stubs and every client stays on its reliable connection.
option(CVC_ENABLE_RTC "WebRTC data-channel fast lane for the conference (libdatachannel)" OFF)
# XMLRPC support
if(CVC_USING_XMLRPC)
  list(APPEND CVC_LINK_LIBS xmlrpc)
  list(APPEND SOURCE_FILES
    xmlrpc/xmlrpc_client.cpp
    xmlrpc/xmlrpc_server.cpp
  )
  add_compile_definitions(USING_XMLRPC)
endif()

# HDF5 support
if(CVC_USING_HDF5)
  # Prefer CMake CONFIG mode first: vcpkg ships a working
  # hdf5-config.cmake (lowercase package name 'hdf5') that exposes
  # imported targets like hdf5::hdf5-shared / hdf5::hdf5_cpp-shared.
  # The bundled FindHDF5.cmake module-mode probe does not understand
  # vcpkg's layout on Windows: it sniffs a stray header for the
  # version, returns "found version 2.1.1" but never sets
  # HDF5_INCLUDE_DIRS, so the build silently disables *.cvc support.
  # Fall back to module mode for system installs (apt libhdf5-dev,
  # brew hdf5) which provide a working FindHDF5 path but no config.
  set(_hdf5_config_targets "")
  find_package(hdf5 CONFIG QUIET)
  if(hdf5_FOUND)
    # vcpkg names imported targets hdf5::hdf5-shared / -static (and
    # _cpp variants); brew + upstream HDF5 ship hdf5::hdf5 /
    # hdf5::hdf5_cpp with no shared/static suffix. Probe both.
    foreach(_cand
        hdf5::hdf5-shared hdf5::hdf5-static hdf5::hdf5
        hdf5::hdf5_cpp-shared hdf5::hdf5_cpp-static hdf5::hdf5_cpp)
      if(TARGET ${_cand})
        list(APPEND _hdf5_config_targets ${_cand})
      endif()
    endforeach()
  endif()
  if(_hdf5_config_targets)
    set(HDF5_FOUND TRUE)
    set(HDF5_LIBRARIES ${_hdf5_config_targets})
    set(HDF5_INCLUDE_DIRS "")  # imported targets carry includes
    set(HDF5_DEFINITIONS "")
  else()
    # Either no hdf5-config.cmake on prefix path, or its targets
    # don't match anything we recognize. Fall back to module-mode
    # FindHDF5, which works for apt libhdf5-dev and most system
    # installs that ship a usable FindHDF5.cmake path.
    find_package(HDF5 COMPONENTS C CXX)
  endif()
  if(HDF5_FOUND)
    message(STATUS "HDF5 found - Enabling *.cvc file support")
    # No HDF5 release is memory-safe on a crafted file, and releases before
    # 1.14.4 fault on many merely malformed ones. cvc::lod scene blobs are
    # trusted by default (inc/cvc/lod/store.h trust model, roadmap D11); bytes
    # from a source the application does not control should go through
    # lod::scene_reader::open_verified. This is only a configure-time notice.
    set(_cvc_hdf5_version "${HDF5_VERSION}")
    if(NOT _cvc_hdf5_version)
      set(_cvc_hdf5_version "${hdf5_VERSION}")
    endif()
    if(_cvc_hdf5_version AND _cvc_hdf5_version VERSION_LESS 1.14.4)
      message(STATUS "HDF5 ${_cvc_hdf5_version} < 1.14.4 - faults on malformed files are likelier; "
                     "authenticate scene blobs from untrusted sources with "
                     "lod::scene_reader::open_verified")
    endif()

    add_compile_definitions(CVC_USING_HDF5 ${HDF5_DEFINITIONS})
    list(APPEND INCLUDE_FILES ../../inc/cvc/volume/hdf5_utils.h ../../inc/cvc/lod/store.h)
    list(APPEND SOURCE_FILES volume/hdf5_io.cpp volume/hdf5_utils.cpp lod/store.cpp)
    list(APPEND CVC_INCLUDE_DIRS ${HDF5_INCLUDE_DIRS})
    list(APPEND CVC_LINK_LIBS ${HDF5_LIBRARIES})
  else()
    message(WARNING "HDF5 not found - *.cvc file support disabled")
    set(CVC_HDF5_DISABLED TRUE)
  endif()
else()
  set(CVC_HDF5_DISABLED TRUE)
endif()

# IMOD MRC support
#
# libiimod is no longer vendored in this tree.  It is provided by the
# libcvc-deps distribution (built from the upstream LabShare-Archive/IMOD
# repository at a pinned SHA) as a static `libiimod::iimod` CMake target
# that already carries its include directory and the `NOTIFFLIBS`
# compile definition.  We only need to depend on it.
if(CVC_USING_IMOD_MRC)
  find_package(libiimod CONFIG REQUIRED)
  add_compile_definitions(CVC_USING_IMOD_MRC)
  list(APPEND CVC_LINK_LIBS libiimod::iimod)
endif()

# Log4cplus support
if(CVC_LOG4CPLUS_DEFAULT)
  find_package(Log4cplus)
  if(LOG4CPLUS_FOUND)
    add_compile_definitions(USING_LOG4CPLUS_DEFAULT)
    list(APPEND CVC_INCLUDE_DIRS ${LOG4CPLUS_INCLUDE_DIR})
    list(APPEND CVC_LINK_LIBS ${LOG4CPLUS_LIBRARIES})
  else()
    message(WARNING "Log4cplus not found - Log4cplus based logging disabled")
  endif()
endif()

# Property tree format
if(CVC_APP_XML_PROPERTY_TREE)
  add_compile_definitions(CVC_APP_XML_PROPERTY_TREE)
endif()

# Bunny geometry
if(CVC_GEOMETRY_ENABLE_BUNNY)
  add_compile_definitions(CVC_GEOMETRY_ENABLE_BUNNY)
  list(APPEND SOURCE_FILES volume/bunny_io.cpp)
endif()

# IDE source organization
source_group("Source Files" FILES ${SOURCE_FILES})
source_group("Header Files" FILES ${INCLUDE_FILES})

# Mesher support
if(CVC_ENABLE_MESHER)
  # TODO: Address duplicate volmagick code (noted 1/9/2014)
  # libcontour's definitions (its contour.pro) stay on the whole directory: Contour3d's layout
  # depends on USEDICT, and utility/algorithm.cpp includes it through Mesher/mesher.h. Its NDEBUG,
  # which it set in every configuration, goes on the mesher's sources only (below): on the
  # directory it switched off assert() in all of src/cvc and its tests, Debug builds included.
  add_compile_definitions(
    CVC_ENABLE_MESHER
    _BOOL
    SP2
    USEDICT
  )
  list(APPEND CVC_INCLUDE_DIRS
    geometry/cvc-mesher
    geometry/cvc-mesher/contour
    geometry/cvc-mesher/FastContouring
    #geometry/cvc-mesher/VolMagick
    geometry/cvc-mesher/LBIE
    geometry/cvc-mesher/Mesher
  )
  set(INCLUDE_FILES
      ${INCLUDE_FILES}
      geometry/cvc-mesher/contour/edgehash.h
      geometry/cvc-mesher/contour/respprop2.h
      geometry/cvc-mesher/contour/hash.h
      geometry/cvc-mesher/contour/conplot2d.h
      geometry/cvc-mesher/contour/cellsearch.h
      geometry/cvc-mesher/contour/data.h
      geometry/cvc-mesher/contour/seedchkr2.h
      geometry/cvc-mesher/contour/dataset.h
      geometry/cvc-mesher/contour/cellqueue.h
      geometry/cvc-mesher/contour/cubes.h
      geometry/cvc-mesher/contour/datasetreg3.h
      geometry/cvc-mesher/contour/dirseeds.h
      geometry/cvc-mesher/contour/seeddirreg3.h
      geometry/cvc-mesher/contour/basic.h
      geometry/cvc-mesher/contour/dataslc.h
      geometry/cvc-mesher/contour/contour.h
      geometry/cvc-mesher/contour/contour_verbose.h
      geometry/cvc-mesher/contour/dict.h
      geometry/cvc-mesher/contour/contour2d.h
      geometry/cvc-mesher/contour/seedchkr3.h
      geometry/cvc-mesher/contour/iqueue.h
      geometry/cvc-mesher/contour/segtree.h
      geometry/cvc-mesher/contour/commdata.h
      geometry/cvc-mesher/contour/bin.h
      geometry/cvc-mesher/contour/datasetslc.h
      geometry/cvc-mesher/contour/inttree.h
      geometry/cvc-mesher/contour/datasetvol.h
      geometry/cvc-mesher/contour/ipqueue.h
      geometry/cvc-mesher/contour/seedall.h
      geometry/cvc-mesher/contour/contour3d.h
      geometry/cvc-mesher/contour/regprop.h
      geometry/cvc-mesher/contour/compute.h
      geometry/cvc-mesher/contour/datavol.h
      geometry/cvc-mesher/contour/vtkmarchingcubescases.h
      geometry/cvc-mesher/contour/shelf.h
      geometry/cvc-mesher/contour/range.h
      geometry/cvc-mesher/contour/rangesweep.h
      geometry/cvc-mesher/contour/endian_io.h
      geometry/cvc-mesher/contour/bucketsearch.h
      geometry/cvc-mesher/contour/seedcells.h
      geometry/cvc-mesher/contour/conplotreg2.h
      geometry/cvc-mesher/contour/datareg3.h
      geometry/cvc-mesher/contour/conplot3d.h
      geometry/cvc-mesher/contour/conplot.h
      geometry/cvc-mesher/contour/utilities.h
      geometry/cvc-mesher/contour/datasetreg2.h
      geometry/cvc-mesher/contour/dirseedsreg2.h
      geometry/cvc-mesher/contour/regprop2.h
      geometry/cvc-mesher/contour/queue.h
      geometry/cvc-mesher/contour/conplotreg3.h
      geometry/cvc-mesher/contour/datareg2.h
      geometry/cvc-mesher/contour/squeue.h
      geometry/cvc-mesher/contour/rangeprop.h
      geometry/cvc-mesher/FastContouring/ContourGeometry.h
      geometry/cvc-mesher/FastContouring/cubes.h
      geometry/cvc-mesher/FastContouring/Matrix.h
      geometry/cvc-mesher/FastContouring/FastContouring.h
      geometry/cvc-mesher/FastContouring/Vector.h
      geometry/cvc-mesher/FastContouring/MarchingCubesBuffers.h
      geometry/cvc-mesher/FastContouring/Ray.h
      geometry/cvc-mesher/FastContouring/Quaternion.h
      geometry/cvc-mesher/FastContouring/Tuple.h
      geometry/cvc-mesher/LBIE/cubes.h
      geometry/cvc-mesher/LBIE/pcio.h
      geometry/cvc-mesher/LBIE/LBIE_Mesher.h
      geometry/cvc-mesher/LBIE/normalspline.h
      geometry/cvc-mesher/LBIE/vtkMarchingCubesCases.h
      geometry/cvc-mesher/LBIE/LBIE_geoframe.h
      geometry/cvc-mesher/LBIE/geoframe_adapter.h
      geometry/cvc-mesher/LBIE/e_face.h
      geometry/cvc-mesher/LBIE/endians.h
      geometry/cvc-mesher/LBIE/octree.h
      geometry/cvc-mesher/LBIE/LBIEMesherRenderable.h
      geometry/cvc-mesher/Mesher/mesher.h
  )
  set(MESHER_SOURCE_FILES
      geometry/cvc-mesher/contour/squeue.cpp
      geometry/cvc-mesher/contour/rangesweep.cpp
      geometry/cvc-mesher/contour/dirseeds.cpp
      geometry/cvc-mesher/contour/contour.cpp
      geometry/cvc-mesher/contour/seeddirreg3.cpp
      geometry/cvc-mesher/contour/contour3d.cpp
      geometry/cvc-mesher/contour/conplotreg3.cpp
      geometry/cvc-mesher/contour/dict.c
      geometry/cvc-mesher/contour/edgehash.cpp
      geometry/cvc-mesher/contour/regprop2.cpp
      geometry/cvc-mesher/contour/spectrumtest.cpp
      geometry/cvc-mesher/contour/ipqueue.cpp
      geometry/cvc-mesher/contour/seedcells.cpp
      geometry/cvc-mesher/contour/conplot3d.cpp
      geometry/cvc-mesher/contour/dataslc.cpp
      geometry/cvc-mesher/contour/cubes.cpp
      geometry/cvc-mesher/contour/conplot2d.cpp
      geometry/cvc-mesher/contour/shelf.cpp
      geometry/cvc-mesher/contour/iqueue.cpp
      geometry/cvc-mesher/contour/datavol.cpp
      geometry/cvc-mesher/contour/cellqueue.cpp
      geometry/cvc-mesher/contour/bin.cpp
      geometry/cvc-mesher/contour/datareg2.cpp
      geometry/cvc-mesher/contour/bucketsearch.cpp
      geometry/cvc-mesher/contour/seedall.cpp
      geometry/cvc-mesher/contour/range.cpp
      geometry/cvc-mesher/contour/hash.cpp
      geometry/cvc-mesher/contour/conplotreg2.cpp
      geometry/cvc-mesher/contour/data.cpp
      geometry/cvc-mesher/contour/inttree.cpp
      geometry/cvc-mesher/contour/seedchkr3.cpp
      geometry/cvc-mesher/contour/conplot.cpp
      geometry/cvc-mesher/contour/queue.cpp
      #geometry/cvc-mesher/contour/main.cpp
      geometry/cvc-mesher/contour/regprop.cpp
      geometry/cvc-mesher/contour/respprop2.cpp
      geometry/cvc-mesher/contour/rangeprop.cpp
      geometry/cvc-mesher/contour/segtree.cpp
      geometry/cvc-mesher/contour/conplot_p.cpp
      geometry/cvc-mesher/contour/contour2d.cpp
      geometry/cvc-mesher/contour/datareg3.cpp
      geometry/cvc-mesher/contour/dirseedsreg2.cpp
      geometry/cvc-mesher/contour/seedchkr2.cpp
      geometry/cvc-mesher/FastContouring/Ray.cpp
      geometry/cvc-mesher/FastContouring/FastContouring.cpp
      geometry/cvc-mesher/FastContouring/Quaternion.cpp
      geometry/cvc-mesher/FastContouring/Tuple.cpp
      geometry/cvc-mesher/FastContouring/Vector.cpp
      geometry/cvc-mesher/FastContouring/ContourGeometry.cpp
      geometry/cvc-mesher/FastContouring/Matrix.cpp
      geometry/cvc-mesher/FastContouring/MarchingCubesBuffers.cpp
      geometry/cvc-mesher/LBIE/normalspline.cpp
      geometry/cvc-mesher/LBIE/e_face.cpp
      geometry/cvc-mesher/LBIE/pcio.cpp
      geometry/cvc-mesher/LBIE/LBIE_geoframe.cpp
      geometry/cvc-mesher/LBIE/geoframe_adapter.cpp
      geometry/cvc-mesher/LBIE/tetra.cpp
      geometry/cvc-mesher/LBIE/hexa.cpp
      geometry/cvc-mesher/LBIE/LBIE_Mesher.cpp
      #geometry/cvc-mesher/LBIE/test.cpp
      geometry/cvc-mesher/LBIE/octree.cpp
      #geometry/cvc-mesher/Mesher/main.cpp
      geometry/cvc-mesher/Mesher/mesher.cpp
  )
  set_property(SOURCE ${MESHER_SOURCE_FILES} APPEND PROPERTY COMPILE_DEFINITIONS NDEBUG)
  set(SOURCE_FILES
      ${SOURCE_FILES}
      ${MESHER_SOURCE_FILES}
      geometry/cvc-mesher/contour_spectrum_libcontour.cpp # cvc::compute_contour_spectrum_libcontour
  )
endif(CVC_ENABLE_MESHER)

# Signed distance function support
if(CVC_ENABLE_SDF)
  list(APPEND CVC_INCLUDE_DIRS
    geometry/SDF/UsefulMath
    geometry/SDF/GeometryFileTypes
    geometry/SDF/ByteOrder
    geometry/SDF/SignDistanceFunction
    geometry/SDF/Geometry
    geometry/SDF/VolumeFileTypes
    geometry/SDF/SDF
    geometry/SDF/SignDistanceFunction_v2
  )
  set(INCLUDE_FILES
      ${INCLUDE_FILES}
      # geometry/SDF/UsefulMath/AreaVolumes.h
      # geometry/SDF/UsefulMath/Matrix.h
      # geometry/SDF/UsefulMath/TrilinearGrid.h
      # geometry/SDF/UsefulMath/LinearAlgebra.h
      # geometry/SDF/UsefulMath/Vector.h
      # geometry/SDF/UsefulMath/Ray.h
      # geometry/SDF/UsefulMath/Quaternion.h
      # geometry/SDF/UsefulMath/Tuple.h
      # geometry/SDF/GeometryFileTypes/RawnFile.h
      # geometry/SDF/GeometryFileTypes/RawncFile.h
      # geometry/SDF/GeometryFileTypes/MayaOBJFile.h
      # geometry/SDF/GeometryFileTypes/RawcFile.h
      # geometry/SDF/GeometryFileTypes/RawFile.h
      # geometry/SDF/GeometryFileTypes/GeometryFileType.h
      # geometry/SDF/GeometryFileTypes/GeometryLoader.h
      #geometry/SDF/ByteOrder/ByteSwapping.h
      geometry/SDF/SignDistanceFunction/common.h
      geometry/SDF/SignDistanceFunction/sdfLib.h
      geometry/SDF/SignDistanceFunction/head.h
      geometry/SDF/SignDistanceFunction/SDFContext.h
      #geometry/SDF/Geometry/IntQueue.h
      #geometry/SDF/Geometry/GeometrySceneArray.h
      #geometry/SDF/Geometry/Geometry.h
      #geometry/SDF/Geometry/SceneArrayNode.h
      #geometry/SDF/Geometry/MeshDerivatives.h
      #geometry/SDF/Geometry/GeometryScene.h
      #geometry/SDF/VolumeFileTypes/RawVFile.h
      #geometry/SDF/VolumeFileTypes/RawIVFile.h
      #geometry/SDF/VolumeFileTypes/MRCFile.h
      #geometry/SDF/VolumeFileTypes/SimpleVolumeData.h
      #geometry/SDF/VolumeFileTypes/DXFile.h
      #geometry/SDF/VolumeFileTypes/VolumeLoader.h
      #geometry/SDF/VolumeFileTypes/VolumeFileType.h
      # geometry/SDF/SignDistanceFunction_v2/Geom3DParser.h
      # geometry/SDF/SignDistanceFunction_v2/reg3data.h
      # geometry/SDF/SignDistanceFunction_v2/mtxlib.h
      # geometry/SDF/SignDistanceFunction_v2/bufferedio.h
      # geometry/SDF/SignDistanceFunction_v2/geom.h
      # geometry/SDF/SignDistanceFunction_v2/cubes.h
      # geometry/SDF/SignDistanceFunction_v2/diskio.h
      # geometry/SDF/SignDistanceFunction_v2/FaceVertSet3D.h
      # geometry/SDF/SignDistanceFunction_v2/dynarray.h
      # geometry/SDF/SignDistanceFunction_v2/Reg3Parser.h
      # geometry/SDF/SignDistanceFunction_v2/DistanceTransform.h
      # geometry/SDF/SignDistanceFunction_v2/bio.h
      # geometry/SDF/SignDistanceFunction_v2/RawivParser.h
  )
  set(SOURCE_FILES
      ${SOURCE_FILES}
      # geometry/SDF/UsefulMath/TrilinearGrid.cpp
      # geometry/SDF/UsefulMath/Ray.cpp
      # geometry/SDF/UsefulMath/Quaternion.cpp
      # geometry/SDF/UsefulMath/Tuple.cpp
      # geometry/SDF/UsefulMath/Vector.cpp
      # geometry/SDF/UsefulMath/Matrix.cpp
      # geometry/SDF/UsefulMath/AreaVolumes.cpp
      # geometry/SDF/UsefulMath/LinearAlgebra.cpp
      # geometry/SDF/GeometryFileTypes/GeometryFileType.cpp
      # geometry/SDF/GeometryFileTypes/RawnFile.cpp
      # geometry/SDF/GeometryFileTypes/MayaOBJFile.cpp
      # geometry/SDF/GeometryFileTypes/RawcFile.cpp
      # geometry/SDF/GeometryFileTypes/GeometryLoader.cpp
      # geometry/SDF/GeometryFileTypes/RawFile.cpp
      # geometry/SDF/GeometryFileTypes/RawncFile.cpp
      # geometry/SDF/ByteOrder/ByteSwapping.cpp
      # geometry/SDF/SignDistanceFunction/init.cpp  # OLD - uses global sdf, all functions moved to SDFContext
      geometry/SDF/SignDistanceFunction/compute.cpp
      geometry/SDF/SignDistanceFunction/propagate.cpp
      geometry/SDF/SignDistanceFunction/head.cpp
      geometry/SDF/SignDistanceFunction/new_adjust.cpp
      geometry/SDF/SignDistanceFunction/main.cpp
      geometry/SDF/SignDistanceFunction/common.cpp
      geometry/SDF/SignDistanceFunction/octree.cpp
      geometry/SDF/SignDistanceFunction/SDFContext.cpp
      #geometry/SDF/Geometry/GeometryScene.cpp
      #geometry/SDF/Geometry/GeometrySceneArray.cpp
      #geometry/SDF/Geometry/Geometry.cpp
      #geometry/SDF/Geometry/SceneArrayNode.cpp
      #geometry/SDF/Geometry/IntQueue.cpp
      #geometry/SDF/Geometry/MeshDerivatives.cpp
      #geometry/SDF/VolumeFileTypes/VolumeLoader.cpp
      #geometry/SDF/VolumeFileTypes/DXFile.cpp
      #geometry/SDF/VolumeFileTypes/RawIVFile.cpp
      #geometry/SDF/VolumeFileTypes/RawVFile.cpp
      #geometry/SDF/VolumeFileTypes/VolumeFileType.cpp
      #geometry/SDF/VolumeFileTypes/MRCFile.cpp
      #geometry/SDF/VolumeFileTypes/SimpleVolumeData.cpp
      #geometry/SDF/Server.cpp
      #geometry/SDF/geometry/SDF/main.cpp
      geometry/SDF/SignDistanceFunction_v2/Reg3Parser.cpp
      geometry/SDF/SignDistanceFunction_v2/RawivParser.cpp
      geometry/SDF/SignDistanceFunction_v2/Geom3DParser.cpp
      geometry/SDF/SignDistanceFunction_v2/geom.cpp
      geometry/SDF/SignDistanceFunction_v2/FaceVertSet3D.cpp
      geometry/SDF/SignDistanceFunction_v2/DistanceTransform.cpp
      geometry/SDF/SignDistanceFunction_v2/mtxlib.cpp
      geometry/SDF/SignDistanceFunction_v2/bufferedio.cpp
  )
endif(CVC_ENABLE_SDF)

# Optional: Poco HTTP server support (currently disabled)
# find_package(Poco)
# if(Poco_FOUND)
#   add_compile_definitions(CVC_USING_POCO)
#   list(APPEND CVC_INCLUDE_DIRS ${POCO_INCLUDE_DIRS})
#   list(APPEND CVC_LINK_LIBS ${POCO_LIBRARIES})
#   message(STATUS "Poco libs: ${POCO_LIBRARIES}")
# endif()

# Add CUDA source files if enabled
if(CVC_ENABLE_CUDA)
  list(APPEND SOURCE_FILES volume/voxels_kernels.cu nav/drive.cu nav/coef_train.cu nav/material_rollout.cu nav/coef_energy_net.cu nav/material_train.cu volren/raycast.cu)
  message(STATUS "CUDA enabled for libcvc - including voxels_kernels.cu, nav/drive.cu, nav/coef_train.cu, nav/material_rollout.cu, nav/coef_energy_net.cu, nav/material_train.cu, volren/raycast.cu")
  # Volume rendering opts into fast math per source (it has no bit/float-equiv
  # contract); the nav drive + trainer kernels MUST stay precise (float-equivalent
  # to the CPU/torch reference) — no fast-math, no FMA contraction, IEEE div/sqrt.
  set_source_files_properties(volume/voxels_kernels.cu volren/raycast.cu PROPERTIES
    COMPILE_OPTIONS "$<$<CONFIG:Release>:--use_fast_math>")
  set_source_files_properties(nav/drive.cu nav/coef_train.cu nav/material_rollout.cu nav/coef_energy_net.cu nav/material_train.cu PROPERTIES
    COMPILE_OPTIONS "-fmad=false;--prec-div=true;--prec-sqrt=true;--ftz=false")
endif()

# ImageMagick support (for volume_ops image I/O)
#
# Quantum-depth and HDRI flags must match the installed library's build:
# Q8 vs Q16, HDRI on/off. On Linux/macOS we ask pkg-config for the
# canonical cflags, which include the right `MAGICKCORE_QUANTUM_DEPTH`
# and `MAGICKCORE_HDRI_ENABLE` defines. On Windows the cvcpkg imagemagick
# bundle ships the official Q16-HDRI x64 build.
# ── pkg-config hermeticity on Windows ────────────────────────────────────────
# A Windows box with MSYS2 installed has C:\msys64\mingw64\bin on PATH, so
# find_package(PkgConfig) picks up MSYS2's pkg-config.exe, and every
# pkg_check_modules() below then also searches MSYS2's own .pc tree. That is how
# the self-hosted CUDA runner ended up with
#   -IC:\msys64\mingw64\bin\..\include\libpng16   -IC:\msys64\mingw64\bin\..\include
# on the cvc target: MinGW's <stdlib.h>/<corecrt.h> shadowed the MSVC CRT and
# every .cu failed with ~100 errors inside MinGW headers. (The GitHub-hosted
# windows-2022 image has no MSYS2 pkg-config on PATH, which is the only reason
# the ordinary Windows lane was unaffected — not a compiler difference.)
#
# PKG_CONFIG_LIBDIR REPLACES pkg-config's built-in default search path (unlike
# PKG_CONFIG_PATH, which only prepends), so pointing it at the cvcpkg prefixes
# makes the MSYS2 tree unreachable. Windows-only: on Linux/macOS the delegate
# loop below does not even run (stock FindImageMagick supplies the imported
# targets), and pinning the path there could hide a legitimately system-provided
# .pc file.
if(WIN32)
  set(_cvc_pc_dirs "")
  foreach(_pfx IN LISTS CMAKE_PREFIX_PATH)
    file(TO_CMAKE_PATH "${_pfx}" _pfx)
    list(APPEND _cvc_pc_dirs "${_pfx}/lib/pkgconfig" "${_pfx}/share/pkgconfig")
  endforeach()
  if(_cvc_pc_dirs)
    # Native separator: pkg-config on Windows splits PKG_CONFIG_LIBDIR on ';'.
    string(REPLACE ";" "\;" _cvc_pc_libdir "${_cvc_pc_dirs}")
    set(ENV{PKG_CONFIG_LIBDIR} "${_cvc_pc_libdir}")
    message(STATUS "pkg-config pinned to the cvcpkg prefixes: ${_cvc_pc_libdir}")
  endif()
endif()

option(CVC_ENABLE_IMAGEMAGICK "Enable ImageMagick support for image I/O in volume_ops" ON)
if(CVC_ENABLE_IMAGEMAGICK)
  set(CVC_IMAGEMAGICK_QUANTUM_DEPTH 16)
  set(CVC_IMAGEMAGICK_HDRI_ENABLE 0)
  if(NOT WIN32)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(IMAGEMAGICK_PC QUIET Magick++)
      if(IMAGEMAGICK_PC_FOUND)
        # Extract Q-depth / HDRI from -D flags. Drop them from the cflag
        # list afterwards so we add them once via target_compile_definitions
        # below (avoids per-source duplication).
        foreach(_def IN LISTS IMAGEMAGICK_PC_CFLAGS_OTHER)
          if(_def MATCHES "^-DMAGICKCORE_QUANTUM_DEPTH=([0-9]+)$")
            set(CVC_IMAGEMAGICK_QUANTUM_DEPTH "${CMAKE_MATCH_1}")
          elseif(_def MATCHES "^-DMAGICKCORE_HDRI_ENABLE=([0-9]+)$")
            set(CVC_IMAGEMAGICK_HDRI_ENABLE "${CMAKE_MATCH_1}")
          endif()
        endforeach()
      endif()
    endif()
  else()
    set(CVC_IMAGEMAGICK_HDRI_ENABLE 1)  # official Q16-HDRI x64 build
  endif()
  find_package(ImageMagick COMPONENTS Magick++ MagickCore)
  # Windows fallback: the stock FindImageMagick module searches only
  # pkg-config hints and the ImageMagick registry key, both with
  # NO_DEFAULT_PATH, so it never looks in CMAKE_PREFIX_PATH. The cvcpkg
  # imagemagick bundle is innoextracted straight into the prefix (no
  # registry entry, no .pc), so the module misses it and image I/O gets
  # silently disabled on Windows. find_path/find_library DO honor
  # CMAKE_PREFIX_PATH, so search the prefix directly for the staged
  # headers and the canonical import-lib aliases the bundle provides.
  if(NOT ImageMagick_FOUND)
    # The stock FindImageMagick module misses several common bundle layouts:
    #   * Windows: no .pc file / registry entry (cvcpkg-innoextract prefix)
    #   * autotools static builds: libMagick++-7.Q16HDRI.a (the -7.Q16HDRI
    #     suffix), which is the name the ImageMagick 7 autotools build uses
    #     for both linux and wasm cross-compiles.
    # Both cases: find_path/find_library DO honor CMAKE_PREFIX_PATH /
    # CMAKE_FIND_ROOT_PATH, so probe the prefix directly for staged headers
    # and every canonical libMagick++ / libMagickCore name we know about.
    find_path(ImageMagick_INCLUDE_DIR NAMES Magick++.h
              PATH_SUFFIXES ImageMagick ImageMagick-7)
    find_library(ImageMagick_Magickxx_LIBRARY
                 NAMES Magick++ Magick++-7 Magick++-7.Q16HDRI
                       Magick++-Q16HDRI Magick++-6.Q16HDRI CORE_RL_Magick++_)
    find_library(ImageMagick_MagickCore_LIBRARY
                 NAMES MagickCore MagickCore-7 MagickCore-7.Q16HDRI
                       MagickCore-Q16HDRI MagickCore-6.Q16HDRI CORE_RL_MagickCore_)
    if(ImageMagick_INCLUDE_DIR AND ImageMagick_Magickxx_LIBRARY
       AND ImageMagick_MagickCore_LIBRARY)
      set(ImageMagick_FOUND TRUE)
      set(ImageMagick_INCLUDE_DIRS "${ImageMagick_INCLUDE_DIR}")
      set(ImageMagick_LIBRARIES
          "${ImageMagick_Magickxx_LIBRARY};${ImageMagick_MagickCore_LIBRARY}")
      message(STATUS "ImageMagick found via cvcpkg-prefix fallback: "
                     "${ImageMagick_INCLUDE_DIR}")
    endif()
  endif()
  # Without a pkg-config answer (an emcmake configure: the Emscripten toolchain pins
  # PKG_CONFIG_LIBDIR to its own sysroot) the Q16 / HDRI=0 defaults above stand, but
  # the cvcpkg static build is libMagickCore-7.Q16HDRI, and ImageMagick's headers take
  # MAGICKCORE_HDRI_ENABLE from the compile line alone: HDRI=0 compiled cvc against an
  # integer Quantum while the library uses float. The library name carries the ABI
  # (Q<depth>[HDRI]), so read it from there.
  if(ImageMagick_FOUND AND NOT WIN32 AND NOT IMAGEMAGICK_PC_FOUND)
    get_filename_component(_im_core_name "${ImageMagick_MagickCore_LIBRARY}" NAME)
    if(_im_core_name MATCHES "MagickCore-[0-9]+\\.Q([0-9]+)(HDRI)?")
      set(CVC_IMAGEMAGICK_QUANTUM_DEPTH "${CMAKE_MATCH_1}")
      if(CMAKE_MATCH_2)
        set(CVC_IMAGEMAGICK_HDRI_ENABLE 1)
      else()
        set(CVC_IMAGEMAGICK_HDRI_ENABLE 0)
      endif()
    endif()
  endif()
  if(ImageMagick_FOUND)
    message(STATUS "ImageMagick found: ${ImageMagick_INCLUDE_DIRS} "
                   "(Q${CVC_IMAGEMAGICK_QUANTUM_DEPTH}, "
                   "HDRI=${CVC_IMAGEMAGICK_HDRI_ENABLE})")
  else()
    message(STATUS "ImageMagick not found - disabling image I/O in volume_ops")
    set(CVC_ENABLE_IMAGEMAGICK OFF)
  endif()
endif()
# What the configure ended up with, for build scripts that must not ship without it
# (examples/web/build-wasm-demo.sh, the pycvc-gl wasm recipe read it from CMakeCache.txt).
set(CVC_IMAGEMAGICK_ENABLED ${CVC_ENABLE_IMAGEMAGICK} CACHE INTERNAL "libcvc links ImageMagick")

# Assimp support (for native mesh/model import - cvc::model / read_geometry)
option(CVC_ENABLE_ASSIMP "Enable Assimp for native mesh/model import" ON)
if(CVC_ENABLE_ASSIMP)
  find_package(assimp CONFIG)
  if(assimp_FOUND)
    message(STATUS "Assimp found: ${assimp_VERSION}")
    # DEFENSIVE: the cvcpkg assimp bundle's exported target hardcodes an ABSOLUTE
    # build-sandbox zlib path in INTERFACE_LINK_LIBRARIES. The recipe builds
    # assimp with -DASSIMP_BUILD_ZLIB=OFF, and assimp's CMake bakes
    # ${ZLIB_LIBRARIES} (an absolute path from FindZLIB) into the export instead
    # of the relocatable ZLIB::ZLIB target — so the published bundle carries a
    # path like /tmp/cvcpkg-builder/.../lib/libz.so that exists on no consumer,
    # and linking assimp::assimp fails everywhere (locally and in CI). libcvc
    # links zlib itself, so rewrite that stale entry to the relocatable
    # ZLIB::ZLIB target (falling back to a bare -lz). Remove once the assimp
    # recipe exports zlib via an imported target (tracked libcvc-deps follow-up).
    find_package(ZLIB QUIET)
    get_target_property(_cvc_assimp_ill assimp::assimp INTERFACE_LINK_LIBRARIES)
    # The stale zlib entry, in every form a published bundle has used: unix libz.so / libz.a,
    # windows zlib.lib, and windows z.lib (zlib's own CMake names its import library z.lib; an
    # assimp republished on the windows builder baked .../cvcpkg-prefix-assimp-*/lib/z.lib, which
    # neither of the first two patterns matched, so the builder path survived and cvc.dll's link
    # and the CUDA device link both failed on it).
    # Each alternative runs to the end of its list entry, so a $<LINK_ONLY:...> wrapper goes too.
    set(_cvc_stale_zlib "[^;]*(libz|zlib)\\.[^;]*|[^;]*[/\\\\]z\\.lib[^;]*")
    if(_cvc_assimp_ill AND "${_cvc_assimp_ill}" MATCHES "libz\\.|zlib\\.|[/\\\\]z\\.lib|cvcpkg-builder")
      if(TARGET ZLIB::ZLIB)
        string(REGEX REPLACE "${_cvc_stale_zlib}" "ZLIB::ZLIB" _cvc_assimp_ill "${_cvc_assimp_ill}")
      else()
        string(REGEX REPLACE "${_cvc_stale_zlib}" "z" _cvc_assimp_ill "${_cvc_assimp_ill}")
      endif()
      set_target_properties(assimp::assimp PROPERTIES INTERFACE_LINK_LIBRARIES "${_cvc_assimp_ill}")
      message(STATUS "  (rewrote assimp's stale absolute zlib link to a relocatable target)")
    endif()
  else()
    message(STATUS "Assimp not found - disabling native mesh/model import")
    set(CVC_ENABLE_ASSIMP OFF)
  endif()
endif()

# ── FFT provider (for volume_ops filtered back-projection) ──────────
# libcvc is LGPL-2.1. FFTW is GPL-2.0-or-later, so linking it makes libcvc a
# combined work under the GPL and pushes that onto every consumer -- which is
# how transfix/F2Dock ended up shipping a GPL binary even after removing its
# own FFTW dependency. PocketFFT (BSD-3, header-only) is the default; FFTW is
# opt-in and warns.
set(CVC_FFT_PROVIDER "pocketfft" CACHE STRING
    "FFT backend for volume_ops: pocketfft (default, BSD-3) | fftw (GPL) | none")
set_property(CACHE CVC_FFT_PROVIDER PROPERTY STRINGS pocketfft fftw none)
string(TOLOWER "${CVC_FFT_PROVIDER}" _cvc_fft_provider)

if(_cvc_fft_provider STREQUAL "pocketfft")
  find_path(POCKETFFT_INCLUDE_DIR pocketfft_hdronly.h)
  if(POCKETFFT_INCLUDE_DIR)
    message(STATUS "FFT provider: PocketFFT (BSD-3) from ${POCKETFFT_INCLUDE_DIR}")
  else()
    # FATAL, not a silent downgrade to "none". Quietly compiling the feature out
    # is worse than failing: volume_ops_test's apply_filter=true cases still RUN,
    # they just stop exercising a transform, so the suite goes green while
    # testing nothing. A missing dependency should stop the build and say so.
    # Opting out stays available -- it just has to be deliberate.
    message(FATAL_ERROR
      "CVC_FFT_PROVIDER=pocketfft but pocketfft_hdronly.h was not found.\n"
      "  Install the pocketfft package (header-only; it is in the cvcpkg\n"
      "  catalog), point CMAKE_PREFIX_PATH at a prefix that has it, or set\n"
      "  POCKETFFT_INCLUDE_DIR explicitly.\n"
      "  To build deliberately WITHOUT filtered back-projection, configure\n"
      "  with -DCVC_FFT_PROVIDER=none.")
  endif()
elseif(_cvc_fft_provider STREQUAL "fftw")
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(FFTW3 QUIET IMPORTED_TARGET fftw3)
    # pkg_check_modules sets <prefix>_LIBRARIES to bare `-l` names and puts
    # full paths in <prefix>_LINK_LIBRARIES. Prefer the full-path form so
    # the linker doesn't need a separate -L for Homebrew etc.
    if(FFTW3_FOUND AND FFTW3_LINK_LIBRARIES)
      set(FFTW3_LIBRARIES ${FFTW3_LINK_LIBRARIES})
    endif()
  endif()
  if(NOT FFTW3_FOUND)
    find_path(FFTW3_INCLUDE_DIRS fftw3.h)
    find_library(FFTW3_LIBRARIES NAMES fftw3)
    if(FFTW3_INCLUDE_DIRS AND FFTW3_LIBRARIES)
      set(FFTW3_FOUND TRUE)
    endif()
  endif()
  if(FFTW3_FOUND)
    message(WARNING
      "\n"
      "  ============================================================\n"
      "   CVC_FFT_PROVIDER=fftw links FFTW3, which is\n"
      "   GPL-2.0-or-later. The libcvc built here is a COMBINED WORK\n"
      "   COVERED BY THE GNU GPL, not by libcvc's own LGPL-2.1 -- and\n"
      "   that propagates to everything that links it.\n"
      "\n"
      "   Reconfigure with -DCVC_FFT_PROVIDER=pocketfft to stay LGPL.\n"
      "  ============================================================\n")
  else()
    # Same reasoning as the pocketfft branch: asking for a provider and
    # silently getting none is how a test suite ends up asserting nothing.
    message(FATAL_ERROR
      "CVC_FFT_PROVIDER=fftw but FFTW3 was not found.\n"
      "  Install FFTW3 (note it is GPL-2.0-or-later; see the warning this\n"
      "  branch emits when it IS found), or use the default\n"
      "  -DCVC_FFT_PROVIDER=pocketfft.\n"
      "  To build deliberately WITHOUT filtered back-projection, configure\n"
      "  with -DCVC_FFT_PROVIDER=none.")
  endif()
elseif(NOT _cvc_fft_provider STREQUAL "none")
  # A typo in CVC_FFT_PROVIDER used to fall through every branch and leave the
  # variable set to the bogus value: no provider was configured, no definition
  # was emitted, and the build silently behaved as "none" while claiming
  # otherwise. set_property(STRINGS) only populates the cmake-gui dropdown; it
  # validates nothing.
  message(FATAL_ERROR
    "CVC_FFT_PROVIDER='${CVC_FFT_PROVIDER}' is not a known provider.\n"
    "  Valid values: pocketfft (default, BSD-3) | fftw (GPL) | none")
endif()

# Say what was actually selected, unconditionally. The failure this guards
# against is not a wrong value, it is an unexamined one -- "none" scrolling
# past in a 2000-line configure log looks exactly like success.
message(STATUS "libcvc FFT provider: ${_cvc_fft_provider}")
if(_cvc_fft_provider STREQUAL "none")
  message(STATUS
    "  filtered back-projection (volume_ops apply_filter=true) is COMPILED OUT")
endif()

# Kept so existing -DCVC_ENABLE_FFTW=ON callers still select FFTW rather than
# silently getting PocketFFT. Deprecated: use CVC_FFT_PROVIDER.
if(CVC_ENABLE_FFTW AND NOT _cvc_fft_provider STREQUAL "fftw")
  message(WARNING "CVC_ENABLE_FFTW is deprecated; use "
                  "-DCVC_FFT_PROVIDER=fftw. Ignoring it in favour of "
                  "CVC_FFT_PROVIDER=${_cvc_fft_provider}.")
endif()

# State-transport protobuf wire. Three transports share the generated Frame MESSAGES from
# libcvc/proto/state_transport.proto: the gRPC transport (CVC_ENABLE_GRPC) also needs the SERVICE
# stubs; the WebSocket transport (CVC_ENABLE_WS, wasm interop) and the sandbox pipe
# (CVC_SANDBOX_PROCESSES, state_transport_pipe) need only the messages. Generate the messages once —
# the gRPC path emits them alongside the service in one protoc call, the others emit just the
# messages — so enabling several does not double-generate.
#
# The gRPC and WebSocket transports require protobuf. The sandbox pipe only looks for it: a build
# without it leaves ari-sandbox out (a shell then runs sandboxed documents in its own process).
set(_cvc_frame_messages OFF)
if(CVC_ENABLE_GRPC OR CVC_ENABLE_WS)
  find_package(Protobuf CONFIG QUIET)
  if(NOT Protobuf_FOUND)
    find_package(Protobuf REQUIRED)
  endif()
  set(_cvc_frame_messages ON)
elseif(CVC_SANDBOX_PROCESSES AND NOT EMSCRIPTEN)
  find_package(Protobuf CONFIG QUIET)
  if(NOT Protobuf_FOUND)
    find_package(Protobuf QUIET)
  endif()
  if(Protobuf_FOUND AND TARGET protobuf::libprotobuf)
    # Found is not enough: a protobuf built by another compiler (a deps prefix built by a newer
    # MSVC than this one) is found and then fails to link libcvc. Link a program against it the
    # way the generated messages use it (RepeatedField's swap, the text format) before using it.
    include(CheckCXXSourceCompiles)
    unset(CVC_PROTOBUF_LINKS CACHE)
    set(CMAKE_REQUIRED_LIBRARIES protobuf::libprotobuf)
    set(CMAKE_REQUIRED_QUIET ON)
    # In this build's own configuration (try_compile's default is Debug, whose runtime a Release
    # protobuf never links with on MSVC).
    set(_cvc_try_config "${CMAKE_TRY_COMPILE_CONFIGURATION}")
    if(CMAKE_BUILD_TYPE)
      set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
    else()
      set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
    endif()
    check_cxx_source_compiles([[
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/repeated_field.h>
#include <google/protobuf/text_format.h>
#include <string>
int main() {
  google::protobuf::RepeatedField<unsigned> a, b;
  a.Add(1);
  a.Swap(&b);
  google::protobuf::FileDescriptorProto d;
  d.set_name("x");
  std::string s;
  google::protobuf::TextFormat::PrintToString(d, &s);
  return static_cast<int>(s.size() + b.size()) == 0;
}
]] CVC_PROTOBUF_LINKS)
    unset(CMAKE_REQUIRED_LIBRARIES)
    unset(CMAKE_REQUIRED_QUIET)
    set(CMAKE_TRY_COMPILE_CONFIGURATION "${_cvc_try_config}")
    if(NOT CVC_PROTOBUF_LINKS)
      message(STATUS "cvc::ariadne: protobuf ${Protobuf_VERSION} was found (${Protobuf_DIR}) but a "
                     "program does not link against it (another compiler's build?)")
    elseif(TARGET protobuf::protoc)
      set(_cvc_frame_messages ON)
    else()
      find_program(_protoc_path protoc)
      if(_protoc_path)
        set(_cvc_frame_messages ON)
      endif()
    endif()
  endif()
endif()
# ARIADNE_SHELL_SH17.md (SH17b) sandbox processes: the pipe transport is built here, ari-sandbox in
# src/ari-sandbox and their tests in tests/, each only when this is ON. A browser build starts no
# process.
if(_cvc_frame_messages AND CVC_SANDBOX_PROCESSES AND NOT EMSCRIPTEN)
  set(CVC_SANDBOX_PROCESSES_ENABLED ON CACHE INTERNAL "libcvc runs sandboxed documents in processes")
  message(STATUS "cvc::ariadne: sandbox processes ENABLED (ari-sandbox, state_transport_pipe)")
else()
  set(CVC_SANDBOX_PROCESSES_ENABLED OFF CACHE INTERNAL "libcvc runs sandboxed documents in processes")
  if(NOT EMSCRIPTEN)
    message(STATUS "cvc::ariadne: sandbox processes OFF (no protobuf, or CVC_SANDBOX_PROCESSES=OFF): "
                   "sandboxed documents run in the shell's process, badged \"not isolated\"")
  endif()
endif()

if(_cvc_frame_messages)
  # Locate protoc.
  if(TARGET protobuf::protoc)
    set(_protoc_target protobuf::protoc)
  else()
    find_program(_protoc_path protoc REQUIRED)
  endif()
  if(_protoc_target)
    set(_protoc_cmd $<TARGET_FILE:${_protoc_target}>)
  else()
    set(_protoc_cmd "${_protoc_path}")
  endif()

  set(_proto_src "${CMAKE_SOURCE_DIR}/proto/state_transport.proto")
  set(_proto_out_dir "${CMAKE_CURRENT_BINARY_DIR}/proto")
  file(MAKE_DIRECTORY "${_proto_out_dir}")
  set(_proto_pb_cc   "${_proto_out_dir}/state_transport.pb.cc")
  set(_proto_pb_h    "${_proto_out_dir}/state_transport.pb.h")
  set(_proto_grpc_cc "${_proto_out_dir}/state_transport.grpc.pb.cc")
  set(_proto_grpc_h  "${_proto_out_dir}/state_transport.grpc.pb.h")

  if(CVC_ENABLE_GRPC)
    find_package(gRPC CONFIG QUIET)
    if(NOT gRPC_FOUND)
      message(FATAL_ERROR
        "CVC_ENABLE_GRPC=ON but gRPC was not found (its CMake package, gRPCConfig.cmake).\n"
        "  Get it from cvcpkg: cvcpkg install grpc protobuf --prefix <p> --link shared,\n"
        "  then add <p> to CMAKE_PREFIX_PATH (a prefix of its own: grpc's closure carries its\n"
        "  own zlib, openssl and protobuf). Or configure with -DCVC_ENABLE_GRPC=OFF, which\n"
        "  also leaves out arisrv, the conference relay.")
    endif()

    # Locate grpc_cpp_plugin executable.
    if(TARGET gRPC::grpc_cpp_plugin)
      set(_grpc_cpp_plugin_target gRPC::grpc_cpp_plugin)
      get_target_property(_grpc_cpp_plugin_path gRPC::grpc_cpp_plugin
        IMPORTED_LOCATION_RELEASE)
      if(NOT _grpc_cpp_plugin_path)
        get_target_property(_grpc_cpp_plugin_path gRPC::grpc_cpp_plugin
          IMPORTED_LOCATION)
      endif()
    endif()
    if(NOT _grpc_cpp_plugin_path)
      find_program(_grpc_cpp_plugin_path grpc_cpp_plugin)
      if(NOT _grpc_cpp_plugin_path)
        message(FATAL_ERROR "CVC_ENABLE_GRPC: grpc_cpp_plugin not found")
      endif()
    endif()

    # Messages + gRPC service in one protoc call.
    add_custom_command(
      OUTPUT ${_proto_pb_cc} ${_proto_pb_h} ${_proto_grpc_cc} ${_proto_grpc_h}
      COMMAND ${_protoc_cmd}
        --proto_path=${CMAKE_SOURCE_DIR}/proto
        --cpp_out=${_proto_out_dir}
        --grpc_out=${_proto_out_dir}
        --plugin=protoc-gen-grpc=${_grpc_cpp_plugin_path}
        ${_proto_src}
      DEPENDS ${_proto_src}
      COMMENT "Generating protobuf/gRPC C++ stubs for state_transport.proto"
      VERBATIM
    )

    list(APPEND SOURCE_FILES
      state/state_transport_grpc.cpp
      state/state_stream_transport_grpc.cpp
      state/grpc_server_tls.cpp
      ariadne/stream/stream_bridge.cpp
      ariadne/stream/stream_relay.cpp
      ariadne/conference/room_media_intrinsics.cpp
      ${_proto_pb_cc}
      ${_proto_grpc_cc}
    )
  else()
    # The WebSocket transport or the sandbox pipe alone: generate just the message classes (no gRPC
    # plugin).
    add_custom_command(
      OUTPUT ${_proto_pb_cc} ${_proto_pb_h}
      COMMAND ${_protoc_cmd}
        --proto_path=${CMAKE_SOURCE_DIR}/proto
        --cpp_out=${_proto_out_dir}
        ${_proto_src}
      DEPENDS ${_proto_src}
      COMMENT "Generating protobuf C++ message classes for state_transport.proto"
      VERBATIM
    )
    list(APPEND SOURCE_FILES ${_proto_pb_cc})
  endif()

  if(CVC_ENABLE_WS)
    list(APPEND SOURCE_FILES state/state_transport_ws.cpp)
  endif()
  if(CVC_SANDBOX_PROCESSES_ENABLED)
    list(APPEND SOURCE_FILES state/state_transport_pipe.cpp)
    list(APPEND INCLUDE_FILES ../../inc/cvc/state/state_transport_pipe.h)
  endif()
endif()

# cvc::net — the synchronous HTTP client facade (roadmap §13.x). One HttpClient interface
# (inc/cvc/net/http_client.h) with two interchangeable backends selected below at configure time
# (libcurl native / Emscripten fetch wasm). Ariadne's http(s):// URI handler and the §13.9 HTTP cache
# are thin adapters over it, so they work identically on both targets. All three TUs are always
# compiled; the inactive backend #ifdefs to empty, so exactly one make_default_backend() links.
list(APPEND SOURCE_FILES net/http_client.cpp net/http_client_curl.cpp net/http_client_fetch.cpp
  net/net_policy.cpp net/credentials.cpp net/ws_client.cpp net/fast_lane.cpp net/fast_lane_rtc.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/net/fast_lane.h ../../inc/cvc/net/fast_lane_rtc.h)
list(APPEND INCLUDE_FILES ../../inc/cvc/net/http_client.h ../../inc/cvc/net/net_policy.h
  ../../inc/cvc/net/credentials.h ../../inc/cvc/net/ws_client.h)
# OAuth 2.0 / OpenID Connect sign-in (docs/ARIADNE.md §10.5): the protocol pieces, the loopback
# redirect listener (native), the user's browser and a browser page's own URL and sessionStorage,
# and the Ariadne host that runs the flows for documents.
list(APPEND SOURCE_FILES net/json_lite.cpp net/oidc.cpp net/loopback_redirect.cpp net/browser.cpp
  ariadne/oidc_host.cpp)
# Call tokens (cvc/net/call_token.h, docs/roadmap/ARIADNE_CALLS.md §2.1): the EdDSA JWT TX.WTF signs
# for each member of a call, checked by arisrv (--call-keys) and, later, by the members.
list(APPEND SOURCE_FILES net/call_token.cpp)
# Files that hold a user's secrets (the credential and E2EE stores), and end-to-end encrypted DMs
# with the keys in the host (cvc/net/e2ee.h, docs/E2EE.md): always compiled; without libsodium
# (CVC_HAVE_SODIUM, below) every E2EE operation fails saying so.
list(APPEND SOURCE_FILES net/private_file.cpp net/e2ee.cpp ariadne/e2ee_intrinsics.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/net/e2ee.h ../../inc/cvc/ariadne/e2ee_intrinsics.h)
# The connection engine (cvc/net/net_engine.h, docs/roadmap/ARIADNE_NET_ENGINE.md N1, N3): TCP
# and TLS listeners on Boost.Asio I/O threads of its own, framing, groups and one-copy broadcast.
# Always compiled; a browser build has the stubs (it cannot listen). TLS needs libssl (below).
list(APPEND SOURCE_FILES net/net_engine.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/net/net_engine.h)
list(APPEND INCLUDE_FILES ../../inc/cvc/net/oidc.h ../../inc/cvc/net/loopback_redirect.h
  ../../inc/cvc/net/browser.h ../../inc/cvc/ariadne/oidc_host.h ../../inc/cvc/net/call_token.h)

# Ariadne — the context-agnostic UI/scene DSL core (cvc::ariadne). Pure libcvc:
# the retained Widget tree, the Runtime + reconcile boundary, and direct
# cvc::state binding, walking a pluggable Backend. It touches NO VTK/ImGui/GL —
# the ImGui-over-VTK backend lives in cvcGL (src/cvcGL/ariadne). Roadmap §16.1.
list(APPEND SOURCE_FILES ariadne/ariadne.cpp ariadne/loader.cpp ariadne/uri.cpp ariadne/uri_state.cpp ariadne/uri_http.cpp ariadne/uri_http_cache.cpp ariadne/net_intrinsics.cpp ariadne/net_socket_intrinsics.cpp ariadne/net_host.cpp ariadne/principal.cpp ariadne/sandbox.cpp ariadne/files.cpp ariadne/file_picker.cpp ariadne/dialogs.cpp ariadne/media_save.cpp ariadne/data.cpp ariadne/media.cpp ariadne/media_player.cpp ariadne/media_browser.cpp ariadne/stream_intrinsics.cpp ariadne/conference/room_intrinsics.cpp ariadne/conference/room_scene.cpp ariadne/conference/room_entities.cpp ariadne/conference/room_net.cpp ariadne/conference/room_aoi.cpp ariadne/conference/room_aoi_relay.cpp ariadne/conference/room_avatar.cpp ariadne/conference/avatar_panel.cpp ariadne/conference/room_pose_relay.cpp ariadne/conference/room_people.cpp ariadne/conference/room_write_gate.cpp ariadne/conference/room_chat.cpp ariadne/conference/room_rungs.cpp ariadne/conference/voice_monitor.cpp ariadne/conference/room_media.cpp ariadne/conference/room_lane.cpp ariadne/conference/room_calls.cpp ariadne/conference/room_streams.cpp ariadne/conference/relay_session.cpp ariadne/conference/client_registry.cpp ariadne/conference/call_rooms.cpp ariadne/conference/relay_links.cpp ariadne/conference/call_frame.cpp ariadne/conference/call_e2ee.cpp ariadne/conference/audio_tone.cpp ariadne/state_io.cpp ariadne/ftxui_backend.cpp ariadne/term_graphics.cpp ariadne/tvision_backend.cpp ariadne/app_runtime.cpp ariadne/scene_geometry.cpp ariadne/scene_repeat.cpp ariadne/scene_camera.cpp ariadne/scene_animation.cpp ariadne/scene_generated_world.cpp ariadne/real_place_dataset.cpp ariadne/world_model_packages.cpp ariadne/scene_world.cpp ariadne/scene_water.cpp ariadne/scene_boat.cpp ariadne/scene_wind.cpp ariadne/scene_weather.cpp ariadne/world_vehicles.cpp ariadne/scene_swarm.cpp ariadne/world_spawns.cpp ariadne/world_gym.cpp ariadne/world_trace.cpp ariadne/world_people.cpp ariadne/keys.cpp ariadne/controls.cpp ariadne/doc_args.cpp ariadne/host_cli.cpp ariadne/host_signals.cpp ariadne/host_warnings.cpp ariadne/host_test.cpp ariadne/requires.cpp ariadne/grants.cpp ariadne/rich_text.cpp ariadne/script_engine.cpp ariadne/host_info.cpp ariadne/avatar_sim.cpp ariadne/avatar_physics.cpp ariadne/humanoid_pose.cpp ariadne/humanoid_skin.cpp ariadne/holon.cpp ariadne/holon_sync.cpp ariadne/world_worker.cpp ariadne/world_pack.cpp ariadne/vehicle_kinematics.cpp ariadne/vehicle_dynamics.cpp ariadne/pose_stream.cpp ariadne/tf_editor_emit.cpp ariadne/chart_emit.cpp ariadne/chart_draw.cpp ariadne/heatmap_emit.cpp ariadne/heatmap_draw.cpp ariadne/tf_editor_draw.cpp ariadne/canvas_emit.cpp ariadne/settings_emit.cpp ariadne/table_emit.cpp ariadne/tree_emit.cpp)
# A renderer with no cvcGL (an Unreal backend): a viewer's camera from its keys (camera_rig.h) and the
# scene as a retained neutral node tree (scene_mirror.h) that a SceneAdapter of its own keeps.
list(APPEND SOURCE_FILES ariadne/camera_rig.cpp ariadne/scene_mirror.cpp ariadne/mirror_scene_adapter.cpp ariadne/mirror_nodes.cpp)
# §13 scripted input for a document test and a snapshot: its steps and the player (input_script.h).
list(APPEND SOURCE_FILES ariadne/input_script.cpp)
# SH17d-6b procedural nodes' parameter caps for an application in a process of its own
list(APPEND SOURCE_FILES ariadne/scene_caps.cpp)
# ARIADNE_STDIO.md 5.10 (IO-9a) the host side of proc-run: its flags, its verb, its log lines
list(APPEND SOURCE_FILES ariadne/proc_host.cpp)
# A script's command line under cvc exec: its argv and (parse-args ...) (script_args.h)
list(APPEND SOURCE_FILES ariadne/script_args.cpp)
# Document coverage (doc_coverage.h): what a load parsed, the .ari census and its lcov.
list(APPEND SOURCE_FILES ariadne/doc_coverage.cpp)
# ACV-5 its runtime layer's report: shards merged into lcov and a summary (ari coverage report).
list(APPEND SOURCE_FILES ariadne/doc_coverage_report.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/doc_coverage.h)
# ari fmt (fmt.h, docs/CLEW.md): a document's programs written again, or converted to or from clew.
list(APPEND SOURCE_FILES ariadne/fmt.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/fmt.h)
# A document set fetched from a URL, and a runtime's browser page loading one (arigl-web, ari).
list(APPEND SOURCE_FILES ariadne/doc_fetch.cpp ariadne/web_document.cpp)
# A browser page's loading screen while a runtime loads a document (every runtime: no async JS).
list(APPEND SOURCE_FILES ariadne/web_loading.cpp)
# A chart's time x axis (x_time:): its ticks, readouts and ranges (chart_emit.cpp, chart_draw.cpp).
list(APPEND SOURCE_FILES ariadne/chart_time.cpp)
# Documents from links, into the shell: link kinds, pins, the cache per principal and hash, .aria
# archives and their signatures (docs/roadmap/ARIADNE_SHELL.md 4.12, SH13).
list(APPEND SOURCE_FILES ariadne/doc_link.cpp ariadne/aria.cpp)
# The document a relay runs (arisrv --doc) and the namespaces it publishes.
list(APPEND SOURCE_FILES ariadne/server_document.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/server_document.h)
# The relay's wakes for its clients to mirror (ARIADNE_WORLDS.md 18.10, C6).
list(APPEND SOURCE_FILES ariadne/conference/room_wakes.cpp)
# Adaptive quality (OCEAN-AND-WEATHER-ROADMAP.md §10.10, O21): the frame-time loop and its tiers.
list(APPEND SOURCE_FILES ariadne/scene_quality.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/scene_quality.h)
# §5.26 the colours a document gives its widgets (color:, background: { color: }).
list(APPEND SOURCE_FILES ariadne/color_value.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/color_value.h)
# UI themes, the model (docs/roadmap/ARIADNE_THEMES.md, TH1): theme documents read, never run;
# roles, their derivation, the look resolved, contrast, the terminal mappings.
list(APPEND SOURCE_FILES ariadne/ui_theme.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/ui_theme.h)
# The look in the core (ARIADNE_THEMES.md section 4, TH2): appearance: leaves, the theme catalogue,
# the mirror.
list(APPEND SOURCE_FILES ariadne/appearance.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/appearance.h)
# ARIADNE_SHELL.md 4.9 applications' icons: meta.icons, a menu item's icon:, the size drawn.
list(APPEND SOURCE_FILES ariadne/app_icons.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/app_icons.h)
# What the main window shows (ARIADNE_SHELL.md 4.14, main_window:): its leaves and its geometry.
list(APPEND SOURCE_FILES ariadne/main_window.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/main_window.h)
# The main view's frame rate as the main window's fps overlay shows it (ARIADNE_SHELL.md 4.14).
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/frame_rate.h)
# A canvas's geometry layer (docs/roadmap/ARIADNE_CANVAS.md, CV1): the display list in state,
# its shapes' geometry, hit testing and a coverage rasterizer. GL-free.
list(APPEND SOURCE_FILES ariadne/canvas.cpp ariadne/canvas_path.cpp ariadne/canvas_raster.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/canvas.h)
# Tierwall's arena kernel (docs/roadmap/ARIADNE_CANVAS_CV10.md 7.9, BK1): the rules, the step, the
# level generator and the snapshot codec. GL-free, standard library only; on the exact-math list.
list(APPEND SOURCE_FILES ariadne/arena_step.cpp ariadne/arena_levels.cpp ariadne/arena_codec.cpp
                         ariadne/arena_internal.h)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/arena.h)
# Its raster goldens (src/cvc/tests/data/canvas-goldens) hold on every platform within 1 a
# channel: no FMA contraction (clang's default on the aarch64 macOS lanes).
if(NOT MSVC)
  set_source_files_properties(ariadne/canvas.cpp ariadne/canvas_path.cpp ariadne/canvas_raster.cpp
                              PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()
# The arena under a holon (ARIADNE_CANVAS_CV10.md 6.3, BK3a): a room's participants as the kernel's
# inputs and events, and its leaves in the room tree.
list(APPEND SOURCE_FILES ariadne/arena_world.cpp ariadne/conference/room_arena.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/arena_world.h
                          ../../inc/cvc/ariadne/conference/room_arena.h)
# A document's arena, played alone (ARIADNE_CANVAS_CV10.md 6.10, BK3b): its arena: block, a control
# scheme's bindings in state (which cvcGL's walk_controls reads too), the local player's input, the
# game's leaves for the canvas, and the host that runs them.
list(APPEND SOURCE_FILES ariadne/arena_spec.cpp ariadne/control_bindings.cpp
                         ariadne/arena_player.cpp ariadne/arena_picture.cpp
                         ariadne/arena_host.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/arena_spec.h
                          ../../inc/cvc/ariadne/control_bindings.h
                          ../../inc/cvc/ariadne/arena_player.h
                          ../../inc/cvc/ariadne/arena_picture.h
                          ../../inc/cvc/ariadne/arena_host.h)
# A document's settings kept across runs (ARIADNE_SHELL.md 4.13, saved:): the format, the
# owner-only file natively and localStorage in the browser.
list(APPEND SOURCE_FILES ariadne/saved_settings.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/saved_settings.h)
# A sandboxed application's own process and its launcher (ARIADNE_SHELL_SH17.md 4.2, 4.8, SH17a):
# the binary is src/ari-sandbox. A browser build has the stubs (it starts no process).
list(APPEND SOURCE_FILES ariadne/sandbox_process.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_process.h)
# SH17e: the OS sandbox, the shell's side (its token, job and mitigations; its check at Hello).
list(APPEND SOURCE_FILES ariadne/sandbox_confine.cpp ariadne/sandbox_confine.h)
# SH17b: the mount's state across the pipe (the replica, which needs the pipe, and the write gate,
# which does not). Without sandbox processes the replica opens nothing.
list(APPEND SOURCE_FILES ariadne/sandbox_replica.cpp ariadne/mount_write_gate.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_replica.h
     ../../inc/cvc/ariadne/mount_write_gate.h)
# SH17c: the program host, what builds a program's context and environment, in the Runtime and in
# ari-sandbox alike (ARIADNE_SHELL_SH17.md 4.3); a sandbox process's side of its programs, and the
# shell's call gate for their host verbs (4.5). Neither needs the pipe.
list(APPEND SOURCE_FILES ariadne/program_host.cpp ariadne/sandbox_programs.cpp
     ariadne/sandbox_calls.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/program_host.h
     ../../inc/cvc/ariadne/sandbox_programs.h ../../inc/cvc/ariadne/sandbox_calls.h)
# SH17d: buffers a sandbox process and the shell hand each other in chunks (4.6); the pipe's
# chunk requests carry them, but the class does not need the pipe.
list(APPEND SOURCE_FILES ariadne/sandbox_buffers.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_buffers.h)
# SH17d-5: a sandboxed application's rasters, painted in its process and shown in the shell (4.6):
# the process's sender and the shell's relays. Neither needs the pipe.
list(APPEND SOURCE_FILES ariadne/sandbox_rasters.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_rasters.h)
# SH17d: a sandboxed mount's data decoded in its process: the shell's route and the process's
# readers (4.6). Without sandbox processes the route has no process and every decode fails.
list(APPEND SOURCE_FILES ariadne/sandbox_readers.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_readers.h)
# SH17d-7b: a sandboxed application's players, decoded in its process and presented in the shell
# (4.6): the shell's feed and route, and the process's players. Neither needs the pipe.
list(APPEND SOURCE_FILES ariadne/sandbox_players.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_players.h)
# SH17f: moving a running application out (4.14): the snapshot's bytes and the moved pids'
# forwarder. It needs no pipe of its own.
list(APPEND SOURCE_FILES ariadne/sandbox_move.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/sandbox_move.h)
# SH17h: moving a running application to another ari (4.15): the TCP port (native) or the relay's
# streams, and the handshake that proves the sender.
list(APPEND SOURCE_FILES ariadne/ari_move.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/ari_move.h)
# The world's rules (ARIADNE_WORLDS.md WD2): revisioned sections, the world: block, and the four
# rules sections on a room's wire.
list(APPEND SOURCE_FILES ariadne/section.cpp ariadne/world_rules.cpp ariadne/conference/room_rules.cpp)
list(APPEND INCLUDE_FILES ../../inc/cvc/ariadne/section.h ../../inc/cvc/ariadne/world_rules.h
  ../../inc/cvc/ariadne/conference/room_rules.h)
list(APPEND INCLUDE_FILES
  ../../inc/cvc/ariadne/widget.h
  ../../inc/cvc/ariadne/backend.h
  ../../inc/cvc/ariadne/ariadne.h
  ../../inc/cvc/ariadne/avatar_sim.h
  ../../inc/cvc/ariadne/avatar_physics.h
  ../../inc/cvc/ariadne/humanoid_pose.h
  ../../inc/cvc/ariadne/humanoid_skin.h
  ../../inc/cvc/ariadne/holon.h
  ../../inc/cvc/ariadne/vehicle_kinematics.h
  ../../inc/cvc/ariadne/vehicle_drive.h
  ../../inc/cvc/ariadne/vehicle_dynamics.h
  ../../inc/cvc/ariadne/holon_sync.h
  ../../inc/cvc/ariadne/world_worker.h
  ../../inc/cvc/ariadne/world_pack.h
  ../../inc/cvc/ariadne/pose_stream.h
  ../../inc/cvc/ariadne/app_runtime.h
  ../../inc/cvc/ariadne/keys.h
  ../../inc/cvc/ariadne/controls.h
  ../../inc/cvc/ariadne/doc_args.h
  ../../inc/cvc/ariadne/doc_fetch.h
  ../../inc/cvc/ariadne/doc_link.h
  ../../inc/cvc/ariadne/aria.h
  ../../inc/cvc/ariadne/web_document.h
  ../../inc/cvc/ariadne/web_loading.h
  ../../inc/cvc/ariadne/host_cli.h
  ../../inc/cvc/ariadne/host_signals.h
  ../../inc/cvc/ariadne/host_warnings.h
  ../../inc/cvc/ariadne/host_test.h
  ../../inc/cvc/ariadne/input_script.h
  ../../inc/cvc/ariadne/term_event.h
  ../../inc/cvc/ariadne/test_spec.h
  ../../inc/cvc/ariadne/scene_adapter.h
  ../../inc/cvc/ariadne/camera_rig.h
  ../../inc/cvc/ariadne/scene_mirror.h
  ../../inc/cvc/ariadne/mirror_scene_adapter.h
  ../../inc/cvc/ariadne/bind.h
  ../../inc/cvc/ariadne/loader.h
  ../../inc/cvc/ariadne/uri.h
  ../../inc/cvc/ariadne/uri_state.h
  ../../inc/cvc/ariadne/uri_http.h
  ../../inc/cvc/ariadne/uri_http_cache.h
  ../../inc/cvc/ariadne/net_intrinsics.h
  ../../inc/cvc/ariadne/net_host.h
  ../../inc/cvc/ariadne/proc_host.h
  ../../inc/cvc/ariadne/script_args.h
  ../../inc/cvc/ariadne/files.h
  ../../inc/cvc/ariadne/data.h
  ../../inc/cvc/ariadne/real_place_dataset.h
  ../../inc/cvc/ariadne/world_model_packages.h
  ../../inc/cvc/ariadne/media.h
  ../../inc/cvc/ariadne/media_player.h
  ../../inc/cvc/ariadne/media_feed.h
  ../../inc/cvc/ariadne/stream_intrinsics.h
  ../../inc/cvc/ariadne/conference/room_intrinsics.h
  ../../inc/cvc/ariadne/conference/room_media_intrinsics.h
  ../../inc/cvc/ariadne/conference/avatar_panel.h
  ../../inc/cvc/ariadne/conference/room_avatar.h
  ../../inc/cvc/ariadne/conference/room_scene.h
  ../../inc/cvc/ariadne/conference/room_entities.h
  ../../inc/cvc/ariadne/conference/room_net.h
  ../../inc/cvc/ariadne/conference/room_rungs.h
  ../../inc/cvc/ariadne/conference/room_aoi.h
  ../../inc/cvc/ariadne/conference/room_aoi_relay.h
  ../../inc/cvc/ariadne/conference/room_pose_relay.h
  ../../inc/cvc/ariadne/conference/room_lane.h
  ../../inc/cvc/ariadne/conference/room_write_gate.h
  ../../inc/cvc/ariadne/conference/room_chat.h
  ../../inc/cvc/ariadne/state_io.h
  ../../inc/cvc/ariadne/scene.h
  ../../inc/cvc/ariadne/value.h
  ../../inc/cvc/ariadne/ftxui_backend.h
  ../../inc/cvc/ariadne/term_graphics.h
  ../../inc/cvc/ariadne/tvision_backend.h
  ../../inc/cvc/ariadne/requires.h
  ../../inc/cvc/ariadne/grants.h
  ../../inc/cvc/ariadne/script_engine.h
  ../../inc/cvc/ariadne/host_info.h
)

# cvc::ariadne::stream — Layer-(b) real-time in-process frame transport (roadmap
# STATE_BINARY_STREAMING.md Phase 1). Compiled INTO the core cvc library as a
# C++ namespace (like cvc::net / cvc::ariadne), NOT a separate CMake target: a
# standalone target would break the single-export find_package(cvc) contract
# (install(EXPORT cvcTargets NAMESPACE cvc::) exports only cvc::cvc). Zero-copy
# frame_pool + drop-oldest/latest per-subscriber channel + dedicated producer
# thread; borrows cvc::state only for the /streams/<id> descriptor.
list(APPEND SOURCE_FILES ariadne/stream/frame_pool.cpp ariadne/stream/stream_channel.cpp ariadne/stream/stream_registry.cpp ariadne/stream/producer_thread.cpp ariadne/stream/stream.cpp ariadne/stream/stream_codec.cpp ariadne/stream/to_image.cpp ariadne/stream/raster.cpp ariadne/stream/synthetic_source.cpp ariadne/stream/audio_sources.cpp ariadne/stream/stream_view.cpp)
list(APPEND INCLUDE_FILES
  ../../inc/cvc/ariadne/stream/frame.h
  ../../inc/cvc/ariadne/stream/stream_codec.h
  ../../inc/cvc/ariadne/stream/frame_pool.h
  ../../inc/cvc/ariadne/stream/stream_channel.h
  ../../inc/cvc/ariadne/stream/stream_registry.h
  ../../inc/cvc/ariadne/stream/producer_thread.h
  ../../inc/cvc/ariadne/stream/stream.h
  ../../inc/cvc/ariadne/stream/stream_view.h
  ../../inc/cvc/ariadne/stream/stream_bridge.h
  ../../inc/cvc/ariadne/stream/stream_relay.h
  ../../inc/cvc/ariadne/stream/to_image.h
  ../../inc/cvc/ariadne/stream/frame_source.h
  ../../inc/cvc/ariadne/stream/synthetic_source.h
  ../../inc/cvc/ariadne/stream/audio_sources.h
)

# libigl + Eigen (header-only; only libigl's MPL-2.0 core module) behind
# mesh_ops.h / fem.h. Option, find, and switch off when missing (as for Assimp):
# mesh_ops.cpp / fem.cpp always compile and then throw mesh_ops_unavailable.
#
# CMAKE_FIND_PACKAGE_PREFER_CONFIG is required, not cosmetic: CGAL's config
# (found above) prepends its modules dir, whose FindEigen3.cmake cannot parse
# Eigen 5's version, and libigl-config.cmake does find_dependency(Eigen3
# REQUIRED) -- a fatal configure error even under QUIET. No version is asked
# of Eigen3 either: Eigen 5's version file rejects any 3.x request.
if(CVC_ENABLE_LIBIGL)
  set(_cvc_prefer_config "${CMAKE_FIND_PACKAGE_PREFER_CONFIG}")
  set(CMAKE_FIND_PACKAGE_PREFER_CONFIG ON)
  find_package(Eigen3 CONFIG QUIET)
  find_package(libigl CONFIG QUIET)
  set(CMAKE_FIND_PACKAGE_PREFER_CONFIG "${_cvc_prefer_config}")
  if(TARGET Eigen3::Eigen AND TARGET igl::core)
    message(STATUS "libigl ${libigl_VERSION} + Eigen ${Eigen3_VERSION} found - mesh_ops/fem ENABLED")
  else()
    message(STATUS "libigl/Eigen not found - mesh_ops/fem compile to stubs (CVC_ENABLE_LIBIGL OFF)")
    set(CVC_ENABLE_LIBIGL OFF)
  endif()
endif()

# Jolt Physics behind cvc::physics (docs/roadmap/NAV-VEHICLE-PHYSICS-ROADMAP.md).
# Found as a CMake package; without it the facade builds with the null backend
# only, and a world asking for Jolt throws cvc::unsupported_exception.
if(CVC_WITH_JOLT)
  find_package(Jolt CONFIG QUIET)
  if(TARGET Jolt::Jolt)
    message(STATUS "Jolt ${Jolt_VERSION} found - cvc::physics Jolt backend ENABLED")
  else()
    message(STATUS "Jolt not found - cvc::physics has the null backend only (CVC_WITH_JOLT OFF)")
    set(CVC_WITH_JOLT OFF)
  endif()
endif()

# MuJoCo behind cvc::physics::mujoco_robot (docs/MUJOCO.md). Off by default. Asked for, it is
# looked for in the deps prefix only (CMAKE_PREFIX_PATH or mujoco_DIR: cvcpkg's `mujoco`), never
# in the system's paths, and a configure that cannot find it fails: nothing turns the option on
# but a build that wants it. It must be MuJoCo 4: cvcpkg's `mujoco3` (3.17) installs the same
# package name and is refused.
if(CVC_WITH_MUJOCO)
  find_package(mujoco 4.0 CONFIG QUIET NO_SYSTEM_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH
               NO_CMAKE_PACKAGE_REGISTRY NO_CMAKE_SYSTEM_PACKAGE_REGISTRY)
  if(TARGET mujoco::mujoco)
    message(STATUS "MuJoCo ${mujoco_VERSION} found - cvc::physics::mujoco_robot ENABLED")
  else()
    message(FATAL_ERROR "CVC_WITH_MUJOCO is ON, but no MuJoCo 4 package is in the deps prefix "
                        "(cvcpkg install mujoco --prefix <deps>, then CMAKE_PREFIX_PATH=<deps>)")
  endif()
endif()

# The permissive geometry libraries that replace CGAL's GPL packages in the VolumeRover ports
# (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.2), all cvcpkg packages with wasm and
# wasm-mt builds (libcvc vendors no third-party code for them):
#  - reentrant Qhull (Qhull licence) for 3D Delaunay;
#  - Clipper2 (BSL-1.0) for polygon Booleans, offsets and Minkowski sums;
#  - CDT (MPL-2.0; cvcpkg's `cdt`, header-only) for 2D constrained Delaunay;
#  - Shewchuk's predicates (public domain; cvcpkg's `shewchuk-predicates`, header-only).
# A missing package turns its option OFF, and the code that needs it is left out.
#  - Qhull: a shared cvc links the shared libqhull_r, the one cvcpkg's matplotlib links too; a
#    static cvc (wasm, where Qhull is static only) links libqhullstatic_r. Every libqhull_r call
#    keeps its state in the caller's qhT, so it has no process-wide state (§1.3).
#  - Clipper2: static on every platform (its C++ API has no DLL export annotations). Clipper2
#    and Clipper2Z (vertices carrying a z) define the same symbols differently, so only one may
#    be linked; libcvc links Clipper2.
if(CVC_WITH_QHULL)
  find_package(Qhull CONFIG QUIET)
  if(BUILD_SHARED_LIBS AND NOT EMSCRIPTEN AND TARGET Qhull::qhull_r)
    set(CVC_QHULL_TARGET Qhull::qhull_r)
  elseif(TARGET Qhull::qhullstatic_r)
    set(CVC_QHULL_TARGET Qhull::qhullstatic_r)
  elseif(TARGET Qhull::qhull_r)
    set(CVC_QHULL_TARGET Qhull::qhull_r)
  endif()
  if(CVC_QHULL_TARGET)
    message(STATUS "Qhull ${Qhull_VERSION} found - 3D Delaunay via ${CVC_QHULL_TARGET} ENABLED")
  else()
    message(STATUS "Qhull not found - no 3D Delaunay (CVC_WITH_QHULL OFF)")
    set(CVC_WITH_QHULL OFF)
  endif()
endif()
if(CVC_WITH_CLIPPER2)
  find_package(Clipper2 CONFIG QUIET)
  if(TARGET Clipper2::Clipper2)
    set(CVC_CLIPPER2_TARGET Clipper2::Clipper2)
    message(STATUS "Clipper2 ${Clipper2_VERSION} found - polygon Booleans and offsets ENABLED")
  else()
    message(STATUS "Clipper2 not found - no polygon Booleans or offsets (CVC_WITH_CLIPPER2 OFF)")
    set(CVC_WITH_CLIPPER2 OFF)
  endif()
endif()
if(CVC_WITH_CDT)
  find_package(CDT CONFIG QUIET)
  if(TARGET CDT::CDT)
    set(CVC_CDT_TARGET CDT::CDT)
    message(STATUS "CDT ${CDT_VERSION} found - 2D constrained Delaunay ENABLED")
  else()
    message(STATUS "CDT not found - no 2D constrained Delaunay (CVC_WITH_CDT OFF)")
    set(CVC_WITH_CDT OFF)
  endif()
endif()
if(CVC_WITH_SHEWCHUK)
  find_package(ShewchukPredicates CONFIG QUIET)
  if(TARGET Shewchuk::predicates)
    set(CVC_SHEWCHUK_TARGET Shewchuk::predicates)
    message(STATUS "Shewchuk's predicates ${ShewchukPredicates_VERSION} found - exact predicates ENABLED")
  else()
    message(STATUS "Shewchuk's predicates not found - no exact predicates (CVC_WITH_SHEWCHUK OFF)")
    set(CVC_WITH_SHEWCHUK OFF)
  endif()
endif()

# Create the main library
add_library(cvc ${SOURCE_FILES} ${INCLUDE_FILES})
add_library(cvc::cvc ALIAS cvc)

# Shewchuk's expansion sums read one element past an input expansion on their last pass (the
# value is unused), which ASan reports as a stack-buffer-overflow. exact_predicates.cpp is the one
# file that includes <shewchuk/predicates.hpp>, so the ASan builds compile it uninstrumented, as
# the cvcpkg deps are (geometry/exact_predicates.h).
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=[^ ]*address")
  set_source_files_properties(geometry/exact_predicates.cpp PROPERTIES
    COMPILE_OPTIONS "-fno-sanitize=address")
endif()

# Packages behind cvc's PRIVATE imported-target links. A STATIC cvc exports those
# links as $<LINK_ONLY:yaml-cpp::yaml-cpp> etc., so cvcConfig.cmake.in has to
# find_dependency() each of them for the consumer; a SHARED cvc absorbs them and
# the list is dropped before the config is generated. Append the package name
# wherever such a link is added below.
set(CVC_PRIVATE_LINK_PACKAGES "")

# taocpp/PEGTL 3.x (header-only, MIT): the grammar engine for the state_exec
# s-expression reader. Its rules go in the private
# src/cvc/state/state_exec/grammar.h, so PEGTL is needed only to compile cvc.
# Linked as $<BUILD_INTERFACE:...>, it adds an include path to cvc's own build
# and nothing to the exported target, SHARED or STATIC: it is not in
# CVC_PRIVATE_LINK_PACKAGES, and consumers never need PEGTL. "3.2" also refuses
# PEGTL 4 (its version file is SameMajorVersion), whose API differs.
find_package(pegtl 3.2 CONFIG REQUIRED)
target_link_libraries(cvc PRIVATE $<BUILD_INTERFACE:taocpp::pegtl>)
# That only holds while no installed header includes PEGTL, so check it here.
file(GLOB_RECURSE _cvc_installed_headers "${PROJECT_SOURCE_DIR}/inc/*")
foreach(_cvc_h IN LISTS _cvc_installed_headers)
  file(STRINGS "${_cvc_h}" _cvc_pegtl_include REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]tao/pegtl")
  if(_cvc_pegtl_include)
    message(FATAL_ERROR
      "${_cvc_h} includes PEGTL, but inc/ is installed and PEGTL is a build-only "
      "dependency of libcvc. Keep PEGTL in private headers under src/ "
      "(src/cvc/state/state_exec/grammar.h).")
  endif()
endforeach()

# Ariadne .ari YAML loader — OPTIONAL. yaml-cpp is a light, header+lib dependency;
# when present, ariadne/loader.cpp compiles the real parser (CVC_ARIADNE_HAVE_YAML);
# when absent, it compiles a stub (load_* return an error) so libcvc still builds.
find_package(yaml-cpp CONFIG QUIET)
if(TARGET yaml-cpp::yaml-cpp OR TARGET yaml-cpp)
  if(TARGET yaml-cpp::yaml-cpp)
    set(_cvc_yamlcpp yaml-cpp::yaml-cpp)
  else()
    set(_cvc_yamlcpp yaml-cpp) # older yaml-cpp exports a bare target
  endif()
  target_compile_definitions(cvc PRIVATE CVC_ARIADNE_HAVE_YAML)
  target_link_libraries(cvc PRIVATE ${_cvc_yamlcpp})
  list(APPEND CVC_PRIVATE_LINK_PACKAGES yaml-cpp)
  message(STATUS "Ariadne: .ari YAML loader ENABLED (yaml-cpp)")
else()
  message(STATUS "Ariadne: yaml-cpp not found - .ari loader compiles to a stub")
endif()

# Ariadne reusable .ari COMPONENT LIBRARY (roadmap §16.1b) — a directory of DECLARATIVE .ari UI
# components (stage_lighting, scene_controls, …) that documents import via the location-independent
# cvc:// scheme (import: cvc://components/foo.ari). Install it as data alongside libcvc, and compile
# the install datadir into the resolver so register_cvc_uri_handler() finds it with no env var.
# COMPONENT libcvc like the library itself, so the release tarballs (cpack's libcvc component)
# carry it as well as the cvcpkg bundles (package.files: share/libcvc/ariadne/).
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/ariadne/components
        DESTINATION ${CMAKE_INSTALL_DATADIR}/libcvc/ariadne
        COMPONENT libcvc
        FILES_MATCHING PATTERN "*.ari")
# The host-verb stubs a document's tests import (cvc://testing/stubs.ari, room.ari; docs/ARIADNE.md
# §13): installed, so another repository's tests run them on the released hosts. Test-only: a
# document that is not under test skips the import.
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/ariadne/testing
        DESTINATION ${CMAKE_INSTALL_DATADIR}/libcvc/ariadne
        COMPONENT libcvc
        FILES_MATCHING PATTERN "*.ari")
# The stock worlds beside them (cvc://worlds/default.ari, large.ari): what arisrv seeds a room
# with (ARIADNE_WORLDS.md WD1); and traffic.ari, a server world with vehicles (arisrv --doc).
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/ariadne/worlds
        DESTINATION ${CMAKE_INSTALL_DATADIR}/libcvc/ariadne
        COMPONENT libcvc
        FILES_MATCHING PATTERN "*.ari")
# The built-in UI themes (cvc://themes/default.ari, high_contrast.ari, slate.ari, sand.ari;
# docs/roadmap/ARIADNE_THEMES.md 7.1).
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/ariadne/themes
        DESTINATION ${CMAKE_INSTALL_DATADIR}/libcvc/ariadne
        COMPONENT libcvc
        FILES_MATCHING PATTERN "*.ari")
target_compile_definitions(
  cvc PRIVATE CVC_ARIADNE_DATA_DIR="${CMAKE_INSTALL_FULL_DATADIR}/libcvc/ariadne")
# The .ari schema (docs/ARIADNE.md §14): compiled into the library (ari_schema_json(), what the
# loader and `ari validate` check against), and installed beside the components for editors and
# other tools (share/libcvc/ariadne/schema/ari.v1.schema.json).
set(CVC_ARI_SCHEMA_FILE ${CMAKE_CURRENT_SOURCE_DIR}/ariadne/schema/ari.v1.schema.json)
set(_cvc_ari_schema_cpp ${CMAKE_CURRENT_BINARY_DIR}/ariadne/ari_schema_text.cpp)
add_custom_command(
  OUTPUT ${_cvc_ari_schema_cpp}
  COMMAND ${CMAKE_COMMAND} -DINPUT=${CVC_ARI_SCHEMA_FILE} -DOUTPUT=${_cvc_ari_schema_cpp}
          -DNAMESPACE=cvc::ariadne::detail -DSYMBOL=ari_schema_text
          -P ${PROJECT_SOURCE_DIR}/CMake/CvcEmbedText.cmake
  DEPENDS ${CVC_ARI_SCHEMA_FILE} ${PROJECT_SOURCE_DIR}/CMake/CvcEmbedText.cmake
  COMMENT "Embedding the .ari schema"
  VERBATIM)
target_sources(cvc PRIVATE ${_cvc_ari_schema_cpp})
install(FILES ${CVC_ARI_SCHEMA_FILE}
        DESTINATION ${CMAKE_INSTALL_DATADIR}/libcvc/ariadne/schema
        COMPONENT libcvc)

# libcvc's world families (docs/roadmap/NAV_RUN_COLLECTIONS.md section 6.1, WF1): every
# world/families/*.family.json compiled into the library byte for byte and found by name
# (world_family_named, "cvc:<name>"), never searched for on disk, so every host (native, wasm,
# pycvc) has the same bytes (WORLD_IDENTITY.md F4). world_family_test pins each name to its id.
file(GLOB CVC_WORLD_FAMILY_FILES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/world/families/*.family.json)
set(_cvc_world_families_cpp ${CMAKE_CURRENT_BINARY_DIR}/world/world_families_text.cpp)
add_custom_command(
  OUTPUT ${_cvc_world_families_cpp}
  COMMAND ${CMAKE_COMMAND} -DDIR=${CMAKE_CURRENT_SOURCE_DIR}/world/families
          -DOUTPUT=${_cvc_world_families_cpp} -P ${PROJECT_SOURCE_DIR}/CMake/CvcEmbedFamilies.cmake
  DEPENDS ${CVC_WORLD_FAMILY_FILES} ${PROJECT_SOURCE_DIR}/CMake/CvcEmbedFamilies.cmake
  COMMENT "Embedding the world families"
  VERBATIM)
target_sources(cvc PRIVATE ${_cvc_world_families_cpp})

# cvc::net HTTP backend selection (roadmap §13.x). Pick the transport for cvc::net at configure time:
# Emscripten fetch on wasm, libcurl on native. CVC_ARIADNE_HAVE_HTTP stays defined whenever a real
# backend exists, so ariadne/uri_http.cpp's (now thin) adapter registers the http(s):// scheme; with
# no backend it is left unresolved (register_http_uri_handler() no-ops), exactly as the old
# libcurl-less stub did. The handler is opt-in either way — a host must call it — so libcvc never
# touches the network on its own.
if(EMSCRIPTEN)
  target_compile_definitions(cvc PRIVATE CVC_NET_HAVE_FETCH CVC_ARIADNE_HAVE_HTTP)
  # The fetch backend's blocking send() spins on emscripten_sleep under JSPI, so a wasm
  # EXECUTABLE that links it must add -sFETCH=1 and EITHER -sJSPI (main thread, the demo gallery)
  # OR -pthread (off the main thread). Link flags do not propagate out of this static archive; the
  # executable sets them (see examples/CMakeLists.txt).
  # The WebSocket client (net/ws_client.cpp) uses the browser's WebSocket through Emscripten's
  # library; unlike the fetch flags this one rides along to every executable that links cvc.
  target_link_options(cvc INTERFACE "-lwebsocket.js")
  message(STATUS "cvc::net: Emscripten-fetch HTTP backend ENABLED "
                 "(link exes with -sFETCH=1 + -sJSPI or -pthread)")
else()
  find_package(CURL QUIET)
  if(TARGET CURL::libcurl OR CURL_FOUND)
    target_compile_definitions(cvc PRIVATE CVC_NET_HAVE_CURL CVC_ARIADNE_HAVE_HTTP)
    if(TARGET CURL::libcurl)
      target_link_libraries(cvc PRIVATE CURL::libcurl)
      list(APPEND CVC_PRIVATE_LINK_PACKAGES CURL)
    else()
      target_include_directories(cvc PRIVATE ${CURL_INCLUDE_DIRS})
      target_link_libraries(cvc PRIVATE ${CURL_LIBRARIES})
    endif()
    message(STATUS "cvc::net: libcurl HTTP backend ENABLED")
    # The macOS SDK's libcurl has libcurl's WebSocket API but not the protocol (Apple builds it
    # without WebSockets), so with it cvc::net's WebSocket client (net/ws_client.cpp) has no
    # transport and Ariadne gets no ws-* verbs. The libcvc recipe declares cvcpkg's curl, which
    # has them, for macOS too; FindCURL falls back to the SDK's when the prefix has none.
    if(APPLE)
      set(_cvc_curl_lib "${CURL_LIBRARIES}")
      if(TARGET CURL::libcurl)
        get_target_property(_cvc_curl_loc CURL::libcurl LOCATION)
        if(_cvc_curl_loc)
          set(_cvc_curl_lib "${_cvc_curl_loc}")
        endif()
      endif()
      if(_cvc_curl_lib MATCHES "^/usr/lib/|\\.sdk/")
        message(WARNING "cvc::net: ${_cvc_curl_lib} is the macOS SDK's libcurl, built without "
                        "WebSockets: no WebSocket client and no ws-* verbs. Put cvcpkg's curl in "
                        "CMAKE_PREFIX_PATH (cvcpkg install curl).")
      else()
        message(STATUS "cvc::net: libcurl WebSocket client ENABLED (${_cvc_curl_lib})")
      endif()
    endif()
  else()
    message(STATUS "cvc::net: no HTTP backend (libcurl not found) - http(s):// compiles to a stub")
  endif()
endif()

# The fast lane (CVC_ENABLE_RTC): libdatachannel natively; in a browser datachannel-wasm, whose
# target also hands emcc the two JS libraries that implement it over RTCPeerConnection.
if(CVC_ENABLE_RTC)
  if(EMSCRIPTEN)
    find_package(datachannel-wasm CONFIG REQUIRED)
    # PUBLIC: the target's link options (the two --js-library files) must reach the final emcc
    # link of whatever links the static cvc; a PRIVATE (LINK_ONLY) dependency's do not.
    target_link_libraries(cvc PUBLIC datachannel-wasm::datachannel-wasm)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES datachannel-wasm)
  else()
    find_package(LibDataChannel CONFIG REQUIRED)
    target_link_libraries(cvc PRIVATE LibDataChannel::LibDataChannel)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES LibDataChannel)
  endif()
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_RTC)
  message(STATUS "cvc::net: WebRTC fast lane ENABLED")
endif()

# cvc::process::run (core/process.cpp, ARIADNE_STDIO.md 6.5.1): pipe2 makes a pipe close-on-exec at
# once where there is one (Linux, the BSDs, Haiku from R1/beta6); closefrom closes a child's
# descriptors where there is one (the BSDs). Haiku's closefrom is libbsd's alone, which libcvc does
# not link, so it is not looked for there.
if(UNIX AND NOT EMSCRIPTEN)
  include(CheckCXXSymbolExists)
  check_cxx_symbol_exists(pipe2 "unistd.h;fcntl.h" CVC_HAVE_PIPE2)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Haiku")
    check_cxx_symbol_exists(closefrom "unistd.h" CVC_HAVE_CLOSEFROM)
  endif()
  if(CVC_HAVE_PIPE2)
    target_compile_definitions(cvc PRIVATE CVC_HAVE_PIPE2)
  endif()
  if(CVC_HAVE_CLOSEFROM)
    target_compile_definitions(cvc PRIVATE CVC_HAVE_CLOSEFROM)
  endif()
endif()

# Device keys (state_device_key.h): a device proves its id with an Ed25519 key the relay pins on
# first use. OPTIONAL: built on OpenSSL's libcrypto (cvcpkg's openssl bundle, wasm included); without
# it no proof is made or verified and every device is unverified.
find_package(OpenSSL QUIET COMPONENTS Crypto)
if(TARGET OpenSSL::Crypto)
  target_compile_definitions(cvc PRIVATE CVC_HAVE_DEVICE_KEYS)
  target_link_libraries(cvc PRIVATE OpenSSL::Crypto)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES OpenSSL)
  message(STATUS "cvc::state: device keys ENABLED (OpenSSL ${OPENSSL_VERSION})")
else()
  message(STATUS "cvc::state: no device keys (OpenSSL not found) - every device is unverified")
endif()

# TLS in the connection engine (cvc/net/net_engine.h, ARIADNE_NET_ENGINE.md N3): listener
# certificates through OpenSSL's libssl (Boost.Asio's ssl::context to load them). OPTIONAL and
# native only: without it net_engine::tls_available() is false and a TLS listener fails to listen.
if(NOT EMSCRIPTEN)
  find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
endif()
if(NOT EMSCRIPTEN AND TARGET OpenSSL::SSL)
  set_property(SOURCE net/net_engine.cpp APPEND PROPERTY COMPILE_DEFINITIONS CVC_NET_HAVE_TLS=1)
  set_property(GLOBAL PROPERTY CVC_NET_HAVE_TLS ON) # net_engine_test's TLS cases
  # state_tls_identity (arisrv's --tls-cert reload) loads a new pair into an SSL_CTX, as gRPC
  # will, before it is taken.
  set_property(SOURCE state/state_tls_identity.cpp APPEND PROPERTY COMPILE_DEFINITIONS
                                                                   CVC_TLS_IDENTITY_SSL=1)
  target_link_libraries(cvc PRIVATE OpenSSL::SSL)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES OpenSSL)
  message(STATUS "cvc::net: connection engine TLS ENABLED (OpenSSL ${OPENSSL_VERSION})")
else()
  message(STATUS "cvc::net: connection engine without TLS (no OpenSSL libssl)")
endif()

# Per-viewer video rungs (media_rungs.h): a relay re-encodes a camera's MJPEG smaller for a viewer
# whose link needs it. OPTIONAL: libjpeg-turbo's TurboJPEG (cvcGL's codec uses it too); without it
# the smaller rungs send frames as is and only the thumbnail rate and "off" apply. Shared/native
# prefixes export libjpeg-turbo::turbojpeg, static-only ones (the wasm closure) turbojpeg-static.
find_package(libjpeg-turbo CONFIG QUIET)
set(_cvc_core_turbojpeg "")
if(TARGET libjpeg-turbo::turbojpeg)
  set(_cvc_core_turbojpeg libjpeg-turbo::turbojpeg)
elseif(TARGET libjpeg-turbo::turbojpeg-static)
  set(_cvc_core_turbojpeg libjpeg-turbo::turbojpeg-static)
endif()
if(_cvc_core_turbojpeg)
  target_link_libraries(cvc PRIVATE ${_cvc_core_turbojpeg})
  target_compile_definitions(cvc PRIVATE CVC_HAVE_TURBOJPEG=1)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES libjpeg-turbo)
  message(STATUS "cvc::media: video rungs transcode with ${_cvc_core_turbojpeg}")
else()
  message(STATUS "cvc::media: no libjpeg-turbo - video rungs only drop frames, never re-encode")
endif()

# WebP decoding from memory (image_decode.h: Ariadne's image: widget takes a URL). OPTIONAL: libwebp
# (cvcpkg `libwebp`, BSD-3-Clause, already a libcvc dependency through libtiff and ImageMagick); the
# decoder-only library where the prefix exports it, plus libwebpdemux for an animated WebP's first
# frame. Without it a WebP decodes through ImageMagick where the build has that, else it is refused.
find_package(WebP CONFIG QUIET)
set(_cvc_webp "")
if(TARGET WebP::webpdecoder)
  set(_cvc_webp WebP::webpdecoder)
elseif(TARGET WebP::webp)
  set(_cvc_webp WebP::webp)
endif()
if(_cvc_webp)
  target_link_libraries(cvc PRIVATE ${_cvc_webp})
  target_compile_definitions(cvc PRIVATE CVC_HAVE_WEBP=1)
  if(TARGET WebP::webpdemux)
    target_link_libraries(cvc PRIVATE WebP::webpdemux)
    target_compile_definitions(cvc PRIVATE CVC_HAVE_WEBP_DEMUX=1)
  endif()
  list(APPEND CVC_PRIVATE_LINK_PACKAGES WebP)
  message(STATUS "cvc::image: WebP decoding with ${_cvc_webp}")
else()
  message(STATUS "cvc::image: no libwebp - WebP decodes only through ImageMagick, if at all")
endif()

# Opus mics (media_opus.h): a sender encodes its mic in Opus, and a relay decodes it to f32 for the
# viewers that cannot. OPTIONAL: libopus (cvcpkg `libopus`, BSD-3-Clause); without it every mic
# stays f32. Found by header and library, since cvcpkg's autotools-built bundles ship no CMake
# config, and linked through a synthesised imported target, as zstd is (below): a PRIVATE
# absolute-path link would leak into a static cvc's export, and cvcConfig.cmake recreates the
# target for a static consumer. On Windows the MinGW-built import library is opus.lib (libopus
# cvc.8) or, in older bundles, libopus.dll.a; MSVC's link reads either.
find_path(CVC_OPUS_INCLUDE_DIR NAMES opus/opus.h)
if(MSVC)
  # The import library only: CMake's MSVC search would also take libopus.a for `opus`, and that
  # MinGW-compiled archive calls ___chkstk_ms, which no MSVC link resolves.
  find_library(CVC_OPUS_LIBRARY NAMES opus.lib libopus.dll.a NAMES_PER_DIR)
else()
  find_library(CVC_OPUS_LIBRARY NAMES opus)
endif()
set(CVC_HAVE_OPUS OFF)
if(CVC_OPUS_INCLUDE_DIR AND CVC_OPUS_LIBRARY)
  set(CVC_HAVE_OPUS ON)
  if(NOT TARGET CvcOpus::opus)
    add_library(CvcOpus::opus INTERFACE IMPORTED)
    set_target_properties(CvcOpus::opus PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${CVC_OPUS_INCLUDE_DIR}"
      INTERFACE_LINK_LIBRARIES "${CVC_OPUS_LIBRARY}")
  endif()
  target_link_libraries(cvc PRIVATE CvcOpus::opus)
  target_compile_definitions(cvc PRIVATE CVC_HAVE_OPUS=1)
  message(STATUS "cvc::media: Opus mics with ${CVC_OPUS_LIBRARY}")
else()
  message(STATUS "cvc::media: no libopus - mics stay f32")
endif()

# End-to-end encrypted DMs (cvc/net/e2ee.h): TX.WTF's X3DH + Double Ratchet. OPTIONAL: libsodium
# (cvcpkg `libsodium`, ISC). Its bundle ships a CMake package, sodium::sodium (with SODIUM_STATIC
# on a static library, which the headers need on Windows); a system libsodium with only a
# pkg-config file is found by header and library instead, as libopus is. Without it, the e2ee-*
# verbs are absent and e2ee_available() is false.
find_package(sodium CONFIG QUIET)
set(CVC_HAVE_SODIUM OFF)
if(TARGET sodium::sodium)
  set(CVC_HAVE_SODIUM ON)
  target_link_libraries(cvc PRIVATE sodium::sodium)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES sodium)
  message(STATUS "cvc::net: E2EE with libsodium (sodium::sodium ${sodium_VERSION})")
else()
  find_path(CVC_SODIUM_INCLUDE_DIR NAMES sodium.h)
  find_library(CVC_SODIUM_LIBRARY NAMES sodium libsodium)
  if(CVC_SODIUM_INCLUDE_DIR AND CVC_SODIUM_LIBRARY)
    set(CVC_HAVE_SODIUM ON)
    if(NOT TARGET CvcSodium::sodium)
      add_library(CvcSodium::sodium INTERFACE IMPORTED)
      set_target_properties(CvcSodium::sodium PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${CVC_SODIUM_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${CVC_SODIUM_LIBRARY}")
    endif()
    target_link_libraries(cvc PRIVATE CvcSodium::sodium)
    message(STATUS "cvc::net: E2EE with ${CVC_SODIUM_LIBRARY}")
  else()
    message(STATUS "cvc::net: no libsodium - no E2EE (the e2ee-* verbs are absent)")
  endif()
endif()
if(CVC_HAVE_SODIUM)
  target_compile_definitions(cvc PRIVATE CVC_HAVE_SODIUM=1)
endif()

# Ariadne FTXUI terminal backend — OPTIONAL (roadmap §16.4). When FTXUI is
# present, ariadne/ftxui_backend.cpp compiles the real pure-terminal backend
# (CVC_ARIADNE_FTXUI) and links the three FTXUI libs; when absent it is an inert
# stub (FtxuiBackend::available() == false), so libcvc still builds. FTXUI is a
# terminal library — it pulls in NO VTK/GL/ImGui, so the core stays graphics-free.
find_package(ftxui CONFIG QUIET)
if(TARGET ftxui::component)
  # FTXUI's MSVC export puts /utf-8 in each target's INTERFACE_COMPILE_OPTIONS. cvc inherits it for
  # every source, its CUDA ones too, and nvcc reads a bare /utf-8 as a second input file ("A single
  # input file is required for a non-link phase"). Scope FTXUI's options to C++, like -openmp:llvm
  # below.
  foreach(_ftxui_target ftxui::screen ftxui::dom ftxui::component)
    get_target_property(_ftxui_opts ${_ftxui_target} INTERFACE_COMPILE_OPTIONS)
    if(_ftxui_opts)
      list(TRANSFORM _ftxui_opts PREPEND "$<$<COMPILE_LANGUAGE:CXX>:")
      list(TRANSFORM _ftxui_opts APPEND ">")
      set_property(TARGET ${_ftxui_target} PROPERTY INTERFACE_COMPILE_OPTIONS ${_ftxui_opts})
    endif()
  endforeach()
  target_compile_definitions(cvc PRIVATE CVC_ARIADNE_FTXUI)
  target_link_libraries(cvc PRIVATE ftxui::component ftxui::dom ftxui::screen)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES ftxui)
  message(STATUS "Ariadne: FTXUI terminal backend ENABLED (ftxui)")
else()
  message(STATUS "Ariadne: FTXUI not found - terminal backend compiles to a stub")
endif()

# Ariadne tvision terminal backend — OPTIONAL (roadmap §16.5 row 5), behind CVC_ARIADNE_TVISION:
# the feature flag the roadmap keeps for tvision's Borland-derived licensing. tvision draws the
# native desktop (movable windows, menus, status line) and the FTXUI backend lays the windows'
# contents out, so it needs FTXUI too. tvision ships as a static, position-independent archive
# (cvcpkg `tvision`; on Unix with `ncurses` for ncursesw + the terminfo database, on Windows over
# the Win32 console with no ncurses), so it is found by path and linked into libcvc privately, as
# BUILD-only so no absolute path reaches the exported targets. Shared builds only: a static libcvc
# would have to export the archive.
option(CVC_ARIADNE_TVISION "Build the Ariadne tvision backend when tvision is found" ON)
set(CVC_ARIADNE_TVISION_ENABLED OFF CACHE INTERNAL "libcvc has the tvision backend (src/ari reads it)")
if(CVC_ARIADNE_TVISION AND TARGET ftxui::component AND EMSCRIPTEN)
  # The browser build: cvcpkg's wasm tvision carries a browser console (stdin/stdout to a page's
  # xterm.js, no ncurses), which internal/browsercon.h marks; an unpatched tvision cannot run
  # there. Static like everything on wasm, so it goes through its CMake config and
  # CVC_PRIVATE_LINK_PACKAGES, and a consumer of the static cvc finds it the same way.
  find_package(tvision CONFIG QUIET)
  if(TARGET tvision::tvision)
    get_target_property(_cvc_tvision_inc tvision::tvision INTERFACE_INCLUDE_DIRECTORIES)
  endif()
  set(_cvc_tvision_browser OFF)
  foreach(_inc IN LISTS _cvc_tvision_inc)
    if(EXISTS "${_inc}/tvision/internal/browsercon.h")
      set(_cvc_tvision_browser ON)
    endif()
  endforeach()
  if(_cvc_tvision_browser)
    target_compile_definitions(cvc PRIVATE CVC_ARIADNE_TVISION)
    target_link_libraries(cvc PRIVATE tvision::tvision)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES tvision)
    set(CVC_ARIADNE_TVISION_ENABLED ON CACHE INTERNAL "libcvc has the tvision backend (src/ari reads it)")
    message(STATUS "Ariadne: tvision terminal backend ENABLED (browser console)")
  else()
    message(STATUS "Ariadne: no tvision with a browser console - tvision backend compiles to a stub")
  endif()
elseif(CVC_ARIADNE_TVISION AND TARGET ftxui::component AND BUILD_SHARED_LIBS)
  find_path(CVC_TVISION_INCLUDE_DIR tvision/tv.h)
  find_library(CVC_TVISION_LIBRARY tvision)
  set(_cvc_tvision_libs ${CVC_TVISION_LIBRARY})
  if(NOT WIN32)
    find_library(CVC_NCURSESW_LIBRARY ncursesw)
    list(APPEND _cvc_tvision_libs ${CVC_NCURSESW_LIBRARY})
  endif()
  if(CVC_TVISION_INCLUDE_DIR AND CVC_TVISION_LIBRARY AND (WIN32 OR CVC_NCURSESW_LIBRARY))
    target_compile_definitions(cvc PRIVATE CVC_ARIADNE_TVISION)
    target_include_directories(cvc PRIVATE $<BUILD_INTERFACE:${CVC_TVISION_INCLUDE_DIR}>)
    foreach(_lib IN LISTS _cvc_tvision_libs)
      target_link_libraries(cvc PRIVATE $<BUILD_INTERFACE:${_lib}>)
    endforeach()
    if(MSVC)
      # tvision's own CMake config makes these PUBLIC; found by path, they must be restated for the
      # one file that includes its headers. Without /Zc:__cplusplus MSVC reports 199711L, and
      # tvision/ttypes.h then #defines constexpr, noexcept and thread_local away. (Its _CRT_*
      # definitions are already global under MSVC, see the top-level CMakeLists.txt.)
      set_property(
        SOURCE ariadne/tvision_backend.cpp
        APPEND
        PROPERTY COMPILE_OPTIONS /permissive- /Zc:__cplusplus /Zc:externConstexpr /Zc:inline)
    endif()
    set(CVC_ARIADNE_TVISION_ENABLED ON CACHE INTERNAL "libcvc has the tvision backend (src/ari reads it)")
    message(STATUS "Ariadne: tvision terminal backend ENABLED (${CVC_TVISION_LIBRARY})")
  else()
    message(STATUS "Ariadne: tvision not found - tvision backend compiles to a stub")
  endif()
endif()

# Ariadne .ari Layer-2 JSON-Schema validation — OPTIONAL (roadmap §15). When the
# json-schema-validator (over nlohmann-json) is present, the loader validates each
# document against the .ari schema and reports violations as warnings
# (CVC_ARIADNE_HAVE_JSONSCHEMA), and validate_string / validate_file / `ari validate` work;
# when absent, the schema is still exposed (ari_schema_json) but nothing validates. Needs
# yaml-cpp too (it validates the parsed document). Its config does
# find_dependency(nlohmann_json). CI's libcvc lanes fail when the ENABLED line below is missing
# from the configure's output (ci.yml), so a lane that loses the validator does not go on
# checking nothing.
find_package(nlohmann_json_schema_validator CONFIG QUIET)
if(TARGET nlohmann_json_schema_validator::validator)
  target_compile_definitions(cvc PRIVATE CVC_ARIADNE_HAVE_JSONSCHEMA)
  target_link_libraries(cvc PRIVATE nlohmann_json_schema_validator::validator)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES nlohmann_json_schema_validator)
  message(STATUS "Ariadne: .ari Layer-2 JSON-Schema validation ENABLED (json-schema-validator)")
else()
  message(STATUS "Ariadne: json-schema-validator not found - Layer-2 validation off")
endif()

# Set library version
set_target_properties(cvc PROPERTIES
  VERSION ${CVC_VERSION}
  SOVERSION ${CVC_VERSION_MAJOR}
  OUTPUT_NAME cvc
)

# On Windows, the sources have no __declspec(dllexport) annotations, so
# a SHARED build would produce a .dll with an empty export table and no
# import .lib — breaking every consumer (including our own tests).
# Generate the export table from cvc's objects. Under MSVC it leaves out the
# std:: template instantiations, which would otherwise take most of the PE
# limit of 65,535 names (CMake/CvcMsvcExportDef.cmake).
if(MSVC)
  include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcMsvcExportDef.cmake")
  cvc_msvc_export_def(cvc)
elseif(WIN32)
  set_target_properties(cvc PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

# CUDA-specific configuration
if(CVC_ENABLE_CUDA)
  # Set CUDA properties for the target
  set_target_properties(cvc PROPERTIES
    CUDA_SEPARABLE_COMPILATION ON
    CUDA_RESOLVE_DEVICE_SYMBOLS ON
  )
  
  # Add CUDA compile definitions
  target_compile_definitions(cvc PUBLIC CVC_USING_CUDA)
  
  # CUDA-specific compile options can be added here
  # target_compile_options(cvc PRIVATE
  #   $<$<COMPILE_LANGUAGE:CUDA>:--expt-relaxed-constexpr>
  # )
endif()

# Modern include directory handling
# Split CVC_INCLUDE_DIRS: absolute paths (external deps like HDF5, FFTW,
# Log4cplus) go PUBLIC so downstream consumers that include transitive
# headers (e.g. cvc/hdf5_utils.h) can find them. Relative paths (e.g.
# libiimod, SDF internals) stay PRIVATE.
set(_CVC_PUBLIC_INCLUDE_DIRS "")
set(_CVC_PRIVATE_INCLUDE_DIRS "")
foreach(_inc IN LISTS CVC_INCLUDE_DIRS)
  if(IS_ABSOLUTE "${_inc}")
    list(APPEND _CVC_PUBLIC_INCLUDE_DIRS "${_inc}")
  else()
    list(APPEND _CVC_PRIVATE_INCLUDE_DIRS "${_inc}")
  endif()
endforeach()

target_include_directories(cvc
  PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/inc>
    $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/inc>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/geometry
    ${_CVC_PRIVATE_INCLUDE_DIRS}
)

# Public absolute include dirs (external deps): wrap each in its own
# BUILD_INTERFACE genex so CMake's list separator (`;`) does not collide
# with the genex's argument boundary. Embedding a list directly in
# "$<BUILD_INTERFACE:${list}>" would either be syntactically invalid or
# silently drop all but the first entry.
foreach(_inc IN LISTS _CVC_PUBLIC_INCLUDE_DIRS)
  target_include_directories(cvc PUBLIC "$<BUILD_INTERFACE:${_inc}>")
endforeach()

# Compile definitions
target_compile_definitions(cvc
  PRIVATE
    CVC_VERSION_STRING="${CVC_VERSION}"
)

# Public feature flags so consumers can check what libcvc was built with
if(CVC_ENABLE_MESHER)
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_MESHER)
endif()
if(CVC_ENABLE_SDF)
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_SDF)
endif()
if(_cvc_frame_messages)
  # The transports compile the generated Frame messages: share the generated-header include dir and
  # the protobuf runtime link. Boost.Beast (the native WS) is header-only and rides SetupBoost's
  # Boost::system/Boost::thread, already linked PUBLIC on cvc.
  target_include_directories(cvc PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
  target_link_libraries(cvc PRIVATE protobuf::libprotobuf)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES Protobuf)
endif()
if(CVC_SANDBOX_PROCESSES_ENABLED)
  # sandbox_process.cpp and sandbox_replica.cpp use the pipe transport only when it is built.
  target_compile_definitions(cvc PRIVATE CVC_SANDBOX_PROCESSES=1)
endif()
if(CVC_ENABLE_GRPC)
  # Printed so a release can assert it (publish-cvcpkg.yml): with this OFF, arigl and arisrv built
  # against the SDK compile the conference out, and nothing else fails.
  message(STATUS "cvc::state: gRPC transport ENABLED")
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_GRPC)
  target_link_libraries(cvc PRIVATE gRPC::grpc++)
  list(APPEND CVC_PRIVATE_LINK_PACKAGES gRPC)
endif()
if(CVC_ENABLE_WS)
  message(STATUS "cvc::state: WebSocket transport ENABLED")
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_WS)
  # A native client dials wss:// through libcurl 7.77 or later (state_transport_ws.cpp's
  # CVC_WS_TLS); whether that libcurl has TLS is known only as it runs (dials_wss), so with
  # CVC_REQUIRE_WSS it is the tests that fail.
  set(_cvc_curl_version "${CURL_VERSION_STRING}")
  if(NOT _cvc_curl_version AND CURL_VERSION)
    set(_cvc_curl_version "${CURL_VERSION}")
  endif()
  if(NOT EMSCRIPTEN AND (TARGET CURL::libcurl OR CURL_FOUND) AND
     _cvc_curl_version VERSION_GREATER_EQUAL 7.77)
    message(STATUS "cvc::state: WebSocket transport dials wss:// (libcurl ${_cvc_curl_version})")
  elseif(NOT EMSCRIPTEN AND CVC_REQUIRE_WSS)
    message(WARNING "CVC_REQUIRE_WSS: wss:// needs libcurl 7.77 or later, and this configure "
                    "found '${_cvc_curl_version}' (empty: none, or its version unknown); the "
                    "wss:// tests fail if it can't")
  endif()
endif()
if(CVC_STATE_MEMORY_MANAGER)
  target_compile_definitions(cvc PUBLIC CVC_STATE_MEMORY_MANAGER)
endif()

# libigl/Eigen. The TUs in geometry/igl/ include no cvc header and implement only
# internal igl_detail:: functions; every public cvc:: body is in mesh_ops.cpp /
# fem.cpp, which are cvc's own objects and so are exported like the rest.
#
# The TUs always compile as their own target, cvc_igl: PIC, hidden visibility,
# PRIVATE igl::core + Eigen3::Eigen, and only the directory-scope defaults (C++
# standard, MSVC runtime, add_compile_definitions) -- never cvc's target include
# directories or definitions. It is neither installed nor exported. How its code
# reaches cvc follows cvc's ACTUAL type, not BUILD_SHARED_LIBS: that option
# defaults ON, no wasm configure turns it off, and Emscripten (no shared-library
# support) silently makes add_library(cvc ...) STATIC anyway.
#  - SHARED cvc: cvc_igl is a private STATIC archive linked into the DLL/.so.
#    cvc.dll's export table is generated from cvc's own objects only, so the
#    Eigen/libigl template instantiations stay out of it (it holds at most
#    65,535 names), and hidden visibility keeps them out of libcvc.so's dynamic
#    symbols.
#  - STATIC cvc (wasm, or BUILD_SHARED_LIBS=OFF): an archive cannot carry another
#    archive, and a BUILD_INTERFACE link to the unexported cvc_igl would ship a
#    libcvc.a whose mesh_ops.o / fem.o reference igl_detail:: symbols that no
#    installed file defines. cvc_igl is an OBJECT library instead, and its
#    objects go into libcvc.a itself.
# Both packages are header-only, so neither reaches cvcTargets.cmake. The
# cvc_igl_packaging test (tests/CMakeLists.txt) checks both shapes.
set(_cvc_igl_pthreads OFF)
if(CVC_ENABLE_LIBIGL)
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_LIBIGL)
  get_target_property(_cvc_type cvc TYPE)
  if(_cvc_type STREQUAL "SHARED_LIBRARY")
    set(_cvc_igl_kind STATIC)
  else()
    set(_cvc_igl_kind OBJECT)
  endif()
  add_library(cvc_igl ${_cvc_igl_kind}
    geometry/igl/igl_surface.cpp
    geometry/igl/igl_locator.cpp
    geometry/igl/igl_tet.cpp
    geometry/igl/igl_fem.cpp
  )
  set_target_properties(cvc_igl PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  target_link_libraries(cvc_igl PRIVATE igl::core Eigen3::Eigen)
  # Inert in Eigen 5.x (only its CHANGELOG still names it). It does NOT keep the
  # Apache-2.0 BFloat16.h out: Eigen/Core always includes it.
  target_compile_definitions(cvc_igl PRIVATE EIGEN_MPL2_ONLY)
  if(MSVC)
    target_compile_options(cvc_igl PRIVATE /bigobj)
  endif()

  # libigl's parallel_for backend must be the one igl::core hands every other
  # consumer. parallel_for.h compiles a different body for the same inline
  # template under IGL_PARALLEL_FOR_FORCE_SERIAL, and the lambdas inside libigl's
  # templates mangle identically across TUs, so a define added only here is an
  # ODR violation in any static link that also uses igl::core: the linker keeps
  # one copy by link order, serializing the app's loops or pooling cvc's.
  #  - Single-threaded wasm (no -pthread) cannot start std::thread workers, so
  #    force SERIAL. The cvcpkg wasm libigl bundle's igl::core already exports
  #    the define, so this agrees with it.
  #  - wasm-mt (-pthread) keeps igl::core's backend: POOL, as the cvcpkg wasm-mt
  #    libigl bundle is built. That pool starts igl::default_num_threads()
  #    workers (ENV.IGL_NUM_THREADS, else navigator.hardwareConcurrency) on the
  #    first parallel loop, and a pthread beyond the pre-spawned
  #    -sPTHREAD_POOL_SIZE pool cannot start until the browser main thread
  #    yields, which a blocked parallel_for never does. So a wasm-mt app must not
  #    run mesh_ops / fem / SDF_IGL on the browser main thread with more igl
  #    workers than its pthread pool: run them on a cvc::async_lane (as the
  #    Ariadne mesh_lab/fe_lab nodes do), or link with -sPTHREAD_POOL_SIZE >= the
  #    igl worker count and cap that count with IGL_NUM_THREADS.
  # CVC_WASM_PTHREADS (top-level option) adds -pthread; a configure may carry it
  # in CMAKE_CXX_FLAGS instead (cvcpkg's env-wasm.sh does under
  # CVC_WASM_THREADS=1). This mirrors src/cvcGL's CVCGL_WASM_PTHREADS check.
  if(EMSCRIPTEN)
    get_directory_property(_cvc_igl_dir_copts COMPILE_OPTIONS)
    if(CVC_WASM_PTHREADS
       OR "${_cvc_igl_dir_copts};${CMAKE_CXX_FLAGS}" MATCHES "(^|[; ])-pthread($|[; ])")
      set(_cvc_igl_pthreads ON)
    else()
      target_compile_definitions(cvc_igl PRIVATE IGL_PARALLEL_FOR_FORCE_SERIAL)
    endif()
  endif()

  if(_cvc_igl_kind STREQUAL "STATIC")
    target_link_libraries(cvc PRIVATE $<BUILD_INTERFACE:cvc_igl>)
  else()
    target_sources(cvc PRIVATE $<TARGET_OBJECTS:cvc_igl>)
  endif()
endif()

# Jolt behind cvc::physics, in the same shape as cvc_igl above and for the same
# reasons. physics/jolt/jolt_backend.cpp is its own target, cvc_physics_jolt, with
# Jolt::Jolt linked PRIVATE. Jolt's JPH_* compile definitions (determinism, the
# debug renderer, the DLL import macro) therefore reach that one TU only: never
# cvc's other sources, and never a consumer. No public header names Jolt, and
# CVC_WITH_JOLT is a PRIVATE definition; a program asks available_backends() at
# run time. Hidden visibility keeps the JPH template instantiations out of
# cvc.dll's export table and libcvc.so's dynamic symbols.
#  - SHARED cvc: cvc_physics_jolt is a private STATIC archive linked into cvc, and
#    Jolt is a link dependency of cvc alone.
#  - STATIC cvc (wasm, or BUILD_SHARED_LIBS=OFF): an OBJECT library whose objects
#    go into libcvc.a. A consumer then links libJolt too, so Jolt joins
#    CVC_PRIVATE_LINK_PACKAGES and cvcConfig.cmake finds it.
# The TU sees only the std-only cvc/physics headers (and backend_impl.h). It gets
# the deterministic modules' floating-point flag, so the facade's double <-> float
# conversions round alike on every target.
if(CVC_WITH_JOLT)
  target_compile_definitions(cvc PRIVATE CVC_WITH_JOLT)
  get_target_property(_cvc_type cvc TYPE)
  if(_cvc_type STREQUAL "SHARED_LIBRARY")
    set(_cvc_jolt_kind STATIC)
  else()
    set(_cvc_jolt_kind OBJECT)
  endif()
  add_library(cvc_physics_jolt ${_cvc_jolt_kind} physics/jolt/jolt_backend.cpp
    physics/jolt/jolt_groups.cpp physics/jolt/jolt_material.cpp
    physics/jolt/jolt_vehicle_controller.cpp physics/jolt/jolt_vehicle_energy.cpp)
  set_target_properties(cvc_physics_jolt PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  target_include_directories(cvc_physics_jolt PRIVATE ${PROJECT_SOURCE_DIR}/inc)
  target_compile_definitions(cvc_physics_jolt PRIVATE CVC_WITH_JOLT)
  target_compile_features(cvc_physics_jolt PRIVATE cxx_std_17)
  target_link_libraries(cvc_physics_jolt PRIVATE Jolt::Jolt)
  # Jolt is built without RTTI, and the key functions of JPH::PhysicsMaterial,
  # JPH::GroupFilter and JPH::WheeledVehicleController(Settings) are in libJolt, so their
  # typeinfo exists nowhere. cvc_material, collision_groups and the Ackermann controller
  # subclass them; their vtables are emitted in jolt_material.cpp, jolt_groups.cpp and
  # jolt_vehicle_controller.cpp, the files built with -fno-rtti, so nothing references
  # the missing typeinfo ("undefined reference to typeinfo for JPH::PhysicsMaterial"
  # otherwise). Only those, and only the vtable owners
  # in them (the controller's other members are in jolt_vehicle_energy.cpp, with RTTI): a
  # no-RTTI file that throws std exceptions, or calls anything inline that can, emits weak
  # copies of their typeinfo, which on macOS bind every reference in libcvc.dylib and break
  # exception and boost::any matching across the library boundary (see jolt_material.h).
  # Jolt's other bases here have only inline virtuals, so their typeinfo is emitted where it
  # is used. MSVC emits its RTTI records in the referencing file and needs neither switch.
  if(MSVC)
    target_compile_options(cvc_physics_jolt PRIVATE /fp:precise)
  else()
    target_compile_options(cvc_physics_jolt PRIVATE -ffp-contract=off)
    set_source_files_properties(physics/jolt/jolt_groups.cpp physics/jolt/jolt_material.cpp
      physics/jolt/jolt_vehicle_controller.cpp PROPERTIES COMPILE_OPTIONS -fno-rtti)
  endif()
  if(_cvc_jolt_kind STREQUAL "STATIC")
    target_link_libraries(cvc PRIVATE $<BUILD_INTERFACE:cvc_physics_jolt>)
  else()
    target_sources(cvc PRIVATE $<TARGET_OBJECTS:cvc_physics_jolt>)
    target_link_libraries(cvc PRIVATE $<LINK_ONLY:Jolt::Jolt>)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES Jolt)
  endif()
endif()

# MuJoCo behind cvc::physics::mujoco_robot, in Jolt's shape above. physics/mujoco/mujoco_engine.cpp
# is its own target, cvc_physics_mujoco, with mujoco::mujoco linked PRIVATE, so MuJoCo's headers
# reach that one TU. It sees only the std-only cvc/physics headers (and mujoco_engine.h); no public
# header names MuJoCo, and CVC_WITH_MUJOCO is a PRIVATE definition (mujoco_robot::available()
# answers at run time). MuJoCo is Apache-2.0 and libcvc LGPL-2.1-only, so MuJoCo stays its own
# library and none of its code is compiled into libcvc:
#  - SHARED cvc: cvc_physics_mujoco is a private STATIC archive of libcvc's code, linked into cvc,
#    and cvc links MuJoCo's shared library (cvcpkg's, on every native platform). A static
#    mujoco::mujoco is refused here, since cvc would absorb it.
#  - STATIC cvc (wasm, or BUILD_SHARED_LIBS=OFF): an OBJECT library whose objects go into
#    libcvc.a; the consumer links libmujoco itself, so mujoco joins CVC_PRIVATE_LINK_PACKAGES.
if(CVC_WITH_MUJOCO)
  target_compile_definitions(cvc PRIVATE CVC_WITH_MUJOCO)
  get_target_property(_cvc_type cvc TYPE)
  get_target_property(_cvc_mujoco_lib_type mujoco::mujoco TYPE)
  if(_cvc_type STREQUAL "SHARED_LIBRARY")
    if(NOT _cvc_mujoco_lib_type STREQUAL "SHARED_LIBRARY")
      message(FATAL_ERROR "CVC_WITH_MUJOCO: a shared libcvc links MuJoCo's shared library, and "
                          "this mujoco::mujoco is ${_cvc_mujoco_lib_type}")
    endif()
    set(_cvc_mujoco_kind STATIC)
  else()
    set(_cvc_mujoco_kind OBJECT)
  endif()
  add_library(cvc_physics_mujoco ${_cvc_mujoco_kind} physics/mujoco/mujoco_engine.cpp)
  set_target_properties(cvc_physics_mujoco PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  target_include_directories(cvc_physics_mujoco PRIVATE ${PROJECT_SOURCE_DIR}/inc)
  target_compile_definitions(cvc_physics_mujoco PRIVATE CVC_WITH_MUJOCO)
  target_compile_features(cvc_physics_mujoco PRIVATE cxx_std_17)
  target_link_libraries(cvc_physics_mujoco PRIVATE mujoco::mujoco)
  if(_cvc_mujoco_kind STREQUAL "STATIC")
    target_link_libraries(cvc PRIVATE $<BUILD_INTERFACE:cvc_physics_mujoco>)
  else()
    target_sources(cvc PRIVATE $<TARGET_OBJECTS:cvc_physics_mujoco>)
    target_link_libraries(cvc PRIVATE $<LINK_ONLY:mujoco::mujoco>)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES mujoco)
  endif()
endif()

# The permissive geometry packages (found above), PRIVATE. No public header names any of them.
#  - Qhull and Clipper2 are compiled libraries: a SHARED cvc absorbs them; a STATIC cvc exports
#    them as $<LINK_ONLY:...>, so they join CVC_PRIVATE_LINK_PACKAGES and cvcConfig.cmake finds
#    them for the consumer.
#  - CDT and Shewchuk's predicates are header-only and build-only, as PEGTL is:
#    $<BUILD_INTERFACE:...>, so neither reaches cvc's exports or a consumer.
# cvc_permissive_geometry carries all four and their CVC_WITH_* definitions for build-tree
# targets only: the smoke test, tools/cgal_ab and libcvc's own permissive-geometry sources. It
# is never installed.
get_target_property(_cvc_type cvc TYPE)
add_library(cvc_permissive_geometry INTERFACE)
foreach(_cvc_perm QHULL CLIPPER2 CDT SHEWCHUK)
  if(CVC_WITH_${_cvc_perm})
    if(_cvc_perm STREQUAL "CDT" OR _cvc_perm STREQUAL "SHEWCHUK")
      target_link_libraries(cvc PRIVATE $<BUILD_INTERFACE:${CVC_${_cvc_perm}_TARGET}>)
    else()
      target_link_libraries(cvc PRIVATE ${CVC_${_cvc_perm}_TARGET})
    endif()
    target_compile_definitions(cvc PRIVATE CVC_WITH_${_cvc_perm})
    target_link_libraries(cvc_permissive_geometry INTERFACE ${CVC_${_cvc_perm}_TARGET})
    target_compile_definitions(cvc_permissive_geometry INTERFACE CVC_WITH_${_cvc_perm})
  endif()
endforeach()
if(NOT _cvc_type STREQUAL "SHARED_LIBRARY")
  if(CVC_WITH_QHULL)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES Qhull)
  endif()
  if(CVC_WITH_CLIPPER2)
    list(APPEND CVC_PRIVATE_LINK_PACKAGES Clipper2)
  endif()
endif()

# cvc::planar (inc/cvc/geometry/planar.h; VOLROVER-LIBRARY-PORTS-ROADMAP.md §3, P3a): exact planar
# geometry on an integer grid for the ContourTiler port, on Clipper2, CDT, Shewchuk's predicates
# and Boost.Polygon (header-only, part of Boost). Built only with all three packages; then cvc
# exports CVC_WITH_PLANAR, and without them the header's functions are left undefined.
if(CVC_WITH_CLIPPER2 AND CVC_WITH_CDT AND CVC_WITH_SHEWCHUK)
  set(CVC_WITH_PLANAR ON)
  target_sources(cvc PRIVATE
    geometry/planar/grid.cpp
    geometry/planar/predicates.cpp
    geometry/planar/polygon.cpp
    geometry/planar/clipper.cpp
    geometry/planar/wavefront.cpp
    geometry/planar/triangulate.cpp
    geometry/planar/sibson.cpp
    geometry/planar/medial_axis.cpp
  )
  target_compile_definitions(cvc PUBLIC CVC_WITH_PLANAR)
  message(STATUS "cvc::planar ENABLED (Clipper2, CDT, Shewchuk's predicates, Boost.Polygon)")
  # The contour tiler (inc/cvc/geometry/tiler.h; VOLROVER-LIBRARY-PORTS-ROADMAP.md §3, P3b):
  # VolumeRover's ContourTiler vendored onto its own kernel (geometry/tiler/kernel.h) and
  # cvc::planar, so it is built exactly when cvc::planar is.
  target_sources(cvc PRIVATE
    geometry/tiler/All_tiling_region.cpp
    geometry/tiler/Boundary_slice_chords.cpp
    geometry/tiler/Composite_tiling_region.cpp
    geometry/tiler/Contour.cpp
    geometry/tiler/Contour2.cpp
    geometry/tiler/Correspondences.cpp
    geometry/tiler/Hierarchy.cpp
    geometry/tiler/Point_tiling_region.cpp
    geometry/tiler/Polyline.cpp
    geometry/tiler/Slice.cpp
    geometry/tiler/Slice2.cpp
    geometry/tiler/Tiler_workspace.cpp
    geometry/tiler/Tiles.cpp
    geometry/tiler/Tiling_region.cpp
    geometry/tiler/Wedge.cpp
    geometry/tiler/Z_adjustments.cpp
    geometry/tiler/arrange_polygons.cpp
    geometry/tiler/augment.cpp
    geometry/tiler/contour_utils.cpp
    geometry/tiler/cut.cpp
    geometry/tiler/interp.cpp
    geometry/tiler/intersection.cpp
    geometry/tiler/kernel.cpp
    geometry/tiler/mtiler_operations.cpp
    geometry/tiler/offset_polygon.cpp
    geometry/tiler/planar_bridge.cpp
    geometry/tiler/polygon_difference.cpp
    geometry/tiler/polygon_intersection.cpp
    geometry/tiler/polygon_utils.cpp
    geometry/tiler/print_utils.cpp
    geometry/tiler/projection.cpp
    geometry/tiler/remove_contour_intersections.cpp
    geometry/tiler/segment_utils.cpp
    geometry/tiler/skeleton.cpp
    geometry/tiler/theorems.cpp
    geometry/tiler/tiler.cpp
    geometry/tiler/tiler_operations.cpp
    geometry/tiler/triangle_utils.cpp
  )
  # The tiler compares computed coordinates exactly, and its legacy goldens hold on every
  # platform, so no FMA contraction (as nav, lsys and world): the compilers' default contracts a
  # multiply-add on targets with FMA (aarch64 macOS).
  if(NOT MSVC)
    get_target_property(_cvc_tiler_sources cvc SOURCES)
    list(FILTER _cvc_tiler_sources INCLUDE REGEX "^geometry/tiler/")
    set_source_files_properties(${_cvc_tiler_sources} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
  endif()
else()
  set(CVC_WITH_PLANAR OFF)
  message(STATUS "cvc::planar DISABLED: it needs Clipper2, CDT and Shewchuk's predicates")
endif()

# libcvc does not use CGAL. Its two former uses (nav/spatial.cpp, geometry/project_verts) were
# CGAL's Spatial Searching, a GPL-3+ package; both use the vendored nanoflann (BSD-2-Clause) now,
# so cvc links neither CGAL nor, through it, GMP and MPFR. DISABLE_CGAL is accepted and ignored.
#
# Linking CGAL::CGAL PUBLIC also put CGAL's compiler flags (CGAL_setup_CGAL_flags) on cvc's
# interface, so every target that links cvc got them: the tests, cvcGL, pycvc and consumers.
# They are kept here, unchanged, so dropping CGAL changes no build flag and no floating-point
# behaviour:
# - MSVC: /bigobj, without which the largest test TUs exceed COFF's section limit (C1128 in
#   ariadne_runtime_test.cpp); /fp:strict and /fp:except-; and the two _SCL_SECURE defines.
# - GCC: -frounding-math (SetupCGAL.cmake added it too).
# Whether libcvc wants strict floating point for its own sake is a separate question.
if(MSVC)
  target_compile_options(cvc PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/bigobj>
                                    $<$<COMPILE_LANGUAGE:CXX>:/fp:strict>
                                    $<$<COMPILE_LANGUAGE:CXX>:/fp:except->)
  target_compile_definitions(cvc PUBLIC _SCL_SECURE_NO_DEPRECATE _SCL_SECURE_NO_WARNINGS)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_compile_options(cvc PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-frounding-math>)
endif()

# Setup dependencies
SetupBoost(cvc)
# NetBSD: Boost.Regex takes its C++03 path there, whose static mutex a header-only Boost does not
# define (the file says why).
if(CMAKE_SYSTEM_NAME STREQUAL "NetBSD")
  target_sources(cvc PRIVATE core/boost_regex_static_mutex.cpp)
endif()

if(CVC_ENABLE_CUDA)
  SetupCUDA(cvc)
endif()

set(CVC_USES_LLVM_OPENMP FALSE) # cvcConfig.cmake.in: recreate LLVMOpenMP::omp
if(CVC_ENABLE_OPENMP AND OpenMP_CXX_FOUND)
  target_link_libraries(cvc PUBLIC OpenMP::OpenMP_CXX)
  target_compile_definitions(cvc PUBLIC CVC_USING_OPENMP)
  # voxels.cpp uses unsigned loop indices and OpenMP `min`/`max` reductions
  # that the classic MSVC OpenMP runtime (spec 2.0) rejects. Opt into the
  # LLVM OpenMP runtime on MSVC so those constructs compile as-is. Gate on
  # COMPILE_LANGUAGE:CXX so nvcc (which rejects the unknown flag with
  # "nvcc fatal: Unknown option '-openmp:llvm'") does not see it when it
  # walks cvc's INTERFACE_COMPILE_OPTIONS for .cu sources.
  if(MSVC)
    target_compile_options(cvc PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-openmp:llvm>)
    # -openmp:llvm objects ask for MSVC's import library libomp.lib (libompd.lib
    # under /MDd) through /DEFAULTLIB, which binds libomp140.<arch>.dll, a DLL
    # Microsoft does not allow redistributing. Link LLVM's own libomp from
    # cvcpkg's `openmp` bundle instead: libomp-llvm.lib by full path (the bundle
    # ships it under that name because libomp.lib is also MSVC's file on every
    # LIB path), plus /NODEFAULTLIB for MSVC's pair. cvc.dll then imports
    # libomp.dll, which the SDK ships from the same bundle. The imported target is
    # build-local; a STATIC cvc exports it as $<LINK_ONLY:LLVMOpenMP::omp> and
    # cvcConfig.cmake.in recreates it in the consumer.
    find_library(CVC_LLVM_LIBOMP_LIBRARY NAMES libomp-llvm)
    if(CVC_LLVM_LIBOMP_LIBRARY)
      if(NOT TARGET LLVMOpenMP::omp)
        add_library(LLVMOpenMP::omp INTERFACE IMPORTED)
        set_target_properties(LLVMOpenMP::omp PROPERTIES
          INTERFACE_LINK_LIBRARIES "${CVC_LLVM_LIBOMP_LIBRARY}"
          INTERFACE_LINK_OPTIONS "/NODEFAULTLIB:libomp.lib;/NODEFAULTLIB:libompd.lib")
      endif()
      target_link_libraries(cvc PRIVATE LLVMOpenMP::omp)
      set(CVC_USES_LLVM_OPENMP TRUE)
    else()
      # Still builds (e.g. a from-source build with its own deps), but the result
      # needs Visual Studio's libomp140 at run time; release.yml's closure check
      # rejects such an SDK.
      message(WARNING "libomp-llvm.lib (cvcpkg's openmp bundle) not found: cvc will "
                      "import MSVC's non-redistributable libomp140. Add `openmp` to the "
                      "prefix to link LLVM's redistributable libomp instead.")
    endif()
  endif()
endif()

# WASI (wasm32-wasip1): cvc throws and catches, and on this target exceptions are wasm's own in the
# standard encoding (the top-level CMakeLists.txt's WASI branch). A program that links the static
# cvc must compile and link the same way, and link wasi-sdk's eh runtime (libunwind; libsetjmp for
# the codecs' setjmp/longjmp), so the exported target carries both to every consumer. The
# cvcpkg wasi ImageMagick is a POSIX program on wasi-libc's emulations of signals, getpid and
# times; a static consumer links those three as well (MagickCore.pc says so; FindImageMagick's
# target does not).
if(WASI)
  target_compile_options(cvc INTERFACE ${CVC_WASI_EH_OPTIONS})
  target_link_options(cvc INTERFACE ${CVC_WASI_EH_OPTIONS})
  target_link_libraries(cvc INTERFACE unwind setjmp)
  if(CVC_ENABLE_IMAGEMAGICK)
    target_link_libraries(cvc INTERFACE wasi-emulated-signal wasi-emulated-getpid
                                        wasi-emulated-process-clocks)
  endif()
endif()

# ImageMagick linking
if(CVC_ENABLE_IMAGEMAGICK)
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_IMAGEMAGICK
    MAGICKCORE_QUANTUM_DEPTH=${CVC_IMAGEMAGICK_QUANTUM_DEPTH}
    MAGICKCORE_HDRI_ENABLE=${CVC_IMAGEMAGICK_HDRI_ENABLE})
  # Wrap each external include dir in its own BUILD_INTERFACE genex so a
  # bundled toolchain (e.g. libcvc-deps living under a parent project's
  # build tree) does not leak a build-dir path into the installed cvc
  # target's INTERFACE_INCLUDE_DIRECTORIES (CMake rejects that with
  # "path is prefixed in the build directory").
  foreach(_im_inc IN LISTS ImageMagick_INCLUDE_DIRS)
    target_include_directories(cvc PUBLIC "$<BUILD_INTERFACE:${_im_inc}>")
  endforeach()
  # Link via imported targets when available (config-mode from libcvc-deps),
  # otherwise fall back to the raw library paths from FindImageMagick.
  # The raw-libs path (stock module / cvcpkg-prefix fallback) sets only
  # ImageMagick_LIBRARIES — ABSOLUTE paths — and never the ImageMagick::* imported
  # targets. Linking those raw paths bakes a build-machine absolute path (e.g.
  # /home/runner/work/.../lib/libMagick++-7.Q16HDRI.a) into cvc's EXPORTED
  # INTERFACE_LINK_LIBRARIES; for a STATIC cvc (wasm) that path propagates to every
  # consumer and exists on none of them, so the relocated link dies with
  # "libMagick++-7.Q16HDRI.a ... missing and no known rule to make it" (exactly how
  # the wasm demo bundle failed). Synthesise the imported targets from the found
  # libs so the EXPORT names the relocatable ImageMagick::Magick++/::MagickCore
  # targets instead — the same targets cvcConfig.cmake.in recreates (with the
  # delegate closure) in each consumer's own prefix. The absolute IMPORTED_LOCATION
  # stays build-local: imported targets are not part of install(EXPORT), so it is
  # never written into cvcTargets.cmake.
  if(NOT (TARGET ImageMagick::Magick++ AND TARGET ImageMagick::MagickCore))
    set(_cvc_im_rawlibs TRUE)
    if(ImageMagick_MagickCore_LIBRARY AND NOT TARGET ImageMagick::MagickCore)
      add_library(ImageMagick::MagickCore UNKNOWN IMPORTED)
      set_target_properties(ImageMagick::MagickCore PROPERTIES
        IMPORTED_LOCATION "${ImageMagick_MagickCore_LIBRARY}")
    endif()
    if(ImageMagick_Magickxx_LIBRARY AND NOT TARGET ImageMagick::Magick++)
      add_library(ImageMagick::Magick++ UNKNOWN IMPORTED)
      set_target_properties(ImageMagick::Magick++ PROPERTIES
        IMPORTED_LOCATION "${ImageMagick_Magickxx_LIBRARY}")
      if(TARGET ImageMagick::MagickCore)
        set_property(TARGET ImageMagick::Magick++ APPEND PROPERTY
          INTERFACE_LINK_LIBRARIES ImageMagick::MagickCore)
      endif()
    endif()
  endif()
  # cvc's OpenMP is CVC_ENABLE_OPENMP's, never ImageMagick's. CMake's FindImageMagick
  # copies pkg-config's CFLAGS_OTHER into the ImageMagick::* targets'
  # INTERFACE_COMPILE_OPTIONS, and an ImageMagick built with OpenMP (cvcpkg's Linux
  # one: configure's default) lists -fopenmp there. Linked PUBLIC, it compiled every
  # cvc source with OpenMP whatever CVC_ENABLE_OPENMP said: the sanitizer lanes' OFF
  # still built voxels.cpp's parallel regions, run on a libgomp TSan cannot see
  # into. ImageMagick's headers need no OpenMP, and only compiling sees these options
  # (its shared libraries bring their own runtime), so drop the OpenMP flags, with a
  # -Xpreprocessor or -Xclang that introduces one.
  foreach(_im_target ImageMagick::Magick++ ImageMagick::MagickCore)
    if(TARGET ${_im_target})
      get_target_property(_im_opts ${_im_target} INTERFACE_COMPILE_OPTIONS)
      if(_im_opts)
        set(_im_kept "")
        set(_im_held "")
        foreach(_im_opt IN LISTS _im_opts)
          if(_im_opt MATCHES "^(-fopenmp|-qopenmp|-openmp|/openmp)([=:].*)?$")
            set(_im_held "")
          else()
            if(_im_held)
              list(APPEND _im_kept "${_im_held}")
              set(_im_held "")
            endif()
            if(_im_opt STREQUAL "-Xpreprocessor" OR _im_opt STREQUAL "-Xclang")
              set(_im_held "${_im_opt}")
            else()
              list(APPEND _im_kept "${_im_opt}")
            endif()
          endif()
        endforeach()
        if(_im_held)
          list(APPEND _im_kept "${_im_held}")
        endif()
        if(NOT _im_kept STREQUAL _im_opts)
          message(STATUS "cvc: dropped OpenMP flags from ${_im_target}'s compile options "
                         "(${_im_opts} -> ${_im_kept})")
          set_property(TARGET ${_im_target} PROPERTY INTERFACE_COMPILE_OPTIONS "${_im_kept}")
        endif()
      endif()
    endif()
  endforeach()
  # Link via imported targets when available (config-mode from libcvc-deps, or the
  # ones just synthesised); only the last-ditch no-libs case links the raw paths.
  if(TARGET ImageMagick::Magick++ AND TARGET ImageMagick::MagickCore)
    target_link_libraries(cvc PUBLIC ImageMagick::Magick++ ImageMagick::MagickCore)
  else()
    target_link_libraries(cvc PUBLIC ${ImageMagick_LIBRARIES})
  endif()
  # FindImageMagick returns only libMagick++ / libMagickCore, but a static
  # ImageMagick calls straight into libbz2 / libjpeg / libpng / libwebp / libtiff
  # / libfreetype / libxml2 / liblzma / libsharpyuv / libbrotli etc. — pkg-config
  # is the source of truth for that closure, config-mode targets already carry it
  # via INTERFACE_LINK_LIBRARIES. Probe pkg-config against the SAME prefix for
  # static delegates only if the imported targets weren't set (i.e. only the
  # raw-libs FindImageMagick path). Missing packages are silently skipped so
  # this stays correct on any platform where the delegate isn't present.
  # Gate on _cvc_im_rawlibs (set above when we took the raw-libs path), NOT on the
  # target existence — we just synthesised ImageMagick::Magick++/::MagickCore, so a
  # TARGET check would now wrongly skip the delegate closure the raw-libs path needs.
  #
  # A STATIC MagickCore needs the closure whichever tier found it. CMake >= 3.26's
  # stock FindImageMagick creates delegate-less ImageMagick::* targets of its own
  # whenever pkg-config can see MagickCore.pc, and a cvcpkg build env exports
  # CMAKE_PREFIX_PATH, which FindPkgConfig turns into a pkg-config search path even
  # under emcmake. A wasm build then took the stock tier, skipped this loop, and every
  # executable linking the static cvc died in wasm-ld on MagickCore's undefined
  # BZ2_* / lzma_* / xml* symbols (why the wasm gallery and pycvc-gl recipes built
  # with ImageMagick OFF). cvcConfig.cmake.in gates its consumer-side copy of this
  # closure the same way.
  set(_cvc_im_static FALSE)
  if(EMSCRIPTEN OR ImageMagick_MagickCore_LIBRARY MATCHES "MagickCore[^/]*\\.a$")
    set(_cvc_im_static TRUE)
  endif()
  if(_cvc_im_rawlibs OR _cvc_im_static)
    # Prefer pkg-config (has the exact link line for a hermetic delegate), but
    # in cross-compile (emcmake) it isn't always available / correctly rooted,
    # so fall back to find_library — which DOES honor CMAKE_FIND_ROOT_PATH.
    # "module|libname[|libname...]": pkg-config module + the library basenames the
    # find_library fallback tries, in order (MSVC spellings after the unix one).
    foreach(_pair
        "bzip2|bz2"
        "libjpeg|jpeg"
        "libpng|png16"
        "libwebp|webp"
        "libwebpmux|webpmux"
        "libwebpdemux|webpdemux"
        "libwebpdecoder|webpdecoder"
        "libsharpyuv|sharpyuv"
        "libtiff-4|tiff"
        # freetype omitted: VTK ships vtkfreetype-9.5 with the same symbols,
        # linking cvcpkg's libfreetype in the same closure causes wasm-ld
        # duplicate-symbol errors (FT_GlyphLoader_CreateExtra, ft_mem_realloc,
        # ...). ImageMagick uses freetype only for text rendering; on wasm
        # embedded texture PNG/JPEG decoding is the code path we care about.
        "libxml-2.0|xml2"
        "liblzma|lzma"
        "lerc|Lerc"
        "libbrotlidec|brotlidec"
        "libbrotlicommon|brotlicommon"
        # MagickCore's own gz* blob I/O and libpng's inflate. Usually already on
        # the line through assimp, but the closure should not depend on that.
        # zlib's own CMake names the MSVC import library zlib.lib, not z.lib.
        "zlib|z|zlib")
      string(REPLACE "|" ";" _p "${_pair}")
      list(GET _p 0 _pcmod)
      list(SUBLIST _p 1 -1 _libnames)
      string(MAKE_C_IDENTIFIER "_im_dep_${_pcmod}" _im_var)
      set(_pc_found FALSE)
      if(PkgConfig_FOUND)
        pkg_check_modules(${_im_var} QUIET IMPORTED_TARGET ${_pcmod})
        # pkg_check_modules() reports FOUND once the .pc file parses, even when
        # find_library() could not resolve one of its `-l` names: FindPkgConfig then
        # leaves that name BARE in <prefix>_LINK_LIBRARIES and in the imported
        # target. link.exe turns a bare name into <name>.lib on LIB and fails, and
        # that is what cvcpkg's zlib.pc (`Libs: -lz`) does to an MSVC build, whose
        # import library is zlib.lib: LNK1181 "cannot open input file 'z.lib'" on
        # cvc.dll. Only a box with an MSYS2 pkg-config on PATH gets that far (the
        # GitHub windows-2022 image has none), so CI stays green. On MSVC, trust
        # pkg-config only when every library resolved to a path; otherwise use the
        # find_library fallback below, which knows the MSVC names. Leave other
        # toolchains alone: their linkers search for a bare name themselves (the
        # wasm libxml-2.0.pc lists `-lm`, which emcc resolves with no file behind it).
        set(_im_pc_resolved TRUE)
        if(MSVC)
          foreach(_im_pc_lib IN LISTS ${_im_var}_LINK_LIBRARIES)
            if(NOT IS_ABSOLUTE "${_im_pc_lib}")
              set(_im_pc_resolved FALSE)
            endif()
          endforeach()
        endif()
        if(${_im_var}_FOUND AND _im_pc_resolved)
          # Never let the build-local PkgConfig::_im_dep_* imported targets reach
          # the exported cvcTargets.cmake: downstream find_package(cvc) fails
          # ("target PkgConfig::_im_dep_bzip2 not found") because the consumer
          # never recreates them. Linking them PUBLIC did that; so does PRIVATE
          # for a STATIC cvc, which exports private links as $<LINK_ONLY:...>
          # (release.yml's Windows -static smoke leg). Hang them off the
          # synthesised ImageMagick::MagickCore instead, exactly like the
          # find_library fallback below: it is an imported target, so it is
          # build-local, cvc's export names only ImageMagick::MagickCore, and
          # cvcConfig.cmake.in rebuilds that (plus its own delegate closure)
          # for the consumer. The target is missing only in the last-ditch case
          # above (no MagickCore library found); keep the plain PRIVATE link there.
          if(TARGET ImageMagick::MagickCore)
            set_property(TARGET ImageMagick::MagickCore APPEND PROPERTY
              INTERFACE_LINK_LIBRARIES PkgConfig::${_im_var})
          else()
            target_link_libraries(cvc PRIVATE PkgConfig::${_im_var})
          endif()
          set(_pc_found TRUE)
        endif()
      endif()
      if(NOT _pc_found)
        # NAMES_PER_DIR: the first directory holding the library under ANY of its
        # names wins, so the cvcpkg prefix's zlib.lib is not passed over for a later
        # directory that happens to match the unix spelling.
        find_library(${_im_var}_LIB NAMES ${_libnames} NAMES_PER_DIR)
        if(${_im_var}_LIB)
          # A direct PRIVATE link of this absolute find_library path leaks into the
          # STATIC export — a static cvc propagates PRIVATE deps as
          # $<LINK_ONLY:abs-path>, so the comment's old claim ("keeps the path out of
          # the exported interface") holds only for a SHARED cvc. Bake it into the
          # export and every relocated consumer breaks (the delegate half of the wasm
          # bug). When the ImageMagick::* targets were synthesised above, hang the
          # delegate off MagickCore's interface instead: build-local (imported
          # targets are not exported) and the consumer's cvcConfig.cmake.in re-adds
          # its OWN delegate closure. Otherwise keep the direct PRIVATE link (shared
          # build — absorbed into the .so, never exported).
          if(TARGET ImageMagick::MagickCore)
            set_property(TARGET ImageMagick::MagickCore APPEND PROPERTY
              INTERFACE_LINK_LIBRARIES "${${_im_var}_LIB}")
          else()
            target_link_libraries(cvc PRIVATE ${${_im_var}_LIB})
          endif()
        endif()
      endif()
    endforeach()
  endif()
endif()

# Toolchain-contamination guard. A MinGW include directory reaching an MSVC
# target is never right: MinGW's <stdlib.h>/<corecrt.h> shadow the MSVC CRT and
# the compile dies deep inside system headers, with nothing naming the real
# cause. nvcc is the first to fall over (its EDG frontend predefines neither
# GCC's nor MinGW's macros), so this used to surface only as ~100 errors per .cu
# in the CUDA lane. Fail at configure time, where the message can say what to fix.
if(MSVC)
  get_target_property(_cvc_incs cvc INCLUDE_DIRECTORIES)
  if(_cvc_incs)
    foreach(_inc IN LISTS _cvc_incs)
      if(_inc MATCHES "[Mm]sys64|[Mm]in[Gg][Ww]")
        message(FATAL_ERROR
          "A MinGW/MSYS2 include directory leaked onto the MSVC target `cvc`:\n"
          "    ${_inc}\n"
          "Its headers will shadow the MSVC CRT (this breaks every .cu first). "
          "Usual cause: a pkg-config on PATH from C:\\msys64\\mingw64\\bin, so "
          "pkg_check_modules() resolved a dependency against the MSYS2 tree "
          "instead of the cvcpkg prefix. PKG_CONFIG_LIBDIR is pinned to "
          "CMAKE_PREFIX_PATH above for exactly this reason — check that "
          "CMAKE_PREFIX_PATH actually points at the deps prefix.")
      endif()
    endforeach()
  endif()
endif()

# Assimp linking. PUBLIC so tests inherit the CVC_ENABLE_ASSIMP define (as with
# ImageMagick). The assimp::assimp imported target carries its own include dirs.
if(CVC_ENABLE_ASSIMP)
  target_compile_definitions(cvc PUBLIC CVC_ENABLE_ASSIMP)
  target_link_libraries(cvc PUBLIC assimp::assimp)
endif()

# FFT provider linking
if(_cvc_fft_provider STREQUAL "pocketfft")
  # Header-only, and PRIVATE: consumers get the filtered-back-projection
  # feature through libcvc's ABI and never need the header themselves.
  target_compile_definitions(cvc PRIVATE CVC_FFT_POCKETFFT)
  target_include_directories(cvc PRIVATE "$<BUILD_INTERFACE:${POCKETFFT_INCLUDE_DIR}>")
elseif(_cvc_fft_provider STREQUAL "fftw")
  # PRIVATE, not PUBLIC: CVC_ENABLE_FFTW was PUBLIC, which put a GPL library on
  # every consumer's link line. Nothing in libcvc's public headers mentions
  # FFTW, so it has no business in the exported interface.
  target_compile_definitions(cvc PRIVATE CVC_FFT_FFTW)
  # Same BUILD_INTERFACE wrapping rationale as the ImageMagick block above.
  if(TARGET PkgConfig::FFTW3)
    target_link_libraries(cvc PRIVATE PkgConfig::FFTW3)
  else()
    foreach(_fftw_inc IN LISTS FFTW3_INCLUDE_DIRS)
      target_include_directories(cvc PRIVATE "$<BUILD_INTERFACE:${_fftw_inc}>")
    endforeach()
    # The LIBRARIES need the same treatment the INCLUDE_DIRS just got, and for
    # the same reason: find_library() yields an ABSOLUTE path, and linking it
    # PUBLIC bakes that build-machine path into the exported cvcTargets.cmake
    # INTERFACE_LINK_LIBRARIES. The published windows libcvc bundle carries
    # "D:/libcvc-deps/lib/fftw3.lib" from exactly this line, so consuming it
    # anywhere without a D:\libcvc-deps fails at link with
    #   ninja: error: 'D:/libcvc-deps/lib/fftw3.lib', needed by ..., missing
    # cvc is shared here, so it already resolves fftw3 itself — consumers do
    # not need it on their link line.
    foreach(_fftw_lib IN LISTS FFTW3_LIBRARIES)
      target_link_libraries(cvc PRIVATE "$<BUILD_INTERFACE:${_fftw_lib}>")
    endforeach()
  endif()
endif()

# zstd compression (production compressor for distributed state).
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(ZSTD QUIET IMPORTED_TARGET libzstd)
endif()
if(NOT ZSTD_FOUND)
  find_library(ZSTD_LIBRARIES NAMES zstd)
  find_path(ZSTD_INCLUDE_DIRS NAMES zstd.h)
  if(ZSTD_LIBRARIES AND ZSTD_INCLUDE_DIRS)
    set(ZSTD_FOUND TRUE)
  endif()
endif()
if(ZSTD_FOUND)
  if(TARGET PkgConfig::ZSTD)
    target_link_libraries(cvc PRIVATE PkgConfig::ZSTD)
  else()
    # Synthesise PkgConfig::ZSTD from the absolute find_library path rather than
    # linking that path directly. A direct PRIVATE abs-path link leaks into the
    # STATIC export ($<LINK_ONLY:abs>) and breaks relocated consumers (the zstd half
    # of the wasm bug); the imported target's location is build-local (imported
    # targets are not exported), and cvcConfig.cmake.in recreates PkgConfig::ZSTD in
    # the consumer prefix (mirroring the FFTW3 handling there).
    if(NOT TARGET PkgConfig::ZSTD)
      add_library(PkgConfig::ZSTD INTERFACE IMPORTED)
      set_target_properties(PkgConfig::ZSTD PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${ZSTD_INCLUDE_DIRS}"
        INTERFACE_LINK_LIBRARIES "${ZSTD_LIBRARIES}")
    endif()
    target_link_libraries(cvc PRIVATE PkgConfig::ZSTD)
  endif()
else()
  message(WARNING "libzstd not found; zstd compression codec will not link")
endif()

# Link libraries
target_link_libraries(cvc PUBLIC ${CVC_LINK_LIBS})

# Install targets
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Installed libcvc finds its dependencies beside it in lib/ (CMake/CvcInstallRpath.cmake).
include("${CMAKE_CURRENT_LIST_DIR}/../../CMake/CvcInstallRpath.cmake")
cvc_set_install_rpath(cvc "${CMAKE_INSTALL_LIBDIR}")

install(TARGETS cvc
  EXPORT cvcTargets
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT libcvc
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT libcvc
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT libcvc
)

install(EXPORT cvcTargets
  FILE cvcTargets.cmake
  NAMESPACE cvc::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cvc
  COMPONENT libcvc
)

get_target_property(_cvc_type cvc TYPE)
message(STATUS "libcvc: cvc is a ${_cvc_type} (BUILD_SHARED_LIBS=${BUILD_SHARED_LIBS})")
if(NOT _cvc_type STREQUAL "STATIC_LIBRARY")
  set(CVC_PRIVATE_LINK_PACKAGES "")
endif()
list(REMOVE_DUPLICATES CVC_PRIVATE_LINK_PACKAGES)

configure_package_config_file(
  "${PROJECT_SOURCE_DIR}/CMake/cvcConfig.cmake.in"
  "${CMAKE_BINARY_DIR}/cvcConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cvc
)

write_basic_package_version_file(
  "${CMAKE_BINARY_DIR}/cvcConfigVersion.cmake"
  VERSION ${CVC_VERSION}
  COMPATIBILITY SameMajorVersion
)

install(FILES
  "${CMAKE_BINARY_DIR}/cvcConfig.cmake"
  "${CMAKE_BINARY_DIR}/cvcConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cvc
  COMPONENT libcvc
)

install(DIRECTORY ${PROJECT_SOURCE_DIR}/inc/cvc/
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cvc
  COMPONENT libcvc
  FILES_MATCHING PATTERN "*.h"
)

# The vendored XmlRpc++ headers must always ship with the SDK:
# cvc/utility/utility.h unconditionally does #include <xmlrpc/XmlRpc.h>,
# so external find_package(cvc) consumers need these headers on the
# include path even when the xmlrpc network library itself was not
# built (CVC_USING_XMLRPC=OFF). When CVC_USING_XMLRPC=ON the xmlrpc
# subproject installs the same files; the duplicate rule is idempotent.
install(DIRECTORY ${PROJECT_SOURCE_DIR}/inc/xmlrpc
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
  COMPONENT libcvc
  FILES_MATCHING PATTERN "*.h"
)

install(FILES ${PROJECT_BINARY_DIR}/inc/cvc/core/config.h
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cvc/core
  COMPONENT libcvc
)

# ARIADNE_SHELL_SH17.md 4.2 (SH17a) the build id a sandbox process's Hello carries: libcvc's
# version, the commit it was configured at and the compiler. The shell refuses an ari-sandbox from
# another build. Its own header, so a new commit rebuilds only the two files that read it.
set(_cvc_sandbox_commit "nogit")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
                  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
                  OUTPUT_VARIABLE _cvc_sandbox_head OUTPUT_STRIP_TRAILING_WHITESPACE
                  RESULT_VARIABLE _cvc_sandbox_git ERROR_QUIET)
  if(_cvc_sandbox_git EQUAL 0 AND _cvc_sandbox_head)
    set(_cvc_sandbox_commit "${_cvc_sandbox_head}")
  endif()
endif()
set(CVC_SANDBOX_BUILD_ID
    "${PROJECT_VERSION}+${_cvc_sandbox_commit}.${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_COMPILER_VERSION}")
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/../../inc/cvc/ariadne/sandbox_build.h.cmake
               ${PROJECT_BINARY_DIR}/inc/cvc/ariadne/sandbox_build.h)
install(FILES ${PROJECT_BINARY_DIR}/inc/cvc/ariadne/sandbox_build.h
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cvc/ariadne
  COMPONENT libcvc
)
# ARIADNE_SHELL_SH17.md 5.7 (SH17e-6) the shell's sandbox test hooks: SandboxOptions::
# platform_confines, which stands for a platform a test does not run on, is honoured only in a
# build with the tests; any other build takes the platform's own answer
# (sandbox_processes_confined()), so no caller can say a platform confines when it does not. On the
# one file that reads it, so turning the tests on rebuilds no more.
if(CVC_BUILD_TESTS)
  set_property(SOURCE ariadne/ariadne.cpp APPEND PROPERTY COMPILE_DEFINITIONS
               CVC_SANDBOX_TEST_HOOKS=1)
endif()

# ARIADNE_SHELL_SH17.md 4.2, 4.7 (SH17a) win32k lockdown (SH17e) needs a sandbox process that loads
# neither user32 nor gdi32. ari-sandbox links libcvc, and libcvc reaches them only through these:
# user32 itself (the clipboard), shell32 (the save folders, a URL opened), ole32 (the folder's
# string), and libcurl, libssl and libcrypto (the network: the shell's, in SH17) and ImageMagick
# (a reader the sandbox's formats do not include), each of which imports them. Each is used only
# on demand, so each is delay-loaded: loaded at its first call, never as libcvc loads. A delay-load
# name is the DLL an import library names (lib /LIST). ari_sandbox_imports checks the closure.
get_target_property(_cvc_kind cvc TYPE)
if(MSVC AND _cvc_kind STREQUAL "SHARED_LIBRARY")
  set(_cvc_delay_dlls user32.dll shell32.dll ole32.dll)
  set(_cvc_delay_libs)
  # The import libraries behind a target: its own, and those of what it links (aliases and
  # interface targets followed, a few levels down).
  function(_cvc_import_libs out)
    set(_found)
    set(_todo ${ARGN})
    set(_seen)
    set(_depth 0)
    while(_todo AND _depth LESS 4)
      set(_next)
      foreach(_t IN LISTS _todo)
        if(NOT TARGET "${_t}" OR _t IN_LIST _seen)
          continue()
        endif()
        list(APPEND _seen "${_t}")
        get_target_property(_alias "${_t}" ALIASED_TARGET)
        if(_alias)
          list(APPEND _next "${_alias}")
          continue()
        endif()
        foreach(_p IMPORTED_IMPLIB_RELEASE IMPORTED_IMPLIB_RELWITHDEBINFO IMPORTED_IMPLIB_NOCONFIG
                   IMPORTED_IMPLIB IMPORTED_LOCATION_RELEASE IMPORTED_LOCATION_NOCONFIG
                   IMPORTED_LOCATION)
          get_target_property(_v "${_t}" ${_p})
          if(_v AND _v MATCHES "\\.[lL][iI][bB]$")
            list(APPEND _found "${_v}")
            break()
          endif()
        endforeach()
        get_target_property(_links "${_t}" INTERFACE_LINK_LIBRARIES)
        if(_links)
          foreach(_l IN LISTS _links)
            if(TARGET "${_l}")
              list(APPEND _next "${_l}")
            endif()
          endforeach()
        endif()
      endforeach()
      set(_todo ${_next})
      math(EXPR _depth "${_depth} + 1")
    endwhile()
    set(${out} ${_found} PARENT_SCOPE)
  endfunction()
  _cvc_import_libs(_cvc_delay_libs CURL::libcurl OpenSSL::SSL OpenSSL::Crypto
                   ImageMagick::Magick++ ImageMagick::MagickCore)
  foreach(_l IN LISTS ImageMagick_LIBRARIES CURL_LIBRARIES)
    if(_l MATCHES "\\.[lL][iI][bB]$" AND EXISTS "${_l}")
      list(APPEND _cvc_delay_libs "${_l}")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _cvc_delay_libs)
  foreach(_l IN LISTS _cvc_delay_libs)
    execute_process(COMMAND "${CMAKE_AR}" /NOLOGO /LIST "${_l}"
                    OUTPUT_VARIABLE _members ERROR_QUIET RESULT_VARIABLE _r)
    string(REGEX MATCH "[^\r\n\\\\/]+\\.[dD][lL][lL]" _dll "${_members}")
    if(_r EQUAL 0 AND _dll)
      list(APPEND _cvc_delay_dlls "${_dll}")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _cvc_delay_dlls)
  foreach(_dll IN LISTS _cvc_delay_dlls)
    target_link_options(cvc PRIVATE "/DELAYLOAD:${_dll}")
  endforeach()
  target_link_libraries(cvc PRIVATE delayimp)
  message(STATUS "cvc: delay-loaded (ari-sandbox loads no user32 or gdi32): ${_cvc_delay_dlls}")
endif()

# Generate config.h
# cvc::nav policy data dir, baked into config.h so a default-installed build finds
# $PREFIX/share/cvc/nav/coef_mlp.cvcnav (a relocated install falls back to a path
# relative to the loaded library — see coef_mlp::default_weights_path).
if(IS_ABSOLUTE "${CMAKE_INSTALL_DATADIR}")
  set(CVC_NAV_DATADIR "${CMAKE_INSTALL_DATADIR}/cvc/nav")
else()
  set(CVC_NAV_DATADIR "${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/cvc/nav")
endif()

# Use PROJECT_BINARY_DIR (not CMAKE_BINARY_DIR) so the generated header lands
# under libcvc's own build tree when consumed via FetchContent/add_subdirectory.
# Downstream projects can then add ${libcvc_BINARY_DIR}/inc to their include path.
configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/../../inc/cvc/core/config.h.cmake
  ${PROJECT_BINARY_DIR}/inc/cvc/core/config.h
)

# Install a navigation policy to the canonical location when one is supplied
# (trained + exported from GRL-SNAM via coef_export.py). Optional: an app can
# always pass an explicit path to coef_mlp::load / sim_world.
# Default to the reference policy shipped in the tree (exported from GRL-SNAM's
# CoefMLP; retrain + re-export via grl_snam/tools/coef_train.py). A build can
# override -DCVC_NAV_WEIGHTS_FILE=<path> to install its own trained policy.
if(NOT CVC_NAV_WEIGHTS_FILE AND EXISTS "${PROJECT_SOURCE_DIR}/share/cvc/nav/coef_mlp.cvcnav")
  set(CVC_NAV_WEIGHTS_FILE "${PROJECT_SOURCE_DIR}/share/cvc/nav/coef_mlp.cvcnav")
endif()
if(CVC_NAV_WEIGHTS_FILE)
  install(FILES "${CVC_NAV_WEIGHTS_FILE}"
    DESTINATION ${CMAKE_INSTALL_DATADIR}/cvc/nav RENAME coef_mlp.cvcnav COMPONENT libcvc)
  message(STATUS "cvc::nav: installing policy ${CVC_NAV_WEIGHTS_FILE} -> share/cvc/nav/coef_mlp.cvcnav")
endif()

# The pure-C++ nav swarm / trainer / material demos live in examples/nav/ with the
# rest of the demos (built with -DCVC_BUILD_CVCGL=ON -DCVC_BUILD_EXAMPLES=ON,
# targets nav_swarm_demo / nav_train_demo / nav_material_demo).

# Headless L-system / world-generation CLIs (GL-free). cvc-lsys derives and
# renders .lsys recipes to SVG/OFF; cvc-worldgen (added with cvc::world) builds
# occupancy/material bundles. Both link only cvc::cvc.
option(CVC_BUILD_LSYS_TOOLS "Build the cvc-lsys / cvc-worldgen headless tools" ON)
if(CVC_BUILD_LSYS_TOOLS)
  add_executable(cvc-lsys ${CMAKE_CURRENT_SOURCE_DIR}/tools/cvc_lsys_main.cpp)
  target_link_libraries(cvc-lsys PRIVATE cvc)
  target_compile_features(cvc-lsys PRIVATE cxx_std_17)
  add_executable(cvc-worldgen ${CMAKE_CURRENT_SOURCE_DIR}/tools/cvc_worldgen_main.cpp)
  target_link_libraries(cvc-worldgen PRIVATE cvc)
  target_compile_features(cvc-worldgen PRIVATE cxx_std_17)
  # cvc-lod-bake caches a mesh's LOD pyramid in a scene.cvch5 (needs the HDF5 store).
  if(CVC_USING_HDF5)
    add_executable(cvc-lod-bake ${CMAKE_CURRENT_SOURCE_DIR}/tools/cvc_lod_bake_main.cpp)
    target_link_libraries(cvc-lod-bake PRIVATE cvc)
    target_include_directories(cvc-lod-bake PRIVATE ${HDF5_INCLUDE_DIRS})
    target_compile_features(cvc-lod-bake PRIVATE cxx_std_17)
  endif()
endif()

# The Ariadne conference RELAY moved to src/arisrv (the `arisrv` target, wired from
# src/CMakeLists.txt when CVC_ENABLE_GRPC is on). Its planes are gRPC; with CVC_ENABLE_WS it also
# takes browser clients over WebSocket, bridged onto them.

# Windows-specific batch file
if(WIN32)
  file(TO_NATIVE_PATH "${Boost_LIBRARY_DIRS}" BOOST_LOCATION)
  file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" BINARIES_LOCATION)
  configure_file(
    libcvc.bat.cmake
    ${CMAKE_BINARY_DIR}/libcvc.bat
  )
endif()

# physics_replay_test, the native <-> wasm replay gate (the vehicle-physics plan's P7): replays
# tests/data/physics_replay_trace.json and requires every step's state_hash. A plain main()
# (googletest has no wasm build), so a wasm build can have it without the test tree:
# CVC_BUILD_PHYSICS_REPLAY builds it with CVC_BUILD_TESTS off, and node runs it
# (`node physics_replay_test.js <trace>`, ci.yml's physics-wasm job).
option(CVC_BUILD_PHYSICS_REPLAY "Build physics_replay_test even with CVC_BUILD_TESTS off (the wasm replay gate)" OFF)
set(CVC_PHYSICS_REPLAY_TRACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/physics_replay_trace.json")
# plant_gate_test, the determinism gate per vehicle plant as a client runs it (ARIADNE_WORLDS.md
# sections 5 and 18.7), built and run beside it: its trace, recorded once.
set(CVC_PLANT_GATE_TRACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/plant_gate_trace.json")
# arena_gate_test, the Tierwall kernel's determinism gate (ARIADNE_CANVAS_CV10.md 7.8, BK1), built
# and run beside them: its trace, the chain of every step's hash at 60, 120 and 240 Hz every 120
# ticks, recorded once (`arena_gate_test --record <trace>`).
set(CVC_ARENA_GATE_TRACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/arena_gate_trace.json")
function(cvc_setup_physics_replay target)
  target_link_libraries(${target} PRIVATE cvc)
  target_compile_features(${target} PRIVATE cxx_std_17)
  if(EMSCRIPTEN)
    # node reads the trace from the host's file system, and the process exits with main's
    # status.
    target_link_options(${target} PRIVATE -sNODERAWFS=1 -sEXIT_RUNTIME=1
      -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4mb)
    # Threaded (wasm-mt), main runs on a pthread, so the cvc::app's workers can start while it
    # waits. Single-threaded (wasm, the gh-pages gallery's flavor) there are no workers, Jolt runs
    # its single-threaded job system, and Emscripten refuses PROXY_TO_PTHREAD without -pthread.
    # The -pthread test is the cvc_igl one above: CVC_WASM_PTHREADS, or -pthread in the flags.
    if(CVC_WASM_PTHREADS OR "${CMAKE_CXX_FLAGS}" MATCHES "(^| )-pthread($| )")
      target_link_options(${target} PRIVATE -sPROXY_TO_PTHREAD=1)
    endif()
  endif()
endfunction()

# world_identity_golden_test, the cross-platform world gate (docs/roadmap/WORLD_IDENTITY.md
# section 4.4, WI2): generates each spec in tests/data/world_identity_golden.json and requires its
# id and per-layer digests. A plain main() for the same reason as physics_replay_test:
# CVC_BUILD_WORLD_GOLDEN builds it with CVC_BUILD_TESTS off, and node runs it (ci.yml's world-wasm
# job). `cmake --build <build> --target world_identity_goldens` records the goldens again.
option(CVC_BUILD_WORLD_GOLDEN "Build world_identity_golden_test even with CVC_BUILD_TESTS off (the wasm world gate)" OFF)
set(CVC_WORLD_IDENTITY_GOLDEN "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/world_identity_golden.json")
function(cvc_setup_world_golden target)
  target_link_libraries(${target} PRIVATE cvc)
  target_compile_features(${target} PRIVATE cxx_std_17)
  target_compile_definitions(${target} PRIVATE
    CVC_WORLD_IDENTITY_GOLDEN="${CVC_WORLD_IDENTITY_GOLDEN}")
  if(EMSCRIPTEN)
    # As physics_replay_test: the goldens and inputs from the host's file system, main's status
    # as the process's, and main on a pthread in a threaded build.
    target_link_options(${target} PRIVATE -sNODERAWFS=1 -sEXIT_RUNTIME=1
      -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4mb)
    if(CVC_WASM_PTHREADS OR "${CMAKE_CXX_FLAGS}" MATCHES "(^| )-pthread($| )")
      target_link_options(${target} PRIVATE -sPROXY_TO_PTHREAD=1)
    endif()
  else()
    add_custom_target(world_identity_goldens
      COMMAND ${target} --record "${CVC_WORLD_IDENTITY_GOLDEN}"
      DEPENDS ${target}
      COMMENT "Recording tests/data/world_identity_golden.json again"
      VERBATIM)
  endif()
endfunction()

# permissive_libs_test (plain main()): the permissive geometry libraries' smoke test (Qhull,
# Clipper2, CDT, Shewchuk's predicates; tests/permissive_libs_test.cpp). Under ctest natively,
# and under node as wasm-mt in ci.yml's permissive-wasm job, built there with
# CVC_BUILD_PERMISSIVE_SMOKE and without the gtest suites. It links cvc, so it compiles with the
# flags libcvc's own geometry code gets. main runs on a pthread (PROXY_TO_PTHREAD) so it can
# join the threads it starts, and every wasm thread gets a 4 MB stack (the default is 64 KB).
function(cvc_setup_permissive_libs_test target)
  target_link_libraries(${target} PRIVATE cvc cvc_permissive_geometry)
  if(TARGET Threads::Threads)
    target_link_libraries(${target} PRIVATE Threads::Threads)
  endif()
  target_compile_features(${target} PRIVATE cxx_std_17)
  if(EMSCRIPTEN)
    target_link_options(${target} PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sPROXY_TO_PTHREAD=1 -sSTACK_SIZE=4mb)
  endif()
endfunction()
option(CVC_BUILD_PERMISSIVE_SMOKE "Build permissive_libs_test without the test suites (the wasm-mt smoke run)" OFF)

# The VolumeRover ports' tests on their own (tests/port_tests.cmake): googletest binaries a wasm-mt
# build makes with CVC_BUILD_TESTS off, for node to run (ci.yml's `ports (wasm-mt, node)` lane).
# googletest comes from CMAKE_PREFIX_PATH or is built from source (CMake/SetupGTest.cmake).
option(CVC_BUILD_PORT_TESTS "Build the VolumeRover ports' tests even with CVC_BUILD_TESTS off (the wasm-mt ports lane)" OFF)

# ariadne_wasm_browser_test: WebAssembly guests on the browser backend (src/ariadne_wasm,
# browser_runtime.cpp; docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §8.5, G2), a googletest binary a
# plain-wasm (single-threaded) Emscripten build makes with CVC_BUILD_TESTS off, for node to run
# (ci.yml's `wasm-guests (wasm, node)` job). googletest is built from source (CMake/SetupGTest.cmake),
# and the transformed test guests are embedded at /guests. The documents' files are MEMFS's. Natively
# the same file is ariadne_wasm_transform_test, on wasmtime (tests/CMakeLists.txt).
option(CVC_BUILD_WASM_GUEST_TESTS "Build ariadne_wasm_browser_test even with CVC_BUILD_TESTS off (Emscripten: the wasm guests' node lane)" OFF)

# Add unit tests if enabled
if(CVC_BUILD_TESTS)
  if(CVC_BUILD_WASM_GUEST_TESTS)
    message(WARNING "CVC_BUILD_WASM_GUEST_TESTS builds ariadne_wasm_browser_test only with "
                    "CVC_BUILD_TESTS off: with the tests on it is ignored")
  endif()
  add_subdirectory(tests)
else()
  if(CVC_BUILD_PHYSICS_REPLAY)
    add_executable(physics_replay_test tests/physics_replay.cpp)
    cvc_setup_physics_replay(physics_replay_test)
    add_executable(plant_gate_test tests/plant_gate.cpp)
    cvc_setup_physics_replay(plant_gate_test)
    add_executable(arena_gate_test tests/arena_gate_test.cpp)
    cvc_setup_physics_replay(arena_gate_test)
  endif()
  if(CVC_BUILD_WORLD_GOLDEN)
    add_executable(world_identity_golden_test tests/world_identity_golden_test.cpp)
    cvc_setup_world_golden(world_identity_golden_test)
  endif()
  if(CVC_BUILD_PERMISSIVE_SMOKE)
    add_executable(permissive_libs_test tests/permissive_libs_test.cpp)
    cvc_setup_permissive_libs_test(permissive_libs_test)
  endif()
  if(CVC_BUILD_PORT_TESTS)
    include(SetupGTest)
    cvc_setup_gtest()
    include(${CMAKE_CURRENT_SOURCE_DIR}/tests/port_tests.cmake)
  endif()
  if(CVC_BUILD_WASM_GUEST_TESTS)
    if(NOT EMSCRIPTEN)
      message(FATAL_ERROR "CVC_BUILD_WASM_GUEST_TESTS is for an Emscripten build; natively, "
                          "CVC_BUILD_TESTS builds the same file as ariadne_wasm_transform_test")
    endif()
    include(SetupGTest)
    cvc_setup_gtest()
    include("${PROJECT_SOURCE_DIR}/src/ariadne_wasm/ariadne_wasm.cmake")
    add_executable(ariadne_wasm_browser_test tests/ariadne_wasm_browser_test.cpp)
    cvc_ariadne_wasm_host(ariadne_wasm_browser_test)
    cvc_ariadne_wasm_test_guests(ariadne_wasm_browser_test)
    target_link_libraries(ariadne_wasm_browser_test PRIVATE cvc GTest::gtest GTest::gtest_main)
    target_compile_features(ariadne_wasm_browser_test PRIVATE cxx_std_20)
    # The process exits with main's status. -sFETCH: Ariadne links cvc::net's fetch backend.
    target_link_options(ariadne_wasm_browser_test PRIVATE -sEXIT_RUNTIME=1
      -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4mb -sFETCH=1)
    # ARIADNE_SHELL.md 4.13 (SH16): the shell's settings in the page's localStorage, across a
    # reload: two node processes on one --localstorage-file (ci.yml's wasm-guests job).
    add_executable(ariadne_saved_settings_web_test tests/ariadne_saved_settings_web_test.cpp)
    target_link_libraries(ariadne_saved_settings_web_test PRIVATE cvc GTest::gtest
      GTest::gtest_main)
    target_compile_features(ariadne_saved_settings_web_test PRIVATE cxx_std_20)
    target_link_options(ariadne_saved_settings_web_test PRIVATE -sEXIT_RUNTIME=1
      -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4mb -sFETCH=1)
    # A relay byte stream's end-to-end encryption (RELAY_STREAMS.md §2.2, X9) as a page runs it:
    # libsodium's key exchange and secretstream, and the device keys' signatures (OpenSSL).
    add_executable(relay_stream_e2ee_test tests/relay_stream_e2ee_test.cpp)
    target_link_libraries(relay_stream_e2ee_test PRIVATE cvc GTest::gtest GTest::gtest_main)
    target_compile_features(relay_stream_e2ee_test PRIVATE cxx_std_20)
    target_link_options(relay_stream_e2ee_test PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=4mb -sFETCH=1)
    # A call's frames (ARIADNE_CALLS.md §4, CR3) as a page seals and opens them: the known answers
    # (computed apart from libcvc) and a sender key's wrap, through the page's libsodium.
    add_executable(call_frame_test tests/call_frame_test.cpp)
    target_link_libraries(call_frame_test PRIVATE cvc GTest::gtest GTest::gtest_main)
    target_compile_features(call_frame_test PRIVATE cxx_std_20)
    target_link_options(call_frame_test PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=4mb -sFETCH=1)
    # The arena under a holon and under world_worker (ARIADNE_CANVAS_CV10.md, BK3a) in a build
    # with neither Jolt nor threads. Natively, CTest's arena_world_test.
    add_executable(arena_world_test tests/arena_world_test.cpp)
    target_link_libraries(arena_world_test PRIVATE cvc GTest::gtest GTest::gtest_main)
    target_compile_features(arena_world_test PRIVATE cxx_std_20)
    target_link_options(arena_world_test PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=4mb -sFETCH=1)
    # A document's arena played alone, and its player's input (ARIADNE_CANVAS_CV10.md, BK3b), in
    # the same build. Natively, CTest's arena_host_test, which has the runtime's cases too
    # (arena_host_runtime_test.cpp), and arena_player_test.
    add_executable(arena_host_test tests/arena_host_test.cpp)
    target_link_libraries(arena_host_test PRIVATE cvc GTest::gtest GTest::gtest_main)
    target_compile_features(arena_host_test PRIVATE cxx_std_20)
    target_link_options(arena_host_test PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=4mb -sFETCH=1)
    add_executable(arena_player_test tests/arena_player_test.cpp)
    target_link_libraries(arena_player_test PRIVATE cvc GTest::gtest GTest::gtest_main)
    target_compile_features(arena_player_test PRIVATE cxx_std_20)
    target_link_options(arena_player_test PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=4mb -sFETCH=1)
  endif()
endif()

# image_magick_roundtrip_test, the wasm ImageMagick gate: the coders behind every extension
# magick_image_io claims, and TIFF / WEBP round trips that only Magick can do. A plain main()
# for the same reason as physics_replay_test; node runs it (`node
# image_magick_roundtrip_test.js`, ci.yml's ari-wasm job). Natively, image_test covers this.
# state_exec_wasm_smoke: with-lock where there are no threads (locks plan L1.12), a plain main()
# that prints STATE_EXEC_WASM_OK; node runs it in ci.yml's ari-wasm job (no pthreads).
# cgal_ab_test: libcvc's permissive geometry A/B against the CGAL code it replaced
# (tools/cgal_ab/README.md). libcvc never links CGAL; this test does, so as built it is GPL-3+ and
# is never installed or packaged. Only on request, and only natively (ci.yml's cgal-ab job).
# It also has the VolumeRover ports' rows (cgal_ab_permissive.cpp: Qhull, Clipper2, CDT and
# Shewchuk's predicates against the CGAL packages they replace), so it needs all four packages.
option(CVC_BUILD_CGAL_AB "Build cgal_ab_test, the A/B of libcvc's permissive geometry against CGAL (needs CGAL, Qhull, Clipper2, CDT, Shewchuk's predicates)" OFF)
if(CVC_BUILD_CGAL_AB)
  find_package(CGAL CONFIG REQUIRED)
  if(NOT CVC_WITH_QHULL OR NOT CVC_WITH_CLIPPER2 OR NOT CVC_WITH_CDT OR NOT CVC_WITH_SHEWCHUK)
    message(FATAL_ERROR "cgal_ab_test compares Qhull, Clipper2, CDT and Shewchuk's predicates "
      "with CGAL, so it needs all four packages (CVC_WITH_QHULL=${CVC_WITH_QHULL}, "
      "CVC_WITH_CLIPPER2=${CVC_WITH_CLIPPER2}, CVC_WITH_CDT=${CVC_WITH_CDT}, "
      "CVC_WITH_SHEWCHUK=${CVC_WITH_SHEWCHUK})")
  endif()
  set(_cvc_ab ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/cgal_ab)
  add_executable(cgal_ab_test ${_cvc_ab}/cgal_ab.cpp ${_cvc_ab}/cgal_ab_permissive.cpp
    ${_cvc_ab}/cgal_ab_qhull.cpp ${_cvc_ab}/cgal_ab_planar.cpp)
  target_link_libraries(cgal_ab_test PRIVATE cvc cvc_permissive_geometry CGAL::CGAL)
  target_compile_features(cgal_ab_test PRIVATE cxx_std_17)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(cgal_ab_test PRIVATE -frounding-math) # CGAL's interval arithmetic
  endif()
endif()

option(CVC_BUILD_STATE_EXEC_WASM_SMOKE "Build state_exec_wasm_smoke (with-lock without threads)" OFF)
if(CVC_BUILD_STATE_EXEC_WASM_SMOKE)
  add_executable(state_exec_wasm_smoke tests/state_exec_wasm_smoke.cpp)
  target_link_libraries(state_exec_wasm_smoke PRIVATE cvc)
  target_compile_features(state_exec_wasm_smoke PRIVATE cxx_std_20)
  if(EMSCRIPTEN)
    target_link_options(state_exec_wasm_smoke PRIVATE -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
      -sSTACK_SIZE=2mb)
  endif()
endif()
option(CVC_BUILD_IMAGE_MAGICK_ROUNDTRIP "Build image_magick_roundtrip_test (the wasm ImageMagick run-time gate)" OFF)
if(CVC_BUILD_IMAGE_MAGICK_ROUNDTRIP)
  add_executable(image_magick_roundtrip_test tests/image_magick_roundtrip.cpp)
  target_link_libraries(image_magick_roundtrip_test PRIVATE cvc)
  target_compile_features(image_magick_roundtrip_test PRIVATE cxx_std_17)
  if(EMSCRIPTEN)
    # The process exits with main's status; the images go through MEMFS's /tmp.
    target_link_options(image_magick_roundtrip_test PRIVATE -sEXIT_RUNTIME=1
      -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2mb)
  endif()
endif()
