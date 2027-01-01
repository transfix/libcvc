/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// extensions.cpp — the cvcGL → Ariadne extension bundle (see extensions.h).

#include <cvc/geometry/contour_intrinsics.h>              // install_contour_intrinsics
#include <cvc/geometry/pocket_tunnel_intrinsics.h>        // install_pocket_tunnel_intrinsics
#include <cvc/geometry/secondary_structures_intrinsics.h> // install_secondary_structures_intrinsics
#include <cvc/geometry/skeleton_intrinsics.h>             // add_skeleton_intrinsics
#include <cvc/geometry/super_secondary_intrinsics.h>      // install_super_secondary_intrinsics
#include <cvc/geometry/surface_curation_intrinsics.h>     // install_surface_curation_intrinsics
#include <cvc/geometry/tight_cocone_intrinsics.h> // install_tight_cocone_intrinsics
#include <cvc/geometry/tiler_intrinsics.h>        // add_tiler_intrinsics
#include <cvc/gl/ariadne/contour_lab_nodes.h>
#include <cvc/gl/ariadne/entity_view.h> // register_entity_node_types
#include <cvc/gl/ariadne/extensions.h>
#include <cvc/gl/ariadne/lsystem_nodes.h>
#include <cvc/gl/ariadne/mesh_nodes.h>
#include <cvc/gl/ariadne/molecule_nodes.h>
#include <cvc/gl/ariadne/ribbon_nodes.h>  // register_ribbon_node_types
#include <cvc/gl/ariadne/scene_realize.h> // register_default_shader_presets
#include <cvc/gl/ariadne/swarm_nodes.h>   // register_swarm_node_types
#include <cvc/gl/ariadne/vehicle_view.h>  // register_vehicle_preview_node
#include <cvc/gl/ariadne/volume_grid_nodes.h>
#include <cvc/gl/ariadne/volume_render_nodes.h>
#include <cvc/gl/ariadne/volume_slice_nodes.h>
#include <cvc/gl/ariadne/world_nodes.h>
#include <cvc/mol/molecule_intrinsics.h>            // install_molecule_intrinsics
#include <cvc/volume/hls_surface_intrinsics.h>      // install_hls_surface_intrinsics
#include <cvc/volume/level_set_intrinsics.h>        // install_level_set_intrinsics
#include <cvc/volume/material_classes_intrinsics.h> // install_material_classes_intrinsics
#include <cvc/volume/segmentation_intrinsics.h> // install_segmentation_intrinsics
#include <cvc/volume/volume_filter_intrinsics.h> // install_volume_filter_intrinsics
#include <cvc/volume/volume_grid_contour_intrinsics.h>

namespace cvc {
namespace gl {
namespace ariadne {

void register_cvcgl_extensions(cvc::app &app) {
  register_default_shader_presets(app); // "terrain_bump", "bark"
  register_lsystem_node_types(app);     // "forest_trees", …
  register_mesh_node_types(app);        // "mesh_lab", "fe_lab" (CVC_ENABLE_LIBIGL builds only)
  register_world_node_types(app);       // "generated_world"
  register_water_node_types(app);       // "water"
  register_boat_node_types(app);        // "boat"
  register_weather_node_types(app);     // "weather"
  register_vehicle_preview_node(app);   // "vehicle_preview"
  register_ribbon_node_types(app);      // "ribbon", "draped_link"
  register_volume_slice_node_type(app); // "volume_slice"
  register_volume_grid_node_type(app);  // "volume_grid" (after volume_slice: it holds three)
  cvc::install_segmentation_intrinsics(app); // segment.seeded, .critical-points, .surfaces
  cvc::install_grid_contour_intrinsics(app); // grid-contours.* in this app's documents' programs
  register_volume_render_node_type(app); // "volume_render" (vtk / volren / volslice, switchable)
  register_sdf_data_generator(app);     // data: { generate: sdf } (a volume the app holds)
  register_mesh_data_generator(app);    // data: { generate: mesh } (a mesh the app holds)
  cvc::install_volume_filter_intrinsics(app); // (volume.filter vol) in its documents' programs
  cvc::install_material_classes_intrinsics(app); // (volume.materials vol): EM material classes
  register_contour_lab_node_type(app);  // "contour_lab"
  cvc::install_contour_intrinsics(app); // (contours.info stack) in its documents' programs
  cvc::add_tiler_intrinsics(app);       // (tiler.tile stack) likewise: the contour tiler
  cvc::add_skeleton_intrinsics(app);    // (skeleton.compute g) likewise
  cvc::install_tight_cocone_intrinsics(app); // (cocone.tight g) in its documents' programs
  cvc::install_pocket_tunnel_intrinsics(app);        // (pocket-tunnel.compute g) likewise
  cvc::install_secondary_structures_intrinsics(app); // (secondary-structures.compute g) likewise
  cvc::install_surface_curation_intrinsics(app);     // (curation.compute g) likewise
  cvc::install_super_secondary_intrinsics(app);      // (super-secondary.compute g) likewise
  cvc::install_hls_surface_intrinsics(app);          // (hls.surface g), (mol.hls m) likewise
  cvc::install_level_set_intrinsics(app);            // (segment.level-set v) likewise
  register_swarm_node_types(app);       // "nav_swarm", "swarm_layer"
  register_entity_node_types(app);      // "entity_layer"
  register_molecule_node_type(app);     // "molecule" (cvc::mol views: spheres, sticks, cartoon)
  cvc::install_molecule_intrinsics(app); // mol.info, .f2d, the jobs and .dock-* in its documents
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
