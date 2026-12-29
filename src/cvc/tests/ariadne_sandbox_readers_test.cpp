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
// SH17d-4a: a mount's pictures too, which the image cache sends to its process. SH17d-4b: the
// shell's decode-only process, for the pictures the cache is asked to decode apart (applications'
// icons). SH17d-5: an application's rasters, painted in its process and shown here: what its
// process sends of them, and what the shell takes. SH17d-6: the files a mounted scene's nodes
// name (a mesh, a volume, a texture), parsed in its process. SH17d-6b: procedural nodes' parameter
// caps, for such an application. And contour_lab's contours, with the files beside its file.

#include "model_gltf_fixtures.h"
#include "temp_path.h"

#include <algorithm>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/sandbox_buffers.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_rasters.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_caps.h>
#include <cvc/ariadne/scene_generated_world.h>
#include <cvc/ariadne/scene_geometry.h>
#include <cvc/ariadne/stream/raster.h>
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/ariadne/stream_intrinsics.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/image/image_encode.h>
#include <cvc/model/model.h>
#include <cvc/model/model_file_io.h>
#include <cvc/net/http_client.h> // a package registry in memory
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hex: a package's sum
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/utility/archive.h> // pack_tar, gzip: a package's archive
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <cvc/world/building_archetypes.h>
#include <cvc/world/generated_world.h>
#include <cvc/world/npy.h>
#include <cvc/world/world_spec.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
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

// ── SH17d-4a: a mount's pictures, decoded in its process ──

namespace {

// A w x h picture whose every pixel is its own, as PNG.
std::string png_of(int w, int h) {
  cvc::image img(w, h);
  unsigned char *px = img.data();
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      unsigned char *p = px + (static_cast<std::size_t>(y) * w + x) * 4;
      p[0] = static_cast<unsigned char>(x);
      p[1] = static_cast<unsigned char>(y);
      p[2] = static_cast<unsigned char>(x ^ y);
      p[3] = 255;
    }
  return cvc::encode_png(img);
}

std::shared_ptr<const std::string> shared(const std::string &s) {
  return std::make_shared<const std::string>(s);
}

std::string media_file(const std::string &name) {
  return slurp(fs::path(__FILE__).parent_path().parent_path().parent_path() / "ari" / "tests" /
               "media" / name);
}

bool same_pixels(const cvc::image &a, const cvc::image &b) {
  return a.width() == b.width() && a.height() == b.height() && a.format() == b.format() &&
         a.type() == b.type() && a.size_bytes() == b.size_bytes() &&
         std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
}

} // namespace

// A still picture and an animation, decoded in the process, come back as the cache decodes them
// here (media::decode_picture): the same frames, downscaled to the long side asked for, and the
// same delays.
TEST_F(Readers, APictureIsDecodedThereAsTheCacheDecodesItHere) {
  const ca::media::PictureAsk ask{100, cvc::image_decode_limits{}};
  const std::string gif = media_file("anim.gif");
  ASSERT_FALSE(gif.empty());
  for (const std::string &bytes : {png_of(300, 200), gif}) {
    const ca::media::PictureDecoded want =
        ca::media::decode_picture(bytes.data(), bytes.size(), ask);
    ASSERT_TRUE(want.error.empty()) << want.error;
    const ca::media::PictureDecoded got = route->picture(shared(bytes), ask);
    ASSERT_TRUE(got.error.empty()) << got.error;
    ASSERT_EQ(got.frames.size(), want.frames.size());
    EXPECT_EQ(got.delays_ms, want.delays_ms);
    for (std::size_t i = 0; i < got.frames.size(); ++i)
      EXPECT_TRUE(same_pixels(got.frames[i], want.frames[i])) << "frame " << i;
  }
  const ca::media::PictureDecoded still = route->picture(shared(png_of(300, 200)), ask);
  ASSERT_EQ(still.frames.size(), 1u);
  EXPECT_EQ(still.frames[0].width(), 100);
  EXPECT_EQ(still.frames[0].height(), 67);
  EXPECT_GT(ca::media::decode_picture(gif.data(), gif.size(), ask).frames.size(), 1u);
  EXPECT_EQ(route->stats().pictures, 3u);
}

// What the shell refuses of a picture is refused by name: bytes no decoder takes (in its own
// words), bytes past its decoder's cap, a frame past the long side asked for, a malformed header,
// and a frame past what is left of the memory cap.
TEST_F(Readers, WhatTheShellRefusesOfAPictureIsRefusedByName) {
  const ca::media::PictureAsk ask{100, cvc::image_decode_limits{}};
  const std::string junk = "not a picture at all";
  const ca::media::PictureDecoded here = ca::media::decode_picture(junk.data(), junk.size(), ask);
  ASSERT_FALSE(here.error.empty());
  EXPECT_EQ(route->picture(shared(junk), ask).error, here.error);

  const std::string png = png_of(300, 200);
  ca::media::PictureAsk capped = ask;
  capped.decode.max_bytes = 16;
  EXPECT_EQ(route->picture(shared(png), capped).error,
            ca::media::decode_picture(png.data(), png.size(), capped).error);

  tamper("big_picture");
  ca::media::PictureDecoded r = route->picture(shared(png), ask);
  EXPECT_TRUE(contains(r.error, "4096 x 1") && contains(r.error, "100 px a side")) << r.error;
  EXPECT_TRUE(r.frames.empty());
  tamper("magic");
  r = route->picture(shared(png), ask);
  EXPECT_EQ(r.error, "not a picture (its magic)");
  EXPECT_TRUE(r.frames.empty());
  tamper("");

  route->set_room(1000);
  r = route->picture(shared(png), ask);
  EXPECT_TRUE(contains(r.error, "1000")) << r.error;
  route->set_room(~std::uint64_t{0});
  EXPECT_TRUE(route->picture(shared(png), ask).error.empty());
  EXPECT_EQ(route->stats().pictures, 1u);
}

// The image cache sends the pictures of a mount's scope to its process: decoded there, fitted here
// to the same raster as here, kept apart from the same picture shown elsewhere, and counted for the
// mount. With its process gone, its picture fails saying so.
TEST_F(Readers, TheCacheSendsAMountsPicturesToItsProcess) {
  const std::string png = png_of(300, 200);
  ca::media::ImageCache cache(shell);
  cache.set_fetcher([png](const std::string &, const std::string &, ca::media::FetchDone done) {
    ca::media::FetchResult r;
    r.ok = true;
    r.bytes = png;
    done(std::move(r));
  });
  cache.set_decode_route("apps.x", ca::SandboxDecodeRoute::picture_route_of(route));
  const auto settled = [&](const ca::media::ImageRequest &rq) {
    ca::media::ImageView v;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < end) {
      cache.pump();
      v = cache.image(rq);
      if (v.status != ca::media::LoadStatus::Loading)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return v;
  };
  ca::media::ImageRequest rq;
  rq.uri = "test://p.png";
  rq.w = 64;
  rq.scope = "apps.x.inner";
  ca::media::ImageRequest elsewhere = rq;
  elsewhere.scope = "apps.y";
  const ca::media::ImageView there = settled(rq);
  ASSERT_EQ(there.status, ca::media::LoadStatus::Ready) << there.error;
  const ca::media::ImageView home = settled(elsewhere);
  ASSERT_EQ(home.status, ca::media::LoadStatus::Ready) << home.error;
  EXPECT_NE(there.name, home.name) << "kept apart";
  EXPECT_TRUE(same_pixels(there.image, home.image));
  EXPECT_EQ(route->stats().pictures, 1u);
  EXPECT_EQ(cache.stats().routed_decodes, 1);
  EXPECT_EQ(cache.stats().decodes, 2);
  EXPECT_GE(cache.routed_bytes("apps.x"), there.image.size_bytes() + 300u * 200 * 4);
  EXPECT_EQ(cache.routed_bytes("apps.y"), 0u);

  route->set_process(nullptr);
  ca::media::ImageRequest other = rq;
  other.uri = "test://q.png";
  const ca::media::ImageView gone = settled(other);
  EXPECT_EQ(gone.status, ca::media::LoadStatus::Failed);
  EXPECT_EQ(gone.error, "its sandbox process is not running");
}

