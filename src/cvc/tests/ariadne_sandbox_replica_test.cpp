/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17b: a sandboxed application's state across its sandbox
// process's pipe. Against a real ari-sandbox-test (its hooks write its replica, send frames of the
// test's making, and dump what it holds):
//   - writes under the mount cross both ways;
//   - each is refused and counted: a write outside the mount, one through a link to outside, one to
//     a shell-owned key, a delegation, an unlisted type_name, an oversize frame, an oversize value,
//     a write past the memory cap; a refused write outside the mount gets no value back, one
//     under it gets the key's value;
//   - SH17d: a checked buffer (a mesh, a picture) is decoded in the shell and counted in the
//     mount's data; a forged header, an index out of range, normals not one per vertex and a
//     buffer that is not inline are refused by name; buffers count against the memory cap;
//   - a far-future HLC is restamped;
//   - a write through a granted read-write hole lands, one through a read-only hole does not; a
//     hole's target change reaches the child;
//   - 5.4 a link inside the mount is made in the child: a read there sees through it, a write
//     through it lands where it would in process, and the link itself never comes back; a link
//     the shell clears, changes or plants again follows by the next pump, and a refused reset's
//     answer lands no node's own value on its target; a link the child makes of its own reaches
//     nothing of the shell's, a write below a link that writes through is refused, and a links
//     message of the child's stops it;
//   - through the shell (a Runtime): the backlog limit stops the application; a reopened mount's
//     state arrives, with no key from outside the mount; a click's write is in the shell's copy by
//     the next frame (N+2 allowed, and recorded); the terminal hosts (FTXUI, tvision) draw what the
//     process wrote;
//   - the bench point sh17.roundtrip (CVC_SH17_BENCH=1): a call's round trip and a click's trivial
//     write, each at p50 and p99.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/app_icons.h>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/media_feed.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/mount_write_gate.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_players.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/ariadne/scene_world.h> // kPhysicsInputs, kSceneWorldInputs
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/ariadne/world_spawns.h>   // kSpawnInputs
#include <cvc/ariadne/world_vehicles.h> // kVehicleInputs, kEntityInputs
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/core/process.h>
#include <cvc/geometry/geometry.h>
#include <cvc/image/image.h>
#include <cvc/image/image_encode.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_hybrid_time.h>
#include <cvc/state/state_transport_pipe.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/volume.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

std::filesystem::path test_binary() {
  std::filesystem::path p = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

ca::SandboxOptions test_options() {
  ca::SandboxOptions o;
  o.binary = test_binary();
  return o;
}

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

std::string val(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

se::value_t dict(std::vector<std::pair<std::string, se::value_t>> f) {
  return se::make_dict(std::move(f));
}

// Every key the child's app tree holds, and its value (test.dump).
std::optional<std::map<std::string, std::string>> child_tree(ca::SandboxProcess &p) {
  const std::optional<se::value_t> r = p.request(dict({{"k", se::value_t("test.dump")}}), 30.0);
  if (!r)
    return std::nullopt;
  std::map<std::string, std::string> out;
  const se::value_t rows = ca::sandbox_field(*r, "rows");
  if (const auto *l = std::get_if<se::list_ptr>(&rows.v); l && *l)
    for (const se::value_t &row : **l)
      if (const auto *pair = std::get_if<se::list_ptr>(&row.v);
          pair && *pair && (*pair)->size() == 2)
        out[std::get<std::string>((**pair)[0].v)] = std::get<std::string>((**pair)[1].v);
  return out;
}

bool child_write(ca::SandboxProcess &p, const std::string &path, const std::string &value) {
  return p.send(dict({{"k", se::value_t("test.write")},
                      {"path", se::value_t(path)},
                      {"value", se::value_t(value)}}));
}

// Has the child send frame `f` as its own (its length `length` when given).
bool child_sends(ca::SandboxProcess &p, const cvc::state_pipe_frame &f, long long length = -1) {
  std::vector<std::pair<std::string, se::value_t>> fields = {
      {"k", se::value_t("test.send")}, {"body", se::make_bytes(cvc::encode_state_pipe_frame(f))}};
  if (length >= 0)
    fields.emplace_back("length", se::value_t(static_cast<std::int64_t>(length)));
  return p.send(dict(std::move(fields)));
}

// ── Against the replica directly: a launcher, a process and the shell's side of its state ──

struct Replicated : ::testing::Test {
  cvc::app app;
  std::unique_ptr<ca::SandboxLauncher> launcher;
  std::shared_ptr<ca::SandboxProcess> p;
  std::unique_ptr<ca::SandboxReplica> r;
  const std::string root = "apps.x";
  std::uint64_t seq = 1000;

  void SetUp() override {
    launcher = std::make_unique<ca::SandboxLauncher>(test_options());
    p = launcher->start("x");
    ASSERT_TRUE(p);
    ASSERT_TRUE(p->wait(ca::SandboxState::running, 60.0)) << p->reason();
  }
  void TearDown() override {
    r.reset();
    p.reset();
    launcher.reset();
  }
  cvc::state &tree() { return cvc::state::instance(app); }
  void open() {
    r = std::make_unique<ca::SandboxReplica>(app, p, root);
    ASSERT_TRUE(r->open());
    step();
  }
  // A frame's worth: the child's writes applied, the shell's sent.
  void step() {
    r->apply();
    r->pump();
  }
  template <class Pred> bool until(Pred pred, int ms = 30000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
      step();
      if (pred())
        return true;
      std::this_thread::sleep_for(2ms);
    }
    step();
    return pred();
  }
  std::string child(const std::string &path) {
    const auto t = child_tree(*p);
    if (!t)
      return "<no answer>";
    const auto it = t->find(path);
    return it == t->end() ? std::string("<none>") : it->second;
  }
  // What a program's read of `path` sees in the child, through links (test.read).
  std::string child_read(const std::string &path) {
    const std::optional<se::value_t> got =
        p->request(dict({{"k", se::value_t("test.read")}, {"path", se::value_t(path)}}), 30.0);
    if (!got)
      return "<no answer>";
    const se::value_t v = ca::sandbox_field(*got, "value");
    const auto *s = std::get_if<std::string>(&v.v);
    return s ? *s : std::string("<none>");
  }
  // Has the child make a link of its own in its replica (test.link).
  bool child_link(const std::string &path, const std::string &target, bool writable) {
    return p->send(dict({{"k", se::value_t("test.link")},
                         {"path", se::value_t(path)},
                         {"target", se::value_t(target)},
                         {"writable", se::value_t(writable)}}));
  }
  // A transparent link planted in the shell's tree, as wire_holes plants a nested load:'s hole.
  cvc::state &plant(const std::string &path, const std::string &target, bool writable) {
    cvc::state &n = tree()(path);
    n.linkTo(target, cvc::state::link_mode::transparent);
    n.setLinkWritable(writable);
    return n;
  }
  // A mutation as the child would send it, under its own node id.
  cvc::state_pipe_frame from_child(const std::string &path, const std::string &value,
                                   cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    cvc::state_pipe_frame f;
    f.kind = 2;
    f.mutation.cluster_id = ca::kSandboxCluster;
    f.mutation.origin_node_id = p->node_id();
    f.mutation.sequence = ++seq;
    f.mutation.path = path;
    f.mutation.op = op;
    f.mutation.string_value = value;
    return f;
  }
  std::uint64_t refused(const std::string &why) {
    const ca::SandboxReplicaStats s = r->stats();
    const auto it = s.refused_by.find(why);
    return it == s.refused_by.end() ? 0 : it->second;
  }
  std::string refusals() {
    std::string out;
    for (const auto &[why, n] : r->stats().refused_by)
      out += "\n  " + why + ": " + std::to_string(n);
    return out;
  }
};

} // namespace

TEST_F(Replicated, WritesUnderTheMountCrossBothWays) {
  tree()("apps.x.before").value("at open");
  open();
  EXPECT_EQ(child("apps.x.before"), "at open") << "the snapshot at open";
  tree()("apps.x.live").value("from the shell");
  step();
  ASSERT_TRUE(until([&] { return child("apps.x.live") == "from the shell"; }));
  ASSERT_TRUE(child_write(*p, "apps.x.reply", "from the child"));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.reply") == "from the child"; }));
  EXPECT_EQ(r->stats().applied, 1u);
  EXPECT_EQ(r->stats().refused, 0u) << refusals();
}

TEST_F(Replicated, AWriteOutsideTheMountIsRefusedAndGetsNoValueBack) {
  tree()("secret.key").value("s3cret");
  open();
  ASSERT_TRUE(child_sends(*p, from_child("secret.key", "pwned")));
  ASSERT_TRUE(until([&] { return refused("a write outside its mount") == 1; })) << refusals();
  EXPECT_EQ(val(app, "secret.key"), "s3cret");
  EXPECT_EQ(r->stats().answered, 0u) << "nothing comes back for a key outside the mount";
  const auto t = child_tree(*p);
  ASSERT_TRUE(t);
  for (const auto &[path, value] : *t)
    EXPECT_FALSE(contains(value, "s3cret")) << path;
  EXPECT_FALSE(t->count("secret.key"));
}

TEST_F(Replicated, AWriteThroughALinkToOutsideIsRefused) {
  tree()("secret.key").value("s3cret");
  cvc::state &door = tree()("apps.x.door");
  door.linkTo("secret.key", cvc::state::link_mode::transparent);
  door.setLinkWritable(true);
  open();
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.door", "pwned")));
  ASSERT_TRUE(until([&] { return r->stats().refused == 1; })) << refusals();
  EXPECT_EQ(refused("a write through a link to outside its mount (apps.x.door -> secret.key)"), 1u)
      << refusals();
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.door.below", "pwned")));
  ASSERT_TRUE(until([&] { return refused("a write below a link (apps.x.door)") == 1; }))
      << refusals();
  EXPECT_EQ(val(app, "secret.key"), "s3cret");
  const auto t = child_tree(*p);
  ASSERT_TRUE(t);
  for (const auto &[path, value] : *t)
    EXPECT_FALSE(contains(value, "s3cret")) << path << ": the link is never followed for it";
}

// A shell-owned key is refused, and the child's replica gets the shell's value back.
TEST_F(Replicated, AShellOwnedKeyIsRefusedAndAnsweredWithItsValue) {
  tree()("apps.x.args").value("a b");
  tree()("apps.x.tree.main.visible").value("1");
  open();
  ASSERT_EQ(child("apps.x.args"), "a b");
  ASSERT_TRUE(child_write(*p, "apps.x.args", "evil"));
  ASSERT_TRUE(until([&] { return refused("a key the shell owns (args)") == 1; })) << refusals();
  ASSERT_TRUE(until([&] { return child("apps.x.args") == "a b"; })) << "answered: no drift";
  EXPECT_EQ(val(app, "apps.x.args"), "a b");
  EXPECT_GE(r->stats().answered, 1u);
  for (const char *key : {"apps.x.tree.main.visible", "apps.x.ariadne.focus", "apps.x.argv"})
    ASSERT_TRUE(child_sends(*p, from_child(key, "0")));
  ASSERT_TRUE(until([&] { return r->stats().refused == 4; })) << refusals();
  EXPECT_EQ(refused("a key the shell owns (tree)"), 1u) << refusals();
  EXPECT_EQ(refused("a key the shell owns (ariadne)"), 1u) << refusals();
  EXPECT_EQ(refused("a key the shell owns (argv)"), 1u) << refusals();
  EXPECT_EQ(val(app, "apps.x.tree.main.visible"), "1");
  // The world's keys, while a world runs; the camera is both sides'.
  r->set_world_running(true);
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.physics.gravity", "0")));
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.viewers.main.camera.position", "1 2 3")));
  ASSERT_TRUE(until([&] { return refused("a key its world owns (physics)") == 1; })) << refusals();
  ASSERT_TRUE(until([&] { return val(app, "apps.x.viewers.main.camera.position") == "1 2 3"; }));
  // ... but for its inputs (SH17d-8b): a fleet's rally point is the document's, as in process; a
  // fleet's count, which the world writes, is the world's.
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.vehicles.fleets.swarm.rally.0.x", "5")));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.vehicles.fleets.swarm.rally.0.x") == "5"; }));
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.vehicles.fleets.swarm.count", "9")));
  ASSERT_TRUE(until([&] { return refused("a key its world owns (vehicles)") == 1; })) << refusals();
  EXPECT_EQ(val(app, "apps.x.vehicles.fleets.swarm.count"), "");
}

