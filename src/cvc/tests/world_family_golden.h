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

// libcvc's families, pinned (docs/roadmap/NAV_RUN_COLLECTIONS.md sections 6.1 and 6.2): each
// name's family id, its file's SHA-256 and three members' world ids (the first, the first of the
// validation convention's range, the last). Computed outside this build, with libcvc 4.0.15's
// pycvc. The seven WF1 moved in (city, dense800, lakes, open, shore, town, town800) are the files
// as the programs that made them keep them: each id is the one their split files name as
// `family`, and the members' ids are worlds those programs recorded runs on. The WF2 families
// (ground, mixed, relief, scale, sprawl, water) were made here, each checked on 32 members first
// (src/cvc/world/families/README.md).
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
      {"ground",
       "de36ae095ec53ea8135c88efcc5308fde35e8cfe8f782a3106884befb577b270",
       "c590436b111ddecb82a810cd5bc0da0bfe3348ec31496715d414ff2e1c473c24",
       {{1, "41dde37b1826bbb8e5df9304d0c9c67f79391ed09857c8912e10e0bc991bc055"},
        {100000, "665589e8e47086704c324c4b14fb68595917e46f32c23bb2c3f3154ddd978f77"},
        {999999, "66c02dfb79871a66c3b768ae5bbff4c8a8b0b1a1837b6213b5fe8417a47b0ebe"}}},
      {"lakes",
       "67f5a9bb3c55c3a5188bddd93c157e4681eae6687dc2158cc9c470b1b5cc5fe9",
       "0f7fbebb3a4fcdc2d8a14b5d5463886a568d49e2d6b2778f57948d1ea3b4dea1",
       {{1, "b9f69ec11a341f82e7b4ad7ac181cd0f87b7c8b9c4aecfddd992c7e19e9150b3"},
        {10000, "c7b637962deeaf4e9952395f5eafe5482f4a2a77baec52c5ac0beab19c622a50"},
        {99999, "accf883d2c661a2a757ebb73d32ec10dc0e5e583fad0fb3ebb1d76554bd482a7"}}},
      {"mixed",
       "e4ce7b5fbf36884217756bdb7d1210663c35e135f463d93e21a9884db45d4fa9",
       "3bda76e6be824875c2ec46c9045986b89cb5a53b7282fd8fb6cf2c8624db02e1",
       {{1, "6a35774e0d2ae4d9ba2bf04662cb8b694897c8e0520bee7fcffe4bbd5d6cd1ca"},
        {100000, "96b145ca11d3dbb3ba5bc82c02c3a7fddd309751f7f334e857191e30e3bcff4d"},
        {999999, "09a1d0ab0962baa82abbf3bdde45265f7227ac44545cfbc450e12a40030f366c"}}},
      {"open",
       "982f53fa0f99b5dd311781c6b965a2bdc0af334057738e609b3f643b35fb67e1",
       "fe08bfc1e033ec9fab16addea7bfe60d63a79ac3c495b8b05fae46509a93173e",
       {{1, "fd2315b292914a36bda01f95853e84c7ddadf87ef51ff9c1a98f98578ade6978"},
        {10000, "3dc83f5bec49975ee3875de31f8459114448869522e9998c5c0d4a492d47d062"},
        {99999, "5a33db124e48f0940096a97bf2894ba9418654a71522b95f7ba76e37b22ddf8e"}}},
      {"relief",
       "439b9860925c15181b3cab3e67327d9a1ac6bc41bd397b3d67d8f1d8bf9a3b2f",
       "3b3b7c2746355a613523dd8a113a5a33c8750bd8031414e856bd819830b9335b",
       {{1, "b797a82f3e421aaceaef3035f2be19e922fdfa1516bb8f7abdbafd029e12714e"},
        {100000, "d5502fba5bbcbe2452e0a9aa29654fe716bb68ef9e71b79205be75243219c355"},
        {999999, "f15c9b508157acd07eeec734a1fb98ad251746caae81bf2e7ce22a007cbbf0c0"}}},
      {"scale",
       "1b38051e2cb38b61367e3596dac52fcecb3033ccc729bd19172e1a6a399baa6d",
       "da7c16b34a26c4bef905c1746e8497977a9dd141c2c4d9c498b80d3472b73fbb",
       {{1, "54cd1022a60d99021a6730024ca39c86155d399d74f4ecab2c1ff0b3551b667f"},
        {100000, "a69b2782bc9f2d3289532ce7941e12dc7d4cf75a326aea88b24e55d477956966"},
        {999999, "b2e497c2bbef4b44c6a3c27b50d506510cfdd687f04caf73504df2c4d1dc2bf5"}}},
      {"shore",
       "915595cdd548f420755b4c44c22823e007ef08e9bca65c9508c03bde6c89ebe3",
       "ea3061611821ea84a6d36b385a51f0853a424950f267776c3d70587c6644476f",
       {{1, "5c0ae53fc4c0760b6e10f151ec5d6e600ac5635a7b9172c8ff3a454b13d15ef7"},
        {10000, "55923166e41c159ad4fbd2be9bc55a27dbbd3a2e4753977e6869a333b1828cd1"},
        {99999, "d7923ad30ecca840db1a2eaf08899f973e99c4f8731670558454cd3280a87285"}}},
      {"sprawl",
       "51cdb23f3a771d31feec73b0aa0f706fb662b545ba0ac8c63141bb7629e818af",
       "47e9cd3f223577f4778905d8e3c8096d3db89ed1ebd263772a1b5a8220018937",
       {{1, "508edb94ccb2e960ca7abc4a30884378945acab3cca31a957a47820f27c6deba"},
        {100000, "45c41a1a3d9eedecccb2468f1abeac2f3443069e6bf9bf7702db32fa572f9cc5"},
        {999999, "af69e3df52701e01031d481975d961ccf26862e46ae172f579f54d9226bb47f6"}}},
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
      {"water",
       "75dbbdfb87062ec1674fc1939670dbe9e6a3f6acd0be63dde37ec9a4c322a2da",
       "64f58c1e673ad999ba04b208273f99f16b0473d62e1c738a1d3dd8433a01e52a",
       {{1, "a77975daf3e9f9a61a005a50db1429ec3fbe8c17bb19891c4029bd3534595433"},
        {100000, "6b34eebd74ebcfa14f7a02774377bae6f196cb8e106665e5d03dfe3f52493f9e"},
        {999999, "8556fd79303dc3dc6466ded5df3ceab5db30499a33d40ca3fdc715a1f67ba82d"}}},
  };
}

} // namespace golden
} // namespace world
} // namespace cvc

#endif // __CVC_TESTS_WORLD_FAMILY_GOLDEN_H__
