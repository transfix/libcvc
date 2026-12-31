/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Go2 push study, natively (C-PHAST, Section 4.5 and Appendix L: Fig. 6's response to lateral
// pushes; Phase 6 of docs/roadmap/PH-COMPOSE-ROADMAP.md). MuJoCo is the truth; cvc::ph predicts.
//
// The robot stands on MuJoCo's floor under its stance servos (MuJoCo's position actuators, the
// gains `cvc mujoco stand` uses). After `settle` seconds its body's velocity changes by `push`
// along `axis` (as Isaac Lab's push_by_setting_velocity does it, the paper's push). One control
// step later (`delay`, the paper's step 76 after its push at 75) the measured state is handed to
// the model:
//
//   - the forecast: the floating Go2 (floating.h, go2_body_law) with the joints' dry friction, on
//     four feet and the 42 body points where a fallen Go2 meets the floor, each a MuJoCo soft
//     contact (attach_foot with go2_foot_contact and go2_body_contact, their constants derived
//     from go2.xml, MuJoCo's documented solver parameters and the model's own invweight0), its
//     servos re-run on the predicted state every MuJoCo step, as the paper re-runs its frozen
//     policy on predicted observations, rolled out by Algorithm 2 (Cayley coupling on frozen
//     blocks, the inputs with the coupling);
//   - the replay: the floating Go2 alone, given the actuator and constraint forces MuJoCo applied
//     (a check of the body and its legs, apart from the contact law).
//
// Both are compared with MuJoCo's own continuation, joint by joint, over the whole horizon (and up
// to MuJoCo's failure, when it fails within it), and the forecast's energy books (the step's own,
// step_ledger) with MuJoCo's (mujoco_books over the same interval). MuJoCo also runs on for
// `evaluate` seconds to judge recovery with the paper's failure predicate (base below 0.18 m, roll
// or pitch past 0.85 rad, checked every control step).
//
// The paper's runs use a frozen RL locomotion policy in Isaac Lab and a learned body-plus-legs
// model; here the policy is the stance servo and the model's physics is known (from go2.xml), so
// the numbers measure the model's mechanics and contact law, not a learned law. Needs a libcvc
// built with CVC_WITH_MUJOCO (go2_push_study throws cvc::unsupported_exception without it).

#ifndef __CVC_PH_GO2_PUSH_H__
#define __CVC_PH_GO2_PUSH_H__

#include <cvc/ph/mechanical.h>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

struct go2_push_options {
  std::string model;          // the Menagerie's unitree_go2/scene.xml
  double kp = 60.0, kd = 2.0; // the stance servos (N m / rad, N m s / rad)
  double settle = 1.5;        // s on the floor before the push
  double push = 1.0;          // the body's velocity change (m/s)
  int axis = 1;               // along world x (0) or y (1, lateral)
  double delay = 0.02;        // s from the push to the decision (whole control steps)
  double horizon = 0.48;      // s forecast (24 control steps; a whole number of them)
  double control_dt = 0.02;   // the paper's control step: the report's sampling and the failure
                              // checks' (a whole number of MuJoCo steps)
  double evaluate = 2.8;      // s MuJoCo runs on after the push to judge it (140 control steps)
  int substeps = 4;           // the model's steps per MuJoCo step
  // The model: the joints' dry friction, the body points' contacts, and the coupling step on
  // frozen blocks (false: the finite-difference reference, slower, the same to its tolerance).
  bool dry_friction = true, body_contacts = true, frozen_coupling = true;
  double fail_height = 0.18, fail_tilt = 0.85;
};

// Energy books over the forecast's interval (J): the change in the robot's energy (kinetic and
// gravity) and the work each kind of force did on it; residual = energy - the rest.
struct go2_push_books {
  double energy = 0.0;
  double actuators = 0.0;
  double contacts = 0.0; // every contact with the floor (negative: taken out of the robot)
  double damping = 0.0;  // the joints' viscous damping
  double friction = 0.0; // the joints' dry friction
  double other = 0.0;    // joint limits, pushes and the rest (MuJoCo's; the model has none)
  double residual = 0.0;
};

struct go2_push_result {
  double push = 0.0;
  int axis = 1;
  // MuJoCo's outcome: failure_step is control steps after the push (-1: it recovered).
  bool fell = false;
  int failure_step = -1;
  double min_height = 0.0, max_tilt = 0.0; // base height (m) and roll or pitch (rad) after the push
  // Failure within the horizon, by the same predicate (control steps after the decision, -1:
  // none), and the control steps up to MuJoCo's (the horizon's when it does not fail in it).
  int truth_failure = -1, forecast_failure = -1;
  int compared = 0;
  // The forecast against MuJoCo. joint_rmse: one per control step, over the 12 joints;
  // joint_error, replay_error: per joint (MuJoCo's order: FL, FR, RL, RR, each hip, thigh, calf),
  // RMSE over every MuJoCo step of the horizon (rad); the same over every joint and step, and up to
  // MuJoCo's failure.
  std::vector<double> joint_rmse, joint_error, replay_error;
  double forecast_rmse = 0.0, replay_rmse = 0.0, forecast_rmse_to_failure = 0.0;
  double height_error = 0.0, tilt_error = 0.0; // the forecast's base height (m) and tilt (rad), RMS
  double replay_height_error = 0.0;
  // The books over the horizon.
  go2_push_books truth, forecast;
  // A forecast step that does not converge (step_stats::converged: an unsolved coupling stage, or
  // a local solve at its cap) is taken again as two of half its length, down to an eighth.
  // retaken counts the retakes; unsolved, the steps (of whatever length) that still did not
  // converge, whose results are kept.
  int retaken = 0, unsolved = 0;
  double seconds = 0.0; // the forecast's wall time
};

go2_push_result go2_push_study(const go2_push_options &o);

// One JSON object.
std::string to_json(const go2_push_result &r);

} // namespace ph
} // namespace cvc

#endif