// SH17d-4b the image cache sends a picture asked for apart to its apart route: decoded there,
// fitted here to the same raster as here, and kept apart from the same picture decoded here. A
// scope's own route still comes first; with no apart route, it is decoded here.
TEST_F(Readers, TheCacheSendsAPictureAskedForApartToItsApartRoute) {
  const std::string png = png_of(300, 200);
  ca::media::ImageCache cache(shell);
  cache.set_fetcher([png](const std::string &, const std::string &, ca::media::FetchDone done) {
    ca::media::FetchResult r;
    r.ok = true;
    r.bytes = png;
    done(std::move(r));
  });
  const auto settled = [&](const ca::media::ImageRequest &rq) {
    ca::media::ImageView v;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (std::chrono::steady_clock::now() < end) {
      cache.pump();
      v = cache.image(rq);
      if (v.status != ca::media::LoadStatus::Loading)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return v;
  };
  ca::media::ImageRequest rq;
  rq.uri = "test://icon.png";
  rq.w = 32;
  rq.scope = "ui.shell";
  rq.decode_apart = true;
  const ca::media::ImageView here = settled(rq); // no apart route: here
  ASSERT_EQ(here.status, ca::media::LoadStatus::Ready) << here.error;
  EXPECT_EQ(cache.stats().routed_decodes, 0);

  const auto apart = std::make_shared<ca::SandboxDecodeOnly>(test_options());
  cache.set_apart_route(ca::SandboxDecodeOnly::picture_route_of(apart));
  const ca::media::ImageView there = settled(rq);
  ASSERT_EQ(there.status, ca::media::LoadStatus::Ready) << there.error;
  EXPECT_NE(there.name, here.name) << "kept apart";
  EXPECT_TRUE(same_pixels(there.image, here.image));
  EXPECT_EQ(apart->stats().pictures, 1u);
  EXPECT_EQ(cache.stats().routed_decodes, 1);

  // A mount's picture goes to its own process, asked for apart or not.
  cache.set_decode_route("apps.x", ca::SandboxDecodeRoute::picture_route_of(route));
  ca::media::ImageRequest mounted = rq;
  mounted.scope = "apps.x";
  ASSERT_EQ(settled(mounted).status, ca::media::LoadStatus::Ready);
  EXPECT_EQ(route->stats().pictures, 1u);
  EXPECT_EQ(apart->stats().pictures, 1u);

  // Not asked for apart: here, as before.
  ca::media::ImageRequest own = rq;
  own.decode_apart = false;
  own.w = 48;
  ASSERT_EQ(settled(own).status, ca::media::LoadStatus::Ready);
  EXPECT_EQ(apart->stats().pictures, 1u);
  EXPECT_EQ(cache.stats().routed_decodes, 2);
}

// SH17d-4b the shell's decode-only process: none before the first picture, which starts it and is
// decoded there as the cache decodes it here; its Hello names decode-only. It opens no application
// (an open closes its pipe). Idle past its time it is closed, and the next picture starts another,
// as after it stopped on its own.
TEST(DecodeOnly, ItStartsAtTheFirstPictureAndClosesOnceIdle) {
  const auto d = std::make_shared<ca::SandboxDecodeOnly>(test_options(), 0.5);
  EXPECT_FALSE(d->process());
  EXPECT_EQ(d->started(), 0);
  const ca::media::PictureAsk ask{100, cvc::image_decode_limits{}};
  const std::string png = png_of(300, 200);
  const ca::media::PictureDecoded want = ca::media::decode_picture(png.data(), png.size(), ask);
  ASSERT_TRUE(want.error.empty()) << want.error;
  const ca::media::PictureDecoded got = d->picture(shared(png), ask);
  ASSERT_TRUE(got.error.empty()) << got.error;
  ASSERT_EQ(got.frames.size(), 1u);
  EXPECT_TRUE(same_pixels(got.frames[0], want.frames[0]));
  const std::shared_ptr<ca::SandboxProcess> p = d->process();
  ASSERT_TRUE(p);
  EXPECT_EQ(d->started(), 1);
  const std::vector<std::string> caps = p->hello().capabilities;
  EXPECT_NE(std::find(caps.begin(), caps.end(), ca::kSandboxDecodeOnlyCapability), caps.end());
  EXPECT_EQ(p->hello().app, ca::kSandboxDecodeOnlyApp);

  d->close_idle(); // just used: it stays
  EXPECT_EQ(d->process(), p);
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  d->close_idle();
  EXPECT_FALSE(d->process());
  EXPECT_TRUE(p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(p->stopped_by_shell());

  EXPECT_TRUE(d->picture(shared(png), ask).error.empty());
  EXPECT_EQ(d->started(), 2);
  const std::shared_ptr<ca::SandboxProcess> q = d->process();
  ASSERT_TRUE(q);
  ASSERT_TRUE(q->send(se::make_dict(
      {{"k", se::value_t(std::string("open"))}, {"root", se::value_t(std::string("apps.x"))}})));
  ASSERT_TRUE(q->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_FALSE(q->stopped_by_shell()) << q->reason();
  const auto said = [&q] {
    for (const std::string &line : q->log())
      if (contains(line, "a decode-only process takes no open"))
        return true;
    return false;
  };
  for (int i = 0; i < 100 && !said(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_TRUE(said()) << q->reason();

  EXPECT_TRUE(d->picture(shared(png), ask).error.empty());
  EXPECT_EQ(d->started(), 3);
  EXPECT_EQ(d->stats().pictures, 3u);
}

namespace {

std::string kind_of(const se::value_t &m) {
  if (const auto *d = std::get_if<se::dict_ptr>(&m.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == "k")
        if (const auto *s = std::get_if<std::string>(&v.v))
          return *s;
  return std::string();
}

se::value_t raster_msg(std::vector<std::pair<std::string, se::value_t>> fields) {
  return se::make_dict(std::move(fields));
}

// A program's document in a sandbox process, with the raster verbs as its own (keeping nothing in
// state), its sender, and the shell's relays it sends to, on another app.
struct RasterPair {
  const std::string sub = "ui.shell.includes.boxed";
  cvc::app there, here;
  se::document_scope doc;
  se::intrinsics_context ictx;
  se::environment_ptr env = se::builtins::make_default_environment();
  std::unique_ptr<se::evaluator> ev;
  std::vector<se::value_t> sent;
  std::unique_ptr<ca::SandboxRasterSender> sender;
  ca::SandboxRasterRelays relays{here, sub};
  RasterPair() {
    ictx.root_path = sub;
    ictx.document = &doc;
    ca::bind_raster_intrinsics(there, env, ictx, false);
    ev = std::make_unique<se::evaluator>(env);
    sender = std::make_unique<ca::SandboxRasterSender>(doc, [this](const se::value_t &m) {
      sent.push_back(m);
      return true;
    });
  }
  ~RasterPair() {
    sender.reset();
    doc.clear();
  }
  std::string run(const std::string &code) {
    const se::value_t v = ev->evaluate_script(code, env);
    const auto *t = std::get_if<std::string>(&v.v);
    return t ? *t : std::string();
  }
  // What the sender sent, taken by the shell; the batch's end answered. The kinds, in order.
  std::vector<std::string> deliver() {
    std::vector<std::string> kinds;
    for (const se::value_t &m : sent) {
      kinds.push_back(kind_of(m));
      std::string why;
      EXPECT_TRUE(relays.take(kinds.back(), m, why)) << why;
    }
    sent.clear();
    if (!kinds.empty() && kinds.back() == "raster-end")
      sender->on_ack();
    return kinds;
  }
};

} // namespace

// SH17d-5 its process's side: each batch says which rasters opened and closed and holds their
// frames, the next waits for the shell's answer, and a raster whose frames went missing (more were
// published than its ring of 8 holds) sends a key frame of its pixels. The shell's relay at the
// same token draws what it painted, and goes when it closes.
TEST(Rasters, ItsProcessSendsBatchesAndTheShellDrawsThem) {
  RasterPair t;
  const std::string token = t.sub + ".streams.board";
  EXPECT_EQ(t.run("(begin (set r (raster-open (dict \"id\" \"board\" \"w\" 64 \"h\" 32)))"
                  " (raster-fill r (list 0 0 64 32) (list 255 0 0 255)) (raster-publish r)"
                  " (get-attr r \"token\"))"),
            token)
      << "the token it has in process";
  t.sender->send();
  // It published before the sender saw it: that frame goes as a key frame of its pixels.
  EXPECT_EQ(t.deliver(), (std::vector<std::string>{"raster", "raster-frame", "raster-end"}));
  EXPECT_EQ(t.sender->stats().keys, 1u);
  EXPECT_EQ(t.relays.count(), 1u);
  EXPECT_EQ(t.relays.bytes(), 64u * 32 * 4);
  cvc::ariadne::stream::stream_channel *ch =
      cvc::ariadne::stream::stream_registry::for_app(t.here).lookup(token);
  ASSERT_NE(ch, nullptr) << "at the token it has there";
  std::shared_ptr<cvc::ariadne::stream::subscription> sub =
      ch->subscribe(cvc::ariadne::stream::deliver_mode::ring, 8);
  ASSERT_NE(sub, nullptr);
  t.relays.poll(); // the picture as it is, for the new subscriber
  cvc::ariadne::stream::raster_canvas c;
  const auto drain = [&] {
    cvc::ariadne::stream::frame_ptr f;
    while (sub->try_pop(f)) {
      cvc::ariadne::stream::raster_frame_view v;
      ASSERT_TRUE(cvc::ariadne::stream::decode_raster_frame(f->data, f->size, v));
      c.apply(v);
    }
  };
  drain();
  ASSERT_EQ(c.image().width(), 64);
  EXPECT_EQ(c.image().data()[0], 255);
  EXPECT_EQ(c.image().data()[2], 0);

  // One batch at a time: what it publishes before the shell answers waits.
  t.run("(begin (raster-fill r (list 0 0 4 4) (list 0 0 255 255)) (raster-publish r))");
  t.sender->send();
  EXPECT_EQ(t.deliver(), (std::vector<std::string>{"raster-frame", "raster-end"}));
  t.run("(begin (raster-fill r (list 4 0 4 4) (list 0 255 0 255)) (raster-publish r))");
  t.sender->send();
  ASSERT_EQ(t.sent.size(), 2u);
  t.run("(begin (raster-fill r (list 8 0 4 4) (list 0 255 0 255)) (raster-publish r))");
  t.sender->send();
  EXPECT_EQ(t.sent.size(), 2u) << "the last batch waits for its answer";
  EXPECT_EQ(t.deliver(), (std::vector<std::string>{"raster-frame", "raster-end"}));
  t.sender->send();
  EXPECT_EQ(t.deliver(), (std::vector<std::string>{"raster-frame", "raster-end"}));
  drain();
  EXPECT_EQ(c.image().data()[(0 * 64 + 9) * 4 + 1], 255) << "every frame reached it";

  // More than its ring holds: a key frame of its pixels instead.
  const std::uint64_t keys = t.sender->stats().keys;
  t.run("(begin (set i 0) (while (< i 20) (raster-fill r (list i 10 1 1) (list 9 9 9 255))"
        " (raster-publish r) (set i (+ i 1))))");
  t.sender->send();
  EXPECT_EQ(t.deliver(), (std::vector<std::string>{"raster-frame", "raster-end"}));
  EXPECT_EQ(t.sender->stats().keys, keys + 1);
  drain();
  EXPECT_EQ(c.image().data()[(10 * 64 + 19) * 4], 9) << "the key frame carries the last paint";

  // A frame larger than a pipe frame's part goes in parts.
  EXPECT_EQ(t.run("(begin (set b (raster-open (dict \"id\" \"big\" \"w\" 1024 \"h\" 600)))"
                  " (raster-fill b (list 0 0 1024 600) (list 1 2 3 255)) (raster-publish b) \"\")"),
            "");
  t.sender->send();
  std::size_t parts = 0;
  for (const se::value_t &m : t.sent)
    parts += kind_of(m) == "raster-frame" ? 1 : 0;
  EXPECT_EQ(parts, 3u) << "1024 x 600 x 4 bytes in 1 MiB parts";
  t.deliver();
  EXPECT_EQ(t.relays.count(), 2u);
  EXPECT_EQ(t.relays.stats().refused, 0u) << t.relays.stats().last_refusal;

  // Closed there, gone here.
  t.run("(raster-close r)");
  t.sender->send();
  EXPECT_EQ(t.deliver(), (std::vector<std::string>{"raster-closed", "raster-end"}));
  EXPECT_EQ(t.relays.count(), 1u);
  EXPECT_EQ(cvc::ariadne::stream::stream_registry::for_app(t.here).lookup(token), nullptr);
  // Nothing of them in state on either side: the replica would carry it.
  const std::vector<std::string> roots = cvc::state::instance(t.there).childNames();
  EXPECT_EQ(std::count(roots.begin(), roots.end(), "ui"), 0);
  // ... and a mirror is refused there.
  EXPECT_TRUE(contains(t.run("(get-attr (raster-open (dict \"id\" \"m\" \"w\" 4 \"h\" 4"
                             " \"mirror\" \"out\")) \"error\")"),
                       "keeps no mirror"));
}

// SH17d-5 the shell checks what a process sends of its rasters as if it came from the network:
// a token under its application, a size within the picture caps, how many, the memory left, and
// each frame's parts. A refused message drops that raster or frame alone.
TEST(Rasters, TheShellRefusesWhatIsNoRasterOfItsApplication) {
  cvc::app app;
  const std::string sub = "ui.shell.includes.boxed";
  ca::SandboxRasterRelays relays(app, sub);
  const auto open = [&](const std::string &token, std::int64_t w, std::int64_t h) {
    std::string why;
    relays.take("raster",
                raster_msg({{"k", se::value_t("raster")},
                            {"token", se::value_t(token)},
                            {"w", se::value_t(w)},
                            {"h", se::value_t(h)}}),
                why);
    return why;
  };
  EXPECT_TRUE(contains(open("ui.shell.streams.x", 4, 4), "not under its application"));
  EXPECT_TRUE(contains(open(sub + ".x", 4, 4), "is no stream's"));
  EXPECT_TRUE(contains(open(sub + ".streams.x", 9000, 4), "at most 8192 a side"));
  EXPECT_TRUE(contains(open(sub + ".streams.x", 8192, 8192), "pixels"));
  EXPECT_TRUE(contains(open(sub + ".streams.x", 0, 4), "at most"));
  relays.set_room(1000);
  EXPECT_TRUE(contains(open(sub + ".streams.x", 64, 64), "memory cap"));
  relays.set_room(~std::uint64_t{0});
  EXPECT_EQ(relays.count(), 0u);
  EXPECT_EQ(open(sub + ".includes.inner.streams.x", 4, 4), "") << "a mount inside it";
  EXPECT_TRUE(contains(open(sub + ".includes.inner.streams.x", 4, 4), "open already"));
  for (std::size_t i = 1; i < ca::kSandboxRastersMax; ++i)
    EXPECT_EQ(open(sub + ".streams.r" + std::to_string(i), 2, 2), "");
  EXPECT_TRUE(contains(open(sub + ".streams.one_more", 2, 2), "rasters at once"));
  EXPECT_EQ(relays.count(), ca::kSandboxRastersMax);

  const auto frame = [&](const std::string &token, std::string bytes, bool more) {
    std::string why;
    relays.take("raster-frame",
                raster_msg({{"k", se::value_t("raster-frame")},
                            {"token", se::value_t(token)},
                            {"bytes", se::value_t(se::bytes_value{std::move(bytes)})},
                            {"more", se::value_t(more)}}),
                why);
    return why;
  };
  const std::string token = sub + ".streams.r1";
  EXPECT_TRUE(contains(frame(sub + ".streams.none", "x", false), "no open raster"));
  EXPECT_TRUE(contains(frame(token, "not a frame", false), "not a raster frame"));
  EXPECT_TRUE(contains(frame(token, std::string(ca::kSandboxRasterPart + 1, 'x'), true),
                       "larger than a frame of it"));
  EXPECT_EQ(frame(token, std::string(40, 'x'), true), "");
  EXPECT_TRUE(contains(frame(token, std::string(1100, 'x'), true), "larger than a frame of it"))
      << "a 2 x 2 raster's frame is smaller than its parts";
  const std::vector<std::uint8_t> px(2 * 2 * 4, 7);
  const std::vector<std::uint8_t> good =
      cvc::ariadne::stream::encode_raster_frame(px.data(), 2, 2, 1, true, {});
  EXPECT_EQ(frame(token, std::string(good.begin(), good.end()), false), "")
      << "after a refused one, the next frame is taken";
  EXPECT_EQ(relays.stats().frames, 1u);
  std::string why;
  EXPECT_TRUE(relays.take(
      "raster-closed",
      raster_msg({{"k", se::value_t("raster-closed")}, {"token", se::value_t(token)}}), why));
  EXPECT_EQ(relays.count(), ca::kSandboxRastersMax - 1);
  EXPECT_FALSE(relays.take("raster-what", raster_msg({}), why));
}

// ── SH17d-6: a mounted scene's sources, parsed in its process ──

namespace {

// A node whose source: is `uri` (a file in `dir`), whose files the process of scope `process`
// parses ("": here).
ca::SceneNode node_naming(const fs::path &dir, const std::string &uri, const std::string &process) {
  ca::SceneNode n;
  n.id = "n";
  n.source_file = uri;
  n.base_dir = dir.generic_string();
  n.process = process;
  return n;
}

} // namespace

// A node's mesh, volume and texture, parsed in its process, come back as they are read here: the
// same points and triangles, the same voxels, the same pixels. What the shell holds of them counts
// for the mount, by node and key.
TEST_F(Readers, AScenesSourcesAreParsedThereAsTheyAreReadHere) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  std::ofstream(dir / "m.off", std::ios::binary) << "OFF\n4 2 0\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
                                                    "3 0 1 2\n3 1 3 2\n";
  cvc::volume vol(here, cvc::dimension(3, 4, 5), cvc::Float, cvc::bounding_box(0, 0, 0, 2, 3, 4));
  for (int k = 0; k < 5; ++k)
    for (int j = 0; j < 4; ++j)
      for (int i = 0; i < 3; ++i)
        vol(i, j, k, i + 10.0 * j + 100.0 * k);
  vol.write((dir / "v.rawiv").generic_string());
  std::ofstream(dir / "t.png", std::ios::binary) << png_of(5, 3);
  const std::string base = dir.generic_string();

  const ca::SceneNode h = node_naming(dir, "m.off", ""), t = node_naming(dir, "m.off", "m");
  const ca::ResolvedFile mf = ca::resolve_node_file(here, "m.off", base);
  ASSERT_TRUE(mf.ok) << mf.error;
  const cvc::geometry gh = ca::read_scene_source_mesh(here, h, "source", "m.off", mf);
  const cvc::geometry gt = ca::read_scene_source_mesh(shell, t, "source", "m.off", mf);
  ASSERT_EQ(gh.const_points().size(), 4u);
  EXPECT_EQ(gt.const_points(), gh.const_points());
  EXPECT_EQ(gt.const_tris(), gh.const_tris());

  const ca::ResolvedFile vf = ca::resolve_node_file(here, "v.rawiv", base);
  const cvc::volume vh = ca::read_scene_source_volume(here, h, "source", "v.rawiv", vf);
  const cvc::volume vt = ca::read_scene_source_volume(shell, t, "source", "v.rawiv", vf);
  ASSERT_EQ(vt.XDim(), vh.XDim());
  ASSERT_EQ(vt.YDim(), vh.YDim());
  ASSERT_EQ(vt.ZDim(), vh.ZDim());
  for (int k = 0; k < 5; ++k)
    for (int j = 0; j < 4; ++j)
      for (int i = 0; i < 3; ++i)
        EXPECT_EQ(vt(i, j, k), vh(i, j, k)) << i << "," << j << "," << k;

  const ca::ResolvedFile tf = ca::resolve_node_file(here, "t.png", base);
  const cvc::image ph = ca::read_scene_source_picture(here, h, "texture", "t.png", tf);
  const cvc::image pt = ca::read_scene_source_picture(shell, t, "texture", "t.png", tf);
  EXPECT_TRUE(same_pixels(pt, ph)) << pt.width() << "x" << pt.height();

  EXPECT_EQ(route->stats().decoded, 3u);
  EXPECT_EQ(route->stats().pictures, 1u);
  EXPECT_EQ(route->stats().failed, 0u);
  EXPECT_GE(route->held_bytes(), 5u * 3u * 4u) << "the texture, the mesh and the volume";
}

// A node of a scope with no route, or whose route's process has gone, is never read here instead:
// it fails saying so, naming the node.
TEST_F(Readers, ANodeWhoseProcessIsNotRunningIsNotReadHere) {
  std::ofstream(dir / "m.off", std::ios::binary) << "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
  const ca::SceneNode n = node_naming(dir, "m.off", "s");
  cvc::geometry g;
  std::shared_ptr<const cvc::height_field> field;
  std::vector<std::string> w;
  EXPECT_FALSE(ca::read_scene_node_geometry(shell, n, g, field, &w));
  EXPECT_EQ(w, std::vector<std::string>{"ari: scene node 'n': its sandbox process is not running"});

  ca::set_scene_source_route(shell, "s", ca::SandboxDecodeRoute::scene_route_of(route));
  w.clear();
  ASSERT_TRUE(ca::read_scene_node_geometry(shell, n, g, field, &w)) << ::testing::PrintToString(w);
  EXPECT_EQ(g.const_points().size(), 3u);
  EXPECT_EQ(route->stats().decoded, 1u);

  route.reset(); // the mount's route goes with its slot
  w.clear();
  EXPECT_FALSE(ca::read_scene_node_geometry(shell, n, g, field, &w));
  EXPECT_EQ(w, std::vector<std::string>{"ari: scene node 'n': its sandbox process is not running"});
  ca::set_scene_source_route(shell, "s", {});
  w.clear();
  EXPECT_FALSE(ca::read_scene_node_geometry(shell, n, g, field, &w));
  EXPECT_EQ(w, std::vector<std::string>{"ari: scene node 'n': its sandbox process is not running"});
}

// What the shell refuses of a scene source, by name: the reader's own error (in its words, as the
// data decoder says them), a buffer past what the mount may still take, a file that is no model
// read as one, and a heightfield file another generator than dem would read here.
TEST_F(Readers, WhatTheShellRefusesOfASceneSourceIsRefusedByName) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  const std::string base = dir.generic_string();
  const auto words = [&](auto &&read) {
    try {
      read();
      return std::string();
    } catch (const std::exception &e) {
      return std::string(e.what());
    }
  };

  std::ofstream(dir / "bad.off", std::ios::binary) << "OFF\nnot a mesh";
  const ca::SceneNode bad = node_naming(dir, "bad.off", "m");
  const ca::ResolvedFile bf = ca::resolve_node_file(shell, "bad.off", base);
  const std::string own = at_home(spec_as("mesh"), one("bad.off", "OFF\nnot a mesh"));
  ASSERT_FALSE(own.empty());
  EXPECT_EQ(words([&] { ca::read_scene_source_mesh(shell, bad, "source", "bad.off", bf); }), own);

  cvc::volume vol(here, cvc::dimension(32, 32, 32), cvc::Float);
  vol.write((dir / "big.rawiv").generic_string());
  const ca::SceneNode big = node_naming(dir, "big.rawiv", "m");
  const ca::ResolvedFile vf = ca::resolve_node_file(shell, "big.rawiv", base);
  route->set_room(64 << 10);
  const std::string why =
      words([&] { ca::read_scene_source_volume(shell, big, "source", "big.rawiv", vf); });
  EXPECT_EQ(why.rfind("a buffer of ", 0), 0u) << why;
  EXPECT_TRUE(contains(why, "bytes that may be taken")) << why;
  route->set_room(~std::uint64_t{0});
  EXPECT_EQ(words([&] { ca::read_scene_source_volume(shell, big, "source", "big.rawiv", vf); }),
            "");

  std::vector<std::string> w;
  cvc::model model;
  EXPECT_FALSE(ca::read_scene_node_model(shell, big, model, &w));
  EXPECT_EQ(w, std::vector<std::string>{"ari: scene node 'n': 'big.rawiv' is not a model a sandbox "
                                        "process reads"});
  ca::SceneNode dem = node_naming(dir, "", "m");
  dem.has_heightfield = true;
  dem.heightfield.generator = "fbm";
  dem.heightfield.file = "dem.npy";
  cvc::geometry g;
  std::shared_ptr<const cvc::height_field> field;
  w.clear();
  const std::uint64_t asked = route->stats().asked;
  EXPECT_FALSE(ca::read_scene_node_geometry(shell, dem, g, field, &w));
  EXPECT_EQ(w, std::vector<std::string>{"ari: scene node 'n': heightfield: its 'fbm' generator's "
                                        "file is not read in its sandbox process (only the dem "
                                        "generator's .npy is)"});
  EXPECT_EQ(route->stats().asked, asked) << "nothing asked of it";
}

// A built-in mesh (stanford.bunny) has no file: a node in a process makes it here, asking nothing,
// even with no route at all.
TEST(AriSceneSources, ABuiltInMeshIsMadeHereNotAsked) {
  cvc::app app;
  ca::SceneNode n;
  n.id = "bunny";
  n.process = "ui.none";
  const ca::ResolvedFile f = ca::resolve_node_file(app, "stanford.bunny", "", false);
  ASSERT_TRUE(f.ok) << f.error;
  const cvc::geometry g = ca::read_scene_source_mesh(app, n, "source", "stanford.bunny", f);
  EXPECT_GT(g.const_points().size(), 1000u);
  n.source_file = "ari_none.off"; // a file of its own still goes to its process, which is not there
  const ca::ResolvedFile off = ca::resolve_node_file(app, "ari_none.off", "", false);
  EXPECT_THROW(ca::read_scene_source_mesh(app, n, "source", "ari_none.off", off),
               std::runtime_error);
}

// AppRuntime stamps a mount's scene with its process before it is realized: every node, each one's
// children, and the document's assets.
TEST(AriSceneSources, StampingAScenesProcessReachesEveryNode) {
  ca::Scene s;
  s.nodes.resize(2);
  s.nodes[0].children.resize(1);
  s.nodes[0].children[0].children.resize(2);
  s.assets.resize(1);
  s.assets[0].source.children.resize(1);
  ca::stamp_scene_process(s, "ui.shell.includes.x");
  std::vector<const ca::SceneNode *> all{&s.nodes[0],
                                         &s.nodes[1],
                                         &s.nodes[0].children[0],
                                         &s.nodes[0].children[0].children[0],
                                         &s.nodes[0].children[0].children[1],
                                         &s.assets[0].source,
                                         &s.assets[0].source.children[0]};
  for (const ca::SceneNode *n : all)
    EXPECT_EQ(n->process, "ui.shell.includes.x");
}

// ── SH17d-6b: procedural nodes' parameter caps, for an application in a process of its own ──

namespace {

// A node of `type` with props `yaml` (a flow map's entries), in the process of scope "p" or none.
ca::SceneNode procedural(const std::string &id, const std::string &type,
                         std::vector<std::pair<std::string, std::string>> props,
                         bool in_process = true) {
  ca::SceneNode n;
  n.id = id;
  n.type = type;
  n.props.kind = ca::Value::Kind::Map;
  for (auto &[k, v] : props) {
    ca::Value x;
    x.kind = ca::Value::Kind::Scalar;
    x.scalar = v;
    n.props.entries.emplace_back(k, std::move(x));
  }
  if (in_process)
    n.process = "p";
  return n;
}

const std::string kWhere = " for an application in a process of its own";

} // namespace

// A parameter past its cap refuses the node by name, as the document wrote it; at its cap, or in
// the shell's process, it is built.
TEST(AriSceneCaps, AParameterPastItsCapRefusesTheNodeByName) {
  EXPECT_EQ(ca::scene_cap_refusal(procedural("f", "forest_trees", {{"count", "501"}})),
            "its count 501 is past its cap of 500 trees" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("f", "forest_trees", {{"count", "500"}})), "");
  EXPECT_EQ(ca::scene_cap_refusal(procedural("f", "forest_trees", {{"count", "1e6"}}, false)), "")
      << "in the shell's process, no cap";
  EXPECT_EQ(ca::scene_cap_refusal(procedural("f", "forest_trees", {{"levels", "9"}})),
            "its levels 9 is past its cap of 5 levels" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("c", "cloud_sky", {{"layers", "33"}})),
            "its layers 33 is past its cap of 32 layers" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("s", "nav_swarm", {{"agents", "5001"}})),
            "its agents 5001 is past its cap of 5000 agents" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("s", "nav_swarm", {{"grid", "4096"}})),
            "its grid 4096 is past its cap of 256 cells a side" + kWhere)
      << "as written, not as the swarm clamps it";
  EXPECT_EQ(ca::scene_cap_refusal(procedural("w", "generated_world", {{"tree_gen", "8"}})),
            "its tree_gen 8 is past its cap of 7 generations" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("w", "generated_world", {{"preset", "forest"}})), "")
      << "a preset's own counts are within the caps";
  EXPECT_EQ(ca::scene_cap_refusal(procedural("e", "entity_layer", {{"promote", "1000"}})),
            "its promote 1000 is past its cap of 256 entities" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("r", "ribbon", {{"capacity", "2e6"}})),
            "its capacity 2000000 is past its cap of 1000000 points" + kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural("f", "forest_trees", {{"count", "lots"}})), "")
      << "not a number: its realizer reads it, at its cap";

  ca::SceneNode deep = procedural("r", "ribbon", {});
  ca::Value depth, source;
  depth.kind = ca::Value::Kind::Scalar;
  depth.scalar = "65";
  source.kind = ca::Value::Kind::Map;
  source.entries.emplace_back("depth", depth);
  deep.props.entries.emplace_back("source", source);
  EXPECT_EQ(ca::scene_cap_refusal(deep),
            "its source.depth 65 is past its cap of 64 frames" + kWhere);

  ca::SceneNode sdf = procedural("v", "volren", {});
  sdf.source_sdf_mesh = "m.off";
  sdf.sdf_dim = 512;
  EXPECT_EQ(ca::scene_cap_refusal(sdf),
            "its sdf.dim 512 is past its cap of 256 voxels a side" + kWhere);
  sdf.source_sdf_mesh.clear();
  EXPECT_EQ(ca::scene_cap_refusal(sdf), "") << "no SDF, no grid";

  // A private belief keeps a grid per agent.
  EXPECT_EQ(ca::scene_cap_refusal(procedural(
                "s", "nav_swarm", {{"agents", "2000"}, {"grid", "120"}, {"belief", "private"}})),
            "its private belief (2000 agents on a 120 grid, 28800000 cells) is past its cap of "
            "16777216 cells" +
                kWhere);
  EXPECT_EQ(ca::scene_cap_refusal(procedural(
                "s", "nav_swarm", {{"agents", "2000"}, {"grid", "120"}, {"belief", "grouped"}})),
            "");
}

