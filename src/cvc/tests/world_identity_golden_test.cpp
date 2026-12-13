/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// world_identity_golden_test: a world's spec makes the same bits on every platform
// (docs/roadmap/WORLD_IDENTITY.md section 4.4, WI2).
//
// A list of small specs (160-300 m: the fbm relief and a DEM, the districts city and none, every
// preset, every edge, a theme, with and without a building library) and, for each, its canonical
// spec, its id and its digest layer by layer, recorded in tests/data/world_identity_golden.json.
// Checking (`world_identity_golden_test [GOLDEN]`) generates each world and requires the same
// spec, id and digests: natively under ctest on Linux, Windows and macOS, and under node as wasm
// and wasm-mt (ci.yml's world-wasm job). A layer that differs is named, so a mismatch says where
// a platform's arithmetic left the others.
//
// Re-recording is one command, `world_identity_golden_test --record [GOLDEN]` (or the
// world_identity_goldens build target), and belongs in the PR that changes the generator's output:
// that PR also bumps generated_world_version and says why in WORLD_IDENTITY.md's changelog
// (section 11). The file records the version it was made at; a build of another version fails
// until the goldens are recorded again.
//
// The inputs (a tiny building library and a tiny DEM) are committed beside the goldens and made
// by tests/data/world_identity_inputs.py. The theme's model assets are catalog entries made here,
// with no files: placing them reads only their bounds. The themed case's spec names them as inputs
// (theme_asset_inputs, WORLD_IDENTITY.md F8), as every host's spec of a themed world does. A build
// with no model loader (no Assimp: the single-threaded wasm build) cannot read the building
// library; it checks every other case and says which it left out.
//
// It also checks libcvc's own families (world_family_golden.h, NAV_RUN_COLLECTIONS.md section
// 6.1): each name's id, its file's bytes and some members' ids, so every host is shown to carry the
// same families.
//
// A plain main(), not googletest: googletest has no wasm build. Exit codes: 0 when every case it
// can check matches, 1 on a mismatch or a bad file, 2 on a usage error.

#include "world_family_golden.h"

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/world/generated_world.h>
#include <cvc/world/model_assets.h>
#include <cvc/world/world_family.h>
#include <cvc/world/world_spec.h>
#include <exception>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace cvc::world;

