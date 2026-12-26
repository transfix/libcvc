# MuJoCo robots (`cvc::physics::mujoco_robot`)

`cvc::physics::mujoco_robot` runs one articulated robot in MuJoCo, standing on the libcvc
world's terrain. MuJoCo owns the robot, and the ground is the same `cvc::height_field` that the
renderer, `cvc::nav` and the Jolt world read. The first robot is the Unitree Go2 from the
MuJoCo Menagerie. This is the base for the C-PHAST lab (Phase 6 of
`docs/roadmap/PH-COMPOSE-ROADMAP.md`, on transfix/libcvc#1227): C-PHAST predicts a robot's
futures, and MuJoCo is the ground truth they are checked against, energy included.

Header: `cvc/physics/mujoco_robot.h`. CLI: `cvc mujoco`. Python: `pycvc.mujoco_robot`. Tests:
`physics_mujoco_robot_test`, `bindings/pycvc/test_pycvc_mujoco.py`.

## Building

MuJoCo is optional and off by default. It comes from cvcpkg only:

```bash
cvcpkg install boost pegtl mujoco mujoco-menagerie --prefix deps --config release --link shared
cmake -S . -B build -DCMAKE_PREFIX_PATH=$PWD/deps -DCVC_WITH_MUJOCO=ON
```

- `find_package(mujoco 4.0)` searches the deps prefix (`CMAKE_PREFIX_PATH` or `mujoco_DIR`) and
  never the system's paths. If it finds nothing, configure fails. cvcpkg's `mujoco3` (3.17)
  installs the same package name and is refused.
- With tests on, configure also needs the Menagerie (`share/mujoco-menagerie/unitree_go2`). It
  fails without it, so the tests never skip quietly.
- Without the option, the header and the class are still there: `mujoco_robot::available()` is
  false, and the constructor throws `cvc::unsupported_exception`.
- CI: the `mujoco` job in `.github/workflows/ci.yml` builds a minimal libcvc and pycvc this way
  on ubuntu-24.04 (Python 3.12, numpy and SWIG from cvcpkg too). It runs the C++ tests,
  `cvc mujoco stand` and `test_pycvc_mujoco.py`, and fails if any of them skips. It runs when the
  robot's code, its binding, the height field, the build files or the workflow change. No other
  lane turns MuJoCo on.

### Licensing

MuJoCo is Apache-2.0 and libcvc is LGPL-2.1-only, so MuJoCo stays a separate library. None of
its code is compiled into libcvc. Whether the two can ship together has not been checked yet.

- `src/cvc/physics/mujoco/mujoco_engine.cpp` is the only file that includes MuJoCo. It is its
  own target, `cvc_physics_mujoco`, with `mujoco::mujoco` linked PRIVATE, like Jolt's
  `cvc_physics_jolt`. No public header names a MuJoCo type, and `CVC_WITH_MUJOCO` is a private
  definition.
- A shared libcvc links cvcpkg's shared `libmujoco` (`NEEDED libmujoco.so.4.0.0`) and exports
  no MuJoCo symbol. Configure refuses a static `mujoco::mujoco` there.
- A static libcvc (wasm) leaves `libmujoco` to the consumer's link.
- The Go2 model (BSD-3-Clause) is read from the cvcpkg Menagerie at run time. Nothing of the
  Menagerie is in this repository.

## The robot

```cpp
cvc::physics::mujoco_robot_options o;
o.model = deps + "/share/mujoco-menagerie/unitree_go2/scene.xml";
o.terrain = field;                     // a std::shared_ptr<const cvc::height_field>
cvc::physics::mujoco_robot go2(o);     // the "home" keyframe, servos holding it
go2.apply_wrench(go2.body("base"), {0.0, 60.0, 0.0}); // a push, until cleared
go2.step(50);                          // 0.1 s at the Go2's 2 ms
go2.clear_wrenches();
go2.step(1000);
cvc::physics::mujoco_books b = go2.books(); // the work each force did, and MuJoCo's dE
```

**Compiling.** A robot's model is its MJCF parsed (the meshes it names loaded, collision hulls
built), its floor given the ground, and compiled: most of what building one costs (about 300 ms
for the G1). The last four compiled models are kept, by what they were built from (the MJCF's
path and its own text, the terrain or the floor's height, `timestep` and `energy`), and a robot
built again from the same copies one with `mj_copyModel` (the same numbers: it steps to the bit
as a fresh compile). The files the MJCF includes and the meshes it names are taken to stay as
they were while the process runs; an MJCF rewritten under its name is compiled again.
`mujoco_robot::models_compiled()` counts the models the process has compiled.

**Terrain.** `terrain` replaces the model's `floor` geom with a MuJoCo hfield. The floor's
contact and visual parameters carry over. Checked against MuJoCo 4.0.0:

- MuJoCo's hfield rows run along +y from the minimum y, and its columns along +x.
- It splits each cell along the diagonal from (r, c) to (r + 1, c + 1).

That is `cvc::height_field`'s layout and split, so the robot stands on `field->height(x, y)`.
`TerrainIsTheHeightFieldsTriangles` places a ball over both triangles of bumpy cells; MuJoCo's
contact distance agrees with the height field's own triangle to 1e-5 m.

- MuJoCo rescales the elevations to [0, 1]. So the geom sits at the field's lowest height, and
  its `size[2]` is the range.
- A field with holes (NaN) is refused, because MuJoCo's height fields have none.
- The Go2's feet carry contact priority 1 and their own friction (0.8). So they set the
  contact's friction, not the terrain.

**Start.** The keyframe's joint angles, with the free base at `(x, y)` heading `yaw`. Its
keyframe height (measured from z = 0) is taken along the terrain's normal there
(`align_to_terrain`), with the base tilted to match. It is then raised until no geom reaches into
the terrain.

**Commands.** Each actuator is in `actuator_mode::position` or `actuator_mode::torque`. The
Menagerie's Go2 has torque motors (±23.7 N m at the hips and thighs, ±45.43 N m at the knees).

- In position mode the robot rewrites that actuator's gain and bias in its own `mjModel`, so
  MuJoCo runs the servo, `kp (target - q) - kd qdot`. The force is clamped to the motor's range
  and the target to the joint's range.
- The defaults are kp = 60 N m/rad and kd = 2 N m s/rad. They hold the Go2 up; on top of them,
  the joints' own damping is 2 N m s/rad.
- `set_mode` restarts the command: a servo holds its joint where it is, and a motor applies 0.
- `command`, `set_gains` and `hold` act per actuator or on all of them.

**Pushes.** `apply_wrench(body, force, torque)` acts at the body's centre of mass, in world axes,
and is held until it is replaced or cleared. `apply_force_at` applies a force at a world point.

**Wind.** `set_wind(air, time_offset, drag_coefficient = 1, density = 1.225)` stands the robot in
moving air (`cvc::physics::flow_velocity`): the scene's wind (`wind_flow`, its gusts and height
profile) or the same with its storms' gust fronts (`cvc::ariadne::StormWindFlow`, which
`SceneWorld::wind()` hands out). At each step's start every collision geom of a body that moves (not
one welded to the world, not a mocap body) takes
the drag ½ ρ C_d A |u| u, u the air at the centre of the geom's bounding box less that centre's
velocity, A the box's area across u. The air there is the flow's reference velocity at the body's
centre of mass times its height profile at the box's centre, as the Jolt world's field step reads
it. The forces and their moments about each body's centre of mass go into MuJoCo's `xfrc_applied`
for that step, on top of `apply_wrench`'s pushes (which they neither replace nor show in), and the
books count their work as external. The air is read at `time() + time_offset`, the time the world
that owns it reads it at: for a scene's air, pass its physics world's field time when the robot
started (`SceneWorld::world().field_time()`), not the clock's. The air adds its own offset to the
clock when it reads its storms (they are the clock's), so the clock's time would read them that much
ahead, for instance after `sim.restart`. Then the robot feels the gusts the world's bodies feel. The
pushes are put back after each step however it ends, a throw included (unless MuJoCo reset the
state, which clears them). The
poses and velocities it reads are the step's start's (`mj_kinematics`, `mj_comPos`, `mj_comVel`,
which `mj_step` computes again from the same state), so a robot with no air, or with no drag, steps
to the same bits as one without. `wind_force()` and `wind_torque()` give the last step's.

**Readouts.**

- The current state: `qpos`, `qvel`, the base's pose, velocity and `base_up_z`, and
  `body_position`.
- The last step: `actuator_forces` and `contacts`. Each contact has the geoms, the bodies, the
  point, the normal, the distance, and the force and torque in world axes.
- `energy` returns MuJoCo's own energies of the current state (`mjENBL_ENERGY`): potential
  (gravity and springs) and kinetic.

**Books.** `books()` adds up the work each kind of force did since the robot was built. A step
of h adds `h f . (v0 + v1) / 2`: the force that acted, against the mean of the step's start and
end velocities. The kinds are:

- actuators;
- pushes and the wind;
- contacts;
- joint friction (MuJoCo's frictionloss);
- joint limits;
- joint damping, booked as MuJoCo's Euler step applies it (implicitly, `-D v1`);
- everything else.

`residual()` is MuJoCo's ΔE minus the sum of the work: the integrator's own error.

**Snapshots.** `save()` and `restore()` hold MuJoCo's integration state (time, qpos, qvel,
controls, applied forces, the solver's warm start), plus the actuators' modes and gains and the
books. A restored run replays the original to the bit. `reset()` goes back to the robot as built
(a gym's reset): the start's state, modes, gains and books.

**No process-wide state.** The model, the data and the books live on the object. Nothing
installs `mju_user_*` handlers or registers plugins, so two robots share nothing. MuJoCo's own
fatal errors still go to MuJoCo's default handler. If MuJoCo finds the state unusable (NaN or a
runaway acceleration), it resets the robot, and `step()` throws `cvc::physics_error`.

**Determinism.** MuJoCo documents it for one binary. Two robots built alike and given the same
commands step to the same bits. Reading a robot never moves it:

- the last step's readouts are copied out right after the step;
- current-state reads run `mj_forward` with the solver's warm start put back afterwards.

Runs on different platforms or builds can differ, unlike the Jolt world's cross-platform mode.

## What the tests measure

Linux x86_64, GCC 13, Release, MuJoCo 4.0.0 from cvcpkg; `physics_mujoco_robot_test` runs in
about 11 s.

| Test | Result |
|---|---|
| Stands on flat ground (3 s) | base 0.258 m over the terrain, upright to 2.4e-5, moves 1.5 mm after settling; the feet carry the weight to 1% |
| Stands on a 10° slope, facing up, down and across | moves under 1.2 mm after settling, below 5e-4 m/s; the base keeps the slope's tilt |
| Sideways push on the base for 0.1 s, after 1 s of settling | 60 N: moves up to 1.7 cm and recovers. 150 N: up to 8 cm and recovers. 200 N: falls. 300 N: rolls over. The test checks 60 N and 300 N |
| Energy books (3 s, 60 N push) | residual 3.0e-5 J at dt = 2 ms and 1.5e-5 J at 1 ms, against about 5.9 J of gross work. Tolerance: 2e-5 of the gross work, and the residual must halve (ratio 0.3 to 0.7) when the step halves |
| Determinism | two runs, a run that reads the robot every step, a restored snapshot and a reset robot all end on the same bits |

The wind's tests (`MujocoRobotWind.*`, on a model of their own: a 0.5 m, 1 kg crate free on the floor
and a 0.6 × 0.8 m vane on a hinge; Windows, MSVC Release, MuJoCo 4.0.0 from cvcpkg. The Go2's tests
above give the same numbers on Windows, MSVC 19.44 Release, to the digits printed):

| Test | Result |
|---|---|
| The drag on a box | at rest in 20 m/s, square to the wind: 83.94 N, the crate's 21.35 N (11.8 m/s at its centre, 0.25 m up) and the vane's 62.59 N, ½ ρ C_d A u² to 1e-9 |
| Pushed downwind (12 m/s, 2 s) | the crate (7.7 N of wind on 2.9 N of friction) slides 3.79 m, 0 across; the vane swings to −1.18 rad; in still air neither moves. The books: 16.4 J of external work, residual 9.7e-4 J |
| No air, no drag | never set, set to null, and a wind with C_d 0: the same bits after 500 steps, a push of the robot's own kept |
| Gusts and the time offset | gusty 10 m/s (gustiness 0.5): the push on the crate runs 5.3 to 15.3 N; air that starts at t = 5 pushes a robot given an offset of 5, not one given 0 |
| The push ends with its step | one step of 20 m/s, then 1 s of still air: the crate within 0.5 mm of one never blown (9.25 m off with the push restore removed) |
| What takes wind | a post welded to the world and a mocap body take none (the drag test's sum is the crate's and the vane's alone) |

## Walking: the G1 on velocity commands (`cvc::physics::g1_walker`)

The Unitree G1 humanoid from the Menagerie walks on velocity commands with a pretrained policy,
evaluated in C++. Headers: `cvc/physics/walk_policy.h` (the policy and its controller, no MuJoCo
in them) and `cvc/physics/g1_walker.h` (the two on a `mujoco_robot`). Test:
`physics_g1_walk_test`.

```cpp
cvc::physics::g1_walker_options o;
o.model = deps + "/share/mujoco-menagerie/unitree_g1/scene.xml";
o.terrain = field;                    // as for mujoco_robot
cvc::physics::g1_walker g1(o);        // standing at rest at (o.x, o.y), facing o.yaw
g1.set_command(0.6, 0.0, 0.2);        // forward m/s, left m/s, yaw rate rad/s (heading frame)
g1.step();                            // 20 ms: the policy, then 10 MuJoCo steps of 2 ms
g1.joint_angles();                    // the 29 joints (Menagerie order), for drawing
```

- **The policy** is unitreerobotics/unitree_rl_gym's G1 (`deploy/pre_train/g1/motion.pt` at
  `276801e4`, BSD-3-Clause), the default policy of cy-pca/mujoco-characters (`mjchar walk`,
  0.2.0). It is an LSTM of 64 units over 47 inputs, then a 32-unit ELU layer, and it drives the 12
  leg joints at 50 Hz. Its observation is the pelvis's spin, gravity in pelvis axes, the command,
  the leg angles and speeds, its last action, and a 0.8 s gait clock. The waist and arms are held
  at the stand pose.
- **Its weights** are in `src/cvc/physics/g1_rlgym_weights.cpp`, under unitree_rl_gym's licence
  notice. `tools/walk_policies/gen_g1_rlgym_weights.py` writes that file from mjchar's
  `g1_rlgym.npz` (checked by its sha256), as float32 numbers unchanged. They are compiled in with
  `CVC_WITH_MUJOCO` only; without it `g1_walk_policy::available()` is false and the constructors
  throw `cvc::unsupported_exception`.
- **The controller** around it is mjchar's `Walker`: the command is clipped to what the policy
  tracks on the Menagerie's G1 (vx −0.8 to 1.0 m/s, vy ±0.5 m/s, wz ±1 rad/s) and ramped (1.5 m/s²,
  3 rad/s²). An integral term on the low-passed tracking error is added to what the policy sees,
  since g1-rlgym alone drifts 0.12 m/s at a zero command and turns 10 to 30 % slow.
