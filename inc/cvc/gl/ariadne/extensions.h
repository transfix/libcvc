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

// extensions.h — the single hook by which cvcGL contributes its functionality to Ariadne.
//
// The Ariadne registries (scene node types, shader presets, program-lane intrinsics, …) are each
// app's own and populated by explicit host calls. Rather than make every host wire each one,
// cvcGL bundles everything it offers behind ONE call a host makes at setup. The generic
// ariadne_hello shell calls it, so a pure `.ari` document can use cvcGL's extended node types and
// shader effects with no bespoke host C++ — which is exactly what lets a demo collapse into a
// self-contained `.ari`.
//
// Today it installs the default shader presets (terrain_bump / bark), the L-system scene node
// types (forest_trees / …) and, on a CVC_ENABLE_LIBIGL build, the geometry-processing and
// finite-element node types (mesh_lab / fe_lab, mesh_nodes.h), the lines drawn from data
// (ribbon / draped_link, ribbon_nodes.h), the axis-aligned slice (volume_slice,
// volume_slice_nodes.h), VolumeGridRover's grid (volume_grid, volume_grid_nodes.h) with the
// segmentation intrinsics its documents use (segment.seeded, segment.critical-points and
// segment.surfaces, cvc/volume/segmentation_intrinsics.h) and its contours' intrinsics
// (grid-contours.*, cvc/volume/volume_grid_contour_intrinsics.h), the contour tiler (contour_lab,
// contour_lab_nodes.h), the sdf and mesh data generators, the volume.filter intrinsics
// (cvc/volume/volume_filter_intrinsics.h), the cocone.tight intrinsics
// (cvc/geometry/tight_cocone_intrinsics.h), the pocket-tunnel.compute, secondary-structures.*,
// curation.compute and super-secondary.compute intrinsics
// (cvc/geometry/pocket_tunnel_intrinsics.h, secondary_structures_intrinsics.h,
// surface_curation_intrinsics.h, super_secondary_intrinsics.h), and the hls.surface and mol.hls
// intrinsics (cvc/volume/hls_surface_intrinsics.h), and segment.level-set
// (cvc/volume/level_set_intrinsics.h), all on the app it is given: a second app has
// none of them until it is set up too. ariadne_hello and AriRuntime (so pycvc
// hosts) both call it.

#ifndef CVC_GL_ARIADNE_EXTENSIONS_H
#define CVC_GL_ARIADNE_EXTENSIONS_H

namespace cvc {
class app;
namespace gl {
namespace ariadne {

// Register all of cvcGL's Ariadne extensions for `app`. Idempotent; call once at host setup, before
// loading/realizing a document. A host that wants only a subset can call the individual registrars
// (register_default_shader_presets / register_lsystem_node_types / register_mesh_node_types)
// instead.
void register_cvcgl_extensions(cvc::app &app);

} // namespace ariadne
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_EXTENSIONS_H
