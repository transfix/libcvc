/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cstdlib> // strtod: a goal key
#include <cvc/ariadne/people_walk.h>
#include <cvc/ariadne/world_people.h>
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/app.h>
#include <cvc/core/sim_tick.h>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/grid_nav.h> // astar, simplify, line_of_sight: a person's route
#include <cvc/nav/policy_library.h>
#include <cvc/nav/sim_world.h>
#include <cvc/nav/world_grid.h>
#include <cvc/state/state.h>
#include <exception>
#include <map>
#include <stdexcept>

namespace cvc {
namespace ariadne {

namespace {
namespace nav = cvc::nav;

constexpr double kClearance = 0.6; // m from anything blocked: a start or a goal drawn
constexpr double kStartSep = 1.5;  // m between the starts one entry draws
constexpr double kWheelbase = 0.3; // m: its bicycle, which turns about in place
constexpr double kLock = 1.2;      // rad
constexpr double kLateral = 3.0;   // m/s^2
constexpr double kCorner = 1.5;    // m from a route's corner that counts as there
// The separation, in the person's radii, as the vehicles' (world_vehicles.cpp kAvoid*): it steers
// round another within 5 radii, and turns right for one ahead within 20.
constexpr float kSepRadius = 5.0f, kSepGain = 1.5f, kSepSide = 0.6f, kSepSideRadius = 20.0f;

std::uint64_t mix(std::uint64_t z) {
  z += 0x9e3779b97f4a7c15ull;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

// A team's colour when its start gives none: eight apart round the wheel.
std::array<float, 3> team_color(int team) {
  static constexpr float palette[8][3] = {
      {0.90f, 0.45f, 0.20f}, {0.20f, 0.55f, 0.90f}, {0.30f, 0.75f, 0.35f}, {0.85f, 0.75f, 0.20f},
      {0.65f, 0.35f, 0.80f}, {0.20f, 0.75f, 0.75f}, {0.90f, 0.35f, 0.55f}, {0.60f, 0.60f, 0.60f}};
  const int k = ((team % 8) + 8) % 8;
  return {palette[k][0], palette[k][1], palette[k][2]};
}

// "" or what is wrong with START for one person (check_world_rules says the rest).
std::string check_start(const person_start &s) {
  if (s.driver != "nav@1" && s.driver != "none")
    return "driver: '" + s.driver + "' is not one (nav@1, none)";
  if (!(s.speed > 0.0) || !std::isfinite(s.speed))
    return "speed: must be above 0";
  if (!(s.reach > 0.0) || !std::isfinite(s.reach))
    return "reach: must be positive";
  if (!std::isfinite(s.x) || !std::isfinite(s.y) || !std::isfinite(s.heading) ||
      !std::isfinite(s.gx) || !std::isfinite(s.gy))
    return "at:, heading: and goal: must be finite";
  for (const std::array<double, 2> &q : s.route)
    if (!std::isfinite(q[0]) || !std::isfinite(q[1]))
      return "route: its points must be finite";
  if (s.has_goal && !s.route.empty())
    return "a goal: and a route: both";
  return std::string();
}
} // namespace

struct WorldPeople::impl {
  struct person {
    person_info info;
    person_start start;      // as given, count 1
    std::uint64_t group = 0; // the entry it came in with: its start is drawn with the entry's
    int member = 0;          // ... and its place among them
    std::shared_ptr<const nav::coef_mlp> model; // null: the built-in net
    std::string model_key;
    std::uint64_t agent = 0; // its agent in the navigator (0: none)
    std::size_t leg = 0;     // the route point it walks to
    bool have_feet = false;
    double fx = 0.0, fy = 0.0;
    avatar_intent want;      // until the next tick
    std::uint64_t draws = 0; // its goals drawn since it was placed
    // Its route to its goal (grid A*, string-pulled): the points it walks through, the goal last,
    // the one its navigator steers for now, and the tick it was planned on.
    std::vector<std::array<double, 2>> way;
    std::size_t wi = 0;
    std::uint64_t planned = 0;
    std::string seen_goal[2]; // its goal keys' values as last read (n<id>, name)
  };
  struct group_draw {
    std::uint64_t seed = 0;
    int count = 0;
  };