- **The robot** is built with the policy's servos: kp 100/100/100/150/40/40 and kd 2/2/2/4/2/2
  per leg, the waist held at kp 200 and the arms at kp 40, armature 0.01, no joint friction,
  targets not clamped to the joints' ranges, a 2 ms step. It starts standing at rest in the stand
  pose, its feet on the ground (`rest_on_terrain`), upright on any slope.
- **The stand mode** (`walk_stand`, in `g1_walker_options::stand`, on by default). The policy was
  trained to step all the time: its 0.8 s gait clock never stops, so at a zero command it marches
  in place (and creeps: 0.14 m in 3 s). With the stand mode the controller stops the policy when
  nothing is asked, and the servos hold the legs still:
  - A robot starts standing (`reset()`): still, at the stand pose.
  - It stops after 0.4 s with nothing asked (the command and the ramp within 0.05 m/s and
    0.1 rad/s, the low-passed speed under 0.15 m/s), at the next calm moment in double support:
    both feet down (each ankle-roll link within 8 mm of its standing height, by the joints'
    kinematics), and the pelvis's speed and spin over the last two control periods under 0.1 m/s
    and 1 rad/s. The pair matters: the policy's steps chatter at 25 Hz, pitching the pelvis at 2
    to 3 rad/s one way and then the other. After a walk that moment comes within 1.4 to 4.7 s of
    the stop (12 stops measured).
  - Stopped, the gait clock pauses and the policy is not run. Over 0.3 s the legs ease
    (smoothstep) from the policy's last targets to the stance they stopped in, each foot turned
    flat by its ankle, and their gains from the policy's to the stand gains (kp 300 at the hips,
    400 at the knee, 600 at the ankles; kd 40, 60, 80). Not the stand pose itself: a march leaves
    the feet a few cm off it, and servos aiming the legs at the pose with the feet planted push
    the body over. Not the policy's gains either: about the ankles the body's weight topples it
    with m g h, some 240 N m per rad, against the policy's two ankles' 80; softer stand gains, or
    less damping, leave it rocking on its ankles.
  - A command past 0.1 m/s or 0.25 rad/s wakes it (wider than the quiet band: hysteresis), and so
    does a push that moves the pelvis faster than 0.2 m/s or turns it faster than 1 rad/s, once it
    has stood 0.4 s past the ease. Awake, the policy starts from a fresh memory with its clock at
    zero, as from a reset, and the legs get the policy's gains back. The integral term holds still
    while it stands.
  - All of it is controller state (in `digest()` and the walker's snapshot) and the gains are the
    robot's, so a run through stops and wakes replays to the bit, in pieces too.
- **State.** The policy's memory and the controller's are plain members, so copying a
  `g1_walk_controller` is a snapshot. `g1_walker::save()` and `restore()` hold the robot's and the
  controller's state together and replay a run to the bit; `digest()` hashes that state, for a
  world's snapshot. `reset(x, y, yaw)` stands it somewhere else (a respawn).
- **Limits.** Flat ground only, no getting up after a fall (`fallen()` says when it has), arms
  held.
- **As an avatar** (`humanoid@1`, ARIADNE_WORLDS.md section 18.12): a holon makes each avatar
  whose person has that controller a `g1_walker` -- every avatar when it is the room's person's,
  or one participant's when it picked a G1 archetype beside the room's person (the Avatar
  window's Body picker). The robot steps `advance(n)`, n being
  the 2 ms steps the holon's time has reached, so the policy keeps its rates on a 120 Hz holon.
  - Its ground is the world's terrain (a height field), or the model's floor raised to where it
    stands (`floor_height`) in a flat world.
  - It meets the world's moving bodies in its own MuJoCo, through its contact slots (Contact with
    the world, below): a vehicle, a crate, another robot, each with its own body, both ways. Its
    body in the Jolt world is a proxy, a box of its mass set where the robot is at each drive,
    that meets only the static bodies: the velocity a wall's touch gave it in the last step comes
    back to the robot as a push on its torso.
  - Its feet slide on the friction of the terrain's cell under them (Ground friction, below).
  - The relay sends a joint block in the pose stream (`cvc/ariadne/humanoid_pose.h`, at most 30
    a second to each viewer), and clients draw the G1 from it with its kinematic tree (`g1_body_poses`, no MuJoCo; within 1.2e-15 m of MuJoCo's
    bodies) as boxes on its links (`humanoid_bones`).
  - The model is found by `find_mujoco_menagerie`: the host's setting (arisrv
    `--mujoco-menagerie DIR`, the app property `system.mujoco_menagerie`), else
    `CVC_MUJOCO_MENAGERIE`, else `share/mujoco-menagerie` beside the program.
