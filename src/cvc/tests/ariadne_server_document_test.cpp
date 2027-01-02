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

// The document a relay runs (cvc/ariadne/server_document.h, arisrv --doc): its server: block, the
// namespaces it publishes through holes in its chroot, the room it reads, what a relay's shard
// scoped by it sends, and the programs and guests its clients send it to run (client_programs:,
// client_guests:, the latter with a fake engine here).
// room_relay_integration_test.cpp has the same over a relay's transports.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cvc/ariadne/avatar_sim.h> // avatar_intent: the people walking (OW7b)
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/holon.h>  // the relay's holon, which runs the document's world (OW7b)
#include <cvc/ariadne/loader.h> // LoadResult: the load hook that sets the room's rate
#include <cvc/ariadne/proc_host.h> // a relay's client never reaches proc-* (IO-9a)
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/script_engine.h> // a client guest's engine (client_guests:)
#include <cvc/ariadne/server_document.h>
#include <cvc/ariadne/value.h>
#include <cvc/ariadne/world_people.h> // the world's people (OW3)
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/core/app.h>
#include <cvc/physics/backend.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/exceptions.h> // dsl_error
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <initializer_list>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace ari = cvc::ariadne;

namespace {

constexpr const char *kRoom = "standup";

// A fresh directory, removed on scope-out.
struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device rd;
    path = fs::temp_directory_path() /
           ("srvdoc-test-" + std::to_string(rd()) + "-" + std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  std::string write(const std::string &name, const std::string &text) const {
    std::ofstream(path / name, std::ios::binary) << text;
    return (path / name).string();
  }
};

ari::Value scalar(const std::string &s) {
  ari::Value v;
  v.scalar = s;
  return v;
}

ari::Value seq(const std::vector<std::string> &items) {
  ari::Value v;
  v.kind = ari::Value::Kind::Sequence;
  for (const std::string &s : items)
    v.items.push_back(scalar(s));
  return v;
}

ari::Value map(std::vector<ari::Value::Entry> entries) {
  ari::Value v;
  v.kind = ari::Value::Kind::Map;
  v.entries = std::move(entries);
  return v;
}

std::string value_at(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string("<absent>");
}

// A server document that publishes `echo`, writes it and its own state at init:, keeps a tick
// count in echo.ticks, and reads the room's topic through its room view.
const char *const kEchoDoc = R"(meta: { name: echo server, min_libcvc: 3.7.5 }
server:
  publish: [echo]
init: |
  (state-set "echo.status" "up")
  (state-set "own.note" "the document's own")
  (state-set-tree "echo.jobs" (dict "a" 1 "b" 2))
  (state-set "seen_topic" (state-get "room.topic"))
  (state-set "room.topic" "rewritten by the document")
on_tick: (state-incr "echo.ticks")
)";

} // namespace

TEST(ServerBlockTest, PublishTakesAListOrOneName) {
  ari::ServerBlock b;
  std::vector<std::string> w;
  EXPECT_EQ(
      ari::parse_server_block(map({{"publish", seq({"cyprov", "apps.board", "cyprov"})}}), b, &w),
      "");
  EXPECT_TRUE(b.present);
  EXPECT_EQ(b.publish, (std::vector<std::string>{"cyprov", "apps.board"})) << "repeats kept once";
  EXPECT_TRUE(w.empty());

  EXPECT_EQ(ari::parse_server_block(map({{"publish", scalar("cyprov")}}), b), "");
  EXPECT_EQ(b.publish, (std::vector<std::string>{"cyprov"}));

  EXPECT_EQ(ari::parse_server_block(scalar(""), b), "") << "a bare server: publishes nothing";
  EXPECT_TRUE(b.present);
  EXPECT_TRUE(b.publish.empty());

  EXPECT_EQ(ari::parse_server_block(map({{"publish", seq({"x"})}, {"listen", scalar("1")}}), b, &w),
            "");
  ASSERT_EQ(w.size(), 1u);
  EXPECT_NE(w[0].find("unknown key 'listen'"), std::string::npos) << w[0];
}

TEST(ServerBlockTest, RefusesWhatItCannotPublish) {
  ari::ServerBlock b;
  const auto error_for = [&](const std::vector<std::string> &names) {
    return ari::parse_server_block(map({{"publish", seq(names)}}), b);
  };
  // The relay's own roots.
  EXPECT_NE(error_for({"conf"}).find("the relay's room tree"), std::string::npos);
  EXPECT_NE(error_for({"conf.rooms.standup.extra"}).find("under conf"), std::string::npos);
  EXPECT_NE(error_for({"ui.docs.arisrv.own"}).find("under ui"), std::string::npos);
  EXPECT_NE(error_for({"arisrv"}).find("the relay's own records"), std::string::npos);
  EXPECT_NE(error_for({"arisrv.clients"}).find("under arisrv"), std::string::npos);
  EXPECT_NE(error_for({"ariadne.limits"}).find("the host's settings"), std::string::npos);
  EXPECT_NE(error_for({"state_exec"}).find("the host's settings"), std::string::npos);
  EXPECT_NE(error_for({"room"}).find("view of the relay's room"), std::string::npos);
  // Names that are not dotted identifiers.
  for (const char *bad : {"9lives", "a..b", "a b", ".a", "a.", "a-b"})
    EXPECT_NE(error_for({bad}).find("not a dotted path of identifiers"), std::string::npos) << bad;
  EXPECT_NE(error_for({""}).find("empty"), std::string::npos);
  // One namespace inside another.
  EXPECT_NE(error_for({"cyprov", "cyprov.jobs"}).find("overlap"), std::string::npos);
  EXPECT_NE(error_for({"cyprov.jobs", "cyprov"}).find("overlap"), std::string::npos);
  EXPECT_EQ(error_for({"cyprov", "cyprovx"}), "") << "a dot-segment boundary, not an overlap";
  // Not a list of names.
  EXPECT_NE(ari::parse_server_block(seq({"cyprov"}), b).find("expects a map"), std::string::npos);
  EXPECT_NE(
      ari::parse_server_block(map({{"publish", map({{"cyprov", scalar("1")}})}}), b).find("list"),
      std::string::npos);
}

// The whole round: read the server: block, scope a relay's shard by it, load the document, run a
// few relay steps. What the document writes under echo lands on the app tree's echo (through the
// hole), its own state stays under its prefix, the room is read-only to it, and the shard sends
// echo and the room tree but nothing of the document's own.
TEST(ServerDocumentTest, PublishesThroughItsHolesAndKeepsItsOwnState) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kEchoDoc);
  cvc::app app;
  cvc::state::instance(app)("conf.rooms.standup.topic").value(std::string("standup at ten"));

  cvc::state_cluster_shard shard(app, "conf", "server");
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  EXPECT_EQ(doc.block().publish, (std::vector<std::string>{"echo"}));
  doc.scope(shard);
  EXPECT_EQ(shard.publish_prefixes(), (std::vector<std::string>{"conf", "echo"}));
  shard.attach();

  const std::vector<std::string> warnings = doc.load(path);
  for (const std::string &w : warnings)
    ADD_FAILURE() << "warning: " << w;
  for (int i = 0; i < 6; ++i)
    doc.step(240 + i, (240 + i) / 120.0); // the relay's world clock, at 120 Hz

  // Published, at the app tree's own paths.
  EXPECT_EQ(value_at(app, "echo.status"), "up");
  EXPECT_EQ(value_at(app, "echo.jobs.a"), "1");
  EXPECT_EQ(value_at(app, "echo.jobs.b"), "2");
  EXPECT_GE(std::atoi(value_at(app, "echo.ticks").c_str()), 3) << "on_tick: runs every step";
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.sim.tick"), "245")
      << "the world clock, as programs see it";
  EXPECT_NEAR(std::atof(value_at(app, "ui.docs.arisrv.sim.time").c_str()), 245 / 120.0, 1e-9);
  // The document's own state, under its prefix; and the hole is a link, not a copy.
  EXPECT_EQ(doc.prefix(), "ui.docs.arisrv");
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.own.note"), "the document's own");
  EXPECT_EQ(value_at(app, "own.note"), "<absent>");
  cvc::state *hole = cvc::state::instance(app).findDescendant("ui.docs.arisrv.echo");
  ASSERT_NE(hole, nullptr);
  EXPECT_TRUE(hole->isLink());
  EXPECT_EQ(hole->linkTarget(), "echo");
  // The room, read through `room`, and never written through it.
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.seen_topic"), "standup at ten");
  EXPECT_EQ(value_at(app, "conf.rooms.standup.topic"), "standup at ten");

  // What the relay would send: the published writes, nothing of the document's own.
  std::set<std::string> sent;
  for (const cvc::state_mutation &m : shard.drain_local()) {
    sent.insert(m.path);
    EXPECT_TRUE(m.path.rfind("echo", 0) == 0 || m.path.rfind("conf", 0) == 0)
        << m.path << " would leave the relay";
  }
  EXPECT_TRUE(sent.count("echo.status"));
  EXPECT_TRUE(sent.count("echo.ticks"));
  for (const auto &e : shard.snapshot())
    EXPECT_EQ(e.path.rfind("ui", 0), std::string::npos) << e.path << " in a joiner's snapshot";
  shard.detach();
}

