/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Built with -fno-rtti on GCC/Clang (see jolt_groups.h): no throw, no catch,
// nothing that can throw.

#include "jolt_groups.h"

#include <Jolt/Physics/Collision/CollisionGroup.h>

namespace cvc {
namespace physics {
namespace detail {

collision_groups::~collision_groups() = default;

bool collision_groups::CanCollide(const JPH::CollisionGroup &a,
                                  const JPH::CollisionGroup &b) const {
  const JPH::CollisionGroup::GroupID ga = a.GetGroupID(), gb = b.GetGroupID();
  return ga == JPH::CollisionGroup::cInvalidGroup || gb == JPH::CollisionGroup::cInvalidGroup ||
         ga == gb;
}

} // namespace detail
} // namespace physics
} // namespace cvc
