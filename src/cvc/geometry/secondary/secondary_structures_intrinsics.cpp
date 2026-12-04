/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// secondary-structures.compute and .select (cvc/geometry/secondary_structures_intrinsics.h):
// find_secondary_structures_job, and select_secondary_structures as a one-step job, behind the
// generic job forms of cvc/core/job_intrinsics.h.

#include <array>
#include <cvc/ariadne/ariadne.h>
#include <cvc/geometry/secondary_structures.h>
#include <cvc/geometry/secondary_structures_intrinsics.h>
#include <cvc/geometry/secondary_structures_params.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace se = state_exec;

namespace {

// A geometry as a dataset holds one (data.cpp's mesh decoder), so data-put can put it in one and a
// scene node draw it from there.
se::value_t geometry_object(geometry g) {
  auto obj = std::make_shared<se::data_object>();
  obj->payload = std::shared_ptr<const geometry>(std::make_shared<const geometry>(std::move(g)));
  obj->type_name = "cvc::geometry";
  return se::value_t(std::move(obj));
}

se::value_t point_list(const std::array<double, 3> &p) {
  return se::make_list({se::value_t(p[0]), se::value_t(p[1]), se::value_t(p[2])});
}

se::value_t number_list(const std::vector<double> &v) {
  std::vector<se::value_t> out;
  out.reserve(v.size());
  for (double x : v)
    out.push_back(se::value_t(x));
  return se::make_list(std::move(out));
}

se::value_t to_value(secondary_structures &&s) {
  std::vector<se::value_t> helices, sheets, warnings;
  for (const secondary_helix &h : s.helices)
    helices.push_back(se::make_dict({
        {"start", point_list(h.start)},
        {"end", point_list(h.end)},
        {"length", se::value_t(h.length)},
        {"radius", se::value_t(h.radius)},
        {"points", se::value_t(std::int64_t(h.points.size()))},
    }));
  for (const secondary_sheet &sh : s.sheets)
    sheets.push_back(se::make_dict({
        {"component", se::value_t(std::int64_t(sh.component))},
        {"area", se::value_t(sh.area)},
        {"polygons", se::value_t(std::int64_t(sh.polygons))},
    }));
  for (std::string &w : s.warnings)
    warnings.push_back(se::value_t(std::move(w)));
  const auto helix_count = std::int64_t(s.helices.size());
  const auto sheet_count = std::int64_t(s.sheets.size());
  auto skeleton = std::make_shared<se::data_object>();
  skeleton->payload = std::shared_ptr<const secondary_skeleton>(
      std::make_shared<const secondary_skeleton>(std::move(s.skeleton)));
  skeleton->type_name = "cvc::secondary_skeleton";
  return se::make_dict({
      {"helix_geometry", geometry_object(std::move(s.helix_geometry))},
      {"sheet_geometry", geometry_object(std::move(s.sheet_geometry))},
      {"skeleton_geometry", geometry_object(std::move(s.skeleton_geometry))},
      {"skeleton", se::value_t(std::move(skeleton))},
      {"helices", se::make_list(std::move(helices))},
      {"sheets", se::make_list(std::move(sheets))},
      {"helix_count", se::value_t(helix_count)},
      {"sheet_count", se::value_t(sheet_count)},
      {"helix_candidates", se::value_t(std::int64_t(s.helix_candidates))},
      {"sheet_candidates", se::value_t(std::int64_t(s.sheet_candidates))},
      {"helix_widths", number_list(s.helix_widths)},
      {"sheet_widths", number_list(s.sheet_widths)},
      {"warnings", se::make_list(std::move(warnings))},
  });
}

std::string subject_of(const job_call &c, const char *what) {
  const std::string *path = std::get_if<std::string>(&c.input(0).v);
  return path ? *path : std::string(what);
}

// select_secondary_structures as a job of one step: it is quick (the legacy GUI ran it whenever a
// slider moved), but a job runs it beside the frame and gives it the same keys as a compute.
class select_stepper {
public:
  select_stepper(cvc::app &app, std::shared_ptr<const secondary_skeleton> skeleton,
                 secondary_params params)
      : _app(&app), _skeleton(std::move(skeleton)), _params(params) {}
  bool step(std::size_t) {
    if (!_out)
      _out = select_secondary_structures(*_app, *_skeleton, _params);
    return true;
  }
  bool done() const { return _out.has_value(); }
  double progress() const { return _out ? 1.0 : 0.0; }
  const char *phase() const { return _out ? "done" : "selecting"; }
  secondary_structures take() { return std::move(*_out); }

private:
  cvc::app *_app;
  std::shared_ptr<const secondary_skeleton> _skeleton;
  secondary_params _params;
  std::optional<secondary_structures> _out;
};

} // namespace

job_op secondary_structures_op(sliced_threading threading) {
  job_op op = make_job_op<secondary_params, secondary_structures>(
      "secondary-structures.compute", 1,
      [](const job_call &c, const secondary_params &p) {
        return find_secondary_structures_job(c.app(), *c.input_as<geometry>(0), p);
      },
      [](secondary_structures &&s) { return to_value(std::move(s)); },
      [](const job_call &c, const secondary_params &) { return subject_of(c, "a geometry"); });
  op.threading = threading;
  return op;
}

job_op secondary_select_op(sliced_threading threading) {
  job_op op = make_job_op<secondary_params, secondary_structures>(
      "secondary-structures.select", 1,
      [](const job_call &c, const secondary_params &p) {
        return make_result_job(
            std::make_unique<select_stepper>(c.app(), c.input_as<secondary_skeleton>(0), p));
      },
      [](secondary_structures &&s) { return to_value(std::move(s)); },
      [](const job_call &c, const secondary_params &) { return subject_of(c, "a skeleton"); });
  op.threading = threading;
  return op;
}

void register_secondary_structures_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                              cvc::app &app) {
  register_job_op(env, ictx, app, secondary_structures_op());
  register_job_op(env, ictx, app, secondary_select_op());
  register_job_intrinsics(env, app);
}

void install_secondary_structures_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.secondary-structures",
      [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_secondary_structures_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
