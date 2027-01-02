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
path and its own text, the terrain or the floor's height, the payloads, `timestep` and `energy`),
and a robot built again from the same copies one with `mj_copyModel` (the same numbers: it steps
to the bit as a fresh compile). The files the MJCF includes and the meshes it names are taken
to stay as they were while the process runs; an MJCF rewritten under its name is compiled again.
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

**The state as a model sees it.** For checking a model of the robot against MuJoCo (cvc::ph's
floating base, `docs/PH_COMPOSE.md`, "Floating base"):

- `set_state(qpos, qvel)` puts a state in: the commands and pushes kept, the last step's readouts
  cleared, the free joint's rotation normalized, and the move taken as no work in the books (as
  `move_base`);
- `accelerations()` is MuJoCo's `qacc` at the current state and commands (`mj_forward`, nothing
  steps), and `accelerations(false)` its `qacc_smooth`, the bodies and joints alone (no contacts,
  limits or dry friction);
- `mass_matrix()` is the joint-space inertia (`mj_fullM`, nv x nv) in MuJoCo's coordinates;
- `constraint_forces()` is the last step's `qfrc_constraint`: what contacts, limits and dry
  friction applied, as a generalized force;
- the options' `integrator` picks MuJoCo's (`euler`, `rk4`, `implicit`, `implicitfast`; empty
  keeps the model's).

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
- **Its battery** (`g1_battery()`, in `g1_walker_options::battery`, on by default). The
  Menagerie's G1 has no battery: its bodies weigh 33.341142 kg, and Unitree gives the G1 as 35 kg
  with its battery. So the 1.658858 kg between them is added before the model compiles, as a body
  of its own welded in the torso (`torso_link`) where the battery slots in at the back: a solid
  6 x 16 x 12 cm pack centred 3 cm behind and 15 cm over the torso's origin, with no geoms, so it
  touches nothing (`mujoco_payload`, `mujoco_robot_options::payloads`). The robot then weighs
  35 kg, and so do its Jolt proxy, the energy's cost of transport and `robot_mass`. A battery of
  0 kg leaves the model as the Menagerie has it.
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
  - Stopped, the gait clock pauses and the policy is not run. Over 0.3 s (smoothstep) the legs'
    gains ease from the policy's to the stand gains (kp 300 at the hips, 400 at the knee, 600 at
    the ankles; kd 40, 60, 80), and the servos come to hold the stance the legs stopped in, each
    foot turned flat by its ankle. Not the stand pose itself: a march leaves the feet a few cm off
    it, and servos aiming the legs at the pose with the feet planted push the body over. Not the
    policy's gains either: about the ankles the body's weight topples it with m g h, some 240 N m
    per rad, against the policy's two ankles' 80; softer stand gains, or less damping, leave it
    rocking on its ankles.
  - The ease keeps each leg's torque continuous. Its target is the stance plus the policy's lead at
    the stop (its last target less the leg's angle) times (1 - s) kp_policy / kp(s), so kp(s)
    times the offset goes from the policy's torque to the stance's. Until 2026-12-26 the ease
    blended the targets themselves, from the policy's last to the stance: mid-ease the stand's
    gains (15 times the policy's at the ankles) met most of the policy's lead, a jolt that pitched
    the body some 5 degrees. Measured over 8 stops, each after 3 s of walking, with the push wake
    off (so only the stance holds the body):

    | | Stances that toppled, 33.3 kg | at 35 kg | Stops re-woken (wake on), 35 kg | Worst time to a 2 s still stand, 35 kg |
    |---|---|---|---|---|
    | Targets blended | 1 of 8 | 3 of 8 | 7 | 11.6 s |
    | Torque continuous | 0 of 8 | 0 of 8 | 0 | 5.4 s |

    Doubling the ankles' damping (kd 160) added nothing to the torque-continuous ease, and alone
    it toppled 5 of 8 at 35 kg; a slower ease (0.6 s) of the blended targets fell.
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
  without MuJoCo. ariglx-web and arigl-web link MuJoCo and ship the G1 in
  `mujoco-menagerie/unitree_g1/` beside the page (`CVC_ARIGLX_WEB_MUJOCO=off` and
  `CVC_ARIGL_WEB_MUJOCO=off` build them without; In a browser: the G1 in WebAssembly, below); a page whose world walks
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
same bits as mjchar's, since the two MuJoCo builds differ, but they come out alike. Ours carry the
G1's battery (35 kg) since 2026-12-26; mjchar's model is the Menagerie's 33.3 kg:

| Test | `physics_g1_walk_test` | mjchar |
|---|---|---|
| Standing at a zero command, 3 s from the start | stands (the stand mode): moves 0.015 m as it settles in the first second, then not at all; no turn. Without the stand mode it marches: 0.139 m, −0.065 rad | marches: 0.144 m, −0.063 rad |
| Walking off from standing and stopping again (forward, turning, back and sideways, 3 s each) | no fall; standing again 1.4 to 4.6 s after each stop | |
| 11 steady commands, 10 s each, the last 6 s averaged | within 0.042 m/s and 0.025 rad/s | within 0.023 m/s and 0.014 rad/s |
| Random commands for 10 min (`CVC_G1_RANDOM_MINUTES=10`; the test runs 2) | 0 falls; 192 commands; per-command RMS error 0.181, 0.091 m/s, 0.087 rad/s; 315 m walked | 0 falls; 200 commands; 0.175, 0.092, 0.074; 320 m |
| 10 N s pushes on the torso (0.1 s), 8 directions | survived from all of them, standing (in the stand mode: the push wakes it) and walking at 0.5 m/s | the same |
| Cost | 10 min of walking in 29 s (21 times real time): 0.97 ms per 20 ms control period | |

**On a height field** (`WalksOnAHeightField`, a flat field in place of the floor) it tracks as on
the plane (0.527 m/s for 0.5, 0.501 rad/s for 0.5), walks a minute of random commands without a
fall, and survives the pushes standing. It recovers from a little less while walking: of the
10 N s pushes at 0.5 m/s given at seven moments from 2.8 s to 3.4 s, it survived 51 of 56 (at
33.3 kg, before the battery), against 56 of 56 on the plane. MuJoCo collides the feet with the
field cell by cell (each cell's two triangles as prisms), and near the cells' edges a foot's
contact normal tilts a little off vertical: walking at 0.5 m/s, the mean |n.z| is 0.99879, where
the plane's is exactly 1. So a flat world is better given to the robot as the model's floor.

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
| Idle | 107.2 W | Fitted so that the robot standing in the stand mode draws 135 W, the battery reading the same paper reports for a G1 standing under Unitree's locomotion controller. Of that, 27.8 W is copper (`G1Walker.DrawsWhatAG1Draws`, at 35 kg with its battery) |

What it draws (`DrawsWhatAG1Draws`, the Menagerie's floor, 5 s after 2 s of settling). The robot
weighs 35 kg with its battery (`g1_battery()`). Unitree gives "up to about 2 h" on the G1's
9000 mAh, 46.8 V battery (421 Wh), or some 210 W on average:

| | Draw | Motors | Copper | Idle | Peak | On 421 Wh |
|---|---|---|---|---|---|---|
| Standing (stand mode) | 135.0 W | 0.0 | 27.8 | 107.2 | 135 W | 3.1 h |
| Marching in place at a zero command (no stand mode, as before it) | 268.5 W | 69.1 | 92.2 | 107.2 | 439 W | 1.6 h |
| Walking at 0.8 m/s (4.52 m in 5 s; cost of transport 1.11) | 345.3 W | 112.7 | 125.4 | 107.2 | 593 W | 1.2 h |

So the stand mode halves what a G1 draws at rest. Split evenly between walking at 0.8 m/s and
standing, the battery lasts 1.75 h, near Unitree's 2 h.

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
  Standing (135 W), a G1 refills. Walking at 0.8 m/s (345 W), it runs its battery down by 45 W:
  11 minutes of walking, then it stands for 45 s (refilled at the exhausted 300 W, less its
  135 W standing) until a quarter is back. A room sets the robot's own battery and refills
  (`controllers: humanoid@1: policy: energy:`). For example, `{ reserve_max: 120000,
  refill_run: 300 }` gives a G1 44 minutes of walking, and the walking refill for its run, which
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

### Rough ground: a trained network (`g1_network_rough()`)

unitree_rl_gym's network was trained on flat ground, and on rough ground it trips: of 90 tries
over eleven courses (below) it crosses 42, and none over 6 cm bumps, a 15 degree hill or 8 cm
steps. `g1_network_rough()` is that network trained on, on
this G1, over rough and sloped ground. Same shape, same inputs and outputs, same servos and
controller, so it is a drop-in: `g1_walker_options::network = &g1_network_rough()`, or
`walk_policy: 1` on an Ariadne `humanoid@1` controller (`walk_policy: 0`, the default, keeps
unitree_rl_gym's).

**How it was trained.** cy-pca/mujoco-characters `training/g1train` (cy-pca/mujoco-characters#5):
recurrent PPO on MuJoCo Warp 4.0.0, 4096 worlds on one 8 GB laptop GPU (RTX 4070 Laptop), 1500
iterations in 6.0 h (restarted once from its iteration-600 checkpoint, after the machine rebooted).
The weights here are iteration 1200's (4.7 h in), the best of every 50th iteration from 600 on in a
90-try evaluation (below). The robot is this one: the Menagerie's G1 with its battery (35 kg), the
policy's servos, each motor's torque limited to the Menagerie's force range, a 2 ms step, the policy
at 50 Hz. The actor starts from unitree_rl_gym's weights; the critic sees more (the true velocity,
the ground's heights around the robot, contact forces, the randomized friction, mass and gains).

- **Ground.** 8 m tiles in ten levels of twelve kinds, as height fields of 0.25 m cells: flat,
  slopes up and down (to 17 degrees), rough slopes, bumps (to 5 cm), waves (to 12 cm), blocks (to
  10 cm) and stairs up and down (to 10 cm steps). A world that walks out its 20 s episode
  tracking within 0.25 m/s goes up a level; one that falls or tracks worse than 0.5 m/s goes down.
- **Randomized.** The feet's friction (0.3 to 1.25), 1 kg less to 2 kg more on the torso, the
  servos' kp and kd (±10 %), shoves to 1 m/s every 4 to 8 s, noise on what the actor sees.
- **Rewarded** as unitree_rl_gym's G1 is (tracking, a level and upright body, a 0.8 s gait with
  8 cm swings, smooth joints), plus three terms for rough ground and its battery: the motors'
  squared torque and positive power, and stumbling (a foot's force mostly sideways).
- **Its weights** are in `src/cvc/physics/g1_rough_weights.cpp`, written by
  `tools/walk_policies/gen_g1_trained_weights.py` from `g1_rough.npz` (checked by its sha256;
  the file is in mujoco-characters' `src/mjchar/policies/`). They carry unitree_rl_gym's licence
  notice, since they were trained on from its weights.
- **Training curves and settings.** In mujoco-characters `training/runs/rough-v1/`:
  `config.json` (every setting), `log.csv` (each iteration), `curves.png`, and `picks.csv`
  (each checkpoint's evaluation).

**Crossing rough ground** (`G1Walker.CrossesRoughGroundWithTheRoughNetwork`). Each course is a
height field of 0.25 m cells, 8 m wide: 3 m of flat run-up from the start, 10 m of the feature,
then flat; the robot has crossed once its pelvis is 1 m past the feature. It is told 0.6 m/s
forward and must cross without falling, within 4 s plus 1.6 times the time it should take. The
courses are drawn from a seed by the same steps as mujoco-characters' `g1train.evaluate`, so the
two agree on the ground. Windows x86_64, MSVC 19.44 Release, MuJoCo 4.0.0, the 35 kg robot:

| Course | `g1-rough` | W | CoT | `g1-rlgym` | W | CoT |
|---|---|---|---|---|---|---|
| flat | crossed, 23.7 s | 213 | 1.05 | crossed, 23.3 s | 326 | 1.58 |
| bumps 4 cm | crossed, 23.6 s | 234 | 1.15 | crossed, 23.9 s | 370 | 1.84 |
| waves 10 cm | crossed, 23.7 s | 213 | 1.05 | crossed, 22.6 s | 344 | 1.62 |
| hill 10° | crossed, 23.9 s | 225 | 1.12 | crossed, 26.9 s | 323 | 1.80 |
| valley 10° | crossed, 23.6 s | 226 | 1.11 | fell at 7.3 m | 407 | |
| steps 5 cm | crossed, 23.8 s | 218 | 1.08 | fell at 12.6 m | 348 | |
| blocks 6 cm | crossed, 23.7 s | 220 | 1.08 | fell at 9.6 m | 380 | |

W is the mean draw over the crossing from the walker's books (motors, copper and the 107.2 W
idle), CoT its cost of transport. The rough-ground network draws about a third less at the same
speed: its training charged for squared torque and positive power.

The same courses and harder ones in `g1train.evaluate` (CPU MuJoCo 4.0.0, Python), 90 tries
each: bumps and blocks from 4 seeds, the others from 2 starting offsets, each at 0.6, 0.8 and
1.0 m/s:

| Course | `g1-rough` crossed | its CoT | `g1-rlgym` crossed | its CoT |
|---|---|---|---|---|
| flat | 6 of 6 | 0.88 | 5 of 6 | 1.27 |
| bumps 2 cm | 12 of 12 | 0.90 | 10 of 12 | 1.31 |
| bumps 4 cm | 12 of 12 | 0.95 | 1 of 12 | 1.12 |
| bumps 6 cm | 8 of 12 | 1.14 | 0 of 12 | |
| waves 10 cm | 6 of 6 | 0.89 | 5 of 6 | 1.29 |
| hill 10° | 6 of 6 | 0.98 | 4 of 6 | 1.29 |
| valley 10° | 6 of 6 | 0.96 | 3 of 6 | 1.52 |
| hill 15° | 6 of 6 | 1.08 | 0 of 6 | |
| steps 5 cm | 6 of 6 | 0.96 | 4 of 6 | 1.41 |
| steps 8 cm | 5 of 6 | 1.03 | 0 of 6 | |
| blocks 6 cm | 12 of 12 | 0.90 | 10 of 12 | 1.25 |
| all | 85 of 90 | | 42 of 90 | |

CoT is the mean over the crossings, at all three speeds (it falls as the speed rises, the idle
draw being spread over more metres).

At 0.6 m/s on the libcvc test's courses the two evaluators agree to about 0.01 in cost of
transport but on the 10 degree hill (1.12 here, 1.22 in Python). They are not bit for bit the same
(Python's runner is not the walker), so a marginal crossing can go either way between them.

### Getting up after a fall (`g1_getup_policy`)

A walking network cannot get up: on its back or face it flails. `g1_getup_policy`
(`cvc/physics/getup_policy.h`) is a network trained for that alone, and `g1_walker` hands over to
it when the robot falls (`g1_walker_options::getup = &g1_network_getup()`):

- **When.** The walker is fallen (`fallen()`: the pelvis under 0.5 m over the ground, or the
  torso tilted past 60 degrees).
  It resets the get-up policy from the joints' angles where they lie and drives all 29 joints
  with the policy's servos (the stand mode's gains are dropped).
- **What it drives.** 23 joints: the legs, the waist, and each arm's shoulder (pitch, roll, yaw)
  and elbow. The wrists stay at the stand pose. Its inputs (75): the pelvis's spin, gravity in
  pelvis axes, those joints' angles less the stand pose, their speeds, and its last action. It
  has no command and no clock. An LSTM of 128 units, then 64 ELU units; actions x 0.5 plus the
  stand pose, at 50 Hz.
- **Back to walking.** Once the pelvis has been over 0.70 m and upright (its z axis's z over
  0.9), moving under 0.3 m/s, for `getup_settle` seconds (0.5 by default), the walking controller
  takes the robot back from its start, standing (`g1_walk_controller::reset_standing`): it holds
  the stance the robot got up into, each foot turned flat, and eases the legs from the get-up
  policy's targets and gains to the stand mode's, as it does when a walk stops. Not the stand pose:
  servos snapping the legs to it with the feet planted would push the body over. Then it walks
  on its command.
- **As an avatar.** `get_up` on a `humanoid@1` controller (seconds, 0 to 600; 0 by default)
  gives the robot that long to get up before it is stood up again where it fell, as a fallen
  robot is at once without it.

**How it was trained** (`g1train`'s `--task getup`, cy-pca/mujoco-characters#5): on a plane, 512
worlds for the first 250 iterations and 1024 after, each episode starting from a bank of falls made
in simulation (dropped from 1.1 m in random poses and orientations, or knocked over standing, set
moving at 1.5 to 3.5 m/s), 10 s per episode, 2000 iterations in 4.3 h. The weights here are
iteration 1700's (3.8 h in), the best of every 50th from 1700 on (`picks.csv`). The friction of
every contact with the robot is drawn from 0.1 to 1.25 (ice to rubber). While it learns, a crane
lifts at the torso: a share of the robot's weight while the pelvis is under 0.45 m, fading to
nothing at the standing height, the share rising while few of them get up and falling as more do
(from 50 %, up to its 60 % cap, then down to none from iteration 1300 on). Rewarded for height and
uprightness; with the torso upright, for the legs nearing their stand pose; standing, for the stand
pose, standing still and feet down. Charged for each of the pelvis, torso, knees and hips on the
ground, the pelvis's speed, torque, power, joint speed and acceleration, action changes and joint
limits. The legs' term, the ground contacts and the pelvis's speed were each added when a run
settled short of standing: bouncing on the crane, kneeling upright, squatting and shuffling about
(mujoco-characters `training/runs/getup-v1/changes.jsonl`). Curves and settings: mujoco-characters
`training/runs/getup-v1/`.

**Getting up** (`G1Walker.GetsUpAfterAFall`): standing, shoved over by 60 N s on the torso from
each of 8 directions, it is up again (the walking controller back) after all 8, and walks off
at 0.5 m/s each time. Windows x86_64, MSVC 19.44 Release, MuJoCo 4.0.0, on the floor:

| Shove from | Up after the fall | Energy getting up | Mean draw |
|---|---|---|---|
| 0° | 2.48 s | 4736 J | 1910 W |
| 45° | 2.66 s | 3718 J | 1398 W |
| 90° | 3.30 s | 7392 J | 2240 W |
| 135° | 2.38 s | 3639 J | 1529 W |
| 180° | 2.64 s | 4252 J | 1611 W |
| 225° | 2.62 s | 4958 J | 1892 W |
| 270° | 2.78 s | 3978 J | 1431 W |
| 315° | 4.20 s | 8308 J | 1978 W |

The energy is the walker's books (motors, copper and idle) from the fall to standing; getting up
draws six to ten times what walking does.

Over friction (`g1train.getup_eval`, the same shove and the same test of standing, on CPU
MuJoCo, every robot collision geom's friction set): 24 directions each, up after 24 of 24 at
friction 1.0 (4.3 s on average), 24 of 24 at 0.6 (3.8 s), 24 of 24 at 0.3 (5.0 s) and 20 of 24 at
0.1, ice (6.9 s). On ice it takes longer and sometimes does not manage within 15 s.

### Arm swing (`g1_network_arms()`)

unitree_rl_gym's network and the rough-ground one hold the arms still at the stand pose, the
forearms out in front. `g1_network_arms()` is the rough-ground network trained on to swing them:
each arm against its own leg, as people walk. Select it with `g1_walker_options::network =
&g1_network_arms()` or `walk_policy: 2` on a `humanoid@1` controller.

- **What it drives.** The 12 leg joints and 6 arm joints: each arm's shoulder pitch and roll and
  its elbow (`g1_walk_policy::arm_joints()`). Its inputs are the 47 of the others and 18 more:
  those arm joints' angles less their walking pose, their speeds and its last action for them.
  Their walking pose (`arm_pose()`) hangs the arms a little out from the body with the elbows 25
  degrees from straight. The waist, the shoulders' yaw and the wrists stay at the stand pose.
- **Standing.** In the stand mode the arms ease over the same 0.3 s from where they swung to
  their walking pose and are held there.
- **How it was trained** (`g1train`'s `--arms`, cy-pca/mujoco-characters#5): from the rough-ground
  network, its new inputs' and outputs' weights starting at zero (so it starts walking as that one
  does, its arms held), over the same ground, 4096 worlds, 400 iterations in 1.8 h; the weights here
  are iteration 350's, the best of 300, 350 and 400 in the 90-try evaluation. Two terms are added to
  the rough-ground rewards: each shoulder's pitch following 0.8 times its own hip's pitch, reversed,
  about the hip's running mean over 0.8 s (a leg back, its arm forward), and the elbows and
  shoulders' roll near their walking pose. The motors' torque and power are charged for the arms as
  for the legs.

**Swinging** (`G1Walker.SwingsItsArmsWithTheArmsNetwork`): walking at 0.8 m/s on the floor, each
shoulder's pitch swings against its own hip's (correlation below −0.5) by at least 0.05 rad, and
the walk tracks as the rough-ground network's does. Windows x86_64, MSVC 19.44 Release, MuJoCo
4.0.0:

| Network | Speed | Draw | CoT | Shoulder swing (left / right) | Against the hip |
|---|---|---|---|---|---|
| `g1-arms` | 0.804 m/s | 225.7 W | 0.82 | 0.115 / 0.131 rad | −0.99 / −0.96 |
| `g1-rough` | 0.806 m/s | 230.0 W | 0.83 | 0.008 / 0.008 rad | +0.61 / +0.28 |

Swinging its arms costs it nothing: it draws a little less than the rough-ground network at the same
speed, whose arms, held, only shake (0.008 rad). On the 90 tries of the rough-ground table it
crosses 86 (the rough-ground network 85), its arms swinging 0.125 rad on average, against the hip at
−0.94.

## In a browser: the G1 in WebAssembly

cvcpkg publishes `mujoco` 4.0.0 for wasm and wasm-mt (static, `+cvc.5` and later with its miniz
renamed). `mujoco-menagerie` is noarch data: `cvcpkg install mujoco-menagerie --platform wasm`
installs it into a wasm prefix like any other package. The wasm `libmujoco.a` holds LLVM bitcode
(upstream's `MUJOCO_ENABLE_LTO` is on by default), so MuJoCo's code is generated at the consumer's
link, by the consumer's emsdk: it must be the emsdk the catalog's wasm packages are built with
(5.0.7).

Three things run the G1 in a browser:

- **`g1_web`, a page of its own** (`src/g1_web`; an Emscripten build with `CVC_WITH_MUJOCO` and
  `CVC_BUILD_G1_WEB`). The same `g1_walker`, policy and weights as the relay's humanoid@1, in a
  module of the robot and libcvc's physics alone. The page fetches the Menagerie's G1 into the
  module's file system (`mujoco-menagerie/unitree_g1.preload.json`), compiles it, steps it every
  20 ms of real time from the keys (W/S, A/D, Q/E, Shift to run) and draws humanoid@1's boxes
  with WebGL2. It shows what each step costs. "Replay the gate trace" walks humanoid_gate_test's
  schedule and prints the test's `[humanoid-gate]` line; `window.g1` has `replayGate()`,
  `bench()` and `stats()` for scripts. Serve `bin/g1_web/` (any static server; the
  single-threaded build needs no special headers) and open `index.html`.
- **arigl-web** links MuJoCo and ships the G1 beside the page (its recipe's `mujoco` and
  `mujoco-menagerie`; `CVC_ARIGL_WEB_MUJOCO=off` builds it without them), as ariglx-web does. A page
  that runs no robot fetches none of the G1's files; one that does merges
  `mujoco-menagerie/unitree_g1.preload.json` into its `ariadne.config.json`.
- **Prediction.** A conference page whose config sets `CVC_HUMANOID_PREDICTION: "1"` (with the
  G1's preload and `CVC_MUJOCO_MENAGERIE`) predicts its own G1 with the full model
  (`holon_config::humanoid_prediction`) rather than the walker's box. `CVC_ARIGL_PREDICTION_LOG:
  "1"` logs every 10 s how the prediction met the relay's samples in those 10 s
  (`holon::prediction`, then `reset_prediction`): how many were checked against the tick they
  were predicted for, how many were further off than `reconcile_tol` and corrected, and the
  error's mean, RMS and largest.

**Measured** (2026-12-29, the 35 kg G1 with its battery: Windows 11 on 22 logical CPUs shared with
other builds; MuJoCo 4.0.0+cvc.5, emsdk 5.0.7, node 22.16, Chrome 156):

| | native (MSVC) | node (wasm) | Chrome (wasm) |
|---|---|---|---|
| a 20 ms period (the policy and 10 MuJoCo steps), the gate's schedule | 0.89–0.94 ms | 1.18–1.30 ms | 1.13 ms |
| a period walking at 0.6 m/s for 60 s (`g1.bench()`) | | | 1.12 ms |
| a bare MuJoCo step of the G1 (2 ms, standing; 2026-12-27) | 0.15–0.16 ms | 0.21–0.25 ms | 0.17 ms |
| compiling the G1 from its files (2026-12-27; Chrome 1.35 s on 12-29) | 0.6–0.8 s | 2.6–2.9 s | 1.5–1.9 s |

The times move with the box's load. Run back to back, the native gate took 0.89–0.94 ms a period
and node's 1.18–1.30 ms: wasm cost 1.3 to 1.4 times native (1.5 to 1.8 on 2026-12-27, the box
busier, before the battery).

- **A frame.** Stepped every 20 ms of real time at 60 frames a second (a period on five frames
  of six), the robot took 0.92 ms a frame on the mean in Chrome: p50 1.1 ms, p95 1.3, p99 1.4,
  worst 2.1. That is 5.5% of a frame (7.6% on 2026-12-27). These ran with the browser in the
  background, which slows its frames (4 to 12 a second) but not a period's cost.
- **The download.** `g1_web.wasm` is 3.67 MB (1.40 MB gzip, 1.07 MB brotli) and its JS 67 KB
  (19 KB gzip). The G1's files are larger than the code: 19.7 MB in 37 files (8.7 MB gzip,
  7.1 MB brotli), most of it the 35 STL meshes, which MuJoCo collides with. A precompiled MJB
  is 80 MB, so it does not help. arigl-web (single-threaded, built twice from this branch on
  2026-12-27) is 3.44 MB larger with MuJoCo and the robot: 60.1 MB against 56.6 MB raw, 20.2
  against 18.9 MB gzip, 14.2 against 13.2 MB brotli (6–7% more). A page that runs no robot pays
  only that.
- **The bindings.** The package's own JS bindings (`share/mujoco/wasm/mujoco.wasm`) shipped
  3.3 MB of DWARF in a 9.8 MB module until `+cvc.6` (cy-pca/cvcpkg#720) stripped it: 6.5 MB
  (1.27 MB brotli). libcvc does not use them; `g1_web` links `libmujoco.a`.

### Across platforms: `humanoid_gate_test`

MuJoCo is deterministic within one build only. `humanoid_gate_test` (a plain `main()`, so it runs
under node too) says how far the G1 goes apart from itself between builds:

- 60 s of 20 ms periods (3000 policy evaluations, 30000 MuJoCo steps) on the Menagerie's floor,
  through a fixed schedule: standing, walking, an arc, a side step, stopping, the 1 m/s run,
  backing up, an arc stepping out, turning in place, walking on, stopping.
- After every period, the walker's digest (`g1_walker::digest`); every 0.5 s, its pelvis and
  joints. The trace (`src/cvc/tests/data/humanoid_gate_trace.json`, recorded on Windows with
  MSVC) holds the schedule, the digests and the samples. `humanoid_gate_test --record <trace>`
  records it again.
- Replayed, it prints the first period whose digest differs and, at 1, 5, 10, 30 and 60 s, how
  far apart the pelvis (in plan and in height), the heading and the joints have been. It fails
  only if the robot is not deterministic in-process (two runs, and a walker restored at 30 s,
  give every digest again) or falls.
- CI runs it natively in the `mujoco` job (Linux, gcc) and under node in the `physics-wasm` job
  (wasm and wasm-mt), and records the `[humanoid-gate]` lines.

Replayed on wasm (under node 22.16 and in Chrome 156) against the trace recorded natively
(MSVC, x86_64; the 35 kg G1 with its battery, 2026-12-29), the digests part at period 1: the
first 20 ms do not give the same bits. But the robot does not go apart. The most it had been
apart up to each time:

| up to | pelvis in plan | pelvis height | heading | joints |
|---|---|---|---|---|
| 1 s | 2.2e-17 m | 2.2e-16 m | 7.1e-17 rad | 3.0e-16 rad |
| 5 s | 1.2e-14 m | 1.2e-15 m | 3.5e-15 rad | 7.9e-15 rad |
| 10 s | 1.1e-12 m | 7.9e-14 m | 3.7e-13 rad | 1.0e-12 rad |
| 30 s | 2.7e-11 m | 3.8e-13 m | 7.9e-12 rad | 5.4e-12 rad |
| 60 s | 2.7e-11 m | 3.8e-13 m | 7.9e-12 rad | 5.4e-12 rad |

Node and Chrome give the same figures to the last digit: wasm's floating point is the same bits
in both engines. Replayed natively on the build that recorded it, every digest matches.

- **The walking robot pulls rounding back in.** Under its policy on this floor, the gap was at
  its largest by 30 s (in the 1 m/s run) and no larger in the 30 s after. A rounding difference
  does not grow into another gait. 3e-11 m is nine orders of magnitude under `reconcile_tol`
  (5 cm): a wasm client of a native relay predicts the robot as well as a native client does.
  The robot before its battery (2026-12-27) went 2.1e-12 m apart in the same way.
- **Lockstep across builds is out.** Peers that each step the robot and compare digests part in
  the first period. Bit-equal peers would need one build everywhere: the same wasm module in
  every browser and on the relay.
- **Not measured:** stairs, pushes, other bodies, a fall. Near a fall or an edge a 3e-11 m
  difference can still fall the other way.

### A client's robot against the relay's

`HolonHumanoidTest.AClientsG1AgainstTheRelay` (`holon_test`) runs a server holon and a client
holon over a 50 ms link each way for 60 s of turns, stops and a fast stretch, with the relay's
60 Hz samples. Each sample is checked against what the client predicted for its tick (the 35 kg
G1, 2026-12-29):

| the client predicts with | checked | corrected | mean | RMS | largest |
|---|---|---|---|---|---|
| the walker's box, joined | 3589 | 150 (4.2%) | 24.3 mm | 28.3 mm | 71.8 mm |
| the full model, joined | 3589 | 85 (2.4%) | 24.3 mm | 28.3 mm | 58.4 mm |
| the walker's box, in step | 3597 | 133 (3.7%) | 24.3 mm | 28.1 mm | 72.3 mm |
| the full model, in step | 3597 | 0 | 0 | 0 | 0 |

- **In step** (the client runs its lead before the relay starts, so both robots take every
  tick): the full model is the relay's robot step for step.
- **Joined**, as a client joins now: its first sample seeks its clock forward, its robot is not
  stepped through the ticks it skips, and from then on it is in another phase of its gait. A
  correction moves only the root, so it stays there, and the full model misses about as much as
  the box.
- **Live, a browser against a relay** (2026-12-27, the robot before its battery). arigl-web built
  with MuJoCo (this branch, single-threaded) in Chrome 156, joined to a local native `arisrv`
  (`--mujoco-menagerie`, a room whose avatars are G1s on humanoid@1) on the same box, walked
  through 60 s of keys (forward, stop, an arc, back, a turn, forward, a side arc, stop) with
  `CVC_ARIGL_PREDICTION_LOG=1`:

  | the page predicts with | checked | corrected | mean | largest |
  |---|---|---|---|---|
  | the full model | 5283 | 76 (1.4%) | 24.2 mm | 67.5 mm |
  | the walker's box | 3481 | 673 (19.3%) | 27.9 mm | 97.1 mm |

  The full model's figures are close to the test's joined ones: a wasm client of a native relay
  predicts as a native client does. The box's mean error is close, but its misses run further past
  `reconcile_tol`: it was corrected 14 times as often. Each run's 10 s windows are summed; the
  page joined, sat for its first window or two and then walked.
- **So prediction needs the robot's state at join.** The relay would send the joiner its robot's
  `g1_walker::snapshot` (MuJoCo's state and the controller's), or at least the gait's phase, and
  the client would restore it. Not built yet.

### What the browser should do with the robot

- **Other participants' robots: replay**, as pages do now: the relay's joint blocks, no MuJoCo.
- **A page's own robot: prediction with the full model.** Even joined as now, it is corrected
  on 1.4% of samples where the box is on 19%; once a joiner gets the robot's state it should be
  exact. It costs about 1.1–1.3 ms a period and the download above, and only pages that run the
  robot pay it. The build does not matter: the floating point keeps wasm and native 3e-11 m apart.
- **Not full in-browser simulation** (a page as the robot's authority, or pages in lockstep).
  The cost would allow it, but lockstep needs equal bits, which builds do not give, and a page
  as authority gives up the relay's checks for no gain the prediction does not already give.

## The Go2 lab (`cvc::physics::legged_robot`, `legged_plant`)

The C-PHAST lab's plant (Phase 6 of `docs/roadmap/PH-COMPOSE-ROADMAP.md`): the Unitree Go2 from
the Menagerie under a locomotion controller, with velocity commands, direct joint commands,
pushes, and state, contact and energy readouts. The controller is a stand-in until trained Go2
checkpoints come; a converted checkpoint replaces it without other changes (docs/LEGGED_POLICY.md).

Headers: `cvc/physics/legged_robot.h` (the robot), `cvc/physics/go2_gait.h` (the stand-in),
`cvc/physics/legged_policy.h` (checkpoints), `cvc/physics/legged_plant.h` (nav). Test:
`physics_legged_test`. Python: `pycvc.legged_robot`, `pycvc.legged_plant`
(`test_pycvc_legged.py`). Example: `examples/legged/go2_lab.py`.

```cpp
cvc::physics::legged_robot_options o;
o.model = menagerie + "/unitree_go2/scene.xml";
o.terrain = field;                          // or the model's floor
cvc::physics::legged_robot go2(o);          // the stand-in, standing
go2.set_command(0.4, 0.0, 0.3);             // forward m/s, left m/s, yaw rate rad/s
go2.step(50);                               // 50 control periods of 20 ms
go2.push(go2.base(), {0, 150, 0}, {}, 0.1); // 150 N on the base for 100 ms
go2.feet();                                 // each foot: down, the ground's force on it
go2.energy().total();                       // J drawn from the battery
```

**Inputs.**

- `set_command(vx, vy, wz)`: the controller's velocity command in the heading frame, clipped to
  its range.
- `set_joint_targets(q)` / `set_joint_torques(tau)`: the joints directly, in the controller's
  joint order, past the controller until `use_controller()`. Targets go to MuJoCo's position
  servos with the controller's gains (or `set_joint_gains`'); torques go to the motors, clamped
  to their ranges.
- `push(body, force, torque, duration)` and `push_at(body, force, point, duration)`: external
  wrenches on any body, for whole MuJoCo steps (at least one), or held until `clear_pushes()`.
  `push_at`'s point is fixed in the body, and its moment is taken about the body's centre of mass
  at every step.

**Outputs.** The base: pose, velocities (world and heading frame), height over the ground under
it, `up_z`. The joints: angles, speeds, the torques the last step applied, the last commands. The
feet: down, the ground's force on each (summed over its contacts with the ground), its centre.
`body_contacts()`: the ground touching anything but a foot. `trunk_contacts()`: those on the trunk,
the base or a body hung from it directly (the Go2's hips). `fallen()`: the base under 0.12 m,
tilted past 60°, or the trunk on the ground. A thigh or shin brushing the ground while the Go2
catches itself is a stumble, not a fall. Energy (below). `save()` / `restore()` / `digest()` replay
a run to the bit, pushes and controller included (`Go2Lab.SnapshotsReplay`).

### The stand-in controller (`go2_gait_controller`)

A hand-written trot, not a trained policy. It runs at 50 Hz, like the policies it stands in for,
over 10 MuJoCo steps of 2 ms, and its servos hold kp 100, kd 3 (N m/rad, N m s/rad).

- **Stand.** The feet under the hips at 0.27 m (the base settles at 0.259 m), placed with
  the leg's inverse kinematics (`go2_leg_ik`, which matches MuJoCo's model to 1e-16 m), plus
  gravity feed-forward: each stance foot's share of m g through the leg's Jacobian, as a target
  offset of J^T f / kp.
- **Trot.** Diagonal pairs (FL with RR, FR with RL), 0.36 s period, 7 cm swing height. A landing
  point from Raibert's rule (half the stance's travel at the measured velocity, plus 0.17 s times
  the velocity error), held within 15 cm of the stand place. Stance feet sweep back at the
  commanded velocity. An integral term on the low-passed velocity error corrects the speed, and
  the command ramps at 1 m/s² (2 rad/s² in yaw).
- **When to step.** It stands still at a zero command. It starts trotting when commanded, or when
  a push moves the base faster than 0.4 m/s (or turns it faster than 1 rad/s), so it catches
  itself by stepping. It goes back to standing once it has been calm (within 0.15 m/s and
  0.3 rad/s of the command) for 0.3 s, with every foot within 4 cm of its stand place.
- **Range.** vx −0.4 to 0.5 m/s, vy ±0.3 m/s, yaw rate ±1.2 rad/s.
- **The joints.** The Menagerie gives every Go2 joint 2 N m s/rad of viscous damping. Unitree's
  URDF gives none, and it lists the hips and thighs at up to 30.1 rad/s (the knees 15.7), where
  2 N m s/rad would hold a hip near 12 rad/s at full torque. legged_gym and IsaacLab train their
  Go2s with none. So the stand-in sets it to 0 (`go2_gait_options::joint_damping`; NaN keeps the
  model's) and keeps the Menagerie's armature (0.01 kg m²) and dry friction (0.2 N m). With the
  Menagerie's damping, the trot asked for 0.5 m/s made 0.34 m/s, and its motors drew 324 W
  (in the Python prototype, 190 W of the joints' 225 W went into the damping).

It was tuned in a Python prototype on the same MuJoCo and model, and ported line for line. Tracking
(`Go2Lab.TracksVelocity`, the mean over 2 s after 3.5 s of ramp and settling):

| Command (forward m/s, left m/s, yaw rad/s) | Mean (forward, left, yaw) | Lowest up_z |
|---|---|---|
| (0.4, 0, 0) | (0.399, 0.005, −0.001) | 1.000 |
| (−0.3, 0, 0) | (−0.299, 0.004, −0.004) | 1.000 |
| (0, 0, 1.0) | (−0.000, 0.004, 0.997) | 1.000 |
| (0.3, 0, 0.5) | (0.299, 0.005, 0.497) | 1.000 |
| (0, 0.2, 0) | (−0.000, 0.204, −0.003) | 1.000 |

### Push recovery

`Go2Lab.RecoversFromPushes`: the Go2 stands 1 s and is pushed on its base for T ms. It has
recovered when, after 3 s, it has not fallen and stands upright (up_z > 0.9) at its height
(base > 0.2 m). It steps to catch itself. A thigh or shin touching down on the way is a stumble,
not a fall (`fallen()` counts only the trunk).

| Push on the base | Recovered | Lowest up_z | Drift |
|---|---|---|---|
| 150 N left, 100 ms | yes | 0.951 | 0.08 m |
| 150 N right, 100 ms | yes | 0.926 | 0.05 m |
| 175 N forward, 100 ms | yes | 0.962 | 0.05 m |
| 250 N backward, 100 ms | yes, stumbling: a thigh or shin touched down | 0.887 | 0.09 m |
| 60 N left, 500 ms | yes | 0.888 | 0.09 m |
| 600 N left, 100 ms | no: it falls | | |

The largest push it recovers from (`CVC_LEGGED_MEASURE=1 physics_legged_test
--gtest_filter=Go2Lab.MeasurePushLimits`, or `examples/legged/go2_lab.py table`; 25 N steps):

Stepping (the stand-in as it is), newtons:

| Direction | 50 ms | 100 ms | 200 ms | 400 ms |
|---|---|---|---|---|
| Left | 450 | 225 | 125 | 75 |
| Forward | 750 | 200 | 100 | 75 |
| Backward | 750 | 400 | 200 | 100 |

Standing only (`go2_gait_options::stepping = false`):

| Direction | 50 ms | 100 ms | 200 ms | 400 ms |
|---|---|---|---|---|
| Left | 300 | 150 | 75 | 50 |
| Forward | 425 | 225 | 125 | 75 |
| Backward | ≥ 800 | 475 | 250 | 125 |

Each cell is the last push before the first one that fails, counting up from 25 N in 25 N steps
(to 800 N). Past it a push is not sure to fell the robot: forward for 100 ms, 225 and 275 N fell
it while 250 N and 300–400 N did not, because whether the catch step lands depends on where the
feet are in the trot when the push wakes it. Stepping widens the margins sideways (225 N against
150 N for 100 ms) and for short shoves. Backward, and forward for 100 ms or longer, standing
braced does as well or better: the stand-in's catch step is a crude one, and a trained policy
should beat both rows.

### Energy: what the Go2 draws (`legged_power_model`)

Booked each MuJoCo step as the G1's are (above): the joints' positive mechanical power (no
regeneration), the windings' copper loss b τ², and an idle draw. `energy()` holds the books since
the start (or the last `reset`), `power()` the last step's draw, `distance()` the base's horizontal
path, and `cost_of_transport()` the energy over m g distance.

`go2_power_model()`:

| Part | Value | Where from |
|---|---|---|
| Copper, hips and thighs | 0.117 W/(N m)² | The Go2's joint motor as torn down and measured by Simplexity (phase resistance 0.44 Ω line to line, delta, so 0.22 Ω per star phase; back-EMF 0.22 V s/rad line to line, taken as RMS, so Kt = 1.5 × 0.22 × √(2/3) = 0.269 N m/A at the rotor), behind its 6.22:1 planetary gear (1 + 47/9): b = (3/2) R / Kt² / G² at the joint |
| Copper, knees | 0.032 W/(N m)² | The same motor behind the knee's further 1.92:1 linkage (the Menagerie's knee range, 45.43 N m against 23.7) |
| Idle | 122 W | Fitted, not measured: Unitree gives "about 1-2 h" on the Go2's standard battery (8000 mAh at 29.6 V, 236.8 Wh). The idle is what makes an hour split between standing and trotting at 0.5 m/s under the stand-in last 1.5 h. A real Go2's motors may draw more under its own controller, which would leave less for the idle |

What it draws (`Go2Lab.Energy`; the model's mass is 15.2 kg):

| | Draw | Motors (mechanical + copper) | Idle | Cost of transport |
|---|---|---|---|---|
| Standing | 129.2 W | 7.2 W, holding its weight | 122 W | |
| Trotting at 0.5 m/s (2.55 m in 5 s) | 185.8 W | 63.8 W (41.9 + 21.9) | 122 W | 2.44 (0.84 for the motors alone) |

An hour half standing, half trotting draws 157.5 Wh: the 236.8 Wh battery lasts 1.50 h
(`Go2Lab.Energy` holds the fit to 1.5 ± 0.1 h).

### Nav on Go2s (`legged_plant`, `plant_host` "legged:go2")

`plant_host::use(sim, "legged:go2")` (or "legged", or the state tree's `nav_plant.vehicle`) puts a
`sim_world`'s agents on Go2s: `plant_kind::legged`, "legged" in the binding's `plant` and
`nav_sim_world_plant_kind`. nav's bicycle command becomes the controller's: the speed is the last
command plus accel × dt, clamped to the controller's range, and the yaw rate is that speed times
tan(steer) over a 0.387 m wheelbase (the hips, front to rear). The drive plans with the robot's
envelope: 1 m/s² either way, its top speed, 0.5 m/s² sideways, a 0.6 rad lock, and its outline
(0.31 m wide, 0.35 m ahead and behind). nav reads the base's centre back.

- **Each robot is its own MuJoCo model.** It stands on the geometry's first height field (which
  must be in metres) or a flat ground at `ground_z`, and touches nothing else: not the buildings,
  not the other robots.
- **A fallen robot gets up.** After `right_after` seconds fallen (2 s), it is stood up where it
  lies, its heading kept (`righted(i)` counts these).
- **What it reports.** `energy_step(i)` is what the robot drew over the tick. `sample(i)` gives its
  attitude, roll rate, its four feet as wheels (down: in contact), and the feet's lateral load
  transfer.
- **The model.** `plant_host_options::legged.robot.model`, else `unitree_go2/scene.xml` under
  `CVC_MUJOCO_MENAGERIE`. Without MuJoCo in the build, "legged" falls back to the bicycle.

`LeggedPlant.DrivesNavAgents`: an agent sent from 3 m west of the centre to 6 m east walks
2.73 m east in 6 s (100 nav ticks of 60 ms, 30 MuJoCo steps each), drawing 1106 J, and nav's
snapshot puts it where the robot's base is.

### Timing

On one core of an Intel Core Ultra 9 185H (MSVC 19.44, Release), trotting at 0.5 m/s: 788 µs a
control period (10 MuJoCo steps of 2 ms, the stand-in, the energy books), 25× real time
(`CVC_LEGGED_MEASURE=1`, `Go2Lab.MeasurePushLimits`). The push table above took 55 s.
`examples/legged/go2_lab.py walk` runs at 30× real time from Python; under a converted
five-layer MLP policy, 22×.

## Contact with the world

A robot meets the rest of a libcvc world (Jolt's bodies: vehicles, props, other avatars' boxes,
other robots, walls and buildings) in its own MuJoCo, both ways, through **contact slots**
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
without friction (condim 1). So does its restitution, the share of the closing speed its contacts
give back: a slot geom's contact is MuJoCo's spring and damper on the overlap, let go once their
force is spent (`solref` < 0: the stiffness of MuJoCo's default contact, time constant 0.02 s),
the damper set for the restitution by that law (`mujoco_contact_restitution` and its inverse
`mujoco_restitution_damping`: a critically damped contact, MuJoCo's default, gives back 13.5%).
A damper that takes most of the closing speed out in one step makes the contact's force that
step's alone (a peak of m v / dt), so it is held where a step takes out about 40% of it: the least
restitution is `mujoco_robot::least_restitution`, 4.8% at the robots' 2 ms.
`slot_push(k)` is what the robot's contacts did to it since it was set: their impulse (N s), its
moment about the world's origin, the mean point of contact, the contact steps, and the largest
total force in one step. `slot_state(k)` is where MuJoCo took it. The slots are outside the
robot: `nq`, `nv`, `mass()`, `qpos`/`qvel`'s robot part, the energies and the books are the
robot's alone; the wind skips them; `reset` and `restore` clear them; an empty slot is parked out
of every contact. `link(b)` gives a robot body as another robot's slot takes it (its frame, its
centre of mass's velocity and spin, its apparent mass and inertia, `3 / trace(J M^-1 J^T)` for
the centre of mass's and the rotation's Jacobians, and its collision geoms); `bounds()` the box
its collision geoms fill.

**Any robot in a world** (`cvc::physics::mujoco_world_contact`, `inc/cvc/physics/mujoco_contact.h`)
fills its slots from a `physics::world` before its steps and gives the world back what it did
after them, each world step:

```cpp
cvc::physics::mujoco_world_contact c(world, robot); // options: mujoco_contact_options
c.self = proxy;  // the robot's own body in the world, if it has one (left out)
c.fill(n);       // its slots, for its next n steps
robot.step(n);   // MuJoCo: the robot and its slots together
c.give_back();   // what it did to each body (world::add_outside_contact)
world.step();    // the world, over the same time
```

`fill` takes, nearest first by the gap between each and the robot's box once both have moved at
their velocities over the steps, as many as there are slots:

1. The world's dynamic and kinematic bodies near it (`physics::world::bodies_in`: the box its
   geoms fill, grown by 0.3 m and 20 m/s over the steps' time), each as one primitive about its
   centre of mass (a sphere, else its bounding box), its mass and inertia (Jolt's), its velocity
   and spin, and its material's friction and restitution (the restitution against the robot's,
   0, by the world's rule: Jolt's max by default); a dynamic one meets the ground in MuJoCo too, a
   kinematic one does not.
2. The static bodies' surfaces within 0.3 m of it (`physics::world::static_faces`): a box or a
   sphere as itself, anything else (a mesh, a hull, a terrain's cells) by its triangles, each a
   slab 0.3 m thick behind its face (MuJoCo pushes a geom out of a box by its nearest side, so a
   hand pressed past a thin slab's middle would go through it). A face whose back is to the
   robot's middle (a wall's far side) is left out, so a wall thinner than the slab is met at its
   near face. A triangle that is half of a rectangle (a wall's quad) is met as that rectangle,
   both halves as one; any other as the rectangle about it on its longest side, twice its
   area. They are kinematic, four to a slot, with their materials' friction and restitution.
   What lies
   on the robot's own ground (within 2 cm of `mujoco_robot::ground_height` at every corner: the
   terrain's cells, a floor) or under it is left out: MuJoCo has that ground already.

`give_back` gives each dynamic body its slot's push at once (`world::add_outside_contact`: the
impulse through its centre of mass and the angular impulse about it, held to its mass times 20
m/s; the next step reports it as a contact event between the body and `self`, or no body,
`outside: true`, so a vehicle's plant that reads its contacts sees the robot as anything it hit),
and returns every slot the robot touched. A kinematic or static body does not give. The robot's
MuJoCo time runs its steps ahead of the world's, so the slots' state at `fill` and the push given
back before the world's step cover the same interval. A Go2 standing in a Jolt world this way
(`physics_mujoco_robot_test`, MujocoWorldContact) carries a crate dropped on its back, stops a
ball thrown at it, and is held by a static wall it is pushed into.

**An avatar's robot** (`avatar_world`, ARIADNE_WORLDS.md section 18.12) does that at each drive,
its proxy left out, with candidates of its own besides: each link of another robot that has not
driven yet this world tick, with its own collision geoms (another model's: a sphere as far as
they reach), its apparent mass and inertia, weightless and off the ground (its own MuJoCo holds
it up). A robot that drives later in the tick leaves this one out, so each pair is met once a
tick, by the robot that drives first; its push goes to that link as a force and torque over its
robot's next drive (the same tick's). It leaves out the other robots' proxies (each robot is met
as itself), bodies that meet only some of the world (a proxy), and bodies in another collision
group.

What overlaps a robot when it is stood somewhere afresh (a stand-up after a fall, a place, a new
robot) stays out of its slots until the two part: MuJoCo cannot push apart bodies set into each
other. A drive whose MuJoCo state goes bad all the same (MuJoCo resets a state it finds unusable)
stands the robot again where it was, as after a fall, says so on stderr, and leaves the statics
where it stood out of its slots until it has left that box.

The proxy (the box that is the robot's body in Jolt) then meets nothing
(`world::set_meets_moving` and `set_meets_statics`, both off: Jolt's `meets_none` layer, still in
the moving broad phase, so rays find it). With `contact_slots` 0 the proxy meets everything, a
box, and what a touch did to its velocity in the last step comes back as a push on the torso.

What the relay runs, a client predicting its own robot runs too, on its own world (the bodies it
has there). Its peers there are kinematic avatars it moves to the relay's poses; its robot meets
each as the relay's meets it: a dynamic body of the avatar's mass (a robot of its own model's, the
model's), on the ground, not pushed (the relay does that). A peer's robot of its own model it meets
by its links, as the relay does, once the relay's joint blocks for it have come
(`avatar_world::set_peer_joints`; the holon gives each as it shows it): a stand-in robot of the
model, posed and never stepped (`g1_walker::pose`, `mujoco_robot::set_state`), stands on the peer's
feet where they are as the block says, and its links are taken as the relay takes another robot's
(their own geoms, their apparent mass and inertia), not pushed. They move as the peer does: with
its feet, and as its last two blocks say its joints and its pelvis move (the change over the ticks
between them, at most 30: a backward difference, so the rates lag by half that gap; one block alone
gives the feet's motion alone). So its replay is the relay's but for what its world holds
otherwise, and a reconcile takes the relay's. What other robots' drives queued on a robot is
cleared by a restore.

Measured (Windows 11, MSVC 14.44, Release; `physics_g1_walk_test`, `physics_mujoco_robot_test`,
`holon_test`; the G1 with its battery, 35 kg):

- **Cost of slots.**
  - Sixteen empty slots change nothing a G1 does: a 6 s walk lands 4.9e-14 m from the walk
    without them. Their parked bodies cost about 1.4 times as much per MuJoCo step (0.052 to
    0.072 ms on one run, 0.090 to 0.129 ms on a busier one).
  - Standing, with eight 3 kg boxes in slots about its feet (40 contacts in all, 8 without),
    a step costs 2.0 to 2.8 times as much: 0.044 to 0.124 ms, 0.158 to 0.316 on a busy run.
  - A world tick of a G1 pushing a crate took 0.39 to 0.83 ms over runs (1.2 to 1.7 ms while
    other builds ran).
  - A G1 walking into a static wall: 0.82 ms a world tick by the wall against 0.61 in the open
    (1.06 against 0.82, and 1.75 against 1.54, on busier runs).
- **Restitution.** A weightless 1 kg sphere in a slot dropped onto the floor at 2 m/s leaves it
  at 0.304, 0.625 and 0.912 of that speed for restitutions 0.3, 0.6 and 0.9, and at 0.044 for 0
  (the least the 2 ms step leaves is 0.048 by the law).
- **A box thrown at the chest.** A 5 kg box at 3 m/s at a standing G1's chest: the impulse its
  contacts gave the box (13.74 N s) is the box's change of momentum to 1e-6, with a peak force of
  2056 N. The pelvis goes 0.18 m back. Its material's restitution is 0, so it gives back the
  least: the box is stopped.
- **A kinematic wall** (a slot of no mass, kept off the ground) at 0.5 m/s goes on at exactly
  0.5 m/s, pushing the robot 0.31 m back.
- **A frictionless car into a G1.** 1200 kg at 6 m/s: 348 N s on the car, a peak of 25.8 kN,
  and the robot thrown 1.45 m in 0.3 s. Friction under 0.02 is a frictionless contact (condim 1),
  because MuJoCo's pyramidal cone regularizes its edges by 2 mu^2 R, and near mu = 0 that solve
  ran away.
- **A Humvee into a G1.** The Humvee is a Jolt vehicle coasting at 5 m/s. It ends at 4.18 m/s,
  against 4.51 m/s alone: 934 N s on the chassis, peak 17.2 kN. The G1 is thrown 8.6 m and falls.
  The vehicle's step reports the touch as a contact.
- **A crate.** A G1 walking at 0.4 m/s pushes an 8 kg crate (friction 0.4) 2.60 m in 6 s while
  walking 3.14 m itself: it touches it on 291 of 720 ticks, giving 139 N s east, peak 857 N, and
  keeps its feet.
- **Two G1s.** Walking into each other at 0.5 m/s, 0.1 m apart side to side, their pelvises come
  no closer than 0.340 m. They glance off: the robot that drives first met the pair on 125 drives
  and gave the other 43.7 N s (peak 807 N), turned aside and walked on past it, 0.67 m apart side
  to side as they passed. The other never met it in the same tick. (At 33.3 kg, before the
  battery, they met head on and held each other for the 6 s.)
- **Walls.** A G1 walking east at 0.6 m/s stops with its pelvis at 1.803 m short of a box wall
  whose face is at 2 m (in the open it walks 4.85 m in the 8 s). A mesh wall there (one quad, its
  two triangles met as one box) stops it at the same 1.803 m: its contacts with the wall lie at
  x <= 2.002 m, and it gives the wall 143 N s over 200 ticks.
- **A Go2 in a Jolt world** (`mujoco_world_contact`, no avatar):
  - A 3 kg crate dropped on its back comes to rest on it (0.108 m over the base, riding it at
    0.03 m/s as the Go2 sags). Over the next second its slot gives the crate 29.42 N s up, its
    weight times the second, and the feet carry 178.6 N on the mean of every step, the robot's
    149.2 N and the crate's 29.4 N.
  - A 2 kg ball thrown across it at 4 m/s is stopped (-0.06 m/s after): the impulse the slot gave
    it, -7.885 N s, is its change of momentum over those ticks; peak 1438 N.
  - A ball of restitution 0.8 thrown at its base at 4 m/s comes off it at 0.36 of the speed it
    met it at, after 10 ticks touching; of restitution 0, it does not part. The legs give under
    it, so the robot as a whole gives back less than the contact.
  - Pushed at 60 N on ice (mu 0.1) into a wall whose face is at x = 0.45, it touches the wall at
    x <= 0.451, a box wall or a mesh wall 4 cm thick alike (its base at 0.113); without
    the statics in its slots it slides on to 1.36. Were the mesh wall's far face met too, its slab
    would stand out of the near face: it held the Go2 0.19 m short (touching at x <= 0.263).
- **A client's G1 and a peer.** A client predicts its G1 walking into a person 1.2 m ahead, the
  person a kinematic avatar there moved to the relay's poses (the person's own drive holds it
  still at the relay). Its pelvis stays within 0.003 m of the relay's; meeting a kinematic box in
  the person's place instead, it parts from the relay's by 0.135 m.
- **A client's G1 and a peer's G1.** The two walk into each other at 0.5 m/s; the client has the
  other robot as a kinematic avatar moved to the relay's poses, with the relay's joint blocks.
  A stand-in posed from a walking G1's joints has every link where the robot's is, with its
  apparent mass and inertia, to 1e-14; posed with the robot's spin and joint rates too, every
  link moves as the robot's to 4e-15 m/s (mid-stride, a link at rest in its joints is 0.81 m/s
  off). Meeting the peer by its links, the client's pelvis stays within 0.0063 m of the relay's
  through the robots' glancing hit, until a quarter second after they last touched (2.77 s; it
  met them on 123 drives, the relay on 125); meeting the peer as a box of the model's mass, within
  0.133 m. Started 0.04, 0.06, 0.08 or 0.10 m off the line instead of 0.05, it stays within 0.006
  to 0.020 m by the links, against 0.09 to 1.81 m as a box. After the meeting the two walks part
  as any two walks a step apart do, by an amount the build's rounding sets: in all 6 s, 0.121 m by
  the links (0.39 m on Linux, GCC 11, in CI) and 0.42 m as a box. With the stand-in's joints at
  rest, as before the rates, it parted by 0.81 m in the 6 s: the hit turned it aside less.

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
| asphalt, 0.9 | 7.4% | 1.0000 | 0.033 m/s | 0.65 mu F_n |
| ice, 0.08 | 85.9% | 1.0000 | 0.96 m/s | 0.97 mu F_n |

Coulomb's law holds on each cell: the friction force never passes mu F_n, and a foot that slides
on the ice does so at the limit. On asphalt the feet hold. Some slip remains there, from MuJoCo's
soft contacts and the feet rolling. The robot fell on the ice 0.88 m past the edge; on asphalt
all the way it walked 3.46 m in the same 7 s. In an avatar world, with the materials named
(`holon_test` HolonHumanoidTest.AG1SlipsOnTheIceItsWorldNames), it falls on the ice at 1.88 m
and walks 3.14 m without it.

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


### `cvc mujoco walk`: the G1's pose stream, for another engine

```bash
# serve it, as a relay would, to a viewer whose Hello is "unreal" (Ctrl-C ends it)
cvc mujoco walk deps/share/mujoco-menagerie/unitree_g1/scene.xml --listen 127.0.0.1:7465 --loop
# or record it, with MuJoCo's own pose of every body to check a reader against
cvc mujoco walk deps/share/mujoco-menagerie/unitree_g1/scene.xml --record g1_tour.cvcpose \
    --bodies g1_tour_bodies.csv --bodies-every 4
```

`walk` runs `g1_walker` on a script of velocity commands. It drives the walker as a room drives a
humanoid@1 avatar (`avatar_world::drive_humanoid`): each holon tick advances MuJoCo by the steps
that tick reaches, and a fall stands the G1 up again where it fell. Its pose goes out as a relay
sends a viewer's. The stream is a `pose_stream_encoder`'s snapshots every `--send-every` ticks
(default 2, so 60 a second at the default `--rate` of 120). Each snapshot carries the avatar's
feet (`walker_feet`) as its pose and the humanoid@1 joint block about 30 times a second. A
keyframe comes every 2 s, and the stream restarts whenever a viewer connects or leaves.

- `--script` takes either `tour`, the built-in 28 s script, or a file of lines `t vx vy wz`. Each
  line's command holds until the next line's time, and the last line's `t` ends the script. The
  tour stands, walks at 0.5 m/s, walks while turning, runs at 1 m/s, turns the other way, steps
  aside, then stops. `--seconds` cuts the run short, and `--loop` repeats the script.
- `--listen HOST:PORT` serves the stream on a WebSocket (`state_transport_ws`, so it needs
  `CVC_ENABLE_WS`), paced to the wall clock. It writes only to connections whose Hello carries
  the node id `--viewer` (default `unreal`). Each binary message is one transport `Frame`
  (`proto/state_transport.proto`) with its `pose_snapshot` set, exactly as a relay's WebSocket
  sends it.
- `--record FILE` writes a `.cvcpose` recording. Its layout:
  1. `CVCPOSE1`;
  2. a little-endian uint32 giving the length of a JSON header, then the header itself, e.g.
     `{"format":"cvcpose","version":1,"tick_hz":120,"pid":"g1","skeleton":"g1",...}`;
  3. the frames, each a little-endian uint32 length followed by one `Frame` holding a pose
     snapshot (`encode_pose_snapshot_frame`, `pose_snapshot.h`), in the order sent.

  Read it with `pose_stream_decoder`, after `decode_pose_snapshot_frame` on each frame.
- `--bodies FILE` writes a CSV with columns `tick,body,x,y,z,qw,qx,qy,qz`. Each row is MuJoCo's
  world pose of one of the G1's 30 bodies (`g1_body_name`), taken at a tick whose snapshot
  carries a joint block (or at every Nth such tick, with `--bodies-every N`). The block's
  kinematics (`g1_body_poses`), run on the stream's feet plus the block's pelvis, give the same
  poses to within the stream's quantization: 1 mm, 1/32767, and 2^-16 of each joint's range. A
  reader in another engine checks its decoder and skeleton against these rows.

The command prints `{"ticks", "tick_hz", "snapshots", "joint_blocks", "falls", "walked_m"}`.
CVC-DBG/unreal_simulator's `CvcPose` module reads this stream: live, from `--listen`, or from a
recording. Its G1 pawn poses the Menagerie's meshes from it.

## Not here yet

- **Trained Go2 policies.** The Go2 lab runs a hand-written stand-in (The Go2 lab, above). A trained
  checkpoint drops in through docs/LEGGED_POLICY.md's format. None has been run yet: the fixtures
  that test the converter are random networks.
- **Coupling the Go2 lab to a Jolt world.** A Go2 couples to a Jolt world both ways through
  `mujoco_world_contact` (Contact with the world, above), but the lab's `legged_robot` and its
  `legged:go2` plant do not put theirs in one yet.
- **Faces as they are.** A static surface is met as boxes: a rectangle's two halves exactly, any
  other triangle as the rectangle about it (twice its area), a face 0.3 m thick behind it, and
  only from its front. A mesh with many small faces near the robot can fill its slots (four
  faces to a slot; the nearest are met).
- **A peer robot that pushes back.** A client's stand-in for a peer robot is kinematic: it
  stands where the relay's robot was and does not give. Robots that glance off meet it as the
  relay's do (A client's G1 and a peer's G1, above), but two G1s that meet head on lock and push
  each other at the relay for the rest of the 6 s, and the client's robot, pushing a stand-in
  that holds, is turned aside half a second into the push (0.095 m from the relay's), stumbles
  free and walks on (1.8 m from the relay's at 6 s); a reconcile takes the relay's. Meeting it as
  it gives needs the peer's dynamics on the client: a stand-in stepped toward the relay's poses
  rather than posed at them.
- **Hard contacts.** MuJoCo's contact is soft (its time constant 0.02 s): it lasts tens of
  milliseconds, long enough for the robot's own servos to act in it, so a robot as a whole gives
  back less than its contacts' restitution.
- **The gym itself.** The binding gives a gym's `reset` / `step` and readouts. A scenario
  registry (push recovery first), observation and reward conventions, and C-PHAST as the
  planning baseline come with the lab.
- **Other platforms.** cvcpkg publishes `mujoco` for macOS, Windows, wasm and wasm-mt. CI builds
  and tests Linux x86_64, and runs the G1's gate under node for wasm and wasm-mt (In a browser:
  the G1 in WebAssembly, above); Windows x86_64 has been built and tested locally. macOS is not
  built yet.
- **A G1 that runs, or walks on ice.** The trained networks (Rough ground, Getting up, Arm swing,
  above) walk at up to 1 m/s on friction from 0.3; on ice (0.1) they need training of their own.
