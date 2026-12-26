/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Bodies' poses between the last two physics steps (physics/pose_binding.h), as cvcGL's
// physics_scene_binding and the scene mirror pose their nodes.

#include <cmath>
#include <cstdint>
#include <cvc/core/world_clock.h>
#include <cvc/physics/pose_binding.h>
#include <cvc/physics/world.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <vector>

namespace phys = cvc::physics;

namespace {

phys::world_config null_config() {
  phys::world_config c;
  c.backend = phys::backend::null;
  c.fixed_dt = 0.01;
  return c;
}

cvc::world_clock clock_at(double fixed_dt = 0.01) {
  cvc::world_clock::config cc;
  cc.fixed_dt = fixed_dt;
  return cvc::world_clock(cc);
}

struct probe : phys::pose_binding::target {
  bool gone = false;
  double x = std::nan(""), z = std::nan("");
  int poses = 0;
  bool expired() const override { return gone; }
  void pose(const double w[16]) override {
    x = w[3];
    z = w[11];
    ++poses;
  }
};

} // namespace

TEST(PoseBinding, PosesATargetBetweenTheLastTwoSteps) {
  phys::world w(null_config());
  phys::body_desc d;
  d.shape = phys::box{{0.1, 0.1, 0.1}};
  d.motion = phys::motion_type::kinematic;
  d.linear_velocity = {1.0, 0.0, 0.0}; // 1 m/s: 0.01 m a step
  const phys::body_id id = w.add_body(d);
  auto clock = clock_at();
  phys::pose_binding view(w);
  auto t = std::make_shared<probe>();
  const double lift[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0.5, 0, 0, 0, 1};
  view.bind(id, t, lift); // the visual 0.5 m above the body
  view.follow(clock);
  clock.advance_ticks(10);
  EXPECT_EQ(view.follow(clock), 10u);
  view.present(0.5);
  ASSERT_EQ(t->poses, 1);
  EXPECT_NEAR(t->x, 0.095, 1e-9); // halfway between steps 9 and 10
  EXPECT_NEAR(t->z, 0.5, 1e-12);
  EXPECT_EQ(view.node_count(), 1u);
  t->gone = true; // its node went: dropped at the next present
  clock.advance_ticks(1);
  view.follow(clock);
  view.present(0.0);
  EXPECT_EQ(view.node_count(), 0u);
}

TEST(PoseBinding, AGroupHearsEveryBodyAtOnce) {
  phys::world w(null_config());
  std::vector<phys::body_id> ids;
  for (int i = 0; i < 3; ++i) {
    phys::body_desc d;
    d.shape = phys::box{{0.1, 0.1, 0.1}};
    d.motion = phys::motion_type::kinematic;
    d.position = {static_cast<double>(i), 0.0, 0.0};
    d.linear_velocity = {0.0, 2.0, 0.0};
    ids.push_back(w.add_body(d));
  }
  auto clock = clock_at();
  phys::pose_binding view(w);
  std::map<std::uint32_t, double> y;
  view.bind_group(ids, [&y](const std::vector<phys::pose_tracker::sample> &s) {
    for (const auto &e : s)
      y[e.id.value] = e.pose.position.y;
  });
  view.follow(clock);
  clock.advance_ticks(5);
  view.follow(clock);
  view.present(1.0);
  ASSERT_EQ(y.size(), 3u);
  for (const auto &[id, v] : y)
    EXPECT_NEAR(v, 0.1, 1e-9);
  EXPECT_EQ(view.group_count(), 1u);
}