// A live key is read at its cap: the cap is the lesser of the node's and its realizer's own.
TEST(AriSceneCaps, ALiveKeyIsHeldAtItsCap) {
  EXPECT_EQ(ca::scene_cap(procedural("f", "forest_trees", {}), "count", 1e9), 500);
  EXPECT_EQ(ca::scene_cap(procedural("f", "forest_trees", {}), "count", 100), 100);
  EXPECT_EQ(ca::scene_cap(procedural("f", "forest_trees", {}, false), "count", 1e9), 1e9);
  EXPECT_EQ(ca::scene_cap(procedural("f", "forest_trees", {}), "seed", 7), 7) << "no cap on it";

  // A generated world's counts, as its keys hold them.
  cvc::app app;
  const ca::SceneNode n = procedural("w", "generated_world", {});
  const cvc::world::generated_world_params base = ca::generated_world_params_from(n);
  const ca::GeneratedWorldKeys k = ca::generated_world_keys(app, n, "doc", base, 0);
  cvc::state &tree = cvc::state::instance(app);
  tree(k.trees).value("99999");
  tree(k.tree_gen).value("40");
  tree(k.rocks).value("12");
  const cvc::world::generated_world_params p = ca::read_generated_world_params(app, k, base);
  EXPECT_EQ(p.trees, 5000);
  EXPECT_EQ(p.tree_gen, 7);
  EXPECT_EQ(p.rocks, 12) << "within its cap, as written";
}

