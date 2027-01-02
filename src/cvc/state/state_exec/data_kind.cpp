/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The host values the DSL knows by kind. See cvc/state/state_exec/data_kind.h.

#include <cstdint>
#include <cvc/geometry/geometry.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/mesh_value.h> // an array's name and length
#include <cvc/volume/volume.h>
#include <memory>
#include <string>
#include <utility>

namespace cvc::state_exec {

namespace {

// The object `payload` holds as a T, const or not; null when it holds something else.
template <class T> const T *held(const boost::any &payload) {
  if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&payload))
    return p->get();
  if (const auto *p = boost::any_cast<std::shared_ptr<T>>(&payload))
    return p->get();
  return nullptr;
}

// ", 12 tris" for 12, ", 1 tri" for 1, nothing for 0.
void count_of(std::string &out, std::uint64_t n, const char *one, const char *many) {
  if (n == 0)
    return;
  out += ' ';
  out += std::to_string(n);
  out += ' ';
  out += n == 1 ? one : many;
}

} // namespace

data_kind kind_of(const data_object &obj) {
  if (held<cvc::volume>(obj.payload))
    return data_kind::volume;
  if (held<cvc::geometry>(obj.payload))
    return data_kind::mesh;
  if (view_of(obj))
    return data_kind::mesh_view;
  return data_kind::other;
}

const mesh_view *view_of(const data_object &obj) {
  const auto *view = boost::any_cast<mesh_view>(&obj.payload);
  return view && view->mesh && held<cvc::geometry>(view->mesh->payload) ? view : nullptr;
}

data_object_ptr make_view(data_object_ptr mesh, std::uint8_t array) {
  auto obj = std::make_shared<data_object>();
  obj->payload = mesh_view{std::move(mesh), array};
  obj->type_name = "mesh-view";
  return obj;
}

const char *kind_name(data_kind kind) {
  switch (kind) {
  case data_kind::volume:
    return "volume";
  case data_kind::mesh:
    return "mesh";
  case data_kind::mesh_view:
    return "mesh-view";
  case data_kind::other:
    break;
  }
  return nullptr;
}

std::string data_object_text(const data_object &obj) {
  if (const cvc::volume *v = held<cvc::volume>(obj.payload))
    return "#<volume " + std::to_string(v->XDim()) + 'x' + std::to_string(v->YDim()) + 'x' +
           std::to_string(v->ZDim()) + ' ' + v->voxelTypeStr() + '>';
  if (const cvc::geometry *m = held<cvc::geometry>(obj.payload)) {
    std::string out =
        "#<mesh " + std::to_string(m->num_points()) + (m->num_points() == 1 ? " point" : " points");
    count_of(out, m->num_lines(), "line", "lines");
    count_of(out, m->num_tris(), "tri", "tris");
    count_of(out, m->num_quads(), "quad", "quads");
    count_of(out, m->num_tets(), "tet", "tets");
    count_of(out, m->num_hexs(), "hex", "hexes");
    return out + '>';
  }
  if (const mesh_view *view = view_of(obj))
    return std::string("#<mesh-view ") + mesh_array_name(view->array) + ' ' +
           std::to_string(mesh_view_length(*view)) + '>';
  return "<data_object:" + obj.type_name + ">";
}

data_object_ptr own_object(const data_object_ptr &obj) {
  if (const mesh_view *view = obj ? view_of(*obj) : nullptr)
    return make_view(own_object(view->mesh), view->array);
  return obj && kind_of(*obj) != data_kind::other ? std::make_shared<data_object>(*obj) : obj;
}

std::string payload_type_name(const boost::any &payload) {
  if (held<cvc::volume>(payload))
    return "cvc::volume";
  if (held<cvc::geometry>(payload))
    return "cvc::geometry";
  return payload.type().name();
}

} // namespace cvc::state_exec
