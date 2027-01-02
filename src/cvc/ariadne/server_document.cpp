/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

// The document a relay runs — see inc/cvc/ariadne/server_document.h.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path
#include <cvc/ariadne/conference/room_write_gate.h> // may_write: a client program's writes
#include <cvc/ariadne/loader.h>                     // load_file, register_ari_block, LoadResult
#include <cvc/ariadne/proc_host.h>                  // is_proc_verb: a client never runs a program
#include <cvc/ariadne/script_engine.h>              // a client guest's engine and its work
#include <cvc/ariadne/server_document.h>
#include <cvc/ariadne/value.h>
#include <cvc/ariadne/world_rules.h> // register_world_block, find_world_block
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_change_journal.h> // state_mutation_op
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/exceptions.h> // dsl_error
#include <cvc/state/state_exec/parser.h>     // parse_all
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

const char *const kRoomTree = "conf";

// The roots a document may not publish, and why.
struct Reserved {
  const char *root;
  const char *why;
};
constexpr Reserved kReserved[] = {
    {"conf", "the relay's room tree"},
    {"ui", "where documents keep their own state"},
    {"arisrv", "the relay's own records, which no client is sent"},
    {"ariadne", "the host's settings"},
    {"state_exec", "the host's settings"},
    {"room", "the document's view of the relay's room"},
};

bool under(const std::string &path, const std::string &root) {
  return path.size() >= root.size() && path.compare(0, root.size(), root) == 0 &&
         (path.size() == root.size() || path[root.size()] == '.');
}

std::string join(const std::vector<std::string> &v) {
  std::string out;
  for (const std::string &s : v)
    out += (out.empty() ? "" : ", ") + s;
  return out;
}

const Value *find_server_block(const LoadResult &lr) {
  for (const auto &[key, content] : lr.extras)
    if (key == "server")
      return &content;
  return nullptr;
}

// "" or why `block` may not be published by a document bound at `prefix`: a namespace that is the
// document's own state, holds it or lies inside it (the default prefix is under ui, refused by
// check_published_namespace already; this covers any other).
std::string check_against_prefix(const ServerBlock &block, const std::string &prefix) {
  for (const std::string &ns : block.publish)
    if (under(ns, prefix) || under(prefix, ns))
      return "server: publish: '" + ns + "' overlaps the document's own state, " + prefix;
  return std::string();
}

} // namespace

std::string check_published_namespace(const std::string &ns) {
  if (ns.empty())
    return "an empty name";
  std::size_t at = 0;
  for (;;) {
    const std::size_t dot = ns.find('.', at);
    const std::string seg = ns.substr(at, dot == std::string::npos ? dot : dot - at);
    if (!cvc::state::isValidStateName(seg))
      return "'" + ns + "' is not a dotted path of identifiers";
    if (dot == std::string::npos)
      break;
    at = dot + 1;
  }
  for (const Reserved &r : kReserved)
    if (under(ns, r.root))
      return "'" + ns + "' is under " + r.root + ", " + r.why;
  return std::string();
}

namespace {
// client_programs: or client_guests: (`key`): on|off, or a map of caps (which turns them on): ""
// or what is wrong.
std::string parse_client_programs(const Value &v, ClientPrograms &out, const std::string &key,
                                  std::vector<std::string> *warnings) {
  out = ClientPrograms{};
  if (v.is_scalar()) {
    const std::string &s = v.scalar;
    if (s == "on" || s == "true" || s == "yes" || s == "1")
      out.on = true;
    else if (!(s == "off" || s == "false" || s == "no" || s == "0" || s.empty()))
      return "expects on or off, or a map of caps (steps, time, memory_mb), got '" + s + "'";
    return std::string();
  }
  if (!v.is_map())
    return "expects on or off, or a map of caps (steps, time, memory_mb)";
  out.on = true;
  for (const auto &[name, cap] : v.entries) {
    const double n = cap.as_double(-1.0);
    if (name != "steps" && name != "time" && name != "memory_mb") {
      if (warnings)
        warnings->push_back("server: " + key + ": unknown key '" + name + "', ignored");
      continue;
    }
    if (!(n > 0.0))
      return name + " expects a positive number, got '" + (cap.is_scalar() ? cap.scalar : "") + "'";
    if (name == "steps")
      out.max_steps = static_cast<std::uint64_t>(n);
    else if (name == "time")
      out.max_time = n;
    else
      out.max_memory = static_cast<std::uint64_t>(n * 1024.0 * 1024.0);
  }
  return std::string();
}
} // namespace

