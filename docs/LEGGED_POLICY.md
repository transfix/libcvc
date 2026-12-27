# Legged-robot policies in libcvc (`cvc-legged-policy/1`)

libcvc runs a trained locomotion policy with its own small evaluator
(`cvc::physics::legged_policy_controller`, `cvc/physics/legged_policy.h`), so it needs neither
torch nor onnxruntime. A checkpoint is converted once into one JSON file holding the network's
weights and the conventions the policy was trained with. The Go2 lab (docs/MUJOCO.md, "The Go2
lab") then runs it on the Go2 in MuJoCo in place of the stand-in trot:

```bash
python tools/legged_policies/convert_policy.py exported/policy.pt --preset go2-isaaclab-flat \
    --name "go2 flat, run 2026-12-30" -o go2_flat.json
python examples/legged/go2_lab.py --policy go2_flat.json walk --command 0.5 0 0
```

```cpp
auto policy = std::make_shared<cvc::physics::legged_policy_controller>(
    cvc::physics::read_legged_policy("go2_flat.json"));
cvc::physics::legged_robot_options o;
o.model = menagerie + "/unitree_go2/scene.xml";
o.controller = policy;
cvc::physics::legged_robot go2(o);
```

## What a checkpoint needs to come with

A network alone is not enough to run a policy. These are the conventions it was trained with; a
policy run with any of them wrong falls over or walks badly. The converter's presets
(`--list-presets`) fill them in for the two public setups. A policy trained another way needs its
own spec (`--spec`), and for any policy the list is what to ask its authors for:

| | What | Why it matters |
|---|---|---|
| 1 | **The files.** The exported policy: rsl_rl's `exported/policy.pt` (TorchScript) or `policy.onnx`. A training checkpoint (`model_<iter>.pt`) also works, with its activation named. | The weights, the normalizer, the recurrent memory |
| 2 | **The observation:** its terms in order, each term's scale and clip, the clip on the whole | The network's inputs must mean what they meant in training |
| 3 | **The frame of each velocity term:** body frame (legged_gym, IsaacLab) or heading frame | `base_lin_vel` and `base_ang_vel` are body-frame here |
| 4 | **The joint order** of the observation and the action | legged_gym orders the Go2's joints leg by leg (FL hip, thigh, calf, FR ...); IsaacLab orders them part by part (all hips, then all thighs, then all calves) |
| 5 | **The default pose** (the offsets of `joint_pos_rel` and of the action) | Targets are default + scale × action |
| 6 | **The action:** position targets or torques; the scale; the clip | |
| 7 | **The PD gains** (kp, kd) the joints had, and the motor model (DC motor saturation, delays) | A policy trained on kp 20 does not walk on kp 100 |
| 8 | **The control period and the physics step** (dt × decimation) | 0.005 × 4 = 0.02 s in both public setups |
| 9 | **The command ranges** it was trained on (vx, vy, yaw rate) | Commands are clipped to them |
| 10 | **The robot model** it was trained on (URDF or MJCF; masses, armature, joint damping and friction) | The Menagerie's Go2 is libcvc's; a gap between the two is sim-to-sim error |
| 11 | **Terrain observations:** the height scan's grid (size, resolution, ordering), its offset and clip, and what a ray that misses reads | Rough-terrain policies only |
| 12 | **Recurrence:** whether the policy has a memory (LSTM, GRU), and whether it is reset at episode start | |
| 13 | **Anything else in the observation:** a gait clock or phase, a base height, foot contacts, history stacks | Not in the format yet: say so and it gets a term |

## The two presets for the Go2

Both are from the public training code. Check them against the training run before trusting a
policy to them.

**`go2-legged_gym`** (unitree_rl_gym, `legged_gym/envs/go2/go2_config.py` on `LeggedRobotCfg`):
48 inputs: `base_lin_vel` × 2, `base_ang_vel` × 0.25, `projected_gravity`, `command` × (2, 2, 0.25),
`joint_pos_rel`, `joint_vel` × 0.05, `last_action`; everything clipped to ±100. The joints leg by
leg. Default pose: hips ±0.1 (left +), thighs 0.8 front and 1.0 rear, calves −1.5. Position
targets with scale 0.25, actions clipped to ±100. kp 20, kd 0.5. dt 0.005 × decimation 4. Commands
±1 m/s, ±1 m/s, ±1 rad/s.

**`go2-isaaclab-flat`** (IsaacLab `Isaac-Velocity-Flat-Unitree-Go2-v0`, rsl_rl): 48 inputs, the
same terms unscaled: `base_lin_vel`, `base_ang_vel`, `projected_gravity`, `command`,
`joint_pos_rel`, `joint_vel` (IsaacLab's `joint_vel_rel`, the same with a zero default
velocity), `last_action`. The joints part by part. The same default pose. Position targets with
scale 0.25, unclipped. kp 25, kd 0.5 (IsaacLab's `UNITREE_GO2_CFG`, a DC motor model with
saturation 23.5 N m; libcvc's servo clamps at the Menagerie's force ranges). dt 0.005 ×
decimation 4.

**`go2-isaaclab-rough`**: the flat preset plus `height_scan`: a grid 1.6 m long and 1.0 m wide at
0.1 m (17 × 11 = 187 rays, x fastest), aligned with the heading, each the base's height above the
ground under the ray less 0.5, clipped to ±1. 235 inputs. Check this one in particular: whether
the ray caster's offset (0, 0, 20) enters its reading depends on the IsaacLab version.

## The format

One JSON object. Every array of numbers is either a JSON list or, for the weights, base64 of
little-endian float32 or float64:
`{"dtype": "float32", "shape": [32, 48], "base64": "..."}`. The converter writes weights as
float32, as they were trained. The evaluator sums in float64, so it matches torch's float32 to
about 1e-7 (`LeggedPolicy.MatchesTorch`).

```json
{
 "format": "cvc-legged-policy/1",
 "name": "go2 flat, run 2026-12-30",
 "robot": "go2",
 "source": "policy.pt",
 "joints": ["FL_hip_joint", "FR_hip_joint", "..."],
 "default_pose": [0.1, -0.1, "..."],
 "action": {"type": "position", "scale": [0.25], "clip": 100.0},
 "servo": {"kp": [25.0], "kd": [0.5], "armature": [], "damping": [0.0], "frictionloss": [],
           "clamp_targets": false},
 "control_period": 0.02,
 "physics_step": 0.005,
 "commands": {"min": [-1, -1, -1], "max": [1, 1, 1]},
 "observation": {"clip": 100.0, "terms": [
   {"name": "base_lin_vel", "scale": [2.0]},
   {"name": "height_scan", "size_x": 1.6, "size_y": 1.0, "resolution": 0.1, "offset": 0.5, "clip": 1.0}
 ]},
 "network": {"inputs": 48, "outputs": 12,
   "normalizer": {"mean": {"...": "..."}, "denominator": {"...": "..."}},
   "layers": [
     {"type": "lstm", "in": 48, "hidden": 16, "layers": 2,
      "weight_ih": ["..."], "weight_hh": ["..."], "bias_ih": ["..."], "bias_hh": ["..."]},
     {"type": "linear", "in": 16, "out": 32, "weight": {"...": "..."}, "bias": {"...": "..."}},
     {"type": "elu", "alpha": 1.0},
     {"type": "linear", "in": 32, "out": 12, "weight": {"...": "..."}, "bias": {"...": "..."}}
   ]}
}
```

- **`joints`** are the MJCF's joint names, in the policy's order; the robot's actuators are found
  through them. **`default_pose`**, and any per-joint list (`scale`, `kp`, `kd`, ...), has one
  entry per joint, or one for all.
- **`action`**: `position` targets are `default_pose + scale × a`, `torque` commands are
  `scale × a`, where a is the network's output clipped to ±`clip`. The clipped a is the next
  observation's `last_action`.
- **`servo`**: the PD gains the robot is built with, and optionally the joints' armature, damping
  and dry friction as the training model had them (empty: the MJCF's). The presets set the damping
  to 0: legged_gym's and IsaacLab's Go2s train with none, and Unitree's URDF gives none, where the
  Menagerie's MJCF has 2 N m s/rad. `clamp_targets` holds targets to the joints' ranges.
- **`observation.terms`**, in order. Each takes an optional `scale` (one, or one per element) and
  `clip`, applied in that order; then `observation.clip` applies to the whole.

  | Term | Size | What |
  |---|---|---|
  | `base_lin_vel` | 3 | the base's velocity in its own frame (m/s) |
  | `base_ang_vel` | 3 | its angular velocity in its own frame (rad/s) |
  | `projected_gravity` | 3 | the unit gravity vector in the base's frame ((0, 0, −1) upright) |
  | `command` | 3 | vx, vy (m/s), yaw rate (rad/s), clipped to `commands` |
  | `joint_pos_rel` | n | joint angles less `default_pose` |
  | `joint_pos` | n | joint angles |
  | `joint_vel` | n | joint speeds |
  | `last_action` | n | the last clipped action (0 at the start) |
  | `gait_phase` | 2 | sin and cos of 2π t / `period` |
  | `base_height` | 1 | the base over the ground under it (m) |
  | `height_scan` | nx × ny | the grid above, `size_x`, `size_y`, `resolution`, `offset` |

- **`network`**: `inputs` must equal the terms' sizes summed and `outputs` the joint count. The
  optional `normalizer` maps x to (x − mean) / denominator first; for rsl_rl's
  `EmpiricalNormalization` the converter writes denominator = std + eps (eps 0.01). Then the
  layers in order:
  - `linear`: `weight` [out, in] row-major (torch's layout), optional `bias` [out].
  - Activations: `elu` (`alpha`), `relu`, `leaky_relu` (`alpha`), `selu`, `tanh`, `sigmoid`,
    `softplus` (`alpha` = torch's beta, threshold 20), `identity`, and `clip` (`lo`, `hi`).
  - `lstm` and `gru`: torch's layouts and gate orders (LSTM i, f, g, o; GRU r, z, n with the reset
    gate applied after the hidden layer's product, torch's `linear_before_reset`). One weight
    matrix of each kind per stacked layer. Their memory starts at zero and is carried from one
    control period to the next. `reset()` (a robot's `reset`) zeroes it.

`parse_legged_policy` refuses, with what is wrong, a file of another format, an unknown term or
layer, per-joint lists of the wrong length, layers whose sizes do not chain, or a network whose
inputs or outputs do not fit the spec (`LeggedPolicy.RefusesFilesThatDoNotFit`).

## The converter

`tools/legged_policies/convert_policy.py` needs Python 3 and numpy only:

- **TorchScript** (`policy.pt` from rsl_rl's `export_policy_as_jit`, or a scripted
  `nn.Sequential`): the actor, its `normalizer` (`EmpiricalNormalization`'s `_mean`, `_std`,
  `eps`) and its `rnn` (LSTM or GRU). Activation parameters live in TorchScript's code, not its
  data: ELU's alpha is taken as 1 and LeakyReLU's slope as 0.01, torch's defaults (`--alpha` for
  others).
- **ONNX** (`policy.onnx` from `export_policy_as_onnx`): the path from the first input to the
  first output, through Gemm or MatMul + Add, the activations, Sub / Div (or Mul) normalization
  folded from constants, and LSTM / GRU nodes, whose gate order it converts (ONNX's i, o, f, c and
  z, r, h to torch's). The recurrent state inputs (`h_in`, `c_in`) are left to the evaluator.
- **An rsl_rl checkpoint** (`model_<iter>.pt`): `actor.<i>.weight`/`bias` in index order, the
  memory `memory_a.rnn.*`, the normalizer `obs_norm_state_dict` (or `*normalizer._mean` in the
  state dict). The activation from `--activation` (default `elu`).

Pickled files are read with a restricted unpickler that maps tensor storage and plain containers
and refuses every other class, so a checkpoint cannot run code when it is read.

The converter checks the spec against the network (inputs, outputs) and refuses a mismatch with
the sizes, which catches a wrong preset. `tools/legged_policies/test_convert_policy.py` checks it
against torch with fixtures (`src/cvc/tests/data/legged_policies`) that
`tools/legged_policies/make_fixtures.py` writes with torch: an MLP with a normalizer, a 2-layer
LSTM and a GRU, each exported as TorchScript, ONNX and (MLP, LSTM) a training checkpoint. Every
file converts to the same network, and that network gives torch's actions to 1e-7.