// The documented way to take entries out of a published namespace: rewrite their parent with
// state-set-tree, which replaces the subtree through the hole. (state-delete walks the physical
// path, ARIADNE.md 7.4, so it does not reach through.) The entry it drops goes out as a delete, so
// clients lose it too.
TEST(ServerDocumentTest, SetTreeThroughTheHoleRemovesEntries) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", R"(meta: { name: jobs, min_libcvc: 3.7.5 }
server: { publish: [echo] }
init: |
  (state-set-tree "echo.jobs" (dict "a" 1 "b" 2))
  (state-set-tree "echo.jobs" (dict "a" 3))
)");
  cvc::app app;
  cvc::state_cluster_shard shard(app, "conf", "server");
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.scope(shard);
  shard.attach();
  doc.load(path);
  EXPECT_EQ(value_at(app, "echo.jobs.a"), "3");
  EXPECT_EQ(value_at(app, "echo.jobs.b"), "<absent>");
  std::vector<std::string> deletes;
  for (const cvc::state_mutation &m : shard.drain_local())
    if (m.op == cvc::state_mutation_op::delete_subtree)
      deletes.push_back(m.path);
  EXPECT_EQ(deletes, (std::vector<std::string>{"echo.jobs.b"}));
  shard.detach();
}

// The relay was set up (its shard scoped) for the server: block it read. A document whose block
// says otherwise by the time it loads does not run.
TEST(ServerDocumentTest, LoadRefusesAServerBlockThatChanged) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kEchoDoc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  dir.write("server.ari", R"(meta: { name: changed, min_libcvc: 3.7.5 }
server: { publish: [other] }
init: (state-set "other.x" "1")
)");
  try {
    doc.load(path);
    FAIL() << "the load ran a document the relay was not set up for";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("publishes [other] now"), std::string::npos) << e.what();
  }
  EXPECT_EQ(value_at(app, "other.x"), "<absent>");
}

TEST(ServerDocumentTest, ReadReportsABadServerBlock) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  const std::string bad = dir.write("bad.ari", "meta: { name: bad, min_libcvc: 3.7.5 }\n"
                                               "server: { publish: [conf] }\n");
  EXPECT_NE(doc.read(bad).find("server: publish: 'conf' is under conf"), std::string::npos);
  const std::string broken = dir.write("broken.ari", "server: [unclosed\n");
  EXPECT_NE(doc.read(broken), "");
  EXPECT_NE(doc.read((dir.path / "missing.ari").string()), "");
  // A document without a server: block publishes nothing, and runs.
  const std::string plain = dir.write("plain.ari", "meta: { name: plain, min_libcvc: 3.7.5 }\n"
                                                   "init: (state-set \"x\" \"1\")\n");
  ASSERT_EQ(doc.read(plain), "");
  EXPECT_FALSE(doc.block().present);
  EXPECT_TRUE(doc.block().publish.empty());
  doc.load(plain);
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.x"), "1");
}

// (quit [code]) is how a server document stops its relay: arisrv exits with the code.
TEST(ServerDocumentTest, QuitAsksTheRelayToStop) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("quit.ari", "meta: { name: quit, min_libcvc: 3.7.5 }\n"
                                                 "on_tick: (quit 3)\n");
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);
  for (int i = 0; i < 5 && !doc.should_close(); ++i)
    doc.step(i, i / 120.0);
  EXPECT_TRUE(doc.should_close());
  EXPECT_EQ(doc.exit_code(), 3);
}

// A failed init: is one of the load's warnings, not an error: the relay serves the rest. The
// runtime says so apart (AppRuntime::init_failed), for arisrvx check, which fails on it (ACV-9).
TEST(ServerDocumentTest, AFailedInitIsAWarningTheHostCanAskAbout) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string bad = dir.write("bad.ari", "meta: { name: bad init, min_libcvc: 3.7.5 }\n"
                                               "init: (assert (= 1 2) \"no seed\")\n");
  const std::string good = dir.write("good.ari", "meta: { name: good init, min_libcvc: 3.7.5 }\n"
                                                 "init: (state-set \"own.seeded\" 1)\n");
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  EXPECT_FALSE(doc.runtime().init_failed()) << "nothing loaded yet";
  ASSERT_EQ(doc.read(bad), "");
  const std::vector<std::string> warnings = doc.load(bad);
  EXPECT_TRUE(std::any_of(warnings.begin(), warnings.end(), [](const std::string &w) {
    return w.find("init: script failed: AssertionError: assertion failed: no seed") !=
           std::string::npos;
  })) << ::testing::PrintToString(warnings);
  EXPECT_TRUE(doc.runtime().init_failed());
  EXPECT_TRUE(doc.load(good).empty());
  EXPECT_FALSE(doc.runtime().init_failed()) << "the last load's, not an earlier one's";
}

// A relay never runs a document's tests: block (its tests run in a client, ari test --relay), so
// it does not check what they call: 4.0.19 logged a line at start for each room verb they called,
// which a relay has none of (cyprty's room rules, ACV-9). A run that runs them (set_test_run, as
// ari test's DocumentTest does) still checks.
TEST(ServerDocumentTest, TheRelayDoesNotCheckTheCallsOfTestsItNeverRuns) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("rules.ari", "meta: { name: rules, min_libcvc: 3.7.5 }\n"
                                                  "init: (state-set \"own.up\" 1)\n"
                                                  "tests:\n"
                                                  "  joins: |\n"
                                                  "    (room-join \"\" \"r\" (dict))\n"
                                                  "  picks: (room-set-archetype nil \"g1\")\n");
  const auto calls = [](const std::vector<std::string> &warnings) {
    return std::count_if(warnings.begin(), warnings.end(), [](const std::string &w) {
      return w.find("which this host does not provide") != std::string::npos;
    });
  };
  {
    cvc::app app;
    ari::ServerDocument doc(app, kRoom);
    ASSERT_EQ(doc.read(path), "");
    const std::vector<std::string> warnings = doc.load(path);
    EXPECT_EQ(calls(warnings), 0) << ::testing::PrintToString(warnings);
    EXPECT_EQ(doc.runtime().tests().size(), 2u) << "the block is still read";
  }
  cvc::app app;
  ari::set_test_run(app, true);
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  const std::vector<std::string> warnings = doc.load(path);
  EXPECT_EQ(calls(warnings), 2) << ::testing::PrintToString(warnings);
}

// The relay publishes a document's scene as the room's world (WD1) from the copy read() keeps,
// and the load runs that world headless (ARIADNE_WORLDS.md §14): its physics world and bodies,
// and its vehicles (the ones it starts with, and more on request), driven by nav@1 on the world
// clock at each step().
TEST(ServerDocumentTest, RunsItsScenesWorldAndItsVehicles) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("world.ari", R"(meta: { name: world, min_libcvc: 3.7.5 }
requires: [relay, scene.physics]
world:
  vehicles:
    archetypes:
      rover:
        plant: kinematic
        vehicle: { preset: roboracer, max_speed: 6 }
        controllers: [nav@1]
    start:
      - { archetype: rover, count: 5, name: rover }
scene:
  physics: {gravity: [0, 0, -9.80665]}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: {box: {size: [120, 120, 1]}}
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: crate
      source: {box: {size: [0.6, 0.6, 0.6]}}
      transform: { position: [30, 30, 3] }
      body: {motion: dynamic, mass: 20}
)");
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  // read() has it already, so the relay can publish the world before the document runs.
  EXPECT_EQ(doc.scene().nodes.size(), 2u);
  const std::vector<std::string> warnings = doc.load(path);
  for (const std::string &w : warnings) {
    EXPECT_EQ(w.find("scene ignored"), std::string::npos) << w;
    EXPECT_EQ(w.find("not simulated"), std::string::npos) << w;
  }
  ASSERT_EQ(doc.scene().nodes.size(), 2u) << "the relay's copy stays";
  EXPECT_TRUE(doc.scene().nodes[1].body.present);
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  ari::SceneWorld *world = doc.runtime().scene_world();
  ASSERT_NE(world, nullptr) << "the load built the scene's world";
  ari::WorldVehicles *vehicles = world->vehicles();
  ASSERT_NE(vehicles, nullptr);

  // The five it starts with, named in order.
  ASSERT_EQ(vehicles->size(), 5u);
  EXPECT_EQ(vehicles->entities()[0].spec.name, "rover 1");
  EXPECT_EQ(vehicles->entities()[4].spec.name, "rover 5");

  // The relay's steps drive them on the world clock.
  cvc::state &root = cvc::state::instance(app);
  const auto value = [&root](const std::string &key) {
    return root(std::string(ari::ServerDocument::kPrefix) + "." + key).value();
  };
  std::uint64_t tick = 0;
  const auto steps = [&](double seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until) {
      ++tick;
      doc.step(tick, tick / 120.0);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  steps(0.1);
  EXPECT_EQ(value("vehicles.count"), "5");
  const std::vector<ari::entity_info> start = vehicles->entities();
  steps(2.0);
  const std::vector<ari::entity_info> later = vehicles->entities();
  ASSERT_EQ(later.size(), start.size());
  double moved = 0.0;
  for (std::size_t i = 0; i < later.size(); ++i)
    moved = std::max(moved, std::hypot(later[i].x - start[i].x, later[i].y - start[i].y));
  EXPECT_GT(moved, 1.0) << "nav@1 drives them";
  // Their table is under the document's prefix (entities.<id>.*), which the relay does not send.
  EXPECT_FALSE(value("entities." + std::to_string(later[0].id) + ".x").empty());

  // A request spawns spawn.count more at once.
  root(std::string(ari::ServerDocument::kPrefix) + ".vehicles.spawn.count").value("2");
  root(std::string(ari::ServerDocument::kPrefix) + ".vehicles.spawn.request").value("1");
  for (int i = 0; i < 40 && vehicles->size() < 7; ++i)
    steps(0.05);
  EXPECT_EQ(vehicles->size(), 7u) << value("vehicles.spawn.status");
  EXPECT_EQ(value("vehicles.spawn.status").rfind("spawned 2, the last 7", 0), 0u)
      << value("vehicles.spawn.status");

  // What the relay sends of them (room_entities.h): each one's identity in the room's entities
  // section, and its pose for the pose stream.
  cvc::ariadne::conference::room_entity_relay relay;
  const std::vector<ari::pose_subject> &poses = relay.step(app, kRoom, vehicles);
  ASSERT_EQ(poses.size(), 7u);
  EXPECT_EQ(poses[0].pid, "~e1");
  const std::vector<cvc::ariadne::conference::room_entity> listed =
      cvc::ariadne::conference::read_room_entities(app, kRoom);
  ASSERT_EQ(listed.size(), 7u);
  EXPECT_EQ(listed[0].name, "rover 1");
  EXPECT_EQ(listed[0].plant, "kinematic");
  EXPECT_GT(listed[0].size[0], 0.5) << "its chassis's length";
  EXPECT_EQ(relay.writes(), 1u);
  relay.step(app, kRoom, vehicles);
  EXPECT_EQ(relay.writes(), 1u) << "rewritten only when they change";
  vehicles->despawn(listed[0].id);
  relay.step(app, kRoom, vehicles);
  EXPECT_EQ(relay.writes(), 2u);
  EXPECT_EQ(cvc::ariadne::conference::read_room_entities(app, kRoom).size(), 6u);
}