std::string parse_server_block(const Value &content, ServerBlock &out,
                               std::vector<std::string> *warnings) {
  out = ServerBlock{};
  out.present = true;
  if (content.is_scalar() && content.empty())
    return std::string(); // a bare `server:`
  if (!content.is_map())
    return "server: expects a map (publish: [...])";
  for (const auto &[key, v] : content.entries) {
    if (key == "client_programs" || key == "client_guests") {
      ClientPrograms &caps = key == "client_programs" ? out.client_programs : out.client_guests;
      if (std::string why = parse_client_programs(v, caps, key, warnings); !why.empty())
        return "server: " + key + ": " + why;
      continue;
    }
    if (key == "leave_grace_s") {
      const double n = v.is_scalar() ? v.as_double(-1.0) : -1.0;
      if (!(n >= 0.0) || n != static_cast<double>(static_cast<long>(n)))
        return "server: leave_grace_s: expects a whole number of seconds, 0 or more, got '" +
               (v.is_scalar() ? v.scalar : std::string()) + "'";
      out.leave_grace_s = static_cast<long>(n);
      continue;
    }
    if (key == "entity_aoi_m") {
      const double n = v.is_scalar() ? v.as_double(-1.0) : -1.0;
      if (!(n >= 0.0) || !std::isfinite(n))
        return "server: entity_aoi_m: expects a number of metres, 0 or more, got '" +
               (v.is_scalar() ? v.scalar : std::string()) + "'";
      out.entity_aoi_m = n;
      continue;
    }
    if (key != "publish") {
      if (warnings)
        warnings->push_back("server: unknown key '" + key + "', ignored");
      continue;
    }
    std::vector<std::string> names;
    if (v.is_scalar()) {
      if (!v.empty())
        names.push_back(v.scalar);
    } else if (v.is_seq()) {
      for (const Value &item : v.items) {
        if (!item.is_scalar())
          return "server: publish: expects names, got a " +
                 std::string(item.is_map() ? "map" : "list");
        names.push_back(item.scalar);
      }
    } else {
      return "server: publish: expects a list of names";
    }
    for (const std::string &ns : names) {
      if (const std::string why = check_published_namespace(ns); !why.empty())
        return "server: publish: " + why;
      bool repeat = false;
      for (const std::string &have : out.publish) {
        if (have == ns) {
          repeat = true;
          break;
        }
        if (under(ns, have) || under(have, ns))
          return "server: publish: '" + ns + "' and '" + have + "' overlap";
      }
      if (!repeat)
        out.publish.push_back(ns);
    }
  }
  return std::string();
}

void register_server_block(cvc::app &app) {
  register_ari_block(app, "server", [](const Value &content, LoadResult &out) {
    out.extras.emplace_back("server", content);
  });
}

ServerDocument::ServerDocument(cvc::app &app, std::string room, std::string prefix)
    : app_(app), room_(std::move(room)), rt_(app, std::move(prefix)) {
  register_server_block(app);
  register_world_block(app);
  rt_.runtime().set_relay_document(true); // requires: [relay]
  rt_.add_load_hook([this](LoadResult &lr, const std::string &path) {
    ServerBlock b;
    if (const Value *content = find_server_block(lr)) {
      std::vector<std::string> w;
      std::string error = parse_server_block(*content, b, &w);
      if (error.empty())
        error = check_against_prefix(b, rt_.prefix());
      if (!error.empty())
        throw std::runtime_error(path + ": " + error);
      for (std::string &s : w)
        lr.warnings.push_back(std::move(s));
    }
    if (read_ && b.publish != block_.publish)
      throw std::runtime_error(path + ": its server: block publishes [" + join(b.publish) +
                               "] now, but the relay was set up for [" + join(block_.publish) +
                               "]");
    block_ = std::move(b);
    plant();
    // The relay publishes the scene into the room (room_world_from_scene, WD1) from this copy,
    // and the load runs its world headless (SceneWorld: its physics, its world sources and
    // vehicles, on the world clock; ARIADNE_WORLDS.md §14), apart from the holon's.
    scene_ = lr.scene;
  });
}

