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

// World families, splits and sealed sets (docs/roadmap/WORLD_IDENTITY.md section 7, WI4): a
// family's canonical bytes, id and member ids are fixed text (computed outside libcvc, so the same
// on every platform), a member's spec reads back as itself, ranges are kept and members differ, a
// split's roles never share a world, and a sealed manifest opens once per campaign, logged.

#include <cmath>
#include <cvc/state/state_blob_store.h>
#include <cvc/world/world_family.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <set>
#include <string>

namespace {

namespace fs = std::filesystem;
using namespace cvc::world;

// The test family as a person writes it: whitespace, keys in any order, decimals as they come.
const char *const kFamily = R"({
  "format": "cvc.world_family/1",
  "seeds": [1, 1000],
  "generator": {"name": "generated_world", "version": 1},
  "base": {"half_m": 160.0, "trees": 40, "rocks": 12},
  "ranges": {
    "water_level_m": {"choice": [-4, 0, 1.250]},
    "amp_m": {"step": [10.0, 60, 2.50]},
    "buildings": {"int": [0, 48]},
    "preset": {"choice": ["standard", "urban", "forest"]}
  },
  "inputs": {"building_library": {
    "sha256": "4c8893770ee7f00e0f92d4f6a91f3da3c392c66cabe129a4fdab62d338085376",
    "uri": "libs/test.glb"}}
})";

// Its canonical bytes, id and member ids, computed outside libcvc (Python's hashlib over the
// bytes world_family.h documents, the draw in Python integers; the input's SHA-256 is that of
// "family test library").
const char *const kCanonical =
    "{\"base\":{\"cell_m\":5,\"city\":\"districts\",\"edge\":\"wall\",\"half_m\":160,"
    "\"max_terrain_n\":2049,\"ontology\":\"merged_default\",\"raster_n\":385,\"rocks\":12,"
    "\"terrain\":\"fbm\",\"theme\":\"\",\"tree_gen\":5,\"trees\":40,\"waterline_sliver_m\":0.5},"
    "\"format\":\"cvc.world_family/1\",\"generator\":{\"name\":\"generated_world\",\"version\":1},"
    "\"inputs\":{\"building_library\":{\"sha256\":"
    "\"4c8893770ee7f00e0f92d4f6a91f3da3c392c66cabe129a4fdab62d338085376\"}},"
    "\"ranges\":{\"amp_m\":{\"step\":[10,60,2.5]},\"buildings\":{\"int\":[0,48]},"
    "\"preset\":{\"choice\":[\"standard\",\"urban\",\"forest\"]},"
    "\"water_level_m\":{\"choice\":[-4,0,1.25]}},\"seeds\":[1,1000]}";
const char *const kFamilyId = "aa12ddf63455873e4e49efe7c6379a6143a1581f8ec76470950cd43cddbd6895";
// Member 1: amp_m 37.5, buildings 30, preset standard, water_level_m -4.
const char *const kMember1 =
    "{\"format\":\"cvc.world_spec/1\",\"generator\":{\"name\":\"generated_world\",\"version\":1},"
    "\"inputs\":{\"building_library\":{\"sha256\":"
    "\"4c8893770ee7f00e0f92d4f6a91f3da3c392c66cabe129a4fdab62d338085376\"}},"
    "\"params\":{\"amp_m\":37.5,\"buildings\":30,\"cell_m\":5,\"city\":\"districts\","
    "\"edge\":\"wall\",\"half_m\":160,\"max_terrain_n\":2049,\"ontology\":\"merged_default\","
    "\"preset\":\"standard\",\"raster_n\":385,\"rocks\":12,\"terrain\":\"fbm\",\"theme\":\"\","
    "\"tree_gen\":5,\"trees\":40,\"water_level_m\":-4,\"waterline_sliver_m\":0.5},\"seed\":1}";
