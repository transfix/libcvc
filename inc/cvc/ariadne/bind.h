#ifndef CVC_ARIADNE_BIND_H
#define CVC_ARIADNE_BIND_H

// Ariadne state-binding primitives (cvc::ariadne). Pure libcvc — NO ImGui/VTK.
//
// These are the ONE definition of how an Ariadne bind path becomes a live
// cvc::state read/write, shared by BOTH the widget Runtime (src/cvc/ariadne/
// ariadne.cpp) and the scene binder (the cvcGL realizer, §9). Sharing them is the
// point: a widget `bind: demo.show_mesh` and a scene node `visible: demo.show_mesh`
// MUST resolve to the identical state key, or the checkbox and the mesh would drift
// onto two different keys. Lift, never re-hand-roll.

#include <boost/lexical_cast.hpp>
#include <cctype>
#include <cmath>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_key.h>
#include <exception>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// Resolve a bind path to an absolute cvc::state path:
//   leading '/'  -> app-root-absolute (strip the '/')
//   else, prefix -> "<prefix>.<bind>"   (splice on cvc::state::SEPARATOR)
//   else         -> bind as-is (app-root-relative / empty prefix)
// This is verbatim the rule Runtime::Impl::resolve uses for widgets.
inline std::string resolve_bind(const std::string &prefix, const std::string &bind) {
  if (bind.empty())
    return bind;
  if (bind[0] == '/')
    return bind.substr(1);
  if (prefix.empty())
    return bind;
  return prefix + cvc::state::SEPARATOR + bind;
}

// §12 load: follow a TRANSPARENT link node to its terminal target for a READ. A mount's
// parent-scope "hole" is a transparent link (§7.8.3); a bound widget reading it must see THROUGH
// to the granted target, matching what a WRITE already does (state::value(v) routes through a
// writable transparent link). A non-link / opaque / broken / cyclic link stays put (the same
// fallback resolvedValue documents), so this only changes reads of a resolvable transparent link
// — of which an Ariadne tree has none except deliberately-planted holes. Reads use the resolved
// node; SEEDS/WRITES stay on the ORIGINAL node so the link's writability gate still applies (a
// read-only hole keeps its own local value on write, never scribbling the target).
inline cvc::state &read_effective(cvc::state &s) {
  if (s.isLink() && s.linkMode() == cvc::state::link_mode::transparent) {
    const cvc::state::link_resolution lr = s.resolveLink();
    if (lr.kind == cvc::state::link_resolution_kind::resolved && lr.target)
      return *lr.target;
  }
  return s;
}

// The node a read of the absolute bind `path` sees, or nullptr when it has none yet. A hole is
// seen through on every hop, so a bind under it (`tree.a` with `link: {tree: s}`) reads the
// target's descendant `s.a` (cvc::state::findThroughLinks). Creates nothing.
inline cvc::state *read_node(cvc::app &ctx, const std::string &path) {
  return cvc::state::instance(ctx).findThroughLinks(path);
}

// The node a write (or seed) of the absolute bind `path` lands on, made when absent: under a
// read-write hole the target's descendant, under a read-only hole the hole's own local child, so
// the target is never scribbled (cvc::state::childThroughLinks). A read-write hole whose target is
// a read-only one (a load:'s link to its document's read-only hole) throws read_only_error, as a
// write on it does: the writes below swallow it, so the key keeps its value.
inline cvc::state &write_node(cvc::app &ctx, const std::string &path) {
  return cvc::state::instance(ctx).childThroughLinks(path);
}

// Read a state value, seeding it with `def` when the path has no value yet. Never
// throws into a render frame (unreadable/unconvertible -> `def`).
template <typename T> T read_or_seed(cvc::app &ctx, const std::string &path, const T &def) {
  try {
    cvc::state *eff = read_node(ctx, path); // read through a transparent-link hole to its target
    if (!eff || eff->value().empty()) {
      write_node(ctx, path).value(def); // seed the write node: writable hole -> target, else local
      return def;
    }
    return eff->value<T>();
  } catch (const std::exception &) {
    return def;
  }
}

