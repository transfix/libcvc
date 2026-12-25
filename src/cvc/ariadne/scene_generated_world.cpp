/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// scene_generated_world.cpp — a generated_world node in core (see scene_generated_world.h).

#include <algorithm>
#include <boost/any.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/conference/room_calls.h> // GeneratedWorldRelay: server.regenerate
#include <cvc/ariadne/conference/room_scene.h> // GeneratedWorldRelay: room_world_on
#include <cvc/ariadne/principal.h>             // SH17d-6f a sandboxed caller's world dataset
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_caps.h>
#include <cvc/ariadne/scene_generated_world.h>
#include <cvc/ariadne/scene_geometry.h> // SH17d-6f read_scene_source_model and _dem
#include <cvc/ariadne/uri.h>
#include <cvc/ariadne/web_loading.h> // report_loading: the first world's steps
#include <cvc/core/app.h>
#include <cvc/core/types.h>          // CVC_VERSION_STRING
#include <cvc/model/model_file_io.h> // can_write_model_to_memory
#include <cvc/state/state.h>
#include <cvc/volume/volume.h> // SH17d-6f a DEM, as its process sends it
#include <cvc/world/building_archetypes.h>
#include <cvc/world/city_bundle.h>
#include <cvc/world/world_geometry.h>
#include <cvc/world/world_spec.h>
#include <cvc/world/world_theme.h> // world_theme_names: the panel's Theme options
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace ariadne {

namespace world = cvc::world;

namespace {

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

// SH17d-6f the building libraries the app's sandbox processes parsed, one per process, path and
// bytes, kept as long as the app lives (as world::building_library_at keeps those read here): a
// world builder holds its library by pointer.
struct process_libraries {
  static constexpr const char *app_slot = "cvc.ariadne.generated_world.process_libraries";
  std::mutex m;
  std::map<std::string, world::building_library_file> by_key;
};

// The library in file `f` (`uri` as its owner names it), parsed in origin o's process and made
// into archetypes here. Its bytes are hashed here, for its input. Empty, with no input, when it
// holds no buildings, as building_library_at's. Throws the process's reason.
world::building_library_file process_library(cvc::app &app, const SceneSourceOrigin &o,
                                             const std::string &uri, const ResolvedFile &f) {
  world::building_library_file out;
  out.path = f.path;
  out.input = world::file_input(app, f.path); // a hash of its bytes: nothing parsed
  const std::string key = o.process + '\n' + out.input.sha256 + '\n' + f.path;
  process_libraries &s = app.slot<process_libraries>();
  {
    std::lock_guard<std::mutex> lock(s.m);
    const auto it = s.by_key.find(key);
    if (it != s.by_key.end())
      return it->second;
  }
  const cvc::model m = read_scene_source_model(app, o, "building_library", uri, f);
  out.library =
      std::make_shared<const world::building_library>(world::building_library_from_model(m));
  if (out.library->empty())
    out.input = world::world_input();
  std::lock_guard<std::mutex> lock(s.m);
  return s.by_key.emplace(key, out).first->second;
}

// Whether `path` is where every host looks for a library (world::building_library_search): this
// host's own file, read here.
bool host_library(const std::string &path) {
  for (const std::string &q : world::building_library_search(""))
    if (q == path)
      return true;
  return false;
}

// A bundle's files as a dataset's, in name order.
std::vector<cvc::archive::file> as_files(const world::city_bundle_files &bundle) {
  std::vector<cvc::archive::file> out;
  for (const auto &[name, bytes] : bundle)
    out.push_back({name, bytes});
  return out;
}

// `generated` under the dataset: the world as made, which the renderer draws until it draws any
// world dataset (GB3) and SceneWorld::generated_world reads.
void put_generated(DataDecode &d, std::shared_ptr<const world::generated_world> w) {
  cvc::state &g = d.out("generated");
  g.data(boost::any(std::move(w)));
  g.value(std::string("generated_world"));
}

// What the dataset records of the world's identity (dataset_world_identity).
struct dataset_identity {
  std::string spec, id, digest;
};
void put_identity(DataDecode &d, const std::shared_ptr<const dataset_identity> &i) {
  if (!i)
    return;
  d.out("world_spec").value(i->spec);
  d.out("world_digest").value(i->digest);
  d.out("world_id").value(i->id);
}

// The world as made, as a dataset's outputs: where it cannot be written as a bundle.
void put_made(DataDecode &d, const world::generated_world &w) {
  auto geometry = std::make_shared<const world::world_geometry>(w.geometry());
  d.out("world").data(boost::any(geometry));
  d.out("world").value(std::string("world_geometry"));
  if (std::shared_ptr<const cvc::height_field> field = geometry->terrain()) {
    cvc::state &t = d.out("terrain");
    t("rows").value(field->rows());
    t("cols").value(field->cols());
    t.data(boost::any(field));
    t.value(std::string("height_field"));
  }
  if (const world::geometry_item *b = geometry->find("buildings")) {
    d.out("buildings").data(boost::any(b->geometry));
    d.out("buildings").value(std::string("geometry"));
  }
  d.out("water_level").value(std::to_string(w.params.water_level_m));
}

template <class T>
std::shared_ptr<const T> output_of(cvc::app &app, const std::string &path, const char *child) {
  cvc::state *n = cvc::state::instance(app).findThroughLinks(path);
  if (!n)
    return nullptr;
  cvc::state *c =
      cvc::state::instance(app).findDescendant(n->fullName() + cvc::state::SEPARATOR + child);
  if (!c)
    return nullptr;
  const boost::any obj = c->data();
  if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&obj))
    return *p;
  return nullptr;
}

std::string joined(const std::vector<std::string> &v) {
  std::string s;
  for (const std::string &e : v)
    s += (s.empty() ? "" : "\n") + e;
  return s;
}

// A seed key's value, exactly (world::world_seed_from_text); `def` when it has none or holds no
// seed.
std::uint64_t read_seed(cvc::app &app, const std::string &key, std::uint64_t def) {
  const std::string t = read_or<std::string>(app, key, std::string());
  if (t.empty())
    return def;
  try {
    return world::world_seed_from_text(t);
  } catch (const std::exception &) {
    return def;
  }
}

} // namespace

world::generated_world_params generated_world_params_from(const SceneNode &n) {
  world::generated_world_params b;
  try { // exactly, as the document writes it (a double is exact only below 2^53)
    if (const std::string seed = n.props.str("seed"); !seed.empty())
      b.seed = world::world_seed_from_text(seed);
  } catch (const std::exception &) {
  }
  b.half_m = n.props.num("half", b.half_m);
  b.preset = world::world_preset_from_name(n.props.str("preset", "standard"));
  world::apply_world_preset(b); // the preset's counts and relief, then any the document states
  b.trees = static_cast<int>(n.props.num("trees", b.trees));
  b.rocks = static_cast<int>(n.props.num("rocks", b.rocks));
  b.buildings = static_cast<int>(n.props.num("buildings", b.buildings));
  b.tree_gen = static_cast<int>(n.props.num("tree_gen", b.tree_gen));
  b.amp_m = n.props.num("amp", b.amp_m);
  b.water_level_m = n.props.num("water_level", b.water_level_m);
  const std::string onto = n.props.str("ontology");
  for (int i = 0; i < 3; ++i)
    if (onto == world::world_ontology_name(i))
      b.ontology = i;
  b.terrain = n.props.str("terrain", b.terrain);
  b.city = n.props.str("city", b.city);
  b.terrain_file = n.props.str("terrain_file", b.terrain_file);
  b.edge = std::max(0, world::world_edge_from_name(n.props.str("edge", "wall")));
  b.theme = n.props.str("theme", b.theme); // a world theme by name (world::find_world_theme)
  if (b.theme == "none")
    b.theme.clear();
  return b;
}