const std::pair<std::uint64_t, const char *> kMemberIds[] = {
    {1, "b730d3f52d9fa80f0817fbd8a5d95ba9958dc7800d748c24458aa6a84558eeec"},
    {2, "1e2f8139423fd1d6cfff9a397e7ec3d87080e3148c83986e1c1bac6790a97bfc"},
    {3, "37959d311668f09cb4881c84b3a433f2eab62380b28d2ec4265581b352b7b531"},
    {500, "334ccc0c8721732caabd8e438f504d3a35621bb34d1b4508384dae1dc41639b6"},
    {1000, "511106cbcf67cd82aff92ae2151fad2a89938c821e9b7b8154b61c67597003f0"},
};

std::string replaced(std::string text, const std::string &from, const std::string &to) {
  const std::size_t at = text.find(from);
  EXPECT_NE(at, std::string::npos) << from;
  if (at != std::string::npos)
    text.replace(at, from.size(), to);
  return text;
}

std::string sha256_of(const std::string &s) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(s.data()), s.size());
}

// A directory of its own, removed (read-only files and all) when done.
struct temp_dir {
  fs::path path;
  explicit temp_dir(const std::string &name)
      : path(fs::temp_directory_path() / ("world_family_test_" + name)) {
    clear();
    fs::create_directories(path);
  }
  ~temp_dir() { clear(); }
  void clear() {
    std::error_code ec;
    if (!fs::exists(path, ec))
      return;
    for (const auto &e : fs::recursive_directory_iterator(path, ec))
      fs::permissions(e.path(), fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(path, ec);
  }
};

} // namespace

TEST(WorldFamily, CanonicalBytesIdAndMemberIdsAreFixedText) {
  const world_family f = world_family::from_json(kFamily);
  EXPECT_EQ(f.canonical(), kCanonical);
  EXPECT_EQ(f.id(), kFamilyId);
  EXPECT_EQ(sha256_of(kCanonical), kFamilyId);
  EXPECT_EQ(world_spec_canonical(f.member(1)), kMember1);
  for (const auto &[i, id] : kMemberIds)
    EXPECT_EQ(f.member_id(i), id) << "member " << i;
  // The canonical bytes read back as the same family; the URI is a hint, not identity.
  EXPECT_EQ(world_family::from_json(kCanonical).id(), kFamilyId);
  EXPECT_NE(f.json().find("libs/test.glb"), std::string::npos);
  EXPECT_EQ(world_family::from_json(f.json()).canonical(), kCanonical);
  EXPECT_EQ(world_family::from_json(replaced(kFamily, "libs/test.glb", "elsewhere.glb")).id(),
            kFamilyId);
}

TEST(WorldFamily, AMemberSpecRoundTrips) {
  const world_family f = world_family::from_json(kFamily);
  const world_spec s = f.member(17);
  EXPECT_EQ(s.params.seed, 17u);
  EXPECT_EQ(s.generator, "generated_world");
  EXPECT_EQ(s.version, 1);
  ASSERT_TRUE(s.inputs.count(world_input_building_library));
  EXPECT_EQ(s.inputs.at(world_input_building_library).uri, "libs/test.glb");
  const world_spec back = world_spec_from_json(world_spec_json(s));
  EXPECT_EQ(world_spec_canonical(back), world_spec_canonical(s));
  EXPECT_EQ(world_id(back), f.member_id(17));
  world_spec again = world_spec_of(world_params_of(s), s.inputs);
  again.version = s.version; // the family's: world_spec_of stamps this build's
  EXPECT_EQ(world_id(again), world_id(s)) << "a member's params make the same spec";
}