// The stock server world with vehicles (cvc://worlds/traffic.ari, arisrv --doc): it loads on the
// relay, its eighteen vehicles start and drive between its blocks.
TEST(ServerDocumentTest, TheStockTrafficWorldRuns) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const fs::path path =
      fs::path(__FILE__).parent_path().parent_path() / "ariadne" / "worlds" / "traffic.ari";
  if (!fs::exists(path))
    GTEST_SKIP() << "no source tree beside this test: " << path.string();
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path.string()), "");
  EXPECT_GE(doc.scene().nodes.size(), 13u) << "the ground and twelve blocks";
  const std::vector<std::string> warnings = doc.load(path.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << "traffic.ari warns: " << w;
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  ari::SceneWorld *world = doc.runtime().scene_world();
  ASSERT_NE(world, nullptr);
  ari::WorldVehicles *vehicles = world->vehicles();
  ASSERT_NE(vehicles, nullptr);
  ASSERT_EQ(vehicles->size(), 18u);
  std::uint64_t tick = 0;
  const auto steps = [&](double seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until) {
      ++tick;
      doc.step(tick, tick / 120.0);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  steps(0.2);
  const std::vector<ari::entity_info> start = vehicles->entities();
  int placed = 0;
  for (const ari::entity_info &e : start)
    placed += e.placed ? 1 : 0;
  EXPECT_EQ(placed, 18) << "every one at a free point between the blocks";
  steps(2.0);
  const std::vector<ari::entity_info> later = vehicles->entities();
  ASSERT_EQ(later.size(), start.size());
  int moving = 0;
  for (std::size_t i = 0; i < later.size(); ++i)
    moving += std::hypot(later[i].x - start[i].x, later[i].y - start[i].y) > 1.0 ? 1 : 0;
  EXPECT_GE(moving, 12) << "most of them drive";
}

// OW7's second part: the relay hosts the traffic world with people walking among its cars, as
// arisrv composes it (its main: the server document loaded at the room's rate, the server holon
// running its world, the runtime stepping it no more), without the transport. Six people walk
// the streets at 1.4 m/s for a minute, crossing the intersections, among the 18 cars nav@1
// drives; the holon hands its avatars to the navigators (OW4) and tells the vehicles which bodies
// are people (OW7b), so a touch counts as a person's. The navigators brake for a person in their
// lane (OW7c), so no car touches a person while it is moving: the touches left are people, who
// here walk straight on whatever is in the way, walking into a car stopped for them. Run with
// the braking off (WorldVehicles::set_brake_for_people), a truck at its 9 m/s runs into a person
// crossing ahead and carries them off.
namespace {
struct traffic_run {
  int moving = 0, touches = 0, touches_moving = 0;
  double fastest = 0.0, closest = 1e9, walked_least = 1e9, walked_median = 0.0;
};
traffic_run run_traffic(const fs::path &path, bool brake, bool walk_round = true) {
  traffic_run r;
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  // As arisrv: its world on the room's clock (120 Hz), whatever its scene's clock: says.
  doc.runtime().add_load_hook(
      [](ari::LoadResult &lr, const std::string &) { lr.scene.clock.hz = 120.0; });
  for (const std::string &w : doc.load(path.string()))
    ADD_FAILURE() << "traffic.ari warns: " << w;
  ari::SceneWorld *world = doc.runtime().scene_world();
  ari::WorldVehicles *vehicles = world ? world->vehicles() : nullptr;
  if (!vehicles) {
    ADD_FAILURE() << "no vehicles";
    return r;
  }
  vehicles->set_brake_for_people(brake);
  // The scripted walkers alone: the world's own people (OW3) are another test's.
  if (ari::WorldPeople *own = world->people())
    for (const ari::person_info &p : own->people())
      own->despawn(p.id);
  ari::holon_config cfg;
  cfg.physics = true;
  ari::holon h(ari::holon_role::server, cfg);
  std::string why;
  if (!h.attach_world(world, &why)) {
    ADD_FAILURE() << why;
    return r;
  }
  doc.runtime().set_world_external(true);
  // The people: on the streets (x = 0, +-40 and y = 0, +-40 run between the blocks), walking
  // along them.
  struct walker {
    const char *pid;
    double x, y, vx, vy;
  };
  const walker people[] = {{"p1", 0.0, -55.0, 0.0, 1.4},  {"p2", 0.0, 55.0, 0.0, -1.4},
                           {"p3", -55.0, 0.0, 1.4, 0.0},  {"p4", 55.0, 0.0, -1.4, 0.0},
                           {"p5", 40.0, -35.0, 0.0, 1.4}, {"p6", -40.0, 35.0, 0.0, -1.4}};
  for (const walker &p : people) {
    cvc::physics::body_state feet;
    feet.position = {p.x, p.y, 0.0};
    h.add_participant(p.pid, false, feet);
    ari::avatar_intent in;
    in.move = {p.vx, p.vy, 0.0};
    in.yaw = std::atan2(p.vy, p.vx);
    h.set_intent(p.pid, in);
  }
  std::vector<ari::entity_info> start;
  for (int frame = 0; frame < 60 * 60; ++frame) { // a minute at 60 frames a second
    if (walk_round) {
      // Each person's way among the cars (people_walk.h, OW7d): round a car stopped in their way,
      // waiting for a moving one.
      const std::vector<ari::walker_car> cars = vehicles->footprints();
      for (const walker &p : people) {
        const cvc::physics::body_state s = h.state(p.pid);
        ari::avatar_intent in;
        double vx = 0.0, vy = 0.0;
        ari::walker_velocity(s.position.x, s.position.y, p.vx, p.vy, cars, vx, vy);
        in.move = {vx, vy, 0.0};
        in.yaw = std::atan2(p.vy, p.vx);
        h.set_intent(p.pid, in);
      }
    }
    h.advance(1.0 / 60.0);
    doc.step(h.tick(), h.clock().t());
    const std::vector<ari::entity_info> now = vehicles->entities();
    if (frame == 60)
      start = now;
    for (const ari::entity_info &e : now) {
      if (!e.placed)
        continue;
      if (e.person_contact) {
        ++r.touches;
        if (std::fabs(e.speed) > 1.0)
          ++r.touches_moving;
        r.fastest = std::max(r.fastest, std::fabs(e.speed));
      }
      for (const walker &p : people) {
        const cvc::physics::body_state s = h.state(p.pid);
        r.closest = std::min(r.closest, std::hypot(e.x - s.position.x, e.y - s.position.y));
      }
    }
  }
  const std::vector<ari::entity_info> end = vehicles->entities();
  for (std::size_t i = 0; i < end.size() && i < start.size(); ++i)
    r.moving += std::hypot(end[i].x - start[i].x, end[i].y - start[i].y) > 10.0 ? 1 : 0;
  std::vector<double> walked;
  for (const walker &p : people) {
    const cvc::physics::body_state s = h.state(p.pid);
    walked.push_back((s.position.x - p.x) * (p.vx / 1.4) + (s.position.y - p.y) * (p.vy / 1.4));
  }
  std::sort(walked.begin(), walked.end());
  r.walked_least = walked.front();
  r.walked_median = 0.5 * (walked[2] + walked[3]);
  return r;
}
} // namespace

TEST(ServerDocumentTest, TheTrafficWorldHostsPeopleWalkingAmongItsCars) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const fs::path path =
      fs::path(__FILE__).parent_path().parent_path() / "ariadne" / "worlds" / "traffic.ari";
  if (!fs::exists(path))
    GTEST_SKIP() << "no source tree beside this test: " << path.string();
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  // Cars braking and people walking round them (OW7c, OW7d); cars braking and people walking
  // straight on; cars only steering round people walking straight on.
  const traffic_run both = run_traffic(path, true, true), braking = run_traffic(path, true, false),
                    steering = run_traffic(path, false, false);
  for (const auto &[name, r] :
       {std::pair<const char *, const traffic_run &>{"cars braking, people walking round", both},
        {"cars braking, people straight on", braking},
        {"cars only steering, people straight on", steering}})
    std::printf(
        "  OW7C the traffic world, 6 people for a minute, %s: %d of 18 cars drove over "
        "10 m; car-person touches %d (%d while the car moved over 1 m/s), the fastest car at "
        "a touch %.2f m/s; closest %.2f m (centre to feet); people walked %.1f m at least, "
        "%.1f the median\n",
        name, r.moving, r.touches, r.touches_moving, r.fastest, r.closest, r.walked_least,
        r.walked_median);
  EXPECT_GE(both.moving, 12) << "the cars drove among them";
  EXPECT_EQ(both.touches_moving, 0) << "no car touched a person while moving";
  EXPECT_LT(both.touches, braking.touches) << "people walking round touch cars less";
  EXPECT_GT(both.walked_least, braking.walked_least) << "and nobody stands against a car";
  EXPECT_EQ(braking.touches_moving, 0) << "braking alone, no moving car touches anyone";
  EXPECT_GT(steering.fastest, 5.0) << "steering alone, a car ran into one at speed";
}