const world::building_library &generated_world_library(cvc::app &app, const SceneNode &n,
                                                       std::vector<std::string> *warnings) {
  const SceneSourceOrigin o = scene_source_origin(n);
  return *generated_world_library_file(app, n.props.str("building_library"), n.base_dir,
                                       "generated_world '" + n.id + "'", warnings, &o)
              .library;
}

const world::building_library &generated_world_library(cvc::app &app, const std::string &uri,
                                                       const std::string &base_dir,
                                                       const std::string &owner,
                                                       std::vector<std::string> *warnings) {
  // The app's slot holds the library for as long as the app lives.
  return *generated_world_library_file(app, uri, base_dir, owner, warnings).library;
}

world::building_library_file generated_world_library_file(cvc::app &app, const std::string &uri,
                                                          const std::string &base_dir,
                                                          const std::string &owner,
                                                          std::vector<std::string> *warnings,
                                                          const SceneSourceOrigin *origin) {
  std::string given;
  if (!uri.empty()) {
    ResolvedFile f = resolve_to_file(app, uri, base_dir);
    if (!f.ok) {
      warn(warnings, "ari: " + owner + ": building_library " + f.error);
    } else if (origin && !origin->process.empty()) {
      // SH17d-6f a stranger's file, parsed in its process; where every host looks is this host's.
      try {
        world::building_library_file L = process_library(app, *origin, uri, f);
        if (!L.empty())
          return L;
        warn(warnings, "ari: " + owner + ": building_library '" + uri + "' holds no buildings");
      } catch (const std::exception &e) {
        warn(warnings, "ari: " + owner + ": building_library '" + uri + "': " + e.what());
      }
    } else {
      given = f.path;
    }
  }
  std::string why;
  world::building_library_file L = world::find_building_library(app, given, &why);
  if (!why.empty())
    warn(warnings, "ari: " + owner + ": building_library " + why);
  return L;
}

GeneratedWorldKeys generated_world_keys(cvc::app &app, const SceneNode &n,
                                        const std::string &bind_prefix,
                                        const world::generated_world_params &b, int color) {
  GeneratedWorldKeys k;
  k.max_trees = scene_cap(n, "trees", k.max_trees);
  k.max_rocks = scene_cap(n, "rocks", k.max_rocks);
  k.max_buildings = scene_cap(n, "buildings", k.max_buildings);
  k.max_tree_gen = scene_cap(n, "tree_gen", k.max_tree_gen);
  auto key = [&](const char *leaf) { return resolve_bind(bind_prefix, node_key(n, leaf)); };
  auto seed_key = [&](const char *leaf, double def) {
    const std::string path = key(leaf);
    read_or_seed<double>(app, path, def);
    return path;
  };
  auto seed_str = [&](const char *leaf, const std::string &def) {
    const std::string path = key(leaf);
    read_or_seed<std::string>(app, path, def);
    return path;
  };
  // The seed as its exact decimal (WORLD_IDENTITY.md F2), never through a double.
  k.seed = seed_str("world.seed", world::world_seed_text(b.seed));
  k.half = seed_key("world.half", b.half_m);
  k.trees = seed_key("world.trees", b.trees);
  k.rocks = seed_key("world.rocks", b.rocks);
  k.buildings = seed_key("world.buildings", b.buildings);
  k.tree_gen = seed_key("world.tree_gen", b.tree_gen);
  k.amp = seed_key("world.amp", b.amp_m);
  k.water_level = seed_key("world.water_level", b.water_level_m);
  k.preset = seed_key("world.preset", b.preset);
  k.ontology = seed_key("world.ontology", b.ontology);
  k.edge = seed_key("world.edge", b.edge); // cvc::world::world_edge: 0 wall, 1 shore, 2 none
  k.color = seed_key("world.color", color);
  k.request = seed_str("world.request", std::string());
  // An edit waits for Regenerate unless world.auto is on (the node's auto_regenerate prop seeds
  // it); world.pending says the settings differ from the world shown or being made.
  k.autoregen = seed_key("world.auto", n.props.num("auto_regenerate", 0.0));
  k.pending = key("world.pending");
  write<int>(app, k.pending, 0);
  k.status = key("world.status");
  k.props = key("world.stats.props");
  k.building_count = key("world.stats.buildings");
  k.occupied = key("world.stats.occupied");
  k.terrain = key("world.stats.terrain");
  k.water = key("world.stats.water");
  k.busy = key("world.busy");
  k.progress = key("world.progress");
  k.phase = key("world.phase");
  write<int>(app, k.busy, 0);
  write<int>(app, k.progress, 0);
  write<std::string>(app, k.phase, std::string());
  k.terrain_gen = seed_str("world.terrain", b.terrain);
  k.city = seed_str("world.city", b.city);
  k.terrain_file = seed_str("world.terrain_file", b.terrain_file);
  k.theme = seed_str("world.theme", b.theme);
  // Save: where (the node's save_as prop, else its dataset's name: a directory beside the
  // document), whether with the exports, and how it went.
  k.save_file = seed_str("world.save.file", n.props.str("save_as", generated_world_data_name(n)));
  k.save_exports = seed_key("world.save.exports", 0.0);
  k.save_status = key("world.save.status");
  write<std::string>(app, k.save_status, std::string());
  k.server_status = key("world.server.status");
  write<std::string>(app, k.server_status, std::string());
  k.server_password = key("world.server.password");
  write<std::string>(app, k.server_password, std::string());
  // The world shown, by its identity: written when a world is shown (GeneratedWorldIdentity).
  k.spec = key("world.spec");
  k.id = key("world.id");
  k.digest = key("world.digest");
  k.verify = key("world.verify");
  write<std::string>(app, k.verify, std::string());
  write<std::string>(app, k.spec, std::string());
  write<std::string>(app, k.id, std::string());
  write<std::string>(app, k.digest, std::string());
  // The generators a panel can offer (a host may have registered its own), one per line.
  write<std::string>(app, key("world.generators.terrain"),
                     joined(world::terrain_generator_names(app)));
  write<std::string>(app, key("world.generators.city"), joined(world::city_generator_names(app)));
  // The themes, "none" (the plain world) first.
  std::vector<std::string> themes = world::world_theme_names(app);
  themes.insert(themes.begin(), "none");
  write<std::string>(app, key("world.generators.theme"), joined(themes));
  return k;
}