  double dt = 1.0 / 120.0;
  double depth = 1.2;
  int every = 7;
  double tick_s = 7.0 / 120.0;
  std::vector<person> ppl; // in id order
  std::map<std::uint64_t, group_draw> groups;
  std::uint64_t next_id = 1, next_group = 1;
  std::uint64_t rev = 0, steps = 0, ticks = 0;
  std::shared_ptr<const nav::world_grid> grid; // as given
  std::shared_ptr<nav::world_grid> walk;       // the grid people walk on: deep water blocked
  std::vector<float> sdf;
  std::vector<std::uint8_t>
      plan_occ; // what a route keeps out of: walk's, grown a cell on a fine grid
  std::unique_ptr<nav::sim_world> sim;
  bool kin_stale = false;
  const WorldVehicles *vehicles = nullptr;
  std::vector<std::array<double, 2>> movers;
  nav::policy_library policies;
  cvc::app *app = nullptr;
  std::string key; // <prefix>.people ("" none)

  float nx(double x) const { return static_cast<float>((x - walk->center_x()) * kScale); }
  float ny(double y) const { return static_cast<float>((y - walk->center_y()) * kScale); }
  double wx(float x) const { return static_cast<double>(x) / kScale + walk->center_x(); }
  double wy(float y) const { return static_cast<double>(y) / kScale + walk->center_y(); }

  person *find(std::uint64_t id) {
    auto it = std::lower_bound(ppl.begin(), ppl.end(), id,
                               [](const person &p, std::uint64_t v) { return p.info.id < v; });
    return it != ppl.end() && it->info.id == id ? &*it : nullptr;
  }
  const person *find(std::uint64_t id) const { return const_cast<impl *>(this)->find(id); }

  // The grid sample nearest (x, y), clamped to the grid.
  void cell_of(double x, double y, int &r, int &c) const { walk->sample_of(x, y, r, c); }
  std::array<double, 2> point_of(int r, int c) const {
    const double h = walk->cell();
    return {walk->min_x + c * h, walk->min_y + r * h};
  }
  bool sees(double ax, double ay, double bx, double by) const {
    int r0 = 0, c0 = 0, r1 = 0, c1 = 0;
    cell_of(ax, ay, r0, c0);
    cell_of(bx, by, r1, c1);
    return nav::line_of_sight(plan_occ.data(), walk->rows, walk->cols, r0, c0, r1, c1);
  }

  // Person P's route from its feet to its goal: the corners of the shortest way round what is
  // blocked, then the goal; the goal alone when there is no way (its navigator then does what it
  // can) or it is in sight.
  void route(person &p) {
    p.way.clear();
    p.wi = 0;
    p.planned = ticks;
    if (!sees(p.fx, p.fy, p.info.gx, p.info.gy)) {
      int r0 = 0, c0 = 0, r1 = 0, c1 = 0;
      cell_of(p.fx, p.fy, r0, c0);
      cell_of(p.info.gx, p.info.gy, r1, c1);
      const std::vector<int> path =
          nav::astar(plan_occ.data(), walk->rows, walk->cols, r0, c0, r1, c1);
      if (path.size() >= 4) {
        const std::vector<int> corners =
            nav::simplify(plan_occ.data(), walk->rows, walk->cols, path.data(),
                          static_cast<int>(path.size() / 2));
        for (std::size_t k = 2; k + 2 < corners.size(); k += 2) // past its start, short of the end
          p.way.push_back(point_of(corners[k], corners[k + 1]));
      }
    }
    p.way.push_back({p.info.gx, p.info.gy});
  }

  // Its navigator steering for the route point it is at.
  void aim(person &p) {
    if (!p.agent || !sim)
      return;
    if (const int i = sim->index_of(p.agent); i >= 0)
      sim->retarget(i, nx(p.way[p.wi][0]), ny(p.way[p.wi][1]));
  }

