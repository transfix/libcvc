/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// volume.materials in the DSL. See inc/cvc/volume/material_classes_intrinsics.h.

#include <cstdint>
#include <cvc/ariadne/ariadne.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/volume/material_classes.h>
#include <cvc/volume/material_classes_intrinsics.h>
#include <cvc/volume/volume.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace se = state_exec;

se::value_t material_classes_value(material_classes &&r) {
  auto labels = std::make_shared<se::data_object>();
  labels->payload = std::move(r.labels);
  labels->type_name = "cvc::volume";
  se::value_t roles_value; // nil without CT roles
  if (r.role_labels) {
    auto rl = std::make_shared<se::data_object>();
    rl->payload = std::move(r.role_labels);
    rl->type_name = "cvc::volume";
    roles_value = se::value_t(std::move(rl));
  }
  std::vector<se::value_t> classes, ranges, initial;
  for (material_class &c : r.classes)
    classes.push_back(se::make_dict({
        {"mean", se::value_t(c.mean)},
        {"sigma", se::value_t(c.sigma)},
        {"weight", se::value_t(c.weight)},
        {"lo", se::value_t(c.lo)},
        {"hi", se::value_t(c.hi)},
        {"member_lo", se::value_t(c.member_lo)},
        {"member_hi", se::value_t(c.member_hi)},
        {"voxels", se::value_t(std::int64_t(c.voxels))},
        {"role", se::value_t(std::move(c.role))},
    }));
  for (material_role_range &rr : r.role_ranges)
    ranges.push_back(se::make_dict({{"role", se::value_t(std::move(rr.role))},
                                    {"lo", se::value_t(rr.lo)},
                                    {"hi", se::value_t(rr.hi)}}));
  for (double m : r.initial_means)
    initial.push_back(se::value_t(m));
  return se::make_dict({
      {"labels", se::value_t(std::move(labels))},
      {"role_labels", std::move(roles_value)},
      {"classes", se::make_list(std::move(classes))},
      {"role_ranges", se::make_list(std::move(ranges))},
      {"roles", se::value_t(std::move(r.roles))},
      {"init", se::value_t(std::move(r.init))},
      {"initial_means", se::make_list(std::move(initial))},
      {"seeds", se::value_t(std::int64_t(r.seeds))},
      {"iterations", se::value_t(r.iterations)},
      {"converged", se::value_t(r.converged)},
  });
}

job_op material_classes_op(sliced_threading threading) {
  job_op op = make_job_op<material_params, material_classes>(
      "volume.materials", 1,
      [](const job_call &c, const material_params &p) {
        return material_job(c.input_as<volume>(0), p);
      },
      [](material_classes &&r) { return material_classes_value(std::move(r)); },
      [](const job_call &c, const material_params &) {
        const std::string *path = std::get_if<std::string>(&c.input(0).v);
        return path ? *path : std::string("a volume");
      });
  op.threading = threading;
  return op;
}

void register_material_classes_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                          cvc::app &app) {
  register_job_op(env, ictx, app, material_classes_op());
  register_job_intrinsics(env, app);
}

void install_material_classes_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.volume-materials",
      [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_material_classes_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