TEST(WorldFamily, RangesAreKeptAndMembersDiffer) {
  const world_family f = world_family::from_json(kFamily);
  std::set<std::string> ids;
  std::set<double> amps, waters;
  std::set<int> buildings;
  std::set<std::string> presets;
  for (std::uint64_t i = 1; i <= 400; ++i) {
    const world_spec s = f.member(i);
    const generated_world_params &p = s.params;
    EXPECT_EQ(p.seed, i);
    EXPECT_EQ(p.half_m, 160.0);
    EXPECT_EQ(p.trees, 40);
    EXPECT_EQ(p.rocks, 12);
    EXPECT_GE(p.amp_m, 10.0);
    EXPECT_LE(p.amp_m, 60.0);
    const long long amp_q = std::llround(p.amp_m * 1e6);
    EXPECT_EQ((amp_q - 10000000) % 2500000, 0) << p.amp_m << " is on the step";
    EXPECT_GE(p.buildings, 0);
    EXPECT_LE(p.buildings, 48);
    const std::string preset = world_preset_name(p.preset);
    EXPECT_TRUE(preset == "standard" || preset == "urban" || preset == "forest") << preset;
    EXPECT_TRUE(p.water_level_m == -4.0 || p.water_level_m == 0.0 || p.water_level_m == 1.25);
    amps.insert(p.amp_m);
    buildings.insert(p.buildings);
    presets.insert(preset);
    waters.insert(p.water_level_m);
    ids.insert(world_id(s));
  }
  EXPECT_EQ(ids.size(), 400u) << "every member is its own world";
  EXPECT_EQ(amps.size(), 21u) << "every step drawn";
  EXPECT_EQ(presets.size(), 3u);
  EXPECT_EQ(waters.size(), 3u);
  EXPECT_GE(buildings.size(), 45u);
  EXPECT_EQ(f.draw(9, "amp_m"), f.draw(9, "amp_m"));
  EXPECT_THROW(f.member(0), std::out_of_range);
  EXPECT_THROW(f.member(1001), std::out_of_range);
  EXPECT_THROW(f.draw(1, "trees"), std::invalid_argument) << "not ranged";
}

TEST(WorldFamily, TheReaderIsStrict) {
  const auto refuses = [](const std::string &text, const std::string &why) {
    try {
      world_family::from_json(text);
      ADD_FAILURE() << "read: " << why;
    } catch (const std::invalid_argument &e) {
      SCOPED_TRACE(e.what());
    }
  };
  const std::string f = kFamily;
  refuses(replaced(f, "\"trees\": 40", "\"trees\": 40, \"seed\": 3"), "the seed in base");
  refuses(replaced(f, "\"trees\": 40", "\"trees\": 40, \"amp_m\": 3"), "base and ranged");
  refuses(replaced(f, "\"trees\": 40", "\"trees\": 40, \"trees\": 41"), "a key twice");
  refuses(replaced(f, "\"buildings\": {\"int\"",
                   "\"seed\": {\"int\": [1, 2]}, \"buildings\": {\"int\""),
          "the seed ranged");
  refuses(replaced(f, "\"buildings\": {\"int\"",
                   "\"rockz\": {\"int\": [1, 2]}, \"buildings\": {\"int\""),
          "a parameter the spec does not know");
  refuses(replaced(f, "[10.0, 60, 2.50]", "[10, 60, 3]"), "hi - lo not a whole number of steps");
  refuses(replaced(f, "[10.0, 60, 2.50]", "[10, 60, 0]"), "a zero step");
  refuses(replaced(f, "[10.0, 60, 2.50]", "[60, 10, 2.5]"), "a reversed step");
  refuses(replaced(f, "[10.0, 60, 2.50]", "[1e1, 60, 2.5]"), "an exponent");
  refuses(replaced(f, "[10.0, 60, 2.50]", "[10, 60, 0.0000001]"), "finer than a millionth");
  refuses(replaced(replaced(f, "\"half_m\": 160.0, ", ""),
                   "\"amp_m\": {\"step\": [10.0, 60, 2.50]}",
                   "\"half_m\": {\"step\": [20, 100, 10]}"),
          "half_m under the spec's clamp");
  refuses(replaced(f, "{\"int\": [0, 48]}", "{\"step\": [0, 10, 0.5]}"),
          "a fraction of a building");
  refuses(replaced(f, "{\"int\": [0, 48]}", "{\"int\": [48, 0]}"), "a reversed int");
  refuses(replaced(f, "{\"int\": [0, 48]}", "{\"int\": [0, 48], \"step\": [0, 48, 1]}"),
          "two kinds");
  refuses(replaced(f, "\"choice\": [\"standard\"", "\"choice\": [\"downtown\""),
          "an unknown preset");
  refuses(replaced(f, "\"choice\": [\"standard\", \"urban\"", "\"choice\": [\"urban\", \"urban\""),
          "a choice twice");
  refuses(replaced(f, "[-4, 0, 1.250]", "[-4, 0, 0.0]"), "a choice twice, as the spec writes it");
  refuses(replaced(f, "[-4, 0, 1.250]", "[]"), "no choice");
  refuses(replaced(f, "\"buildings\": {\"int\"",
                   "\"theme\": {\"int\": [1, 2]}, \"buildings\": {\"int\""),
          "a number for a name");
  refuses(replaced(f, "[1, 1000]", "[1000, 1]"), "seeds backwards");
  refuses(replaced(f, "[1, 1000]", "[1, 2, 3]"), "seeds of three");
  refuses(replaced(f, "\"4c88", "\"4C88"), "a malformed SHA-256");
  refuses(replaced(f, "cvc.world_family/1", "cvc.world_family/2"), "another format");
  refuses(replaced(f, "\"seeds\"", "\"sedes\": 1, \"seeds\""), "an unknown key");
  refuses(replaced(f, "\"rocks\": 12}", "\"rocks\": 12"), "not JSON");

  // An int range on a real parameter gives whole values, and a step on a count whole steps.
  const world_family g = world_family::from_json(
      replaced(replaced(f, "{\"int\": [0, 48]}", "{\"step\": [0, 48, 4]}"),
               "\"amp_m\": {\"step\": [10.0, 60, 2.50]}", "\"amp_m\": {\"int\": [10, 60]}"));
  EXPECT_EQ(g.ranges().at("buildings").count(), 13u);
  EXPECT_EQ(g.ranges().at("amp_m").count(), 51u);
  EXPECT_EQ(g.member(5).params.buildings % 4, 0);
}

