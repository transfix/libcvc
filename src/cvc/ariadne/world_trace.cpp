/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// OW7j (ARIADNE_WORLDS.md §18.11): a document's world as an input trace. See world_trace.h.

#include "../core/input_trace_json.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_trace.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/core/world_clock.h>
#include <cvc/physics/world.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace ariadne {

namespace tj = cvc::trace_json;

namespace {

// ── bytes for the hash ─────────────────────────────────────────────────────────

void put_u32(std::vector<unsigned char> &b, std::uint32_t v) {
  for (int k = 0; k < 4; ++k)
    b.push_back(static_cast<unsigned char>(v >> (8 * k)));
}

void put_u64(std::vector<unsigned char> &b, std::uint64_t v) {
  for (int k = 0; k < 8; ++k)
    b.push_back(static_cast<unsigned char>(v >> (8 * k)));
}

void put_f64(std::vector<unsigned char> &b, double d) {
  std::uint64_t u = 0;
  std::memcpy(&u, &d, sizeof u);
  put_u64(b, u);
}

void put_str(std::vector<unsigned char> &b, const std::string &s) {
  put_u32(b, static_cast<std::uint32_t>(s.size()));
  b.insert(b.end(), s.begin(), s.end());
}

// ── a JSON object, written by hand ───────────────────────────────────────────

class obj {
public:
  obj &key(const char *k) {
    s_ += first_ ? "" : ",";
    first_ = false;
    tj::append_string(s_, k);
    s_ += ':';
    return *this;
  }
  // NaN (an unset yaw or z, a pose with no time) is written null, and reads back NaN.
  obj &num(const char *k, double v) {
    key(k);
    s_ += tj::number(v);
    return *this;
  }
  obj &num(const char *k, std::uint64_t v) {
    key(k);
    s_ += std::to_string(v);
    return *this;
  }
  obj &integer(const char *k, long long v) {
    key(k);
    s_ += std::to_string(v);
    return *this;
  }
  obj &flag(const char *k, bool v) {
    key(k);
    s_ += v ? "true" : "false";
    return *this;
  }
  obj &str(const char *k, const std::string &v) {
    key(k);
    tj::append_string(s_, v);
    return *this;
  }
  obj &raw(const char *k, const std::string &json) {
    key(k);
    s_ += json;
    return *this;
  }
  std::string done() const { return "{" + s_ + "}"; }

private:
  std::string s_;
  bool first_ = true;
};

std::string pair_of(double a, double b) { return "[" + tj::number(a) + "," + tj::number(b) + "]"; }

// ── reading it back ──────────────────────────────────────────────────────────

double rd_num(const tj::value &o, const char *k, double fallback) {
  const tj::value *v = o.get(k);
  if (!v || v->t == tj::value::type::null)
    return v ? std::numeric_limits<double>::quiet_NaN() : fallback;
  return v->number(k);
}

bool rd_flag(const tj::value &o, const char *k, bool fallback) {
  const tj::value *v = o.get(k);
  if (!v)
    return fallback;
  if (v->t != tj::value::type::boolean)
    throw std::runtime_error(std::string(k) + " is not true or false");
  return v->b;
}

std::string rd_str(const tj::value &o, const char *k) {
  const tj::value *v = o.get(k);
  return v ? v->str(k) : std::string();
}

std::uint64_t rd_id(const tj::value &args) {
  const tj::value *v = args.get("id");
  if (!v)
    throw std::runtime_error("no id");
  return v->u64("id");
}

std::vector<double> rd_numbers(const tj::value &args, const char *k, std::size_t n) {
  const tj::value *v = args.get(k);
  if (!v || !v->is_array() || v->a.size() != n)
    throw std::runtime_error(std::string(k) + " needs " + std::to_string(n) + " numbers");
  std::vector<double> out;
  for (const tj::value &x : v->a)
    out.push_back(x.number(k));
  return out;
}

const tj::value &rd_obj(const tj::value &args, const char *k) {
  const tj::value *v = args.get(k);
  if (!v || !v->is_object())
    throw std::runtime_error(std::string("no ") + k + " object");
  return *v;
}

// ── the entities' inputs as JSON ─────────────────────────────────────────────

std::string color_json(const std::array<float, 3> &c) {
  return "[" + tj::number(static_cast<double>(c[0])) + "," + tj::number(static_cast<double>(c[1])) +
         "," + tj::number(static_cast<double>(c[2])) + "]";
}

std::string spec_json(const entity_spec &s) {
  std::string meta = "{";
  bool first = true;
  for (const auto &[k, v] : s.metadata) {
    meta += first ? "" : ",";
    first = false;
    tj::append_string(meta, k);
    meta += ':';
    tj::append_string(meta, v);
  }
  meta += "}";
  return obj()
      .str("archetype", s.archetype)
      .str("name", s.name)
      .integer("team", s.team)
      .raw("color", color_json(s.color))
      .raw("color2", color_json(s.color2))
      .raw("metadata", meta)
      .str("controller", s.controller)
      .str("plant", s.plant)
      .str("policy", s.policy)
      .str("policy_sha256", s.policy_sha256)
      .num("collision_group", static_cast<std::uint64_t>(s.collision_group))
      .num("mass", s.mass)
      .num("max_speed", s.max_speed)
      .flag("placed", s.placed)
      .num("x", s.x)
      .num("y", s.y)
      .num("yaw", s.yaw)
      .str("driver", s.driver)
      .done();
}

std::array<float, 3> rd_color(const tj::value &o, const char *k, std::array<float, 3> fallback) {
  const tj::value *v = o.get(k);
  if (!v)
    return fallback;
  if (!v->is_array() || v->a.size() != 3)
    throw std::runtime_error(std::string(k) + " needs 3 numbers");
  return {static_cast<float>(v->a[0].number(k)), static_cast<float>(v->a[1].number(k)),
          static_cast<float>(v->a[2].number(k))};
}

entity_spec spec_from(const tj::value &o) {
  entity_spec s;
  s.archetype = rd_str(o, "archetype");
  s.name = rd_str(o, "name");
  if (const tj::value *v = o.get("team"))
    s.team = static_cast<int>(v->i64("team"));
  s.color = rd_color(o, "color", s.color);
  s.color2 = rd_color(o, "color2", s.color2);
  if (const tj::value *m = o.get("metadata")) {
    if (!m->is_object())
      throw std::runtime_error("metadata is not an object");
    for (std::size_t k = 0; k < m->keys.size(); ++k)
      s.metadata[m->keys[k]] = m->a[k].str("metadata");
  }
  s.controller = rd_str(o, "controller");
  s.plant = rd_str(o, "plant");
  s.policy = rd_str(o, "policy");
  s.policy_sha256 = rd_str(o, "policy_sha256");
  if (const tj::value *v = o.get("collision_group"))
    s.collision_group = static_cast<std::uint32_t>(v->u64("collision_group"));
  s.mass = rd_num(o, "mass", 0.0);
  s.max_speed = rd_num(o, "max_speed", 0.0);
  s.placed = rd_flag(o, "placed", false);
  s.x = rd_num(o, "x", 0.0);
  s.y = rd_num(o, "y", 0.0);
  s.yaw = rd_num(o, "yaw", std::numeric_limits<double>::quiet_NaN());
  s.driver = rd_str(o, "driver");
  return s;
}

const char *mode_name(entity_intent::mode m) {
  switch (m) {
  case entity_intent::mode::replace:
    return "replace";
  case entity_intent::mode::blend:
    return "blend";
  case entity_intent::mode::off:
    break;
  }
  return "off";
}

std::string intent_json(const entity_intent &in) {
  return obj()
      .str("command", mode_name(in.command))
      .num("steer", in.steer)
      .num("accel", in.accel)
      .num("weight", in.weight)
      .raw("force", pair_of(in.force_x, in.force_y))
      .flag("force_steers", in.force_steers)
      .done();
}

entity_intent intent_from(const tj::value &o) {
  entity_intent in;
  const std::string m = rd_str(o, "command");
  if (m == "replace")
    in.command = entity_intent::mode::replace;
  else if (m == "blend")
    in.command = entity_intent::mode::blend;
  else if (m.empty() || m == "off")
    in.command = entity_intent::mode::off;
  else
    throw std::runtime_error("no intent command '" + m + "'");
  in.steer = rd_num(o, "steer", 0.0);
  in.accel = rd_num(o, "accel", 0.0);
  in.weight = rd_num(o, "weight", 0.5);
  if (o.get("force")) {
    const std::vector<double> f = rd_numbers(o, "force", 2);
    in.force_x = f[0];
    in.force_y = f[1];
  }
  in.force_steers = rd_flag(o, "force_steers", true);
  return in;
}

std::string pose_json(const entity_pose &p) {
  return obj()
      .num("x", p.x)
      .num("y", p.y)
      .num("z", p.z)
      .num("heading", p.heading)
      .num("pitch", p.pitch)
      .num("roll", p.roll)
      .num("speed", p.speed)
      .num("steer", p.steer)
      .num("time", p.time)
      .flag("rear_axle", p.rear_axle)
      .done();
}

entity_pose pose_from(const tj::value &o) {
  entity_pose p;
  p.x = rd_num(o, "x", 0.0);
  p.y = rd_num(o, "y", 0.0);
  p.z = rd_num(o, "z", std::numeric_limits<double>::quiet_NaN());
  p.heading = rd_num(o, "heading", 0.0);
  p.pitch = rd_num(o, "pitch", 0.0);
  p.roll = rd_num(o, "roll", 0.0);
  p.speed = rd_num(o, "speed", 0.0);
  p.steer = rd_num(o, "steer", 0.0);
  p.time = rd_num(o, "time", std::numeric_limits<double>::quiet_NaN());
  p.rear_axle = rd_flag(o, "rear_axle", false);
  return p;
}

std::string id_args(std::uint64_t id) { return obj().num("id", id).done(); }

std::vector<entity_info> by_id(const WorldVehicles *v) {
  std::vector<entity_info> es = v ? v->entities() : std::vector<entity_info>{};
  std::sort(es.begin(), es.end(),
            [](const entity_info &a, const entity_info &b) { return a.id < b.id; });
  return es;
}

std::string file_sha256(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::string();
  const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)),
                                         std::istreambuf_iterator<char>());
  return sha256_hex(bytes);
}

