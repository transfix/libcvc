/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph's Go2 lab: one recovery command chosen after a push (C-PHAST, Section 4.5 and Appendix
// L.2, "Single-decision command selection", Table 12), natively, with MuJoCo as the truth. It is
// the microgrid lab's loop (microgrid_lab.h) on the Go2, and the push study's model (go2_push.h)
// under a locomotion controller.
//
// One decision point, end to end:
//
//   1. The truth: MuJoCo's Go2 (cvc::physics::legged_robot) under the stand-in trot
//      (go2_gait_controller) on its nominal command, from a stand at the episode's start. At the
//      start of control step push_step its body's velocity changes by sign x push along axis (as
//      Isaac Lab's push_by_setting_velocity does it, the paper's push). At the start of
//      decision_step (one control step later, the paper's step 76 after its push at 75) the lab
//      decides, once.
//   2. The estimate: MuJoCo's state at the decision plus seeded sensor noise (go2_lab_noise: the
//      joint encoders and rates, the base's orientation, spin, velocity and height; its x and y
//      are kept, the floor being flat). Each draw for the bounds adds fresh noise of the same
//      spread, times draw_sigmas, to the estimate.
//   3. The forecast, per candidate command and per start (the estimate, then each draw): the
//      floating Go2 of the push study on its four feet and (body_contacts) the 42 body points,
//      with the gait's joints (its viscous damping, 0, and the Menagerie's armature and dry
//      friction). A clone of the controller as it was at the decision, its command set to the
//      candidate's, is re-run every control step on the predicted observation (the base's pose
//      and velocities, the joints, the feet down from the predicted contacts), as the paper
//      re-runs its frozen policy on predicted observations. Its targets are servoed every MuJoCo
//      step as MuJoCo's position actuators servo them: kp (target - q) - kd qdot on the predicted
//      state, the target held to the joint's range and the torque to the actuator's. Default
//      stance holds the controller's stand pose, with no gait. Algorithm 2 rolls it out at
//      `substeps` model steps per MuJoCo step, keeping its own books (step_ledger), over the
//      hold (hold_steps control steps).
//   4. The cards: make_card over the forecast's control steps (go2_lab_card_spec), bounded by the
//      draws (the largest |card(draw) - card(estimate)| per entry, sampled bounds as query.h's),
//      ranked by rank_candidates as the microgrid lab ranks: feasible when the failure predicate
//      holds off (min_height >= fail_height, max_tilt <= fail_tilt); the score is max_tilt.
//   5. Execution in MuJoCo from the decision's snapshot: the chosen command held for hold_steps
//      control steps, then the nominal command to the episode's end; every other candidate is
//      executed the same way (the forced branches, the paper's Panel B and its oracle). Under
//      default stance the controller does not run, and it resumes from its state at the decision.
//      The choice (go2_lab_result::executed, which says what is executed on abstain) is then
//      executed once more on the robot that ran the run-up, to check that it gives its forced
//      branch's bits.
//   6. The checks: each candidate's actual card over the hold (the same make_card over MuJoCo's
//      control steps), every certificate against it, the choice's regret, and the rows of Table 12
//      for this scenario: the survival of the choice, of the nominal continuation, of a fixed
//      command and of the oracle (the longest-surviving branch).
//
// Why max_tilt is the score. The failure predicate is the base's height and its roll and pitch;
// after a lateral push the robot falls by rolling, and its height follows the roll. The largest
// roll or pitch the forecast reaches over the hold is how near the candidate comes to failing,
// in the predicate's own units, so the lowest is the safest. It reads the forecast's motion
// only; the energy readouts (energy_growth, actuator_work, dissipation, ledger_residual) are on
// the card for the app and the report, not in the score.
//
// Survival, as Table 12 counts it: the control steps completed without meeting the failure
// predicate (base below fail_height, or roll or pitch past fail_tilt, checked at the end of every
// control step from settle_steps on), stopping at the first failure; episode_steps when there is
// none. Control steps are numbered from 0 at the episode's start; step k runs from k control_dt
// to (k + 1) control_dt, and a failure "at step k" is met at its end, so its survival is k.
//
// How this differs from the paper's experiment. The paper's policy is a frozen RL policy in
// Isaac Lab and its forecast a learned body-plus-legs runtime with a support-conditioned damping
// correction, scored by a pairwise selector trained on development scenarios. Here the policy is
// the hand-written stand-in trot (go2_gait.h; trained checkpoints drop in through
// legged_policy.h later), the model's physics is known (go2.xml, MuJoCo's documented contact
// parameters), the forecast covers the whole hold, and the choice is the certified ranking's,
// with bounds sampled over the estimate's noise: evidence, not a proof. The stand-in's command
// range is narrower than Isaac's (vx -0.4 to 0.5, vy +-0.3, wz +-1.2), so the labels are scaled
// into it (go2_lab_library).
//
// Needs a libcvc built with CVC_WITH_MUJOCO: run_go2_lab checks the scenario first (throwing
// std::invalid_argument), then throws cvc::unsupported_exception without MuJoCo.