// OW3 in the traffic world: six people the world runs (world: avatars: start:), their driver nav@1,
// wander the streets among its 18 cars for a minute: each walks its route round the blocks, round
// the cars in its way and waiting for moving ones, and the cars brake for them. No car touches one
// while it moves; they walk on; the cars drive.
TEST(ServerDocumentTest, TheTrafficWorldsOwnPeopleWalkAmongItsCars) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const fs::path src =
      fs::path(__FILE__).parent_path().parent_path() / "ariadne" / "worlds" / "traffic.ari";
  if (!fs::exists(src))
    GTEST_SKIP() << "no source tree beside this test: " << src.string();
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt))
    GTEST_SKIP() << "no Jolt in this build";
  const fs::path &path = src;

  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  doc.runtime().add_load_hook(
      [](ari::LoadResult &lr, const std::string &) { lr.scene.clock.hz = 120.0; });
  for (const std::string &w : doc.load(path.string()))
    ADD_FAILURE() << "traffic.ari warns: " << w;
  ari::SceneWorld *world = doc.runtime().scene_world();
  ASSERT_NE(world, nullptr);
  ari::WorldVehicles *vehicles = world->vehicles();
  ASSERT_NE(vehicles, nullptr);
  ASSERT_NE(world->people(), nullptr);
  ASSERT_EQ(world->people()->size(), 6u);
  ari::holon_config cfg;
  cfg.physics = true;
  ari::holon h(ari::holon_role::server, cfg);
  std::string why;
  ASSERT_TRUE(h.attach_world(world, &why)) << why;
  doc.runtime().set_world_external(true);
  int touches = 0, touches_moving = 0;
  std::vector<ari::entity_info> start;
  std::map<std::string, double> walked;
  std::map<std::string, cvc::physics::vec3> last;
  for (int frame = 0; frame < 60 * 60; ++frame) {
    h.advance(1.0 / 60.0);
    doc.step(h.tick(), h.clock().t());
    const std::vector<ari::entity_info> now = vehicles->entities();
    if (frame == 60)
      start = now;
    for (const ari::entity_info &e : now)
      if (e.placed && e.person_contact) {
        ++touches;
        if (std::fabs(e.speed) > 1.0)
          ++touches_moving;
      }
    for (const std::string &pid : h.people()) {
      const cvc::physics::vec3 p = h.state(pid).position;
      if (const auto it = last.find(pid); it != last.end())
        walked[pid] += std::hypot(p.x - it->second.x, p.y - it->second.y);
      last[pid] = p;
    }
  }
  ASSERT_EQ(h.people().size(), 6u);
  int moving = 0;
  const std::vector<ari::entity_info> end = vehicles->entities();
  for (std::size_t i = 0; i < end.size() && i < start.size(); ++i)
    moving += std::hypot(end[i].x - start[i].x, end[i].y - start[i].y) > 10.0 ? 1 : 0;
  std::vector<double> ws;
  for (const auto &[pid, d] : walked)
    ws.push_back(d);
  std::sort(ws.begin(), ws.end());
  std::printf("  OW3 the traffic world's own 6 people for a minute: %d of 18 cars drove over 10 m; "
              "car-person touches %d (%d while the car moved over 1 m/s); people walked %.1f m "
              "at least, %.1f the median\n",
              moving, touches, touches_moving, ws.front(), 0.5 * (ws[2] + ws[3]));
  EXPECT_GE(moving, 12) << "the cars drove among them";
  EXPECT_EQ(touches_moving, 0) << "no car touched a person while moving";
  EXPECT_GT(0.5 * (ws[2] + ws[3]), 40.0) << "they walked on";
}

// The document's own state is never published, whatever prefix it binds under: an entry that is
// that prefix, holds it or lies inside it is refused (the default prefix is under ui, refused by
// name already).
TEST(ServerDocumentTest, RefusesToPublishItsOwnState) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  cvc::app app;
  ari::ServerDocument doc(app, kRoom, "srv.doc");
  for (const char *ns : {"srv", "srv.doc", "srv.doc.board"}) {
    const std::string path =
        dir.write("own.ari", std::string("meta: { name: own, min_libcvc: 3.7.5 }\n"
                                         "server: { publish: [") +
                                 ns + "] }\n");
    EXPECT_NE(doc.read(path).find("overlaps the document's own state, srv.doc"), std::string::npos)
        << ns;
  }
  const std::string ok = dir.write("ok.ari", "meta: { name: ok, min_libcvc: 3.7.5 }\n"
                                             "server: { publish: [srvx] }\n");
  EXPECT_EQ(doc.read(ok), "") << "a dot-segment boundary, not an overlap";
}

// requires: [relay] holds in a relay's server document and nowhere else; elsewhere the load fails
// and says where such a document runs.
TEST(ServerDocumentTest, TheRelayTokenHoldsOnlyOnTheRelay) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("relay.ari", R"(meta: { name: relay, min_libcvc: 3.7.5 }
requires: [relay]
init: |
  (if (has? "relay") (state-set "on_relay" "yes") #f)
)");
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.on_relay"), "yes");

  cvc::app other;
  ari::AppRuntime client(other, "ui.docs.ari");
  try {
    client.load(path);
    FAIL() << "a host that is not the relay ran a document that requires it";
  } catch (const std::runtime_error &e) {
    const std::string what = e.what();
    EXPECT_NE(what.find("relay"), std::string::npos) << what;
    EXPECT_NE(what.find("arisrv --doc"), std::string::npos) << what;
  }
}

// client_programs: on or off, or a map of caps, which turns them on.
TEST(ServerBlockTest, ClientProgramsTakeOnOffOrCaps) {
  ari::ServerBlock b;
  EXPECT_EQ(ari::parse_server_block(map({{"publish", seq({"board"})}}), b), "");
  EXPECT_FALSE(b.client_programs.on) << "off unless asked for";
  EXPECT_EQ(ari::parse_server_block(map({{"client_programs", scalar("on")}}), b), "");
  EXPECT_TRUE(b.client_programs.on);
  EXPECT_EQ(b.client_programs.max_steps, 0u) << "the action lane's caps";
  EXPECT_EQ(ari::parse_server_block(map({{"client_programs", scalar("off")}}), b), "");
  EXPECT_FALSE(b.client_programs.on);
  std::vector<std::string> warnings;
  EXPECT_EQ(ari::parse_server_block(map({{"client_programs", map({{"steps", scalar("200")},
                                                                  {"time", scalar("0.02")},
                                                                  {"memory_mb", scalar("1")},
                                                                  {"lanes", scalar("2")}})}}),
                                    b, &warnings),
            "");
  EXPECT_TRUE(b.client_programs.on);
  EXPECT_EQ(b.client_programs.max_steps, 200u);
  EXPECT_DOUBLE_EQ(b.client_programs.max_time, 0.02);
  EXPECT_EQ(b.client_programs.max_memory, 1024u * 1024u);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings[0].find("lanes"), std::string::npos) << warnings[0];
  EXPECT_NE(ari::parse_server_block(map({{"client_programs", scalar("maybe")}}), b), "");
  EXPECT_NE(ari::parse_server_block(map({{"client_programs", map({{"steps", scalar("-1")}})}}), b),
            "");
  EXPECT_NE(ari::parse_server_block(map({{"client_programs", seq({"on"})}}), b), "");
}

