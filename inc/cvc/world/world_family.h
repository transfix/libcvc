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

#ifndef __CVC_WORLD_WORLD_FAMILY_H__
#define __CVC_WORLD_WORLD_FAMILY_H__

// World families, splits and sealed sets (docs/roadmap/WORLD_IDENTITY.md section 7, WI4): many
// worlds named by one file, which of them play which role, and a set kept sealed until a campaign
// opens it, once.
//
//   world_family f = world_family::from_json(text);       // cvc.world_family/1
//   world_spec s = f.member(17);                          // seed 17, ranged params drawn
//   std::string id = world_id(s);                         // the same on every platform
//   world_split sp = world_split_from_json(split_text);   // cvc.world_split/1
//   std::vector<std::string> ids = world_split_members(sp, "train", &f);
//   sealed_store store("/campaign/sealed");               // a directory the caller names
//   std::string digest = store.seal(manifest_text);       // cvc.world_manifest/1
//   std::string manifest = store.open(digest, "campaign-3"); // once per campaign, logged
//
// Nothing here knows what the worlds are for: a manifest's per-world payload (pairs, episodes,
// anything) is kept as it was given and returned with the manifest's bytes.

#include <cstdint>
#include <cvc/world/world_spec.h>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace world {

// ── a family ──

// One ranged parameter: the values a member may take, in order.
struct world_param_range {
  enum class kind { step, integer, choice };
  kind type = kind::integer;
  // step: lo, hi and the step in millionths (hi - lo a whole number of steps); integer: lo and hi.
  std::int64_t lo = 0, hi = 0, step = 0;
  // choice: each value as a spec writes it (a decimal, an integer or a JSON string), in order.
  std::vector<std::string> choices;

  std::uint64_t count() const; // how many values
  // The k-th value (k < count()) as a spec writes it: step lo + step * k, integer lo + k, or
  // choices[k].
  std::string value(std::uint64_t k) const;
};

// A generator, a base spec, ranges per parameter, a seed range and inputs:
//
//   {"format": "cvc.world_family/1",
//    "generator": {"name": "generated_world", "version": 1},
//    "base": {"half_m": 300, "city": "districts"},
//    "ranges": {"amp_m": {"step": [10, 60, 2.5]}, "buildings": {"int": [30, 300]},
//               "preset": {"choice": ["standard", "urban"]}},
//    "seeds": [1, 99999],
//    "inputs": {"building_library": {"sha256": "...", "uri": "..."}}}
//
// base holds every parameter not ranged (one left out takes the spec's default, as a spec does);
// a parameter is in base or ranged, not both, and never "seed": member i's seed is i. Values are
// written as a spec writes them (enums by name, reals at millionths). step bounds and steps are
// decimals of at most six fractional digits (no exponent), int bounds integers, choice values
// distinct. Every value a range can give must be one the spec reads back as itself (so a half_m
// below the spec's 50 m clamp is refused).
//
// Its canonical bytes are written like a spec's: one line, keys sorted, reals as decimals by
// integer arithmetic, choices in the order given, inputs by SHA-256 only:
//
//   {"base":{...},"format":"cvc.world_family/1","generator":{"name":...,"version":...},
//    "inputs":{"<name>":{"sha256":"<hex>"}},"ranges":{"<param>":{"step":[lo,hi,s]}|{"int":[lo,hi]}
//    |{"choice":[v,...]}},"seeds":[first,last]}
//
// and its id is their SHA-256, lowercase hex.
//
// Member i (first <= i <= last) is a world spec: base, each ranged parameter's draw, seed i, the
// family's generator, version and inputs. A parameter's draw is integer work only, the same on
// every platform:
//
//   key   = the family's id + "/" + i in decimal + "/" + the parameter's name
//   state = the first 8 bytes of SHA-256(key), little-endian
//   next  = splitmix64: state += 0x9e3779b97f4a7c15; z = state;
//           z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9; z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
//           return z ^ (z >> 31)
//   k     = the first next() r with r >= (2^64 - n) mod n, taken mod n (n = the range's count;
//           unbiased), and the value is the range's value(k).
class world_family {
public:
  // Reads a family (strict: unknown keys, a key given twice, a parameter the spec does not know,
  // an empty or reversed range, a range and a base value for one parameter, a malformed SHA-256
  // throw std::invalid_argument naming it).
  static world_family from_json(const std::string &text);

