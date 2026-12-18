/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_VOLUME_CODEC_H__
#define __CVC_STATE_VOLUME_CODEC_H__

#include <cstddef>
#include <cstdint>
#include <cvc/core/namespace.h>
#include <cvc/state/state_codec_registry.h>
#include <string>
#include <vector>

namespace cvc {

class app;
class image;

// ----------------
// Volume / Geometry codec registration
// ----------------
// Registers encode/decode pairs for cvc::volume, cvc::geometry and
// cvc::image into a state_codec_registry so the distributed-state layer
// can serialize them into blob payloads.
//
// Wire format — cvc::volume (codec id "cvc.volume.v1"):
//   Header (little-endian):
//     magic[4]   = 'C','V','V','1'
//     xdim       = uint64
//     ydim       = uint64
//     zdim       = uint64
//     voxel_type = uint32 (data_type enum)
//     minx,miny,minz,maxx,maxy,maxz = double[6]
//     desc_len   = uint32
//     desc_bytes[desc_len]
//   Body:
//     raw voxel bytes (XDim*YDim*ZDim*voxelSize)
//
// Wire format — cvc::geometry (codec id "cvc.geometry.v1"):
//   Header (little-endian):
//     magic[4]     = 'C','V','G','1'
//     geom_type    = uint32 (geometry_type enum)
//     num_points   = uint64
//     num_normals  = uint64
//     num_colors   = uint64
//     num_tris     = uint64
//     num_quads    = uint64
//     num_tets     = uint64
//     num_hexs     = uint64
//     num_lines    = uint64
//   Body:
//     points[num_points]    — 3 x double each
//     normals[num_normals]  — 3 x double each
//     colors[num_colors]    — 3 x double each
//     tris[num_tris]        — 3 x uint64 each
//     quads[num_quads]      — 4 x uint64 each
//     tets[num_tets]        — 4 x uint64 each
//     hexs[num_hexs]        — 8 x uint64 each
//     lines[num_lines]      — 2 x uint64 each
//   Optional trailer (when the geometry has one face material per face):
//     tag[4]        = 'F','M','0','1'
//     count         = uint64 (num_tris + num_quads)
//     materials[count] — uint16 each, triangles first, then quads
//   Optional trailer (when it has one texture coordinate per vertex), after the face materials:
//     tag[4]        = 'U','V','0','1'
//     count         = uint64 (num_points)
//     uvs[count]    — 2 x double each
//   A reader that predates a trailer stops after the lines, so the id stays v1. Tangents and the
//   other per-vertex attributes do not cross.
//
// Wire format — cvc::image (codec id "cvc.image.v1"):
//   Header (little-endian):
//     magic[4]     = 'C','V','I','1'
//     format       = uint32 (image::pixel_format: GRAY, GRAY_ALPHA, RGB, RGBA)
//     channel_type = uint32 (image::data_type: u8, u16, f32)
//     width        = uint32
//     height       = uint32
//   Body:
//     pixels — width * height * bytes_per_pixel, row-major, top-left origin, densely packed
//
// What a sandbox process decodes for the data store crosses in three more (SH17d), each checked as
// the three above are (check_buffer):
//
// Wire format — cvc::point_classes (codec id "cvc.point_classes.v1"):
//   magic[4] = 'C','V','P','1'; count = uint64; per class: name (uint32 length, bytes), colour
//   (uint32 count, double each), radius = double, variable and timestep = int32, points = uint64,
//   then points x 3 int32 voxel indices (i, j, k).
//
// Wire format — cvc::contour_stack (codec id "cvc.contours.v1"):
//   magic[4] = 'C','V','C','1'; z_spacing, z_origin = double; components = uint64, per component
//   its name, colour (as above) and visible = uint32 (0 or 1); slices = uint64, per slice in
//   ascending index order: index = int32, z = double (NaN: the spacing gives it), groups = uint64,
//   per group in ascending name order: the component's name, polygons = uint64, per polygon:
//   vertices = uint64, then x, y = double per vertex.
//
// Wire format — cvc::height_field (codec id "cvc.height_field.v1"):
//   magic[4] = 'C','V','H','1'; rows, cols = uint32 (both 0: an empty one, else each at least 2);
//   x0, y0, dx, dy = double; rows * cols heights = float (row-major, row 0 first, NaN a hole);
//   materials = uint64 (0, or one per cell), then uint16 each.
//
// A model a sandbox process reads for a scene node's clips (SH17d-6d) crosses as a fourth:
//
// Wire format — cvc::model (codec id "cvc.model.v1"):
//   magic[4] = 'C','V','M','1'; metres_per_source_unit = double; the counts of materials, meshes,
//   nodes and clips = uint64 each. Each material: its name, base colour, metallic, roughness,
//   emissive and texture path (its picture does not cross). Each mesh: its name, material
//   (int32), its geometry as a cvc.geometry.v1 buffer (uint64 length, then the bytes), its skin
//   (bones, firsts, influences), its morph targets and rest weights. Each node: its name,
//   transform, meshes and children (int32 each). Each clip: its name, duration, node channels
//   (position, scale and rotation keys) and weights channels. state_volume_codec.cpp spells out
//   each field.
//
// Each encoder takes the object, or a shared_ptr to it (as the data store keeps one); each decoder
// returns the object.
//

// Register the volume, geometry, image, point class, contour, height field and model codecs on
// `registry`. Idempotent. A volume or geometry
// they decode belongs to `ctx`, which must outlive the registry's use (a shard passes its own app).
void register_volume_geometry_codecs(app &ctx, state_codec_registry &registry);

// The picture cvc.image.v1 bytes hold, as the registry's "cvc::image" codec decodes it, with no
// app (a picture belongs to none). Throws std::runtime_error for bytes that hold none.
image image_from_codec(const std::vector<unsigned char> &bytes);

// ----------------
// Buffer checks (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d)
// ----------------
// A buffer's bytes are checked before anything is allocated from them: the header's counts against
// the bytes that follow (overflow-safe), every index of a mesh below its vertex count, and the
// caps the caller gives. Each codec's decoder runs the check first, with no caps, so a forged
// header can never make it allocate more than its bytes hold. What a sandbox process sends is
// checked against sandbox_buffer_caps(), strictly.
struct buffer_caps {
  // Each 0: no cap of that kind (the bytes still bound it). max_vertices also bounds point classes'
  // points, contours' vertices, a height field's samples and the points a model draws;
  // max_triangles, a height field's two per cell and the triangles a model draws.
  std::uint64_t max_vertices = 0;  // a mesh's points
  std::uint64_t max_triangles = 0; // a mesh's triangles, a quad counting as two
  std::uint64_t max_voxels = 0;    // a volume's voxels
  std::uint64_t max_side = 0;      // a picture's width and height
  std::uint64_t max_pixels = 0;    // a picture's width * height
  std::uint64_t max_bytes = 0;     // what the decoded object holds
  // Also: normals and colours either none or one per vertex, finite vertices and bounds, no
  // minimum past its maximum, every volume and picture dimension at least 1, and no byte after
  // what the format holds.
  bool strict = false;
};

// SH17's caps for a buffer from a sandbox process (4.6's table): 16 Mi vertices, 32 Mi triangles,
// 1024^3 voxels, 8192 px a side and 40 MP (image_decode_limits'), strict. No max_bytes: the replica
// weighs each buffer against what is left of the mount's memory cap (MountWriteGate::added_bytes).
buffer_caps sandbox_buffer_caps();

struct buffer_check {
  std::string refusal;     // "" when the bytes may be decoded, else why not, in words
  std::uint64_t bytes = 0; // what the decoded object holds (when the check passes)
};

// Check `size` bytes at `data` as the codec registered under `type_name` ("cvc::volume",
// "cvc::geometry", "cvc::image", "cvc::point_classes", "cvc::contour_stack",
// "cvc::height_field" or "cvc::model") reads them. Reads only the bytes; never allocates from them
// (but for a name's bytes, which the buffer holds, and a model's one entry per mesh and node it
// counts). A model's check also holds its indices in range and its nodes to one tree, and caps
// what it draws: each node's meshes, summed.
// Thread-safe.
buffer_check check_buffer(const std::string &type_name, const unsigned char *data, std::size_t size,
                          const buffer_caps &caps = {});
// Whether check_buffer knows `type_name`, and the type names it knows.
bool has_buffer_check(const std::string &type_name);
std::vector<std::string> buffer_check_types();

} // namespace cvc

#endif // __CVC_STATE_VOLUME_CODEC_H__