// Read a state value WITHOUT seeding — returns `def` when the path has no value yet
// and never writes. This is for a pure FOLLOWER of a key that some other layer owns
// and seeds (e.g. a scene `visible:` bind reading a key a widget checkbox seeds with
// its own `def:`): a follower must not pre-empt the owner's default. Never throws.
template <typename T> T read_or(cvc::app &ctx, const std::string &path, const T &def) {
  try {
    cvc::state *eff = read_node(ctx, path);
    if (!eff || eff->value().empty())
      return def;
    return eff->value<T>();
  } catch (const std::exception &) {
    return def;
  }
}

// Interpret a state string as a BOOLEAN 0/1, tolerantly. cvc::state backs a bool as an int
// ("1"/"0"), but state_exec renders a bool as "true"/"false" — so an `init:`/action `(state-set
// "flag" "true")` or a bool computed in a program would otherwise be UNREADABLE by an int-backed
// bool widget (value<int>("true") throws). Accept both spellings (and yes/no/on/off), plus any
// numeric (non-zero -> 1); anything else -> `def`. Used ONLY by the bool widgets + visibility
// reads, NEVER by slider_int (a real integer must not be coerced to 0/1).
inline int to_bool_int(const std::string &s, int def) {
  std::string t;
  for (char c : s)
    if (!std::isspace(static_cast<unsigned char>(c)))
      t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (t == "1" || t == "true" || t == "yes" || t == "on" || t == "y" || t == "t")
    return 1;
  if (t == "0" || t == "false" || t == "no" || t == "off" || t == "n" || t == "f")
    return 0;
  try {
    return boost::lexical_cast<int>(s) != 0 ? 1 : 0; // any other numeric -> truthiness
  } catch (const std::exception &) {
    return def;
  }
}

// Read a BOOLEAN state key as 0/1, seeding `def` when unset — the bool analogue of
// read_or_seed<int> (checkbox / menu-toggle), tolerant of the "true"/"false" spelling a
// program/init: writes. Never throws into a frame.
inline int read_bool_or_seed(cvc::app &ctx, const std::string &path, int def) {
  try {
    cvc::state *eff = read_node(ctx, path);
    const std::string v = eff ? eff->value() : std::string();
    if (v.empty()) {
      write_node(ctx, path).value(
          def); // seed the write node (writable-hole aware, as read_or_seed)
      return def;
    }
    return to_bool_int(v, def);
  } catch (const std::exception &) {
    return def;
  }
}

// Read a BOOLEAN state key as 0/1 WITHOUT seeding — the bool analogue of read_or<int> (a scene
// `visible:` follower), tolerant of "true"/"false". Never throws.
inline int read_bool_or(cvc::app &ctx, const std::string &path, int def) {
  try {
    cvc::state *eff = read_node(ctx, path);
    const std::string v = eff ? eff->value() : std::string();
    if (v.empty())
      return def;
    return to_bool_int(v, def);
  } catch (const std::exception &) {
    return def;
  }
}

// Write a state value; swallows read-only / unwritable (never throws into a frame).
// A write equal to the current value is a no-op inside cvc::state (equality guard),
// so re-writing every frame fires observers only on an actual change.
//
// Goes through the typed value<T> setter. Both setters now share one Phase 8 routing
// block, so a write through a writable transparent-link HOLE reaches its resolved target
// (§12) whichever setter is used — but value<T> also records the target's real
// valueTypeName instead of clobbering it to "std::string" the way the string setter does.
// For a std::string T, .value(v) resolves to the (preferred non-template) string overload,
// so text writes are unchanged; int/double writes now land typed. value<T> encodes via the
// same lexical_cast the string path used, so the stored string is byte-identical for a plain
// (non-link) node — this only upgrades the recorded type, never the representation.
template <typename T> void write(cvc::app &ctx, const std::string &path, const T &v) {
  try {
    write_node(ctx, path).value(v);
  } catch (const std::exception &) {
  }
}