namespace {
// A server document that runs its clients' programs, under a step cap of its own.
const char *const kClientProgramsDoc = R"(meta: { name: client programs, min_libcvc: 3.7.5 }
server:
  client_programs: { steps: 2000 }
init: (state-set "status" "up")
)";

struct ClientRun {
  bool done = false;
  ari::ServerDocument::ClientOutcome outcome;
};

// Start `source` as `pid`'s program; its outcome lands in the returned run.
std::shared_ptr<ClientRun> run_client(ari::ServerDocument &doc, const std::string &pid,
                                      const std::string &source,
                                      cvc::state_exec::value_t args = cvc::state_exec::value_t()) {
  auto run = std::make_shared<ClientRun>();
  doc.run_client_program(pid, source, std::move(args),
                         [run](const ari::ServerDocument::ClientOutcome &o) {
                           run->done = true;
                           run->outcome = o;
                         });
  return run;
}

// Step the document until every run has its outcome (or a few steps have gone by).
void step_until_done(ari::ServerDocument &doc,
                     std::initializer_list<std::shared_ptr<ClientRun>> runs) {
  for (int i = 0; i < 20; ++i) {
    bool all = true;
    for (const auto &r : runs)
      all = all && r->done;
    if (all)
      return;
    doc.step(240 + i, (240 + i) / 120.0);
  }
}

std::string text(const cvc::state_exec::value_t &v) { return cvc::state_exec::to_string(v); }
} // namespace

// A client's program runs as the document's action, chrooted to the client's own participant: it
// reads and writes there, gets its arguments as `args`, and returns its last form's value.
TEST(ServerDocumentTest, RunsAClientProgramInItsOwnParticipant) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  namespace se = cvc::state_exec;
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientProgramsDoc);
  cvc::app app;
  cvc::state::instance(app)("conf.rooms.standup.topic").value(std::string("standup at ten"));
  cvc::state::instance(app)("conf.rooms.standup.participants.p2.score").value(std::string("7"));
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  EXPECT_TRUE(doc.block().client_programs.on);
  doc.load(path);

  const auto r =
      run_client(doc, "p1",
                 "(state-set \"score\" (+ (car args) 1))\n"
                 "(state-set \"seen\" (if (is-null (state-get \"topic\")) \"nothing\" "
                 "\"the topic\"))  ; not its to see\n"
                 "(list (+ (car args) 1) (nth args 1))",
                 se::make_list({se::value_t(std::int64_t(41)), se::value_t(std::string("hi"))}));
  step_until_done(doc, {r});
  ASSERT_TRUE(r->done);
  ASSERT_TRUE(r->outcome.ok) << r->outcome.code << ": " << r->outcome.message;
  EXPECT_EQ(text(r->outcome.value),
            text(se::make_list({se::value_t(std::int64_t(42)), se::value_t(std::string("hi"))})));
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.score"), "42")
      << "written in the client's own participant";
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.seen"), "nothing")
      << "the room's topic is outside its chroot";
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p2.score"), "7");
  EXPECT_EQ(value_at(app, "score"), "<absent>");
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.score"), "<absent>");
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.status"), "up");
}

// Its writes are the ones the client could make itself: never a key the relay owns.
TEST(ServerDocumentTest, AClientProgramWritesOnlyWhatItsClientMay) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientProgramsDoc);
  cvc::app app;
  cvc::state::instance(app)("conf.rooms.standup.participants.p1.pose").value(std::string("relay"));
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);

  const auto pose = run_client(doc, "p1", "(state-set \"pose\" \"teleported\")");
  const auto padded = run_client(doc, "p2", "(state-set \"device \" \"x\")");
  const auto origin =
      run_client(doc, "p3", "(try (state-set \"pose\" 1) (catch (e) (get-attr e \"origin\")))");
  step_until_done(doc, {pose, padded, origin});
  ASSERT_TRUE(pose->done && padded->done && origin->done);
  EXPECT_FALSE(pose->outcome.ok);
  EXPECT_EQ(pose->outcome.code, "failed");
  EXPECT_NE(pose->outcome.message.find("PermissionError"), std::string::npos)
      << pose->outcome.message;
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.pose"), "relay");
  EXPECT_FALSE(padded->outcome.ok) << "a path the tree would trim onto the relay's key";
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p2.device"), "<absent>");
  ASSERT_TRUE(origin->outcome.ok) << origin->outcome.code << ": " << origin->outcome.message;
  EXPECT_EQ(text(origin->outcome.value), text(cvc::state_exec::value_t(std::string("builtin"))))
      << "a built-in's exception (ARIADNE_SPEC.md 11.3), not the writer's name";

  // @pose is the path pose (path_native), so the gate checks it as it checks "pose": a gate
  // that dropped the mark would read the node ("relay") and write somewhere else.
  const auto at_pose = run_client(doc, "p1", "(state-set @pose \"teleported\")");
  step_until_done(doc, {at_pose});
  ASSERT_TRUE(at_pose->done);
  EXPECT_FALSE(at_pose->outcome.ok);
  EXPECT_NE(at_pose->outcome.message.find("PermissionError"), std::string::npos)
      << at_pose->outcome.message;
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.pose"), "relay");
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.relay"), "<absent>");
}

// T1-1: (<- @path v) writes through state-put, which the gate wraps as it wraps state-set, and
// (ref ...) reads through state-ref, a read-lane builtin.
TEST(ServerDocumentTest, AClientProgramsAssignmentIsGatedAsItsWrites) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientProgramsDoc);
  cvc::app app;
  cvc::state::instance(app)("conf.rooms.standup.participants.p1.pose").value(std::string("relay"));
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);

  const auto own = run_client(doc, "p1", "(<- @score 5) (+ (ref \"score\") 1)");
  step_until_done(doc, {own});
  ASSERT_TRUE(own->done);
  ASSERT_TRUE(own->outcome.ok) << own->outcome.code << ": " << own->outcome.message;
  EXPECT_EQ(text(own->outcome.value), "6");
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.score"), "5");
  EXPECT_EQ(cvc::state::instance(app)("conf.rooms.standup.participants.p1.score").valueTypeName(),
            "int");

  const auto pose = run_client(doc, "p1", "(<- @pose \"teleported\")");
  step_until_done(doc, {pose});
  ASSERT_TRUE(pose->done);
  EXPECT_FALSE(pose->outcome.ok);
  EXPECT_NE(pose->outcome.message.find("PermissionError"), std::string::npos)
      << pose->outcome.message;
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p1.pose"), "relay");
}

// Its environment is default-deny: nothing that spawns, messages, watches or stops the relay.
TEST(ServerDocumentTest, AClientProgramHasNoWayOut) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientProgramsDoc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);
  const char *const sources[] = {"(spawn \"(state-set \\\"/escaped\\\" 1)\")",
                                 "(quit 3)",
                                 "(msg-send \"/ui\" \"hi\")",
                                 "(state-watch \"score\" (lambda (p) p))",
                                 "(state-delete \"score\")",
                                 "(sleep 1)"};
  int i = 0;
  for (const char *src : sources) {
    const auto r = run_client(doc, "p" + std::to_string(i++), src);
    step_until_done(doc, {r});
    ASSERT_TRUE(r->done) << src;
    EXPECT_FALSE(r->outcome.ok) << src << " ran";
    EXPECT_EQ(r->outcome.code, "failed") << src;
  }
  EXPECT_FALSE(doc.should_close()) << "(quit) is the document's, not a client's";
  EXPECT_EQ(value_at(app, "escaped"), "<absent>");
}

// IO-2 (S8): relay clients reach no stdio. None of the stdio verbs is in a client program's
// default-deny environment.
TEST(ServerDocumentTest, ClientProgramsHaveNoStdioVerbs) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientProgramsDoc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);
  const char *const sources[] = {"(print 1)",
                                 "(eprint 1)",
                                 "(read-line)",
                                 "(stdio)",
                                 "(spawn-opts (dict) \"1\")",
                                 "(spawn-isolated-opts (dict) \"1\")",
                                 "(msg-send \"stdout\" \"x\")"};
  int i = 0;
  for (const char *src : sources) {
    const auto r = run_client(doc, "p" + std::to_string(i++), src);
    step_until_done(doc, {r});
    ASSERT_TRUE(r->done) << src;
    EXPECT_FALSE(r->outcome.ok) << src << " ran";
    EXPECT_EQ(r->outcome.code, "failed") << src;
  }
}