TEST_F(Replicated, ADelegationIsRefused) {
  open();
  ASSERT_TRUE(
      child_sends(*p, from_child("apps.x.sub", "other", cvc::state_mutation_op::delegate_subtree)));
  ASSERT_TRUE(
      child_sends(*p, from_child("apps.x.sub", "", cvc::state_mutation_op::revoke_delegation)));
  ASSERT_TRUE(until([&] { return r->stats().refused == 2; })) << refusals();
  EXPECT_EQ(refused("a delegation"), 1u) << refusals();
  EXPECT_EQ(refused("a revocation"), 1u) << refusals();
  EXPECT_FALSE(r->shard().delegation().route("apps.x.sub").kind ==
               cvc::state_delegation_manager::route_kind::remote);
}

TEST_F(Replicated, AnUnlistedTypeNameIsRefused) {
  open();
  cvc::state_pipe_frame typed = from_child("apps.x.mesh", "x");
  typed.mutation.type_name = "cvc::geometry";
  ASSERT_TRUE(child_sends(*p, typed));
  cvc::state_pipe_frame data = from_child("apps.x.volume", "", cvc::state_mutation_op::set_data);
  data.mutation.type_name = "cvc.volume.v1";
  data.mutation.payload = cvc::state_payload::inline_data(std::vector<unsigned char>(64, 1));
  ASSERT_TRUE(child_sends(*p, data));
  cvc::state_pipe_frame plain = from_child("apps.x.count", "3");
  plain.mutation.type_name = "int";
  ASSERT_TRUE(child_sends(*p, plain));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.count") == "3"; })) << refusals();
  ASSERT_TRUE(until([&] { return r->stats().refused == 2; })) << refusals();
  EXPECT_EQ(refused("a value of type 'cvc::geometry'"), 1u) << refusals();
  EXPECT_EQ(refused("data of type 'cvc.volume.v1'"), 1u) << refusals();
  EXPECT_EQ(val(app, "apps.x.mesh"), "");
}

TEST_F(Replicated, AnOversizeValueIsRefused) {
  open();
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.big", std::string((1u << 20) + 1, 'b'))));
  ASSERT_TRUE(until([&] { return r->stats().refused == 1; })) << refusals();
  EXPECT_EQ(refused("a value larger than 1 MiB (1048577 bytes)"), 1u) << refusals();
  EXPECT_EQ(val(app, "apps.x.big"), "");
  EXPECT_EQ(p->state(), ca::SandboxState::running) << "a value is refused, not the process";
}

TEST_F(Replicated, AnOversizeFrameStopsItsProcess) {
  open();
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.k", "v"), (4 << 20) + 1));
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_EQ(p->reason(), "killed: it sent a frame larger than 4 MiB (4194305 bytes)");
}

TEST_F(Replicated, AWritePastTheMemoryCapIsRefused) {
  open();
  constexpr std::uint64_t kCap = 16 * 1024;
  r->set_memory_cap(kCap);
  for (int i = 0; i < 10; ++i)
    ASSERT_TRUE(child_write(*p, "apps.x.blob" + std::to_string(i), std::string(4096, 'm')));
  ASSERT_TRUE(until([&] { return refused("a write past its memory cap (16 KiB)") >= 1; }))
      << refusals();
  EXPECT_LE(ca::sandbox_state_bytes(app, root, 0), kCap);
  EXPECT_GE(r->stats().applied, 1u);
}

// ── SH17d: buffers the child writes, checked before the shell's decoder sees them ──

namespace {

std::vector<unsigned char> encoded(cvc::app &app, const std::string &type, const boost::any &v) {
  cvc::state_codec_registry reg;
  cvc::register_volume_geometry_codecs(app, reg);
  return reg.encode(type, v);
}

cvc::geometry triangle_mesh(cvc::app &app) {
  cvc::geometry geo(app);
  geo.set_geometry_type(cvc::geometry::SURFACE_TRI);
  geo.points() = {{{0.0, 0.0, 0.0}}, {{1.0, 0.0, 0.0}}, {{0.0, 1.0, 0.0}}};
  geo.tris().push_back({{0, 1, 2}});
  return geo;
}

cvc::volume cube_volume(cvc::app &app, std::uint64_t side) {
  cvc::dimension d;
  d.xdim = d.ydim = d.zdim = side;
  return cvc::volume(app, d, cvc::UChar);
}

// The data the shell's tree holds at `path`, without making the node.
boost::any data_at(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->data() : boost::any();
}

} // namespace

TEST_F(Replicated, ACheckedBufferIsDecodedInTheShell) {
  open();
  auto send_data = [&](const std::string &path, const std::string &type, const boost::any &v) {
    cvc::state_pipe_frame f = from_child(path, "", cvc::state_mutation_op::set_data);
    f.mutation.type_name = type;
    f.mutation.payload = cvc::state_payload::inline_data(encoded(app, type, v));
    return child_sends(*p, f);
  };
  ASSERT_TRUE(send_data("apps.x.mesh", "cvc::geometry", boost::any(triangle_mesh(app))));
  ASSERT_TRUE(until([&] { return !data_at(app, "apps.x.mesh").empty(); })) << refusals();
  const cvc::geometry geo = boost::any_cast<cvc::geometry>(data_at(app, "apps.x.mesh"));
  EXPECT_EQ(geo.num_points(), 3u);
  EXPECT_EQ(geo.num_tris(), 1u);
  EXPECT_EQ(&geo.ctx(), &app);
  EXPECT_EQ(r->gate().data_bytes(), 3u * 24 + 24);

  cvc::image picture(2, 2, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  ASSERT_TRUE(send_data("apps.x.picture", "cvc::image", boost::any(picture)));
  ASSERT_TRUE(until([&] { return !data_at(app, "apps.x.picture").empty(); })) << refusals();
  EXPECT_EQ(boost::any_cast<cvc::image>(data_at(app, "apps.x.picture")).width(), 2);
  EXPECT_EQ(tree()("apps.x.picture").dataTypeName(), "cvc::image");
  EXPECT_EQ(r->gate().data_bytes(), 3u * 24 + 24 + 2 * 2 * 4);
  EXPECT_EQ(r->stats().refused, 0u) << refusals();

  // A delete takes its data out of the mount's account.
  ASSERT_TRUE(
      child_sends(*p, from_child("apps.x.mesh", "", cvc::state_mutation_op::delete_subtree)));
  ASSERT_TRUE(until([&] { return r->gate().data_bytes() == 2u * 2 * 4; })) << refusals();
}

TEST_F(Replicated, AForgedBufferIsRefusedByName) {
  open();
  auto send_bytes = [&](const std::string &path, const std::string &type,
                        const std::vector<unsigned char> &bytes) {
    cvc::state_pipe_frame f = from_child(path, "", cvc::state_mutation_op::set_data);
    f.mutation.type_name = type;
    f.mutation.payload = cvc::state_payload::inline_data(bytes);
    return child_sends(*p, f);
  };
  // 100 bytes whose header claims 2^40 points.
  std::vector<unsigned char> forged = encoded(app, "cvc::geometry", boost::any(cvc::geometry(app)));
  forged.resize(100, 0);
  for (int i = 0; i < 8; ++i)
    forged[8 + i] = static_cast<unsigned char>((std::uint64_t{1} << 40) >> (8 * i));
  ASSERT_TRUE(send_bytes("apps.x.forged", "cvc::geometry", forged));
  // An index past the vertices, and normals that are not one per vertex.
  cvc::geometry bad_index = triangle_mesh(app);
  bad_index.tris()[0][1] = 9;
  ASSERT_TRUE(send_bytes("apps.x.index", "cvc::geometry",
                         encoded(app, "cvc::geometry", boost::any(bad_index))));
  cvc::geometry two_normals = triangle_mesh(app);
  two_normals.normals() = {{{0, 0, 1}}, {{0, 0, 1}}};
  ASSERT_TRUE(send_bytes("apps.x.normals", "cvc::geometry",
                         encoded(app, "cvc::geometry", boost::any(two_normals))));
  // A buffer that is not inline: the shell does not fetch for the child.
  cvc::state_pipe_frame blob = from_child("apps.x.blob", "", cvc::state_mutation_op::set_data);
  blob.mutation.type_name = "cvc::volume";
  blob.mutation.payload =
      cvc::state_payload::blob_ref({"sha256:00", std::uint64_t{1} << 30, "cvc.volume.v1"});
  ASSERT_TRUE(child_sends(*p, blob));
  ASSERT_TRUE(until([&] { return r->stats().refused == 4; })) << refusals();
  EXPECT_EQ(refused("data of type 'cvc::geometry' (a header that claims more than its bytes hold "
                    "(1099511627776 points in 28 bytes))"),
            1u)
      << refusals();
  EXPECT_EQ(refused("data of type 'cvc::geometry' (an index out of range (triangle 0 names vertex "
                    "9 of 3))"),
            1u)
      << refusals();
  EXPECT_EQ(refused("data of type 'cvc::geometry' (normals that are not one per vertex (2 for 3))"),
            1u)
      << refusals();
  EXPECT_EQ(refused("data of type 'cvc::volume' that is not inline"), 1u) << refusals();
  for (const char *path : {"apps.x.forged", "apps.x.index", "apps.x.normals", "apps.x.blob"})
    EXPECT_TRUE(data_at(app, path).empty()) << path;
  EXPECT_EQ(r->gate().data_bytes(), 0u);
  EXPECT_EQ(p->state(), ca::SandboxState::running) << "a buffer is refused, not the process";
}

// The data the child put under its mount counts against its memory cap: a second 13.8 KB volume
// does not fit in 16 KiB, one that replaces the first does.
TEST_F(Replicated, BuffersCountAgainstTheMemoryCap) {
  open();
  r->set_memory_cap(16 * 1024);
  const std::vector<unsigned char> vol =
      encoded(app, "cvc::volume", boost::any(cube_volume(app, 24)));
  auto send_vol = [&](const std::string &path) {
    cvc::state_pipe_frame f = from_child(path, "", cvc::state_mutation_op::set_data);
    f.mutation.type_name = "cvc::volume";
    f.mutation.payload = cvc::state_payload::inline_data(vol);
    return child_sends(*p, f);
  };
  ASSERT_TRUE(send_vol("apps.x.first"));
  ASSERT_TRUE(until([&] { return !data_at(app, "apps.x.first").empty(); })) << refusals();
  EXPECT_EQ(r->gate().data_bytes(), 24u * 24 * 24 + 7); // its voxels and "No Name"
  ASSERT_TRUE(send_vol("apps.x.second"));
  ASSERT_TRUE(until([&] { return refused("a write past its memory cap (16 KiB)") == 1; }))
      << refusals();
  EXPECT_TRUE(data_at(app, "apps.x.second").empty());
  const std::uint64_t applied = r->stats().applied;
  ASSERT_TRUE(send_vol("apps.x.first"));
  ASSERT_TRUE(until([&] { return r->stats().applied > applied; })) << refusals();
  EXPECT_EQ(refused("a write past its memory cap (16 KiB)"), 1u) << refusals();
  EXPECT_EQ(r->gate().data_bytes(), 24u * 24 * 24 + 7);
}

TEST_F(Replicated, AFarFutureHlcIsRestamped) {
  open();
  const std::uint64_t now_ms =
      static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count());
  cvc::state_pipe_frame f = from_child("apps.x.when", "now");
  f.mutation.hlc_time = cvc::hybrid_time{now_ms + 1000ull * 3600 * 24 * 365 * 500, 7}.packed();
  ASSERT_TRUE(child_sends(*p, f));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.when") == "now"; })) << refusals();
  EXPECT_LT(r->shard().clock().current().wall_ms, now_ms + 1000ull * 3600 * 24)
      << "the shell's clock was not pushed forward";
}

