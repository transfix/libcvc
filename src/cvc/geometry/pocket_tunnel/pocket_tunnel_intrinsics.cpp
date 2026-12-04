/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// pocket-tunnel.compute (cvc/geometry/pocket_tunnel_intrinsics.h): pocket_tunnel_job behind the
// generic job forms of cvc/core/job_intrinsics.h.

#include <cvc/ariadne/ariadne.h>
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/pocket_tunnel_intrinsics.h>
#include <cvc/geometry/pocket_tunnel_params.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace se = state_exec;

job_op pocket_tunnel_op(sliced_threading threading) {
  job_op op = make_job_op<pocket_tunnel_params, pocket_tunnels>(
      "pocket-tunnel.compute", 1,
      [](const job_call &c, const pocket_tunnel_params &p) {
        return pocket_tunnel_job(*c.input_as<geometry>(0), p);
      },
      [](pocket_tunnels &&r) {
        std::vector<se::value_t> warnings;
        for (std::string &w : r.warnings)
          warnings.push_back(se::value_t(std::move(w)));
        std::vector<se::value_t> features;
        std::int64_t shown = 0;
        for (const pocket_feature &f : r.features) {
          shown += f.shown >= 0;
          features.push_back(se::make_dict({
              {"kind", se::value_t(std::string(to_string(f.kind)))},
              {"mouths", se::value_t(std::int64_t(f.mouths))},
              {"volume", se::value_t(f.volume)},
              {"cells", se::value_t(std::int64_t(f.cells))},
              {"maxima", se::value_t(std::int64_t(f.maxima))},
              {"shown", se::value_t(std::int64_t(f.shown))},
          }));
        }
        const auto triangles = std::int64_t(r.surface.num_tris());
        // As a dataset holds a geometry (data.cpp's mesh decoder), so data-put can put it in one
        // and a scene node draw it from there.
        auto surface = std::make_shared<se::data_object>();
        surface->payload =
            std::shared_ptr<const geometry>(std::make_shared<const geometry>(std::move(r.surface)));
        surface->type_name = "cvc::geometry";
        return se::make_dict({
            {"surface", se::value_t(std::move(surface))},
            {"triangles", se::value_t(triangles)},
            {"pockets", se::value_t(std::int64_t(r.pockets))},
            {"tunnels", se::value_t(std::int64_t(r.tunnels))},
            {"voids", se::value_t(std::int64_t(r.voids))},
            {"points", se::value_t(std::int64_t(r.points))},
            {"shown", se::value_t(shown)},
            {"features", se::make_list(std::move(features))},
            {"warnings", se::make_list(std::move(warnings))},
        });
      },
      [](const job_call &c, const pocket_tunnel_params &) {
        const std::string *path = std::get_if<std::string>(&c.input(0).v);
        return path ? *path : std::string("a geometry");
      });
  op.threading = threading;
  return op;
}

void register_pocket_tunnel_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                       cvc::app &app) {
  register_job_op(env, ictx, app, pocket_tunnel_op());
  register_job_intrinsics(env, app);
}

void install_pocket_tunnel_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.pocket-tunnel",
      [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_pocket_tunnel_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