  const std::string &generator() const { return _generator; }
  int version() const { return _version; }
  std::uint64_t first() const { return _first; } // the seed range, inclusive
  std::uint64_t last() const { return _last; }
  // Every parameter not ranged, as the spec writes it.
  const std::map<std::string, std::string> &base() const { return _base; }
  const std::map<std::string, world_param_range> &ranges() const { return _ranges; }
  const std::map<std::string, world_input> &inputs() const { return _inputs; }

  std::string canonical() const;
  std::string json() const; // the same with each input's URI hint: what a file holds
  const std::string &id() const { return _id; }

  bool contains(std::uint64_t i) const { return i >= _first && i <= _last; }
  // Member i's spec; std::out_of_range outside the seed range.
  world_spec member(std::uint64_t i) const;
  // world_id(member(i)).
  std::string member_id(std::uint64_t i) const;
  // The index into `param`'s range values member i draws.
  std::uint64_t draw(std::uint64_t i, const std::string &param) const;

private:
  std::string _generator;
  int _version = 0;
  std::map<std::string, std::string> _base;
  std::map<std::string, world_param_range> _ranges;
  std::uint64_t _first = 0, _last = 0;
  std::map<std::string, world_input> _inputs;
  std::string _id;
};

// ── libcvc's families, by name (docs/roadmap/NAV_RUN_COLLECTIONS.md section 6) ──
//
// The families in src/cvc/world/families/, compiled into the library byte for byte: every host
// (native, wasm, pycvc) has the same ones, and none is searched for on disk (WORLD_IDENTITY.md
// F4). A name always means one family: world_family_test pins each name to its id and to some
// member ids, so a family's worlds never change under its name, and a changed family is a new
// name. "cvc:<name>" names one wherever a family file is taken (world_family_from_ref; a split's
// family; `cvc terrain family cvc:town`).
//
//   world_family f = world_family_named("town");
//   world_family g = world_family_from_ref("cvc:town"); // or a family file's path
//   for (const std::string &n : world_family_names()) ...
//
// libcvc ships families, never splits: which members a campaign trains on, holds out or seals is
// the campaign's (NAV_RUN_COLLECTIONS.md Q4). A new split takes the convention of
// WORLD_IDENTITY.md section 7: train 1-99,999, validation 100,000-199,999, test from 200,000 up.

// The prefix that makes a family reference a name.
inline const char *world_family_name_prefix() { return "cvc:"; }

// Every family libcvc ships, by name, sorted.
std::vector<std::string> world_family_names();
// A shipped family's file, its bytes as shipped; std::nullopt for a name libcvc does not ship.
std::optional<std::string> world_family_text(const std::string &name);
// A shipped family by name (with or without "cvc:"). Throws std::invalid_argument naming the
// names there are when libcvc ships none of that name.
world_family world_family_named(const std::string &name);
// The name of the shipped family with this id, or "" when libcvc ships none.
std::string world_family_name_of(const std::string &id);
// Whether a family reference is a name ("cvc:<name>") rather than a file's path.
bool is_world_family_name(const std::string &ref);
// A family from a reference: "cvc:<name>" is world_family_named, anything else a family file's
// path, read here (std::runtime_error when it cannot be read).
world_family world_family_from_ref(const std::string &ref);

// One shipped family as `cvc terrain families` lists it.
struct world_family_entry {
  std::string name, id;
  std::uint64_t first = 0, last = 0; // its seed range
  std::string ranged;                // its ranges: "amp_m 15..35 step 5, buildings 80..160"
  std::string base; // its base where it is not the spec's default: "city none, half_m 300"
};
// Every shipped family, in name order.
std::vector<world_family_entry> world_family_entries();
// A range as `cvc terrain families` writes it: "15..35 step 5", "80..160", "standard|urban".
std::string world_param_range_text(const world_param_range &r);
// The listing `cvc terrain families` prints: a table, or with `json` one JSON object a line
// ({"name","id","seeds":[first,last],"base":{...},"ranges":{...}}, base and ranges as the
// family's canonical bytes write them).
std::string world_families_listing(bool json = false);

// ── a split ──

// One role's worlds: a family's members by index range, worlds by id, or a sealed manifest.
struct world_split_role {
  std::string sealed; // a sealed manifest's SHA-256, or "" when the role lists its worlds
  std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges; // inclusive, sorted, disjoint
  std::vector<std::string> ids;                                // full world ids, sorted
};