// The settings holes (SH9): a granted read-write hole takes the write through to its target, a
// read-only one refuses it (and the child gets the hole's value back); the holes' values cross
// under their own paths, at open and each time a target changes.
TEST_F(Replicated, HolesTakeWhatTheirGrantAllowsAndTheirTargetsReachTheChild) {
  tree()("shared.theme").value("light");
  tree()("shared.font").value("serif");
  cvc::state &theme = tree()("apps.x.host.settings.theme");
  theme.linkTo("shared.theme", cvc::state::link_mode::transparent);
  theme.setLinkWritable(true);
  cvc::state &font = tree()("apps.x.host.settings.font");
  font.linkTo("shared.font", cvc::state::link_mode::transparent);
  font.setLinkWritable(false);
  r = std::make_unique<ca::SandboxReplica>(app, p, root);
  r->set_holes({{"apps.x.host.settings.theme", "shared.theme", true},
                {"apps.x.host.settings.font", "shared.font", false}});
  ASSERT_TRUE(r->open());
  step();
  EXPECT_EQ(child("apps.x.host.settings.theme"), "light") << "a hole's value, at open";
  EXPECT_EQ(child("apps.x.host.settings.font"), "serif");
  ASSERT_TRUE(child_write(*p, "apps.x.host.settings.theme", "dark"));
  ASSERT_TRUE(until([&] { return val(app, "shared.theme") == "dark"; })) << refusals();
  ASSERT_TRUE(child_write(*p, "apps.x.host.settings.font", "comic"));
  ASSERT_TRUE(until([&] { return refused("a write through a read-only settings hole") == 1; }))
      << refusals();
  EXPECT_EQ(val(app, "shared.font"), "serif");
  ASSERT_TRUE(until([&] { return child("apps.x.host.settings.font") == "serif"; }))
      << "answered with the hole's value";
  tree()("shared.theme").value("blue"); // the target changes in the shell
  ASSERT_TRUE(until([&] { return child("apps.x.host.settings.theme") == "blue"; }));
  ASSERT_TRUE(child_sends(*p, from_child("apps.x.host.settings.theme.under", "x")));
  ASSERT_TRUE(
      child_sends(*p, from_child("apps.x.host", "", cvc::state_mutation_op::delete_subtree)));
  ASSERT_TRUE(until([&] { return r->stats().refused == 3; })) << refusals();
  EXPECT_EQ(refused("a key below a settings hole"), 1u) << refusals();
  EXPECT_EQ(refused("a delete that takes a settings hole with it"), 1u) << refusals();
}

// 5.4 the links inside the mount (a nested load:'s holes) are made in the child's replica: a read
// there sees through them, a write through one lands where it would in process (a read-write
// link's on its target, a read-only one's on its own node), and the link itself never comes back.
// A link to outside the mount crosses as its node's own value, as before.
TEST_F(Replicated, ALinkInsideTheMountIsMadeInTheProcess) {
  tree()("secret.key").value("s3cret");
  tree()("apps.x.counter").value("1");
  tree()("apps.x.settings.color").value("red");
  tree()("apps.x.inner.cfg").value("own");
  tree()("apps.x.inner.door").value("closed");
  plant("apps.x.inner.count", "apps.x.counter", true);
  plant("apps.x.inner.cfg", "apps.x.settings", false);
  plant("apps.x.inner.door", "secret.key", true);
  r = std::make_unique<ca::SandboxReplica>(app, p, root);
  r->set_links({"apps.x.inner.count", "apps.x.inner.cfg", "apps.x.inner.door"});
  ASSERT_TRUE(r->open());
  step();
  ASSERT_EQ(r->links().size(), 2u) << "not the link to outside its mount";
  EXPECT_EQ(child_read("apps.x.inner.count"), "1");
  EXPECT_EQ(child_read("apps.x.inner.cfg.color"), "red");
  EXPECT_EQ(child_read("apps.x.inner.door"), "closed") << "its node's own value";
  EXPECT_EQ(child("apps.x.inner.cfg"), "own") << "a link node's own value, from the snapshot";
  // The shell's write to a target reaches a read through the link.
  tree()("apps.x.counter").value("7");
  ASSERT_TRUE(until([&] { return child_read("apps.x.inner.count") == "7"; }));
  EXPECT_EQ(r->stats().applied, 0u) << "nothing came back for the links";
  // Through the read-write link: on its target, in both trees.
  ASSERT_TRUE(child_write(*p, "apps.x.inner.count", "8"));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.counter") == "8"; })) << refusals();
  EXPECT_EQ(child("apps.x.counter"), "8");
  // Through the read-only one: on its node, its own value and its own children, as in process.
  ASSERT_TRUE(child_write(*p, "apps.x.inner.cfg", "mine"));
  ASSERT_TRUE(child_write(*p, "apps.x.inner.cfg.color", "blue"));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.inner.cfg.color") == "blue"; })) << refusals();
  EXPECT_EQ(val(app, "apps.x.inner.cfg"), "mine");
  EXPECT_EQ(val(app, "apps.x.settings.color"), "red") << "its target is never written";
  EXPECT_EQ(child_read("apps.x.inner.cfg.color"), "red") << "a read still sees through it";
  EXPECT_EQ(r->stats().refused, 0u) << refusals();
  cvc::state *count = tree().findDescendant("apps.x.inner.count");
  ASSERT_TRUE(count && count->isLink());
  EXPECT_EQ(count->linkTarget(), "apps.x.counter");
  EXPECT_EQ(val(app, "secret.key"), "s3cret");
}

// 5.4 a link the shell clears, changes or plants again (a reload's reconcile) is so in the child by
// the next pump; a cleared node's own value follows it. A refused reset of the mount is answered
// with the subtree, and then the links again, and no node's own value lands on a target there.
TEST_F(Replicated, ALinkClearedChangedOrPlantedAgainFollowsInTheProcess) {
  tree()("apps.x.a").value("A");
  tree()("apps.x.b").value("B");
  tree()("apps.x.inner.h").value("own");
  cvc::state &h = plant("apps.x.inner.h", "apps.x.a", true);
  r = std::make_unique<ca::SandboxReplica>(app, p, root);
  r->set_links({"apps.x.inner.h"});
  ASSERT_TRUE(r->open());
  step();
  EXPECT_EQ(child_read("apps.x.inner.h"), "A");
  h.linkTo("apps.x.b", cvc::state::link_mode::transparent);
  ASSERT_TRUE(until([&] { return child_read("apps.x.inner.h") == "B"; }));
  h.clearLink();
  ASSERT_TRUE(until([&] { return child_read("apps.x.inner.h") == "own"; }))
      << "plain again, with its own value";
  EXPECT_TRUE(r->links().empty());
  plant("apps.x.inner.h", "apps.x.a", true);
  ASSERT_TRUE(until([&] { return child_read("apps.x.inner.h") == "A"; }));
  ASSERT_TRUE(child_sends(*p, from_child("apps.x", "", cvc::state_mutation_op::reset_node)));
  ASSERT_TRUE(until([&] { return refused("a reset of its mount's root") == 1; })) << refusals();
  step();
  EXPECT_EQ(child("apps.x.a"), "A") << "the link node's own value did not land on its target";
  EXPECT_EQ(child("apps.x.b"), "B");
  EXPECT_EQ(child_read("apps.x.inner.h"), "A");
  EXPECT_EQ(val(app, "apps.x.a"), "A");
}

// 5.4 the child holds the links the shell sent and no other. A link it makes of its own reaches
// nothing of the shell's: a read through one sees its own tree, never the shell's; a write through
// one is judged where it lands (outside the mount it never crosses; on a key the shell owns it is
// refused and answered). A write below a link that writes through is refused (the child writes
// where it leads), and a links message of the child's own stops it.
TEST_F(Replicated, ALinkTheChildMakesOfItsOwnIsRefused) {
  tree()("secret.key").value("s3cret");
  tree()("apps.x.args").value("a b");
  tree()("apps.x.counter").value("1");
  plant("apps.x.inner.count", "apps.x.counter", true);
  r = std::make_unique<ca::SandboxReplica>(app, p, root);
  r->set_links({"apps.x.inner.count"});
  ASSERT_TRUE(r->open());
  step();
  // To outside its mount: its own tree there, never the shell's; and nothing crosses.
  ASSERT_TRUE(child_write(*p, "secret.key", "its own"));
  ASSERT_TRUE(child_link("apps.x.peek", "secret.key", true));
  EXPECT_EQ(child_read("apps.x.peek"), "its own");
  ASSERT_TRUE(child_write(*p, "apps.x.peek", "pwned"));
  ASSERT_TRUE(child_write(*p, "apps.x.sync", "1"));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.sync") == "1"; })) << refusals();
  EXPECT_EQ(val(app, "secret.key"), "s3cret");
  EXPECT_EQ(tree().findDescendant("apps.x.peek"), nullptr) << "its link never reached the shell";
  EXPECT_EQ(r->stats().refused, 0u) << refusals();
  // Inside it, to a key the shell owns: the write lands there, and is refused and answered.
  ASSERT_TRUE(child_link("apps.x.own", "apps.x.args", true));
  ASSERT_TRUE(child_write(*p, "apps.x.own", "evil"));
  ASSERT_TRUE(until([&] { return refused("a key the shell owns (args)") == 1; })) << refusals();
  ASSERT_TRUE(until([&] { return child("apps.x.args") == "a b"; })) << "answered";
  EXPECT_EQ(val(app, "apps.x.args"), "a b");
  // Below the read-write link the shell gave it.
  ASSERT_TRUE(child_write(*p, "apps.x.inner.count.x", "1"));
  ASSERT_TRUE(until([&] { return refused("a write below a link (apps.x.inner.count)") == 1; }))
      << refusals();
  // A link record of its own.
  cvc::state_pipe_frame f;
  f.kind = 3; // Message
  f.message.cluster_id = ca::kSandboxCluster;
  f.message.origin_node_id = p->node_id();
  f.message.path = std::string(cvc::state_transport_pipe::kControlPrefix) + "links";
  f.message.bytes = ca::encode_sandbox_control(
      ca::encode_sandbox_links({{"apps.x.inner.count", "secret.key", true, true}}, {}));
  ASSERT_TRUE(child_sends(*p, f));
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(contains(p->reason(), "a control message the shell does not take (links)"))
      << p->reason();
  EXPECT_EQ(val(app, "secret.key"), "s3cret");
  EXPECT_EQ(tree().findDescendant("apps.x.inner.count")->linkTarget(), "apps.x.counter");
}

// SH17d-9 a dataset bound under the mount (its entry a read-only link to its store node, outside
// the mount, as DataStore::bind links one) has its status, error and progress in the child, under
// its entry, as the store has them, and they follow the store's changes, the store node's too. They
// are the shell's: a write to one or below one, or a delete that takes one, is refused and
// answered with the store's. Nothing else of the store crosses (but its outputs, by reference:
// SH17d-10, below), and a dataset no longer bound goes.
TEST_F(Replicated, ADatasetsStatusIsReadInTheChildAndWrittenByTheShellAlone) {
  tree()("data.k1.status").value("loading");
  tree()("data.k1.progress").value(0.25);
  tree()("data.k1.uri").value("v.rawiv");
  tree()("data.k1.volume").value("an output");
  tree()("data.k2.status").value("error");
  tree()("data.k2.error").value("no such file");
  plant("apps.x.data.vol", "data.k1", false);
  r = std::make_unique<ca::SandboxReplica>(app, p, root);
  r->set_datasets({{"apps.x.data.vol", "data.k1"}});
  ASSERT_TRUE(r->open());
  step();
  EXPECT_EQ(child_read("apps.x.data.vol.status"), "loading") << "at open";
  EXPECT_EQ(child_read("apps.x.data.vol.progress"), val(app, "data.k1.progress"));
  EXPECT_EQ(child("apps.x.data.vol.error"), "<none>") << "the store has none yet";
  EXPECT_EQ(child("apps.x.data.vol.uri"), "<none>") << "nothing else of the store";
  EXPECT_EQ(child("apps.x.data.vol.volume"), "<none>") << "nor a key with no output on it";
  // The store's changes follow: loading, then ready.
  tree()("data.k1.progress").value(1.0);
  tree()("data.k1.error").value("");
  tree()("data.k1.status").value("ready");
  ASSERT_TRUE(until([&] { return child_read("apps.x.data.vol.status") == "ready"; }));
  EXPECT_EQ(child_read("apps.x.data.vol.progress"), val(app, "data.k1.progress"));
  EXPECT_EQ(child("apps.x.data.vol.error"), "");
  // The child's writes to them are refused, and answered with the store's.
  ASSERT_TRUE(child_write(*p, "apps.x.data.vol.status", "forged"));
  ASSERT_TRUE(until([&] { return refused("a key the shell owns (its dataset's status)") == 1; }))
      << refusals();
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.status") == "ready"; })) << "answered";
  ASSERT_TRUE(child_write(*p, "apps.x.data.vol.error.x", "1"));
  ASSERT_TRUE(until([&] { return refused("a key the shell owns (its dataset's error)") == 1; }))
      << refusals();
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.error.x") == "<none>"; })) << "answered";
  ASSERT_TRUE(
      child_sends(*p, from_child("apps.x.data", "", cvc::state_mutation_op::delete_subtree)));
  ASSERT_TRUE(until([&] {
    return refused("a delete that takes its dataset's status with it") == 1;
  })) << refusals();
  EXPECT_EQ(val(app, "data.k1.status"), "ready");
  EXPECT_EQ(r->stats().applied, 0u) << "nothing of it reached the shell's tree";
  EXPECT_TRUE(tree().findDescendant("apps.x.data.vol")->childNames().empty());
  // Its entry bound again, to another store node: that one's.
  plant("apps.x.data.vol", "data.k2", false);
  r->set_datasets({{"apps.x.data.vol", "data.k2"}});
  ASSERT_TRUE(until([&] { return child_read("apps.x.data.vol.status") == "error"; }));
  EXPECT_EQ(child_read("apps.x.data.vol.error"), "no such file");
  EXPECT_EQ(child("apps.x.data.vol.progress"), "<none>") << "data.k2 has none";
  // No longer bound: they go from the child.
  tree()("apps.x.data.vol").clearLink();
  r->set_datasets({});
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.status") == "<none>"; }));
  EXPECT_EQ(child("apps.x.data.vol.error"), "<none>");
  ASSERT_TRUE(child_write(*p, "apps.x.data.vol.status", "its own"));
  ASSERT_TRUE(until([&] { return val(app, "apps.x.data.vol.status") == "its own"; }))
      << "an entry that is no dataset is the document's, as before" << refusals();
}