namespace {

const char *const kSplit = R"({"format": "cvc.world_split/1",
  "family": "aa12ddf63455873e4e49efe7c6379a6143a1581f8ec76470950cd43cddbd6895",
  "roles": {"train": [[41, 300], [1, 40]],
            "validation": [[301, 340], "1111111111111111111111111111111111111111111111111111111111111111"],
            "test": "sealed:2222222222222222222222222222222222222222222222222222222222222222"}})";

} // namespace

TEST(WorldSplit, RolesNeverShareAWorld) {
  const world_split s = world_split_from_json(kSplit);
  EXPECT_EQ(world_split_canonical(s),
            "{\"family\":\"aa12ddf63455873e4e49efe7c6379a6143a1581f8ec76470950cd43cddbd6895\","
            "\"format\":\"cvc.world_split/1\",\"roles\":{\"test\":\"sealed:"
            "2222222222222222222222222222222222222222222222222222222222222222\","
            "\"train\":[[1,300]],\"validation\":[[301,340],"
            "\"1111111111111111111111111111111111111111111111111111111111111111\"]}}")
      << "ranges sorted and joined";
  EXPECT_EQ(world_split_id(s), sha256_of(world_split_canonical(s)));
  EXPECT_EQ(world_split_id(world_split_from_json(world_split_canonical(s))), world_split_id(s));
  EXPECT_EQ(world_split_count(s, "train"), 300u);
  EXPECT_EQ(world_split_count(s, "validation"), 41u);
  EXPECT_EQ(s.roles.at("test").sealed, std::string(64, '2'));

  const world_family f = world_family::from_json(kFamily);
  const std::vector<std::string> train = world_split_members(s, "train", &f);
  const std::vector<std::string> validation = world_split_members(s, "validation", &f);
  ASSERT_EQ(train.size(), 300u);
  ASSERT_EQ(validation.size(), 41u);
  EXPECT_EQ(train[0], f.member_id(1));
  EXPECT_EQ(validation[0], f.member_id(301));
  EXPECT_EQ(validation[40], std::string(64, '1'));
  std::set<std::string> seen(train.begin(), train.end());
  for (const std::string &id : validation)
    EXPECT_TRUE(seen.insert(id).second) << id << " is in train and validation";
  world_split_check(s, f);

  EXPECT_THROW(world_split_members(s, "test", &f), std::invalid_argument) << "sealed";
  EXPECT_THROW(world_split_members(s, "train"), std::invalid_argument) << "needs its family";
  EXPECT_THROW(world_split_members(s, "holdout", &f), std::invalid_argument) << "no such role";
  const world_family other = world_family::from_json(replaced(kFamily, "[1, 1000]", "[1, 1001]"));
  EXPECT_THROW(world_split_members(s, "train", &other), std::invalid_argument) << "another family";

  const auto refuses = [](const std::string &text, const std::string &why) {
    EXPECT_THROW(world_split_from_json(text), std::invalid_argument) << why;
  };
  const std::string t = kSplit;
  refuses(replaced(t, "[[301, 340]", "[[300, 340]"), "index 300 in train and validation");
  refuses(replaced(t, "[[41, 300], [1, 40]]", "[[41, 300], [1, 41]]"), "an index twice in a role");
  refuses(
      replaced(t, "[[41, 300], [1, 40]]",
               "[[1, 300], \"1111111111111111111111111111111111111111111111111111111111111111\"]"),
      "a world id in two roles");
  refuses(
      replaced(t,
               "\"family\": \"aa12ddf63455873e4e49efe7c6379a6143a1581f8ec76470950cd43cddbd6895\",",
               ""),
      "ranges without a family");
  refuses(replaced(t, "\"sealed:2222", "\"sealed:222"), "a short digest");
  refuses(replaced(t, "\"train\":", "\"Train\":"), "a role name");
  refuses(replaced(t, "[[41, 300], [1, 40]]", "[]"), "an empty role");
  refuses(replaced(t, "[[41, 300], [1, 40]]", "[[300, 41]]"), "a reversed range");
  refuses(replaced(t, "\"1111", "\"111"), "a world id prefix");

  // A listed id that is a member some range holds is in two roles.
  const world_split dup = world_split_from_json(
      replaced(t, "\"1111111111111111111111111111111111111111111111111111111111111111\"",
               "\"" + f.member_id(7) + "\""));
  EXPECT_THROW(world_split_check(dup, f), std::invalid_argument);
  const world_split past = world_split_from_json(replaced(t, "[[301, 340]", "[[301, 1340]"));
  EXPECT_THROW(world_split_check(past, f), std::invalid_argument) << "past the family's seeds";
}