world::generated_world_params read_generated_world_params(cvc::app &app,
                                                          const GeneratedWorldKeys &k,
                                                          const world::generated_world_params &b) {
  world::generated_world_params p = b;
  p.seed = read_seed(app, k.seed, b.seed);
  p.half_m = read_or<double>(app, k.half, b.half_m);
  p.trees = static_cast<int>(std::min(read_or<double>(app, k.trees, b.trees), k.max_trees));
  p.rocks = static_cast<int>(std::min(read_or<double>(app, k.rocks, b.rocks), k.max_rocks));
  p.buildings =
      static_cast<int>(std::min(read_or<double>(app, k.buildings, b.buildings), k.max_buildings));
  p.tree_gen =
      static_cast<int>(std::min(read_or<double>(app, k.tree_gen, b.tree_gen), k.max_tree_gen));
  p.amp_m = read_or<double>(app, k.amp, b.amp_m);
  p.water_level_m = read_or<double>(app, k.water_level, b.water_level_m);
  p.preset = static_cast<int>(read_or<double>(app, k.preset, b.preset));
  p.ontology = static_cast<int>(read_or<double>(app, k.ontology, b.ontology));
  p.terrain = read_or<std::string>(app, k.terrain_gen, b.terrain);
  p.city = read_or<std::string>(app, k.city, b.city);
  p.terrain_file = read_or<std::string>(app, k.terrain_file, b.terrain_file);
  p.theme = read_or<std::string>(app, k.theme, b.theme);
  if (p.theme == "none") // the panel's name for no theme
    p.theme.clear();
  p.edge = std::clamp(static_cast<int>(read_or<double>(app, k.edge, b.edge)), 0, 2);
  return p;
}

std::string generated_world_signature(const world::generated_world_params &p) {
  using std::to_string;
  return to_string((unsigned long long)p.seed) + "|" + to_string(p.half_m) + "|" +
         to_string(p.trees) + "|" + to_string(p.rocks) + "|" + to_string(p.buildings) + "|" +
         to_string(p.tree_gen) + "|" + to_string(p.amp_m) + "|" + to_string(p.water_level_m) + "|" +
         to_string(p.preset) + "|" + to_string(p.ontology) + "|" + p.terrain + "|" + p.city + "|" +
         p.terrain_file + "|" + to_string(p.edge) + "|" + p.theme;
}

world::generated_world_params resolve_generated_world_file(cvc::app &app,
                                                           world::generated_world_params p,
                                                           const std::string &base_dir,
                                                           ResolvedFile &f) {
  if (!p.terrain_file.empty()) {
    f = resolve_to_file(app, p.terrain_file, base_dir);
    if (!f.ok)
      throw std::runtime_error("terrain_file " + f.error);
    p.terrain_file = f.path;
  }
  return p;
}

world::terrain_generator generated_world_terrain(cvc::app &app, const SceneSourceOrigin &origin,
                                                 const world::generated_world_params &p,
                                                 const std::string &uri,
                                                 std::shared_ptr<const ResolvedFile> f) {
  if (origin.process.empty() || p.terrain_file.empty())
    return {};
  if (p.terrain != "dem")
    throw std::runtime_error("terrain_file: its '" + p.terrain +
                             "' generator's file is not read in its sandbox process");
  if (!f || !f->ok)
    throw std::runtime_error("terrain_file '" + uri + "': not resolved here");
  // Read as the builder makes the relief: off the frame thread when it steps on the pool.
  return [a = &app, origin, uri, f](const world::generated_world_params &at) {
    std::vector<float> h;
    int rows = 0, cols = 0;
    try {
      h = dem_samples(read_scene_source_dem(*a, origin, "terrain_file", uri, *f), rows, cols);
    } catch (const std::exception &e) {
      throw std::runtime_error("terrain_file '" + uri + "': " + e.what());
    }
    return world::dem_generator(std::move(h), rows, cols, uri)(at);
  };
}

// ── A node's world identity (WORLD_IDENTITY.md section 6) ───────────────────────────────────────

struct GeneratedWorldIdentity::impl {
  cvc::app *app = nullptr;
  std::string base_dir;
  SceneSourceOrigin origin; // SH17d-6f its process, when it has one: its files are parsed there
  // The node's building library; never null (empty: none).
  world::building_library_file library{std::string(), world::world_input(),
                                       std::make_shared<const world::building_library>()};
  // The terrain_file by the name the keys give it: its input, or why it cannot be had.
  struct named_file {
    world::world_input input;
    std::string error;
  };
  std::map<std::string, named_file> files;
  std::optional<world::world_spec> follow;
  world::world_spec spec;
  std::string id;
  world::world_digest_result digest;
  std::string note; // made_from's: which input was not the relay's here
};

GeneratedWorldIdentity::GeneratedWorldIdentity() : _impl(std::make_unique<impl>()) {}
GeneratedWorldIdentity::GeneratedWorldIdentity(cvc::app &app, const SceneNode &n,
                                               std::vector<std::string> *warnings)
    : _impl(std::make_unique<impl>()) {
  _impl->app = &app;
  _impl->base_dir = n.base_dir;
  _impl->origin = scene_source_origin(n);
  _impl->library =
      generated_world_library_file(app, n.props.str("building_library"), n.base_dir,
                                   "generated_world '" + n.id + "'", warnings, &_impl->origin);
}
GeneratedWorldIdentity::~GeneratedWorldIdentity() = default;
GeneratedWorldIdentity::GeneratedWorldIdentity(GeneratedWorldIdentity &&) noexcept = default;
GeneratedWorldIdentity &
GeneratedWorldIdentity::operator=(GeneratedWorldIdentity &&) noexcept = default;

const world::building_library &GeneratedWorldIdentity::library() const {
  return *_impl->library.library;
}

world::world_spec GeneratedWorldIdentity::spec_of(const world::generated_world_params &p) {
  impl &d = *_impl;
  std::map<std::string, world::world_input> inputs;
  if (!d.library.empty())
    inputs[world::world_input_building_library] = d.library.input;
  if (!p.terrain_file.empty()) {
    auto it = d.files.find(p.terrain_file);
    if (it == d.files.end()) {
      impl::named_file f;
      if (!d.app) {
        f.error = "terrain_file: no app to read it with";
      } else {
        ResolvedFile r = resolve_to_file(*d.app, p.terrain_file, d.base_dir);
        if (!r.ok) {
          f.error = "terrain_file " + r.error;
        } else {
          try {
            f.input = world::file_input(*d.app, r.path);
            f.input.uri = p.terrain_file; // the name the document gives it: a hint
          } catch (const std::exception &e) {
            f.error = std::string("terrain_file: ") + e.what();
          }
        }
      }
      it = d.files.emplace(p.terrain_file, std::move(f)).first;
    }
    if (!it->second.error.empty())
      throw std::runtime_error(it->second.error);
    inputs[world::world_input_terrain_file] = it->second.input;
  }
  // The theme's catalog assets the app has, by what the generator reads of each (F8).
  if (d.app)
    for (auto &[name, in] : world::theme_asset_inputs(*d.app, p.theme))
      inputs[name] = std::move(in);
  world::generated_world_params q = p;
  q.terrain_file.clear(); // it is the terrain_file input
  return world::world_spec_of(q, std::move(inputs));
}