// SH17d-10 each output of a dataset that a program reads as a data object is in the child by
// reference: its node, with the store's value, and on its data() the id the shell gave it, which
// the shell reads back (output, SandboxOutputLookup) as the store's payload as it is now. A new
// payload keeps its id, and one bound again elsewhere gets a new one: the old one names nothing.
// Bytes or a value is no such output, nor is a key of the store's own. The dataset's rev is the
// store's too. A write to either is refused and answered, and an output the store no longer has
// goes from the child.
TEST_F(Replicated, ADatasetsOutputsAreInTheChildByReference) {
  using held = std::shared_ptr<const std::string>;
  const held first = std::make_shared<const std::string>("first");
  const held second = std::make_shared<const std::string>("second");
  tree()("data.k1.status").value("ready");
  tree()("data.k1.rev").value(1);
  tree()("data.k1.volume").value("volume").data(boost::any(first));
  tree()("data.k1.bytes").data(boost::any(std::string("its bytes")));
  tree()("data.k1.copy").data(boost::any(std::string("bytes")));
  tree()("data.k1.list").data(boost::any(se::value_t(std::string("a value"))));
  plant("apps.x.data.vol", "data.k1", false);
  r = std::make_unique<ca::SandboxReplica>(app, p, root);
  r->set_datasets({{"apps.x.data.vol", "data.k1"}});
  ASSERT_TRUE(r->open());
  step();
  // The reference the shell sends for `path` (0: none).
  const auto ref = [&](const std::string &path) -> std::uint64_t {
    for (const cvc::state_transport::snapshot_entry &e : r->snapshot())
      if (e.path == path && e.data_type_name == ca::kSandboxDataOutputType) {
        cvc::state_codec_registry codecs;
        ca::register_sandbox_codecs(codecs);
        return boost::any_cast<ca::SandboxDataOutput>(
                   codecs.decode(e.data_type_name, e.data_payload.inline_bytes))
            .id;
      }
    return 0;
  };
  EXPECT_EQ(child("apps.x.data.vol.volume"), "volume") << "at open";
  EXPECT_EQ(child_read("apps.x.data.vol.rev"), "1") << "and its rev";
  const std::uint64_t id = ref("apps.x.data.vol.volume");
  ASSERT_NE(id, 0u);
  ca::SandboxOutputLookup lookup(*r);
  const se::data_object_ptr got = lookup.get(id);
  ASSERT_TRUE(got);
  EXPECT_EQ(boost::any_cast<held>(got->payload), first) << "the store's payload, not a copy";
  EXPECT_EQ(lookup.get(id + 100), nullptr);
  EXPECT_THROW(lookup.put(got), std::invalid_argument) << "nothing crosses back as one";
  EXPECT_EQ(child("apps.x.data.vol.bytes"), "<none>") << "a key of the store's own";
  EXPECT_EQ(child("apps.x.data.vol.copy"), "<none>") << "bytes are no output by reference";
  EXPECT_EQ(child("apps.x.data.vol.list"), "<none>") << "nor is a value";
  // A new payload keeps its reference, and the store's is read as it is.
  tree()("data.k1.volume").data(boost::any(second));
  step();
  EXPECT_EQ(ref("apps.x.data.vol.volume"), id);
  EXPECT_EQ(boost::any_cast<held>(lookup.get(id)->payload), second);
  // A new output follows, with a reference of its own.
  tree()("data.k1.original").value("original").data(boost::any(first));
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.original") == "original"; }));
  const std::uint64_t original = ref("apps.x.data.vol.original");
  EXPECT_NE(original, 0u);
  EXPECT_NE(original, id);
  // The child's write to one, or to its rev, is refused and answered with the store's.
  ASSERT_TRUE(child_write(*p, "apps.x.data.vol.original", "forged"));
  ASSERT_TRUE(until([&] {
    return refused("a key the shell owns (its dataset's output original)") == 1;
  })) << refusals();
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.original") == "original"; })) << "answered";
  ASSERT_TRUE(child_write(*p, "apps.x.data.vol.rev", "99"));
  ASSERT_TRUE(until([&] { return refused("a key the shell owns (its dataset's rev)") == 1; }))
      << refusals();
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.rev") == "1"; })) << "answered";
  EXPECT_EQ(val(app, "data.k1.original"), "original");
  EXPECT_EQ(val(app, "data.k1.rev"), "1");
  EXPECT_EQ(r->stats().applied, 0u) << "nothing of it reached the shell's tree";
  // One the store no longer has goes from the child, and its reference names nothing.
  ASSERT_TRUE(tree()("data.k1").removeChild("original"));
  ASSERT_TRUE(until([&] { return child("apps.x.data.vol.original") == "<none>"; }));
  EXPECT_EQ(lookup.get(original), nullptr);
  // Its entry bound again, to another store node: that one's outputs, by new references.
  tree()("data.k2.status").value("ready");
  tree()("data.k2.volume").value("volume").data(boost::any(second));
  plant("apps.x.data.vol", "data.k2", false);
  r->set_datasets({{"apps.x.data.vol", "data.k2"}});
  ASSERT_TRUE(until([&] {
    const std::uint64_t now = ref("apps.x.data.vol.volume");
    return now != 0 && now != id;
  }));
  EXPECT_EQ(lookup.get(id), nullptr) << "the old reference names nothing";
  EXPECT_EQ(boost::any_cast<held>(lookup.get(ref("apps.x.data.vol.volume"))->payload), second);
  EXPECT_EQ(child("apps.x.data.vol.rev"), "<none>") << "data.k2 has none";
}

// 5.4 the child's side alone: what a links message makes, outside its shard's journal; a message
// naming anything outside its mount changes nothing.
TEST(SandboxLinks, TheChildMakesThemOutsideItsJournalAndOnlyInsideItsMount) {
  cvc::app app;
  cvc::state_cluster_shard shard(app, ca::kSandboxCluster, "sandbox_1", "apps.x");
  shard.attach();
  cvc::state &tree = cvc::state::instance(app);
  tree("apps.x.a").value("A");
  shard.drain_local();
  std::string why;
  ASSERT_TRUE(ca::apply_sandbox_links(
      app, shard, "apps.x",
      ca::encode_sandbox_links(
          {{"apps.x.in.h", "apps.x.a", true, true}, {"apps.x.in.ro", "apps.x.a", false, true}}, {}),
      why))
      << why;
  cvc::state *h = tree.findDescendant("apps.x.in.h");
  ASSERT_TRUE(h && h->isLink());
  EXPECT_TRUE(h->linkWritable());
  EXPECT_EQ(h->resolvedValue(), "A");
  EXPECT_FALSE(tree.findDescendant("apps.x.in.ro")->linkWritable());
  EXPECT_TRUE(shard.drain_local().empty()) << "nothing journaled for a link";
  ASSERT_TRUE(ca::apply_sandbox_links(app, shard, "apps.x",
                                      ca::encode_sandbox_links({}, {"apps.x.in.h"}), why))
      << why;
  EXPECT_FALSE(h->isLink());
  EXPECT_TRUE(shard.drain_local().empty());
  for (const ca::SandboxLink &bad : {ca::SandboxLink{"apps.x.in.z", "secret.key", true, true},
                                     ca::SandboxLink{"apps.y.z", "apps.x.a", true, true},
                                     ca::SandboxLink{"apps.x", "apps.x.a", true, true},
                                     ca::SandboxLink{"apps.x..z", "apps.x.a", true, true}}) {
    why.clear();
    EXPECT_FALSE(ca::apply_sandbox_links(
        app, shard, "apps.x",
        ca::encode_sandbox_links({{"apps.x.in.ok", "apps.x.a", true, true}, bad}, {}), why))
        << bad.path << " -> " << bad.target;
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(tree.findDescendant("apps.x.in.ok"), nullptr) << "nothing of it was made";
  }
  EXPECT_FALSE(ca::apply_sandbox_links(app, shard, "apps.x",
                                       ca::encode_sandbox_links({}, {"secret.key"}), why));
  EXPECT_FALSE(ca::apply_sandbox_links(app, shard, "apps.x", se::value_t("links"), why));
}

// 5.4 the gate judges a write on or below a link node by where it lands, as in process: through a
// writable transparent link on its target, through any other on the link node itself.
TEST(MountWriteGateLinks, AWriteIsJudgedWhereItLands) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("secret.key").value("s3cret");
  tree("apps.x.counter").value("1");
  tree("apps.x.settings.color").value("red");
  const auto plant = [&](const std::string &path, const std::string &target, bool writable) {
    cvc::state &n = tree(path);
    n.linkTo(target, cvc::state::link_mode::transparent);
    n.setLinkWritable(writable);
  };
  plant("apps.x.in.count", "apps.x.counter", true);
  plant("apps.x.in.cfg", "apps.x.settings", false);
  plant("apps.x.in.door", "secret.key", true);
  plant("apps.x.in.ro_out", "secret.key", false); // a data link's shape: to outside, read-only
  ca::MountWriteGate gate("apps.x");
  const auto check = [&](const std::string &path,
                         cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    cvc::state_mutation m;
    m.path = path;
    m.op = op;
    m.string_value = "v";
    return gate.check_apply(app, m);
  };
  EXPECT_EQ(check("apps.x.in.count"), "");
  EXPECT_EQ(check("apps.x.in.count.below"), "a write below a link (apps.x.in.count)");
  EXPECT_EQ(check("apps.x.in.cfg"), "") << "on its own value";
  EXPECT_EQ(check("apps.x.in.cfg.color"), "") << "on its own child";
  EXPECT_EQ(check("apps.x.in.ro_out"), "") << "on its own value; its target is never written";
  EXPECT_EQ(check("apps.x.in.ro_out.x"), "");
  EXPECT_EQ(check("apps.x.in.door"),
            "a write through a link to outside its mount (apps.x.in.door -> secret.key)");
  EXPECT_EQ(check("apps.x.in.door.x"), "a write below a link (apps.x.in.door)");
  // A link inside the mount may go, as in process; one to outside may not, nor what holds one.
  EXPECT_EQ(check("apps.x.in.count", cvc::state_mutation_op::delete_subtree), "");
  EXPECT_EQ(check("apps.x.in.cfg", cvc::state_mutation_op::reset_node), "");
  EXPECT_EQ(check("apps.x.in.door", cvc::state_mutation_op::delete_subtree),
            "a delete on a link (apps.x.in.door)");
  EXPECT_TRUE(contains(check("apps.x.in", cvc::state_mutation_op::delete_subtree),
                       "a delete that takes a link to outside its mount (apps.x.in."));
  // ... searched under a link node's own children too.
  plant("apps.x.box.inner", "apps.x.counter", false);
  plant("apps.x.box.inner.deep", "secret.key", false);
  EXPECT_EQ(check("apps.x.box", cvc::state_mutation_op::delete_subtree),
            "a delete that takes a link to outside its mount (apps.x.box.inner.deep)");
  EXPECT_EQ(check("apps.x.in.count", cvc::state_mutation_op::touch),
            "a touch on a link (apps.x.in.count)");
}

