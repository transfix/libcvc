/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// segment.level-set (cvc/volume/level_set_intrinsics.h): level_set_stepper behind the generic job
// forms of cvc/core/job_intrinsics.h, its labels so far published while it runs.

#include <cstdint>
#include <cvc/ariadne/ariadne.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/volume/level_set.h>
#include <cvc/volume/level_set_intrinsics.h>
#include <cvc/volume/level_set_params.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace se = state_exec;

namespace {

// As a dataset holds a volume (data.cpp's volume decoder), so data-put can put it in one.
se::value_t volume_value(std::shared_ptr<const volume> v) {
  auto d = std::make_shared<se::data_object>();
  d->payload = std::move(v);
  d->type_name = "cvc::volume";
  return se::value_t(std::move(d));
}

se::value_t to_value(level_set_result &&r) {
  std::vector<se::value_t> fields, counts, means;
  for (volume &f : r.fields)
    fields.push_back(volume_value(std::make_shared<const volume>(std::move(f))));
  for (std::size_t n : r.counts)
    counts.push_back(se::value_t(static_cast<std::int64_t>(n)));
  for (double m : r.means)
    means.push_back(se::value_t(m));
  return se::make_dict({
      {"labels", volume_value(std::make_shared<const volume>(std::move(r.labels)))},
      {"fields", se::make_list(std::move(fields))},
      {"counts", se::make_list(std::move(counts))},
      {"means", se::make_list(std::move(means))},
      {"mode", se::value_t(std::string(to_string(r.mode)))},
      {"iterations", se::value_t(std::int64_t(r.iterations))},
      {"changed", se::value_t(static_cast<std::int64_t>(r.changed))},
  });
}

// The run, shared by its job and the live labels' reader.
struct shared_stepper {
  std::shared_ptr<level_set_stepper> s;
  bool step(std::size_t budget) { return s->step(budget); }
  double progress() const { return s->progress(); }
  const char *phase() const { return s->phase(); }
  std::string status() const { return s->status(); }
  bool done() const { return s->done(); }
  void cancel() { s->cancel(); }
  level_set_result take() { return s->take(); }
};

} // namespace

job_op level_set_op(sliced_threading threading) {
  job_op op;
  op.name = "segment.level-set";
  op.inputs = 1;
  op.params =
      std::make_shared<const param_table_entry>(make_param_table_entry<level_set_params>(op.name));
  op.threading = threading;
  op.make = [name = op.name](const job_call &c) -> job_start {
    const param_result<level_set_params> p = params_from_value<level_set_params>(c.params());
    if (!p.ok())
      throw std::invalid_argument(name + ": " + p.message());
    auto s = std::make_shared<level_set_stepper>(c.app(), *c.input_as<volume>(0), p.value);
    std::shared_ptr<result_job<level_set_result>> job =
        make_result_job(std::make_unique<shared_stepper>(shared_stepper{s}));
    job_start js;
    const std::string *path = std::get_if<std::string>(&c.input(0).v);
    js.subject = path ? *path : std::string("a volume");
    js.result = [job] { return to_value(job->take_result()); };
    js.live = [s, seen = std::shared_ptr<const volume>()]() mutable -> std::optional<se::value_t> {
      std::shared_ptr<const volume> now = s->live_labels();
      if (!now || now == seen)
        return std::nullopt;
      seen = now;
      return volume_value(std::move(now));
    };
    js.job = std::move(job);
    return js;
  };
  return op;
}

void register_level_set_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                   cvc::app &app) {
  register_job_op(env, ictx, app, level_set_op());
  register_job_intrinsics(env, app);
}

void install_level_set_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.level_set",
      [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_level_set_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace cvc