  // On along its route: past each corner it has reached or can see beyond; planned again when it
  // cannot see the point it steers for (pushed off its way), at most once a second.
  void follow_route(person &p) {
    if (p.way.empty())
      return;
    const std::size_t was = p.wi;
    while (p.wi + 1 < p.way.size() &&
           (std::hypot(p.way[p.wi][0] - p.fx, p.way[p.wi][1] - p.fy) < kCorner ||
            sees(p.fx, p.fy, p.way[p.wi + 1][0], p.way[p.wi + 1][1])))
      ++p.wi;
    const std::uint64_t second = static_cast<std::uint64_t>(std::ceil(1.0 / tick_s));
    if (!sees(p.fx, p.fy, p.way[p.wi][0], p.way[p.wi][1]) && ticks >= p.planned + second) {
      route(p);
      aim(p);
    } else if (p.wi != was) {
      aim(p);
    }
  }

  // A free point at least kClearance from anything blocked, from SEED.
  bool draw_point(std::uint64_t seed, double &x, double &y) const {
    try {
      const std::vector<std::array<double, 2>> p =
          nav::free_points(*walk, sdf, seed, 1, kClearance, 0.0);
      x = p[0][0];
      y = p[0][1];
      return true;
    } catch (const std::exception &) {
      return false;
    }
  }

  // The navigator on the ground people walk: made again for a new ground, its agents with it.
  void make_navigator() {
    sim.reset();
    for (person &p : ppl)
      p.agent = 0;
    if (!walk)
      return;
    nav::sim_world::config c;
    nav::configure(c, *walk, kScale);
    c.range_m = 30.0;
    c.n_rays = 60;
    c.freeze_sense = true; // the ground, known
    c.veh.rr = static_cast<float>(kRadius * kScale);
    c.veh.d_hat = static_cast<float>(kBarrier * kScale);
    c.veh.dt = static_cast<float>(tick_s);
    c.veh.vmax = static_cast<float>(1.4 * kScale); // each person's own: set_vehicle_kinematics
    c.veh.L = static_cast<float>(kWheelbase * kScale);
    c.veh.delta_max = static_cast<float>(kLock);
    c.veh.a_max = static_cast<float>(kAccel * kScale);
    c.veh.a_lat_max = static_cast<float>(kLateral * kScale);
    c.veh.k_steer = 0.8f;
    c.veh.nsub = 5;
    c.veh.allow_reverse = false;
    c.reach_tol = static_cast<float>(0.5 * kScale);
    c.stop_at_goal = true;
    c.park_hold = true;
    c.sep_radius = kSepRadius * c.veh.rr;
    c.sep_gain = kSepGain * c.veh.rr;
    c.sep_side = kSepSide;
    c.sep_side_radius = kSepSideRadius * c.veh.rr;
    sim = std::make_unique<nav::sim_world>(c, walk->occupancy.data(), walk->occupancy.data(),
                                           nav::coef_mlp::default_biased(), nullptr, nullptr,
                                           nullptr, 0);
  }

  // Each person's start on the ground now (KEEP: the starts they have, a reset's), its first goal
  // and its agent. Everyone's epoch moves.
  void place_all(bool keep) {
    make_navigator();
    std::map<std::uint64_t, std::vector<std::array<double, 2>>> drawn;
    for (person &p : ppl) {
      if (!walk) {
        p.info.placed = false;
        continue;
      }
      if (!keep || !p.info.placed)
        choose_start(p, drawn);
      place(p);
    }
    ++rev;
  }

  void choose_start(person &p, std::map<std::uint64_t, std::vector<std::array<double, 2>>> &drawn) {
    const person_start &s = p.start;
    if (s.placed && !walk->occupied(s.x, s.y)) {
      p.info.x = s.x;
      p.info.y = s.y;
    } else {
      // Its entry's starts, drawn together so they keep apart.
      auto it = drawn.find(p.group);
      if (it == drawn.end()) {
        const group_draw &g = groups[p.group];
        std::vector<std::array<double, 2>> pts;
        try {
          pts = nav::free_points(*walk, sdf, mix(g.seed ^ (p.group << 20)), std::max(1, g.count),
                                 kClearance, kStartSep);
        } catch (const std::exception &) {
        }
        it = drawn.emplace(p.group, std::move(pts)).first;
      }
      const std::size_t m = static_cast<std::size_t>(p.member);
      if (m < it->second.size()) {
        p.info.x = it->second[m][0];
        p.info.y = it->second[m][1];
      } else {
        p.info.x = walk->center_x();
        p.info.y = walk->center_y();
      }
    }
  }

