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

#include "temp_path.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/model/model_file_io.h> // can_write_model_to_memory
#include <cvc/state/state_blob_store.h>
#include <cvc/world/model_assets.h>
#include <cvc/world/world_spec.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <vector>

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

// Set (value) or unset (null) an environment variable, on every platform.
void set_env(const char *name, const char *value) {
#ifdef _WIN32
  _putenv_s(name, value ? value : ""); // "" removes it on Windows
#else
  if (value)
    setenv(name, value, 1);
  else
    unsetenv(name);
#endif
}

fs::path temp_file(const std::string &name, const std::string &bytes) {
  const fs::path p = cvc_test::process_temp_path("world_spec_test_" + name);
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
  cvc_test::TempFiles files;
  const fs::path f = files.add("world_spec_test_registry.jsonl");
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

// ── what a host gives a spec (WORLD_IDENTITY.md section 6, WI3) ──

TEST(WorldSpec, ASeedKeyHoldsTheExactSeed) {
  for (const std::uint64_t s : {std::uint64_t(0), std::uint64_t(7), (std::uint64_t(1) << 53) + 1,
                                std::numeric_limits<std::uint64_t>::max()}) {
    EXPECT_EQ(world_seed_from_text(world_seed_text(s)), s) << s;
  }
  EXPECT_EQ(world_seed_text(18446744073709551615ull), "18446744073709551615");
  // What a key or a document written before seeds were exact holds: a real's text.
  EXPECT_EQ(world_seed_from_text("5"), 5u);
  EXPECT_EQ(world_seed_from_text(" 5.0 "), 5u);
  EXPECT_EQ(world_seed_from_text("1e+05"), 100000u);
  EXPECT_EQ(world_seed_from_text("1.2345678901234567e+19"), 12345678901234567168ull);
  for (const char *bad : {"", "-1", "5.5", "abc", "18446744073709551616", "1e20", "nan"})
    EXPECT_THROW(world_seed_from_text(bad), std::invalid_argument) << bad;
}

TEST(WorldSpec, AHostsParamsTakeThePresetFirst) {
  // The node's rule (F5): the preset quick-sets the counts and relief, then the fields given win.
  const generated_world_params p = effective_world_params(R"({"preset": 2, "trees": 7})");
  generated_world_params want;
  want.preset = 2;
  apply_world_preset(want);
  want.trees = 7;
  EXPECT_EQ(world_id(world_spec_of(p)), world_id(world_spec_of(want)));
  EXPECT_EQ(p.buildings, want.buildings) << "the urban preset's";
  EXPECT_EQ(p.trees, 7);
  EXPECT_EQ(world_id(world_spec_of(effective_world_params(""))),
            world_id(world_spec_of(generated_world_params())));
  EXPECT_THROW(effective_world_params("not json"), std::runtime_error);
}

TEST(WorldSpec, EveryHostLooksForTheBuildingLibraryInOneOrder) {
  const char *had = std::getenv("CVC_NAV_BUNDLE");
  const std::string kept = had ? had : "";
  set_env("CVC_NAV_BUNDLE", "/scenes/x");
  EXPECT_EQ(
      building_library_search("lib.glb"),
      (std::vector<std::string>{"lib.glb", "/scenes/x", "/scenes/x/buildings.glb",
                                "/scenes/x/austin_south/buildings.glb", "/bundle/buildings.glb"}));
  set_env("CVC_NAV_BUNDLE", nullptr);
  EXPECT_EQ(building_library_search(""), std::vector<std::string>{"/bundle/buildings.glb"});
  cvc::app app;
  std::string why;
  const building_library_file none =
      find_building_library(app, temp_file("nolib.glb", "no glb").string(), &why);
  EXPECT_TRUE(none.empty());
  EXPECT_TRUE(none.path.empty()) << "none found: no library, procedural buildings";
  EXPECT_NE(why.find("holds no buildings"), std::string::npos) << "a given one is said: " << why;
  if (had)
    set_env("CVC_NAV_BUNDLE", kept.c_str());
}

TEST(WorldSpec, AFilesHashIsKeptUntilTheFileChanges) {
  cvc::app app;
  const fs::path f = temp_file("hashed.bin", "first");
  const world_input a = file_input(app, f.string());
  EXPECT_EQ(a.sha256, file_input(f.string()).sha256);
  EXPECT_EQ(file_input(app, f.string()).sha256, a.sha256);
  std::ofstream(f, std::ios::binary) << "second, longer";
  EXPECT_EQ(file_input(app, f.string()).sha256, file_input(f.string()).sha256)
      << "a new size is new bytes";
  EXPECT_NE(file_input(app, f.string()).sha256, a.sha256);
  fs::remove(f);
  EXPECT_THROW(file_input(app, f.string()), std::runtime_error);
}

TEST(WorldSpec, ASpecsInputsAreFoundHereByTheirBytes) {
  cvc::app app;
  const fs::path dem = temp_file("dem.npy", "not really a DEM, but bytes");
  generated_world_params p = small_params();
  p.terrain_file = dem.string();
  const world_spec s = world_spec_of(p);
  const auto at = world_input_paths(app, s);
  ASSERT_EQ(at.size(), 1u);
  EXPECT_EQ(at.at(world_input_terrain_file), dem.string());
  const fs::path copy = temp_file("dem_copy.npy", "not really a DEM, but bytes");
  EXPECT_EQ(world_input_paths(
                app, s, [&](const std::string &, const world_input &) { return copy.string(); })
                .at(world_input_terrain_file),
            copy.string())
      << "the same bytes anywhere";
  fs::remove(dem);
  fs::remove(copy);
}

TEST(WorldSpec, ABundlesManifestNamesItsWorldByItsIdentity) {
  if (!cvc::can_write_model_to_memory(".glb"))
    GTEST_SKIP() << "no glb writer in this build";
  cvc::app app;
  generated_world_params p = small_params();
  p.half_m = 80.0;
  p.trees = 4;
  p.rocks = 2;
  p.buildings = 4;
  const world_spec s = world_spec_of(p);
  const generated_world w = generate_world(app, s);
  const world_digest_result d = world_digest(w);
  const city_bundle_files named = generated_world_bundle(app, w, s, d);
  const city_bundle_files plain = generated_world_bundle(app, w, "4.0.13");
  EXPECT_EQ(city_bundle_hash(named), city_bundle_hash(plain)) << "the content hash is unchanged";
  const std::string manifest = *named.at("world.json");
  EXPECT_NE(manifest.find("\"version\": " + std::to_string(generated_world_version) + ","),
            std::string::npos)
      << "the output version, an integer: " << manifest.substr(0, 400);
  EXPECT_NE(plain.at("world.json")->find("\"version\": \"4.0.13\""), std::string::npos)
      << "an older bundle's text stays text";
  // Read back: the spec (its id the manifest's), the id and the digest.
  const city_bundle b = load_city_bundle(app, city_bundle_memory_reader(named), "named");
  EXPECT_EQ(b.generator.version, std::to_string(generated_world_version));
  EXPECT_EQ(b.generator.id, world_id(s));
  EXPECT_EQ(b.generator.digest, d.digest);
  ASSERT_FALSE(b.generator.spec.empty());
  EXPECT_EQ(world_id(world_spec_from_json(b.generator.spec)), world_id(s));
  const city_bundle old = load_city_bundle(app, city_bundle_memory_reader(plain), "plain");
  EXPECT_TRUE(old.generator.spec.empty() && old.generator.id.empty() &&
              old.generator.digest.empty());
}

namespace {

// The coastal town's assets as catalog entries without files (placement reads their extents).
void add_coastal_assets(cvc::app &app) {
  struct model {
    const char *name;
    model_kind kind;
    double half_x, half_y, height;
  };
  for (const model &m : {model{"BrickCornerShop", model_kind::building, 4.5, 6.4, 8.0},
                         model{"Brownstone", model_kind::building, 6.1, 7.8, 16.0},
                         model{"ModernOffice", model_kind::building, 14.5, 8.3, 18.0},
                         model{"OakTree", model_kind::tree, 5.2, 4.4, 10.0},
                         model{"YoungOakTree", model_kind::tree, 4.6, 2.9, 10.0}}) {
    model_asset a;
    a.name = m.name;
    a.kind = m.kind;
    a.half_x = m.half_x;
    a.half_y = m.half_y;
    a.height = m.height;
    a.lods.push_back({std::string(m.name) + ".glb", 1000, 0.0, 0});
    model_catalog_of(app).add(a);
  }
}

} // namespace

TEST(WorldSpec, AThemesCatalogAssetsAreInputs) {
  cvc::app app;
  model_catalog_of(app).clear(); // what a scan found stays out of it: these five alone
  add_coastal_assets(app);
  const std::map<std::string, world_input> in = theme_asset_inputs(app, "coastal_town");
  ASSERT_EQ(in.size(), 5u);
  ASSERT_EQ(in.count("theme_asset:OakTree"), 1u);
  model_asset oak;
  ASSERT_TRUE(model_catalog_of(app).find("OakTree", oak));
  EXPECT_EQ(theme_asset_bytes(oak),
            "{\"base_z\":0,\"centre_x\":0,\"centre_y\":0,\"half_x\":5.2,\"half_y\":4.4,"
            "\"height\":10,\"kind\":\"tree\",\"name\":\"OakTree\"}");
  EXPECT_TRUE(theme_asset_inputs(app, "").empty());
  EXPECT_TRUE(theme_asset_inputs(app, "no_such_theme").empty());

  generated_world_params p = small_params();
  p.half_m = 120.0;
  p.buildings = 20;
  p.theme = "coastal_town";
  const world_spec s = world_spec_of(p, in);
  EXPECT_NO_THROW(world_input_paths(app, s)) << "this host has the spec's assets";
  // Another host whose oak is another size: refused by name.
  {
    cvc::app other;
    model_catalog_of(other).clear();
    add_coastal_assets(other);
    oak.half_x = 6.0;
    model_catalog_of(other).add(oak);
    try {
      world_input_paths(other, s);
      ADD_FAILURE() << "another oak made the world";
    } catch (const std::invalid_argument &e) {
      EXPECT_NE(std::string(e.what()).find("'theme_asset:OakTree'"), std::string::npos) << e.what();
    }
  }
  // One that has no oak: refused by name.
  {
    cvc::app other;
    model_catalog_of(other).clear();
    add_coastal_assets(other);
    world_spec t = s;
    t.inputs["theme_asset:PalmTree"] = in.at("theme_asset:OakTree");
    EXPECT_THROW(world_input_paths(other, t), std::invalid_argument) << "no palm here";
  }
  // One that has an asset the spec's world was made without: refused, never another world.
  {
    cvc::app other;
    model_catalog_of(other).clear();
    add_coastal_assets(other);
    model_asset palm = oak;
    palm.name = "PalmTree";
    model_catalog_of(other).add(palm);
    try {
      world_input_paths(other, s);
      ADD_FAILURE() << "an extra palm made the world";
    } catch (const std::invalid_argument &e) {
      EXPECT_NE(std::string(e.what()).find("made without it"), std::string::npos) << e.what();
    }
  }
}