// SH17d-9 a dataset's status, error and progress (SH17d-10 and rev, and the outputs it was told
// of) are its store's: no write at or below one, judged on the pipe alone (refusal) and again
// against the tree (check_apply: a dataset bound since the write was admitted counts), and no reset
// or delete that takes one. Its entry's other keys are judged as before (a read-only link's own
// value and children), as is a dataset it was not told of.
TEST(MountWriteGateDatasets, ItsStatusErrorAndProgressAreItsStores) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("data.k1.status").value("ready");
  tree("apps.x.data.vol").linkTo("data.k1", cvc::state::link_mode::transparent);
  ca::MountWriteGate gate("apps.x");
  gate.set_datasets({"apps.x.data.vol"});
  const auto m = [](const std::string &path,
                    cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    cvc::state_mutation out;
    out.path = path;
    out.op = op;
    out.string_value = "v";
    return out;
  };
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.status")),
            "a key the shell owns (its dataset's status)");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.error")), "a key the shell owns (its dataset's error)");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.progress.x")),
            "a key the shell owns (its dataset's progress)");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.status", cvc::state_mutation_op::delete_subtree)),
            "a key the shell owns (its dataset's status)");
  EXPECT_EQ(gate.refusal(m("apps.x.data", cvc::state_mutation_op::delete_subtree)),
            "a delete that takes its dataset's status with it");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol", cvc::state_mutation_op::reset_node)),
            "a reset that takes its dataset's status with it");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.rev")), "a key the shell owns (its dataset's rev)");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.uri")), "") << "its other keys, as before";
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.volume")), "") << "an output it was not told of";
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol")), "") << "its entry's own value, as before";
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol2.status")), "") << "a dataset it was not told of";
  EXPECT_EQ(gate.check_apply(app, m("apps.x.data.vol.status")),
            "a key the shell owns (its dataset's status)");
  EXPECT_EQ(gate.check_apply(app, m("apps.x.data.vol.uri")), "");
  gate.set_datasets({});
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.status")), "");
  // SH17d-10 an output it holds by reference.
  gate.set_dataset_outputs({"apps.x.data.vol.volume"});
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.volume")),
            "a key the shell owns (its dataset's output volume)");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.volume.x")),
            "a key the shell owns (its dataset's output volume)");
  EXPECT_EQ(gate.refusal(m("apps.x.data", cvc::state_mutation_op::delete_subtree)),
            "a delete that takes its dataset's output volume with it");
  EXPECT_EQ(gate.check_apply(app, m("apps.x.data.vol.volume")),
            "a key the shell owns (its dataset's output volume)");
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.original")), "");
  gate.set_dataset_outputs({});
  EXPECT_EQ(gate.refusal(m("apps.x.data.vol.volume")), "");
  EXPECT_EQ(gate.check_apply(app, m("apps.x.data.vol.status")), "")
      << "a read-only link's own child";
}

// SH17d-8 (coordinator 2026-12-19, Joe can say no) a value on its own window's open, or on its own
// tab set's tab, is its document's, as in process; every other key under tree stays the shell's:
// a window its document does not give (another application's, the shell's), another leaf of its
// own window's, and anything but a value. A row's {placeholder} stands for one or more characters.
TEST(MountWriteGateWindows, ItsOwnWindowsOpenAndTabPassAndNothingElseUnderTree) {
  ca::MountWriteGate gate("apps.x");
  const auto refusal = [&](const std::string &path,
                           cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    cvc::state_mutation m;
    m.path = path;
    m.op = op;
    if (op == cvc::state_mutation_op::set_value)
      m.string_value = "0";
    return gate.refusal(m);
  };
  const std::string shell = "a key the shell owns (tree)";
  EXPECT_EQ(refusal("apps.x.tree.main.open"), shell) << "none are its own until the shell says";
  gate.set_own_windows({"main", "Tool box", "cam_{i}"}, {"pages", "tabs:View", "{id}_switch"});
  for (const char *own :
       {"apps.x.tree.main.open", "apps.x.tree.Tool box.open", "apps.x.tree.cam_3.open",
        "apps.x.tree.cam_12.open", "apps.x.tree.pages.tab", "apps.x.tree.tabs:View.tab",
        "apps.x.tree.grid_switch.tab"})
    EXPECT_EQ(refusal(own), "") << own;
  for (const char *other :
       {"apps.x.tree.other.open", "apps.x.tree.ariadne_budget.open", "apps.x.tree.cam_.open",
        "apps.x.tree.xcam_3.open", "apps.x.tree._switch.tab", "apps.x.tree.main.tab",
        "apps.x.tree.pages.open", "apps.x.tree.main.raise", "apps.x.tree.main.open.x",
        "apps.x.tree.main", "apps.x.tree"})
    EXPECT_EQ(refusal(other), shell) << other;
  for (const auto op : {cvc::state_mutation_op::touch, cvc::state_mutation_op::reset_node,
                        cvc::state_mutation_op::delete_subtree})
    EXPECT_EQ(refusal("apps.x.tree.main.open", op), shell) << "a value only";
  EXPECT_EQ(refusal("apps.x.ariadne.focus"), "a key the shell owns (ariadne)");
  gate.set_own_windows({}, {});
  EXPECT_EQ(refusal("apps.x.tree.main.open"), shell) << "taken back with the tree it came from";
}

// SH17d-11 a value on one of the action caps a document asks for itself is its own, as in process
// (ARIADNE_SPEC.md 7.5: the shell holds it to what it allows); every other key under ariadne stays
// the shell's, and so do another mount's caps, the root's and the shell's own leaves for it.
TEST(MountWriteGateCaps, ItsOwnActionCapsPassAndNothingElseUnderAriadne) {
  const ca::MountWriteGate gate("apps.x");
  const auto refusal = [&](const std::string &path,
                           cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    cvc::state_mutation m;
    m.path = path;
    m.op = op;
    if (op == cvc::state_mutation_op::set_value)
      m.string_value = "0";
    return gate.refusal(m);
  };
  const std::string shell = "a key the shell owns (ariadne)", outside = "a write outside its mount";
  for (const char *cap : {"action_max_steps", "action_max_time", "action_max_memory"}) {
    const std::string own = std::string("apps.x.ariadne.limits.") + cap;
    EXPECT_EQ(refusal(own), "") << own;
    EXPECT_EQ(refusal(own + ".x"), shell) << "nothing below it";
    for (const auto op :
         {cvc::state_mutation_op::touch, cvc::state_mutation_op::set_data,
          cvc::state_mutation_op::reset_node, cvc::state_mutation_op::delete_subtree})
      EXPECT_NE(refusal(own, op), "") << own << ": a value only";
    for (const std::string &other :
         {std::string("apps.y.ariadne.limits."), std::string("apps.xy.ariadne.limits."),
          std::string("ariadne.limits."), std::string("shell.apps.x.limits."),
          std::string("shell.apps.x.limits.own_max.")})
      EXPECT_EQ(refusal(other + cap), outside) << other << cap;
  }
  for (const char *other :
       {"apps.x.ariadne", "apps.x.ariadne.limits", "apps.x.ariadne.action_max_steps",
        "apps.x.ariadne.limits.own_max.action_max_steps", "apps.x.ariadne.limits.action_max_step",
        "apps.x.ariadne.limits.resident_max_step_time", "apps.x.ariadne.limits.wasm_max_memory",
        "apps.x.ariadne.exec.lock_timeout", "apps.x.ariadne.permissions.app",
        "apps.x.ariadne.focus"})
    EXPECT_EQ(refusal(other), shell) << other;
  EXPECT_EQ(refusal("apps.x.ariadne.limits", cvc::state_mutation_op::delete_subtree), shell);
}

// SH17d-8b (coordinator 2026-12-19, Joe can say no) while its world runs, a value on one of a world
// subsystem's inputs (world_inputs.h) is the document's, as in process. The subsystem's other keys
// (its outputs, and keys no reader reads) are its world's, and so is anything but a value.
TEST(MountWriteGateWorld, WhileItRunsItsInputsPassAndTheRestIsItsWorlds) {
  ca::MountWriteGate gate("apps.x");
  const auto refusal = [&](const std::string &path,
                           cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    cvc::state_mutation m;
    m.path = path;
    m.op = op;
    if (op == cvc::state_mutation_op::set_value)
      m.string_value = "1";
    return gate.refusal(m);
  };
  EXPECT_EQ(refusal("apps.x.vehicles.fleets.swarm.count"), "") << "no world runs: the document's";
  gate.set_world_running(true);
  for (const char *in :
       {"apps.x.vehicles.fleets.swarm.rally.0.x", "apps.x.vehicles.fleets.swarm.rally.12.y",
        "apps.x.vehicles.fleets.swarm.restart.request", "apps.x.vehicles.fleets.b.size",
        "apps.x.vehicles.spawn.request", "apps.x.vehicles.selected",
        "apps.x.entities.7.intent.steer", "apps.x.entities.car.pose.matrix",
        "apps.x.entities.poses", "apps.x.spawns.pick.seq", "apps.x.spawns.accept.request",
        "apps.x.physics.enabled", "apps.x.physics.bodies.lift.pose.x",
        "apps.x.physics.bodies.lift.pose.matrix", "apps.x.scene.world.source"})
    EXPECT_EQ(refusal(in), "") << in;
  const std::pair<const char *, const char *> owned[] = {
      {"apps.x.vehicles.fleets.swarm.count", "vehicles"}, // the world writes it
      {"apps.x.vehicles.status", "vehicles"},
      {"apps.x.vehicles.unread", "vehicles"}, // no reader reads it
      {"apps.x.vehicles.fleets.swarm.rally.0", "vehicles"},
      {"apps.x.vehicles.fleets.swarm.rally.0.x.y", "vehicles"},
      {"apps.x.vehicles", "vehicles"},
      {"apps.x.entities.7.x", "entities"},
      {"apps.x.entities.7", "entities"},
      {"apps.x.spawns.points.0.x", "spawns"},
      {"apps.x.physics.gravity", "physics"},
      {"apps.x.physics.stats.hash", "physics"},
      {"apps.x.physics.bodies.lift.pose", "physics"},
      {"apps.x.physics.bodies.lift.velocity", "physics"},
      {"apps.x.scene.world.rev", "scene.world"},
      {"apps.x.scene.world", "scene.world"},
  };
  for (const auto &[path, owner] : owned)
    EXPECT_EQ(refusal(path), "a key its world owns (" + std::string(owner) + ")") << path;
  for (const auto op : {cvc::state_mutation_op::touch, cvc::state_mutation_op::reset_node,
                        cvc::state_mutation_op::delete_subtree})
    EXPECT_EQ(refusal("apps.x.vehicles.fleets.swarm.rally.0.x", op),
              "a key its world owns (vehicles)")
        << "a value only";
  EXPECT_EQ(refusal("apps.x.scene", cvc::state_mutation_op::delete_subtree),
            "a key its world owns (scene.world)");
  EXPECT_EQ(refusal("apps.x.scene.camera"), "") << "the rest of scene is the document's";
}

// SH17d-8b each world subsystem's list and its reader stay in step. The reader names each input
// it reads from its list at compile time (world_inputs.h: one its list lacks does not compile);
// here, each listed input is still named by its reader, so none is listed that nothing reads.
TEST(WorldInputs, EachListedInputIsNamedByItsReader) {
  const fs::path src = fs::path(__FILE__).parent_path().parent_path() / "ariadne";
  if (!fs::exists(src / "world_vehicles.cpp"))
    GTEST_SKIP() << "the readers' sources are not at " << src.string();
  struct Reader {
    std::span<const std::string_view> inputs;
    const char *file, *name;
  };
  const Reader readers[] = {{ca::kVehicleInputs, "world_vehicles.cpp", "vehicle_input"},
                            {ca::kEntityInputs, "world_vehicles.cpp", "entity_input"},
                            {ca::kSpawnInputs, "world_spawns.cpp", "spawn_input"},
                            {ca::kPhysicsInputs, "scene_world.cpp", "physics_input"},
                            {ca::kSceneWorldInputs, "scene_world.cpp", "scene_world_input"}};
  for (const Reader &r : readers) {
    std::ifstream in(src / r.file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    const std::string body = text.str();
    ASSERT_FALSE(body.empty()) << r.file;
    std::set<std::string_view> seen;
    for (const std::string_view input : r.inputs) {
      EXPECT_TRUE(seen.insert(input).second) << r.name << ": " << input << " is listed twice";
      const std::string named = std::string(r.name) + "(\"" + std::string(input) + "\")";
      EXPECT_NE(body.find(named), std::string::npos) << r.file << " never reads " << named;
    }
  }
}

// ── Through the shell: a Runtime with the shell's own document and an application in a process ──

namespace {

struct ShellBackend : ca::Backend {
  std::string pick, toggle;
  std::map<std::string, bool> toggles;
  // SH17d-4a windows drawn, with pictures in them (off: neither, as before).
  bool pictures = false;
  std::map<std::string, cvc::image> published;
  // SH17d-4b menu items drawn with their icons, 16 px, and the look each was last drawn with.
  bool icons = false;
  std::map<std::string, ca::MenuItemLook> looks;
  ca::Capabilities capabilities() const override {
    ca::Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.bitmap = pictures;
    c.menu_icon = icons;
    return c;
  }
  int menu_icon_px() const override { return icons ? 16 : 0; }
  bool menu_item_with(const char *label, const ca::MenuItemLook &look) override {
    looks[label] = look;
    return pick == label;
  }
  void set_image(const std::string &name, const cvc::image &img) override { published[name] = img; }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const ca::Size &, float, bool *) override {
    return pictures;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const ca::Layout &, const char *) override { return false; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *label) override { return pick == label; }
  ca::BoolEdit menu_item_toggle(const char *label, bool current) override {
    toggles[label] = current;
    if (toggle == label)
      return {true, true, !current};
    return {false, false, current};
  }
  ca::BoolEdit checkbox(const char *, bool current) override { return {false, false, current}; }
  ca::IntEdit slider_int(const char *, const char *, int current, int, int) override {
    return {false, false, current};
  }
  ca::DoubleEdit slider_double(const char *, const char *, double current, double, double,
                               const char *) override {
    return {false, false, current};
  }
  ca::IndexEdit combo(const char *, int current, const std::vector<std::string> &) override {
    return {false, false, current};
  }
  ca::StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    ca::StringEdit e;
    e.value = current;
    return e;
  }
};