  // Person P at its start, facing its way, walking to its first goal.
  void place(person &p) {
    const person_start &s = p.start;
    p.leg = 0;
    p.draws = 0;
    p.info.arrived = false;
    if (s.driver == "none") {
      p.info.gx = p.info.x;
      p.info.gy = p.info.y;
      p.info.arrived = true;
    } else if (s.has_goal) {
      p.info.gx = s.gx;
      p.info.gy = s.gy;
    } else if (!s.route.empty()) {
      p.info.gx = s.route[0][0];
      p.info.gy = s.route[0][1];
    } else if (!draw_goal(p)) {
      p.info.gx = p.info.x;
      p.info.gy = p.info.y;
    }
    p.info.yaw = s.has_heading ? s.heading * 3.14159265358979323846 / 180.0
                               : std::atan2(p.info.gy - p.info.y, p.info.gx - p.info.x);
    p.info.placed = true;
    ++p.info.epoch;
    p.have_feet = false;
    p.fx = p.info.x;
    p.fy = p.info.y;
    p.want = avatar_intent{};
    p.want.yaw = p.info.yaw;
    p.agent = 0;
    p.way.clear();
    p.wi = 0;
    if (s.driver != "nav@1" || !sim)
      return;
    route(p);
    nav::sim_world::agent_spec a;
    a.x = nx(p.info.x);
    a.y = ny(p.info.y);
    a.goal_x = nx(p.way[0][0]);
    a.goal_y = ny(p.way[0][1]);
    a.heading = static_cast<float>(p.info.yaw);
    std::copy(p.info.color.begin(), p.info.color.end(), a.color);
    std::copy(p.info.color.begin(), p.info.color.end(), a.color2);
    a.team = p.info.team;
    a.name = p.info.name;
    a.policy = p.model;
    a.policy_key = p.model ? p.model_key : std::string();
    try {
      p.agent = sim->add_agent(a);
      kin_stale = true;
    } catch (const std::exception &) {
      p.agent = 0;
    }
  }

  bool draw_goal(person &p) {
    double x = 0.0, y = 0.0;
    if (!draw_point(mix((p.start.seed + 1) * 0x2545f4914f6cdd1dull ^ (p.info.id << 24) ^ ++p.draws),
                    x, y))
      return false;
    p.info.gx = x;
    p.info.gy = y;
    return true;
  }

  // Each agent's pace and limits: its person's own.
  void kinematics() {
    const int n = sim->size();
    std::vector<float> vmax(static_cast<std::size_t>(n), static_cast<float>(1.4 * kScale));
    std::vector<float> amax(static_cast<std::size_t>(n), static_cast<float>(kAccel * kScale));
    std::vector<float> L(static_cast<std::size_t>(n), static_cast<float>(kWheelbase * kScale));
    for (const person &p : ppl)
      if (p.agent)
        if (const int i = sim->index_of(p.agent); i >= 0)
          vmax[static_cast<std::size_t>(i)] = static_cast<float>(p.info.speed * kScale);
    if (n > 0)
      sim->set_vehicle_kinematics(vmax.data(), amax.data(), L.data(), n);
    kin_stale = false;
  }

  // Person P's next goal, once it has reached the one it walks to.
  void next_goal(person &p, int i) {
    const person_start &s = p.start;
    if (!s.route.empty()) {
      if (p.leg + 1 < s.route.size()) {
        ++p.leg;
      } else if (s.loop) {
        p.leg = 0;
      } else {
        p.info.arrived = true;
        return;
      }
      p.info.gx = s.route[p.leg][0];
      p.info.gy = s.route[p.leg][1];
    } else if (s.has_goal) {
      p.info.arrived = true;
      return;
    } else if (!draw_goal(p)) {
      return;
    }
    (void)i;
    route(p);
    aim(p);
  }