std::string agent_policy(const entity_spec &s) {
  if (!s.policy_sha256.empty())
    return "sha256:" + s.policy_sha256;
  return s.policy.empty() ? std::string("default") : s.policy;
}

} // namespace

// ── the state hash ───────────────────────────────────────────────────────────

std::string world_state_hash(const SceneWorld &w) {
  std::vector<unsigned char> b;
  static const char kTag[] = "cvc.ariadne.world_state/v1";
  b.insert(b.end(), kTag, kTag + sizeof kTag - 1);
  const physics::world &pw = w.world();
  put_u64(b, pw.tick());
  put_u64(b, pw.state_hash());
  const std::vector<entity_info> es = by_id(w.vehicles());
  put_u32(b, static_cast<std::uint32_t>(es.size()));
  for (const entity_info &e : es) {
    put_u64(b, e.id);
    put_str(b, e.spec.archetype);
    b.push_back(e.placed ? 1 : 0);
    for (double d : {e.x, e.y, e.z, e.yaw, e.speed, e.vx, e.vy, e.steer, e.goal_x, e.goal_y})
      put_f64(b, d);
    b.push_back(e.reached ? 1 : 0);
    put_f64(b, e.command_steer);
    put_f64(b, e.command_accel);
    put_u32(b, static_cast<std::uint32_t>(e.intent.command));
    for (double d :
         {e.intent.steer, e.intent.accel, e.intent.weight, e.intent.force_x, e.intent.force_y})
      put_f64(b, d);
    b.push_back(e.intent.force_steers ? 1 : 0);
  }
  return "sha256:" + sha256_hex(b);
}

