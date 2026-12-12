/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ariadne_sandbox_readers_test: a sandboxed mount's data decoded in its own process
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d). The shell fetches, a real ari-sandbox-test
// process decodes, the shell checks and keeps: each format the sandbox reads lands as it would
// have landed decoded here; what the shell refuses of a reply is refused by name; a crash in a
// decoder stops only its process; and the data store sends a mount's requests to its process.

#include "temp_path.h"

#include <boost/any.hpp>
#include <chrono>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/sandbox_buffers.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/state/state.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <typeinfo>
#include <vector>

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;

namespace {

ca::SandboxOptions test_options() {
  ca::SandboxOptions o;
  o.binary = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  o.binary += ".exe";
#endif
  return o;
}

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

std::string slurp(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::vector<cvc::archive::file> one(const std::string &path, std::string bytes) {
  return {cvc::archive::file{path, std::make_shared<const std::string>(std::move(bytes))}};
}

ca::DataSpec spec_as(const std::string &as, const std::string &uri = "test://x") {
  ca::DataSpec s;
  s.as = as;
  s.uri = uri;
  return s;
}

// The codec type of a payload, and its codec's bytes (empty for a payload no codec takes).
std::string codec_bytes(cvc::app &app, const boost::any &a) {
  if (const auto *b = boost::any_cast<ca::DataBytes>(&a))
    return *b ? **b : std::string();
  cvc::state_codec_registry reg;
  cvc::register_volume_geometry_codecs(app, reg);
  for (const char *type : {"cvc::volume", "cvc::geometry", "cvc::image", "cvc::point_classes",
                           "cvc::contour_stack", "cvc::height_field"}) {
    try {
      const std::vector<unsigned char> v = reg.encode(type, a);
      return std::string(type) + ":" + std::string(v.begin(), v.end());
    } catch (const boost::bad_any_cast &) {
    }
  }
  return std::string();
}

// Every node under `a` in `x` and under `b` in `y`: the same names, values and data (the same
// C++ type, and the same codec bytes).
void expect_same(cvc::app &x, const std::string &a, cvc::app &y, const std::string &b) {
  cvc::state &na = cvc::state::instance(x)(a);
  cvc::state &nb = cvc::state::instance(y)(b);
  const std::vector<std::string> ka = na.childNames(), kb = nb.childNames();
  ASSERT_EQ(ka, kb) << a;
  for (const std::string &k : ka) {
    cvc::state &ca_ = na(k);
    cvc::state &cb_ = nb(k);
    EXPECT_EQ(ca_.value(), cb_.value()) << a << "." << k;
    const boost::any da = ca_.data(), db = cb_.data();
    EXPECT_EQ(std::string(da.type().name()), std::string(db.type().name())) << a << "." << k;
    if (!da.empty()) {
      const std::string ea = codec_bytes(x, da);
      EXPECT_FALSE(ea.empty()) << a << "." << k << " holds what no codec takes";
      EXPECT_TRUE(ea == codec_bytes(y, db)) << a << "." << k << ": not the same payload";
    }
    expect_same(x, a + "." + k, y, b + "." + k);
  }
}

struct Readers : ::testing::Test {
  cvc_test::TempPath dir{
      "ari_sandbox_readers_" +
      std::string(::testing::UnitTest::GetInstance()->current_test_info()->name())};
  // `here` decodes in this process, what out of process must equal; `shell` is where what the
  // process decoded lands.
  cvc::app here;
  cvc::app shell;
  std::unique_ptr<ca::SandboxLauncher> launcher;
  std::shared_ptr<ca::SandboxProcess> p;
  std::shared_ptr<ca::SandboxDecodeRoute> route;

  void SetUp() override {
    fs::remove_all(dir);
    fs::create_directories(dir);
    launcher = std::make_unique<ca::SandboxLauncher>(test_options());
    p = start();
    route = std::make_shared<ca::SandboxDecodeRoute>();
    route->set_process(p);
  }
  void TearDown() override {
    if (HasFailure() && p) // what the process said, when a case failed
      for (const std::string &line : p->log())
        std::cerr << "ari-sandbox-test: " << line << "\n";
    route.reset();
    p.reset();
    launcher.reset();
  }
  std::shared_ptr<ca::SandboxProcess> start() {
    std::shared_ptr<ca::SandboxProcess> q = launcher->start("x");
    EXPECT_TRUE(q && q->wait(ca::SandboxState::running, 60.0)) << (q ? q->reason() : "");
    return q;
  }
  // `spec`'s files decoded in the process and written at `node` of the shell's app: "" or why not.
  std::string there(const ca::DataSpec &spec, const std::vector<cvc::archive::file> &files,
                    const std::string &node = "data.there", ca::SandboxDecodeRoute *r = nullptr) {
    try {
      const ca::DataDecoder write = (r ? r : route.get())->decode(spec, files);
      ca::DataDecode d{shell, spec, node, files};
      write(d);
      return std::string();
    } catch (const std::exception &e) {
      return e.what();
    }
  }
  // ... and here: "" or the decoder's error.
  std::string at_home(const ca::DataSpec &spec, const std::vector<cvc::archive::file> &files) {
    try {
      ca::run_data_decoder(here, spec, "data.here", files);
      return std::string();
    } catch (const std::exception &e) {
      return e.what();
    }
  }
  void tamper(const std::string &how) {
    ASSERT_TRUE(p->send(se::make_dict(
        {{"k", se::value_t(std::string("test.tamper"))}, {"how", se::value_t(how)}})));
  }
};

const char *kTerrainJson = R"({"bounds": {"min_x": -10, "min_y": -10, "max_x": 10, "max_y": 10},
  "rows": 3, "cols": 3, "grid": [[2, 2, 2], [1, 1, 1], [0, 0, 0]]})";

} // namespace