std::string GeneratedWorldIdentity::request_of(const world::generated_world_params &p) {
  try {
    return world::world_id(spec_of(p));
  } catch (const std::exception &e) {
    return std::string("unmade: ") + e.what() + " | " + generated_world_signature(p);
  }
}

world::generated_world_params
GeneratedWorldIdentity::params_of(const world::world_spec &s, ResolvedFile &file,
                                  const world::building_library **lib) {
  impl &d = *_impl;
  if (!d.app)
    throw std::invalid_argument("generated_world: no app to make the world with");
  cvc::app &app = *d.app;
  const auto resolve = [&](const std::string &name, const world::world_input &in) -> std::string {
    if (name == world::world_input_terrain_file) {
      file = resolve_to_file(app, in.uri, d.base_dir);
      return file.ok ? file.path : std::string();
    }
    // The building library: the node's, else wherever this host looks, by its bytes.
    std::vector<std::string> paths;
    if (!d.library.empty())
      paths.push_back(d.library.path);
    for (const std::string &q : world::building_library_search(""))
      paths.push_back(q);
    if (!in.uri.empty())
      paths.push_back(in.uri);
    for (const std::string &q : paths) {
      try {
        if (world::file_input(app, q).sha256 == in.sha256)
          return q;
      } catch (const std::exception &) {
      }
    }
    return paths.empty() ? std::string() : paths.front(); // refused by its hash, by name
  };
  const std::map<std::string, std::string> at = world::world_input_paths(app, s, resolve);
  world::generated_world_params p = world::world_params_of(s);
  if (lib)
    *lib = nullptr;
  if (const auto it = at.find(world::world_input_terrain_file); it != at.end())
    p.terrain_file = it->second;
  if (const auto it = at.find(world::world_input_building_library); it != at.end()) {
    world::building_library_file L;
    if (d.origin.process.empty() || host_library(it->second)) {
      L = world::building_library_at(app, it->second);
    } else if (!d.library.empty() && it->second == d.library.path) {
      L = d.library; // the node's own, which its process parsed
    } else { // SH17d-6f a library the spec names elsewhere: parsed in the node's process too
      const ResolvedFile f = resolve_to_file(app, it->second, d.base_dir);
      if (!f.ok)
        throw std::invalid_argument("input 'building_library' at '" + it->second + "': " + f.error);
      try {
        L = process_library(app, d.origin, it->second, f);
      } catch (const std::exception &e) {
        throw std::invalid_argument("input 'building_library' at '" + it->second +
                                    "': " + e.what());
      }
    }
    if (L.empty())
      throw std::invalid_argument("input 'building_library' at '" + it->second +
                                  "' holds no buildings");
    if (lib)
      *lib = L.library.get(); // the app's slot holds it
  }
  return p;
}

world::generated_world_params
GeneratedWorldIdentity::made_from(const GeneratedWorldPoll &poll, world::world_spec &spec,
                                  ResolvedFile &file, const world::building_library **library) {
  spec = poll.spec;
  try {
    world::generated_world_params p = params_of(spec, file, library);
    _impl->note.clear();
    return p;
  } catch (const std::invalid_argument &e) {
    if (!poll.follow)
      throw;
    // The relay's world, which this host cannot make exactly (Q5): its params with this host's
    // inputs, and world.verify says how it differs.
    _impl->note = std::string("not the relay's here: ") + e.what();
  }
  spec = spec_of(poll.params);
  return params_of(spec, file, library);
}

const std::string &GeneratedWorldIdentity::note() const { return _impl->note; }

world::terrain_generator
GeneratedWorldIdentity::terrain_for(const world::world_spec &s,
                                    const world::generated_world_params &made,
                                    std::shared_ptr<const ResolvedFile> file) const {
  const impl &d = *_impl;
  if (!d.app)
    return {};
  std::string uri = made.terrain_file;
  if (const auto it = s.inputs.find(world::world_input_terrain_file);
      it != s.inputs.end() && !it->second.uri.empty())
    uri = it->second.uri; // as the document names it
  return generated_world_terrain(*d.app, d.origin, made, uri, std::move(file));
}

void GeneratedWorldIdentity::follow(const world::world_spec &s) { _impl->follow = s; }

std::optional<world::world_spec> GeneratedWorldIdentity::take_follow() {
  std::optional<world::world_spec> out;
  out.swap(_impl->follow);
  return out;
}

void GeneratedWorldIdentity::shown(cvc::app &app, const GeneratedWorldKeys &k,
                                   const world::world_spec &s,
                                   const world::world_digest_result &dg) {
  impl &d = *_impl;
  d.spec = s;
  d.id = world::world_registry_of(app).add(s);
  d.digest = dg;
  write<std::string>(app, k.spec, world::world_spec_json(s));
  write<std::string>(app, k.digest, dg.digest);
  write<std::string>(app, k.id, d.id); // last: a watcher of the id sees the rest written
}

const world::world_spec &GeneratedWorldIdentity::spec() const { return _impl->spec; }
const std::string &GeneratedWorldIdentity::id() const { return _impl->id; }
const world::world_digest_result &GeneratedWorldIdentity::digest() const { return _impl->digest; }