// The same reads and writes for a reader of one bind path every frame: `key` keeps the path
// resolved (cvc::state_key, through links as read_node and write_node see it), and walks it again
// only once the state tree's shape changed. bind_key(ctx, path) makes one; kept_key rebinds `key`
// when it names another app or path, so a binding that holds one may change its path.
inline cvc::state_key bind_key(cvc::app &ctx, const std::string &path) {
  return cvc::state_key(ctx, path, cvc::state_key::view::through_links);
}
inline cvc::state_key &kept_key(cvc::state_key &key, cvc::app &ctx, const std::string &path) {
  if (key.context() != &ctx || key.path() != path ||
      key.kind() != cvc::state_key::view::through_links)
    key = bind_key(ctx, path);
  return key;
}
template <typename T> T read_or_seed(cvc::state_key &key, const T &def) {
  try {
    cvc::state *eff = key.find();
    const std::string v = eff ? eff->value() : std::string();
    if (v.empty()) {
      key.get().value(def); // the write view, as write_node seeds
      return def;
    }
    return boost::lexical_cast<T>(v);
  } catch (const std::exception &) {
    return def;
  }
}
template <typename T> T read_or(cvc::state_key &key, const T &def) {
  try {
    cvc::state *eff = key.find();
    const std::string v = eff ? eff->value() : std::string();
    if (v.empty())
      return def;
    return boost::lexical_cast<T>(v);
  } catch (const std::exception &) {
    return def;
  }
}
inline int read_bool_or(cvc::state_key &key, int def) {
  try {
    cvc::state *eff = key.find();
    const std::string v = eff ? eff->value() : std::string();
    if (v.empty())
      return def;
    return to_bool_int(v, def);
  } catch (const std::exception &) {
    return def;
  }
}
template <typename T> void write(cvc::state_key &key, const T &v) {
  try {
    key.get().value(v);
  } catch (const std::exception &) {
  }
}

// One scene-node visibility binding (§9): mirror `source_path` (the resolved
// `visible: <path>` bind) into `target_path` (the node's own `<node>.visible` key).
// Both are absolute state paths resolved once, at realize time — no VTK node pointer
// is captured, so the poll can never dangle into a torn-down node. The node's own
// state_object machinery (SceneNode::handleStateChanged) turns the `.visible` write
// into a setVisible on the owner thread.
struct SceneVisibilityBinding {
  std::string source_path;     // resolved bind path some widget layer OWNS (+ seeds)
  std::string target_path;     // the node's `<node-state-path>.visible` key
  bool default_visible = true; // fallback ONLY while the source has no value yet
  // The two paths kept resolved between polls (bind_key), and the two nodes as the last poll left
  // them (each one's revision): the poll's own, so a const binding keeps them too.
  mutable cvc::state_key source_key, target_key;
  mutable const cvc::state *seen_source = nullptr, *seen_target = nullptr;
  mutable std::uint64_t seen_source_rev = 0, seen_target_rev = 0;
  mutable std::uint64_t seen_epoch = 0; // the tree's shape then: a node made again is not the one
  mutable bool seen = false;
};

// Poll every visibility binding once and mirror source -> node `.visible`. Reads and
// writes cvc::state only (no VTK) — safe to call each frame from the host render
// loop. The source is read WITHOUT seeding: a scene `visible:` bind is a follower, so
// whichever widget owns the key (e.g. a checkbox with its own `def:`) is the sole
// seeder — the node's `default_visible` is only a fallback until then, and is never
// written into the shared source key. Reading as int matches the 0/1 encoding the
// widgets use; the write to the node key no-ops unless the value actually changed.
// Call from the owner/render thread so the node's setVisible runs inline the frame. Both paths
// stay resolved between polls (bind_key), so a frame costs no walk from the root while the tree's
// shape holds still, and a binding whose source and target are the nodes the last poll saw, both
// unwritten since (state::revision), is left as that poll left it.
inline void sync_scene_visibility(cvc::app &app,
                                  const std::vector<SceneVisibilityBinding> &bindings) {
  for (const SceneVisibilityBinding &b : bindings) {
    cvc::state_key &src = kept_key(b.source_key, app, b.source_path);
    cvc::state_key &dst = kept_key(b.target_key, app, b.target_path);
    cvc::state *s = nullptr, *t = nullptr;
    try {
      s = src.find();
      t = &dst.get();
    } catch (const std::exception &) {
      b.seen = false;
    }
    if (b.seen && t && t->structureEpoch() == b.seen_epoch && s == b.seen_source &&
        t == b.seen_target && (!s || s->revision() == b.seen_source_rev) &&
        t->revision() == b.seen_target_rev)
      continue;
    const int v = read_bool_or(src, b.default_visible ? 1 : 0); // visible = a bool
    write<int>(dst, v);
    b.seen = t != nullptr;
    b.seen_source = s;
    b.seen_target = t;
    b.seen_source_rev = s ? s->revision() : 0;
    b.seen_target_rev = t ? t->revision() : 0;
    b.seen_epoch = t ? t->structureEpoch() : 0;
  }
}