// ARIADNE_STDIO.md 5.10 (IO-9a, IO-P3): the relay's document runs programs when arisrv allows
// them, and a client's program never does: not by name, not through apply, not by the name as a
// string. Each is refused, nothing starts, and the relay runs the next program as before.
TEST(ServerDocumentTest, AClientProgramNeverReachesProcRun) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", R"(meta: { name: proc server, min_libcvc: 3.7.5 }
server:
  client_programs: { steps: 2000 }
on_tick: |
  (if (is-null (state-get "has"))
      (state-set "has" (if (has? "proc-run") "yes" "no")))
)");
  cvc::app app;
  ari::ProcHostConfig any;
  any.allow_any = true; // the widest a host allows: it still never reaches a client
  ASSERT_EQ(ari::enable_proc(app, any), "");
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.load(path);
  for (std::uint64_t t = 1; t <= 50 && value_at(app, "ui.docs.arisrv.has") == "<absent>"; ++t)
    doc.step(t, t / 60.0);
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.has"), "yes") << "the relay's own document has it";

  const char *const sources[] = {
      "(proc-run \"proc_echo\" (list \"print\" \"x\"))",
      "(apply proc-run (list \"proc_echo\" (list \"print\" \"x\")))",
      "(apply \"proc-run\" (list \"proc_echo\" (list \"print\" \"x\")))",
      "(proc-run-async \"proc_echo\" (list \"print\" \"x\"))",
      "(proc-spawn \"proc_echo\" (list \"print\" \"x\"))",
      "(apply \"proc-spawn\" (list \"proc_echo\" (list \"print\" \"x\")))",
      "(proc-spawn-async \"proc_echo\" (list \"print\" \"x\"))",
      "(proc-kill \"proc:1\")",
      "(has? \"proc-run\")",
      "(has? \"proc-spawn\")"};
  int i = 0;
  for (const char *src : sources) {
    const auto r = run_client(doc, "p" + std::to_string(i++), src);
    step_until_done(doc, {r});
    ASSERT_TRUE(r->done) << src;
    if (std::string(src).rfind("(has?", 0) == 0) { // a read-lane builtin: it answers, no
      if (r->outcome.ok)
        EXPECT_EQ(text(r->outcome.value), "#f") << src;
      continue;
    }
    EXPECT_FALSE(r->outcome.ok) << src << " ran";
    EXPECT_EQ(r->outcome.code, "failed") << src;
  }
  EXPECT_EQ(ari::proc_host_status(app).starts, 0u);
  const auto after = run_client(doc, "after", "(+ 1 2)");
  step_until_done(doc, {after});
  ASSERT_TRUE(after->done);
  ASSERT_TRUE(after->outcome.ok) << after->outcome.code << ": " << after->outcome.message;
  EXPECT_EQ(text(after->outcome.value), "3") << "the relay runs on";
}

// The refusals: a document that did not opt in, one that has not loaded, a program that does not
// parse, a second program while the client's first runs, and one stopped by its cap.
TEST(ServerDocumentTest, AClientProgramsRefusalsAndCaps) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string off = dir.write("off.ari", R"(meta: { name: no clients, min_libcvc: 3.7.5 }
server:
  publish: [board]
)");
  {
    cvc::app app;
    ari::ServerDocument doc(app, kRoom);
    ASSERT_EQ(doc.read(off), "");
    doc.load(off);
    const auto r = run_client(doc, "p1", "1");
    ASSERT_TRUE(r->done) << "refused at once";
    EXPECT_EQ(r->outcome.code, "unavailable");
  }

  const std::string path = dir.write("server.ari", kClientProgramsDoc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  const auto early = run_client(doc, "p1", "1");
  ASSERT_TRUE(early->done);
  EXPECT_EQ(early->outcome.code, "unavailable") << "before the document loads";
  doc.load(path);

  const auto bad = run_client(doc, "p1", "(+ 1");
  ASSERT_TRUE(bad->done);
  EXPECT_EQ(bad->outcome.code, "invalid");
  const auto closer = run_client(doc, "p1", "1)) (quit 4) ((");
  ASSERT_TRUE(closer->done) << "a program that closes the wrapper does not parse on its own";
  EXPECT_EQ(closer->outcome.code, "invalid");
  const auto huge =
      run_client(doc, "p1", std::string(ari::ServerDocument::kClientProgramMax + 1, ' '));
  ASSERT_TRUE(huge->done);
  EXPECT_EQ(huge->outcome.code, "invalid");

  const auto first = run_client(doc, "p1", "(state-set \"n\" 1) 1");
  const auto second = run_client(doc, "p1", "2");
  const auto other = run_client(doc, "p2", "3");
  ASSERT_TRUE(second->done) << "refused at once";
  EXPECT_EQ(second->outcome.code, "rate_limited");
  step_until_done(doc, {first, other});
  EXPECT_TRUE(first->outcome.ok) << first->outcome.message;
  EXPECT_TRUE(other->outcome.ok) << other->outcome.message;
  const auto after = run_client(doc, "p1", "4");
  step_until_done(doc, {after});
  EXPECT_TRUE(after->outcome.ok) << "its first has ended";

  const auto spin = run_client(doc, "p1", "(while (= 1 1) (state-set \"n\" 2))");
  step_until_done(doc, {spin});
  ASSERT_TRUE(spin->done);
  EXPECT_EQ(spin->outcome.code, "resource_exhausted") << spin->outcome.message;
  EXPECT_FALSE(doc.should_close());
}

// client_guests: as client_programs: takes, and on its own.
TEST(ServerBlockTest, ClientGuestsTakeOnOffOrCaps) {
  ari::ServerBlock b;
  EXPECT_EQ(ari::parse_server_block(map({{"client_programs", scalar("on")}}), b), "");
  EXPECT_FALSE(b.client_guests.on) << "programs are not guests";
  std::vector<std::string> warnings;
  EXPECT_EQ(ari::parse_server_block(map({{"client_guests", map({{"steps", scalar("300")},
                                                                {"memory_mb", scalar("4")},
                                                                {"lanes", scalar("2")}})}}),
                                    b, &warnings),
            "");
  EXPECT_TRUE(b.client_guests.on);
  EXPECT_FALSE(b.client_programs.on);
  EXPECT_EQ(b.client_guests.max_steps, 300u);
  EXPECT_EQ(b.client_guests.max_memory, 4u * 1024u * 1024u);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings[0].find("client_guests"), std::string::npos) << warnings[0];
  EXPECT_EQ(ari::parse_server_block(map({{"client_guests", scalar("off")}}), b), "");
  EXPECT_FALSE(b.client_guests.on);
  const std::string bad = ari::parse_server_block(map({{"client_guests", scalar("maybe")}}), b);
  EXPECT_NE(bad.find("client_guests"), std::string::npos) << bad;
}

// leave_grace_s: a whole number of seconds, 0 or more; -1 when the block has none.
TEST(ServerBlockTest, LeaveGraceTakesWholeSeconds) {
  ari::ServerBlock b;
  EXPECT_EQ(ari::parse_server_block(map({{"publish", scalar("cyprov")}}), b), "");
  EXPECT_EQ(b.leave_grace_s, -1) << "not given";
  EXPECT_EQ(ari::parse_server_block(map({{"leave_grace_s", scalar("60")}}), b), "");
  EXPECT_EQ(b.leave_grace_s, 60);
  EXPECT_EQ(ari::parse_server_block(map({{"leave_grace_s", scalar("0")}}), b), "");
  EXPECT_EQ(b.leave_grace_s, 0) << "0: removed as the connection ends";
  for (const char *bad : {"-1", "2.5", "soon", ""}) {
    const std::string why = ari::parse_server_block(map({{"leave_grace_s", scalar(bad)}}), b);
    EXPECT_NE(why.find("leave_grace_s"), std::string::npos) << bad << ": " << why;
  }
  EXPECT_NE(ari::parse_server_block(map({{"leave_grace_s", seq({"1"})}}), b), "");
}

// entity_aoi_m: a number of metres, 0 or more; -1 when the block has none (ARIADNE_WORLDS.md
// section 18.7: each viewer's area of interest for the world's entities).
TEST(ServerBlockTest, EntityAoiTakesMetres) {
  ari::ServerBlock b;
  EXPECT_EQ(ari::parse_server_block(map({{"publish", scalar("cyprov")}}), b), "");
  EXPECT_EQ(b.entity_aoi_m, -1.0) << "not given";
  EXPECT_EQ(ari::parse_server_block(map({{"entity_aoi_m", scalar("120.5")}}), b), "");
  EXPECT_EQ(b.entity_aoi_m, 120.5);
  EXPECT_EQ(ari::parse_server_block(map({{"entity_aoi_m", scalar("0")}}), b), "");
  EXPECT_EQ(b.entity_aoi_m, 0.0) << "0: every entity to every viewer";
  for (const char *bad : {"-1", "far", "", "inf"}) {
    const std::string why = ari::parse_server_block(map({{"entity_aoi_m", scalar(bad)}}), b);
    EXPECT_NE(why.find("entity_aoi_m"), std::string::npos) << bad << ": " << why;
  }
}

