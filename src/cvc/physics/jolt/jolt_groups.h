/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// collision_groups, the Jolt group filter behind world::set_collision_group (OW7i).
//
// Like cvc_material (see jolt_material.h), its key function lives in a file built
// with -fno-rtti on GCC/Clang, jolt_groups.cpp. JPH::GroupFilter's own key function
// is in libJolt, built without RTTI, so its typeinfo exists nowhere, and a vtable
// for collision_groups emitted with RTTI on would fail to link ("undefined
// reference to typeinfo for JPH::GroupFilter"). jolt_groups.cpp must not throw,
// catch or call anything inline that can throw.

#ifndef CVC_PHYSICS_JOLT_GROUPS_H
#define CVC_PHYSICS_JOLT_GROUPS_H

// clang-format off
#include <Jolt/Jolt.h> // first: every other Jolt header needs the configuration it sets
// clang-format on

#include <Jolt/Physics/Collision/GroupFilter.h>

namespace cvc {
namespace physics {
namespace detail {

// Two bodies in different groups, neither none, never meet; a body in a group meets
// those in none and in its own. Only a body in a group carries this filter, so a
// pair with one in none passes it (CollisionGroup::CanCollide asks whichever has a
// filter).
class collision_groups final : public JPH::GroupFilter {
public:
  ~collision_groups() override; // the key function: jolt_groups.cpp
  bool CanCollide(const JPH::CollisionGroup &a, const JPH::CollisionGroup &b) const override;
};

} // namespace detail
} // namespace physics
} // namespace cvc

#endif