ServerDocument::~ServerDocument() = default;

std::string ServerDocument::read(const std::string &path, std::vector<std::string> *warnings) {
  if (!AppRuntime::have_yaml())
    return "this libcvc was built without yaml-cpp, so it cannot read a document";
  const LoadResult lr = load_file(app_, path);
  if (!lr.ok)
    return lr.error.empty() ? "cannot load " + path : lr.error;
  ServerBlock b;
  if (const Value *content = find_server_block(lr)) {
    std::string error = parse_server_block(*content, b, warnings);
    if (error.empty())
      error = check_against_prefix(b, rt_.prefix());
    if (!error.empty())
      return path + ": " + error;
  }
  block_ = std::move(b);
  scene_ = lr.scene; // the world, for a relay that publishes it before the document runs
  has_world_ = false;
  if (const Value *w = find_world_block(lr)) {
    world_ = *w;
    has_world_ = true;
  }
  blocks_.clear();
  for (const auto &[key, value] : lr.extras)
    blocks_.push_back(key);
  read_ = true;
  return std::string();
}

bool ServerDocument::has_block(const std::string &key) const {
  return std::find(blocks_.begin(), blocks_.end(), key) != blocks_.end();
}

void ServerDocument::step(std::uint64_t tick, double seconds) {
  cvc::state &root = cvc::state::instance(app_);
  const std::string &prefix = rt_.prefix();
  root(prefix + ".sim.tick").value(std::to_string(tick));
  root(prefix + ".sim.time").value(seconds);
  start_held_guests();
  rt_.drain();
}

void ServerDocument::scope(cvc::state_cluster_shard &shard) const {
  shard.add_publish_prefix(kRoomTree);
  for (const std::string &ns : block_.publish)
    shard.add_publish_prefix(ns);
}

void ServerDocument::plant() {
  cvc::state &root = cvc::state::instance(app_);
  const std::string &prefix = rt_.prefix();
  // Each published namespace, writable: the target is made first, since a write through a link
  // that does not resolve throws.
  for (const std::string &ns : block_.publish) {
    root(ns);
    cvc::state &hole = root(prefix + cvc::state::SEPARATOR + ns);
    hole.linkTo(ns, cvc::state::link_mode::transparent);
    hole.setLinkWritable(true);
  }
  // The room, read-only: a write under it stays in the document's own subtree.
  cvc::state &view = root(prefix + cvc::state::SEPARATOR + "room");
  view.linkTo(std::string(kRoomTree) + ".rooms." + room_, cvc::state::link_mode::transparent);
  view.setLinkWritable(false);
}

std::vector<std::string> ServerDocument::load(const std::string &path) {
  if (!started_) {
    // The app's lazily made singletons, on this thread before a pool thread needs them. Here and
    // not in the constructor, so the host's settings (arisrv --set state_exec.policy=...) are on
    // the tree before the scheduler reads them.
    app_.exec_scheduler();
    app_.exec_async_host();
    rt_.register_quit();
    started_ = true;
  }
  std::vector<std::string> warnings = rt_.load(path);
  loaded_ = true;
  return warnings;
}