// ── the header ───────────────────────────────────────────────────────────────

input_trace_header world_trace_header(const AppRuntime &rt, const world_trace_options &o) {
  const auto refuse = [](const std::string &why) {
    throw std::invalid_argument("cvc::ariadne::world_trace_header: " + why);
  };
  const std::string &path = rt.document_path();
  if (path.empty())
    refuse("the runtime has loaded no document");
  const SceneWorld *w = rt.scene_world();
  if (!w)
    refuse(rt.running_world() ? "the world runs in the host's adapter, not this runtime"
                              : "the document runs no world");
  if (const world_worker *k = rt.running_worker(); k && k->threaded())
    refuse("the world steps on a worker's thread, whose tick lags the clock a recorder stamps by");
  if (!w->anchored())
    refuse("the world has not been anchored on the clock yet (the runtime's first drain does it)");
  const cvc::world_clock &clock = rt.app().world_clock();
  if (clock.tick() != 0 || w->world().tick() != 0)
    refuse("the world has stepped (tick " + std::to_string(clock.tick()) +
           "); a trace starts at tick 0, on the world the document builds");
  const std::string sha = file_sha256(path);
  if (sha.empty())
    refuse("can't read the document '" + path + "'");

  input_trace_header h;
  h.seed = o.seed;
  h.dt = clock.fixed_dt(); // the world follows the clock quantum by quantum
  h.world_id = o.world_id;
  obj world = obj()
                  .str("kind", kWorldTraceKind)
                  .str("document", path)
                  .str("sha256", sha)
                  .str("prefix", rt.prefix());
  if (const WorldVehicles *v = w->vehicles())
    world.num("nav_scale", v->nav_scale()); // the frame its navigators plan in from tick 0
  h.world = world.done();
  for (const entity_info &e : by_id(w->vehicles())) {
    input_trace_agent a;
    a.id = e.id;
    a.start = {e.x, e.y, e.yaw};
    a.goal = {e.goal_x, e.goal_y};
    a.policy = agent_policy(e.spec);
    h.agents.push_back(std::move(a));
  }
  h.meta = o.meta.empty() ? std::string("{}") : o.meta;
  return h;
}