- **In a browser**: a conference page draws other people's robots from the relay's blocks
  without MuJoCo. ariglx-web links MuJoCo and ships the G1 in `mujoco-menagerie/unitree_g1/`
  beside the page (`CVC_ARIGLX_WEB_MUJOCO=off` builds it without them); a page whose world walks
  a G1 merges `mujoco-menagerie/unitree_g1.preload.json` into its `ariadne.config.json`: its
  `preload` (the scene, the MJCF and its 35 meshes, 19.7 MB, relative to a document served beside
  the page) and its `env`, `CVC_MUJOCO_MENAGERIE: "{doc_dir}mujoco-menagerie"`. The page needs
  cvcpkg's wasm `mujoco` 4.0.0+cvc.5 or later, whose miniz has names of its own: the wasm
  `assimp` bundle defines miniz too (ARIADNE_WORLDS.md section 18.12, "In a browser").

The `mujoco_robot` options this needed are general:

- `joints`: per-joint settings by name, applied as the robot is built: the start angle (over the
  keyframe's), armature, damping, friction loss, and the servo gains of the joint's actuator.
- `clamp_targets` (on by default): off, a servo may aim past its joint's range, as a policy
  trained without that limit expects. The joint's own limit and the force range still hold.
- `rest_on_terrain` (off by default): a start that is clear of the terrain is also lowered until
  its nearest geom is within 0.1 mm of it.
- `reset(x, y, yaw)`: the start's state stood somewhere else, its books begun again.
- `floor_height`: without a terrain, the model's floor geom raised to this height, and the start
  taken from it.

**Parity with mjchar.** `src/cvc/tests/gen_g1_walk_trace.py` runs mjchar's numpy walker on the
Menagerie's G1 for 300 control periods (6 s) through five commands. Two of them are past the
policy's range and get clipped. For each period it records what the controller read (the
command, the pelvis's rotation and velocity, the leg angles and speeds) and what it wrote (the
measured velocity, the command the policy got, the 12 targets) in
`src/cvc/tests/data/g1_rlgym_walk_trace.json`. `G1WalkPolicy.ReplaysMjcharsTrace` feeds each
period's inputs to `g1_walk_controller` (with the stand mode off: mjchar's walker has none, and the
trace starts with a second of marching at a zero command), and the outputs must match. They do:
over the 300 periods the measured velocity and the policy's command are the same doubles, and the
targets are within 9.4e-16 rad (the test allows 1e-12 and 1e-9 rad).

