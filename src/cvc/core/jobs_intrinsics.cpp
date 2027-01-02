/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The job layer's DSL forms (inc/cvc/core/jobs.h, docs/ARIADNE_SPEC.md §11.7): jobs.submit,
// jobs.cancel, jobs.list, jobs.record, jobs.result and jobs.kinds. They are the same service a
// local app and the CLI use, so a document's pipeline and a client's call cannot drift apart.

#include <cvc/ariadne/ariadne.h>
#include <cvc/core/app.h>
#include <cvc/core/jobs.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h> // provider_affinity
#include <cvc/state/state_exec/types.h>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc {

namespace {

namespace se = cvc::state_exec;

const std::string &string_arg(std::span<const se::value_t> args, std::size_t i, const char *fn,
                              const char *what) {
  if (i >= args.size())
    throw se::dsl_error("TypeError",
                        std::string(fn) + ": takes " + what + " (argument " +
                            std::to_string(i + 1) + " is missing)",
                        "native");
  const std::string *s = std::get_if<std::string>(&args[i].v);
  if (!s)
    throw se::dsl_error("TypeError",
                        std::string(fn) + ": argument " + std::to_string(i + 1) + " is " + what,
                        "native");
  return *s;
}

// A dict's entry, or nil.
se::value_t dict_get(const se::value_t &v, const std::string &key) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    return se::value_t();
  for (const auto &kv : **d)
    if (kv.first == key)
      return kv.second;
  return se::value_t();
}

std::string dict_string(const se::value_t &v, const std::string &key) {
  const se::value_t e = dict_get(v, key);
  const std::string *s = std::get_if<std::string>(&e.v);
  return s ? *s : std::string();
}

// A record as a dict, as jobs.list and jobs.record hand it out.
se::value_t record_value(const job_record &r) {
  return se::make_dict({
      {"id", se::value_t(r.id)},
      {"kind", se::value_t(r.kind)},
      {"owner", se::value_t(r.owner)},
      {"room", se::value_t(r.room)},
      {"state", se::value_t(std::string(to_string(r.state)))},
      {"phase", se::value_t(r.phase)},
      {"progress", se::value_t(r.progress)},
      {"error", se::value_t(r.error)},
      {"summary", se::value_t(r.summary_text)},
      {"created", se::value_t(r.created_ms)},
      {"started", se::value_t(r.started_ms)},
      {"finished", se::value_t(r.finished_ms)},
      {"pages", se::value_t(static_cast<std::int64_t>(r.pages))},
      {"work_ms", se::value_t(r.work_ms)},
      {"pid", se::value_t(static_cast<std::int64_t>(r.pid))},
  });
}

} // namespace

