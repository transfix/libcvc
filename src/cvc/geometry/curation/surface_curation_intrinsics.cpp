/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// curation.compute (cvc/geometry/surface_curation_intrinsics.h): surface_curation_job behind the
// generic job forms of cvc/core/job_intrinsics.h.

#include <cvc/ariadne/ariadne.h>
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/surface_curation_intrinsics.h>
#include <cvc/geometry/surface_curation_params.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace se = state_exec;

job_op surface_curation_op(sliced_threading threading) {
  job_op op = make_job_op<surface_curation_params, surface_curation_result>(
      "curation.compute", 1,
      [](const job_call &c, const surface_curation_params &p) {
        return surface_curation_job(*c.input_as<geometry>(0), p);
      },
      [](surface_curation_result &&r) {
        std::vector<se::value_t> warnings;
        for (std::string &w : r.warnings)
          warnings.push_back(se::value_t(std::move(w)));
        std::vector<se::value_t> features;
        std::int64_t kept = 0;
        for (const curation_feature &f : r.features) {
          kept += f.kept;
          features.push_back(se::make_dict({
              {"kind", se::value_t(std::string(to_string(f.kind)))},
              {"mouths", se::value_t(std::int64_t(f.mouths))},
              {"volume", se::value_t(f.volume)},
              {"cells", se::value_t(std::int64_t(f.cells))},
              {"maxima", se::value_t(std::int64_t(f.maxima))},
              {"kept", se::value_t(f.kept)},
          }));
        }
        const auto triangles = std::int64_t(r.surface.num_tris());
        const auto surface_points = std::int64_t(r.surface.num_points());
        // As a dataset holds a geometry (data.cpp's mesh decoder), so data-put can put it in one
        // and a scene node draw it from there.
        auto surface = std::make_shared<se::data_object>();
        surface->payload =
            std::shared_ptr<const geometry>(std::make_shared<const geometry>(std::move(r.surface)));
        surface->type_name = "cvc::geometry";
        return se::make_dict({
            {"surface", se::value_t(std::move(surface))},
            {"triangles", se::value_t(triangles)},
            {"surface_points", se::value_t(surface_points)},
            {"pockets", se::value_t(std::int64_t(r.pockets))},
            {"tunnels", se::value_t(std::int64_t(r.tunnels))},
            {"voids", se::value_t(std::int64_t(r.voids))},
            {"filled", se::value_t(std::int64_t(r.filled))},
            {"kept", se::value_t(kept)},
            {"points", se::value_t(std::int64_t(r.points))},
            {"duplicates", se::value_t(std::int64_t(r.duplicates))},
            {"cells", se::value_t(std::int64_t(r.cells))},
            {"inside_cells", se::value_t(std::int64_t(r.inside_cells))},
            {"filled_cells", se::value_t(std::int64_t(r.filled_cells))},
            {"features", se::make_list(std::move(features))},
            {"warnings", se::make_list(std::move(warnings))},
        });
      },
      [](const job_call &c, const surface_curation_params &) {
        const std::string *path = std::get_if<std::string>(&c.input(0).v);
        return path ? *path : std::string("a geometry");
      });
  op.threading = threading;
  return op;
}

void register_surface_curation_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                          cvc::app &app) {
  register_job_op(env, ictx, app, surface_curation_op());
  register_job_intrinsics(env, app);
}

void install_surface_curation_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.curation", [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_surface_curation_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