**Walking in libcvc's MuJoCo.** Windows x86_64, MSVC 19.44 Release, MuJoCo 4.0.0 from cvcpkg, on
the Menagerie's floor plane, as mjchar's bench runs (mujoco-characters
`docs/evidence/walk/bench_g1-rlgym.json`, Python MuJoCo 4.0.0 on Windows). The runs are not the
same bits as mjchar's, since the two MuJoCo builds differ, but they come out alike:

| Test | `physics_g1_walk_test` | mjchar |
|---|---|---|
| Standing at a zero command, 3 s from the start | stands (the stand mode): moves 0.015 m as it settles in the first second, then not at all; no turn. Without the stand mode it marches: 0.139 m, −0.065 rad | marches: 0.144 m, −0.063 rad |
| Walking off from standing and stopping again (forward, turning, back and sideways, 3 s each) | no fall; standing again 2.6 to 4.2 s after each stop | |
| 11 steady commands, 10 s each, the last 6 s averaged | within 0.025 m/s and 0.031 rad/s | within 0.023 m/s and 0.014 rad/s |
| Random commands for 10 min (`CVC_G1_RANDOM_MINUTES=10`; the test runs 2) | 0 falls; 192 commands; per-command RMS error 0.164, 0.084 m/s, 0.072 rad/s; 318 m walked | 0 falls; 200 commands; 0.175, 0.092, 0.074; 320 m |
| 10 N s pushes on the torso (0.1 s), 8 directions | survived from all of them, standing (in the stand mode: the push wakes it) and walking at 0.5 m/s | the same |
| Cost | 10 min of walking in 32 s (19 times real time): 1.07 ms per 20 ms control period | |