// ── the verbs ────────────────────────────────────────────────────────────────

std::uint64_t trace_spawn(WorldVehicles &v, input_trace_recorder *rec, const entity_spec &spec,
                          std::string *why) {
  const std::uint64_t id = v.spawn(spec, why);
  if (id != 0 && rec)
    rec->event("world.spawn", obj().num("id", id).raw("spec", spec_json(spec)).done());
  return id;
}

bool trace_despawn(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id) {
  const bool ok = v.despawn(id);
  if (ok && rec)
    rec->event("world.despawn", id_args(id));
  return ok;
}

bool trace_set_intent(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id,
                      const entity_intent &intent) {
  const bool ok = v.set_intent(id, intent);
  if (ok && rec)
    rec->event("entity.intent", obj().num("id", id).raw("intent", intent_json(intent)).done());
  return ok;
}

bool trace_clear_intent(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id) {
  const bool ok = v.clear_intent(id);
  if (ok && rec)
    rec->event("entity.clear_intent", id_args(id));
  return ok;
}

bool trace_set_goal(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id, double x,
                    double y) {
  const bool ok = v.set_goal(id, x, y);
  if (ok && rec)
    rec->event("entity.goal", obj().num("id", id).raw("goal", pair_of(x, y)).done());
  return ok;
}

bool trace_set_policy(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id,
                      const std::string &policy, const std::string &sha256, std::string *why) {
  const bool ok = v.set_policy(id, policy, sha256, why);
  if (ok && rec)
    rec->event("entity.policy",
               obj().num("id", id).str("policy", policy).str("sha256", sha256).done());
  return ok;
}

bool trace_set_pose(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id,
                    const entity_pose &pose) {
  const bool ok = v.set_pose(id, pose);
  if (ok && rec)
    rec->event("entity.pose", obj().num("id", id).raw("pose", pose_json(pose)).done());
  return ok;
}

bool trace_command(WorldVehicles &v, input_trace_recorder *rec, std::uint64_t id, double steer,
                   double accel) {
  const bool ok = v.command(id, steer, accel);
  if (ok && rec)
    rec->event("entity.command", obj().num("id", id).raw("command", pair_of(steer, accel)).done());
  return ok;
}

void trace_set_wander(WorldVehicles &v, input_trace_recorder *rec, bool wander) {
  v.set_wander(wander);
  if (rec)
    rec->event("world.wander", obj().flag("on", wander).done());
}

void trace_set_nav_scale(WorldVehicles &v, input_trace_recorder *rec, double scale) {
  const bool changes = scale != v.nav_scale();
  v.set_nav_scale(scale); // throws for a scale that is not finite and > 0, recording nothing
  if (rec && changes)
    rec->event("world.nav_scale", obj().num("scale", scale).done());
}