const char *const kOwnShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - menu_item: Nothing
        on: (+ 1 1)
root:
  - mounts: apps
    processes: { bind: settings.processes }
)";

// SH17d-4b the shell's Apps menu, as shell.ari's: an application's item with the icon set a
// program writes from its meta.icons ((app-info)) at icons.<k>.{src size}.
const char *const kIconShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: Apps
    items:
      - menu_item: Boxed
        icon:
          bind: icons
        on: (+ 1 1)
root:
  - mounts: apps
    processes: { bind: settings.processes }
)";

std::string boxed_doc(const std::string &name) {
  return "meta: { name: " + name + R"(, min_libcvc: "0.0.0" }
state: { ticks: 0, seeded: yes }
init: |
  (state-set "ran" 1)
on_tick: |
  (state-set "ticks" (+ (int (state-get "ticks")) 1))
root:
  - window: )" +
         name +
         R"(
    id: main
    children:
      - text: "from its process"
        bind: from_child
)";
}

// Set an environment variable for a scope and restore the caller's value after it, even on an
// ASSERT (as ariadne_loader_test's): register_cvc_uri_handler reads CVC_ARIADNE_PATH when a load
// registers it.
class ScopedEnv {
public:
  ScopedEnv(const char *name, const char *value) : name_(name) {
    if (const char *old = std::getenv(name)) {
      had_ = true;
      old_ = old;
    }
    put(value);
  }
  ~ScopedEnv() { put(had_ ? old_.c_str() : nullptr); }
  ScopedEnv(const ScopedEnv &) = delete;
  ScopedEnv &operator=(const ScopedEnv &) = delete;

private:
  void put(const char *value) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), value ? value : ""); // "" removes it on Windows
#else
    if (value)
      setenv(name_.c_str(), value, 1);
    else
      unsetenv(name_.c_str());
#endif
  }
  std::string name_;
  bool had_ = false;
  std::string old_;
};

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  std::ofstream(dir / name, std::ios::binary) << text;
  return dir / name;
}

struct Shell : ::testing::Test {
  fs::path dir;
  cvc::app app;
  ShellBackend be;
  std::unique_ptr<ca::AppRuntime> art;
  const std::string sub = "ui.shell.includes.boxed";
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_sandbox_replica_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    art.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void start(ca::SandboxOptions o = test_options(), const char *doc = kOwnShell) {
    const fs::path shell = write_doc(dir, "shell.ari", doc);
    art = std::make_unique<ca::AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    art->runtime().set_sandbox_options(o);
    cvc::state::instance(app)("ui.shell.settings.processes.own").value("1");
    art->load(shell.string());
  }
  ca::Runtime &rt() { return art->runtime(); }
  void frame() {
    rt().render();
    art->drain();
  }
  template <class Pred> bool pump_until(Pred pred, int ms = 60000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
      frame();
      if (pred())
        return true;
      std::this_thread::sleep_for(2ms);
    }
    return pred();
  }
  std::string status() { return val(app, "ui.shell.apps.boxed.status"); }
  std::string error() { return val(app, "ui.shell.apps.boxed.error"); }
  std::shared_ptr<ca::SandboxProcess> process() { return rt().sandbox_process(sub); }
  // Opens boxed.ari in its own process, and waits until its state crosses.
  void open_boxed() {
    const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
    cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
    ASSERT_TRUE(pump_until([&] { return status() == "open" && rt().sandbox_replica(sub); }))
        << status() << ": " << error();
  }
  void click_menu(const std::string &label) {
    be.pick = label;
    frame();
    be.pick.clear();
  }
  void tick(const std::string &label) {
    be.toggle = label;
    frame();
    be.toggle.clear();
  }
};

} // namespace

// Its state crosses both ways through the shell: its programs' writes (in its own process since
// SH17c) reach the shell's copy, and the shell's and its replica's cross too.
TEST_F(Shell, ItsStateCrossesBothWays) {
  start();
  open_boxed();
  const auto p = process();
  ASSERT_TRUE(p);
  ASSERT_TRUE(pump_until([&] {
    const auto t = child_tree(*p);
    return t && t->count(sub + ".ran") && t->at(sub + ".ran") == "1" && t->count(sub + ".ticks") &&
           t->at(sub + ".ticks") != "0";
  })) << "its init: and on_tick: writes reached the replica";
  ASSERT_TRUE(child_write(*p, sub + ".from_child", "hello"));
  ASSERT_TRUE(pump_until([&] { return val(app, sub + ".from_child") == "hello"; }));
  EXPECT_EQ(rt().sandbox_replica(sub)->stats().refused, 0u);
}

// 4.5: past a backlog of 10,000 writes the shell has not applied, the pipe closes and the
// application stops, with the reason. Its memory is not capped (budget.memory 0): 12,000 new keys
// take its process past the default 64 MiB, which SH17e's OS limit enforces where it confines
// the process, and that would stop it first.
TEST_F(Shell, TheBacklogLimitStopsTheApplication) {
  start();
  cvc::state::instance(app)("ui.shell.apps.boxed.budget.memory").value("0");
  open_boxed();
  const auto p = process();
  ASSERT_TRUE(p);
  // No frame runs while it floods: nothing drains its writes.
  ASSERT_TRUE(p->send(dict({{"k", se::value_t("test.flood")},
                            {"path", se::value_t(sub + ".flood")},
                            {"n", se::value_t(std::int64_t{12000})}})));
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 60.0)) << "the pipe closed past the backlog";
  EXPECT_EQ(p->reason(), "killed: it sent more than 10000 changes the shell had not applied yet");
  ASSERT_TRUE(pump_until([&] { return status() == "stopped"; })) << status();
  EXPECT_TRUE(contains(error(), "more than 10000 changes")) << error();
  EXPECT_EQ(rt().sandbox_replica(sub), nullptr);
}

// A reopened mount (Quit, then opened again: another process) gets its state as the shell kept
// it, and no key from outside the mount.
TEST_F(Shell, AReopenedMountsStateArrivesWithNoKeyFromOutsideTheMount) {
  start();
  cvc::state::instance(app)("ui.shell.secret").value("s3cret");
  cvc::state::instance(app)("elsewhere.key").value("s3cret");
  open_boxed();
  const auto first = process();
  ASSERT_TRUE(child_write(*first, sub + ".note", "kept across runs"));
  ASSERT_TRUE(pump_until([&] { return val(app, sub + ".note") == "kept across runs"; }));
  click_menu("Quit Boxed");
  ASSERT_TRUE(first->wait(ca::SandboxState::stopped, 30.0));
  ASSERT_TRUE(pump_until([&] { return rt().sandbox_replica(sub) == nullptr; }));
  tick("Boxed");
  ASSERT_TRUE(pump_until([&] {
    return process() && process() != first && rt().sandbox_replica(sub) &&
           rt().sandbox_replica(sub)->process() == process();
  }));
  const auto t = child_tree(*process());
  ASSERT_TRUE(t);
  EXPECT_EQ(t->count(sub + ".note") ? t->at(sub + ".note") : "", "kept across runs");
  EXPECT_EQ(t->count(sub + ".seeded") ? t->at(sub + ".seeded") : "", "yes");
  // What any app holds of its own (the root, __system.*), the child's included: not the shell's.
  std::set<std::string> own;
  {
    cvc::app fresh;
    cvc::state &top = cvc::state::instance(fresh);
    own.insert(std::string());
    top.traverse([&](std::string path) { own.insert(path); });
  }
  for (const auto &[path, value] : *t) {
    if (own.count(path))
      continue;
    const bool inside = path == sub || path.rfind(sub + ".", 0) == 0;
    const bool above = sub.rfind(path + ".", 0) == 0; // an ancestor of its root, made empty
    EXPECT_TRUE(inside || (above && value.empty())) << path << " = " << value;
    EXPECT_FALSE(contains(value, "s3cret")) << path;
  }
}

// 4.10: with frames paced at 60 Hz, a click delivered in frame N (the shell writes a key under the
// mount, as a widget's edit does) has the application's write in the shell's copy by frame N+1;
// a loaded runner is allowed N+2, and the test records which.
TEST_F(Shell, AClicksWriteIsInTheShellsCopyByTheNextFrame) {
  start();
  open_boxed();
  const auto p = process();
  ASSERT_TRUE(p->send(dict({{"k", se::value_t("test.react")},
                            {"from", se::value_t(sub + ".input.click")},
                            {"to", se::value_t(sub + ".clicked")}})));
  ASSERT_TRUE(p->request(dict({{"k", se::value_t("test.echo")}}), 30.0)) << "react is in";
  constexpr int kClicks = 20;
  constexpr auto kFrame = std::chrono::microseconds(16667);
  int next1 = 0, next2 = 0, later = 0;
  std::vector<int> lags;
  for (int c = 0; c < kClicks; ++c) {
    const std::string mark = "click " + std::to_string(c);
    int lag = -1;
    for (int k = 0; k < 10 && lag < 0; ++k) {
      const auto begin = std::chrono::steady_clock::now();
      if (k == 0)
        cvc::state::instance(app)(sub + ".input.click").value(mark); // frame N
      frame();
      if (k > 0 && val(app, sub + ".clicked") == mark)
        lag = k;
      std::this_thread::sleep_until(begin + kFrame);
    }
    lags.push_back(lag);
    if (lag == 1)
      ++next1;
    else if (lag == 2)
      ++next2;
    else
      ++later;
    for (int k = 0; k < 3; ++k) // a few quiet frames between clicks
      frame();
  }
  std::string seen;
  for (int lag : lags)
    seen += " N+" + std::to_string(lag);
  std::printf("[ sh17 latency ] %d clicks: %d by N+1, %d at N+2, %d later:%s\n", kClicks, next1,
              next2, later, seen.c_str());
  RecordProperty("by_n_plus_1", next1);
  RecordProperty("at_n_plus_2", next2);
  EXPECT_EQ(later, 0) << "every click's write by N+2:" << seen;
}

