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

// A world's identity (docs/roadmap/WORLD_IDENTITY.md, WI1): the spec's canonical bytes and id are
// fixed text (the same on every platform by construction), the spec reads back strictly, the
// registry resolves ids, and a world made from a spec has a stable digest and refuses inputs that
// are missing or are not the spec's.

#include <algorithm>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state_blob_store.h>
#include <cvc/world/world_spec.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <string>

namespace {

namespace fs = std::filesystem;
using namespace cvc::world;

generated_world_params small_params() {
  generated_world_params p;
  p.seed = 7;
  p.half_m = 160.0;
  p.trees = 40;
  p.rocks = 12;
  p.buildings = 24;
  p.amp_m = 25.0;
  p.water_level_m = -4.0;
  return p;
}

const char *const kSmallCanonical =
    "{\"format\":\"cvc.world_spec/1\",\"generator\":{\"name\":\"generated_world\",\"version\":2},"
    "\"inputs\":{},\"params\":{\"amp_m\":25,\"buildings\":24,\"cell_m\":5,\"city\":\"districts\","
    "\"edge\":\"wall\",\"half_m\":160,\"max_terrain_n\":2049,\"ontology\":\"merged_default\","
    "\"preset\":\"standard\",\"raster_n\":385,\"rocks\":12,\"terrain\":\"fbm\",\"theme\":\"\","
    "\"tree_gen\":5,\"trees\":40,\"water_level_m\":-4,\"waterline_sliver_m\":0.5},\"seed\":7}";
// sha256 of kSmallCanonical, computed outside libcvc.
const char *const kSmallId = "5af27285e3dce1c251a367e059e5633914edfbcc42e6e82d22c462299400f175";

fs::path temp_file(const std::string &name, const std::string &bytes) {
  const fs::path p = fs::temp_directory_path() / ("world_spec_test_" + name);
  std::ofstream(p, std::ios::binary) << bytes;
  return p;
}

} // namespace