// Each format the sandbox reads (sandbox.cpp's list), decoded in the process, lands as it lands
// decoded here: the same outputs, values and payloads, held as the built-in decoders hold them.
TEST_F(Readers, EachSandboxedFormatLandsAsItWouldDecodedHere) {
  cvc::volume vol(here, cvc::dimension(3, 4, 5), cvc::Float, cvc::bounding_box(0, 0, 0, 2, 3, 4));
  for (int k = 0; k < 5; ++k)
    for (int j = 0; j < 4; ++j)
      for (int i = 0; i < 3; ++i)
        vol(i, j, k, i + 10.0 * j + 100.0 * k);
  vol.write((dir / "v.rawiv").generic_string());
  vol.write((dir / "v.mrc").generic_string());
  cvc::point_classes pc;
  pc.add("seeds", 1, 2, 3);
  pc.add("seeds", 4, 5, 6);
  cvc::write_point_classes(here, pc, (dir / "p.vgr").generic_string());
  cvc::contour_stack s;
  s.add(0, "axon", {0, 0, 1, 0, 1, 1, 0, 1});
  s.add(1, "axon", {0, 0, 2, 0, 1, 1});
  s.add(1, "dendrite", {5, 5, 6, 5, 5, 6});
  cvc::write_contours(here, s, (dir / "c.cvcc").generic_string());
  cvc::write_contours(here, s, (dir / "c.contour").generic_string());

  const struct {
    const char *name, *as;
    std::string bytes;
  } cases[] = {
      {"m.off", "mesh", "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n"},
      {"v.rawiv", "volume", slurp(dir / "v.rawiv")},
      {"v.mrc", "volume", slurp(dir / "v.mrc")},
      {"p.vgr", "point_classes", slurp(dir / "p.vgr")},
      {"c.cvcc", "contours", slurp(dir / "c.cvcc")},
      {"c.contour", "contours", slurp(dir / "c.contour")},
      {"t.json", "json", R"({"a": 1, "b": [true, "x", 2.5], "c": {"d.e": null}, "f": {}})"},
      {"terrain.json", "heightfield", kTerrainJson},
  };
  for (const auto &c : cases) {
    SCOPED_TRACE(c.name);
    const ca::DataSpec spec = spec_as(c.as, std::string("test://") + c.name);
    const auto files = one(c.name, c.bytes);
    ASSERT_EQ(at_home(spec, files), "");
    ASSERT_EQ(there(spec, files), "");
    expect_same(here, "data.here", shell, "data.there");
    cvc::state::instance(here)("data").removeChild("here");
    cvc::state::instance(shell)("data").removeChild("there");
  }
  EXPECT_EQ(route->stats().decoded, std::size(cases));
  EXPECT_EQ(route->stats().failed, 0u);
}