**On a height field** (`WalksOnAHeightField`, a flat field in place of the floor) it tracks as on
the plane (0.494 m/s for 0.5, 0.511 rad/s for 0.5), walks a minute of random commands without a
fall, and survives the pushes standing. It recovers from a little less while walking: of the
10 N s pushes at 0.5 m/s given at seven moments from 2.8 s to 3.4 s, it survived 51 of 56,
against 56 of 56 on the plane. MuJoCo collides the feet with the field cell by cell (each cell's
two triangles as prisms), and near the cells' edges a foot's contact normal tilts a little off
vertical: walking at 0.5 m/s, the mean |n.z| is 0.99879, where the plane's is exactly 1. So a flat
world is better given to the robot as the model's floor.

A flat field's elevation range in MuJoCo (its hfield `size[2]`) is now 1 mm instead of 1 m. The
surface is the same, but the field's bounding box no longer reaches a metre up, so only the geoms
at the ground are tested against its cells: the G1 walked 3.6 times slower with the 1 m range, to
the same bits.

### Energy: what the G1's motors draw

`g1_walker` keeps energy books (`g1_energy`, `energy()`, in its snapshot but not its digest) from a
power model (`g1_power_model`, `g1_walker_options::power`). Each 2 ms MuJoCo step books, per joint,
three things:

- **Motors:** the positive mechanical power, the force the step applied times the joint's mean
  speed over the step (as `mujoco_books` prices work). There is no regeneration: a joint braking
  draws nothing and gives nothing back.
- **Copper:** the windings' loss b τ², which is I²R with τ = Kt I, so b = R / Kt². It is paid
  whether the joint moves or holds.
- **Idle:** the draw of everything else (computers, sensors, the drives' electronics).

Unitree publishes no winding resistance or torque constant for the G1's motors. The numbers
(`g1_power_unitree()`) come from three places:

| Part | Copper b, W/(N m)² | Where from |
|---|---|---|
| Shoulder pitch, roll, yaw; elbow; wrist pitch | 0.4184, 0.3563, 0.2799, 0.3942, 0.3768 | Deniz, Vega, Parsons, Auat Cheein, *Identification of a Physics-Based Electrical Power Consumption Model for the Unitree G1 Humanoid Arm*, arXiv 2606.15915 (2026). They fitted P = a τq̇ + b τ² + c\|q̇\| + d q̇² per arm joint, with a = 1 |
| Wrist roll, wrist yaw | 0.362, 0.3768 | They found no b for these. Wrist roll takes the mean of the 25 N m arm motors; wrist yaw takes wrist pitch's |
| Legs and waist | 0.362 (25 / τ_max)²: hip pitch and yaw, waist yaw 0.0292; hip roll and knee 0.0117; ankles, waist roll and pitch 0.0905 | A fit, not a measurement: the same copper loss at each motor's peak torque (the Menagerie's force range) as the 25 N m arm motors have at theirs |
| Idle | 106.7 W | Fitted so that the robot standing in the stand mode draws 135 W, the battery reading the same paper reports for a G1 standing under Unitree's locomotion controller. Of that, 28.3 W is copper (`G1Walker.DrawsWhatAG1Draws`) |