void register_jobs_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                              cvc::app &app) {
  cvc::app *a = &app;
  se::intrinsics_context *ctx = &ictx;

  // (jobs.submit kind inputs... [params])     an id, at once
  // The inputs and the parameters are the kind's own, read as its op's forms read them; a
  // submission dict in place of the kind's name carries owner, room and an idempotency key.
  se::builtins::register_fn(
      env, "jobs.submit", [a, ctx](std::span<const se::value_t> args) -> se::value_t {
        if (args.empty())
          throw se::dsl_error("TypeError",
                              "jobs.submit: takes a kind's name, its inputs and its parameters",
                              "native");
        job_submission s;
        std::size_t first = 1;
        if (const std::string *name = std::get_if<std::string>(&args[0].v)) {
          s.kind = *name;
        } else if (std::get_if<se::dict_ptr>(&args[0].v)) {
          s.kind = dict_string(args[0], "kind");
          s.owner = dict_string(args[0], "owner");
          s.room = dict_string(args[0], "room");
          s.idempotency_key = dict_string(args[0], "key");
          if (s.kind.empty())
            throw se::dsl_error("ValueError", "jobs.submit: the dict has no kind", "native");
        } else {
          throw se::dsl_error("TypeError",
                              "jobs.submit: argument 1 is a kind's name, or a dict of kind, owner, "
                              "room and key",
                              "native");
        }
        const std::shared_ptr<const job_kind> kind = find_job_kind(*a, s.kind);
        if (!kind) {
          std::string known;
          for (const std::string &n : job_kind_names(*a))
            known += (known.empty() ? "" : ", ") + n;
          throw se::dsl_error("ValueError",
                              "jobs.submit: no kind named '" + s.kind + "'" +
                                  (known.empty() ? std::string(" (none is registered)")
                                                 : " (registered: " + known + ")"),
                              "native");
        }
        for (std::size_t i = first; i < args.size() && s.inputs.size() < kind->inputs; ++i) {
          // A dict is never an input -- an input is an object or the path of a node holding one --
          // so a parameter dict where an input belongs is said so here. Taken as the input it would
          // be, the kind would get no parameters at all and fail a step later, with a message about
          // the input, which is not where the mistake is.
          if (std::get_if<se::dict_ptr>(&args[i].v))
            throw se::dsl_error(
                "TypeError",
                "jobs.submit: " + s.kind + " takes " + std::to_string(kind->inputs) + " input" +
                    (kind->inputs == 1 ? "" : "s") + " before its parameters, and argument " +
                    std::to_string(i + 1) +
                    " is a dict: pass the object itself, or the path of a node holding it",
                "native");
          s.inputs.push_back(args[i]);
        }
        const std::size_t after = first + s.inputs.size();
        if (after < args.size()) {
          if (args.size() - after > 1)
            throw se::dsl_error("TypeError",
                                "jobs.submit: " + s.kind + " takes " +
                                    std::to_string(kind->inputs) + " input" +
                                    (kind->inputs == 1 ? "" : "s") + " and one dict of parameters",
                                "native");
          s.params = args[after];
        }
        try {
          return se::value_t(jobs(*a).submit_in_context(s, *ctx));
        } catch (const std::invalid_argument &e) {
          throw se::dsl_error("ValueError", e.what(), "native");
        }
      });

  // (jobs.cancel id)   #t when it was running and is now asked to stop
  se::builtins::register_fn(
      env, "jobs.cancel", [a](std::span<const se::value_t> args) -> se::value_t {
        const std::string &id = string_arg(args, 0, "jobs.cancel", "a job's id (a string)");
        return se::value_t(jobs(*a).cancel(id));
      });

  // (jobs.record id)   the record as a dict, or nil
  se::builtins::register_fn(
      env, "jobs.record", [a](std::span<const se::value_t> args) -> se::value_t {
        const std::string &id = string_arg(args, 0, "jobs.record", "a job's id (a string)");
        const std::optional<job_record> r = jobs(*a).record(id);
        return r ? record_value(*r) : se::value_t();
      });

  // (jobs.list [filter])   a list of records, newest first; the filter is a dict of kind, owner,
  // room, state and limit
  se::builtins::register_fn(
      env, "jobs.list", [a](std::span<const se::value_t> args) -> se::value_t {
        job_filter f;
        if (!args.empty() && !args[0].is_nil()) {
          if (!std::get_if<se::dict_ptr>(&args[0].v))
            throw se::dsl_error("TypeError",
                                "jobs.list: the filter is a dict of kind, owner, room, state and "
                                "limit",
                                "native");
          f.kind = dict_string(args[0], "kind");
          f.owner = dict_string(args[0], "owner");
          f.room = dict_string(args[0], "room");
          const std::string state = dict_string(args[0], "state");
          if (!state.empty()) {
            f.state = job_state_from_string(state);
            if (!f.state)
              throw se::dsl_error("ValueError",
                                  "jobs.list: '" + state +
                                      "' is no state (queued, running, done, cancelled, failed)",
                                  "native");
          }
          const se::value_t limit = dict_get(args[0], "limit");
          if (const std::int64_t *n = std::get_if<std::int64_t>(&limit.v))
            f.limit = static_cast<std::size_t>(std::max<std::int64_t>(0, *n));
          else if (const double *x = std::get_if<double>(&limit.v))
            f.limit = static_cast<std::size_t>(std::max(0.0, *x)); // 2.0 means 2, not "all"
          else if (!limit.is_nil())
            throw se::dsl_error("TypeError", "jobs.list: the filter's limit is a number", "native");
        }
        std::vector<se::value_t> out;
        for (const job_record &r : jobs(*a).list(f))
          out.push_back(record_value(r));
        return se::make_list(std::move(out));
      });

  // (jobs.result id [page])   the summary when no page is given, else that page (counting from 0)
  se::builtins::register_fn(
      env, "jobs.result", [a](std::span<const se::value_t> args) -> se::value_t {
        const std::string &id = string_arg(args, 0, "jobs.result", "a job's id (a string)");
        if (args.size() < 2 || args[1].is_nil())
          return jobs(*a).summary(id);
        const std::int64_t *page = std::get_if<std::int64_t>(&args[1].v);
        if (!page || *page < 0)
          throw se::dsl_error("TypeError", "jobs.result: the page is a whole number from 0",
                              "native");
        return jobs(*a).page(id, static_cast<std::size_t>(*page));
      });

  // An input of jobs.submit is a data object or a state path, as an op's own forms take it: @a.b
  // written there is the path, not a read of the node. Arguments 2 to 9 are the inputs a kind can
  // have; the parameters are a dict, which this does not touch.
  se::builtins::mark_path_args(env, "jobs.submit", 0x1feu);

  // (jobs.kinds)   every registered kind's name
  se::builtins::register_fn(
      env, "jobs.kinds", [a](std::span<const se::value_t> args) -> se::value_t {
        if (!args.empty())
          throw se::dsl_error("TypeError", "jobs.kinds: takes no arguments", "native");
        std::vector<se::value_t> out;
        for (const std::string &n : job_kind_names(*a))
          out.push_back(se::value_t(n));
        return se::make_list(std::move(out));
      });
}

void install_jobs_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  register_default_job_kinds(app);
  ariadne::register_action_intrinsics(
      app, "jobs",
      [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_jobs_intrinsics(std::move(env), ictx, *a);
      },
      se::provider_affinity::host_only);
}

} // namespace cvc