std::optional<world::world_spec> document_world_spec(cvc::app &app, const SceneNode &n,
                                                     std::vector<std::string> *warnings) {
  const Value *w = n.props.find("world");
  if (!w || !w->is_map())
    return std::nullopt;
  const std::string owner = "ari: generated_world '" + n.id + "': world: ";
  try {
    world::world_registry &reg = world::world_registry_of(app);
    const std::string registry = w->str("registry"), spec = w->str("spec"), id = w->str("id");
    if (!registry.empty()) {
      ResolvedFile f = resolve_to_file(app, registry, n.base_dir);
      if (!f.ok)
        throw std::runtime_error("registry " + f.error);
      reg.load_jsonl(f.path);
    }
    std::optional<world::world_spec> out;
    if (!spec.empty()) {
      ResolvedFile f = resolve_to_file(app, spec, n.base_dir);
      if (!f.ok)
        throw std::runtime_error("spec " + f.error);
      std::ifstream in(f.path, std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
      out = world::world_spec_from_json(text);
      const std::string its = reg.add(*out);
      if (!id.empty() && its.compare(0, id.size(), id) != 0)
        throw std::invalid_argument("the spec's id is " + world::world_short_id(its) + ", not " +
                                    id);
    } else if (!id.empty()) {
      out = world::resolve_world(app, id);
    }
    return out;
  } catch (const std::exception &e) {
    warn(warnings, owner + e.what());
  }
  return std::nullopt;
}

namespace {
// generate_world a step at a time (as the generated_world node's job steps it), each step told to
// a browser page's loading screen (report_loading): a document's first world is made while it
// loads, on a browser's one thread for seconds. The same world as generate_world's.
world::generated_world generate_reported(cvc::app &app, const world::generated_world_params &p,
                                         const world::building_library *library,
                                         world::terrain_generator terrain) {
  world::world_builder b(app, p, library, std::move(terrain));
  while (!b.step(std::size_t(1) << 14))
    report_loading(app, std::string("Generating the world: ") + b.phase() + " (" +
                            std::to_string(int(100.0 * b.progress())) + "%)");
  return b.take();
}
} // namespace

std::shared_ptr<world::generated_world>
first_generated_world(cvc::app &app, const GeneratedWorldKeys &k, const SceneNode &n,
                      world::generated_world_params &p, GeneratedWorldIdentity &id,
                      std::vector<std::string> *warnings, const world::world_spec *exact) {
  try {
    const world::world_spec s = exact ? *exact : id.spec_of(p);
    auto f = std::make_shared<ResolvedFile>();
    const world::building_library *library = nullptr;
    const world::generated_world_params made = id.params_of(s, *f, &library);
    auto w = std::make_shared<world::generated_world>(
        generate_reported(app, made, library, id.terrain_for(s, made, f)));
    id.shown(app, k, s, world::world_digest(*w));
    return w;
  } catch (const std::exception &e) {
    // The document's generators failed (an unknown name, a missing DEM, an input not here): start
    // from the default ones, so there is a world, and say why.
    const std::string why = std::string("error: ") + e.what();
    write<std::string>(app, k.status, why);
    warn(warnings, "ari: generated_world '" + n.id + "': " + why);
  }
  const world::generated_world_params def;
  p.terrain = def.terrain;
  p.city = def.city;
  p.terrain_file.clear();
  write<std::string>(app, k.terrain_gen, p.terrain);
  write<std::string>(app, k.city, p.city);
  write<std::string>(app, k.terrain_file, std::string());
  const world::world_spec s = id.spec_of(p);
  auto f = std::make_shared<ResolvedFile>();
  const world::building_library *library = nullptr;
  const world::generated_world_params made = id.params_of(s, *f, &library);
  auto w = std::make_shared<world::generated_world>(
      generate_reported(app, made, library, id.terrain_for(s, made, f)));
  id.shown(app, k, s, world::world_digest(*w));
  return w;
}

void publish_generated_world_stats(cvc::app &app, const GeneratedWorldKeys &k,
                                   const world::generated_world &w) {
  write<int>(app, k.props, w.model ? int(w.model->props().size()) : 0);
  write<int>(app, k.building_count, int(w.building_count));
  const double occ = 100.0 * double(w.raster.occupied_count()) /
                     double(std::max<std::size_t>(1, w.raster.klass.size()));
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.1f%%", occ);
  write<std::string>(app, k.occupied, buf);
  const int n = w.terrain ? w.terrain->rows() : 0;
  write<std::string>(app, k.terrain, std::to_string(n) + " x " + std::to_string(n));
  write<std::string>(app, k.water, world::water_bodies_summary(w.water));
  std::string status = w.params.terrain + " terrain, " + w.params.city + " city";
  if (w.building_count)
    status += w.archetypes ? ", Austin archetypes" : ", procedural buildings";
  if (!w.models.empty()) { // the theme's models: "coastal_town: 12 buildings, 40 trees"
    status += "; " + w.params.theme + ":";
    const char *sep = " ";
    auto add = [&](std::size_t n, const char *what) {
      if (n) {
        status += sep + std::to_string(n) + " " + what;
        sep = ", ";
      }
    };
    add(w.model_buildings, "buildings");
    add(w.model_trees, "trees");
    add(w.model_props, "yard props");
  }
  write<std::string>(app, k.status, status);
}

GeneratedWorldPoll poll_generated_world(cvc::app &app, const GeneratedWorldKeys &k,
                                        const world::generated_world_params &base, int &preset,
                                        std::string &sig, GeneratedWorldIdentity &id) {
  GeneratedWorldPoll out;
  // Commands: Regenerate forces a rebuild, Randomize steps the seed, Stop ends the running job
  // (the world shown stays; the keys keep what was asked, so nothing restarts until one changes).
  const std::string req = read_or<std::string>(app, k.request, std::string());
  bool force = false;
  std::optional<world::world_spec> exact; // a follow's spec, or a world loaded by its id
  if (!req.empty()) {
    write<std::string>(app, k.request, std::string());
    if (req == "stop") {
      out.stop = true;
    } else if (req == "save") {
      out.save = true;
    } else if (req == "rcon") {
      out.rcon = true;
    } else {
      out.follow = req == "follow";
      out.asked = !out.follow;
      if (req == "randomize") // one rule everywhere, the full 64-bit step (F6)
        write<std::string>(
            app, k.seed,
            world::world_seed_text(world::next_world_seed(read_seed(app, k.seed, base.seed))));
      if (out.follow)
        exact = id.take_follow();
      force = true;
    }
  }
  // world.id written another world's id: that world, from the app's registry.
  const std::string want = read_or<std::string>(app, k.id, std::string());
  if (!force && !id.id().empty() && !want.empty() && want != id.id()) {
    try {
      const world::world_spec s = world::resolve_world(app, want);
      if (world::world_id(s) != id.id()) {
        // Its params into the keys; the poll's preset moves with its preset, so it does not
        // quick-set the counts over them.
        write_generated_world_spec_keys(app, k, s);
        preset = s.params.preset;
        exact = s;
        force = true;
        out.asked = true;
      }
    } catch (const std::exception &e) {
      write<std::string>(app, k.status, std::string("error: ") + e.what());
    }
    write<std::string>(app, k.id, id.id()); // the world shown, until the new one is
  }
  world::generated_world_params p = read_generated_world_params(app, k, base);
  if (p.preset != preset) { // a new preset quick-sets the counts, relief and water level
    preset = p.preset;
    world::apply_world_preset(p);
    write<double>(app, k.trees, p.trees);
    write<double>(app, k.rocks, p.rocks);
    write<double>(app, k.buildings, p.buildings);
    write<double>(app, k.amp, p.amp_m);
    write<double>(app, k.water_level, p.water_level_m);
  }
  // The rebuild check compares ids (F7): the world the keys ask for, as this host makes it.
  const std::string now = id.request_of(p);
  const bool live = read_bool_or(app, k.autoregen, 0) != 0;
  if (force || (live && now != sig)) {
    if (!force)
      out.asked = true; // an edit with world.auto on
    sig = now;
    out.rebuild = true;
    if (exact) {
      out.spec = *exact;
    } else {
      try {
        out.spec = id.spec_of(p);
      } catch (const std::exception &e) {
        out.error = e.what();
      }
    }
  }
  write<int>(app, k.pending, now != sig ? 1 : 0);
  out.params = std::move(p);
  return out;
}

void write_generated_world_spec_keys(cvc::app &app, const GeneratedWorldKeys &k,
                                     const world::world_spec &s) {
  write<double>(app, k.preset, double(s.params.preset));
  write_generated_world_keys(app, k, world::world_params_of(s));
  const auto f = s.inputs.find(world::world_input_terrain_file);
  write<std::string>(app, k.terrain_file, f == s.inputs.end() ? std::string() : f->second.uri);
}

void write_generated_world_keys(cvc::app &app, const GeneratedWorldKeys &k,
                                const world::generated_world_params &p) {
  write<std::string>(app, k.seed, world::world_seed_text(p.seed));
  write<double>(app, k.half, p.half_m);
  write<double>(app, k.trees, double(p.trees));
  write<double>(app, k.rocks, double(p.rocks));
  write<double>(app, k.buildings, double(p.buildings));
  write<double>(app, k.tree_gen, double(p.tree_gen));
  write<double>(app, k.amp, p.amp_m);
  write<double>(app, k.water_level, p.water_level_m);
  write<double>(app, k.ontology, double(p.ontology));
  write<double>(app, k.edge, double(p.edge));
  write<std::string>(app, k.terrain_gen, p.terrain);
  write<std::string>(app, k.city, p.city);
  write<std::string>(app, k.terrain_file, p.terrain_file);
  write<std::string>(app, k.theme, p.theme);
}

// ── GB5: a generated world while this host is joined to a relay ─────────────────────────────────

struct GeneratedWorldRelay::impl {
  section_stamp on_stamp; // the world_on last looked at
  std::string room;       // ... in this room
  // The relay's world for the node as world_on last had it (check()'s), when it runs the node.
  std::optional<conference::room_generated_world> relays;
  std::string asked;    // the id of the relay's spec last followed
  std::string verified; // world.verify as check() last wrote it
  // The relay's reply to the last ask, from a reader thread; follow() writes it.
  std::mutex mu;
  std::string reply;
  bool replied = false;
};

GeneratedWorldRelay::GeneratedWorldRelay() : _impl(std::make_shared<impl>()) {}
GeneratedWorldRelay::~GeneratedWorldRelay() = default;

namespace {
// The relay's params for `node`, when this host is joined to a relay whose world_on lists it.
bool relay_runs(cvc::app &app, const std::string &node, std::string *room,
                conference::room_generated_world *out) {
  const std::shared_ptr<conference::room_call_client> c =
      conference::room_call_client::for_app(app);
  if (!c || node.empty())
    return false;
  conference::room_world_on on;
  if (!conference::read_room_world_on(app, c->room(), on))
    return false;
  for (conference::room_generated_world &g : on.generated)
    if (g.node == node) {
      if (room)
        *room = c->room();
      if (out)
        *out = std::move(g);
      return true;
    }
  return false;
}
} // namespace

bool GeneratedWorldRelay::follow(cvc::app &app, const GeneratedWorldKeys &k,
                                 const std::string &node, int &preset, const std::string &sig,
                                 GeneratedWorldIdentity &id) {
  impl &d = *_impl;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    if (d.replied) {
      d.replied = false;
      write<std::string>(app, k.server_status, d.reply);
    }
  }
  const std::shared_ptr<conference::room_call_client> c =
      conference::room_call_client::for_app(app);
  if (!c)
    return false;
  const section_stamp s = conference::room_world_on_stamp(app, c->room());
  if (c->room() == d.room && s.same(d.on_stamp))
    return false;
  d.room = c->room();
  d.on_stamp = s;
  conference::room_generated_world g;
  d.relays.reset();
  if (!relay_runs(app, node, nullptr, &g))
    return false;
  d.relays = g;
  // By its spec when the relay sends one (GB5 part 2): that spec's world exactly.
  std::optional<world::world_spec> spec;
  if (!g.spec.empty())
    try {
      spec = world::world_spec_from_json(g.spec);
    } catch (const std::exception &) { // not one this build reads: by its params, as before
    }
  if (spec) {
    // The world shown, or one followed already (made, or made from this host's inputs where the
    // spec's are not here: Q5).
    const std::string its = world::world_id(*spec);
    if (its == id.id() || its == d.asked)
      return false;
    d.asked = its;
    write_generated_world_spec_keys(app, k, *spec);
    preset = spec->params.preset; // moved along with the keys', so it quick-sets nothing
    id.follow(*spec);
  } else {
    if (id.request_of(g.params) == sig)
      return false;
    // The preset first, moved along with the poll's, so it does not quick-set the counts.
    write<double>(app, k.preset, double(g.params.preset));
    preset = g.params.preset;
    write_generated_world_keys(app, k, g.params);
  }
  write<std::string>(app, k.request, "follow");
  write<std::string>(app, k.server_status,
                     "the server's world " +
                         (g.id.empty() ? std::string() : world::world_short_id(g.id) + " ") +
                         "(seed " + std::to_string(g.params.seed) + ")");
  return true;
}