namespace {
namespace se = cvc::state_exec;

// A client's code for these tests' engine, in place of a WebAssembly guest (ariadne_wasm_test runs
// the real one): its entry says what the activation does through the slice, as a guest's imports
// would.
//   echo   finish with its arguments
//   write  (state-set "score" 42), then finish with (state-get "score"), both called in the slice
//   call   call (car args) with (cdr args), then finish with (ok value) or (#f "Class: message")
//   spin   charge its budget, and never finish
//   work   charge kWork steps over its slices, then finish with its arguments
//   held   echo, once the engine's `compiled` is set: not ready() till then (and heldwork, work)
class FakeClientCode : public ari::ScriptActivation {
public:
  static constexpr std::uint64_t kWork = 500;
  FakeClientCode(std::string entry, se::value_t args, std::shared_ptr<std::atomic<bool>> compiled)
      : entry_(std::move(entry)), args_(std::move(args)), compiled_(std::move(compiled)) {}
  bool ready() const override { return entry_.rfind("held", 0) != 0 || compiled_->load(); }
  void step(ari::ScriptSlice &s) override {
    const auto &items = *std::get<se::list_ptr>(args_.v);
    if (entry_ == "echo" || entry_ == "held")
      return s.finish(args_);
    if (entry_ == "work" || entry_ == "heldwork") {
      const std::uint64_t n = std::min(s.budget() ? s.budget() : 1, kWork - worked_);
      s.charge(n);
      worked_ += n;
      if (worked_ == kWork)
        s.finish(args_);
      return;
    }
    if (entry_ == "write") {
      const se::value_t set[] = {se::value_t(std::string("score")), se::value_t(std::int64_t(42))};
      if (!s.call_now("state-set", set) || s.failed())
        throw se::dsl_error("RuntimeError", "state-set: " + s.error());
      const se::value_t get[] = {se::value_t(std::string("score"))};
      if (!s.call_now("state-get", get) || s.failed())
        throw se::dsl_error("RuntimeError", "state-get: " + s.error());
      return s.finish(s.reply());
    }
    if (entry_ == "call") {
      if (!s.has_reply()) {
        const std::string fn = std::get<std::string>(items.at(0).v);
        return s.call(fn, std::vector<se::value_t>(items.begin() + 1, items.end()));
      }
      return s.finish(s.failed() ? se::make_list({se::value_t(false), se::value_t(s.error())})
                                 : se::make_list({se::value_t(true), s.reply()}));
    }
    s.charge(s.budget()); // spin
  }

private:
  std::string entry_;
  se::value_t args_;
  std::shared_ptr<std::atomic<bool>> compiled_;
  std::uint64_t worked_ = 0;
};

class FakeEngine : public ari::ScriptEngine {
public:
  std::string language() const override { return "fake"; }
  void load_block(const ari::ScriptBlock &, ari::ScriptLane &,
                  std::vector<std::string> &) override {}
  std::shared_ptr<ari::ScriptActivation> client_activation(cvc::app &, ari::ClientCode code,
                                                           se::value_t args,
                                                           std::string &error) override {
    last_memory = code.max_memory;
    if (code.bytes != "fake code") {
      error = "not fake code";
      return nullptr;
    }
    return std::make_shared<FakeClientCode>(
        code.entry, args.is_nil() ? se::make_list() : std::move(args), compiled);
  }
  std::uint64_t last_memory = 0;
  std::shared_ptr<std::atomic<bool>> compiled = std::make_shared<std::atomic<bool>>(false);
};

const char *const kClientGuestsDoc = R"(meta: { name: client guests, min_libcvc: 3.7.5 }
server:
  client_programs: { steps: 2000 }
  client_guests: { steps: 2000, memory_mb: 4 }
init: (state-set "status" "up")
)";

std::shared_ptr<ClientRun> run_guest(ari::ServerDocument &doc, const std::string &pid,
                                     const std::string &entry, se::value_t args = se::value_t(),
                                     std::string module = "fake code") {
  auto run = std::make_shared<ClientRun>();
  doc.run_client_guest(pid, std::move(module), entry, std::move(args),
                       [run](const ari::ServerDocument::ClientOutcome &o) {
                         run->done = true;
                         run->outcome = o;
                       });
  return run;
}
} // namespace

// A client's guest runs as its client's program: in the participant's chroot, its value back, and
// the memory cap the document set handed to the engine.
TEST(ServerDocumentTest, AClientGuestRunsAsItsClientsProgram) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientGuestsDoc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  EXPECT_TRUE(doc.block().client_guests.on);
  const auto engine = std::make_shared<FakeEngine>();
  doc.use_client_guests(engine);
  doc.load(path);

  const auto echo =
      run_guest(doc, "p1", "echo",
                se::make_list({se::value_t(std::int64_t(41)), se::value_t(std::string("hi"))}));
  const auto write = run_guest(doc, "p2", "write");
  step_until_done(doc, {echo, write});
  ASSERT_TRUE(echo->done && write->done);
  ASSERT_TRUE(echo->outcome.ok) << echo->outcome.code << ": " << echo->outcome.message;
  EXPECT_EQ(text(echo->outcome.value),
            text(se::make_list({se::value_t(std::int64_t(41)), se::value_t(std::string("hi"))})));
  EXPECT_EQ(engine->last_memory, 4u * 1024u * 1024u) << "client_guests: memory_mb";
  ASSERT_TRUE(write->outcome.ok) << write->outcome.code << ": " << write->outcome.message;
  EXPECT_EQ(text(write->outcome.value), "\"42\"");
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p2.score"), "42");
  EXPECT_EQ(value_at(app, "score"), "<absent>");
  EXPECT_EQ(value_at(app, "ui.docs.arisrv.score"), "<absent>");
}

// Its calls reach what its client's program has, and no more: no spawn, not the natives that run
// it, no key the relay owns, nothing outside its participant.
TEST(ServerDocumentTest, AClientGuestsCallsReachOnlyItsProgramsEnvironment) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientGuestsDoc);
  cvc::app app;
  cvc::state::instance(app)("conf.rooms.standup.topic").value(std::string("standup at ten"));
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.use_client_guests(std::make_shared<FakeEngine>());
  doc.load(path);

  const auto call = [&](const std::string &pid, std::vector<se::value_t> args) {
    const auto r = run_guest(doc, pid, "call", se::make_list(std::move(args)));
    step_until_done(doc, {r});
    EXPECT_TRUE(r->done);
    EXPECT_TRUE(r->outcome.ok) << r->outcome.code << ": " << r->outcome.message;
    return text(r->outcome.value);
  };
  const std::string spawn = call(
      "p1", {se::value_t(std::string("spawn")), se::value_t(std::string("(state-set \"/x\" 1)"))});
  EXPECT_NE(spawn.find("NameError"), std::string::npos) << spawn;
  const std::string result =
      call("p2", {se::value_t(std::string("__client-result")), se::value_t(std::int64_t(1))});
  EXPECT_NE(result.find("PermissionError"), std::string::npos) << result;
  const std::string guest = call("p3", {se::value_t(std::string("__client-guest"))});
  EXPECT_NE(guest.find("PermissionError"), std::string::npos) << guest;
  const std::string pose =
      call("p4", {se::value_t(std::string("state-set")), se::value_t(std::string("pose")),
                  se::value_t(std::int64_t(1))});
  EXPECT_NE(pose.find("PermissionError"), std::string::npos) << pose;
  const std::string topic =
      call("p5", {se::value_t(std::string("state-get")), se::value_t(std::string("topic"))});
  EXPECT_EQ(topic, "(#t nil)") << "the room's topic is outside its chroot";
  EXPECT_EQ(value_at(app, "x"), "<absent>");
  EXPECT_EQ(value_at(app, "conf.rooms.standup.participants.p4.pose"), "<absent>");
}

// The refusals: no client_guests:, no engine, not loaded, code the engine won't take, too large, no
// export, a second run while the client's first runs (a program or a guest), and its cap.
TEST(ServerDocumentTest, AClientGuestsRefusalsAndCaps) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string programs = dir.write("programs.ari", kClientProgramsDoc);
  {
    cvc::app app;
    ari::ServerDocument doc(app, kRoom);
    ASSERT_EQ(doc.read(programs), "");
    doc.use_client_guests(std::make_shared<FakeEngine>());
    doc.load(programs);
    const auto r = run_guest(doc, "p1", "echo");
    ASSERT_TRUE(r->done) << "refused at once";
    EXPECT_EQ(r->outcome.code, "unavailable") << "client_programs: is not client_guests:";
  }
  const std::string path = dir.write("server.ari", kClientGuestsDoc);
  {
    cvc::app app;
    ari::ServerDocument doc(app, kRoom);
    ASSERT_EQ(doc.read(path), "");
    doc.load(path);
    const auto r = run_guest(doc, "p1", "echo");
    ASSERT_TRUE(r->done);
    EXPECT_EQ(r->outcome.code, "unavailable") << "no engine";
    EXPECT_NE(r->outcome.message.find("arisrvx"), std::string::npos) << r->outcome.message;
  }
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  doc.use_client_guests(std::make_shared<FakeEngine>());
  const auto early = run_guest(doc, "p1", "echo");
  ASSERT_TRUE(early->done);
  EXPECT_EQ(early->outcome.code, "unavailable") << "before the document loads";
  doc.load(path);

  const auto foreign = run_guest(doc, "p1", "echo", se::value_t(), "not fake code");
  ASSERT_TRUE(foreign->done);
  EXPECT_EQ(foreign->outcome.code, "invalid");
  EXPECT_EQ(foreign->outcome.message, "not fake code") << "the engine's own reason";
  const auto huge = run_guest(doc, "p1", "echo", se::value_t(),
                              std::string(ari::ServerDocument::kClientGuestMax + 1, 'x'));
  ASSERT_TRUE(huge->done);
  EXPECT_EQ(huge->outcome.code, "invalid");
  const auto unnamed = run_guest(doc, "p1", "");
  ASSERT_TRUE(unnamed->done);
  EXPECT_EQ(unnamed->outcome.code, "invalid");

  const auto program = run_client(doc, "p1", "(state-set \"n\" 1) 1");
  const auto guest = run_guest(doc, "p1", "echo");
  ASSERT_TRUE(guest->done) << "refused at once";
  EXPECT_EQ(guest->outcome.code, "rate_limited") << "one program or guest per client";
  step_until_done(doc, {program});
  EXPECT_TRUE(program->outcome.ok) << program->outcome.message;

  const auto spin = run_guest(doc, "p1", "spin");
  step_until_done(doc, {spin});
  ASSERT_TRUE(spin->done);
  EXPECT_EQ(spin->outcome.code, "resource_exhausted") << spin->outcome.message;
  const auto after = run_guest(doc, "p1", "echo");
  step_until_done(doc, {after});
  EXPECT_TRUE(after->outcome.ok) << "the capped one has ended";
}