What it draws (`DrawsWhatAG1Draws`, the Menagerie's floor, 5 s after 2 s of settling). The model's
mass is 33.3 kg. Unitree gives "up to about 2 h" on the G1's 9000 mAh, 46.8 V battery (421 Wh), or
some 210 W on average:

| | Draw | Motors | Copper | Idle | Peak | On 421 Wh |
|---|---|---|---|---|---|---|
| Standing (stand mode) | 135.0 W | 0.0 | 28.3 | 106.7 | 135 W | 3.1 h |
| Marching in place at a zero command (no stand mode, as before it) | 263.0 W | 66.2 | 90.1 | 106.7 | 424 W | 1.6 h |
| Walking at 0.8 m/s (4.48 m in 5 s; cost of transport 1.14) | 336.7 W | 108.5 | 121.5 | 106.7 | 582 W | 1.25 h |

So the stand mode halves what a G1 draws at rest. An hour split between walking at 0.8 m/s and
standing comes to Unitree's 2 h.

**As an avatar** (humanoid@1, `avatar_physics.h`). Each drive books its robot's steps into the
avatar's ledger as lines of their own: `robot_motors`, `robot_copper` and `robot_idle`. The
avatar's `power` is that draw and its peak the most a drive drew. Its distance is the pelvis's,
and `robot_mass` is the model's mass, not the rules' body mass.

- **Its battery pays the draw.** A robot's reserve is its battery, and the draw comes off it
  (`robot_charged`, in the books' residual). The battery refills from the room's shared reserve
  as a person's does, at the rate for what the robot is doing (ARIADNE_WORLDS.md section 18.13).
  So the draw comes off both: the battery first, then the shared reserve as it refills the
  battery. A robot whose battery runs out stands until `recover_fraction` of it has refilled,
  whatever the policy's `empty`. A robot cannot walk slower on less power the way a box does.
  The controller's `charge: 0` only shows the draw, as before 2026-12-22.
- **Its run is a fast walk.** The run key (Left Shift, LB) asks a controller's `run_speed`, which
  for humanoid@1 defaults to its `max_vx`, 1 m/s against a 0.8 m/s walk. The G1's policy was
  trained on forward speeds up to 1 m/s, so that is its fastest walk, not a run: a G1 that runs
  needs a policy trained to run. What its motors draw while it is asked to run goes on the run
  line (`ran`, `ran_distance`), which the relay publishes with its other figures.
- **What that comes to under the room's defaults.** A robot whose controller sets no policy of
  its own has a person's: a 30 kJ battery that refills at 400 W standing still and 300 W walking.
  Standing (135 W), a G1 refills. Walking at 0.8 m/s (337 W), it runs its battery down by 37 W:
  13.5 minutes of walking, then it stands for 45 s (refilled at the exhausted 300 W, less its
  135 W standing) until a quarter is back. A room sets the robot's own battery and refills
  (`controllers: humanoid@1: policy: energy:`). For example, `{ reserve_max: 120000,
  refill_run: 300 }` gives a G1 54 minutes of walking, and the walking refill for its run, which
  is only a fast walk (told past 1.05 times its walk_speed, it counts as running). Its state
  follows its command, not its pelvis, which surges past its walk speed within each stride.
- **A client that doesn't run the robot.** Such a client (no `humanoid_prediction`) has a box
  standing in for it (`avatar_kind::robot_stand_in`), and the box books nothing. Its reserve is
  left as the relay has it, and its power is 0. The relay publishes the robot's figures every half
  second under `participants.<pid>.energy.robot` (`room_avatar.h`, `write_avatar_robot_energy`).
- **The Avatar window.** Its "Robot" section (`avatar_panel`, `self.avatar.robot.*`) shows the
  window's own figures when its client runs the robot, and the relay's otherwise. It shows:
  - the draw now and its peak;
  - the three lines and their means;
  - whether it is charged;
  - the mass;
  - the cost of transport;
  - how long a G1's battery would last at the mean draw.

  Its power plot follows the robot, not the box.

## Contact with the world

A robot meets the rest of a libcvc world (Jolt's bodies: vehicles, props, other avatars' boxes,
other robots) in its own MuJoCo, both ways, through **contact slots**
(`mujoco_robot_options::contact_slots`, up to 64; `g1_walker_options::contact_slots`;
`avatar_humanoid::contact_slots`, the controller's `contact_slots` param, 12 by default).

**The slots.** Each slot is a free body appended to the compiled model after the robot, with
four geom seats. `set_slot(k, s)` makes it a body from outside: its frame, up to four geoms (a
box, sphere, capsule or cylinder of a size, or a collision geom of the robot's own model, for a
robot of the same model), its mass, centre of mass and inertia, its velocity and spin. From the
next step MuJoCo steps the robot and its slots together, so the robot meets each with its own
feet, hands and torso and its true inertia. A slot meets the robot (a contact bit of its own,
which the robot's collision geoms take into their affinity), the ground too unless its `ground` is
off, and never another slot. A mass of 0 is a kinematic body: 1e7 kg, held up, it does not give;
kept off the ground, as an avatar's robot keeps one, it goes its way whatever it meets. A
weightless slot is held up by a force against gravity (a robot's link, carried by its joints). A
geom's friction decides its contacts (the slots' priority is the highest); under 0.02 it slides
without friction (condim 1).
`slot_push(k)` is what the robot's contacts did to it since it was set: their impulse (N s), its
moment about the world's origin, the mean point of contact, the contact steps, and the largest
total force in one step. `slot_state(k)` is where MuJoCo took it. The slots are outside the
robot: `nq`, `nv`, `mass()`, `qpos`/`qvel`'s robot part, the energies and the books are the
robot's alone; the wind skips them; `reset` and `restore` clear them; an empty slot is parked out
of every contact. `link(b)` gives a robot body as another robot's slot takes it (its frame, its
centre of mass's velocity and spin, its apparent mass and inertia, `3 / trace(J M^-1 J^T)` for
the centre of mass's and the rotation's Jacobians, and its collision geoms); `bounds()` the box
its collision geoms fill.

**An avatar's robot** (`avatar_world`, ARIADNE_WORLDS.md section 18.12) fills its slots at each
drive, before it steps:

1. The world's dynamic and kinematic bodies near it (`physics::world::bodies_in`: the box its
   geoms fill, grown by 0.3 m and 20 m/s over the drive's time), each as one primitive about its
   centre of mass (a sphere, else its bounding box), its mass and inertia (Jolt's), its velocity
   and spin, and its material's friction; a dynamic one meets the ground in MuJoCo too, a
   kinematic one does not. A vehicle's chassis is one of them. Not a robot's proxy (a robot is
   met as itself), a body that meets only the statics, nor one in another collision group.
2. Each link of another robot that has not driven yet this world tick, with its own collision
   geoms (another model's: a sphere as far as they reach), its apparent mass and inertia,
   weightless and off the ground (its own MuJoCo holds it up). A robot that drives later in the
   tick leaves this one out, so each pair is met once a tick, by the robot that drives first.
3. The nearest of them, by the gap between them and the robot's box once each has moved at its
   velocity over the drive, as many as there are slots.

After the drive's MuJoCo steps, each slot's push goes back: to a world body at once
(`world::add_outside_contact`: the impulse through its centre of mass and the angular impulse
about it, which the next step reports as a contact event between the body and the robot's proxy,
`outside: true`, so a vehicle's plant that reads its contacts sees the robot as anything it hit);
to another robot's link as a force and torque over that robot's next drive (the same tick's).
The robot's MuJoCo time runs a drive ahead of the world's, so the slots' state at a drive and the
push given back before the world's step cover the same interval. A kinematic body does not give.

What overlaps a robot when it is stood somewhere afresh (a stand-up after a fall, a place, a new
robot) stays out of its slots until the two part: MuJoCo cannot push apart bodies set into each
other. A drive whose MuJoCo state goes bad all the same (MuJoCo resets a state it finds unusable)
stands the robot again where it was, as after a fall, and says so on stderr.

The proxy (the box that is the robot's body in Jolt) then meets only the static bodies
(`world::set_meets_moving(proxy, false)`: Jolt's `meets_static` layer). A wall or a building still
stops the robot through it, as before: what the touch did to the proxy's velocity comes back as a
push on the torso. With `contact_slots` 0 the proxy meets everything that way, a box.

What the relay runs, a client predicting its own robot runs too, on its own world (the bodies it
has there), so its replay is the relay's but for what its world holds otherwise; a reconcile
takes the relay's. What other robots' drives queued on a robot is cleared by a restore.

Measured (Windows 11, MSVC 14.44, Release; `physics_g1_walk_test`, `holon_test`):

- **Cost of slots.**
  - Sixteen empty slots change nothing a G1 does: a 6 s walk lands 6.2e-14 m from the walk
    without them. Their parked bodies cost about 1.4 times as much per MuJoCo step (0.052 to
    0.072 ms on one run, 0.090 to 0.129 ms on a busier one).
  - Standing, with eight 3 kg boxes in slots about its feet (40 contacts in all, 8 without),
    a step costs 2.4 to 2.8 times as much: 0.044 to 0.124 ms.
  - A world tick of a G1 pushing a crate took 0.39 to 0.72 ms.
- **A box thrown at the chest.** A 5 kg box at 3 m/s at a standing G1's chest: the impulse its
  contacts gave the box (13.70 N s) is the box's change of momentum to 1e-6, with a peak force of
  931 N. The pelvis goes 0.19 m back. MuJoCo's contacts are critically damped, so the box is
  stopped, not bounced.
- **A kinematic wall** (a slot of no mass, kept off the ground) at 0.5 m/s goes on at exactly
  0.5 m/s, pushing the robot 0.30 m back.
- **A frictionless car into a G1.** 1200 kg at 6 m/s: 414 N s on the car, a peak of 18.4 kN,
  and the robot thrown 1.5 m in 0.3 s. Friction under 0.02 is a frictionless contact (condim 1),
  because MuJoCo's pyramidal cone regularizes its edges by 2 mu^2 R, and near mu = 0 that solve
  ran away.
- **A Humvee into a G1.** The Humvee is a Jolt vehicle coasting at 5 m/s. It ends at 4.19 m/s,
  against 4.51 m/s alone: 909 N s on the chassis, peak 10.9 kN. The G1 falls and stands again in
  its path, and is hit again. The vehicle's step reports the touch as a contact.
- **A crate.** A G1 walking at 0.4 m/s pushes an 8 kg crate (friction 0.4) 1.76 m in 6 s: it
  touches it on 398 of 720 ticks, giving 148 N s east, peak 603 N, and keeps its feet.
- **Two G1s.** Walking into each other at 0.5 m/s, their pelvises come no closer than 0.319 m
  and never cross. The robot that drives first met the pair on 1494 drives and gave the other
  158.6 N s (peak 522 N); the other never met it in the same tick.

### Ground friction

MuJoCo's height field has one friction for the whole geom. A robot's ground friction is the
terrain's cell under each of its collision geoms instead: `mujoco_robot::set_ground_friction(mu)`
takes a friction by surface id (`cvc::height_field::cell_materials`, the cells' surface ids), and
before each MuJoCo step every collision geom of the robot takes `mu[s]` for the cell under its
centre (surface 0 off the grid or without cell surfaces). A geom given a friction this way decides
its contacts with the ground (MuJoCo's contact priority), so a contact's sliding friction is the
cell's. A surface with no finite value in the table, past its end, or the whole table empty (the
default) keeps the model's own: the robot steps as without it. `ground_friction_at(x, y)` reads
it.

An avatar's robot reads its table from the world it is in: `avatar_humanoid::terrain_surfaces`
names the world material each surface id is, and each drive takes those materials' friction now
(a rain's wetness, `apply_wetness`, too). The default material and a name the world does not have
keep the model's friction. A holon gives it with the terrain (`terrain_of` in holon.cpp): a
generated world's surface classes (the materials `add_world_geometry` made of them, named after
them), a statics geometry's, or a terrain body without cell surfaces' own material.

Measured (`physics_g1_walk_test`, G1Contact.AG1SlipsWhereTheGroundIsIce). A G1 walks east at
0.5 m/s from cells of friction 0.9 (asphalt) onto cells of 0.08 (ice). Each foot contact with a
normal force over 5 N, every MuJoCo step:

| ground | foot contacts at mu F_n | largest \|F_t\| / (mu F_n) | mean slip | sliding over 5 cm/s, at |
| --- | --- | --- | --- | --- |
| asphalt, 0.9 | 8.9% | 1.0000 | 0.034 m/s | 0.67 mu F_n |
| ice, 0.08 | 87.8% | 1.0000 | 0.72 m/s | 0.97 mu F_n |

Coulomb's law holds on each cell: the friction force never passes mu F_n, and a foot that slides
on the ice does so at the limit. On asphalt the feet hold. Some slip remains there, from MuJoCo's
soft contacts and the feet rolling. The robot fell on the ice 0.75 m past the edge; on asphalt
all the way it walked 3.75 m in the same 7 s. In an avatar world, with the materials named
(`holon_test` HolonHumanoidTest.AG1SlipsOnTheIceItsWorldNames), it falls on the ice at 1.66 m
and walks 3.07 m without it.

## Python (`pycvc.mujoco_robot`)

`bindings/pycvc/pycvc_mujoco.i` puts the robot in every pycvc. Without `CVC_WITH_MUJOCO`,
`pycvc.mujoco_available()` is False and the constructor raises.

```python
field = pycvc.height_field(rows, cols, x0, y0, dx, dy, heights)   # (rows, cols) float32
go2 = pycvc.mujoco_robot(deps + "/share/mujoco-menagerie/unitree_go2/scene.xml", terrain=field)
for episode in range(n):
    go2.reset()                             # back to the start
    while go2.time() < 4.0:
        go2.command(policy(go2.qpos(), go2.qvel()))   # 12 servo targets (rad)
        go2.step()                          # releases the GIL
    print(go2.base()["up_z"], go2.books()["residual"])
```

- Keyword constructor with the C++ options: `terrain`, `floor`, `timestep`, `energy`,
  `keyframe`, `x`, `y`, `yaw`, `align_to_terrain`, `mode` (`"position"` or `"torque"`), `kp`
  and `kd`. The terrain is copied in.
- Bodies, geoms and actuators are ints. `qpos`, `qvel`, `commands` and `actuator_forces` are
  read-only float64 numpy copies. Positions and forces are tuples, and rotations are (w, x, y, z).
- `base()`, `contacts()`, `energy()` and `books()` return dicts (a list of dicts for the
  contacts), `save()` returns an opaque `pycvc.mujoco_snapshot`, and `run_mujoco_trial()`
  returns the trial as a dict.

`test_pycvc_mujoco.py` (112 checks, ctest `pycvc_mujoco`) checks:

- the loaded model and its numpy readouts;
- standing, with the feet carrying the weight, and the 60 N push and recovery: 1.66 cm, the
  same as C++;
- the energy books (residual 2.9e-5 J of 5.9 J);
- that `reset()` and a restored snapshot replay an episode to the bit, and a second robot does
  too;
- torque saturation, and the 10° trial;
- that another thread runs while `step()` does;
- that bad input raises.

## `cvc mujoco`

```bash
cvc mujoco info deps/share/mujoco-menagerie/unitree_go2/scene.xml
cvc mujoco stand deps/share/mujoco-menagerie/unitree_go2/scene.xml --slope 10 --push 0,60,0
```

- `info` prints the model: MuJoCo's version, sizes, mass, step, actuators with their force
  ranges, and bodies.
- `stand` runs `run_mujoco_trial` and prints the result as JSON. The trial is a plane at
  `--slope`, settling until `--push-at`, the push for `--push-for`, then on to `--duration`.
  The result has the settled and final height, tilt and speed, the worst tilt and the largest
  displacement, fell or recovered, and the energy books.

## Not here yet

- **A `legged` plant kind (`legged:go2` in `plant_host`).** Left for later. A `nav` plant takes
  `command(steer, accel)` for a bicycle, and turning that into leg motion needs a locomotion
  policy, which libcvc does not have yet. Without one, a `legged:go2` agent would stand still
  while nav plans as if it were driving, and the drift that `sim_world` measures would be all
  error. It fits once there is a policy that maps (vx, yaw rate) to joint targets: trained Go2
  checkpoints from the C-PHAST authors, or one trained on MuJoCo. Then `plant_kind::legged`
  follows the dynamic plants' pattern. The G1 has such a policy now (Walking, above); the Go2
  does not.
- **Coupling to the Jolt world, for the Go2.** The G1 avatar is coupled both ways (Contact with
  the world, above). The Go2 has the contact slots (`mujoco_robot`'s), but no avatar or plant puts
  it in a Jolt world yet.
- **Statics in MuJoCo.** A wall or a building meets the robot through its proxy, a box: the
  robot's hand or foot does not meet the wall itself. Static bodies near the robot could take
  slots too (a kinematic slot that does not move), at their cost per step.
- **Restitution.** MuJoCo's contacts are critically damped (`solref` 0.02, 1): a slot's body
  never bounces off the robot, whatever its material's restitution in Jolt.
- **The gym itself.** The binding gives a gym's `reset` / `step` and readouts. A scenario
  registry (push recovery first), observation and reward conventions, and C-PHAST as the
  planning baseline come with the lab.
- **Other platforms.** cvcpkg publishes `mujoco` for macOS, Windows, wasm and wasm-mt. CI builds
  and tests Linux x86_64; Windows x86_64 has been built and tested locally. wasm waits on a
  `mujoco` bundle whose miniz does not clash with assimp's (In a browser, above); macOS is not
  built yet.
- **Walking beyond flat ground.** The G1's policy was trained on flat ground and does not get up
  after a fall; rough terrain, getting up and arms that swing need other policies or training.