// Before a mount's scene is realized, each node past a cap goes, with its children, and says so;
// the rest stay. Past 1024 bodies, each one more goes too.
TEST(AriSceneCaps, AScenesNodesPastTheirCapsAreNotBuilt) {
  ca::Scene s;
  s.nodes.push_back(procedural("ok", "forest_trees", {{"count", "80"}}));
  s.nodes.push_back(procedural("big", "forest_trees", {{"count", "9000"}}));
  s.nodes.back().children.push_back(procedural("under", "group", {}));
  s.nodes.push_back(procedural("group", "group", {}));
  s.nodes.back().children.push_back(procedural("inner", "cloud_sky", {{"variants", "50"}}));
  s.nodes.back().children.push_back(procedural("kept", "cloud_sky", {{"variants", "8"}}));
  std::vector<std::string> w;
  ca::refuse_scene_past_caps(s, &w);
  ASSERT_EQ(s.nodes.size(), 2u);
  EXPECT_EQ(s.nodes[0].id, "ok");
  EXPECT_EQ(s.nodes[1].id, "group");
  ASSERT_EQ(s.nodes[1].children.size(), 1u);
  EXPECT_EQ(s.nodes[1].children[0].id, "kept");
  EXPECT_EQ(w,
            (std::vector<std::string>{
                "ari: scene node 'big' (forest_trees): its count 9000 is past its cap of 500 "
                "trees" +
                    kWhere + "; it is not built",
                "ari: scene node 'inner' (cloud_sky): its variants 50 is past its cap of 8 cloud "
                "maps" +
                    kWhere + "; it is not built"}));

  ca::Scene bodies;
  for (int i = 0; i < 1030; ++i) {
    bodies.nodes.push_back(procedural("b" + std::to_string(i), "geometry", {}));
    bodies.nodes.back().body.present = true;
  }
  bodies.nodes.push_back(procedural("plain", "geometry", {}));
  w.clear();
  ca::refuse_scene_past_caps(bodies, &w);
  EXPECT_EQ(bodies.nodes.size(), 1025u);
  EXPECT_EQ(bodies.nodes.back().id, "plain");
  ASSERT_EQ(w.size(), 6u);
  EXPECT_EQ(w[0], "ari: scene node 'b1024' (geometry): its body: is past the 1024 bodies one scene "
                  "may have" +
                      kWhere + "; it is not built");

  for (auto &n : bodies.nodes) // in the shell's process: none of this
    n.process.clear();
  bodies.nodes.push_back(procedural("big", "forest_trees", {{"count", "9000"}}, false));
  w.clear();
  ca::refuse_scene_past_caps(bodies, &w);
  EXPECT_EQ(bodies.nodes.size(), 1026u);
  EXPECT_TRUE(w.empty());
}

