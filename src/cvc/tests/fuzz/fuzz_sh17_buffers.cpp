/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_sh17_buffers: the buffers a sandbox process sends the shell (docs/roadmap/
// ARIADNE_SHELL_SH17.md 4.6, SH17d): a volume, a mesh, a picture, point classes, contours or a
// height field in its state codec, through
// check_buffer (as the write gate runs it, with the sandbox's caps, and without caps, as each
// decoder runs it first) and then the codec's decoder. The input's first byte picks the kind.
//
// What it holds, beyond not crashing: what the sandbox's check admits the lenient check admits too;
// the decoder throws for what the lenient check refuses and decodes what the sandbox's check
// admits; and what it decodes, encoded again, passes the sandbox's check.

#include "fuzz_harness.h"

#include <boost/any.hpp>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <exception>
#include <string>
#include <vector>

namespace {

const char *const kTypes[] = {"cvc::volume",        "cvc::geometry",      "cvc::image",
                              "cvc::point_classes", "cvc::contour_stack", "cvc::height_field"};
constexpr std::size_t kKinds = sizeof(kTypes) / sizeof(kTypes[0]);

void require(bool ok) {
  if (!ok)
    std::abort();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size < 1)
    return 0;
  const std::string type = kTypes[data[0] % kKinds];
  const std::vector<unsigned char> bytes(data + 1, data + size);

  const cvc::buffer_check lenient = cvc::check_buffer(type, bytes.data(), bytes.size());
  const cvc::buffer_check strict =
      cvc::check_buffer(type, bytes.data(), bytes.size(), cvc::sandbox_buffer_caps());
  require(!strict.refusal.empty() || lenient.refusal.empty());

  cvc::app app; // an app of its own each time: no state outlives an input (and no singleton)
  cvc::state_codec_registry reg;
  cvc::register_volume_geometry_codecs(app, reg);
  boost::any decoded;
  try {
    decoded = reg.decode(type, bytes);
  } catch (const std::exception &) {
    require(!strict.refusal.empty()); // the decoder refuses no buffer the sandbox admits
    return 0;
  }
  require(lenient.refusal.empty());
  if (strict.refusal.empty()) {
    const std::vector<unsigned char> again = reg.encode(type, decoded);
    require(cvc::check_buffer(type, again.data(), again.size(), cvc::sandbox_buffer_caps())
                .refusal.empty());
  }
  return 0;
}

// A small volume, mesh (with normals, colours, quads, lines and face materials), picture, point
// classes, contour stack and height field, each led by the byte that picks its kind.
std::vector<std::string> cvc_fuzz_seeds() {
  cvc::app app;
  cvc::state_codec_registry reg;
  cvc::register_volume_geometry_codecs(app, reg);
  const auto seed = [&](char kind, const char *type, const boost::any &v) {
    const std::vector<unsigned char> b = reg.encode(type, v);
    return std::string(1, kind) + std::string(b.begin(), b.end());
  };
  std::vector<std::string> out;

  cvc::dimension d;
  d.xdim = 3;
  d.ydim = 2;
  d.zdim = 2;
  cvc::volume vol(app, d, cvc::Float, cvc::bounding_box(0, 0, 0, 1, 1, 1));
  vol.desc("seed");
  out.push_back(seed('\0', "cvc::volume", boost::any(vol)));

  cvc::geometry geo(app);
  geo.set_geometry_type(cvc::geometry::SURFACE_TRI);
  geo.points() = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}, {{1, 1, 0}}};
  geo.normals() = {{{0, 0, 1}}, {{0, 0, 1}}, {{0, 0, 1}}, {{0, 0, 1}}};
  geo.colors() = {{{1, 0, 0}}, {{0, 1, 0}}, {{0, 0, 1}}, {{1, 1, 1}}};
  geo.tris().push_back({{0, 1, 2}});
  geo.quads().push_back({{0, 1, 3, 2}});
  geo.lines().push_back({{0, 3}});
  geo.face_materials() = {1, 2};
  out.push_back(seed('\1', "cvc::geometry", boost::any(geo)));

  cvc::image picture(3, 2, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  out.push_back(seed('\2', "cvc::image", boost::any(picture)));

  cvc::point_classes pcs;
  pcs.add("seeds", 1, 2, 3);
  pcs.add("seeds", 4, 5, 6);
  pcs.add("bg", 0, 0, 0, 1, 2);
  out.push_back(seed('\3', "cvc::point_classes", boost::any(pcs)));

  cvc::contour_stack stack;
  stack.add(0, "a", {0, 0, 1, 0, 0, 1});
  stack.add(2, "a", {0, 0, 2, 0, 0, 2});
  stack.add(2, "b", {1, 1, 2, 1, 1, 2});
  stack.slices[2].z = 5.5;
  out.push_back(seed('\4', "cvc::contour_stack", boost::any(stack)));

  const cvc::height_field field(3, 2, 0.0, 0.0, 1.0, 2.0, {0, 1, 2, 3, 4, 5}, {7, 8});
  out.push_back(seed('\5', "cvc::height_field", boost::any(field)));
  return out;
}