TEST(SealedStore, ASecondOpenForACampaignIsRefusedAndLogged) {
  const world_family f = world_family::from_json(kFamily);
  const std::string manifest =
      "{\"format\": \"cvc.world_manifest/1\", \"worlds\": [\n"
      "  {\"id\": \"" +
      f.member_id(3) + "\", \"spec\": " + world_spec_json(f.member(3)) +
      ", \"payload\": {\"pairs\": [[[0, 0], [10.5, -3]], [[1, 2], [3, 4]]]}},\n"
      "  {\"id\": \"" +
      f.member_id(4) + "\", \"payload\": \"anything\"}]}\n";
  ASSERT_EQ(world_manifest_read(manifest).size(), 2u);
  EXPECT_TRUE(world_manifest_read(manifest)[0].spec.has_value());

  temp_dir dir("store");
  sealed_store store(dir.path.string());
  const std::string digest = store.seal(manifest);
  EXPECT_EQ(digest, sha256_of(manifest)) << "the manifest's bytes, as given";
  EXPECT_EQ(store.seal(manifest), digest) << "sealing it again";
  EXPECT_TRUE(store.has(digest));
  EXPECT_TRUE(store.log().empty());

  sealed_store::open_request who;
  who.campaign = "campaign-a";
  who.user = "tester";
  who.host = "testhost";
  who.time = "2026-12-05T12:00:00Z";
  EXPECT_EQ(store.open(digest, who), manifest);
  who.time = "2026-12-05T12:05:00Z";
  try {
    store.open(digest, who);
    ADD_FAILURE() << "a second open for campaign-a";
  } catch (const sealed_open_refused &e) {
    EXPECT_NE(std::string(e.what()).find("2026-12-05T12:00:00Z"), std::string::npos) << e.what();
  }
  std::vector<sealed_open_entry> log = store.log();
  ASSERT_EQ(log.size(), 2u) << "both attempts";
  EXPECT_EQ(log[0].outcome, "opened");
  EXPECT_EQ(log[0].campaign, "campaign-a");
  EXPECT_EQ(log[0].digest, digest);
  EXPECT_EQ(log[0].user, "tester");
  EXPECT_EQ(log[0].host, "testhost");
  EXPECT_EQ(log[0].time, "2026-12-05T12:00:00Z");
  EXPECT_EQ(log[1].outcome, "refused");
  EXPECT_EQ(log[1].time, "2026-12-05T12:05:00Z");

  who.again = true;
  EXPECT_EQ(store.open(digest, who), manifest);
  EXPECT_EQ(store.open(digest, "campaign-b"), manifest) << "another campaign's first";
  log = store.log();
  ASSERT_EQ(log.size(), 4u);
  EXPECT_EQ(log[2].outcome, "again");
  EXPECT_EQ(log[3].outcome, "opened");
  EXPECT_EQ(log[3].campaign, "campaign-b");
  EXPECT_FALSE(log[3].time.empty()) << "this host's time";

  EXPECT_THROW(store.open(std::string(64, '3'), "campaign-a"), std::invalid_argument);
  EXPECT_THROW(store.open("abc", "campaign-a"), std::invalid_argument);
  EXPECT_THROW(store.open(digest, ""), std::invalid_argument);
  EXPECT_EQ(store.log().size(), 4u) << "no open, no line";

  // A sealed manifest whose bytes change no longer opens.
  const fs::path sealed = dir.path / "sealed" / (digest + ".json");
  fs::permissions(sealed, fs::perms::owner_write, fs::perm_options::add);
  std::ofstream(sealed, std::ios::binary | std::ios::app) << " ";
  EXPECT_THROW(store.open(digest, "campaign-c"), std::invalid_argument);
}

