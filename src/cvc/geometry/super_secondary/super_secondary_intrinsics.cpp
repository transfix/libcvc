/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// super-secondary.compute (cvc/geometry/super_secondary_intrinsics.h): super_secondary_job behind
// the generic job forms of cvc/core/job_intrinsics.h.

#include <cvc/ariadne/ariadne.h>
#include <cvc/geometry/super_secondary.h>
#include <cvc/geometry/super_secondary_intrinsics.h>
#include <cvc/geometry/super_secondary_params.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace se = state_exec;

geometry super_secondary_all(const std::vector<geometry> &segments) {
  geometry all;
  for (const geometry &g : segments) {
    const auto base = geometry::index_t(all.points().size());
    const geometry::points_t &p = g.const_points();
    const geometry::colors_t &c = g.const_colors();
    all.points().insert(all.points().end(), p.begin(), p.end());
    for (std::size_t i = 0; i < p.size(); ++i)
      all.colors().push_back(i < c.size() ? c[i] : geometry::color_t{{1.0, 1.0, 1.0}});
    for (const geometry::tri_t &t : g.const_tris())
      all.tris().push_back(geometry::tri_t{{t[0] + base, t[1] + base, t[2] + base}});
  }
  return all;
}

namespace {

// As a dataset holds a geometry (data.cpp's mesh decoder), so data-put can put it in one and a
// scene node draw it from there.
se::value_t geometry_object(geometry &&g) {
  auto obj = std::make_shared<se::data_object>();
  obj->payload = std::shared_ptr<const geometry>(std::make_shared<const geometry>(std::move(g)));
  obj->type_name = "cvc::geometry";
  return se::value_t(std::move(obj));
}

} // namespace

job_op super_secondary_op(sliced_threading threading) {
  job_op op = make_job_op<super_secondary_params, super_secondary_result>(
      "super-secondary.compute", 1,
      [](const job_call &c, const super_secondary_params &p) {
        return super_secondary_job(*c.input_as<geometry>(0), p);
      },
      [](super_secondary_result &&r) {
        std::vector<se::value_t> warnings;
        for (std::string &w : r.warnings)
          warnings.push_back(se::value_t(std::move(w)));
        std::vector<se::value_t> features;
        for (const super_secondary_segment &f : r.features)
          features.push_back(se::make_dict({
              {"volume", se::value_t(f.volume)},
              {"cells", se::value_t(std::int64_t(f.cells))},
              {"maxima", se::value_t(std::int64_t(f.maxima))},
              {"shown", se::value_t(std::int64_t(f.shown))},
              {"color", se::make_list({se::value_t(f.color[0]), se::value_t(f.color[1]),
                                       se::value_t(f.color[2])})},
          }));
        const auto triangles = std::int64_t(r.surface.num_tris());
        const auto surface_points = std::int64_t(r.surface.num_points());
        const auto count = std::int64_t(r.features.size());
        const auto shown = std::int64_t(r.segments.size());
        geometry all = super_secondary_all(r.segments);
        std::vector<se::value_t> segments;
        for (geometry &g : r.segments)
          segments.push_back(geometry_object(std::move(g)));
        return se::make_dict({
            {"segments", se::make_list(std::move(segments))},
            {"all", geometry_object(std::move(all))},
            {"surface", geometry_object(std::move(r.surface))},
            {"triangles", se::value_t(triangles)},
            {"surface_points", se::value_t(surface_points)},
            {"count", se::value_t(count)},
            {"shown", se::value_t(shown)},
            {"points", se::value_t(std::int64_t(r.points))},
            {"duplicates", se::value_t(std::int64_t(r.duplicates))},
            {"robust_dropped", se::value_t(std::int64_t(r.robust_dropped))},
            {"cells", se::value_t(std::int64_t(r.cells))},
            {"inside_cells", se::value_t(std::int64_t(r.inside_cells))},
            {"segmented_cells", se::value_t(std::int64_t(r.segmented_cells))},
            {"features", se::make_list(std::move(features))},
            {"warnings", se::make_list(std::move(warnings))},
        });
      },
      [](const job_call &c, const super_secondary_params &) {
        const std::string *path = std::get_if<std::string>(&c.input(0).v);
        return path ? *path : std::string("a geometry");
      });
  op.threading = threading;
  return op;
}

void register_super_secondary_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                         cvc::app &app) {
  register_job_op(env, ictx, app, super_secondary_op());
  register_job_intrinsics(env, app);
}

void install_super_secondary_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.super-secondary",
      [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_super_secondary_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