namespace {
// A client program's writers (run_client_program), each held to the relay's bound-writes rule as
// the operation the rule weighs it as.
struct ClientWriter {
  const char *name;
  cvc::state_mutation_op op;
};
constexpr ClientWriter kClientWriters[] = {{"state-set", cvc::state_mutation_op::set_value},
                                           {"state-put", cvc::state_mutation_op::set_value},
                                           {"state-data-set", cvc::state_mutation_op::set_data},
                                           {"state-incr", cvc::state_mutation_op::set_value},
                                           {"state-fetch-incr", cvc::state_mutation_op::set_value},
                                           {"state-cas", cvc::state_mutation_op::set_value},
                                           {"state-swap", cvc::state_mutation_op::set_value}};
// The native the program's forms are wrapped in, which keeps the last one's value; and the one a
// client guest's program calls. Both are the program's alone (kClientInternal).
constexpr const char *kClientResult = "__client-result";
constexpr const char *kClientGuest = "__client-guest";
constexpr const char *kClientInternal = "__client-";
constexpr const char *kDidNotComplete = "did not complete: ";
constexpr const char *kFailed = "failed: ";

// The lower of two caps, 0 being none.
template <typename T> T lower_cap(T a, T b) { return !a ? b : !b ? a : (b < a ? b : a); }
} // namespace

std::string ServerDocument::client_caps(const std::string &pid, ClientKind kind,
                                        const ClientLimits &document, ClientLimits &caps,
                                        std::string &why) const {
  caps = document;
  if (!limits_)
    return std::string();
  try {
    caps = limits_(pid, kind, document);
  } catch (const std::exception &e) {
    why = std::string("the relay could not read this client's limits: ") + e.what();
    return "unavailable";
  }
  if (!caps.on) {
    why = std::string("this client may not run ") +
          (kind == ClientKind::program ? "programs" : "WebAssembly guests") +
          " on this relay (its limits refuse them)";
    return "forbidden";
  }
  if constexpr (!kClientLimitsAboveDocument) {
    caps.max_steps = lower_cap(document.max_steps, caps.max_steps);
    caps.max_time = lower_cap(document.max_time, caps.max_time);
    caps.max_memory = lower_cap(document.max_memory, caps.max_memory);
  }
  return std::string();
}

void ServerDocument::run_client_program(const std::string &pid, const std::string &source,
                                        cvc::state_exec::value_t args,
                                        std::function<void(const ClientOutcome &)> done) {
  namespace se = cvc::state_exec;
  const auto refuse = [&done](const char *code, std::string message) {
    ClientOutcome o;
    o.code = code;
    o.message = std::move(message);
    if (done)
      done(o);
  };
  if (!block_.client_programs.on)
    return refuse("unavailable", "this relay runs no client programs (its document's server: "
                                 "block has no client_programs:)");
  if (!loaded_)
    return refuse("unavailable", "the relay's document has not loaded yet");
  if (pid.empty() || pid.find(cvc::state::SEPARATOR) != std::string::npos)
    return refuse("invalid", "a client program needs its sender's pid, one name");
  ClientLimits caps;
  std::string why;
  if (const std::string code =
          client_caps(pid, ClientKind::program, block_.client_programs, caps, why);
      !code.empty())
    return refuse(code.c_str(), std::move(why));
  if (source.size() > kClientProgramMax)
    return refuse("invalid", "the program is " + std::to_string(source.size()) +
                                 " bytes, over the relay's " + std::to_string(kClientProgramMax));
  if (clients_running_.count(pid))
    return refuse("rate_limited", "this client's previous program is still running (one at a "
                                  "time)");
  // Parsed on its own first, so the wrapper below holds exactly its forms.
  try {
    (void)se::parse_all(source);
  } catch (const std::exception &e) {
    return refuse("invalid", std::string("the program does not parse: ") + e.what());
  }
  // Its forms in one begin, whose value (the last form's) the wrapper keeps; the newline ends a
  // comment on its last line.
  start_client(pid, std::string("(") + kClientResult + " (begin\n" + source + "\n))", caps,
               std::move(args), nullptr, std::move(done));
}

