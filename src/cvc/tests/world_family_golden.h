/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#ifndef __CVC_TESTS_WORLD_FAMILY_GOLDEN_H__
#define __CVC_TESTS_WORLD_FAMILY_GOLDEN_H__

// libcvc's families, pinned (docs/roadmap/NAV_RUN_COLLECTIONS.md section 6.1, WF1): each name's
// family id, its file's SHA-256 and three members' world ids (the first, the first of the
// validation convention's range, the last). Computed outside this build, with libcvc 4.0.15's
// pycvc over the files as the programs that made them keep them: each id is the one their split
// files name as `family`, and the members' ids are the worlds those programs recorded runs on.
//
// A name never changes family. A changed family is a new name and a new entry here, never an edit
// of one; an entry that stops matching means a family's worlds moved under its name.
// world_family_test checks every entry natively, world_identity_golden_test natively and in wasm.

#include <cstdint>
#include <utility>
#include <vector>

namespace cvc {
namespace world {
namespace golden {

struct golden_family {
  const char *name;
  const char *id;          // world_family::id()
  const char *file_sha256; // the SHA-256 of world_family_text(name)
  std::vector<std::pair<std::uint64_t, const char *>> members; // index -> world id
};

inline std::vector<golden_family> families() {
  return {
      {"city",
       "6a839d32dde1bab216057fa4556a455fbb18a7447a60dd968e729817fa7c129a",
       "5428b341ad85361a7faad1fc3e2a7638d6831fe4eb3dbeefd94af1322c89c143",
       {{1, "2feb0119db93743d4c6a002101db6584a3f447323b222fdff46288e56357e5e1"},
        {10000, "1c5c8c0072c26f530d67831b4213d5d69c17f02936c081be8de4464c82e29923"},
        {99999, "4cf5b3a3c58074fdd69df0df0f5acc53fb948e73850cb9b6ed444ccfd2270eaa"}}},
      {"dense800",
       "b85f6be198ec45d1810940fa8024cb5be7237afb4d4564cc9c785345cfd52adb",
       "cdeea24103c9f0c6b9991539bbbc3b6df61274ddfeb9fc2b4e8d8e60347236af",
       {{1, "f0890b3ba27647311e27e004e814de83581f898fde1df82ae933d3d0b3c4bfc2"},
        {100000, "4204bdd3496c832302e1630738bc3b7dd17e4a082aa162a118b50ba4cc610e9e"},
        {199999, "d3a5222e00f16ffebba173103af656ab036b7912e9937ac693f512df3c6fd226"}}},
      {"lakes",
       "67f5a9bb3c55c3a5188bddd93c157e4681eae6687dc2158cc9c470b1b5cc5fe9",
       "0f7fbebb3a4fcdc2d8a14b5d5463886a568d49e2d6b2778f57948d1ea3b4dea1",
       {{1, "b9f69ec11a341f82e7b4ad7ac181cd0f87b7c8b9c4aecfddd992c7e19e9150b3"},
        {10000, "c7b637962deeaf4e9952395f5eafe5482f4a2a77baec52c5ac0beab19c622a50"},
        {99999, "accf883d2c661a2a757ebb73d32ec10dc0e5e583fad0fb3ebb1d76554bd482a7"}}},
      {"open",
       "982f53fa0f99b5dd311781c6b965a2bdc0af334057738e609b3f643b35fb67e1",
       "fe08bfc1e033ec9fab16addea7bfe60d63a79ac3c495b8b05fae46509a93173e",
       {{1, "fd2315b292914a36bda01f95853e84c7ddadf87ef51ff9c1a98f98578ade6978"},
        {10000, "3dc83f5bec49975ee3875de31f8459114448869522e9998c5c0d4a492d47d062"},
        {99999, "5a33db124e48f0940096a97bf2894ba9418654a71522b95f7ba76e37b22ddf8e"}}},
      {"shore",
       "915595cdd548f420755b4c44c22823e007ef08e9bca65c9508c03bde6c89ebe3",
       "ea3061611821ea84a6d36b385a51f0853a424950f267776c3d70587c6644476f",
       {{1, "5c0ae53fc4c0760b6e10f151ec5d6e600ac5635a7b9172c8ff3a454b13d15ef7"},
        {10000, "55923166e41c159ad4fbd2be9bc55a27dbbd3a2e4753977e6869a333b1828cd1"},
        {99999, "d7923ad30ecca840db1a2eaf08899f973e99c4f8731670558454cd3280a87285"}}},
      {"town",
       "49b137652a68cbf7d07ad1b714625fd3800c2f0066838176a330969f72d1163f",
       "e49a8050645b7df32f675cc9c3bf3971a6f1b7b02f90e8b956448f9af4f14224",
       {{1, "b9aa2b45ebccd98fd8eaee113f5b2222cee9cee73dc399f38fa90b575d64868e"},
        {10000, "3b6aa1410962013f1bdf761f5977a8a499403861a88c1dad1e7530e3d057633d"},
        {99999, "1c6acd7ed49d537da273495193ce2b743d7befd886808709726c0dc873bb0be1"}}},
      {"town800",
       "c1a8289ff6db9f0b588c92c9c042ab942df78ecffdb5768d0280634d0b8c4be1",
       "80f3ba7ab9bcff310af220af29341796bc615db5afbc3501a3ef0f01ca83a88d",
       {{1, "1dd918d67cd4013b5b2c1e7ca81845e20869846af531022f56c4387e0b92de12"},
        {100000, "2634e976b595980378921cf264ca2f75d66f12a1ac88b1269800915cc82e8fbf"},
        {199999, "356675bcfaa40e4b77292f871f107266afdc42ffdcf90de2fa99bb85d6416b9b"}}},
  };
}

} // namespace golden
} // namespace world
} // namespace cvc

#endif // __CVC_TESTS_WORLD_FAMILY_GOLDEN_H__