// A guest whose activation isn't ready (its module still compiling) is held, its program not yet
// started, so the wait costs none of its caps; meanwhile it counts as running; it starts at the
// first step() after it is ready.
TEST(ServerDocumentTest, AClientGuestIsHeldUntilItIsReady) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientGuestsDoc);
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  const auto engine = std::make_shared<FakeEngine>();
  doc.use_client_guests(engine);
  doc.load(path);

  const auto held = run_guest(doc, "p1", "held", se::make_list({se::value_t(std::int64_t(7))}));
  for (int i = 0; i < 50; ++i)
    doc.step(240 + i, (240 + i) / 120.0);
  EXPECT_FALSE(held->done) << "held while its module compiles, however many steps go by";
  const auto again = run_guest(doc, "p1", "echo");
  ASSERT_TRUE(again->done) << "refused at once";
  EXPECT_EQ(again->outcome.code, "rate_limited");
  engine->compiled->store(true);
  step_until_done(doc, {held});
  ASSERT_TRUE(held->done);
  ASSERT_TRUE(held->outcome.ok) << held->outcome.code << ": " << held->outcome.message;
  EXPECT_EQ(text(held->outcome.value), text(se::make_list({se::value_t(std::int64_t(7))})));
}

namespace {
// A program of `n` additions, its cost in steps a few times n.
std::string additions(int n) {
  std::string s;
  for (int i = 0; i < n; ++i)
    s += "(+ 1 1)\n";
  return s;
}

// Step the document until `run` has its outcome, for as many steps as a long one needs.
void step_until_one(ari::ServerDocument &doc, const std::shared_ptr<ClientRun> &run) {
  for (int i = 0; i < 400 && !run->done; ++i)
    doc.step(240 + i, (240 + i) / 120.0);
}
} // namespace

// Each client's limits (set_client_limits, ARISRV_IDENTITY.md ID4a): asked at each start with the
// document's caps, they lower one client's, refuse another its programs, and leave the rest at the
// document's. One asking for more than the document's gets it, or is held to the document's, as
// decision D2 has it (kClientLimitsAboveDocument), and the action lane's caps hold over both. A
// change applies at the client's next start.
TEST(ServerDocumentTest, EachClientsLimitsLowerItsProgramsCaps) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  using Kind = ari::ServerDocument::ClientKind;
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientProgramsDoc); // steps: 2000
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("ariadne.limits.action_max_steps").value(std::string("100000"));
  // Steps alone decide here: the action lane's 0.1 s would stop the heavy program first on a slow
  // (Debug) build, and the time it takes is no measure of the caps under test.
  root("ariadne.limits.action_max_time").value(std::string("0"));
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  std::vector<std::string> asked;
  std::uint64_t low = 50;
  doc.set_client_limits([&](const std::string &pid, Kind kind, const ari::ClientLimits &document) {
    asked.push_back(pid);
    EXPECT_EQ(kind, Kind::program);
    EXPECT_TRUE(document.on);
    EXPECT_EQ(document.max_steps, 2000u) << "the document's caps, as its server: block has them";
    ari::ClientLimits caps = document;
    if (pid == "low")
      caps.max_steps = low;
    else if (pid == "high")
      caps.max_steps = 50000;
    else if (pid == "none")
      caps.on = false;
    return caps;
  });
  doc.load(path);
  const std::string light = additions(100);  // over 50 steps, under 2000
  const std::string heavy = additions(1500); // over 2000 (and under 50000, the lane's here)

  const auto outcome = [&](const std::string &pid, const std::string &source) {
    const auto r = run_client(doc, pid, source);
    step_until_one(doc, r);
    EXPECT_TRUE(r->done) << pid;
    return r->outcome.ok ? std::string("ok") : r->outcome.code;
  };
  EXPECT_EQ(outcome("mid", light), "ok");
  EXPECT_EQ(outcome("mid", heavy), "resource_exhausted") << "the document's 2000 steps";
  EXPECT_EQ(outcome("low", light), "resource_exhausted") << "lowered to 50";
  if constexpr (ari::ServerDocument::kClientLimitsAboveDocument)
    EXPECT_EQ(outcome("high", heavy), "ok") << "raised above the document's";
  else
    EXPECT_EQ(outcome("high", heavy), "resource_exhausted") << "held to the document's 2000";

  const auto none = run_client(doc, "none", "1");
  ASSERT_TRUE(none->done) << "refused at once";
  EXPECT_EQ(none->outcome.code, "forbidden");
  EXPECT_NE(none->outcome.message.find("limits"), std::string::npos) << none->outcome.message;

  low = 0;
  EXPECT_EQ(outcome("low", light), "ok")
      << "a change applies at the next start (0: the document's)";
  root("ariadne.limits.action_max_steps").value(std::string("50"));
  EXPECT_EQ(outcome("mid", light), "resource_exhausted") << "the action lane's hold over both";
  EXPECT_EQ(asked, (std::vector<std::string>{"mid", "mid", "low", "high", "none", "low", "mid"}));
}

// A guest's caps are its client's too: its memory (as D2 has it), its steps (a held
// guest's as well, once it starts), a refusal by kind, and a function that throws refusing the
// start.
TEST(ServerDocumentTest, EachClientsLimitsCapItsGuests) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  using Kind = ari::ServerDocument::ClientKind;
  TempDir dir;
  const std::string path = dir.write("server.ari", kClientGuestsDoc); // guests: 2000 steps, 4 MiB
  cvc::app app;
  ari::ServerDocument doc(app, kRoom);
  ASSERT_EQ(doc.read(path), "");
  const auto engine = std::make_shared<FakeEngine>();
  doc.use_client_guests(engine);
  doc.set_client_limits([](const std::string &pid, Kind kind, const ari::ClientLimits &document) {
    if (pid == "broken")
      throw std::runtime_error("the registry is gone");
    ari::ClientLimits caps = document;
    if (kind == Kind::guest) {
      EXPECT_EQ(document.max_memory, 4u << 20) << "client_guests:' memory_mb";
      if (pid == "big")
        caps.max_memory = 32u << 20; // over the document's 4 MiB
      else if (pid == "lean")
        caps.max_memory = 1u << 20;
      else if (pid == "tight")
        caps.max_steps = 50;
      else if (pid == "programs-only")
        caps.on = false;
    }
    return caps;
  });
  doc.load(path);

  const auto finished = [&](const std::shared_ptr<ClientRun> &r) {
    step_until_one(doc, r);
    EXPECT_TRUE(r->done);
    return r->outcome.ok ? std::string("ok") : r->outcome.code;
  };
  EXPECT_EQ(finished(run_guest(doc, "p1", "echo")), "ok");
  EXPECT_EQ(engine->last_memory, 4u << 20) << "the document's";
  EXPECT_EQ(finished(run_guest(doc, "lean", "echo")), "ok");
  EXPECT_EQ(engine->last_memory, 1u << 20) << "its own";
  EXPECT_EQ(finished(run_guest(doc, "big", "echo")), "ok");
  if constexpr (ari::ServerDocument::kClientLimitsAboveDocument)
    EXPECT_EQ(engine->last_memory, 32u << 20) << "raised above the document's";
  else
    EXPECT_EQ(engine->last_memory, 4u << 20) << "held to the document's";
  EXPECT_EQ(finished(run_guest(doc, "p1", "work")), "ok") << "500 steps, under 2000";
  EXPECT_EQ(finished(run_guest(doc, "tight", "work")), "resource_exhausted") << "50 steps";

  const auto held = run_guest(doc, "tight", "heldwork");
  for (int i = 0; i < 10; ++i)
    doc.step(240 + i, (240 + i) / 120.0);
  EXPECT_FALSE(held->done) << "held while it compiles";
  engine->compiled->store(true);
  EXPECT_EQ(finished(held), "resource_exhausted") << "started under its client's caps";

  const auto refused = run_guest(doc, "programs-only", "echo");
  ASSERT_TRUE(refused->done) << "refused at once";
  EXPECT_EQ(refused->outcome.code, "forbidden");
  EXPECT_EQ(finished(run_client(doc, "programs-only", "(+ 1 1)")), "ok") << "its programs may run";

  const auto broken = run_guest(doc, "broken", "echo");
  ASSERT_TRUE(broken->done) << "refused at once";
  EXPECT_EQ(broken->outcome.code, "unavailable");
  EXPECT_NE(broken->outcome.message.find("the registry is gone"), std::string::npos)
      << broken->outcome.message;
}