void GeneratedWorldRelay::check(cvc::app &app, const GeneratedWorldKeys &k, const std::string &node,
                                const GeneratedWorldIdentity &id, bool making) {
  impl &d = *_impl;
  std::string now;
  if (d.relays && d.relays->node == node && conference::room_call_client::for_app(app))
    now = verify_generated_world(*d.relays, id, making);
  if (now == d.verified)
    return;
  d.verified = now;
  write<std::string>(app, k.verify, now);
}

std::string verify_generated_world(const conference::room_generated_world &relay,
                                   const GeneratedWorldIdentity &mine, bool making) {
  if (relay.digest.empty())
    return "unchecked: the relay sends no digest";
  if (making || mine.id().empty())
    return "pending";
  const world::world_digest_result &d = mine.digest();
  if (d.digest == relay.digest)
    return "same";
  std::string layers;
  for (const auto &[name, digest] : relay.layers) {
    const auto it = std::find_if(d.layers.begin(), d.layers.end(),
                                 [&](const auto &l) { return l.first == name; });
    if (it == d.layers.end() || it->second != digest)
      layers += (layers.empty() ? "" : ", ") + name;
  }
  return "differs" + (layers.empty() ? std::string() : ": " + layers) +
         (mine.note().empty() ? std::string() : " (" + mine.note() + ")");
}

bool GeneratedWorldRelay::ask(cvc::app &app, const GeneratedWorldKeys &k, const std::string &node,
                              const world::generated_world_params &p) {
  if (!relay_runs(app, node, nullptr, nullptr))
    return false;
  const std::shared_ptr<conference::room_call_client> c =
      conference::room_call_client::for_app(app);
  if (!c)
    return false;
  namespace se = cvc::state_exec;
  write<std::string>(app, k.server_status, "asking the server for a new world");
  const std::weak_ptr<impl> self = _impl;
  c->call("server.regenerate",
          se::make_list({se::value_t(node), se::value_t(world::generated_world_params_json(p))}),
          se::make_dict({}), std::string(), 30.0,
          [self](const conference::room_call_client::outcome &o) {
            const std::shared_ptr<impl> d = self.lock();
            if (!d)
              return;
            std::lock_guard<std::mutex> lk(d->mu);
            d->reply = o.ok ? std::string("the server is making the new world")
                            : (o.code == "forbidden" ? "refused: " : "error: " + o.code + ": ") +
                                  o.message;
            d->replied = true;
          });
  return true;
}