TEST(Sha256Hasher, PiecesGiveTheOneShotDigest) {
  cvc::sha256_hasher h;
  h.update("a", 1);
  h.update(std::string("bc"));
  EXPECT_EQ(h.hex(), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  // Across block boundaries, in uneven pieces.
  std::string big(1000, 'x');
  for (std::size_t i = 0; i < big.size(); ++i)
    big[i] = char('a' + i % 26);
  cvc::sha256_hasher g;
  for (std::size_t i = 0; i < big.size(); i += 37)
    g.update(big.data() + i, std::min<std::size_t>(37, big.size() - i));
  EXPECT_EQ(g.hex(),
            cvc::sha256_hex(reinterpret_cast<const unsigned char *>(big.data()), big.size()));
  EXPECT_THROW(g.hex(), std::logic_error) << "spent";
}

TEST(WorldSpec, CanonicalBytesAndIdAreFixedText) {
  const world_spec s = world_spec_of(small_params());
  EXPECT_EQ(world_spec_canonical(s), kSmallCanonical);
  EXPECT_EQ(world_id(s), kSmallId);
  EXPECT_EQ(world_short_id(world_id(s)), std::string(kSmallId).substr(0, 12));
}

TEST(WorldSpec, RealsAreHeldAtMillionths) {
  generated_world_params p = small_params();
  p.amp_m = 25.1234567;
  p.water_level_m = -0.0;
  p.waterline_sliver_m = 0.1;
  const world_spec s = world_spec_of(p);
  EXPECT_EQ(s.params.amp_m, 25.123457);
  const std::string c = world_spec_canonical(s);
  EXPECT_NE(c.find("\"amp_m\":25.123457,"), std::string::npos) << c;
  EXPECT_NE(c.find("\"water_level_m\":0,"), std::string::npos) << "-0 is 0: " << c;
  EXPECT_NE(c.find("\"waterline_sliver_m\":0.1}"), std::string::npos) << c;

  // Read back: exact decimals and exponents that land on millionths; finer is refused.
  std::string t = c;
  t.replace(t.find("25.123457"), 9, "2.5123457e1");
  EXPECT_EQ(world_spec_from_json(t).params.amp_m, 25.123457);
  t = c;
  t.replace(t.find("25.123457"), 9, "25.1234567");
  EXPECT_THROW(world_spec_from_json(t), std::invalid_argument);
  EXPECT_THROW(world_spec_of([] {
                 generated_world_params q;
                 q.amp_m = std::numeric_limits<double>::infinity();
                 return q;
               }()),
               std::invalid_argument);
}

TEST(WorldSpec, TheSeedIsAnExactUnsignedInteger) {
  generated_world_params p = small_params();
  p.seed = 18446744073709551615ull; // past 2^53: a double would change it
  const world_spec s = world_spec_of(p);
  EXPECT_NE(world_spec_canonical(s).find("\"seed\":18446744073709551615}"), std::string::npos);
  EXPECT_EQ(world_spec_from_json(world_spec_canonical(s)).params.seed, 18446744073709551615ull);
  std::string t = world_spec_canonical(s);
  t.replace(t.find("18446744073709551615"), 20, "18446744073709551616");
  EXPECT_THROW(world_spec_from_json(t), std::invalid_argument) << "past 2^64";
}

TEST(WorldSpec, EnumsAreNamesAndAStrictReader) {
  generated_world_params p = small_params();
  p.preset = 2;
  p.ontology = 1;
  p.edge = 1;
  const std::string c = world_spec_canonical(world_spec_of(p));
  EXPECT_NE(c.find("\"preset\":\"urban\""), std::string::npos);
  EXPECT_NE(c.find("\"ontology\":\"soft_vegetation\""), std::string::npos);
  EXPECT_NE(c.find("\"edge\":\"shore\""), std::string::npos);

  const world_spec back = world_spec_from_json(c);
  EXPECT_EQ(back.params.preset, 2);
  EXPECT_EQ(back.params.ontology, 1);
  EXPECT_EQ(back.params.edge, 1);
  EXPECT_EQ(world_spec_canonical(back), c);

  const auto refuses = [&](const std::string &from, const std::string &to) {
    std::string t = c;
    const std::size_t at = t.find(from);
    ASSERT_NE(at, std::string::npos) << from;
    t.replace(at, from.size(), to);
    EXPECT_THROW(world_spec_from_json(t), std::invalid_argument) << t;
  };
  refuses("\"urban\"", "\"downtown\"");
  refuses("\"rocks\":12", "\"rocks\":12,\"rockz\":3");
  refuses("\"rocks\":12", "\"rocks\":12,\"rocks\":13");
  refuses("\"rocks\":12", "\"rocks\":12.5");
  refuses("cvc.world_spec/1", "cvc.world_spec/2");
  EXPECT_THROW(world_spec_of([] {
                 generated_world_params q;
                 q.preset = 9;
                 return q;
               }()),
               std::invalid_argument);
}

TEST(WorldSpec, InputsAreByContentAndTheUriIsAHint) {
  const fs::path lib = temp_file("lib.bin", "pretend archetypes");
  world_spec a =
      world_spec_of(small_params(), {{world_input_building_library, file_input(lib.string())}});
  world_spec b = a;
  b.inputs[world_input_building_library].uri = "elsewhere/buildings.glb";
  EXPECT_EQ(world_id(a), world_id(b)) << "a URI is not identity";
  EXPECT_NE(world_id(a), world_id(world_spec_of(small_params()))) << "the input is";
  EXPECT_EQ(world_spec_json(b).find("elsewhere/buildings.glb") != std::string::npos, true);
  EXPECT_EQ(world_spec_canonical(b).find("elsewhere"), std::string::npos);
  EXPECT_EQ(world_id(world_spec_from_json(world_spec_json(b))), world_id(a));

  // A DEM path becomes its input, hashed, and leaves the params.
  generated_world_params p = small_params();
  const fs::path dem = temp_file("dem.npy", "pretend elevations");
  p.terrain_file = dem.string();
  const world_spec d = world_spec_of(p);
  EXPECT_TRUE(d.params.terrain_file.empty());
  ASSERT_TRUE(d.inputs.count(world_input_terrain_file));
  EXPECT_EQ(d.inputs.at(world_input_terrain_file).sha256, file_input(dem.string()).sha256);
  fs::remove(lib);
  fs::remove(dem);
}

TEST(WorldSpec, TheRegistryResolvesIdsAndPrefixes) {
  cvc::app app;
  world_registry &r = world_registry_of(app);
  const world_spec s = world_spec_of(small_params());
  const std::string id = r.add(s);
  EXPECT_EQ(id, kSmallId);
  EXPECT_EQ(world_id(resolve_world(app, id)), id);
  EXPECT_EQ(world_id(resolve_world(app, world_short_id(id))), id);
  EXPECT_THROW(r.find("ad2a"), std::invalid_argument) << "too short a prefix";
  EXPECT_THROW(resolve_world(app, std::string(64, '0')), std::invalid_argument);

  generated_world_params q = small_params();
  q.seed = 8;
  r.add(world_spec_of(q));
  const fs::path f = fs::temp_directory_path() / "world_spec_test_registry.jsonl";
  r.save_jsonl(f.string());
  world_registry again;
  EXPECT_EQ(again.load_jsonl(f.string()), 2u);
  EXPECT_EQ(again.ids(), r.ids());
  fs::remove(f);
}

TEST(WorldSpec, AWorldFromItsSpecHasAStableDigest) {
  cvc::app app;
  generated_world_params p = small_params();
  p.half_m = 120.0;
  p.trees = 12;
  p.rocks = 4;
  p.buildings = 8;
  const world_spec s = world_spec_of(p);
  const world_digest_result a = world_digest(generate_world(app, s));
  const world_digest_result b = world_digest(generate_world(app, s));
  EXPECT_EQ(a.digest, b.digest);
  ASSERT_EQ(a.layers.size(), 8u);
  const char *names[] = {"terrain", "raster", "streets", "buildings",
                         "roads",   "props",  "models",  "water"};
  for (std::size_t i = 0; i < a.layers.size(); ++i) {
    EXPECT_EQ(a.layers[i].first, names[i]);
    EXPECT_EQ(a.layers[i].second.size(), 64u);
  }
  EXPECT_EQ(world_id(resolve_world(app, world_id(s))), world_id(s)) << "made, so registered";

  // Another seed: another world, its terrain first of all.
  world_spec t = s;
  t.params.seed = 8;
  const world_digest_result c = world_digest(generate_world(app, t));
  EXPECT_NE(c.digest, a.digest);
  EXPECT_NE(c.layers[0].second, a.layers[0].second);
}

TEST(WorldSpec, AnInputThatIsMissingOrOtherIsRefused) {
  cvc::app app;
  const fs::path lib = temp_file("lib2.bin", "the spec's library");
  const fs::path other = temp_file("other.bin", "another library");
  generated_world_params p = small_params();
  p.half_m = 80.0;
  const world_spec s = world_spec_of(p, {{world_input_building_library, file_input(lib.string())}});
  const auto at = [](const fs::path &where) {
    return [where](const std::string &, const world_input &) { return where.string(); };
  };
  try {
    generate_world(app, s, at(other));
    ADD_FAILURE() << "another library made a world";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find("not the spec's"), std::string::npos) << e.what();
  }
  EXPECT_THROW(generate_world(
                   app, s, [](const std::string &, const world_input &) { return std::string(); }),
               std::invalid_argument)
      << "not on this host";
  try { // the spec's own bytes, but no buildings in them: never the procedural city instead
    generate_world(app, s, at(lib));
    ADD_FAILURE() << "a library with no buildings made a world";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find("no buildings"), std::string::npos) << e.what();
  }
  world_spec u = s;
  u.inputs["weather"] = file_input(lib.string());
  EXPECT_THROW(generate_world(app, u, at(lib)), std::invalid_argument) << "not an input it reads";
  world_spec v = world_spec_of(p);
  v.version = generated_world_version + 1;
  EXPECT_THROW(generate_world(app, v), std::invalid_argument) << "another version";
  fs::remove(lib);
  fs::remove(other);
}

TEST(WorldSpec, RandomizeIsOneRule) {
  EXPECT_EQ(next_world_seed(0), 1442695040888963407ull);
  EXPECT_EQ(next_world_seed(1), 6364136223846793005ull + 1442695040888963407ull);
}