// ── SH17d-6c: a molecule's surface, made in its process ──

namespace {

// A small molecule as PDB ATOM records: three carbons, an oxygen and a hydrogen.
std::string small_pdb() {
  struct A {
    const char *name, *element;
    double x, y, z;
  };
  const A atoms[] = {{"C1", "C", 0.0, 0.0, 0.0},
                     {"C2", "C", 1.5, 0.0, 0.0},
                     {"C3", "C", 2.2, 1.3, 0.0},
                     {"O1", "O", 3.4, 1.3, 0.4},
                     {"H1", "H", -0.6, -0.9, 0.0}};
  std::string out;
  int serial = 0;
  for (const A &a : atoms) {
    char line[96];
    std::snprintf(line, sizeof line,
                  "ATOM  %5d %-4s LIG A   1    %8.3f%8.3f%8.3f  1.00  0.00          %2s\n",
                  ++serial, a.name, a.x, a.y, a.z, a.element);
    out += line;
  }
  return out + "END\n";
}

} // namespace

// A molecule surface's params cross as JSON and come back as they were; a key not given keeps its
// default; what is not such an object, or a resolution that is not positive, is refused.
TEST(AriMoleculeSurface, ItsParamsCrossAsJson) {
  ca::MoleculeSurfaceParams p;
  p.blobbiness = -1.25;
  p.resolution = 0.75;
  p.isovalue = 0.5;
  p.hydrogens = true;
  const ca::MoleculeSurfaceParams q =
      ca::molecule_surface_params_from_json(ca::molecule_surface_params_json(p));
  EXPECT_EQ(q.blobbiness, p.blobbiness);
  EXPECT_EQ(q.resolution, p.resolution);
  EXPECT_EQ(q.isovalue, p.isovalue);
  EXPECT_TRUE(q.hydrogens);
  const ca::MoleculeSurfaceParams d = ca::molecule_surface_params_from_json("");
  EXPECT_EQ(d.blobbiness, -2.3442);
  EXPECT_EQ(d.resolution, 1.0);
  EXPECT_FALSE(d.hydrogens);
  for (const char *bad : {"not json", "{\"resolution\": 0}", "{\"resolution\": -1}",
                          "{\"isovalue\": \"high\"}", "{\"hydrogens\": \"some\"}"})
    EXPECT_THROW(ca::molecule_surface_params_from_json(bad), std::runtime_error) << bad;

  cvc::app app;
  try {
    ca::molecule_surface_from_bytes(app, "m.mol2", small_pdb(), p);
    ADD_FAILURE() << "a .mol2 was read";
  } catch (const std::runtime_error &e) {
    EXPECT_TRUE(contains(e.what(), "is not a molecule file a sandbox process reads")) << e.what();
  }
}

// A decode's params, which a molecule's surface is made with, are a string of at most 4096 bytes:
// anything else is a malformed decode. A shell before SH17d-6c sends none.
TEST(AriMoleculeSurface, ADecodesParamsAreAStringOfAtMostTheirCap) {
  std::vector<se::value_t> sent;
  std::mutex mu;
  ca::SandboxReaders readers(
      [&](const se::value_t &m) {
        std::lock_guard<std::mutex> l(mu);
        sent.push_back(m);
        return true;
      },
      [](const std::string &, std::vector<unsigned char> &) { return false; });
  int job = 0;
  const auto decode = [&](std::optional<se::value_t> params) {
    std::vector<std::pair<std::string, se::value_t>> f = {
        {"k", se::value_t(std::string("decode"))},
        {"job", se::value_t(std::to_string(++job))},
        {"id", se::value_t(std::int64_t{job})},
        {"as", se::value_t(std::string("molecule_surface"))},
        {"uri", se::value_t(std::string("m.pdb"))},
        {"sandbox", se::value_t(std::string())},
        {"files", se::make_list({})}};
    if (params)
      f.emplace_back("params", *params);
    std::string why;
    const bool ok = readers.on_control("decode", se::make_dict(std::move(f)), why);
    return ok ? std::string() : why;
  };
  EXPECT_EQ(decode(se::value_t(std::int64_t{7})), "a malformed decode");
  EXPECT_EQ(decode(se::value_t(std::string(ca::kSandboxDecodeParams + 1, ' '))),
            "a malformed decode");
  EXPECT_EQ(decode(se::value_t(std::string("{}"))), "");
  EXPECT_EQ(decode(std::nullopt), "") << "none: a shell before SH17d-6c";
}