// A decoder's own error comes back in its own words, as it would have said them here.
TEST_F(Readers, ADecodersErrorComesBackInItsOwnWords) {
  for (const auto &[as, name, bytes] :
       {std::tuple<std::string, std::string, std::string>{"json", "t.json", "{"},
        {"mesh", "m.off", "OFF\nnot a mesh"},
        {"nope", "x.bin", "x"}}) {
    SCOPED_TRACE(as);
    const auto files = one(name, bytes);
    const std::string want = at_home(spec_as(as), files);
    ASSERT_NE(want, "");
    EXPECT_EQ(there(spec_as(as), files), want);
  }
  EXPECT_EQ(route->stats().failed, 3u);
}

// What the shell refuses of a reply, by name: a mesh index out of range, an oversize picture, a
// malformed buffer header, an output named for one of the store's own keys, a payload no buffer
// carries, and a buffer past what the mount may still take. Nothing is written for any of them.
TEST_F(Readers, WhatTheShellRefusesOfAReplyIsRefusedByName) {
  const auto dummy = one("x.bin", "x");
  EXPECT_EQ(there(spec_as("test.bad_mesh"), dummy),
            "an index out of range (triangle 0 names vertex 7 of 3)");
  EXPECT_EQ(there(spec_as("test.big_image"), dummy),
            "a picture 9000 x 1, past its cap of 8192 px a side");
  EXPECT_TRUE(contains(there(spec_as("test.odd"), dummy), "which no buffer carries"))
      << "refused in the process, which says why";

  const auto mesh = one("m.off", "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n");
  tamper("magic");
  EXPECT_EQ(there(spec_as("mesh"), mesh), "not a mesh (its magic)");
  tamper("status");
  EXPECT_EQ(there(spec_as("mesh"), mesh), "an output named 'status', one of the store's own keys");
  tamper("");
  EXPECT_EQ(there(spec_as("mesh"), mesh), "") << "untampered, it lands";

  // The memory cap: a buffer past what is left of it is refused before any chunk is asked for.
  cvc::volume vol(here, cvc::dimension(32, 32, 32), cvc::Float);
  vol.write((dir / "big.rawiv").generic_string());
  const auto big = one("big.rawiv", slurp(dir / "big.rawiv"));
  route->set_room(64 << 10);
  const std::string why = there(spec_as("volume"), big);
  EXPECT_EQ(why.rfind("a buffer of ", 0), 0u) << why;
  EXPECT_TRUE(contains(why, "bytes that may be taken")) << why;
  route->set_room(~std::uint64_t{0});
  EXPECT_EQ(there(spec_as("volume"), big), "");
  EXPECT_FALSE(cvc::state::instance(shell)("data.there").childNames().empty());
}

// What the store keeps of what the process decoded counts for the mount, once per store node.
TEST_F(Readers, WhatItDecodedIsCountedOncePerStoreNode) {
  cvc::volume vol(here, cvc::dimension(16, 16, 16), cvc::Float);
  vol.write((dir / "v.rawiv").generic_string());
  const auto files = one("v.rawiv", slurp(dir / "v.rawiv"));
  EXPECT_EQ(route->held_bytes(), 0u);
  ASSERT_EQ(there(spec_as("volume"), files, "data.a"), "");
  const std::uint64_t one_volume = route->held_bytes();
  EXPECT_GT(one_volume, 16u * 16 * 16 * 4);
  ASSERT_EQ(there(spec_as("volume"), files, "data.a"), "") << "reloaded";
  EXPECT_EQ(route->held_bytes(), one_volume);
  ASSERT_EQ(there(spec_as("volume"), files, "data.b"), "");
  EXPECT_EQ(route->held_bytes(), 2 * one_volume);
}