bool GeneratedWorldRelay::login(cvc::app &app, const GeneratedWorldKeys &k) {
  const std::string pw = read_or<std::string>(app, k.server_password, std::string());
  write<std::string>(app, k.server_password, std::string());
  const std::shared_ptr<conference::room_call_client> c =
      conference::room_call_client::for_app(app);
  if (!c) {
    write<std::string>(app, k.server_status, "not joined to a server");
    return false;
  }
  namespace se = cvc::state_exec;
  write<std::string>(app, k.server_status, "logging in");
  const std::weak_ptr<impl> self = _impl;
  c->call("server.rcon", se::make_list({se::value_t(pw)}), se::make_dict({}), std::string(), 30.0,
          [self](const conference::room_call_client::outcome &o) {
            const std::shared_ptr<impl> d = self.lock();
            if (!d)
              return;
            std::lock_guard<std::mutex> lk(d->mu);
            d->reply = o.ok ? std::string("an admin of this server: Regenerate makes its world")
                            : "refused: " + o.message;
            d->replied = true;
          });
  return true;
}

bool save_generated_world(cvc::app &app, const GeneratedWorldKeys &k, const std::string &data_path,
                          const std::string &base_dir) {
  const std::string file = read_or<std::string>(app, k.save_file, std::string());
  try {
    if (data_path.empty())
      throw std::runtime_error("the world has no dataset yet");
    DataSaveOptions o;
    o.exports = read_bool_or(app, k.save_exports, 0) != 0;
    const DataSaved s = data_save_files(app, data_path, file, base_dir, o);
    char mb[32];
    std::snprintf(mb, sizeof mb, "%.1f", double(s.bytes) / (1024.0 * 1024.0));
    write<std::string>(app, k.save_status,
                       "saved " + s.where + " (" + std::to_string(s.files) + " files, " + mb +
                           " MB)");
    return true;
  } catch (const std::exception &e) {
    write<std::string>(app, k.save_status, std::string("error: ") + e.what());
    return false;
  }
}

std::shared_ptr<const world::world_geometry>
generated_world_colliders(const world::generated_world &w) {
  return std::make_shared<const world::world_geometry>(w.geometry());
}

// ── A generated world as a dataset ──────────────────────────────────────────────────────────────

std::vector<cvc::archive::file> generated_world_dataset(DataDecode &d) {
  const std::string text = d.spec.params.empty() ? std::string("{}") : d.spec.params;
  namespace pt = boost::property_tree;
  pt::ptree j;
  try {
    std::istringstream in(text);
    pt::read_json(in, j);
  } catch (const std::exception &e) {
    throw std::runtime_error("generate: generated_world: params are not a JSON object: " +
                             std::string(e.what()));
  }
  // A preset first quick-sets its counts, relief and water level; the fields given then win (F5).
  const world::generated_world_params p = world::effective_world_params(text);
  // SH17d-6f a request of an application in a process of its own (DataSpec::process) has its
  // files parsed there; a sandboxed caller's (DataSpec::sandbox) keeps its principal across.
  SceneSourceOrigin o;
  o.node = d.node;
  o.process = d.spec.process;
  if (!d.spec.sandbox.empty()) {
    auto who = std::make_shared<ScopePrincipal>();
    who->principal = d.spec.sandbox;
    o.sandbox = std::move(who);
  }
  const world::building_library_file library =
      generated_world_library_file(d.app, j.get<std::string>("building_library", ""), d.spec.base,
                                   "data." + d.spec.name, nullptr, &o);
  auto f = std::make_shared<ResolvedFile>();
  const world::generated_world_params here =
      resolve_generated_world_file(d.app, p, d.spec.base, *f);
  // Its spec (the library, the DEM and the theme's assets by content), so its bundle names it.
  std::map<std::string, world::world_input> inputs = world::theme_asset_inputs(d.app, p.theme);
  if (!library.empty())
    inputs[world::world_input_building_library] = library.input;
  if (!here.terrain_file.empty()) {
    inputs[world::world_input_terrain_file] = world::file_input(d.app, here.terrain_file);
    inputs[world::world_input_terrain_file].uri = p.terrain_file;
  }
  const world::world_spec spec = world::world_spec_of(p, inputs);
  world::generated_world_params made = world::world_params_of(spec);
  made.terrain_file = here.terrain_file;
  world::terrain_generator terrain;
  try {
    terrain = generated_world_terrain(d.app, o, made, p.terrain_file, f);
  } catch (const std::exception &e) {
    throw std::runtime_error("generate: generated_world: " + std::string(e.what()));
  }
  auto w = std::make_shared<const world::generated_world>(world::generate_world(
      d.app, made, library.empty() ? nullptr : library.library.get(), std::move(terrain)));
  put_generated(d, w);
  world::world_registry_of(d.app).add(spec);
  return as_files(world::generated_world_bundle(d.app, *w, spec, world::world_digest(*w)));
}

std::string generated_world_data_name(const SceneNode &n) { return n.props.str("data", n.id); }

std::string publish_generated_world(cvc::app &app, const std::string &bind_prefix,
                                    const SceneNode &n,
                                    std::shared_ptr<const world::generated_world> w,
                                    std::vector<std::string> *warnings,
                                    const world::city_bundle_files *bundle,
                                    const GeneratedWorldIdentity *identity) {
  std::shared_ptr<const dataset_identity> ident;
  if (identity && !identity->id().empty())
    ident = std::make_shared<const dataset_identity>(dataset_identity{
        world::world_spec_json(identity->spec()), identity->id(), identity->digest().digest});
  DataSpec spec;
  spec.name = generated_world_data_name(n);
  spec.generate = "generated_world";
  // Named by where it is bound, so each Regenerate replaces this node's dataset in place.
  spec.uri = "generated_world:" +
             resolve_bind(bind_prefix, std::string(kDataRoot) + cvc::state::SEPARATOR + spec.name);
  spec.params = world::generated_world_params_json(w->params);
  spec.base = n.base_dir;
  std::shared_ptr<DataStore> store = DataStore::of(app);
  if (bundle ? !bundle->empty() : cvc::can_write_model_to_memory(".glb")) {
    try {
      // Written here: by its identity when it has one (its manifest names its spec, id, digest).
      const auto written = [&] {
        return identity && !identity->id().empty()
                   ? world::generated_world_bundle(app, *w, identity->spec(), identity->digest())
                   : world::generated_world_bundle(app, *w, CVC_VERSION_STRING);
      };
      return store->put(bind_prefix, spec, as_files(bundle ? *bundle : written()),
                        [w, ident](DataDecode &d) {
                          put_generated(d, w);
                          put_identity(d, ident);
                        });
    } catch (const std::exception &e) {
      warn(warnings, "ari: generated_world '" + n.id + "': its world as a bundle: " + e.what() +
                         "; its physics is the world as made");
    }
  }
  return store->put(bind_prefix, spec, {}, [w, ident](DataDecode &d) {
    put_generated(d, w);
    put_made(d, *w);
    put_identity(d, ident);
  });
}