// A molecule's surface, made in its process from the file the shell fetched, is the one made here:
// the same points and triangles, with its hydrogens or without; the reader's own words come back
// when the surface is empty.
TEST_F(Readers, AMoleculesSurfaceIsMadeThereAsItIsMadeHere) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  std::ofstream(dir / "mol.pdb", std::ios::binary) << small_pdb();
  const ca::ResolvedFile f = ca::resolve_node_file(here, "mol.pdb", dir.generic_string());
  ASSERT_TRUE(f.ok) << f.error;
  ca::SceneSourceOrigin h, t;
  h.node = t.node = "n";
  t.process = "m";
  ca::MoleculeSurfaceParams p;
  p.resolution = 0.5;
  const cvc::geometry gh = ca::read_scene_source_molecule(here, h, "source", "mol.pdb", f, p);
  const cvc::geometry gt = ca::read_scene_source_molecule(shell, t, "source", "mol.pdb", f, p);
  ASSERT_GT(gh.const_tris().size(), 0u);
  EXPECT_EQ(gt.const_points(), gh.const_points());
  EXPECT_EQ(gt.const_tris(), gh.const_tris());

  p.hydrogens = true;
  const cvc::geometry hh = ca::read_scene_source_molecule(here, h, "source", "mol.pdb", f, p);
  const cvc::geometry ht = ca::read_scene_source_molecule(shell, t, "source", "mol.pdb", f, p);
  EXPECT_NE(hh.const_points().size(), gh.const_points().size()) << "its hydrogen, kept";
  EXPECT_EQ(ht.const_points(), hh.const_points());
  EXPECT_EQ(ht.const_tris(), hh.const_tris());

  p.isovalue = 1e6;
  const auto words = [&](cvc::app &a, const ca::SceneSourceOrigin &o) {
    try {
      ca::read_scene_source_molecule(a, o, "source", "mol.pdb", f, p);
      return std::string();
    } catch (const std::exception &e) {
      return std::string(e.what());
    }
  };
  const std::string own = words(here, h);
  EXPECT_TRUE(contains(own, "is empty: its density peaks at")) << own;
  EXPECT_EQ(words(shell, t), own);
  EXPECT_EQ(route->stats().decoded, 2u);
  EXPECT_EQ(route->stats().failed, 1u);
}

// ---- SH17d-6d a model's clips and a heightfield's DEM ----

namespace {

// A DEM of rows x cols samples, no two neighbours alike, written to `path`.
std::vector<float> write_dem(const fs::path &path, int rows, int cols) {
  std::vector<float> h(static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols));
  for (std::size_t i = 0; i < h.size(); ++i)
    h[i] = static_cast<float>((i * 7) % 11) * 1.5f - 3.0f;
  cvc::world::write_npy(path.generic_string(), h, rows, cols);
  return h;
}

// A heightfield node over the dem generator's ground from `file`, read by `process` ("": here).
ca::SceneNode dem_node(const fs::path &dir, const std::string &file, const std::string &process) {
  ca::SceneNode n = node_naming(dir, "", process);
  n.has_heightfield = true;
  n.heightfield.size = 200.0f;
  n.heightfield.resolution = 9;
  n.heightfield.generator = "dem";
  n.heightfield.file = file;
  return n;
}

// Whether a and b pose alike: the same points and normals through each clip (and none) at times
// across its length.
void expect_same_poses(const cvc::model &a, const cvc::model &b) {
  for (int c = -1; c < static_cast<int>(a.clips.size()); ++c)
    for (int k = 0; k <= 4; ++k) {
      const double t = c < 0 ? 0.0 : a.clips[static_cast<std::size_t>(c)].duration * k / 4.0;
      cvc::geometry::points_t pa, pb;
      cvc::geometry::normals_t na, nb;
      a.posed(c, t, pa, na);
      b.posed(c, t, pb, nb);
      ASSERT_FALSE(pa.empty());
      EXPECT_EQ(pa, pb) << "clip " << c << " at " << t;
      EXPECT_EQ(na, nb) << "clip " << c << " at " << t;
    }
}

} // namespace

// A node's model, read in its process for its clips, poses as the one read here: the same clips,
// skin and morph targets, so the same points at every time. What the shell holds of it counts.
TEST_F(Readers, AModelsClipsAreReadThereAsTheyAreReadHere) {
  if (!cvc::can_read_model_from_memory(".gltf"))
    GTEST_SKIP() << "no glTF reader in this build";
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  const std::pair<std::string, std::string> files[] = {{"act.gltf", cvc_test::clip_gltf()},
                                                       {"skin.gltf", cvc_test::skin_gltf()}};
  for (const auto &[name, text] : files) {
    std::ofstream(dir / name, std::ios::binary) << text;
    cvc::model mh, mt;
    std::vector<std::string> w;
    ASSERT_TRUE(ca::read_scene_node_model(here, node_naming(dir, name, ""), mh, &w))
        << ::testing::PrintToString(w);
    ASSERT_TRUE(ca::read_scene_node_model(shell, node_naming(dir, name, "m"), mt, &w))
        << ::testing::PrintToString(w);
    ASSERT_FALSE(mh.clips.empty()) << name;
    ASSERT_EQ(mt.clips.size(), mh.clips.size()) << name;
    for (std::size_t c = 0; c < mh.clips.size(); ++c) {
      EXPECT_EQ(mt.clips[c].name, mh.clips[c].name) << name;
      EXPECT_EQ(mt.clips[c].duration, mh.clips[c].duration) << name;
    }
    ASSERT_EQ(mt.nodes.size(), mh.nodes.size()) << name;
    expect_same_poses(mh, mt);
  }
  EXPECT_EQ(route->stats().decoded, 2u);
  EXPECT_EQ(route->stats().failed, 0u);
  EXPECT_GT(route->held_bytes(), 0u);
}

// A textured mesh's coordinates cross with it: the process's mesh wears its texture as this one.
TEST_F(Readers, AMeshsTextureCoordinatesCrossWithIt) {
  if (!cvc::can_read_model_from_memory(".obj"))
    GTEST_SKIP() << "no OBJ reader in this build";
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  std::ofstream(dir / "t.obj", std::ios::binary)
      << "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 1 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nvt 1 1\n"
         "f 1/1 2/2 3/3\nf 2/2 4/4 3/3\n";
  const ca::ResolvedFile f = ca::resolve_node_file(here, "t.obj", dir.generic_string());
  ASSERT_TRUE(f.ok) << f.error;
  const cvc::geometry gh =
      ca::read_scene_source_mesh(here, node_naming(dir, "t.obj", ""), "source", "t.obj", f);
  const cvc::geometry gt =
      ca::read_scene_source_mesh(shell, node_naming(dir, "t.obj", "m"), "source", "t.obj", f);
  ASSERT_EQ(gh.const_uvs().size(), gh.const_points().size());
  EXPECT_EQ(gt.const_points(), gh.const_points());
  EXPECT_EQ(gt.const_uvs(), gh.const_uvs());
}

// A heightfield's DEM, read in its process, makes the ground the file makes here: its samples
// cross as a one-slice volume, row by row, and the dem generator's terrain is built from them.
TEST_F(Readers, AHeightfieldsDemIsReadThereAsItIsReadHere) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  const std::vector<float> h = write_dem(dir / "dem.npy", 5, 7);

  const ca::ResolvedFile f = ca::resolve_node_file(here, "dem.npy", dir.generic_string());
  ASSERT_TRUE(f.ok) << f.error;
  const cvc::volume v = ca::read_scene_source_dem(
      shell, ca::scene_source_origin(dem_node(dir, "dem.npy", "m")), "heightfield", "dem.npy", f);
  ASSERT_EQ(v.XDim(), 7u);
  ASSERT_EQ(v.YDim(), 5u);
  ASSERT_EQ(v.ZDim(), 1u);
  for (int j = 0; j < 5; ++j)
    for (int i = 0; i < 7; ++i)
      EXPECT_EQ(v(i, j, 0), h[static_cast<std::size_t>(j) * 7 + i]) << i << "," << j;

  cvc::geometry gh, gt;
  std::shared_ptr<const cvc::height_field> fh, ft;
  std::vector<std::string> w;
  ASSERT_TRUE(ca::read_scene_node_geometry(here, dem_node(dir, "dem.npy", ""), gh, fh, &w))
      << ::testing::PrintToString(w);
  ASSERT_TRUE(ca::read_scene_node_geometry(shell, dem_node(dir, "dem.npy", "m"), gt, ft, &w))
      << ::testing::PrintToString(w);
  ASSERT_TRUE(fh && ft);
  ASSERT_EQ(ft->rows(), fh->rows());
  ASSERT_EQ(ft->cols(), fh->cols());
  for (int j = 0; j < fh->rows(); ++j)
    for (int i = 0; i < fh->cols(); ++i)
      EXPECT_EQ(ft->height_at(j, i), fh->height_at(j, i)) << i << "," << j;
  EXPECT_EQ(gt.const_points(), gh.const_points());
  EXPECT_EQ(route->stats().decoded, 2u);
}