bool apply_world_trace_event(WorldVehicles &v, const input_trace_record &e,
                             const std::map<std::uint64_t, std::string> &policy_files) {
  if (e.type != input_trace_record::kind::event)
    return false;
  static const char *const kVerbs[] = {
      "world.spawn",   "world.despawn", "entity.intent",  "entity.goal",  "entity.clear_intent",
      "entity.policy", "entity.pose",   "entity.command", "world.wander", "world.nav_scale"};
  if (std::find_if(std::begin(kVerbs), std::end(kVerbs),
                   [&](const char *k) { return e.name == k; }) == std::end(kVerbs))
    return false;
  // Each problem throws a plain std::runtime_error; the one that leaves names the event and tick.
  const auto fail = [](const std::string &why) { throw std::runtime_error(why); };
  try {
    const tj::value args = tj::parse(e.args);
    if (e.name == "world.wander") {
      v.set_wander(rd_flag(args, "on", true));
      return true;
    }
    if (e.name == "world.nav_scale") {
      v.set_nav_scale(rd_num(args, "scale", 0.0)); // throws for a missing or bad scale
      return true;
    }
    const std::uint64_t id = rd_id(args);
    bool ok = true;
    std::string why;
    if (e.name == "world.spawn") {
      entity_spec s = spec_from(rd_obj(args, "spec"));
      if (auto f = policy_files.find(id); f != policy_files.end()) {
        s.policy = f->second;
        s.policy_sha256.clear();
      }
      const std::uint64_t got = v.spawn(s, &why);
      if (got == 0)
        fail("refused: " + why);
      if (got != id)
        fail("came out as entity " + std::to_string(got) + ", not " + std::to_string(id));
    } else if (e.name == "world.despawn") {
      ok = v.despawn(id);
    } else if (e.name == "entity.intent") {
      ok = v.set_intent(id, intent_from(rd_obj(args, "intent")));
    } else if (e.name == "entity.clear_intent") {
      ok = v.clear_intent(id);
    } else if (e.name == "entity.goal") {
      const std::vector<double> g = rd_numbers(args, "goal", 2);
      ok = v.set_goal(id, g[0], g[1]);
    } else if (e.name == "entity.policy") {
      std::string policy = rd_str(args, "policy"), sha = rd_str(args, "sha256");
      if (auto f = policy_files.find(id); f != policy_files.end()) {
        policy = f->second;
        sha.clear();
      }
      ok = v.set_policy(id, policy, sha, &why);
    } else if (e.name == "entity.pose") {
      ok = v.set_pose(id, pose_from(rd_obj(args, "pose")));
    } else { // entity.command
      const std::vector<double> u = rd_numbers(args, "command", 2);
      ok = v.command(id, u[0], u[1]);
    }
    if (!ok)
      fail("the world refused it for entity " + std::to_string(id) +
           (why.empty() ? std::string() : ": " + why));
  } catch (const std::exception &x) {
    throw std::runtime_error("cvc::ariadne::apply_world_trace_event: " + e.name + " at tick " +
                             std::to_string(e.tick) + ": " + x.what());
  }
  return true;
}

// ── the replay ───────────────────────────────────────────────────────────────

// ---------------
// world_replay
// ---------------
namespace {
// An event after which a world can't be put back in place: it made or removed a body, or changed
// what a navigator holds.
bool reshapes(const input_trace_record &r) {
  return r.type == input_trace_record::kind::event &&
         (r.name == "world.spawn" || r.name == "world.despawn" || r.name == "entity.pose" ||
          r.name == "entity.policy" || r.name == "world.nav_scale");
}
} // namespace

struct world_replay::impl {
  cvc::app &app;
  input_trace t;
  world_replay_options o;
  std::uint64_t every = 0;
  std::string doc, prefix;
  double nav_scale = 0.0; // the header's (0: a trace from before it was recorded)
  std::vector<std::string> notes;
  std::unique_ptr<AppRuntime> rt;
  SceneWorld *w = nullptr;
  std::unique_ptr<input_trace_player> play;
  struct keyframe {
    std::uint64_t tick = 0;
    SceneWorld::saved_state state;
  };
  std::vector<keyframe> keys; // by tick
  std::uint64_t played = 0;
  std::size_t in_place = 0, loads = 0;
  std::vector<std::uint64_t> pose_ticks;
  std::vector<std::vector<double>> poses;

  impl(cvc::app &a, input_trace tr, world_replay_options op, std::uint64_t k)
      : app(a), t(std::move(tr)), o(std::move(op)), every(k) {}

  [[noreturn]] static void fail(const std::string &why) {
    throw std::runtime_error("cvc::ariadne::world_replay: " + why);
  }