TEST(SealedStore, AManifestIsChecked) {
  const world_family f = world_family::from_json(kFamily);
  temp_dir dir("manifests");
  sealed_store store(dir.path.string());
  const std::string a = f.member_id(1), b = f.member_id(2);
  const auto refuses = [&](const std::string &m, const std::string &why) {
    EXPECT_THROW(store.seal(m), std::invalid_argument) << why;
  };
  refuses("{\"format\":\"cvc.world_manifest/1\",\"worlds\":[]}", "no worlds");
  refuses("{\"format\":\"cvc.world_manifest/1\",\"worlds\":[{\"id\":\"" + a + "\"},{\"id\":\"" + a +
              "\"}]}",
          "a world twice");
  refuses("{\"format\":\"cvc.world_manifest/1\",\"worlds\":[{\"id\":\"" + a +
              "\",\"spec\":" + world_spec_json(f.member(2)) + "}]}",
          "a spec that is another world");
  refuses("{\"format\":\"cvc.world_manifest/1\",\"worlds\":[{\"id\":\"" + a + "\",\"pairs\":[]}]}",
          "an unknown key (a payload goes in payload)");
  refuses("{\"format\":\"cvc.world_manifest/2\",\"worlds\":[{\"id\":\"" + a + "\"}]}",
          "another format");
  refuses("{\"format\":\"cvc.world_manifest/1\",\"worlds\":[{\"id\":\"" + a.substr(0, 12) + "\"}]}",
          "a short id");
  EXPECT_EQ(store
                .seal("{\"format\":\"cvc.world_manifest/1\",\"worlds\":[{\"id\":\"" + b +
                      "\",\"payload\":null}]}")
                .size(),
            64u);
}