// A DEM the process cannot read is refused in its reader's words, here as there; one with a NaN
// for no data is refused as the file is here.
TEST_F(Readers, ADemItCannotReadIsRefusedInItsReadersWords) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  std::ofstream(dir / "bad.npy", std::ios::binary) << "not a grid";
  std::string own;
  try {
    (void)ca::dem_from_bytes(here, "bad.npy", "not a grid");
  } catch (const std::exception &e) {
    own = e.what();
  }
  ASSERT_FALSE(own.empty());
  cvc::geometry g;
  std::shared_ptr<const cvc::height_field> field;
  std::vector<std::string> w;
  EXPECT_FALSE(ca::read_scene_node_geometry(shell, dem_node(dir, "bad.npy", "m"), g, field, &w));
  EXPECT_EQ(w, std::vector<std::string>{"ari: scene node 'n': heightfield: " + own});

  std::vector<float> holes(9, 1.0f);
  holes[4] = std::numeric_limits<float>::quiet_NaN();
  cvc::world::write_npy((dir / "holes.npy").generic_string(), holes, 3, 3);
  w.clear();
  EXPECT_FALSE(ca::read_scene_node_geometry(shell, dem_node(dir, "holes.npy", "m"), g, field, &w));
  ASSERT_EQ(w.size(), 1u);
  EXPECT_TRUE(contains(w[0], "must be finite")) << w[0];
  EXPECT_TRUE(contains(w[0], "holes.npy")) << w[0];
}

// ---- SH17d-6f a generated world's terrain_file and building library ----

namespace {

// A generated_world node `w` over the dem generator's ground from dem.npy, its city's buildings
// from buildings.gltf, read by `process` ("": here).
ca::SceneNode world_node(const fs::path &dir, const std::string &process) {
  ca::SceneNode n;
  n.id = "w";
  n.base_dir = dir.generic_string();
  n.process = process;
  n.props.kind = ca::Value::Kind::Map;
  const std::pair<const char *, const char *> props[] = {{"seed", "7"},
                                                         {"half", "150"},
                                                         {"trees", "0"},
                                                         {"rocks", "0"},
                                                         {"buildings", "40"},
                                                         {"terrain", "dem"},
                                                         {"amp", "20"},
                                                         {"terrain_file", "dem.npy"},
                                                         {"building_library", "buildings.gltf"}};
  for (const auto &[key, text] : props) {
    ca::Value::Entry e;
    e.first = key;
    e.second.scalar = text;
    n.props.entries.push_back(std::move(e));
  }
  return n;
}

// What node n makes in `app` as its runtime makes its first world: the world's spec id, its
// library's archetypes by name, and the world.
struct MadeWorld {
  std::string id;
  std::vector<std::string> archetypes;
  std::shared_ptr<const cvc::world::generated_world> world;
};
MadeWorld make_world(cvc::app &app, const ca::SceneNode &n, std::vector<std::string> &warnings) {
  ca::GeneratedWorldIdentity identity(app, n, &warnings);
  const cvc::world::world_spec s = identity.spec_of(ca::generated_world_params_from(n));
  auto f = std::make_shared<ca::ResolvedFile>();
  const cvc::world::building_library *library = nullptr;
  const cvc::world::generated_world_params made = identity.params_of(s, *f, &library);
  MadeWorld out;
  out.id = cvc::world::world_id(s);
  for (const cvc::world::building_archetype &a : identity.library().archetypes)
    out.archetypes.push_back(a.name);
  out.world = std::make_shared<const cvc::world::generated_world>(
      cvc::world::generate_world(app, made, library, identity.terrain_for(s, made, f)));
  return out;
}

} // namespace

// A generated world's DEM and building library, parsed in its process, make the world its files
// make here: the same spec (its inputs are the same bytes), the same archetypes, the same city on
// the same ground.
TEST_F(Readers, AGeneratedWorldsFilesAreReadThereAsTheyAreReadHere) {
  if (!cvc::can_read_model_from_memory(".gltf"))
    GTEST_SKIP() << "no glTF reader in this build";
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  std::vector<float> h;
  for (int r = 0; r < 17; ++r)
    for (int c = 0; c < 19; ++c)
      h.push_back(static_cast<float>(40.0 + 0.5 * c + 0.25 * r));
  cvc::world::write_npy((dir / "dem.npy").generic_string(), h, 17, 19);
  std::ofstream(dir / "buildings.gltf", std::ios::binary) << cvc_test::buildings_gltf();

  std::vector<std::string> wh, wt;
  const MadeWorld mh = make_world(here, world_node(dir, ""), wh);
  const MadeWorld mt = make_world(shell, world_node(dir, "m"), wt);
  EXPECT_TRUE(wh.empty()) << ::testing::PrintToString(wh);
  EXPECT_TRUE(wt.empty()) << ::testing::PrintToString(wt);
  EXPECT_EQ(mh.archetypes, (std::vector<std::string>{"b1", "b2"}));
  EXPECT_EQ(mt.archetypes, mh.archetypes);
  EXPECT_EQ(mt.id, mh.id);
  EXPECT_GT(mh.world->building_count, 0u);
  EXPECT_EQ(mt.world->building_count, mh.world->building_count);
  EXPECT_EQ(mt.world->buildings.const_points(), mh.world->buildings.const_points());
  for (const double x : {-140.0, -30.0, 0.0, 55.0, 145.0})
    for (const double y : {-120.0, 0.0, 130.0})
      EXPECT_EQ(mt.world->height(x, y), mh.world->height(x, y)) << x << "," << y;
  EXPECT_EQ(route->stats().decoded, 2u); // the library and the DEM
  EXPECT_EQ(route->stats().failed, 0u);
}

// ---- contour_lab's contours ----

namespace {

// Two components traced on three slices: "axon" on 0-2, "dendrite" on 1-2.
cvc::contour_stack traced_stack() {
  cvc::contour_stack s;
  s.z_spacing = 0.5;
  s.add(0, "axon", {0, 0, 1, 0, 1, 1, 0, 1});
  s.add(1, "axon", {0, 0, 2, 0, 1, 1});
  s.add(2, "axon", {0, 0, 2, 0, 2, 2, 0, 2});
  s.add(1, "dendrite", {5, 5, 6, 5, 5, 6});
  s.add(2, "dendrite", {5, 5, 7, 5, 6, 7});
  return s;
}

// contour_lab node "lab", whose file the process of scope `process` reads ("": here).
ca::SceneSourceOrigin lab_origin(const std::string &process) {
  ca::SceneSourceOrigin o;
  o.node = "lab";
  o.process = process;
  return o;
}

template <class Read> std::string words_of(Read &&read) {
  try {
    read();
    return std::string();
  } catch (const std::exception &e) {
    return e.what();
  }
}

// A registry and download server in memory for cvcpkg://cy-pca/scene-tiny, whose archive is
// `archive` (as ariadne_data_test's).
class PackageRegistry : public cvc::net::HttpClient {
public:
  std::string archive, sha;
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    cvc::net::HttpResponse r;
    r.ok = true;
    if (req.url.find("/v1/packages/scene-tiny/latest") != std::string::npos) {
      r.status = 200;
      r.body =
          std::string(R"({"name": "scene-tiny", "version": "1.0.0+cvc.1", "sha256": ")") + sha +
          R"(", "size_bytes": )" + std::to_string(archive.size()) +
          R"(, "archive_url": "/v1/download/scene-tiny-1.0.0+cvc.1-any-noarch-none-none.tar.zst"})";
    } else if (req.url.find("/v1/download/scene-tiny-") != std::string::npos) {
      r.status = 200;
      r.body = archive;
    } else {
      r.status = 404;
    }
    return r;
  }
};
// An app's client that sends to a PackageRegistry the test keeps.
class ToPackageRegistry : public cvc::net::HttpClient {
public:
  explicit ToPackageRegistry(PackageRegistry &r) : r_(r) {}
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override { return r_.send(req); }

private:
  PackageRegistry &r_;
};

void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  if (value.empty())
    unsetenv(name);
  else
    setenv(name, value.c_str(), 1);
#endif
}

} // namespace

// Read params cross as JSON and come back as they were; a field not given keeps its default; what
// is not such an object, an unknown field and params that are not valid are refused.
TEST(AriContourSource, ItsReadParamsCrossAsJson) {
  cvc::contour_read_params p;
  p.first = 2;
  p.last = 9;
  p.include = {"ax.*", "den\"drite"};
  p.exclude = {"glia"};
  p.min_points = 4;
  p.z_spacing = 0.125;
  p.apply_transforms = false;
  p.keep_open = true;
  const cvc::contour_read_params q =
      ca::contour_read_params_from_json(ca::contour_read_params_json(p));
  EXPECT_EQ(q.first, p.first);
  EXPECT_EQ(q.last, p.last);
  EXPECT_EQ(q.include, p.include);
  EXPECT_EQ(q.exclude, p.exclude);
  EXPECT_EQ(q.min_points, p.min_points);
  EXPECT_EQ(q.z_spacing, p.z_spacing);
  EXPECT_EQ(q.apply_transforms, p.apply_transforms);
  EXPECT_EQ(q.keep_open, p.keep_open);
  EXPECT_EQ(ca::contour_read_params_from_json("{\"first\": \"3\"}").last, -1);
  EXPECT_EQ(ca::contour_read_params_from_json("").min_points, 3);
  for (const char *bad : {"[1, 2]", "{\"nope\": \"1\"}", "{\"first\": \"5\", \"last\": \"2\"}",
                          "{\"include\": \"[\\\"(\\\"]\"}", "{\"first\": {\"a\": 1}}", "{"})
    EXPECT_THROW(ca::contour_read_params_from_json(bad), std::runtime_error) << bad;
}