  void apply(const input_trace_record &e) {
    if (!w || !w->vehicles() || !apply_world_trace_event(*w->vehicles(), e, o.policy_files))
      fail("the event " + e.name + " at tick " + std::to_string(e.tick) +
           " is not the world's; the host that recorded it replays it");
  }

  // The document loaded (again), its world anchored at the trace's start tick with its entities
  // checked against the header's.
  void load() {
    w = nullptr;
    rt.reset();
    rt = std::make_unique<AppRuntime>(app, prefix);
    rt->load(doc);
    w = rt->scene_world();
    if (!w || (!w->vehicles() && !t.header.agents.empty()))
      fail("the document '" + doc + "' runs no world with entities here");
    if (nav_scale > 0.0 && w->vehicles()) {
      try {
        w->vehicles()->set_nav_scale(nav_scale); // the navigators' frame, as recorded
      } catch (const std::exception &ex) {
        fail(std::string("the header's nav_scale: ") + ex.what());
      }
    }
    cvc::world_clock &clock = app.world_clock();
    if (!play) {
      play = std::make_unique<input_trace_player>(app, clock, t);
      play->on_event([this](const input_trace_record &e) { apply(e); });
      play->set_state_hash([this] { return world_state_hash(*w); });
      play->rewind();
    } else {
      play->reposition(t.header.start_tick);
    }
    w->follow(clock); // anchored at the start tick, as the recording's world was
    const std::vector<entity_info> start = by_id(w->vehicles());
    bool same = start.size() == t.header.agents.size();
    for (std::size_t k = 0; same && k < start.size(); ++k)
      same = start[k].id == t.header.agents[k].id;
    if (!same)
      fail("the document's world starts with " + std::to_string(start.size()) +
           " entities here, not the trace's " + std::to_string(t.header.agents.size()));
    ++loads;
  }

  std::uint64_t now() const { return app.world_clock().tick(); }

  void keep() {
    const std::uint64_t at = now();
    const auto it = std::lower_bound(keys.begin(), keys.end(), at,
                                     [](const keyframe &k, std::uint64_t x) { return k.tick < x; });
    if (it != keys.end() && it->tick == at)
      return;
    SceneWorld::saved_state s;
    try {
      s = w->save_state();
    } catch (const std::exception &ex) {
      fail(std::string("no keyframe at tick ") + std::to_string(at) + ": " + ex.what());
    }
    keys.insert(it, keyframe{at, std::move(s)});
  }

  void quantum(std::uint64_t tick) {
    w->follow(app.world_clock());
    ++played;
    if (o.keep_poses) {
      pose_ticks.push_back(tick);
      std::vector<double> q;
      for (const entity_info &e : by_id(w->vehicles()))
        q.insert(q.end(), {static_cast<double>(e.id), e.x, e.y, e.yaw, e.speed});
      poses.push_back(std::move(q));
    }
  }

  void forward(std::uint64_t to) {
    for (;;) {
      if (every > 0 && (now() - t.header.start_tick) % every == 0)
        keep();
      if (now() >= to)
        break;
      play->advance(1, [this](std::uint64_t tick) { quantum(tick); });
    }
  }

  void back(std::uint64_t to) {
    const auto it = std::upper_bound(keys.begin(), keys.end(), to,
                                     [](std::uint64_t x, const keyframe &k) { return x < k.tick; });
    if (it == keys.begin()) { // no keyframe at or before it: from the start
      load();
      return;
    }
    const keyframe &k = *std::prev(it);
    bool in_place = true;
    for (const input_trace_record &r : t.records)
      if (r.tick >= k.tick && r.tick < now() && reshapes(r)) {
        in_place = false;
        break;
      }
    if (!in_place) {
      // The same bodies made in the same order: the events before the keyframe, with no step.
      load();
      for (const input_trace_record &r : t.records) {
        if (r.tick >= k.tick)
          break;
        if (r.type == input_trace_record::kind::event)
          apply(r);
        else if (r.type == input_trace_record::kind::set)
          app.root()(r.path).value(r.value);
      }
    }
    try {
      w->restore_state(k.state);
    } catch (const std::exception &ex) {
      fail(std::string("the keyframe at tick ") + std::to_string(k.tick) +
           " can't be put back: " + ex.what());
    }
    play->reposition(k.tick);
    if (in_place)
      ++this->in_place;
  }
};