void ServerDocument::start_client(
    const std::string &pid, std::string program, const ClientPrograms &caps,
    cvc::state_exec::value_t args,
    std::function<void(const cvc::state_exec::environment_ptr &)> bind,
    std::function<void(const ClientOutcome &)> done) {
  namespace se = cvc::state_exec;
  const std::string scope = conference::room_participant_path(room_, pid);
  const auto result = std::make_shared<se::value_t>();
  const auto gate = std::make_shared<conference::room_write_gate>(room_);
  LaneProcess p;
  p.program = std::move(program);
  p.name = "client " + pid;
  p.lane = ProgramLane::action;
  p.scope = scope;
  p.max_steps = caps.max_steps;
  p.max_time = caps.max_time;
  p.max_memory = caps.max_memory;
  for (const char *name : read_lane_builtins())
    p.allow.emplace_back(name);
  for (const ClientWriter &w : kClientWriters)
    p.allow.emplace_back(w.name);
  // ARIADNE_STDIO.md 5.10 (IO-9a, IO-P3): a client's program never runs an OS program, whatever
  // the lists above come to hold; the document's own proc-run is not a client's.
  std::erase_if(p.allow, [](const std::string &name) { return is_proc_verb(name); });
  p.extend = [gate, pid, scope, args = std::move(args), result,
              bind = std::move(bind)](const se::environment_ptr &env, se::intrinsics_context &) {
    env->set("args", args.is_nil() ? se::make_list() : args);
    // Each writer checks its path against the rule a client's own write meets on the transport,
    // then writes as it would.
    for (const ClientWriter &w : kClientWriters) {
      const se::value_t *v = env->lookup(w.name);
      const se::native_fn *f = v ? std::get_if<se::native_fn>(&v->v) : nullptr;
      if (!f)
        continue;
      const std::uint32_t paths = se::path_args_of(*f); // @a.b stays a path (path_native)
      env->set(w.name,
               se::value_t(se::with_path_args(
                   [orig = *f, gate, pid, scope, name = std::string(w.name),
                    op = w.op](se::call_args a) -> se::value_tag {
                     const std::string *path =
                         a.empty() ? nullptr : std::get_if<std::string>(&a[0].v);
                     if (path && !gate->may_write(pid, scope + cvc::state::SEPARATOR + *path, op))
                       throw se::dsl_error("PermissionError",
                                           name + ": '" + *path +
                                               "' is not this client's to write (a key the relay "
                                               "owns, or not a plain path)");
                     return orig(a);
                   },
                   paths)));
    }
    env->set(kClientResult, se::value_t(se::native_fn([result](se::call_args a) -> se::value_tag {
               *result = a.empty() ? se::value_t() : a[0];
               return se::value_t();
             })));
    if (bind)
      bind(env);
  };
  p.done = [this, pid, result, done](const std::string &how) {
    clients_running_.erase(pid);
    ClientOutcome o;
    const std::size_t dnc = std::char_traits<char>::length(kDidNotComplete);
    const std::size_t failed = std::char_traits<char>::length(kFailed);
    if (how.empty()) {
      o.ok = true;
      o.value = *result;
    } else if (how.compare(0, dnc, kDidNotComplete) == 0) {
      o.code = "resource_exhausted";
      o.message = how.substr(dnc);
    } else {
      o.code = "failed";
      o.message = how.compare(0, failed, kFailed) == 0 ? how.substr(failed) : how;
    }
    if (done)
      done(o);
  };
  try {
    rt_.runtime().start_process(std::move(p));
  } catch (const std::exception &e) {
    ClientOutcome o;
    o.code = "invalid";
    o.message = std::string("the program does not start: ") + e.what();
    if (done)
      done(o);
    return;
  }
  clients_running_.insert(pid);
}