#ifndef __CVC_PH_GO2_LAB_H__
#define __CVC_PH_GO2_LAB_H__

#include <array>
#include <cstdint>
#include <cvc/ph/go2_push.h>
#include <cvc/ph/query.h>
#include <cvc/physics/go2_gait.h>
#include <limits>
#include <string>
#include <vector>

namespace cvc {
namespace ph {

// A candidate: a velocity command handed to the controller (forward m/s, left m/s, yaw rate
// rad/s, in the heading frame; clipped to the controller's range), or default stance.
struct go2_lab_command {
  std::string name;
  bool stance = false; // default stance: the servos hold the controller's stand pose, no gait
  double vx = 0.0, vy = 0.0, wz = 0.0;
};

// The nine labels of Appendix L.2, scaled into the stand-in's range: nominal (the scenario's
// running command), hold (0, 0, 0), forward (0.5, 0, 0), backward (-0.4, 0, 0), left (0, 0.3, 0),
// right (0, -0.3, 0), turn-left (0, 0, 0.75), turn-right (0, 0, -0.75) and default stance.
std::vector<go2_lab_command> go2_lab_library(const cvc::physics::vec3 &nominal);

// The sensors' noise at the decision (standard deviations).
struct go2_lab_noise {
  double encoder = 0.002;    // the joint angles (rad)
  double joint_rate = 0.05;  // the joint rates (rad/s)
  double orientation = 0.01; // the base's rotation, about each of its axes (rad)
  double spin = 0.02;        // the base's angular velocity, each axis (rad/s)
  double velocity = 0.05;    // the base's linear velocity, each axis (m/s)
  // The base's height (m). Small: a Go2's estimator takes it from the legs on the floor, and an
  // error of its own pushes the stance feet into the floor or lifts them off it, where the contacts
  // are stiff.
  double height = 0.0005;
};

struct go2_lab_scenario {
  std::string model; // the Menagerie's unitree_go2/scene.xml
  // The controller and the command it runs on, before and after the decision's hold.
  cvc::physics::go2_gait_options gait;
  cvc::physics::vec3 nominal{0.5, 0.0, 0.0};
  // The push: the body's velocity changes by sign x push (m/s) along world x (axis 0) or y (1).
  double push = 2.0;
  int axis = 1, sign = 1;
  // The timeline, in control steps of control_dt (the controller's period): the push at the
  // start of push_step, the decision at the start of decision_step, the command held for
  // hold_steps, the episode's end at episode_steps; failure checks from settle_steps on.
  int push_step = 75, decision_step = 76, hold_steps = 24, episode_steps = 140, settle_steps = 20;
  double control_dt = 0.02;
  // The candidates (empty: go2_lab_library(nominal)), and the label of the fixed command Table 12
  // compares against (the paper's best fixed command, "right"; empty or absent: none).
  std::vector<go2_lab_command> commands;
  std::string fixed = "right";
  // The estimate and the bounds: the noise, its seed, the draws and their spread.
  go2_lab_noise noise;
  std::uint64_t seed = 1;
  int draws = 4;
  double draw_sigmas = 2.0;
  // The model (as go2_push_options): model steps per MuJoCo step, the joints' dry friction, the
  // body points' contacts, the coupling step on frozen blocks.
  int substeps = 4;
  bool dry_friction = true, body_contacts = true, frozen_coupling = true;
  // For interactive use: feet-only contacts (the body points only matter once the robot is down,
  // and cost the forecast most of its time) and at most fast_draws draws.
  bool fast = false;
  int fast_draws = 4;
  double fail_height = 0.18, fail_tilt = 0.85; // the failure predicate (m, rad)
  int threads = 0; // workers for the forecasts and the branches (0: the hardware's); the results
                   // are the same bits for any count
};

// The presets (docs/PH_COMPOSE.md, "The Go2 lab: command selection", has what each gives):
//   lateral       the default: +2 m/s along y; the nominal command and three others fall inside
//                 the hold, four recover
//   lateral-mild  +1.75 m/s along y: the failures come after the hold, with the nominal command
//   back opposite      -1.75 m/s along y frontal       -2 m/s along x (a push on the robot's front)
//   hard          +2.5 m/s along y: no candidate recovers (the library's limit, Appendix L.2's)
// Throws std::invalid_argument for an unknown name.
std::vector<std::string> go2_lab_presets();
go2_lab_scenario go2_lab_preset(const std::string &name, const std::string &model = {});

// Throws std::invalid_argument naming what is wrong with a scenario (needs no MuJoCo).
void go2_lab_check(const go2_lab_scenario &s);

// One control step's end (or a trajectory's start) of the truth or of a forecast.
struct go2_lab_frame {
  int step = 0;                                    // control steps since the episode's start
  double time = 0.0;                               // s, step x control_dt
  std::array<double, 3> base_position{};           // world (m)
  std::array<double, 4> base_rotation{1, 0, 0, 0}; // world from base (w, x, y, z), unit
  std::array<double, 3> base_velocity{};           // world (m/s)
  double roll = 0.0, pitch = 0.0;                  // rad, the failure predicate's
  std::array<double, 12> joints{};                 // rad, MuJoCo's order (FL, FR, RL, RR; each
                                                   // hip, thigh, calf)
  // Per leg (FL, FR, RL, RR), world (m), for drawing: the hip (abduction) joint, the thigh joint,
  // the knee (the calf joint) and the foot sphere's centre.
  std::array<std::array<double, 3>, 16> legs{};
  double energy = 0.0;  // kinetic + gravity (J): MuJoCo's own (mjENBL_ENERGY), or the model's H
  go2_push_books books; // over the control step that ends here (zeros at a trajectory's start):
                        // MuJoCo's (the differences of mujoco_robot::books()), or the model's
                        // own (step_ledger: actuators = supplied, contacts = what they took
                        // less what they store, damping and friction = the joints' loss)
};

// A candidate's forecast from the estimate: hold_steps + 1 frames from the decision.
struct go2_lab_forecast {
  std::vector<go2_lab_frame> frames;
  int failure_step = -1; // the first control step whose end meets the predicate (-1: none)
  // Steps retaken at half length and steps that did not converge even so (go2_push_result's).
  int retaken = 0, unsolved = 0;
  double seconds = 0.0; // wall time of this forecast
};

// A candidate executed in MuJoCo from the decision's snapshot: its command held for hold_steps,
// then the nominal command to the episode's end (episode_steps - decision_step + 1 frames).
struct go2_lab_branch {
  std::vector<go2_lab_frame> frames;
  int failure_step = -1; // the first control step whose end meets the predicate (-1: none); a
                         // failure in the run-up is every branch's
  int survival = 0;      // failure_step, or episode_steps when there is none
  bool recovered = false;
  std::uint64_t digest = 0; // legged_robot::digest() at the episode's end
  double seconds = 0.0;     // wall time of this execution
};

struct go2_lab_candidate {
  go2_lab_command command;
  // The model's card from the estimate, its sampled bounds, and the draws' cards; the actual
  // card, the same entries over MuJoCo's branch over the hold.
  action_card predicted, actual;
  card_bounds bounds;
  std::vector<action_card> draws;
  int draws_retaken = 0, draws_unsolved = 0; // the draws' forecasts' steps, summed
  go2_lab_forecast forecast;
  go2_lab_branch branch;
  // The forecast against the branch over the hold, at its control steps: the joints (RMSE over
  // the 12 and the steps; and per step), the base's height and tilt (max of |roll|, |pitch|),
  // RMS, and the base's distance from MuJoCo's at the hold's end (m).
  double joint_rmse = 0.0;
  std::vector<double> joint_rmse_steps;
  double height_rmse = 0.0, tilt_rmse = 0.0, position_error = 0.0;
  // The books summed over the hold: the forecast's and MuJoCo's.
  go2_push_books forecast_books, truth_books;
  bool covered = true; // every |predicted - actual| card entry within its bound
};

struct go2_lab_result {
  go2_lab_scenario scenario; // as run (fast applied, the library filled in)
  // The truth from the episode's start to the decision (decision_step + 1 frames), and a failure
  // in it (-1: none).
  std::vector<go2_lab_frame> runup;
  int runup_failure = -1;
  std::array<double, 3> base_half_extents{}; // the base's collision box (go2.xml), m
  // The estimate against MuJoCo's state at the decision: the largest |error| of the joint angles
  // (rad) and rates (rad/s), the base's rotation (rad), velocity (m/s) and height (m).
  double estimate_joint_error = 0.0, estimate_rate_error = 0.0, estimate_orientation_error = 0.0,
         estimate_velocity_error = 0.0, estimate_height_error = 0.0;
  std::vector<card_entry> spec;
  std::vector<card_limit> limits;
  card_objective objective;
  std::vector<go2_lab_candidate> candidates;
  ranking predicted; // from the model's cards and bounds
  ranking actual;    // MuJoCo's cards with zero bounds
  // The choice (predicted.best; -1 on abstain), and the branch executed for it. On abstain the
  // robot still has to be driven: the lab executes the lowest predicted score among the
  // candidates not rejected (unresolved, so uncertified), or the nominal continuation when every
  // one is rejected.
  int chosen = -1, executed = -1;
  bool replayed = false; // executing it again gave its forced branch's digest and survival
  // The truth's score of the choice minus the truth's best admitted score: NaN (null in the JSON)
  // when the lab abstained, the choice breaks a limit in the truth, or the truth admits none.
  double regret = std::numeric_limits<double>::quiet_NaN();
  bool chosen_breaks_limit = false;
  // Every certified statement against the truth (microgrid_lab_result's).
  int certified_orders = 0, wrong_orders = 0;
  int certified_feasibility = 0, wrong_feasibility = 0;
  // Table 12 for this scenario: the candidates (-1: not in the library) and survivals (-1: none)
  // of the nominal continuation, the fixed command and the oracle (the first longest-surviving
  // branch); the executed branch's survival, how many branches survive as long as the oracle,
  // whether the executed one does, and its shortfall (oracle - executed, control steps).
  int nominal = -1, fixed = -1, oracle = -1;
  int survival_executed = 0, survival_nominal = -1, survival_fixed = -1, survival_oracle = 0;
  int longest = 0, recoveries = 0;
  bool executed_longest = false;
  int shortfall = 0;
  // Timing: the whole run's wall time, the parallel part's, and the forecasts' and the branches'
  // summed over their workers.
  int threads = 0;
  double seconds = 0.0, parallel_seconds = 0.0, forecast_seconds = 0.0, branch_seconds = 0.0;
};

// The card's entries, over the forecast's (or MuJoCo's) control steps through the hold:
//   min_height       the base's lowest height (m)
//   max_tilt         its largest roll or pitch (rad)
//   energy_growth    the largest E(t) - E(decision), E kinetic + gravity (J)
//   end_speed        |the base's sideways speed in its heading frame| at the hold's end (m/s)
//   actuator_work    the servos' work (J)
//   dissipation      what the contacts, the joints' damping and their dry friction took out of
//                    the robot (J; the contacts' change in storage included, as MuJoCo's books
//                    cannot part it)
//   ledger_residual  the largest |residual| of a control step's books (J)
std::vector<card_entry> go2_lab_card_spec();

go2_lab_result run_go2_lab(const go2_lab_scenario &scenario);

// The cards, the ranking, the choice, the branches' survival and the forecasts' errors, as text;
// or everything as one JSON object, the trajectories included (each one columnar: "step0", and
// per frame "time", "base" (x, y, z, qw, qx, qy, qz), "velocity" (3), "roll", "pitch", "joints"
// (12), "legs" (48: per leg its hip, thigh, knee and foot, x y z each), "energy", and "books"
// (energy, actuators, contacts, damping, friction, other, residual)).
std::string go2_lab_report(const go2_lab_result &r);
std::string go2_lab_json(const go2_lab_result &r);

} // namespace ph
} // namespace cvc

#endif
