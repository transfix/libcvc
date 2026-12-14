/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::physics — the engine-agnostic rigid-body facade. This header holds the
// value types every other physics header uses.
//
// Units and frame: SI throughout (metres, kilograms, seconds, newtons), z up,
// gravity along -z. Positions are doubles: the world keeps a double-precision
// floating origin and hands the engine float offsets from it, which resolves
// about 0.25 mm across a 3 km city (world::origin, world::rebase).
//
// The physics headers include only the standard library, so a backend can be
// compiled without libcvc's other dependencies. No public header names an
// engine: which backends a build carries is a run-time question
// (available_backends(), backend.h).

#ifndef __CVC_PHYSICS_TYPES_H__
#define __CVC_PHYSICS_TYPES_H__

#include <cstdint>
#include <string>

namespace cvc {
namespace physics {

// A point, direction or vector quantity in world space.
struct vec3 {
  double x = 0.0, y = 0.0, z = 0.0;
};

// The vec3 arithmetic gives the same bits in every translation unit, whatever its -ffp-contract or
// /fp. A compiler may fuse a product and the sum it feeds into one fused multiply-add (an FMA),
// which rounds once where the source rounds twice: clang by default, within one expression
// (-ffp-contract=on), where the target has an FMA (aarch64; x86-64 with -mfma); gcc across
// statements (-ffp-contract=fast, its C++ default); MSVC under /fp:contract and /fp:fast. libcvc's
// deterministic sources are built without contraction (src/cvc/CMakeLists.txt), and the
// cross-platform goldens are their results. These functions are inline, so each caller's TU
// compiles its own copy with its own flags, and in a shared Debug build on macOS dyld binds
// libcvc's own calls to the first copy it loads, which can be a test executable's (libcvc#1606).
// So every product here is rounded before anything is added to it:
// - gcc and clang on aarch64 and x86-64: detail::rounded()'s empty asm takes the product, and no
//   add can be fused with a value the optimizer cannot see (glibc's math_opt_barrier is the same
//   asm). It emits no instruction and stays inline. The pragmas are not enough: clang disregards
//   `#pragma clang fp contract(off)` and `#pragma STDC FP_CONTRACT OFF` under -ffp-contract=fast,
//   and gcc ignores both. Named temporaries stop only -ffp-contract=on. gcc's
//   __builtin_assoc_barrier works, but clang has no such builtin.
// - MSVC: #pragma fp_contract(off), for these functions only (float_control push/pop). Under
//   /fp:precise and /fp:strict (libcvc's default) it never contracts.
// - Other targets get no barrier. wasm32 has no scalar FMA; a target with one (32-bit Arm,
//   RISC-V, POWER) needs its register constraint added to rounded().
// cvc/algo/rounded.h is the same barrier for the headers that may include cvc::algo (cvc::ocean's
// and height_field's grid helpers); the physics headers include only the standard library, so this
// copy stays. Change the two together.
// Checked in the generated code (clang 20 and 22 for arm64 macOS) and in results over random inputs
// on an x86-64 with FMA (gcc 16, clang 20, MSVC 19.44, clang-cl 22): out of line at -O0, inlined at
// -O2, and a caller's p + v * s, under every contraction mode.
namespace detail {
inline double rounded(double x) {
#if (defined(__GNUC__) || defined(__clang__)) && defined(__aarch64__)
  __asm__("" : "+w"(x));
#elif (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
  __asm__("" : "+x"(x));
#endif
  return x;
}
} // namespace detail

#if defined(_MSC_VER) && !defined(__clang__)
#pragma float_control(push)
#pragma fp_contract(off)
#endif

inline vec3 operator+(const vec3 &a, const vec3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline vec3 operator-(const vec3 &a, const vec3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline vec3 operator*(const vec3 &a, double s) {
  return {detail::rounded(a.x * s), detail::rounded(a.y * s), detail::rounded(a.z * s)};
}
inline vec3 operator*(double s, const vec3 &a) { return a * s; }
inline double dot(const vec3 &a, const vec3 &b) {
  return detail::rounded(a.x * b.x) + detail::rounded(a.y * b.y) + detail::rounded(a.z * b.z);
}

#if defined(_MSC_VER) && !defined(__clang__)
#pragma float_control(pop)
#endif

// A rotation as a unit quaternion.
struct quat {
  double w = 1.0, x = 0.0, y = 0.0, z = 0.0;
};

// How a body moves.
enum class motion_type : std::uint8_t {
  static_,   // never moves: terrain, buildings
  kinematic, // moved by the application: at its velocities, or to each pose move_kinematic gives
             // and then held still at the last one; pushes dynamic bodies, never pushed back
  dynamic,   // integrated by the solver
};

// A body handle. Generation-checked: a handle to a removed body stays invalid
// even after its slot is reused, so a stale handle is refused, never aliased.
struct body_id {
  std::uint32_t value = 0xffffffffu;
  bool valid() const { return value != 0xffffffffu; }
  friend bool operator==(body_id a, body_id b) { return a.value == b.value; }
  friend bool operator!=(body_id a, body_id b) { return a.value != b.value; }
  friend bool operator<(body_id a, body_id b) { return a.value < b.value; }
};

// Index into a world's material table (world::add_material). Material 0 always
// exists; see world.h.
using material_id = std::uint16_t;

// A surface material. One material per body, per triangle of a mesh, or per cell
// of a height field. The engine's contact friction is these values combined
// (world_config::friction); the tire model (the vehicle) reads the same table, so
// every plant sees the μ that cvc::nav's friction field holds.
struct material {
  std::string name;
  float friction = 1.0f;           // Coulomb μ; Jolt uses one value for static and dynamic
  float restitution = 0.0f;        // 0 = no bounce, 1 = elastic
  float rolling_resistance = 0.0f; // C_rr, for the vehicle and the energy ledger
  int nav_material = -1;           // the cvc::nav material id this surface carries; -1 = none
  // The friction soaked (surface_class::mu_wet, which add_world_geometry carries): what a wading
  // tire finds under water (vehicle.h), below `friction` for soaked ground, above it for the bed
  // under a water class (whose `friction` stands for the water). 0: not known, the tire keeps
  // `friction`. apply_wetness moves `friction` toward it with the rain (down only) and leaves it
  // alone.
  float wet_friction = 0.0f;
};

} // namespace physics
} // namespace cvc

#endif // __CVC_PHYSICS_TYPES_H__
