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

#ifndef __CVC_WORLD_WORLD_SPEC_H__
#define __CVC_WORLD_WORLD_SPEC_H__

// A world's identity (docs/roadmap/WORLD_IDENTITY.md, WI1): what to build (a spec), its name (an
// id, the SHA-256 of the spec's canonical bytes) and the proof a client built it (a digest of the
// built world, layer by layer).
//
//   world_spec s = world_spec_of(params);            // effective params in, spec out
//   std::string id = world_id(s);                    // the same on every platform
//   generated_world w = generate_world(app, s);      // inputs checked by their SHA-256
//   world_digest_result d = world_digest(w);         // compare with another client's
//
// The spec holds the params the generator used (after a preset and a document's overrides;
// generating from a spec never applies a preset), with every real parameter held at millionths, so
// its canonical bytes are integer and string work only and the generator starts from the same
// doubles everywhere. Anything read from outside the params (the building library, a DEM) is an
// input named by its SHA-256; a path or URI is only a hint where to find it, not part of the id.

#include <cstdint>
#include <cvc/world/city_bundle.h> // city_bundle_files: a world's bundle by its identity
#include <cvc/world/generated_world.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace world {

// generate_world's output version: it changes exactly when some spec's world changes
// (WORLD_IDENTITY.md section 5, and section 11's changelog). A build makes one version. Version 2
// (WI2) is the first that is the same bits on every platform: world_identity_golden_test holds a
// list of specs' digests, and every CI lane checks them.
constexpr int generated_world_version = 2;

// A file the generator reads, by its content.
struct world_input {
  std::string sha256; // lowercase hex SHA-256 of the file's bytes
  std::string uri;    // where to find it: a hint, left out of the id
};

// The inputs a generated_world spec may name.
constexpr const char *world_input_building_library = "building_library"; // the archetypes' glb
constexpr const char *world_input_terrain_file = "terrain_file";         // a DEM's .npy
// A world theme's catalog asset (theme_asset_inputs): this prefix, then the asset's name.
constexpr const char *world_input_theme_asset = "theme_asset:";

struct world_spec {
  std::string generator = "generated_world";
  int version = generated_world_version;
  // Effective params: half_m at least 50 (the builder's clamp), real fields at millionths, and
  // terrain_file empty (it is the terrain_file input).
  generated_world_params params;
  std::map<std::string, world_input> inputs;
};

// The spec of a world made from `effective` (the params generate_world is given) and `inputs`.
// A non-empty params.terrain_file with no terrain_file input is read and hashed here (throws
// std::runtime_error when it cannot be read). Throws std::invalid_argument for a real field that
// is not finite or past +-9.2e12, or an unknown preset, ontology or edge.
world_spec world_spec_of(const generated_world_params &effective,
                         std::map<std::string, world_input> inputs = {});

// The params a spec's world is made from (terrain_file empty: generate_world fills it from the
// input).
generated_world_params world_params_of(const world_spec &s);

// The canonical bytes: UTF-8 JSON, no whitespace, keys sorted, integers as integers, real params as
// decimals of at most six fractional digits written by integer arithmetic, enums by name, the seed
// as an exact unsigned 64-bit integer, inputs by SHA-256 only (no URI).
std::string world_spec_canonical(const world_spec &s);
// The same with each input's URI hint (still sorted, still one line): what a file or a wire holds.
std::string world_spec_json(const world_spec &s);
// A spec from world_spec_canonical's or world_spec_json's text. Strict: the format must be
// "cvc.world_spec/1"; unknown keys, duplicate keys, a real with more than six fractional digits,
// an integer out of range, an unknown enum name or a malformed SHA-256 throw std::invalid_argument.
// Params it leaves out take generated_world_params' defaults.
world_spec world_spec_from_json(const std::string &text);