// A node's clip planes with at least one BOUND offset (§9 clip: `offset: <path>`), e.g. a slider
// sliding a cut. Like SceneVisibilityBinding it holds absolute state paths only, resolved once at
// realize time, never a node pointer. `planes` is the node's WHOLE plane list in order (box faces
// included), in the node's own coordinates with unit normals; each frame sync_scene_clip re-derives
// it -- a bound plane passes through origin + offset·n̂ -- and writes the node's `clip_planes` key
// (px,py,pz,nx,ny,nz per plane) when it changed. The node applies a same-count change in place.
struct SceneClipBinding {
  struct Plane {
    double origin[3] = {0.0, 0.0, 0.0};
    double normal[3] = {0.0, 0.0, 1.0}; // unit
    double offset = 0.0;       // the literal offset; the fallback while offset_source is unset
    std::string offset_source; // resolved bind path (read WITHOUT seeding); empty = literal
    cvc::state_key offset_key; // `offset_source`, kept resolved between polls (bind_key)
  };
  std::string target_path; // the node's `<node-state-path>.clip_planes` key
  std::vector<Plane> planes;
  std::string last; // the planes last written, so an unchanged frame writes nothing
};

// The `clip_planes` encoding of `planes` with their offsets as given (`offsets[i]` for plane i):
// each plane through origin + offset·n̂. 17 significant digits round-trip the doubles exactly.
inline std::string clip_planes_csv(const std::vector<SceneClipBinding::Plane> &planes,
                                   const std::vector<double> &offsets) {
  std::ostringstream o;
  o << std::setprecision(17);
  for (std::size_t i = 0; i < planes.size(); ++i) {
    const SceneClipBinding::Plane &p = planes[i];
    const double d = i < offsets.size() ? offsets[i] : p.offset;
    for (int k = 0; k < 3; ++k)
      o << (i || k ? "," : "") << p.origin[k] + d * p.normal[k];
    for (int k = 0; k < 3; ++k)
      o << "," << p.normal[k];
  }
  return o.str();
}

// Poll every clip binding once: read the bound offsets (falling back to the literal while a key is
// unset, a non-number counting as unset), and write the node's planes when they changed. State
// only (no VTK) — call each frame on the owner/render thread (tick_scene does) so the node moves
// its planes inline.
inline void sync_scene_clip(cvc::app &app, std::vector<SceneClipBinding> &bindings) {
  for (SceneClipBinding &b : bindings) {
    std::vector<double> offsets(b.planes.size());
    for (std::size_t i = 0; i < b.planes.size(); ++i) {
      SceneClipBinding::Plane &p = b.planes[i];
      const double v =
          p.offset_source.empty()
              ? p.offset
              : read_or<double>(kept_key(p.offset_key, app, p.offset_source), p.offset);
      offsets[i] = std::isfinite(v) ? v : p.offset;
    }
    std::string csv = clip_planes_csv(b.planes, offsets);
    if (csv == b.last)
      continue;
    write<std::string>(app, b.target_path, csv);
    b.last = std::move(csv);
  }
}

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_BIND_H