bool dataset_world_identity(cvc::app &app, const std::string &path, std::string *spec,
                            std::string *id, std::string *digest) {
  cvc::state &root = cvc::state::instance(app);
  cvc::state *n = root.findThroughLinks(path);
  if (!n)
    return false;
  const auto leaf = [&](const char *child) -> std::string {
    cvc::state *c = root.findDescendant(n->fullName() + cvc::state::SEPARATOR + child);
    return c ? c->value() : std::string();
  };
  const std::string its = leaf("world_id");
  if (its.empty())
    return false;
  if (spec)
    *spec = leaf("world_spec");
  if (id)
    *id = its;
  if (digest)
    *digest = leaf("world_digest");
  return true;
}

std::shared_ptr<const world::world_geometry> dataset_world(cvc::app &app, const std::string &path) {
  return output_of<world::world_geometry>(app, path, "world");
}

std::shared_ptr<const world::generated_world> dataset_generated_world(cvc::app &app,
                                                                      const std::string &path) {
  return output_of<world::generated_world>(app, path, "generated");
}

// ── GeneratedWorldRuntime ────────────────────────────────────────────────────────────────────────

struct GeneratedWorldRuntime::impl {
  cvc::app *app = nullptr;
  std::string node;
  std::string prefix;              // the bind prefix: the dataset's link is under it
  std::shared_ptr<SceneNode> spec; // the node, for its dataset's name and directory
  std::string data_path;           // the world's dataset (publish_generated_world)
  std::string base_dir;
  GeneratedWorldKeys keys;
  world::generated_world_params base;
  GeneratedWorldIdentity identity; // its inputs, and the world shown's spec, id and digest
  std::shared_ptr<const world::generated_world> world;
  std::shared_ptr<SceneColliders> colliders = std::make_shared<SceneColliders>();
  std::string sig;
  int preset = 0;
  GeneratedWorldRelay relay; // GB5: the relay's world, while joined to one that runs this node

  // Read the keys and requests; make a new world when asked (GeneratedWorldRuntime::tick).
  bool make(std::vector<std::string> *warnings) {
    cvc::app &a = *app;
    relay.follow(a, keys, node, preset, sig, identity);
    const std::string shown = sig;
    const GeneratedWorldPoll poll = poll_generated_world(a, keys, base, preset, sig, identity);
    if (poll.save)
      save_generated_world(a, keys, data_path, base_dir);
    if (poll.rcon)
      relay.login(a, keys);
    if (!poll.rebuild)
      return false;
    if (poll.asked && relay.ask(a, keys, node, poll.params)) {
      sig = shown; // the relay makes it, and world_on brings it back
      return false;
    }
    try {
      if (!poll.error.empty())
        throw std::runtime_error(poll.error);
      auto f = std::make_shared<ResolvedFile>();
      const world::building_library *library = nullptr;
      world::world_spec made;
      const world::generated_world_params p = identity.made_from(poll, made, *f, &library);
      auto w = std::make_shared<world::generated_world>(
          world::generate_world(a, p, library, identity.terrain_for(made, p, f)));
      identity.shown(a, keys, made, world::world_digest(*w));
      take(w, warnings);
      publish_generated_world_stats(a, keys, *w);
      write<int>(a, keys.progress, 100);
      return true;
    } catch (const std::exception &e) {
      const std::string why = std::string("error: ") + e.what();
      write<std::string>(a, keys.status, why);
      warn(warnings, "ari: generated_world '" + node + "': " + why);
      return false;
    }
  }

  // A new world: its dataset, and the colliders its world.
  void take(std::shared_ptr<const world::generated_world> w, std::vector<std::string> *warnings) {
    world = w;
    data_path = publish_generated_world(*app, prefix, *spec, w, warnings, nullptr, &identity);
    std::shared_ptr<const world::world_geometry> g = dataset_world(*app, data_path);
    colliders->geometry = g ? g : generated_world_colliders(*w);
    ++colliders->revision;
  }
};

GeneratedWorldRuntime::GeneratedWorldRuntime(cvc::app &app, const SceneNode &n,
                                             const std::string &bind_prefix,
                                             std::vector<std::string> *warnings)
    : _impl(std::make_unique<impl>()) {
  impl &d = *_impl;
  d.app = &app;
  d.node = n.id;
  d.prefix = bind_prefix;
  d.spec = std::make_shared<SceneNode>(n);
  d.spec->children.clear();
  d.base_dir = n.base_dir;
  d.base = generated_world_params_from(n);
  d.identity = GeneratedWorldIdentity(app, n, warnings);
  const char *const colors[] = {"material", "risk", "occupancy", "height", "water"};
  int color = 0;
  for (int i = 0; i < 5; ++i)
    if (n.props.str("color", "material") == colors[i])
      color = i;
  d.keys = generated_world_keys(app, n, bind_prefix, d.base, color);
  // A document's world by its id (`world: { id }`): its params into the keys, its preset first.
  const std::optional<world::world_spec> named = document_world_spec(app, n, warnings);
  if (named)
    write_generated_world_spec_keys(app, d.keys, *named);
  world::generated_world_params p0 = read_generated_world_params(app, d.keys, d.base);
  d.preset = p0.preset;
  std::shared_ptr<world::generated_world> w =
      first_generated_world(app, d.keys, n, p0, d.identity, warnings, named ? &*named : nullptr);
  d.sig = d.identity.request_of(p0);
  d.take(w, warnings);
  publish_generated_world_stats(app, d.keys, *w);
  write<int>(app, d.keys.progress, 100);
}

GeneratedWorldRuntime::~GeneratedWorldRuntime() = default;

const std::string &GeneratedWorldRuntime::node() const { return _impl->node; }
std::shared_ptr<const world::generated_world> GeneratedWorldRuntime::world() const {
  return _impl->world;
}
const std::shared_ptr<SceneColliders> &GeneratedWorldRuntime::colliders() const {
  return _impl->colliders;
}
const GeneratedWorldKeys &GeneratedWorldRuntime::keys() const { return _impl->keys; }
const std::string &GeneratedWorldRuntime::data_path() const { return _impl->data_path; }
GeneratedWorldIdentity &GeneratedWorldRuntime::identity() { return _impl->identity; }
const GeneratedWorldIdentity &GeneratedWorldRuntime::identity() const { return _impl->identity; }

bool GeneratedWorldRuntime::tick(std::vector<std::string> *warnings) {
  impl &d = *_impl;
  const bool made = d.make(warnings);
  // world.verify: the world shown against the relay's, while joined to one (GB5 part 2).
  d.relay.check(*d.app, d.keys, d.node, d.identity, false);
  return made;
}

} // namespace ariadne
} // namespace cvc