// The spec's params as its canonical bytes write them: every effective parameter's name and its
// value as JSON text (a decimal of at most six fractional digits or an integer, or a string with
// its quotes, enums by name: "amp_m" -> "37.5", "city" -> "\"districts\""). The seed is not one.
// What a reader lists or groups worlds by, and what a family's base and ranges are written in.
std::map<std::string, std::string> world_spec_params(const world_spec &s);

// The id: the lowercase hex SHA-256 of world_spec_canonical (64 characters).
std::string world_id(const world_spec &s);
// The id's display form: its first 12 characters.
std::string world_short_id(const std::string &id);

// A file as an input: its bytes' SHA-256, and `path` as the hint. Throws std::runtime_error when
// it cannot be read.
world_input file_input(const std::string &path);

// Specs by id (WORLD_IDENTITY.md section 3): an app's, in an app slot (world_registry_of), filled
// from JSON-lines files (one spec a line) and from every spec added.
class world_registry {
public:
  // Adds it (replacing a spec of the same id, which is the same spec) and returns its id.
  std::string add(const world_spec &s);
  // The spec of an id, or of an id's prefix of at least 8 characters. Empty when none; throws
  // std::invalid_argument when a prefix names more than one.
  std::optional<world_spec> find(const std::string &id_or_prefix) const;
  std::vector<std::string> ids() const; // sorted
  std::size_t size() const { return _specs.size(); }
  // Reads a JSON-lines file (blank lines skipped); a line whose spec does not parse throws
  // std::invalid_argument naming the line. Returns how many it added.
  std::size_t load_jsonl(const std::string &path);
  // Writes every spec, one world_spec_json a line, in id order.
  void save_jsonl(const std::string &path) const;

private:
  std::map<std::string, world_spec> _specs;
};
world_registry &world_registry_of(cvc::app &app);

// The spec of an id from the app's registry. Throws std::invalid_argument when it knows none.
world_spec resolve_world(cvc::app &app, const std::string &id_or_prefix);

// A built world's digest (WORLD_IDENTITY.md section 2.3): the SHA-256 of each layer's bytes, in a
// fixed little-endian form, and the SHA-256 over the layers' names and digests. Layers, in order:
//   terrain    the height field: rows, cols, origin, spacing, the samples (float32), its cell
//              surfaces (uint16)
//   raster     the material raster: rows, cols, extent, class, risk, hard, occupancy, height,
//              layer owner
//   streets    the street network: nodes (x, y, degree) and segments (ends, width, class)
//   buildings  the buildings' mesh (points, triangles), how many, archetypes or massing
//   roads      the roads' surface mesh
//   props      the trees' and rocks' meshes at full detail (props, foliage, needles)
//   models     a theme's assets by name and each placed copy
//   water      the water level, the edge, the waterline slivers
// Colours, the props' and terrain's render LOD and the painted ground are not hashed.
struct world_digest_result {
  std::string digest;
  std::vector<std::pair<std::string, std::string>> layers; // (name, digest), in the order above
};
world_digest_result world_digest(const generated_world &w);

// Where an input is on this host: its local path, or "" when it is not here. The default looks at
// the input's URI as a path.
using world_input_resolver =
    std::function<std::string(const std::string &name, const world_input &input)>;

// The world of a spec. Every input is found through `resolve` and checked against its SHA-256; a
// missing input, one whose bytes differ, an input the generator does not read, another generator
// or another version throw std::invalid_argument naming it, so a spec never makes a different
// world quietly. Registers the spec in the app's registry.
generated_world generate_world(cvc::app &app, const world_spec &s,
                               const world_input_resolver &resolve = {});

// The next seed for a Randomize: one rule everywhere (WORLD_IDENTITY.md F6), the full 64-bit step
// of Knuth's MMIX generator.
std::uint64_t next_world_seed(std::uint64_t seed);

// ── what a host gives a spec (WORLD_IDENTITY.md section 6, WI3) ──

// A seed as a state key or a document holds it (F2): its exact unsigned 64-bit decimal
// (world_seed_text). A key or document written before seeds were exact may hold a real's text
// ("5", "5.0", "1e+05"): one that is a whole number in [0, 2^64) is taken. Throws
// std::invalid_argument for anything else.
std::uint64_t world_seed_from_text(const std::string &text);
std::string world_seed_text(std::uint64_t seed);