// contour_lab's contours, read in its process with its read params, are the stack read here: a
// Reconstruct series with the section files beside it, a .cvcc and a .contour, each with the
// default params and with params that keep some slices and one component. What the shell holds
// of them counts for the mount.
TEST_F(Readers, ContourLabsContoursAreReadThereAsTheyAreReadHere) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  for (const char *name : {"s.ser", "s.cvcc", "s.contour"})
    cvc::write_contours(here, traced_stack(), (dir / name).generic_string());
  EXPECT_EQ(cvc::contour_files_beside(here, (dir / "s.ser").generic_string()).size(), 3u)
      << "its sections s.0, s.1 and s.2";
  EXPECT_TRUE(cvc::contour_files_beside(here, (dir / "s.cvcc").generic_string()).empty());

  // Slices 1 on, and the dendrite alone: a .contour names it by its material, the second.
  cvc::contour_read_params some;
  some.first = 1;
  some.include = {"dend.*", "material_2"};
  const cvc::contour_read_params params[] = {cvc::contour_read_params{}, some};
  for (const char *name : {"s.ser", "s.cvcc", "s.contour"}) {
    SCOPED_TRACE(name);
    const ca::ResolvedFile f = ca::resolve_node_file(here, name, dir.generic_string());
    ASSERT_TRUE(f.ok) << f.error;
    for (std::size_t i = 0; i < std::size(params); ++i) {
      const cvc::contour_read_params &p = params[i];
      const cvc::contour_stack sh =
          ca::read_scene_source_contours(here, lab_origin(""), "source", name, f, p);
      const cvc::contour_stack st =
          ca::read_scene_source_contours(shell, lab_origin("m"), "source", name, f, p);
      EXPECT_EQ(sh.polygon_count(), i == 0 ? 5u : 2u) << "what the params keep, here";
      EXPECT_TRUE(st == sh) << "there: " << st.polygon_count() << " polygons on "
                            << st.indices().size() << " slices";
    }
  }
  EXPECT_EQ(route->stats().decoded, 6u);
  EXPECT_EQ(route->stats().failed, 0u);
  EXPECT_GT(route->held_bytes(), 0u);
}

// What the shell refuses of contour_lab's contours, by name: the reader's own words (as it says
// them here, from memory), a stack past what the mount may still take, and a sandboxed document's
// file beside its own that is outside its own directory, which is not fetched. In its own
// directory it is read there, asked for with its principal. Each app has its own routes: in an app
// with none for its scope the node's file is read nowhere.
TEST_F(Readers, WhatTheShellRefusesOfContourLabsContoursIsRefusedByName) {
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  const std::string base = dir.generic_string();
  const cvc::contour_read_params p;

  const std::string junk = "{ not contours";
  std::ofstream(dir / "bad.cvcc", std::ios::binary) << junk;
  const ca::ResolvedFile bf = ca::resolve_node_file(shell, "bad.cvcc", base);
  const std::string own =
      words_of([&] { cvc::read_contours_from_memory(here, {{"bad.cvcc", junk}}, "bad.cvcc"); });
  ASSERT_FALSE(own.empty());
  EXPECT_EQ(words_of([&] {
              ca::read_scene_source_contours(shell, lab_origin("m"), "source", "bad.cvcc", bf, p);
            }),
            own);

  cvc::contour_stack big;
  std::vector<double> ring;
  for (int i = 0; i < 4096; ++i)
    ring.insert(ring.end(), {std::cos(i * 0.00153398), std::sin(i * 0.00153398)});
  big.add(0, "ring", ring);
  cvc::write_contours(here, big, (dir / "big.cvcc").generic_string());
  const ca::ResolvedFile gf = ca::resolve_node_file(shell, "big.cvcc", base);
  route->set_room(8 << 10);
  const std::string why = words_of(
      [&] { ca::read_scene_source_contours(shell, lab_origin("m"), "source", "big.cvcc", gf, p); });
  EXPECT_EQ(why.rfind("a buffer of ", 0), 0u) << why;
  EXPECT_TRUE(contains(why, "bytes that may be taken")) << why;
  route->set_room(~std::uint64_t{0});

  cvc::write_contours(here, traced_stack(), (dir / "s.ser").generic_string());
  const ca::ResolvedFile sf = ca::resolve_node_file(shell, "s.ser", base);
  fs::create_directories(dir / "own");
  auto elsewhere = std::make_shared<ca::ScopePrincipal>();
  elsewhere->principal = "file:" + (dir / "own").generic_string();
  ca::SceneSourceOrigin stranger = lab_origin("m");
  stranger.sandbox = elsewhere;
  const std::uint64_t asked = route->stats().asked;
  const std::string outside =
      words_of([&] { ca::read_scene_source_contours(shell, stranger, "source", "s.ser", sf, p); });
  EXPECT_TRUE(contains(outside, "'s.0' is outside its own directory")) << outside;
  EXPECT_EQ(route->stats().asked, asked) << "nothing asked of it";
  auto at_home_dir = std::make_shared<ca::ScopePrincipal>();
  at_home_dir->principal = "file:" + base;
  stranger.sandbox = at_home_dir;
  EXPECT_TRUE(ca::read_scene_source_contours(shell, stranger, "source", "s.ser", sf, p) ==
              cvc::read_contours(here, sf.path, p));

  EXPECT_EQ(words_of([&] {
              ca::read_scene_source_contours(here, lab_origin("m"), "source", "s.ser", sf, p);
            }),
            "its sandbox process is not running");
}

// A contour_lab's file in a package (cvcpkg://) is read with its package's other files, not the
// files beside its one copy in the data cache: a Reconstruct series with its sections, here and in
// its process, a sandboxed document's too (they are the package's files, not its directory's),
// whichever of the package's files were fetched before; a Tiling configuration with its slices,
// here.
TEST_F(Readers, ContourLabsFileInAPackageIsReadWithThePackagesFiles) {
  const fs::path src = dir / "src";
  fs::create_directories(src);
  cvc::write_contours(here, traced_stack(), (src / "series.ser").generic_string());
  std::vector<std::pair<std::string, std::string>> packed;
  for (const auto &e : fs::directory_iterator(src))
    packed.emplace_back("share/s/" + e.path().filename().string(), slurp(e.path()));
  const fs::path tiling = fs::path(__FILE__).parent_path() / "data" / "contours" / "tiling";
  for (const char *n : {"slices.config", "slice1.pts", "slice2.pts", "slice3.pts"})
    packed.emplace_back(std::string("share/t/") + n, slurp(tiling / n));
  PackageRegistry registry;
  registry.archive = cvc::archive::gzip(cvc::archive::pack_tar(packed));
  registry.sha = cvc::sha256_hex(reinterpret_cast<const unsigned char *>(registry.archive.data()),
                                 registry.archive.size());
  set_env("CVC_DATA_CACHE", (dir / "cache").string());
  set_env("CVCPKG_URL", "https://registry.test/");
  cvc::net::set_http_client(shell, std::make_unique<ToPackageRegistry>(registry));
  ca::DataStore::of(shell)->set_network(nullptr);
  ca::set_scene_source_route(shell, "m", ca::SandboxDecodeRoute::scene_route_of(route));
  fs::create_directories(dir / "doc");
  auto doc = std::make_shared<ca::ScopePrincipal>();
  doc->principal = "file:" + (dir / "doc").generic_string();
  const cvc::contour_read_params p;
  const cvc::contour_stack series = cvc::read_contours(here, (src / "series.ser").generic_string());
  const cvc::contour_stack slices =
      cvc::read_contours(here, (tiling / "slices.config").generic_string());
  ASSERT_EQ(series.polygon_count(), 5u);

  const std::string ser = "cvcpkg://cy-pca/scene-tiny/share/s/series.ser";
  const auto read = [&](const std::string &uri, const ca::SceneSourceOrigin &o) {
    const ca::ResolvedFile f = ca::resolve_node_file(shell, uri, (dir / "doc").generic_string());
    EXPECT_TRUE(f.ok) << f.error;
    return ca::read_scene_source_contours(shell, o, "source", uri, f, p);
  };
  ca::SceneSourceOrigin sandboxed = lab_origin("m");
  sandboxed.sandbox = doc;
  for (int pass = 0; pass < 2; ++pass) {
    SCOPED_TRACE(pass ? "a section fetched by its own uri before" : "the series alone");
    EXPECT_TRUE(read(ser, lab_origin("")) == series);
    const std::uint64_t asked = route->stats().asked;
    EXPECT_TRUE(read(ser, lab_origin("m")) == series);
    EXPECT_TRUE(read(ser, sandboxed) == series);
    EXPECT_EQ(route->stats().asked, asked + 2);
    ASSERT_TRUE(ca::resolve_node_file(shell, "cvcpkg://cy-pca/scene-tiny/share/s/series.1", "").ok);
  }
  cvc::contour_read_params some;
  some.first = 1;
  some.include = {"dend.*"};
  const ca::ResolvedFile sf = ca::resolve_node_file(shell, ser, "");
  EXPECT_TRUE(ca::read_scene_source_contours(shell, lab_origin("m"), "source", ser, sf, some) ==
              cvc::read_contours(here, (src / "series.ser").generic_string(), some));
  EXPECT_TRUE(read("cvcpkg://cy-pca/scene-tiny/share/t/slices.config", lab_origin("")) == slices);
  set_env("CVC_DATA_CACHE", "");
  set_env("CVCPKG_URL", "");
}