// A crash in a decoder stops its process, and only its: the decode fails saying so, and another
// mount's process decodes on.
TEST_F(Readers, ACrashInADecoderStopsOnlyItsProcess) {
  std::shared_ptr<ca::SandboxProcess> other = start();
  ca::SandboxDecodeRoute other_route;
  other_route.set_process(other);
  const std::string why = there(spec_as("test.crash"), one("x.bin", "x"));
  EXPECT_EQ(why.rfind("its sandbox process stopped (", 0), 0u) << why;
  EXPECT_EQ(p->state(), ca::SandboxState::stopped);
  EXPECT_EQ(there(spec_as("json"), one("t.json", "[1]"), "data.other", &other_route), "");
  EXPECT_EQ(other->state(), ca::SandboxState::running);
  EXPECT_EQ(there(spec_as("json"), one("t.json", "[1]")), "its sandbox process is not running");
}

TEST_F(Readers, WithNoProcessADecodeFailsSayingSo) {
  route->set_process(nullptr);
  EXPECT_EQ(there(spec_as("json"), one("t.json", "[1]")), "its sandbox process is not running");
  const ca::DataDecodeRoute gone = ca::SandboxDecodeRoute::route_of(route);
  route.reset();
  try {
    gone(spec_as("json"), one("t.json", "[1]"));
    ADD_FAILURE() << "decoded with no route";
  } catch (const std::exception &e) {
    EXPECT_STREQ(e.what(), "its sandbox process is not running");
  }
  EXPECT_FALSE(ca::data_decoder_parses("files"));
  EXPECT_FALSE(ca::data_decoder_parses("bytes"));
  EXPECT_FALSE(ca::data_decoder_parses("text"));
  EXPECT_TRUE(ca::data_decoder_parses("json"));
}

// The data store sends what is bound under a routed scope to its process, keeps it apart from the
// same request decoded here, and decodes here what is bound elsewhere and what parses nothing.
TEST_F(Readers, TheStoreSendsAMountsRequestsToItsProcess) {
  std::ofstream(dir / "m.off", std::ios::binary) << "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
  const std::shared_ptr<ca::DataStore> store = ca::DataStore::of(shell);
  store->set_decode_route("apps.x", ca::SandboxDecodeRoute::route_of(route));
  const auto error = [&](const std::string &node) {
    return cvc::state::instance(shell)(node + ".error").value();
  };
  ca::DataSpec spec;
  spec.name = "m";
  spec.uri = (dir / "m.off").generic_string();
  const std::string node = store->bind("apps.x", spec);
  ASSERT_TRUE(store->wait(node, 60)) << error(node);
  ca::DataSpec routed = spec;
  routed.process = "apps.x";
  EXPECT_EQ(node, "data." + ca::data_key(routed));
  const auto g = boost::any_cast<std::shared_ptr<const cvc::geometry>>(
      cvc::state::instance(shell)(node + ".geometry").data());
  ASSERT_TRUE(g);
  EXPECT_EQ(g->num_points(), 3u);
  EXPECT_EQ(g->num_tris(), 1u);
  EXPECT_EQ(route->stats().decoded, 1u);
  EXPECT_EQ(cvc::state::instance(shell)("apps.x.data.m").linkTarget(), node);

  const std::string inner = store->bind("apps.x.inner", spec);
  EXPECT_EQ(inner, node) << "under the scope, the same request";
  const std::string elsewhere = store->bind("apps.y", spec);
  ASSERT_TRUE(store->wait(elsewhere, 60)) << error(elsewhere);
  EXPECT_EQ(elsewhere, "data." + ca::data_key(spec));
  ca::DataSpec text = spec;
  text.name = "t";
  text.as = "text";
  const std::string plain = store->bind("apps.x", text);
  ASSERT_TRUE(store->wait(plain, 60)) << error(plain);
  EXPECT_EQ(route->stats().asked, 1u) << "neither went to the process";

  store->set_decode_route("apps.x", nullptr);
  store->reload(node);
  EXPECT_FALSE(store->wait(node, 60));
  EXPECT_EQ(error(node), "its sandbox process is not running");
}