// Params from a JSON object (generated_world_params_json's fields, any left out the defaults), as
// a generated_world node takes its document's (F5): a `preset` (its index) first quick-sets the
// counts, relief and water level (apply_world_preset), then the fields given win. Every host that
// takes params from a dict or a file makes them this way, so the same fields are the same world.
// Throws std::runtime_error when the text is not a JSON object.
generated_world_params effective_world_params(const std::string &json);

// Where a host looks for the building archetypes (F4), in this order: `given` (a path, when not
// empty), then $CVC_NAV_BUNDLE (a buildings.glb, a directory holding one, or a scene directory
// with austin_south/buildings.glb), then the wasm mount /bundle/buildings.glb. The node, the
// terrain lab and pycvc all look here.
std::vector<std::string> building_library_search(const std::string &given);

// A building library file: its path, its bytes as an input (`uri` the path), and its archetypes,
// loaded once per path and app (with the model handlers of the app) and kept in an app slot. The
// library is never null; it is empty when the file holds none or cannot be read (input.sha256 is
// then empty too).
struct building_library_file {
  std::string path;
  world_input input;
  std::shared_ptr<const building_library> library;
  bool empty() const { return !library || library->empty(); }
};
building_library_file building_library_at(cvc::app &app, const std::string &path);
// The first of building_library_search(given) that holds archetypes; an empty one (path "") when
// none does. `given` that holds none is said in `why` when it is given.
building_library_file find_building_library(cvc::app &app, const std::string &given,
                                            std::string *why = nullptr);

// A file's bytes as an input, its SHA-256 kept per app while the file's size and time are the
// same (a big building library is read once). Throws std::runtime_error when it cannot be read.
world_input file_input(cvc::app &app, const std::string &path);

// Where each of a spec's file inputs is on this host: found through `resolve` (default: the
// input's URI as a path) and checked against its SHA-256. A theme asset input is checked against
// the app's catalog instead (theme_asset_inputs), and the catalog may have no asset of the spec's
// theme that the spec does not name. Throws std::invalid_argument naming an input the generator
// does not read, one that is not here, or one whose bytes differ, a theme asset installed here
// that the spec's world was made without, and another generator or version: a spec never makes a
// different world quietly.
std::map<std::string, std::string> world_input_paths(cvc::app &app, const world_spec &s,
                                                     const world_input_resolver &resolve = {});

// A world theme's catalog assets as inputs (WORLD_IDENTITY.md F8): one for each asset theme
// `theme` (find_world_theme) names that the app's catalog (model_catalog_of) has, named
// world_input_theme_asset + its name. The generator places a theme's models from their catalog
// entries, so an asset is named by what it reads of one (theme_asset_bytes: its name, kind and
// extents, not its meshes, which only a renderer reads); the URI hint is where its sidecar is.
// Empty without a theme, or for a theme the app does not know.
std::map<std::string, world_input> theme_asset_inputs(cvc::app &app, const std::string &theme);
// What the generator reads of a catalog asset, as canonical text: its name, kind and extents (half
// widths, height, base and footprint centre) at millionths, as a spec's reals are.
std::string theme_asset_bytes(const model_asset &a);

// A generated world's bundle (generated_world_bundle) whose manifest names it by its identity
// (WORLD_IDENTITY.md section 6): its generator block has `version`, the generator's output version
// (generated_world_version, an integer), and the spec, its id and the world's digest. The content
// hash is the same as generated_world_bundle's: world.json is outside it.
city_bundle_files generated_world_bundle(cvc::app &ctx, const generated_world &w,
                                         const world_spec &spec, const world_digest_result &digest,
                                         const world_ground *ground = nullptr);

} // namespace world
} // namespace cvc

#endif // __CVC_WORLD_WORLD_SPEC_H__