  void tick() {
    if (kin_stale)
      kinematics();
    const std::vector<walker_car> cars =
        vehicles ? vehicles->footprints() : std::vector<walker_car>{};
    // What the separation steers round: the participants, and each car's middle and ends.
    std::vector<float> others;
    others.reserve(2 * (movers.size() + 3 * cars.size()));
    for (const std::array<double, 2> &m : movers) {
      others.push_back(nx(m[0]));
      others.push_back(ny(m[1]));
    }
    for (const walker_car &c : cars)
      for (const double k : {-1.0, 0.0, 1.0}) {
        others.push_back(nx(c.x + k * c.half_length * std::cos(c.yaw)));
        others.push_back(ny(c.y + k * c.half_length * std::sin(c.yaw)));
      }
    sim->set_foreign_agents(std::move(others));
    // Each agent where its person's feet are (its heading and pace its own), steering for the next
    // point on its route.
    for (person &p : ppl)
      if (p.agent) {
        if (p.have_feet)
          if (const int i = sim->index_of(p.agent); i >= 0)
            sim->set_pose(i, nx(p.fx), ny(p.fy), sim->headings()[i], sim->speeds_normalized()[i]);
        if (!p.info.arrived)
          follow_route(p);
      }
    sim->step(1);
    ++ticks;
    const float *o = sim->positions_normalized();
    const float *th = sim->headings();
    walker_params wp;
    wp.radius = kRadius;
    for (person &p : ppl) {
      if (!p.agent)
        continue;
      const int i = sim->index_of(p.agent);
      if (i < 0)
        continue;
      const double ax = wx(o[2 * i]), ay = wy(o[2 * i + 1]);
      double vx = (ax - p.fx) / tick_s, vy = (ay - p.fy) / tick_s;
      const double pace = std::hypot(vx, vy);
      if (pace > p.info.speed) {
        vx *= p.info.speed / pace;
        vy *= p.info.speed / pace;
      }
      double ox = vx, oy = vy;
      if (!cars.empty())
        walker_velocity(p.fx, p.fy, vx, vy, cars, ox, oy, wp);
      p.want = avatar_intent{};
      p.want.move = cvc::physics::vec3{ox, oy, 0.0};
      p.want.yaw = std::hypot(ox, oy) > 0.05 ? std::atan2(oy, ox) : static_cast<double>(th[i]);
      if (!p.info.arrived && std::hypot(p.info.gx - p.fx, p.info.gy - p.fy) < p.start.reach)
        next_goal(p, i);
    }
  }
};

WorldPeople::WorldPeople(double fixed_dt, double depth) : _impl(std::make_unique<impl>()) {
  impl &d = *_impl;
  d.dt = fixed_dt > 0.0 && std::isfinite(fixed_dt) ? fixed_dt : cvc::kSimQuantum;
  d.depth = depth;
  d.every = std::max(1, static_cast<int>(std::lround(cvc::sim_tick(d.dt) / d.dt)));
  d.tick_s = d.every * d.dt;
}

WorldPeople::~WorldPeople() = default;

void WorldPeople::spawn_starts(const std::vector<person_start> &starts,
                               std::vector<std::string> *warnings) {
  impl &d = *_impl;
  for (std::size_t k = 0; k < starts.size(); ++k) {
    const person_start &s = starts[k];
    const std::string at = "ari: world: avatars: start: [" + std::to_string(k) + "]";
    if (std::string e = check_start(s); !e.empty()) {
      if (warnings)
        warnings->push_back(at + " " + e);
      continue;
    }
    std::shared_ptr<const nav::coef_mlp> model;
    std::string key;
    if (!s.policy.empty() && s.policy != "builtin") {
      try {
        const nav::policy_library::entry e = d.policies.get(nav::policy_ref{s.policy, ""});
        model = e.model;
        key = e.key;
      } catch (const std::exception &ex) {
        if (warnings)
          warnings->push_back(at + " policy: " + ex.what() +
                              "; its people steer by the built-in net");
      }
    }
    const std::uint64_t group = d.next_group++;
    d.groups[group] = impl::group_draw{s.seed, s.count};
    for (int m = 0; m < s.count; ++m) {
      impl::person p;
      p.start = s;
      p.start.count = 1;
      p.group = group;
      p.member = m;
      p.model = model;
      p.model_key = key;
      p.info.id = d.next_id++;
      const std::string base = s.name.empty() ? std::string("person") : s.name;
      p.info.name = s.count > 1 ? base + " " + std::to_string(m + 1) : base;
      p.info.archetype = s.archetype;
      p.info.driver = s.driver;
      p.info.policy = s.policy;
      p.info.team = s.team;
      p.info.color = s.has_color ? std::array<float, 3>{static_cast<float>(s.color[0]),
                                                        static_cast<float>(s.color[1]),
                                                        static_cast<float>(s.color[2])}
                                 : team_color(s.team);
      p.info.speed = s.speed;
      d.ppl.push_back(std::move(p));
    }
  }
  // On the ground now, when there is one: the newcomers placed, the others as they are.
  if (d.walk && d.sim) {
    std::map<std::uint64_t, std::vector<std::array<double, 2>>> drawn;
    for (impl::person &p : d.ppl)
      if (!p.info.placed) {
        d.choose_start(p, drawn);
        d.place(p);
      }
  }
  ++d.rev;
}

std::uint64_t WorldPeople::spawn(const person_start &start, std::string *why) {
  if (std::string e = check_start(start); !e.empty()) {
    if (why)
      *why = e;
    return 0;
  }
  person_start s = start;
  s.count = 1;
  std::vector<std::string> warns;
  const std::uint64_t id = _impl->next_id;
  spawn_starts({s}, &warns);
  if (!warns.empty() && why)
    *why = warns.front();
  return _impl->find(id) ? id : 0;
}

bool WorldPeople::despawn(std::uint64_t id) {
  impl &d = *_impl;
  impl::person *p = d.find(id);
  if (!p)
    return false;
  if (p->agent && d.sim) {
    d.sim->remove_agent(p->agent);
    d.kin_stale = true;
  }
  d.ppl.erase(d.ppl.begin() + (p - d.ppl.data()));
  ++d.rev;
  return true;
}

void WorldPeople::set_ground(std::shared_ptr<const cvc::nav::world_grid> grid) {
  impl &d = *_impl;
  if (grid == d.grid && (grid != nullptr) == (d.walk != nullptr))
    return;
  d.grid = std::move(grid);
  d.walk.reset();
  d.sdf.clear();
  if (d.grid) {
    d.walk = std::make_shared<cvc::nav::world_grid>(
        cvc::nav::medium_grid(*d.grid, cvc::nav::plant_medium::land, d.depth));
    d.sdf = cvc::nav::signed_distance(*d.walk);
    // A route keeps a cell from what is blocked on a fine grid (a person's width and a margin);
    // on a coarse one a cell would close a street, so the navigator's barrier keeps it off.
    d.plan_occ = d.walk->cell() < 1.5
                     ? cvc::nav::inflate(d.walk->occupancy.data(), d.walk->rows, d.walk->cols, 1)
                     : d.walk->occupancy;
  }
  d.steps = 0;
  d.place_all(/*keep=*/false);
}

void WorldPeople::world_reset() {
  impl &d = *_impl;
  d.steps = 0;
  d.place_all(/*keep=*/true);
}

void WorldPeople::set_vehicles(const WorldVehicles *vehicles) { _impl->vehicles = vehicles; }

void WorldPeople::set_movers(std::vector<std::array<double, 2>> xy) {
  _impl->movers = std::move(xy);
}

void WorldPeople::set_feet(std::uint64_t id, const cvc::physics::body_state &feet) {
  if (impl::person *p = _impl->find(id)) {
    p->fx = feet.position.x;
    p->fy = feet.position.y;
    p->have_feet = std::isfinite(p->fx) && std::isfinite(p->fy);
    if (!p->have_feet) {
      p->fx = p->info.x;
      p->fy = p->info.y;
    }
  }
}

void WorldPeople::before_step() {
  impl &d = *_impl;
  if (d.ppl.empty() || !d.sim)
    return;
  if (d.steps++ % static_cast<std::uint64_t>(d.every) == 0)
    d.tick();
}

bool WorldPeople::intent(std::uint64_t id, avatar_intent &out) const {
  const impl::person *p = _impl->find(id);
  if (!p || !p->info.placed)
    return false;
  out = p->want;
  return true;
}

bool WorldPeople::set_goal(std::uint64_t id, double x, double y) {
  impl &d = *_impl;
  impl::person *p = d.find(id);
  if (!p || !std::isfinite(x) || !std::isfinite(y))
    return false;
  p->start.route.clear();
  p->start.loop = false;
  p->start.has_goal = true;
  p->start.gx = x;
  p->start.gy = y;
  p->info.gx = x;
  p->info.gy = y;
  p->info.arrived = false;
  if (p->agent && d.sim) {
    d.route(*p);
    d.aim(*p);
  }
  return true;
}

bool WorldPeople::set_route(std::uint64_t id, const std::vector<std::array<double, 2>> &route,
                            bool loop) {
  impl &d = *_impl;
  impl::person *p = d.find(id);
  if (!p || route.empty())
    return false;
  for (const std::array<double, 2> &q : route)
    if (!std::isfinite(q[0]) || !std::isfinite(q[1]))
      return false;
  p->start.has_goal = false;
  p->start.route = route;
  p->start.loop = loop;
  p->leg = 0;
  p->info.gx = route[0][0];
  p->info.gy = route[0][1];
  p->info.arrived = false;
  if (p->agent && d.sim) {
    d.route(*p);
    d.aim(*p);
  }
  return true;
}

void WorldPeople::set_keys(cvc::app *app, const std::string &people_key) {
  _impl->app = app;
  _impl->key = people_key;
}

void WorldPeople::poll() {
  impl &d = *_impl;
  if (!d.app || d.key.empty())
    return;
  cvc::state *base = d.app->root().findDescendant(d.key);
  if (!base)
    return;
  const std::string sep(cvc::state::SEPARATOR);
  for (std::size_t k = 0; k < d.ppl.size(); ++k) {
    impl::person &p = d.ppl[k];
    const std::string names[2] = {"n" + std::to_string(p.info.id),
                                  cvc::state::isValidStateName(p.info.name) ? p.info.name
                                                                            : std::string()};
    for (int j = 0; j < 2; ++j) {
      if (names[j].empty())
        continue;
      cvc::state *leaf = base->findDescendant(names[j] + sep + "goal");
      const std::string v = leaf ? leaf->value() : std::string();
      if (v == p.seen_goal[j])
        continue;
      p.seen_goal[j] = v;
      // "x, y" (or "x y"): a goal; anything else is ignored.
      char *end = nullptr;
      const double x = std::strtod(v.c_str(), &end);
      if (end == v.c_str())
        continue;
      while (*end == ',' || *end == ' ')
        ++end;
      const char *ys = end;
      const double y = std::strtod(ys, &end);
      if (end != ys)
        set_goal(p.info.id, x, y);
    }
  }
}

std::vector<person_info> WorldPeople::people() const {
  std::vector<person_info> out;
  out.reserve(_impl->ppl.size());
  for (const impl::person &p : _impl->ppl)
    out.push_back(p.info);
  return out;
}

std::uint64_t WorldPeople::revision() const { return _impl->rev; }
std::size_t WorldPeople::size() const { return _impl->ppl.size(); }
double WorldPeople::tick_seconds() const { return _impl->tick_s; }
int WorldPeople::steps_per_tick() const { return _impl->every; }
std::uint64_t WorldPeople::ticks() const { return _impl->ticks; }

} // namespace ariadne
} // namespace cvc