void ServerDocument::run_client_guest(const std::string &pid, std::string module,
                                      const std::string &entry, cvc::state_exec::value_t args,
                                      std::function<void(const ClientOutcome &)> done) {
  namespace se = cvc::state_exec;
  const auto refuse = [&done](const char *code, std::string message) {
    ClientOutcome o;
    o.code = code;
    o.message = std::move(message);
    if (done)
      done(o);
  };
  if (!block_.client_guests.on)
    return refuse("unavailable", "this relay runs no clients' WebAssembly guests (its document's "
                                 "server: block has no client_guests:)");
  if (!guests_)
    return refuse("unavailable", "this relay has no WebAssembly engine (arisrvx built with "
                                 "wasmtime runs clients' guests)");
  if (!loaded_)
    return refuse("unavailable", "the relay's document has not loaded yet");
  if (pid.empty() || pid.find(cvc::state::SEPARATOR) != std::string::npos)
    return refuse("invalid", "a client's guest needs its sender's pid, one name");
  ClientLimits caps;
  std::string why;
  if (const std::string code = client_caps(pid, ClientKind::guest, block_.client_guests, caps, why);
      !code.empty())
    return refuse(code.c_str(), std::move(why));
  if (module.size() > kClientGuestMax)
    return refuse("invalid", "the module is " + std::to_string(module.size()) +
                                 " bytes, over the relay's " + std::to_string(kClientGuestMax));
  if (entry.empty())
    return refuse("invalid", "a client's guest names the export to call");
  if (clients_running_.count(pid))
    return refuse("rate_limited", "this client's previous program is still running (one at a "
                                  "time)");
  ClientCode code;
  code.bytes = std::move(module);
  code.entry = entry;
  code.name = "client " + pid;
  code.max_memory = caps.max_memory ? caps.max_memory : kClientGuestMemory;
  std::string error;
  std::shared_ptr<ScriptActivation> activation =
      guests_->client_activation(app_, std::move(code), std::move(args), error);
  if (!activation)
    return refuse("invalid", error);
  // Its program starts once the activation is ready (its module compiled, off the loop), so the
  // wait costs it nothing of its caps. Held, it is running as far as rate_limited is concerned.
  if (!activation->ready()) {
    clients_running_.insert(pid);
    held_guests_.push_back(HeldGuest{pid, entry, std::move(activation), caps, std::move(done),
                                     std::chrono::steady_clock::now()});
    return;
  }
  start_guest(pid, entry, std::move(activation), caps, std::move(done));
}

void ServerDocument::start_held_guests() {
  for (std::size_t i = 0; i < held_guests_.size();) {
    HeldGuest &h = held_guests_[i];
    const bool ready = h.activation->ready();
    const bool late = std::chrono::steady_clock::now() - h.since >
                      std::chrono::duration<double>(kClientGuestCompileWait);
    if (!ready && !late) {
      ++i;
      continue;
    }
    HeldGuest out = std::move(h);
    held_guests_.erase(held_guests_.begin() + static_cast<std::ptrdiff_t>(i));
    clients_running_.erase(out.pid); // start_client takes it again
    if (ready) {
      start_guest(out.pid, out.entry, std::move(out.activation), out.caps, std::move(out.done));
      continue;
    }
    ClientOutcome o;
    o.code = "resource_exhausted";
    o.message = "its module did not compile within " +
                std::to_string(static_cast<int>(kClientGuestCompileWait)) + " s";
    if (out.done)
      out.done(o);
  }
}

void ServerDocument::start_guest(const std::string &pid, const std::string &entry,
                                 std::shared_ptr<ScriptActivation> activation,
                                 const ClientLimits &caps,
                                 std::function<void(const ClientOutcome &)> done) {
  namespace se = cvc::state_exec;
  // The guest is its program's one call, made by a native only that program reaches: the guest's
  // own calls reach the rest of the environment, never the two natives (kClientInternal). The
  // activation goes once that call has run it.
  auto once = std::make_shared<std::shared_ptr<ScriptActivation>>(std::move(activation));
  const auto bind = [app = &app_, once, language = guests_->language(),
                     name = "client " + pid + ": " + entry](const se::environment_ptr &env) {
    env->set(kClientGuest, se::value_t(se::native_fn([app, once, language,
                                                      name](se::call_args a) -> se::value_tag {
               std::shared_ptr<ScriptActivation> made = std::move(*once);
               if (!made)
                 throw se::dsl_error("RuntimeError", name + ": the guest has already run");
               return run_as_program_work(
                   *app, a, std::move(made), language, name,
                   [](const std::string &f) { return f.rfind(kClientInternal, 0) != 0; });
             })));
  };
  start_client(pid, std::string("(") + kClientResult + " (" + kClientGuest + "))", caps,
               se::value_t(), bind, std::move(done));
}

} // namespace ariadne
} // namespace cvc