world_replay::world_replay(cvc::app &app, input_trace trace, world_replay_options o,
                           std::uint64_t keyframe_every)
    : _impl(std::make_unique<impl>(app, std::move(trace), std::move(o), keyframe_every)) {
  impl &d = *_impl;
  const input_trace_header &h = d.t.header;
  const tj::value wj = tj::parse(h.world);
  if (!wj.is_object() || rd_str(wj, "kind") != kWorldTraceKind)
    d.fail("not a world trace (its world is not " + std::string(kWorldTraceKind) + ")");
  d.doc = rd_str(wj, "document");
  if (!d.o.document.empty() && d.o.document != d.doc) {
    d.notes.push_back("document " + d.o.document + ", not the recorded " + d.doc);
    d.doc = d.o.document;
  }
  const std::string sha = file_sha256(d.doc);
  if (sha.empty())
    d.fail("can't read the document '" + d.doc + "'");
  if (sha != rd_str(wj, "sha256")) {
    if (d.o.check_document)
      d.fail("the document '" + d.doc + "' is not the one recorded (its sha256 differs)");
    d.notes.push_back("the document's sha256 differs from the recorded one");
  }
  for (const auto &[id, file] : d.o.policy_files)
    d.notes.push_back("entity " + std::to_string(id) + "'s policy from " + file +
                      ", not the recorded one");
  d.prefix = rd_str(wj, "prefix");
  d.nav_scale = rd_num(wj, "nav_scale", 0.0);
  d.load();
  if (d.every > 0)
    d.keep();
}

world_replay::~world_replay() {
  // The world before the player, which drives the app's clock.
  _impl->w = nullptr;
  _impl->rt.reset();
}

std::uint64_t world_replay::tick() const { return _impl->now(); }
std::uint64_t world_replay::start_tick() const { return _impl->t.header.start_tick; }
std::uint64_t world_replay::last_tick() const { return _impl->play->last_tick(); }

void world_replay::seek(std::uint64_t tick) {
  impl &d = *_impl;
  tick = std::clamp(tick, start_tick(), last_tick());
  if (tick < d.now())
    d.back(tick);
  d.forward(tick);
}

void world_replay::run() { seek(last_tick()); }
void world_replay::keyframe() { _impl->keep(); }
std::size_t world_replay::keyframes() const { return _impl->keys.size(); }
std::uint64_t world_replay::quanta_played() const { return _impl->played; }
std::size_t world_replay::restored_in_place() const { return _impl->in_place; }
std::size_t world_replay::loads() const { return _impl->loads; }
SceneWorld &world_replay::world() { return *_impl->w; }
const input_trace &world_replay::trace() const { return _impl->t; }

world_replay_result world_replay::result() const {
  const impl &d = *_impl;
  world_replay_result r;
  r.ticks = d.played;
  r.hash = world_state_hash(*d.w);
  r.has_end = d.t.end.present;
  r.expected = d.t.end.present ? d.t.end.hash : std::string();
  r.compared = d.play->compared();
  r.agreed = d.play->matched_count();
  r.diverged = d.play->diverged();
  r.first_divergence = d.play->first_divergence();
  r.matched = d.play->matched();
  r.notes = d.notes;
  r.pose_ticks = d.pose_ticks;
  r.poses = d.poses;
  return r;
}

world_replay_result replay_world_trace(cvc::app &app, const input_trace &t,
                                       const world_replay_options &o) {
  world_replay r(app, t, o);
  r.run();
  return r.result();
}

std::string describe(const world_replay_result &r) {
  std::ostringstream o;
  o << "replayed   " << r.ticks << " quanta\n";
  o << "hash       " << r.hash << "\n";
  if (r.has_end)
    o << "recorded   " << r.expected << "\n";
  o << "compared   " << r.compared << " hashes, " << r.agreed << " matched\n";
  for (const std::string &note : r.notes)
    o << "note       " << note << "\n";
  if (r.matched)
    o << "result     the replay reproduces the trace\n";
  else if (r.diverged)
    o << "result     DIVERGED: first at tick " << r.first_divergence << "\n";
  else if (!r.has_end)
    o << "result     the trace has no end, so no final hash to compare\n";
  else
    o << "result     not compared\n";
  return o.str();
}

} // namespace ariadne
} // namespace cvc