namespace {

constexpr const char *kFormat = "cvc.world_identity_golden/1";
constexpr const char *kLibrary = "world_identity_buildings.glb";
constexpr const char *kDem = "world_identity_dem.npy";

#ifdef CVC_ENABLE_ASSIMP
constexpr bool kReadsModels = true;
#else
constexpr bool kReadsModels = false;
#endif

struct golden_case {
  std::string name;
  generated_world_params p;
  bool library = false; // the building library as an input
};

// The base every case changes: small and quick (a coarse raster, young trees).
generated_world_params base(std::uint64_t seed, double half_m) {
  generated_world_params p;
  p.seed = seed;
  p.half_m = half_m;
  p.trees = 60;
  p.rocks = 16;
  p.buildings = 30;
  p.tree_gen = 4;
  p.amp_m = 25.0;
  p.water_level_m = -2.0;
  p.raster_n = 161;
  return p;
}

std::vector<golden_case> cases(const std::string &dir) {
  std::vector<golden_case> v;
  {
    golden_case c{"standard_wall", base(7, 200.0)};
    v.push_back(c);
    c.name = "standard_wall_library";
    c.library = true;
    v.push_back(c);
  }
  {
    golden_case c{"forest_no_city_no_edge", base(11, 160.0)};
    c.p.preset = int(world_preset::forest);
    c.p.city = "none";
    c.p.edge = int(world_edge::none);
    c.p.trees = 140;
    c.p.rocks = 40;
    c.p.ontology = 1; // soft_vegetation
    v.push_back(c);
  }
  {
    golden_case c{"urban_shore", base(23, 300.0)};
    c.p.preset = int(world_preset::urban);
    c.p.edge = int(world_edge::shore);
    c.p.buildings = 70;
    c.p.amp_m = 10.0;
    c.p.water_level_m = 0.0;
    c.p.raster_n = 385; // the default raster, once
    v.push_back(c);
  }
  {
    golden_case c{"sparse_wall_strict", base(31, 240.0)};
    c.p.preset = int(world_preset::sparse);
    c.p.amp_m = 22.0;
    c.p.ontology = 2; // strict_water_mud
    c.p.cell_m = 4.0;
    c.p.waterline_sliver_m = 0.0;
    v.push_back(c);
  }
  {
    golden_case c{"island_shore", base(43, 300.0)};
    c.p.preset = int(world_preset::island);
    c.p.edge = int(world_edge::shore);
    c.p.amp_m = 20.0;
    c.p.water_level_m = 0.0;
    v.push_back(c);
  }
  {
    golden_case c{"dem_no_edge_library", base(5, 200.0)};
    c.p.terrain = "dem";
    c.p.terrain_file = dir + "/" + kDem;
    c.p.edge = int(world_edge::none);
    c.p.amp_m = 30.0;
    c.library = true;
    v.push_back(c);
  }
  {
    golden_case c{"themed_port_shore", base(13, 300.0)};
    c.p.preset = int(world_preset::urban);
    c.p.edge = int(world_edge::shore);
    c.p.theme = "port_town";
    c.p.trees = 120;
    c.p.buildings = 50;
    c.p.amp_m = 30.0;
    c.p.water_level_m = 0.0;
    v.push_back(c);
  }
  return v;
}

// The port_town theme's assets as catalog entries without files (their packaged bounds, rounded):
// what a host with them installed has. The app's catalog is cleared first, so what is installed
// on this host does not enter the world.
void add_theme_assets(cvc::app &app) {
  struct entry {
    const char *name;
    model_kind kind;
    double half_x, half_y, height;
  };
  const entry kAssets[] = {{"BrickCornerShop", model_kind::building, 4.46, 6.43, 8.0},
                           {"Brownstone", model_kind::building, 6.09, 7.77, 16.0},
                           {"ModernOffice", model_kind::building, 14.47, 8.28, 18.0},
                           {"OakTree", model_kind::tree, 5.22, 4.36, 10.0},
                           {"YoungOakTree", model_kind::tree, 4.6, 2.88, 10.0},
                           {"PalmTree", model_kind::tree, 2.99, 2.95, 8.0},
                           {"ShippingContainer", model_kind::prop, 3.03, 1.25, 2.6}};
  model_catalog &c = model_catalog_of(app);
  c.clear();
  for (const entry &e : kAssets) {
    model_asset a;
    a.name = e.name;
    a.kind = e.kind;
    a.half_x = e.half_x;
    a.half_y = e.half_y;
    a.height = e.height;
    a.lods.push_back(model_lod{std::string(e.name) + ".glb", 1000, 0.0, 0});
    c.add(a);
  }
}

world_spec spec_of(cvc::app &app, const golden_case &c, const std::string &dir) {
  std::map<std::string, world_input> inputs = theme_asset_inputs(app, c.p.theme);
  if (c.library)
    inputs[world_input_building_library] = file_input(dir + "/" + kLibrary);
  return world_spec_of(c.p, inputs);
}

std::string dir_of(const std::string &path) {
  const std::size_t s = path.find_last_of("/\\");
  return s == std::string::npos ? std::string(".") : path.substr(0, s);
}

std::string quoted(const std::string &s) {
  std::string o = "\"";
  for (const char ch : s) {
    if (ch == '"' || ch == '\\')
      o += '\\';
    o += ch;
  }
  return o + "\"";
}

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

int record(const std::string &path) {
  const std::string dir = dir_of(path);
  cvc::app app;
  add_theme_assets(app);
  std::ostringstream o;
  o << "{\n  \"format\": " << quoted(kFormat) << ",\n"
    << "  \"about\": \"world_identity_golden_test's specs and the digests every platform must "
       "make from them (docs/roadmap/WORLD_IDENTITY.md section 4.4). Re-record with "
       "world_identity_golden_test --record, in the PR that bumps generated_world_version.\",\n"
    << "  \"generator\": \"generated_world\",\n"
    << "  \"version\": " << generated_world_version << ",\n"
    << "  \"inputs\": {" << quoted(kLibrary) << ": "
    << quoted(file_input(dir + "/" + kLibrary).sha256) << ", " << quoted(kDem) << ": "
    << quoted(file_input(dir + "/" + kDem).sha256) << "},\n"
    << "  \"cases\": [";
  bool first = true;
  for (const golden_case &c : cases(dir)) {
    if (c.library && !kReadsModels)
      throw std::runtime_error("recording needs a build that reads glb (Assimp): case " + c.name);
    const auto t0 = std::chrono::steady_clock::now();
    const world_spec s = spec_of(app, c, dir);
    const generated_world w = generate_world(app, s);
    const world_digest_result d = world_digest(w);
    // What the world holds, so a reader sees each case makes what its name says (and a case
    // that stops doing so is not recorded).
    const std::string counts = "{\"districts\": " + std::to_string(w.districts) +
                               ", \"streets\": " + std::to_string(w.streets.segments.size()) +
                               ", \"buildings\": " + std::to_string(w.building_count) +
                               ", \"archetypes\": " + (w.archetypes ? "true" : "false") +
                               ", \"models\": " + std::to_string(w.models.size()) +
                               ", \"props_points\": " + std::to_string(w.props.points().size()) +
                               ", \"waterline_slivers\": " + std::to_string(w.waterline_slivers) +
                               "}";
    if (c.library != w.archetypes || (c.p.city == "none") != w.streets.segments.empty() ||
        (c.p.city != "none" && w.building_count == 0) || (!c.p.theme.empty() && w.models.empty()))
      throw std::runtime_error("case " + c.name + " does not make what it names: " + counts);
    std::printf("recorded %-24s %s  %.2f s  %s\n", c.name.c_str(), d.digest.substr(0, 16).c_str(),
                seconds_since(t0), counts.c_str());
    o << (first ? "\n" : ",\n") << "    {\n      \"name\": " << quoted(c.name) << ",\n"
      << "      \"spec\": " << quoted(world_spec_canonical(s)) << ",\n"
      << "      \"id\": " << quoted(world_id(s)) << ",\n"
      << "      \"made\": " << counts << ",\n"
      << "      \"digest\": " << quoted(d.digest) << ",\n      \"layers\": {";
    for (std::size_t k = 0; k < d.layers.size(); ++k)
      o << (k ? ", " : "") << quoted(d.layers[k].first) << ": " << quoted(d.layers[k].second);
    o << "}\n    }";
    first = false;
  }
  o << "\n  ]\n}\n";
  std::ofstream f(path, std::ios::binary);
  if (!(f << o.str()))
    throw std::runtime_error("cannot write " + path);
  std::printf("wrote %s\n", path.c_str());
  return 0;
}

// libcvc's own families: how many differ from world_family_golden.h.
int check_families() {
  const std::vector<std::string> names = world_family_names();
  const std::vector<golden::golden_family> pinned = golden::families();
  int failed = 0;
  if (names.size() != pinned.size()) {
    std::printf("FAIL families: %zu shipped, %zu pinned\n", names.size(), pinned.size());
    ++failed;
  }
  for (const golden::golden_family &g : pinned) {
    std::string why;
    try {
      const std::optional<std::string> text = world_family_text(g.name);
      const world_family f = world_family_named(g.name);
      if (!text || cvc::sha256_hex(reinterpret_cast<const unsigned char *>(text->data()),
                                   text->size()) != g.file_sha256)
        why = "its file's bytes";
      else if (f.id() != g.id)
        why = "id " + f.id();
      for (const auto &[i, id] : g.members)
        if (why.empty() && f.member_id(i) != id)
          why = "member " + std::to_string(i) + " " + f.member_id(i);
    } catch (const std::exception &e) {
      why = e.what();
    }
    std::printf("%s family %-16s %s\n", why.empty() ? "ok  " : "FAIL", g.name, why.c_str());
    failed += why.empty() ? 0 : 1;
  }
  return failed;
}

int check(const std::string &path) {
  namespace pt = boost::property_tree;
  const std::string dir = dir_of(path);
  pt::ptree g;
  pt::read_json(path, g);
  if (g.get<std::string>("format", "") != kFormat)
    throw std::runtime_error(path + " is not a " + kFormat + " file");
  const int version = g.get<int>("version", 0);
  if (version != generated_world_version) {
    std::printf("FAIL: the goldens are generated_world version %d; this build makes version %d. "
                "Record them again (world_identity_golden_test --record) in the PR that bumps "
                "the version.\n",
                version, generated_world_version);
    return 1;
  }
  std::map<std::string, const pt::ptree *> recorded;
  for (const auto &kv : g.get_child("cases"))
    recorded[kv.second.get<std::string>("name")] = &kv.second;

  cvc::app app;
  add_theme_assets(app);
  int checked = 0, failed = 0;
  std::vector<std::string> skipped;
  for (const golden_case &c : cases(dir)) {
    const auto it = recorded.find(c.name);
    if (it == recorded.end()) {
      std::printf("FAIL %s: not in %s (record the goldens again)\n", c.name.c_str(), path.c_str());
      ++failed;
      continue;
    }
    const pt::ptree &r = *it->second;
    if (c.library && !kReadsModels) {
      skipped.push_back(c.name);
      continue;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const world_spec s = spec_of(app, c, dir);
    ++checked;
    bool ok = true;
    if (world_spec_canonical(s) != r.get<std::string>("spec")) {
      std::printf("FAIL %s: the spec is not the recorded one\n  recorded %s\n  made     %s\n",
                  c.name.c_str(), r.get<std::string>("spec").c_str(),
                  world_spec_canonical(s).c_str());
      ok = false;
    } else if (world_id(s) != r.get<std::string>("id")) {
      std::printf("FAIL %s: id %s, recorded %s\n", c.name.c_str(), world_id(s).c_str(),
                  r.get<std::string>("id").c_str());
      ok = false;
    } else {
      const world_digest_result d = world_digest(generate_world(app, s));
      if (d.digest != r.get<std::string>("digest")) {
        std::printf("FAIL %s: digest %s, recorded %s; the layers that differ:\n", c.name.c_str(),
                    d.digest.c_str(), r.get<std::string>("digest").c_str());
        for (const auto &[layer, digest] : d.layers) {
          const std::string want = r.get<std::string>("layers." + layer, "");
          if (digest != want)
            std::printf("  %-10s %s, recorded %s\n", layer.c_str(), digest.c_str(), want.c_str());
        }
        ok = false;
      }
    }
    std::printf("%s %-24s %.2f s\n", ok ? "ok  " : "FAIL", c.name.c_str(), seconds_since(t0));
    failed += ok ? 0 : 1;
  }
  for (const std::string &n : skipped)
    std::printf("skipped %s: this build reads no glb (no Assimp), so not the building library\n",
                n.c_str());
  std::printf("%d of %d cases checked, %d failed, %zu skipped (generated_world version %d)\n",
              checked, int(recorded.size()), failed, skipped.size(), generated_world_version);
  const int families_failed = check_families();
  return failed || families_failed ? 1 : 0;
}

} // namespace

int main(int argc, char **argv) {
  bool rec = false;
  std::string path = CVC_WORLD_IDENTITY_GOLDEN;
  int positional = 0;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--record") == 0) {
      rec = true;
    } else if (argv[i][0] == '-' || positional++ > 0) {
      std::fprintf(stderr, "usage: world_identity_golden_test [--record] [GOLDEN.json]\n");
      return 2;
    } else {
      path = argv[i];
    }
  }
  try {
    return rec ? record(path) : check(path);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "world_identity_golden_test: %s\n", e.what());
    return 1;
  }
}
