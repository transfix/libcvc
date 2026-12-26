/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The camera-key controller (camera_rig.h): cvcGL's CameraController and the scene mirror's
// renderers both read a viewer's camera from it.

#include <cmath>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/camera_rig.h>
#include <cvc/core/app.h>
#include <gtest/gtest.h>
#include <string>

namespace ca = cvc::ariadne;

TEST(CameraRig, FramesABoxFromItsFrameKeyAndTracksANode) {
  cvc::app app;
  ca::CameraRig rig(app, "doc.viewers.main.camera");
  // The keys are seeded with CameraController's defaults.
  EXPECT_EQ(ca::read_or<int>(app, "doc.viewers.main.camera.mode", -1), 0);
  ca::write(app, "doc.viewers.main.camera.frame", std::string("-10 -10 0 10 10 4"));
  ca::camera_view v = rig.update(0.0);
  // Orbiting the box's centre.
  EXPECT_NEAR(v.focal[0], 0.0, 1e-9);
  EXPECT_NEAR(v.focal[1], 0.0, 1e-9);
  EXPECT_NEAR(v.focal[2], 2.0, 1e-9);
  EXPECT_GT(std::hypot(v.eye[0], v.eye[1]), 1.0);
  // Track a node 100 m east: the camera ends up looking at it.
  double target[3] = {100.0, 0.0, 0.0};
  rig.set_node_lookup([&target](const std::string &name, double out[3]) {
    if (name != "car")
      return false;
    std::copy(target, target + 3, out);
    return true;
  });
  ca::write(app, "doc.viewers.main.camera.track.target", std::string("car"));
  ca::write(app, "doc.viewers.main.camera.mode", 2);
  for (int f = 0; f < 600; ++f)
    v = rig.update(1.0 / 60.0);
  EXPECT_EQ(v.mode, ca::camera_mode::Track);
  EXPECT_NEAR(v.focal[0], 100.0, 1.0);
  EXPECT_LT(std::fabs(v.eye[0] - 100.0), 80.0);
}