// Rule 4: it works without GL. The terminal hosts draw what its process wrote.
TEST_F(Shell, TheTerminalHostsDrawWhatItsProcessWrote) {
  if (!ca::FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  for (const bool tvision : {false, true}) {
    if (tvision && !ca::TvisionBackend::available())
      continue;
    SCOPED_TRACE(tvision ? "tvision" : "FTXUI");
    cvc::app term_app;
    std::unique_ptr<ca::FtxuiBackend> fb;
    if (tvision)
      fb = std::make_unique<ca::TvisionBackend>();
    else
      fb = std::make_unique<ca::FtxuiBackend>();
    const fs::path shell = write_doc(dir, "shell.ari", kOwnShell);
    const fs::path doc = write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed"));
    auto term = std::make_unique<ca::AppRuntime>(term_app, "ui.shell");
    term->set_backend(*fb);
    term->runtime().set_sandbox_options(test_options());
    cvc::state &t = cvc::state::instance(term_app);
    t("ui.shell.settings.processes.own").value("1");
    term->load(shell.string());
    t("ui.shell.apps.boxed.uri").value(doc.generic_string());
    const auto draw = [&] {
      std::string s = fb->render_to_string(term->runtime(), 100, 30);
      if (tvision)
        for (const ca::FtxuiBackend::HostedWindow &w : fb->hosted_windows())
          for (const auto &row : fb->render_window(w.id, 60, 10)) {
            for (const ca::TermCell &cell : row)
              s += cell.ch;
            s += '\n';
          }
      return s;
    };
    const auto pump = [&](auto pred) {
      const auto end = std::chrono::steady_clock::now() + 60s;
      while (std::chrono::steady_clock::now() < end && !pred()) {
        draw();
        term->drain();
        std::this_thread::sleep_for(5ms);
      }
      return pred();
    };
    ASSERT_TRUE(pump([&] {
      return val(term_app, "ui.shell.apps.boxed.status") == "open" &&
             term->runtime().sandbox_replica(sub);
    }));
    const auto p = term->runtime().sandbox_process(sub);
    ASSERT_TRUE(p);
    ASSERT_TRUE(child_write(*p, sub + ".from_child", "drawn-from-its-process"));
    std::string screen;
    EXPECT_TRUE(pump([&] {
      screen = draw();
      return contains(screen, "drawn-from-its-process");
    })) << screen;
    term.reset();
  }
}

// SH17d-4b `ari` shows a picture (4.12): on the terminal hosts, an application's `image:` decoded
// in its process is drawn here, in half-block cells, as one decoded here is.
TEST_F(Shell, TheTerminalHostsShowAPictureItsProcessDecoded) {
  if (!ca::FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  // A sandboxed document reads no file:// URI (4.12): its picture is one of libcvc's own (cvc://),
  // on the component search path.
  cvc::image img(64, 64);
  unsigned char *px = img.data();
  for (std::size_t i = 0; i < img.size_bytes(); ++i)
    px[i] = static_cast<unsigned char>(i % 4 == 3 ? 255 : (i % 4) * 90 + (i / 256) % 64);
  fs::create_directories(dir / "pictures");
  std::ofstream(dir / "pictures" / "p.png", std::ios::binary) << cvc::encode_png(img);
  const ScopedEnv search("CVC_ARIADNE_PATH", (dir / "pictures").string().c_str());
  for (const bool tvision : {false, true}) {
    if (tvision && !ca::TvisionBackend::available())
      continue;
    SCOPED_TRACE(tvision ? "tvision" : "FTXUI");
    cvc::app term_app;
    std::unique_ptr<ca::FtxuiBackend> fb;
    if (tvision) {
      fb = std::make_unique<ca::TvisionBackend>(); // hosted: half-blocks always
    } else {
      ca::FtxuiBackend::Options o;
      o.image_color = ca::FtxuiBackend::Options::ImageColor::Color;
      fb = std::make_unique<ca::FtxuiBackend>(o);
    }
    const fs::path shell = write_doc(dir, "shell.ari", kOwnShell);
    const fs::path doc = write_doc(dir, "apps/boxed.ari",
                                   boxed_doc("Boxed") + "      - image: pic\n"
                                                        "        src: cvc://p.png\n"
                                                        "        size: [160, 96]\n"
                                                        "        status: pic\n");
    auto term = std::make_unique<ca::AppRuntime>(term_app, "ui.shell");
    term->set_backend(*fb);
    term->runtime().set_sandbox_options(test_options());
    cvc::state &t = cvc::state::instance(term_app);
    t("ui.shell.settings.processes.own").value("1");
    term->load(shell.string());
    t("ui.shell.apps.boxed.uri").value(doc.generic_string());
    const auto draw = [&] {
      std::string s = fb->render_to_string(term->runtime(), 100, 40);
      if (tvision)
        for (const ca::FtxuiBackend::HostedWindow &w : fb->hosted_windows())
          for (const auto &row : fb->render_window(w.id, 60, 20)) {
            for (const ca::TermCell &cell : row)
              s += cell.ch;
            s += '\n';
          }
      return s;
    };
    const auto pump = [&](auto pred) {
      const auto end = std::chrono::steady_clock::now() + 60s;
      while (std::chrono::steady_clock::now() < end && !pred()) {
        draw();
        term->drain();
        std::this_thread::sleep_for(5ms);
      }
      return pred();
    };
    ASSERT_TRUE(pump([&] { return val(term_app, sub + ".pic") == "ready"; }))
        << val(term_app, "ui.shell.apps.boxed.status") << ": " << val(term_app, sub + ".pic") << " "
        << val(term_app, sub + ".pic.error");
    const std::shared_ptr<ca::SandboxDecodeRoute> route = term->runtime().sandbox_decodes(sub);
    ASSERT_TRUE(route);
    EXPECT_EQ(route->stats().pictures, 1u) << "decoded in its process";
    std::string screen;
    std::size_t blocks = 0;
    EXPECT_TRUE(pump([&] {
      screen = draw();
      blocks = 0;
      for (std::size_t i = 0; (i = screen.find("\xe2\x96\x80", i)) != std::string::npos; i += 3)
        ++blocks; // "▀"
      return blocks >= 20;
    })) << blocks
        << " half-block cells\n"
        << screen;
    term.reset();
  }
}

// SH17d its data: block is decoded in its process (sandbox_readers.h): the volume lands as a
// volume decoded here would, under a store node of its mount's own, and the mount's memory counts
// it. Stopped, its process decodes no more.
TEST_F(Shell, ItsDataIsDecodedInItsProcessAndCountsAgainstItsMemory) {
  start();
  cvc::volume vol(app, cvc::dimension(32, 32, 32), cvc::Float);
  for (int k = 0; k < 32; ++k)
    vol(1, 2, k, k * 0.5);
  const fs::path doc =
      write_doc(dir, "apps/boxed.ari", boxed_doc("Boxed") + "data:\n  vol: { uri: v.rawiv }\n");
  vol.write((dir / "apps" / "v.rawiv").generic_string());
  cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
  ASSERT_TRUE(pump_until([&] { return status() == "open" && rt().sandbox_replica(sub); }))
      << status() << ": " << error();
  // <sub>.data.vol links to its store node.
  const std::string entry = sub + ".data.vol";
  std::string node;
  ASSERT_TRUE(pump_until([&] {
    node = cvc::state::instance(app)(entry).linkTarget();
    const std::string st = node.empty() ? std::string() : val(app, node + ".status");
    return st == "ready" || st == "error";
  })) << node;
  ASSERT_EQ(val(app, node + ".status"), "ready") << val(app, node + ".error");
  const std::shared_ptr<ca::SandboxDecodeRoute> route = rt().sandbox_decodes(sub);
  ASSERT_TRUE(route);
  EXPECT_EQ(route->stats().decoded, 1u) << "decoded in its process";
  const auto got = boost::any_cast<std::shared_ptr<const cvc::volume>>(
      cvc::state::instance(app)(node + ".volume").data());
  ASSERT_TRUE(got);
  const cvc::volume want(app, (dir / "apps" / "v.rawiv").generic_string());
  EXPECT_EQ(got->voxel_dimensions(), want.voxel_dimensions());
  EXPECT_EQ(0, std::memcmp(**got, *want, 32 * 32 * 32 * 4));
  EXPECT_GE(route->held_bytes(), 32u * 32 * 32 * 4);
  // 4.6 the mount's memory counts what the store keeps of it.
  EXPECT_TRUE(pump_until([&] {
    return std::atof(val(app, "ui.shell.ariadne.apps.boxed.budget.memory").c_str()) >=
           32.0 * 32 * 32 * 4;
  })) << val(app, "ui.shell.ariadne.apps.boxed.budget.memory");

  // Its process stopped on its own: a reload fails saying so.
  ASSERT_TRUE(process()->send(se::make_dict({{"k", se::value_t(std::string("test.crash"))}})));
  ASSERT_TRUE(pump_until([&] { return status() == "stopped"; })) << status();
  ca::DataStore::of(app)->reload(node);
  EXPECT_FALSE(ca::DataStore::of(app)->wait(node, 30));
  EXPECT_EQ(val(app, node + ".error"), "its sandbox process is not running");
}

// SH17d-9 a document in its own process reads its data's status, error and progress as it would in
// the shell's process: an on_tick that waits for its data to be ready before it starts (as
// tight_cocone_lab's and volume_filters' do) starts, and one whose data failed reads why. A write
// to them from its process is refused and answered, and the store's are unchanged.
TEST_F(Shell, ADocumentThatWaitsForItsDataStartsInItsOwnProcess) {
  start();
  const std::string waits = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { started: "0", failed: "" }
data:
  vol: { uri: v.rawiv }
  gone: { uri: missing.rawiv }
on_tick: |
  (if (and (= (state-get "data.vol.status") "ready") (!= (state-get "started") "1"))
      (state-set "started" "1")
      #f)
  (if (= (state-get "data.gone.status") "error")
      (state-set "failed" (state-get "data.gone.error"))
      #f)
root:
  - window: Boxed
    id: main
    children:
      - text: "started"
        bind: started
)";
  const fs::path doc = write_doc(dir, "apps/boxed.ari", waits);
  cvc::volume vol(app, cvc::dimension(8, 8, 8), cvc::Float);
  vol.write((dir / "apps" / "v.rawiv").generic_string());
  cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
  ASSERT_TRUE(pump_until([&] { return status() == "open" && rt().sandbox_replica(sub); }))
      << status() << ": " << error();
  const auto p = process();
  ASSERT_TRUE(p && p->state() == ca::SandboxState::running);
  const std::string vol_node = cvc::state::instance(app)(sub + ".data.vol").linkTarget();
  const std::string gone_node = cvc::state::instance(app)(sub + ".data.gone").linkTarget();
  ASSERT_FALSE(vol_node.empty());
  ASSERT_FALSE(gone_node.empty());
  EXPECT_TRUE(pump_until([&] { return val(app, sub + ".started") == "1"; }))
      << "its data is " << val(app, vol_node + ".status") << ": " << val(app, vol_node + ".error");
  ASSERT_EQ(val(app, gone_node + ".status"), "error");
  EXPECT_TRUE(pump_until([&] {
    return val(app, sub + ".failed") == val(app, gone_node + ".error");
  })) << val(app, sub + ".failed");
  EXPECT_FALSE(val(app, sub + ".failed").empty());
  // From its process, a write to one is refused and answered; the store's is unchanged.
  ASSERT_TRUE(child_write(*p, sub + ".data.vol.status", "forged"));
  const auto refused = [&] {
    const ca::SandboxReplicaStats s = rt().sandbox_replica(sub)->stats();
    const auto it = s.refused_by.find("a key the shell owns (its dataset's status)");
    return it == s.refused_by.end() ? 0u : static_cast<unsigned>(it->second);
  };
  ASSERT_TRUE(pump_until([&] { return refused() == 1; }));
  EXPECT_TRUE(pump_until([&] {
    const auto t = child_tree(*p);
    return t && t->count(sub + ".data.vol.status") && t->at(sub + ".data.vol.status") == "ready";
  })) << "answered with the store's";
  EXPECT_EQ(val(app, vol_node + ".status"), "ready");
}

// SH17d-10 a document in its own process puts one of its data's outputs again under another name
// and waits for that one before it starts, as volume_filters' on_tick does (data-put of
// data.ct.volume as original). No output crosses (a call's arguments are at most 64 KiB of CBOR):
// its process reads a reference to each one (state-data-get), which crosses back by name, and the
// shell puts the store's own payload. The dataset's rev is read there too, and a write to an
// output from its process is refused and answered.
TEST_F(Shell, ADocumentPutsItsDataAgainUnderAnotherNameInItsOwnProcess) {
  start();
  const std::string puts = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { started: "0", rev: "" }
data:
  vol: { uri: v.rawiv }
on_tick: |
  (if (and (= (state-get "data.vol.status") "ready") (is-null (state-data-get "data.vol.original")))
      (data-put "vol" "original" (state-data-get "data.vol.volume"))
      #f)
  (if (and (!= (state-get "started") "1") (not (is-null (state-data-get "data.vol.original"))))
      (begin (state-set "started" "1")
             (state-set "rev" (state-get "data.vol.rev")))
      #f)
root:
  - window: Boxed
    id: main
    children:
      - text: "started"
        bind: started
)";
  const fs::path doc = write_doc(dir, "apps/boxed.ari", puts);
  cvc::volume vol(app, cvc::dimension(8, 8, 8), cvc::Float);
  vol.write((dir / "apps" / "v.rawiv").generic_string());
  // A file's document is sandboxed (its principal is its file's, in process too): data-put is a
  // verb it calls only when the shell's entry grants it (SH12).
  cvc::state::instance(app)("ui.shell.apps.boxed.verbs").value("data-put");
  cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
  ASSERT_TRUE(pump_until([&] { return status() == "open" && rt().sandbox_replica(sub); }))
      << status() << ": " << error();
  const auto p = process();
  ASSERT_TRUE(p && p->state() == ca::SandboxState::running);
  const std::string vol_node = cvc::state::instance(app)(sub + ".data.vol").linkTarget();
  ASSERT_FALSE(vol_node.empty());
  EXPECT_TRUE(pump_until([&] { return val(app, sub + ".started") == "1"; }))
      << "its data is " << val(app, vol_node + ".status") << "; " << [&] {
           std::string all;
           for (const cvc::notification_entry &e : cvc::notifications(app))
             all += e.text + "; ";
           return all;
         }();
  // The store holds what it put: the decoder's own volume, by the same pointer.
  cvc::state &tree = cvc::state::instance(app);
  using held = std::shared_ptr<const cvc::volume>;
  cvc::state *const original = tree.findDescendant(vol_node + ".original");
  ASSERT_NE(original, nullptr) << "no output 'original' in the store";
  const boost::any put = original->data(), decoded = tree(vol_node + ".volume").data();
  const held *a = boost::any_cast<held>(&put), *b = boost::any_cast<held>(&decoded);
  ASSERT_TRUE(a && b && *a);
  EXPECT_EQ(a->get(), b->get());
  EXPECT_EQ(original->value(), "original");
  // Its process read the dataset's rev, and holds each output by its name, as the store has them.
  EXPECT_FALSE(val(app, sub + ".rev").empty());
  EXPECT_TRUE(pump_until([&] {
    const auto t = child_tree(*p);
    return t && t->count(sub + ".data.vol.rev") &&
           t->at(sub + ".data.vol.rev") == val(app, vol_node + ".rev") &&
           t->count(sub + ".data.vol.original") &&
           t->at(sub + ".data.vol.original") == "original" && t->count(sub + ".data.vol.volume");
  })) << "rev "
      << val(app, vol_node + ".rev");
  // From its process, a write to an output is refused and answered; the store's is unchanged.
  ASSERT_TRUE(child_write(*p, sub + ".data.vol.original", "forged"));
  const auto refused = [&] {
    const ca::SandboxReplicaStats s = rt().sandbox_replica(sub)->stats();
    const auto it = s.refused_by.find("a key the shell owns (its dataset's output original)");
    return it == s.refused_by.end() ? 0u : static_cast<unsigned>(it->second);
  };
  ASSERT_TRUE(pump_until([&] { return refused() == 1; }));
  EXPECT_TRUE(pump_until([&] {
    const auto t = child_tree(*p);
    return t && t->count(sub + ".data.vol.original") &&
           t->at(sub + ".data.vol.original") == "original";
  })) << "answered with the store's";
  EXPECT_EQ(tree(vol_node + ".original").value(), "original");
  EXPECT_EQ(boost::any_cast<held>(tree(vol_node + ".original").data()).get(), b->get());
}

// SH17d-4a a picture its widget shows is decoded in its process, fitted and drawn in the shell, and
// what the shell keeps of it counts against its memory.
TEST_F(Shell, ItsPicturesAreDecodedInItsProcessAndCountAgainstItsMemory) {
  be.pictures = true;
  // A sandboxed document reads no file:// URI (4.12): its picture is one of libcvc's own (cvc://),
  // found on the component search path, which each load reads from CVC_ARIADNE_PATH.
  cvc::image img(1000, 1000);
  unsigned char *px = img.data();
  for (std::size_t i = 0; i < img.size_bytes(); ++i)
    px[i] = static_cast<unsigned char>(i % 4 == 3 ? 255 : (i / 4) % 251);
  fs::create_directories(dir / "pictures");
  std::ofstream(dir / "pictures" / "p.png", std::ios::binary) << cvc::encode_png(img);
  const ScopedEnv search("CVC_ARIADNE_PATH", (dir / "pictures").string().c_str());
  start();
  const fs::path doc = write_doc(dir, "apps/boxed.ari",
                                 boxed_doc("Boxed") + "      - image: pic\n"
                                                      "        src: cvc://p.png\n"
                                                      "        size: [24, 24]\n"
                                                      "        status: pic\n");
  cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
  ASSERT_TRUE(pump_until([&] { return status() == "open" && rt().sandbox_replica(sub); }))
      << status() << ": " << error();
  const std::shared_ptr<ca::SandboxDecodeRoute> route = rt().sandbox_decodes(sub);
  ASSERT_TRUE(route);
  ASSERT_TRUE(pump_until([&] { return val(app, sub + ".pic") == "ready"; }))
      << "status '" << val(app, sub + ".pic") << "': " << val(app, sub + ".pic.error")
      << "; pictures " << route->stats().pictures << ", failed " << route->stats().failed;
  EXPECT_EQ(route->stats().pictures, 1u) << "decoded in its process";
  // Its raster, fitted here to the 24 px box at the display's scale, is the backend's to draw.
  bool fitted = false;
  for (const auto &[name, raster] : be.published)
    fitted = fitted || (raster.width() == raster.height() && raster.width() >= 24 &&
                        raster.width() <= 96 && raster.data()[3] == 255);
  EXPECT_TRUE(fitted) << be.published.size() << " published";
  // 4.6 the mount's memory counts the picture the cache keeps for it (1000 x 1000, RGBA8).
  EXPECT_TRUE(pump_until([&] {
    return std::atof(val(app, "ui.shell.ariadne.apps.boxed.budget.memory").c_str()) >=
           1000.0 * 1000 * 4;
  })) << val(app, "ui.shell.ariadne.apps.boxed.budget.memory");
}

// SH17d-7b a video its widget plays is decoded in its process: the Runtime gives the widget's
// player its mount's route (PlayerSource::feed), and a feed from it opens there, in
// ari-sandbox-test's scripted player (the factory here stands in for cvcMedia's presenter).
TEST_F(Shell, ItsVideosAreDecodedInItsProcess) {
  namespace am = cvc::ariadne::media;
  be.pictures = true;
  am::set_play_policy(app, am::PlayPolicy::Always); // over SSH too: nothing plays sound here
  std::vector<std::string> made; // each player's scope, and what its feed's open said
  am::register_player_factory(app, [&made](const am::PlayerSource &src) {
    std::string said = "no route";
    if (src.feed) {
      am::FeedOptions o;
      o.box_w = 64;
      o.box_h = 36;
      am::FeedOpened opened;
      std::string why;
      const std::unique_ptr<am::MediaFeed> f = src.feed();
      said = f->open("test-feed duration=1", o, opened, why) ? "opened" : why;
    }
    made.push_back(src.scope + ": " + said);
    return std::unique_ptr<am::Player>();
  });
  start();
  const fs::path doc = write_doc(dir, "apps/boxed.ari",
                                 boxed_doc("Boxed") + "      - video: clip\n"
                                                      "        src: cvc://clip.webm\n"
                                                      "        size: [64, 36]\n");
  cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
  ASSERT_TRUE(pump_until([&] { return status() == "open" && rt().sandbox_replica(sub); }))
      << status() << ": " << error();
  ASSERT_TRUE(pump_until([&] { return !made.empty(); })) << "no player made";
  EXPECT_EQ(made.front(), sub + ": opened");
  const std::shared_ptr<ca::SandboxPlayerRoute> route = rt().sandbox_players(sub);
  ASSERT_TRUE(route);
  EXPECT_EQ(route->stats().opened, 1u) << "opened in its process";
  // The shell's own scope has no route: a video of the shell's is not sent to any process.
  EXPECT_FALSE(static_cast<bool>(am::player_route(app, "ui.shell")));
}

// SH17d-4b an application's icon in the shell's Apps menu (the set a program wrote from its
// meta.icons) is decoded in the decode-only process, before any application's process exists, and
// drawn here.
TEST_F(Shell, AnApplicationsIconIsDecodedInTheDecodeOnlyProcess) {
  be.icons = true;
  fs::create_directories(dir / "icons");
  std::ofstream(dir / "icons" / "boxed.png", std::ios::binary)
      << cvc::encode_png(cvc::image(64, 64));
  start(test_options(), kIconShell);
  cvc::state &t = cvc::state::instance(app);
  t("ui.shell.icons.0.src").value(ca::icon_uri((dir / "icons" / "boxed.png").string(), ""));
  t("ui.shell.icons.0.size").value("64");
  t("ui.shell.icons.1.src").value("");
  ASSERT_TRUE(pump_until([&] { return !be.looks["Boxed"].icon.empty(); }))
      << "its letter '" << be.looks["Boxed"].letter << "'";
  const std::shared_ptr<ca::SandboxDecodeOnly> d = rt().sandbox_decode_only();
  ASSERT_TRUE(d);
  EXPECT_EQ(d->stats().pictures, 1u);
  EXPECT_EQ(d->started(), 1);
  EXPECT_FALSE(process()) << "no application's process";
  EXPECT_EQ(rt().media_cache()->stats().routed_decodes, 1);
  EXPECT_EQ(be.published.count(be.looks["Boxed"].icon), 1u) << "drawn here";
}

// SH17d-4b with sandboxed documents run in this process (the setting off), an application's icon
// is decoded here, as before: no decode-only process.
TEST_F(Shell, WithProcessesOffAnApplicationsIconIsDecodedHere) {
  be.icons = true;
  fs::create_directories(dir / "icons");
  std::ofstream(dir / "icons" / "boxed.png", std::ios::binary)
      << cvc::encode_png(cvc::image(64, 64));
  start(test_options(), kIconShell);
  cvc::state &t = cvc::state::instance(app);
  t("ui.shell.settings.processes.own").value("0");
  t("ui.shell.icons.0.src").value(ca::icon_uri((dir / "icons" / "boxed.png").string(), ""));
  t("ui.shell.icons.0.size").value("64");
  t("ui.shell.icons.1.src").value("");
  ASSERT_TRUE(pump_until([&] { return !be.looks["Boxed"].icon.empty(); }));
  EXPECT_FALSE(rt().sandbox_decode_only());
  EXPECT_EQ(rt().media_cache()->stats().routed_decodes, 0);
  EXPECT_EQ(rt().media_cache()->stats().decodes, 1);
}

// ── The bench point sh17.roundtrip (CVC_SH17_BENCH=1): run locally, recorded in the PR ──

namespace {
bool bench_enabled() {
  const char *v = std::getenv("CVC_SH17_BENCH");
  return v && std::string(v) == "1";
}
struct Quantiles {
  double p50 = 0, p99 = 0, max = 0;
};
Quantiles quantiles(std::vector<double> us) {
  std::sort(us.begin(), us.end());
  Quantiles q;
  if (us.empty())
    return q;
  q.p50 = us[us.size() / 2];
  q.p99 = us[std::min(us.size() - 1, (us.size() * 99) / 100)];
  q.max = us.back();
  return q;
}
} // namespace

TEST_F(Replicated, Sh17RoundtripBench) {
  if (!bench_enabled())
    GTEST_SKIP() << "set CVC_SH17_BENCH=1 to run the bench point sh17.roundtrip";
  open();
  constexpr int kWarm = 50, kN = 2000;
  // A call's round trip: a control message to the child and its reply, as SH17c's calls will go
  // (CBOR in a Message frame each way).
  std::vector<double> call;
  for (int i = 0; i < kWarm + kN; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    ASSERT_TRUE(p->request(dict({{"k", se::value_t("test.echo")}}), 10.0));
    const double us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    if (i >= kWarm)
      call.push_back(us);
  }
  // A click's trivial write: the shell writes a key under the mount, the child's reaction writes
  // another, and it is applied in the shell's copy (pump, the child, the gate, apply).
  ASSERT_TRUE(p->send(dict({{"k", se::value_t("test.react")},
                            {"from", se::value_t("apps.x.input.click")},
                            {"to", se::value_t("apps.x.clicked")}})));
  ASSERT_TRUE(p->request(dict({{"k", se::value_t("test.echo")}}), 10.0));
  std::vector<double> click;
  for (int i = 0; i < kWarm + kN; ++i) {
    const std::string mark = std::to_string(i);
    const auto t0 = std::chrono::steady_clock::now();
    tree()("apps.x.input.click").value(mark);
    r->pump();
    while (val(app, "apps.x.clicked") != mark)
      r->apply();
    const double us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    if (i >= kWarm)
      click.push_back(us);
  }
  const Quantiles c = quantiles(call), w = quantiles(click);
  std::printf("BENCH sh17.roundtrip kind=call n=%d p50_us=%.1f p99_us=%.1f max_us=%.1f\n", kN,
              c.p50, c.p99, c.max);
  std::printf("BENCH sh17.roundtrip kind=click_write n=%d p50_us=%.1f p99_us=%.1f max_us=%.1f\n",
              kN, w.p50, w.p99, w.max);
  RecordProperty("call_p50_us", std::to_string(c.p50));
  RecordProperty("call_p99_us", std::to_string(c.p99));
  RecordProperty("click_write_p50_us", std::to_string(w.p50));
  RecordProperty("click_write_p99_us", std::to_string(w.p99));
  EXPECT_LT(w.p99, 2000.0) << "4.10's budget: the transport's round trip at most 2 ms at p99";
}
