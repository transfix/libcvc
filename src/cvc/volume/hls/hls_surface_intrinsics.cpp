/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// hls.surface and mol.hls (cvc/volume/hls_surface_intrinsics.h): hls_surface_job behind the generic
// job forms of cvc/core/job_intrinsics.h.

#include <cvc/ariadne/ariadne.h>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/molecule.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/hls_surface_intrinsics.h>
#include <cvc/volume/hls_surface_params.h>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace se = state_exec;

namespace {

// The molecule input i holds, or null when it holds something else.
std::shared_ptr<const mol::molecule> molecule_in(const job_call &c, std::size_t i) {
  const boost::any a = c.input_any(i);
  if (const mol::molecule *p = boost::any_cast<mol::molecule>(&a))
    return std::make_shared<const mol::molecule>(*p);
  if (const auto *p = boost::any_cast<std::shared_ptr<mol::molecule>>(&a))
    return *p;
  if (const auto *p = boost::any_cast<std::shared_ptr<const mol::molecule>>(&a))
    return *p;
  return nullptr;
}

std::unique_ptr<result_job<hls_surface_result>>
start(const job_call &c, const hls_surface_params &p, bool molecules_only) {
  if (std::shared_ptr<const mol::molecule> m = molecule_in(c, 0))
    return hls_surface_job(c.app(), *m, p);
  // The messages name the types themselves: typeid's names are mangled on some compilers.
  const boost::any a = c.input_any(0);
  if (molecules_only)
    throw std::invalid_argument(c.where(0) + " holds " + a.type().name() +
                                ", not a cvc::mol::molecule");
  const bool geometry_like = boost::any_cast<geometry>(&a) ||
                             boost::any_cast<std::shared_ptr<geometry>>(&a) ||
                             boost::any_cast<std::shared_ptr<const geometry>>(&a);
  if (!geometry_like)
    throw std::invalid_argument(c.where(0) + " holds " + a.type().name() +
                                ", not a cvc::geometry (points) or a cvc::mol::molecule (atoms)");
  return hls_surface_job(c.app(), *c.input_as<geometry>(0), p);
}

se::value_t to_value(hls_surface_result &&r) {
  const volume &v = r.field;
  std::vector<se::value_t> dims{se::value_t(std::int64_t(v.XDim())),
                                se::value_t(std::int64_t(v.YDim())),
                                se::value_t(std::int64_t(v.ZDim()))};
  // As a dataset holds a volume (data.cpp's volume decoder), so data-put can put it in one and a
  // scene node draw its isosurface from there.
  auto field = std::make_shared<se::data_object>();
  field->payload =
      std::shared_ptr<const volume>(std::make_shared<const volume>(std::move(r.field)));
  field->type_name = "cvc::volume";
  return se::make_dict({
      {"volume", se::value_t(std::move(field))},
      {"isovalue", se::value_t(r.isovalue)},
      {"source", se::value_t(std::string(to_string(r.source)))},
      {"inputs", se::value_t(std::int64_t(r.inputs))},
      {"iterations", se::value_t(std::int64_t(r.iterations))},
      {"dims", se::make_list(std::move(dims))},
      {"offset", se::value_t(r.offset)},
      {"min", se::value_t(r.min_value)},
      {"max", se::value_t(r.max_value)},
      {"band", se::value_t(r.band)},
      {"time", se::value_t(r.time)},
  });
}

job_op make_op(const char *name, bool molecules_only, sliced_threading threading) {
  job_op op = make_job_op<hls_surface_params, hls_surface_result>(
      name, 1,
      [molecules_only](const job_call &c, const hls_surface_params &p) {
        return start(c, p, molecules_only);
      },
      to_value,
      [molecules_only](const job_call &c, const hls_surface_params &) {
        const std::string *path = std::get_if<std::string>(&c.input(0).v);
        return path ? *path : std::string(molecules_only ? "a molecule" : "points or atoms");
      });
  op.threading = threading;
  return op;
}

} // namespace

job_op hls_surface_op(sliced_threading threading) {
  return make_op("hls.surface", false, threading);
}

job_op mol_hls_op(sliced_threading threading) { return make_op("mol.hls", true, threading); }

void register_hls_surface_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                     cvc::app &app) {
  register_job_op(env, ictx, app, hls_surface_op());
  register_job_op(env, ictx, app, mol_hls_op());
  register_job_intrinsics(env, app);
}

void install_hls_surface_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.hls", [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_hls_surface_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