// Which worlds play which role (train, validation, test, or any name of lowercase letters,
// digits, '_' and '-'):
//
//   {"format": "cvc.world_split/1", "family": "<family id>",
//    "roles": {"train": [[1, 9999]], "validation": [[10000, 10999], "<world id>"],
//              "test": "sealed:<manifest sha256>"}}
//
// A role lists index ranges [lo, hi] of the family's members and full world ids (for worlds
// outside the family, such as a data world), or names a sealed manifest by its SHA-256. family is
// needed when some role lists index ranges; it may be written "cvc:<name>" for a family libcvc
// ships, read as that family's id, so the split's canonical bytes and id are the same either way.
// Roles never share a world: ranges in two roles that overlap, or an id in two roles, throw
// std::invalid_argument (world_split_check also compares the listed ids with the family's
// members).
//
// Canonical bytes: keys sorted, each role's ranges sorted with adjacent ones joined, then its ids
// sorted; the id is their SHA-256. A role's worlds are taken in that order.
struct world_split {
  std::string family;
  std::map<std::string, world_split_role> roles;
};

world_split world_split_from_json(const std::string &text);
std::string world_split_canonical(const world_split &s);
std::string world_split_id(const world_split &s);

// The split's family when it is one libcvc ships (world_family_name_of(s.family) is not empty),
// else std::nullopt: such a split needs no family file to list its index ranges.
std::optional<world_family> world_split_family(const world_split &s);

// How many worlds a role lists (std::invalid_argument for a sealed or unknown role).
std::uint64_t world_split_count(const world_split &s, const std::string &role);
// A role's world ids: its ranges' members, then its ids. `family` is the split's family (needed
// when the role has ranges; its id must be the split's). A sealed role throws
// std::invalid_argument naming its manifest: open it from its sealed store.
std::vector<std::string> world_split_members(const world_split &s, const std::string &role,
                                             const world_family *family = nullptr);
// Checks a split against its family: the ids match, every range is inside the seed range, and no
// listed id is a member some role's range already holds. Throws std::invalid_argument.
void world_split_check(const world_split &s, const world_family &family);

// ── a manifest and the sealed store ──

// What a sealed role holds: world ids, each with an optional embedded spec (which must hash to
// the id) and an optional payload of any JSON the caller wants kept with it:
//
//   {"format": "cvc.world_manifest/1",
//    "worlds": [{"id": "<world id>", "spec": {...}, "payload": {"pairs": [...]}}, ...]}
struct world_manifest_entry {
  std::string id;
  std::optional<world_spec> spec;
};
// Reads a manifest (strict: no worlds, an id given twice, a spec whose id is not its entry's, an
// unknown key throw std::invalid_argument). The payloads are not interpreted.
std::vector<world_manifest_entry> world_manifest_read(const std::string &text);

// One line of a sealed store's open log.
struct sealed_open_entry {
  std::string time;     // UTC, ISO 8601 to the second
  std::string campaign; // who asked
  std::string digest;   // which manifest
  std::string user, host;
  std::string outcome; // "opened" (this campaign's first), "again" (forced) or "refused"
};

// A second open of one manifest by one campaign, without `again`. It is in the log.
class sealed_open_refused : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// A store of sealed manifests in a directory the caller names (WORLD_IDENTITY.md Q6: outside any
// repository that trains on them). Custody of the directory stays with whoever runs the campaign.
//
//   <dir>/sealed/<digest>.json            each manifest's bytes, as given, read-only
//   <dir>/opens/<digest>/<sha256(campaign)>/  made once, atomically, by a campaign's first open
//   <dir>/open.log                        one JSON line per open, appended, never rewritten
class sealed_store {
public:
  explicit sealed_store(std::string dir) : _dir(std::move(dir)) {}
  const std::string &dir() const { return _dir; }

  // Checks the manifest (world_manifest_read), writes it and returns its digest: the SHA-256 of
  // its bytes. Sealing the same bytes again returns the same digest.
  std::string seal(const std::string &manifest);
  bool has(const std::string &digest) const;

  struct open_request {
    std::string campaign;
    bool again = false; // open it though this campaign has: logged as "again"
    // Who opens it and when; empty takes this host's user and name and the time now.
    std::string user, host, time;
  };
  // The manifest's bytes, after appending the open to the log. A campaign's second open throws
  // sealed_open_refused (and the log says "refused") unless `again`. A digest the store does not
  // hold, or whose bytes no longer hash to it, throws std::invalid_argument and is not logged.
  std::string open(const std::string &digest, const open_request &r);
  std::string open(const std::string &digest, const std::string &campaign, bool again = false);

  // The open log, oldest first.
  std::vector<sealed_open_entry> log() const;

private:
  std::string _dir;
};

} // namespace world
} // namespace cvc

#endif // __CVC_WORLD_WORLD_FAMILY_H__
