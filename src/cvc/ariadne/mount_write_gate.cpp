/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// What a sandbox process may write into the shell's tree (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5,
// SH17b): see mount_write_gate.h.

#include <algorithm>
#include <cctype>
#include <cvc/ariadne/mount_write_gate.h>
#include <cvc/ariadne/sandbox.h> // kSandboxStateNodeBytes, kSandboxStateNodes
#include <cvc/ariadne/scene_world.h>    // kPhysicsInputs, kSceneWorldInputs
#include <cvc/ariadne/world_spawns.h>   // kSpawnInputs
#include <cvc/ariadne/world_vehicles.h> // kVehicleInputs, kEntityInputs
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_message.h>
#include <iterator>
#include <span>
#include <string_view>
#include <utility>

namespace cvc::ariadne {

namespace {

bool padded(const std::string &s) {
  return std::isspace(static_cast<unsigned char>(s.front())) ||
         std::isspace(static_cast<unsigned char>(s.back()));
}

// PATH's segments, or none when one is empty or padded (the tree would trim or skip it onto
// another key).
std::vector<std::string> canonical_segments(const std::string &path) {
  std::vector<std::string> out;
  if (path.empty())
    return out;
  std::size_t start = 0;
  for (;;) {
    const std::size_t dot = path.find(cvc::state::SEPARATOR[0], start);
    std::string seg =
        path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    if (seg.empty() || padded(seg))
      return {};
    out.push_back(std::move(seg));
    if (dot == std::string::npos)
      return out;
    start = dot + 1;
  }
}

bool at_or_below(const std::string &path, const std::string &prefix) {
  return path == prefix ||
         (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
          path[prefix.size()] == cvc::state::SEPARATOR[0]);
}

// Whether `id` is `pattern`, where each {name} in the pattern stands for one or more characters
// (a row's placeholder in a window's id, filled as the row is drawn).
bool id_matches(std::string_view pattern, std::string_view id) {
  const std::size_t open = pattern.find('{');
  const std::size_t close = open == std::string_view::npos ? open : pattern.find('}', open);
  if (close == std::string_view::npos)
    return pattern == id;
  if (id.size() <= open || id.substr(0, open) != pattern.substr(0, open))
    return false;
  for (std::size_t n = open + 1; n <= id.size(); ++n)
    if (id_matches(pattern.substr(close + 1), id.substr(n)))
      return true;
  return false;
}

bool subtree_op(cvc::state_mutation_op op) {
  return op == cvc::state_mutation_op::delete_subtree || op == cvc::state_mutation_op::reset_node;
}

const char *op_words(cvc::state_mutation_op op) {
  switch (op) {
  case cvc::state_mutation_op::set_value:
    return "a value";
  case cvc::state_mutation_op::set_data:
    return "data";
  case cvc::state_mutation_op::set_comment:
    return "a comment";
  case cvc::state_mutation_op::set_hidden:
    return "a hidden flag";
  case cvc::state_mutation_op::set_read_only:
    return "a read-only flag";
  case cvc::state_mutation_op::touch:
    return "a touch";
  case cvc::state_mutation_op::reset_node:
    return "a reset";
  case cvc::state_mutation_op::delete_subtree:
    return "a delete";
  case cvc::state_mutation_op::delegate_subtree:
    return "a delegation";
  case cvc::state_mutation_op::revoke_delegation:
    return "a revocation";
  case cvc::state_mutation_op::set_property:
    return "a property";
  }
  return "an operation";
}

// SH17d-11 whether the write is a value on one of the action caps a document asks for itself: that
// key of its own mount's ariadne.limits, and nothing above or below it.
bool asks_own_cap(cvc::state_mutation_op op, const std::vector<std::string> &rest) {
  return op == cvc::state_mutation_op::set_value && rest.size() == 3 && rest[0] == "ariadne" &&
         rest[1] == "limits" &&
         std::find(kOwnActionCaps.begin(), kOwnActionCaps.end(), rest[2]) != kOwnActionCaps.end();
}

std::string join(const std::vector<std::string> &segs, std::size_t n) {
  std::string out;
  for (std::size_t i = 0; i < n && i < segs.size(); ++i)
    out += (i ? std::string(cvc::state::SEPARATOR) : std::string()) + segs[i];
  return out;
}

} // namespace

MountWriteGate::MountWriteGate(std::string root)
    : _root(std::move(root)), _root_segments(canonical_segments(_root)),
      _caps(cvc::sandbox_buffer_caps()) {}

void MountWriteGate::set_holes(std::vector<Hole> holes) {
  std::lock_guard<std::mutex> l(_mu);
  _holes = std::move(holes);
}

void MountWriteGate::set_own_windows(std::vector<std::string> windows,
                                     std::vector<std::string> tabs) {
  std::lock_guard<std::mutex> l(_mu);
  _windows = std::move(windows);
  _tabs = std::move(tabs);
}

void MountWriteGate::set_datasets(std::vector<std::string> entries) {
  std::lock_guard<std::mutex> l(_mu);
  if (entries != _datasets)
    _datasets = std::move(entries);
}

void MountWriteGate::set_dataset_outputs(std::vector<std::string> paths) {
  std::lock_guard<std::mutex> l(_mu);
  if (paths != _outputs)
    _outputs = std::move(paths);
}

std::string MountWriteGate::dataset_refusal(const cvc::state_mutation &m) const {
  const bool subtree = subtree_op(m.op);
  const auto owned = [&](const std::string &key, const std::string &what) {
    if (at_or_below(m.path, key))
      return "a key the shell owns (its dataset's " + what + ")";
    if (subtree && at_or_below(key, m.path))
      return std::string(op_words(m.op)) + " that takes its dataset's " + what + " with it";
    return std::string();
  };
  for (const std::string &entry : _datasets)
    for (const std::string_view leaf : kDatasetStatusLeaves)
      if (std::string why =
              owned(entry + cvc::state::SEPARATOR + std::string(leaf), std::string(leaf));
          !why.empty())
        return why;
  // SH17d-10 an output it holds by reference: the store's, by its name.
  for (const std::string &path : _outputs) {
    const std::size_t dot = path.rfind(cvc::state::SEPARATOR);
    if (std::string why =
            owned(path, "output " + path.substr(dot == std::string::npos ? 0 : dot + 1));
        !why.empty())
      return why;
  }
  return std::string();
}

std::vector<MountWriteGate::Hole> MountWriteGate::holes() const {
  std::lock_guard<std::mutex> l(_mu);
  return _holes;
}

void MountWriteGate::set_codecs(std::set<std::string> codecs) {
  std::lock_guard<std::mutex> l(_mu);
  _codecs = std::move(codecs);
}

std::set<std::string> MountWriteGate::sandbox_codecs() {
  const std::vector<std::string> types = cvc::buffer_check_types();
  return std::set<std::string>(types.begin(), types.end());
}

void MountWriteGate::set_buffer_caps(const cvc::buffer_caps &caps) {
  std::lock_guard<std::mutex> l(_mu);
  _caps = caps;
}

void MountWriteGate::applied(const cvc::state_mutation &m) {
  std::lock_guard<std::mutex> l(_mu);
  if (m.op == cvc::state_mutation_op::set_data) {
    const cvc::buffer_check c = m.payload.kind == cvc::state_payload_kind::inline_bytes
                                    ? cvc::check_buffer(m.type_name, m.payload.inline_bytes.data(),
                                                        m.payload.inline_bytes.size())
                                    : cvc::buffer_check{};
    _data[m.path] = c.refusal.empty() ? c.bytes : 0;
  } else if (subtree_op(m.op)) {
    // Not a range from lower_bound: "a.b-c" sorts between "a.b" and "a.b.c".
    for (auto it = _data.begin(); it != _data.end();)
      it = at_or_below(it->first, m.path) ? _data.erase(it) : std::next(it);
  }
}

std::uint64_t MountWriteGate::data_bytes() const {
  std::lock_guard<std::mutex> l(_mu);
  std::uint64_t n = 0;
  for (const auto &[path, bytes] : _data)
    n += bytes;
  return n;
}

bool MountWriteGate::plain_type(const std::string &t) {
  // The names cvc::app registers for the plain values a state value holds (app.cpp's
  // registerDefaultTypes), and none: what a value written from text carries.
  static constexpr const char *kPlain[] = {
      "",      "std::string",   "bool",           "char",
      "int",   "unsigned char", "unsigned short", "unsigned int",
      "float", "double",        "int64",          "uint64"};
  return std::any_of(std::begin(kPlain), std::end(kPlain), [&](const char *p) { return t == p; });
}

bool MountWriteGate::below_root(const std::string &path, std::vector<std::string> &rest) const {
  if (_root_segments.empty() || !at_or_below(path, _root))
    return false;
  // Bounded before it is split: what lies below the root is at most kMountWritePathMax bytes.
  if (path.size() > _root.size() && path.size() - _root.size() - 1 > kMountWritePathMax)
    return false;
  const std::vector<std::string> segs = canonical_segments(path);
  if (segs.size() < _root_segments.size() ||
      segs.size() - _root_segments.size() > kMountWriteDepthMax)
    return false;
  for (std::size_t i = 0; i < _root_segments.size(); ++i)
    if (segs[i] != _root_segments[i])
      return false;
  rest.assign(segs.begin() + static_cast<std::ptrdiff_t>(_root_segments.size()), segs.end());
  return true;
}

std::string MountWriteGate::refusal(const cvc::state_mutation &m) const {
  std::vector<std::string> rest;
  if (!below_root(m.path, rest))
    return at_or_below(m.path, _root)
               ? "a path that is not canonical, or deeper than 16 segments or longer than 512 "
                 "bytes below its mount"
               : std::string("a write outside its mount");
  // Operation. Delegations skip every shard gate, and flags and comments are no program's.
  switch (m.op) {
  case cvc::state_mutation_op::set_value:
  case cvc::state_mutation_op::set_data:
  case cvc::state_mutation_op::touch:
  case cvc::state_mutation_op::reset_node:
  case cvc::state_mutation_op::delete_subtree:
    break;
  case cvc::state_mutation_op::delegate_subtree:
  case cvc::state_mutation_op::revoke_delegation:
    return std::string(op_words(m.op));
  default:
    return std::string(op_words(m.op)) + ", which no program writes";
  }
  // Size.
  const std::size_t bytes =
      m.string_value.size() + m.type_name.size() +
      (m.payload.kind == cvc::state_payload_kind::inline_bytes ? m.payload.inline_bytes.size() : 0);
  if (bytes > kMountWriteValueMax)
    return "a value larger than 1 MiB (" + std::to_string(bytes) + " bytes)";
  // Type: a plain value, or data in a listed buffer codec, so that no other decoder runs on the
  // child's bytes; and those bytes checked (SH17d: the header against the bytes, every index, the
  // caps) before the codec's decoder sees them.
  if (m.op == cvc::state_mutation_op::set_data) {
    cvc::buffer_caps caps;
    {
      std::lock_guard<std::mutex> l(_mu);
      if (!_codecs.count(m.type_name) || !cvc::has_buffer_check(m.type_name))
        return "data of type '" + m.type_name.substr(0, 64) + "'";
      caps = _caps;
    }
    if (m.payload.kind != cvc::state_payload_kind::inline_bytes)
      return "data of type '" + m.type_name + "' that is not inline";
    const cvc::buffer_check c = cvc::check_buffer(m.type_name, m.payload.inline_bytes.data(),
                                                  m.payload.inline_bytes.size(), caps);
    if (!c.refusal.empty())
      return "data of type '" + m.type_name + "' (" + c.refusal + ")";
  } else {
    if (m.payload.kind != cvc::state_payload_kind::none)
      return std::string(op_words(m.op)) + " with a payload";
    if (m.op == cvc::state_mutation_op::set_value && !plain_type(m.type_name))
      return "a value of type '" + m.type_name.substr(0, 64) + "'";
  }
  // Owner.
  const bool subtree = subtree_op(m.op);
  if (rest.empty() && subtree)
    return std::string(op_words(m.op)) + " of its mount's root";
  if (!rest.empty()) {
    const std::string &top = rest[0];
    if (top == "tree" && rest.size() == 3 && m.op == cvc::state_mutation_op::set_value &&
        (rest[2] == "open" || rest[2] == "tab")) {
      // SH17d-8 its own window's open, its own tab set's tab: the document's, as in process.
      std::lock_guard<std::mutex> l(_mu);
      const std::vector<std::string> &own = rest[2] == "open" ? _windows : _tabs;
      if (std::none_of(own.begin(), own.end(),
                       [&](const std::string &id) { return id_matches(id, rest[1]); }))
        return "a key the shell owns (tree)";
    } else if (top == "tree" || (top == "ariadne" && !asks_own_cap(m.op, rest)) || top == "args" ||
               top == "argv") {
      return "a key the shell owns (" + top + ")";
    }
    if (world_running()) {
      // SH17d-8b a subsystem's keys are its world's while it runs, but for its inputs
      // (world_inputs.h): a value on one of them is the document's, as in process.
      const std::span<const std::string> segments(rest);
      const auto world_owns = [&](std::span<const std::string_view> inputs, std::size_t below,
                                  const std::string &owner) -> std::string {
        if (m.op == cvc::state_mutation_op::set_value && rest.size() > below &&
            world_input_listed(inputs, segments.subspan(below)))
          return std::string();
        return "a key its world owns (" + owner + ")";
      };
      std::string why;
      if (top == "physics")
        why = world_owns(kPhysicsInputs, 1, top);
      else if (top == "vehicles")
        why = world_owns(kVehicleInputs, 1, top);
      else if (top == "entities")
        why = world_owns(kEntityInputs, 1, top);
      else if (top == "spawns")
        why = world_owns(kSpawnInputs, 1, top);
      else if (top == "scene" && (rest.size() == 1 ? subtree : rest[1] == "world"))
        why = world_owns(kSceneWorldInputs, 2, "scene.world");
      if (!why.empty())
        return why;
    }
  }
  std::lock_guard<std::mutex> l(_mu);
  if (std::string why = dataset_refusal(m); !why.empty())
    return why;
  for (const Hole &h : _holes) {
    if (m.path == h.path) {
      if (m.op != cvc::state_mutation_op::set_value)
        return std::string(op_words(m.op)) + " on a settings hole";
      if (!h.writable)
        return "a write through a read-only settings hole";
      continue; // through the hole, to its target (check_apply sees where it leads)
    }
    if (at_or_below(m.path, h.path))
      return "a key below a settings hole";
    if (subtree && at_or_below(h.path, m.path))
      return std::string(op_words(m.op)) + " that takes a settings hole with it";
  }
  return std::string();
}

std::string MountWriteGate::check_apply(cvc::app &app, const cvc::state_mutation &m) const {
  std::vector<std::string> rest;
  if (!below_root(m.path, rest))
    return "a write outside its mount";
  {
    // SH17d-9 as the shell has its datasets now: one bound since the write was admitted counts.
    std::lock_guard<std::mutex> l(_mu);
    if (std::string why = dataset_refusal(m); !why.empty())
      return why;
  }
  cvc::state *cur = cvc::state::instance(app).findDescendant(_root);
  // Through the tree as the apply walks it (physical children): a link node on the way is the
  // shell's.
  for (std::size_t i = 0; cur && i < rest.size(); ++i) {
    cvc::state *child = cur->findDescendant(rest[i]);
    if (!child)
      break; // the rest is made by the write: no link below
    if (child->isLink()) {
      const std::string at = _root + cvc::state::SEPARATOR + join(rest, i + 1);
      // A write lands where a writable transparent link leads, and on the link node itself (its
      // own value, its own children) through any other link, as in process
      // (state::childThroughLinks, value(v)); that is inside the mount, wherever the link leads.
      const bool through =
          child->linkMode() == cvc::state::link_mode::transparent && child->linkWritable();
      if (i + 1 < rest.size()) {
        if (through)
          return "a write below a link (" + at + ")";
        cur = child; // on its own children, which may hold links of their own
        continue;
      }
      if (subtree_op(m.op)) {
        // 5.4 a link inside the mount (a nested load:'s hole) may go, as in process; the scan
        // below sees what it takes with it. One that leads outside is the shell's.
        if (!at_or_below(child->linkTarget(), _root))
          return std::string(op_words(m.op)) + " on a link (" + at + ")";
        cur = child;
        break;
      }
      if (m.op != cvc::state_mutation_op::set_value)
        return std::string(op_words(m.op)) + " on a link (" + at + ")";
      if (!through)
        return std::string(); // on the link node's own value: its target is never written
      const cvc::state::link_resolution r = child->resolveLink();
      if (r.kind != cvc::state::link_resolution_kind::resolved || !r.target)
        return "a write through a link that leads nowhere (" + at + ")";
      const std::string target = r.target->fullName();
      bool lands = at_or_below(target, _root);
      {
        std::lock_guard<std::mutex> l(_mu);
        for (const Hole &h : _holes)
          lands = lands || (h.path == at && h.writable); // a settings hole planted read-write
      }
      if (!lands)
        return "a write through a link to outside its mount (" + at + " -> " + target + ")";
      // As in process, a chain that passes a link a write may not go through is refused there
      // (state::resolveWriteLink), and the apply would throw.
      if (!r.read_only_hop.empty())
        return "a write through a read-only link (" + at + " -> " + r.read_only_hop + ")";
      return std::string();
    }
    cur = child;
  }
  // A reset or a delete over a link to outside the mount would take what the shell planted.
  if (subtree_op(m.op) && cur && rest.size() > 0) {
    if (cvc::state *top = cvc::state::instance(app).findDescendant(m.path)) {
      std::vector<cvc::state *> todo{top};
      std::size_t seen = 0;
      while (!todo.empty() && ++seen <= kSandboxStateNodes) {
        cvc::state *n = todo.back();
        todo.pop_back();
        if (n->isLink()) {
          const std::string target = n->linkTarget();
          if (!at_or_below(target, _root))
            return std::string(op_words(m.op)) + " that takes a link to outside its mount (" +
                   n->fullName() + ")";
        }
        // A link node's own children go with it too (not its target's).
        for (const std::string &c : n->childNames())
          if (cvc::state *child = n->findDescendant(c))
            todo.push_back(child);
      }
    }
  }
  return std::string();
}

std::uint64_t MountWriteGate::added_bytes(cvc::app &app, const cvc::state_mutation &m) const {
  if (m.op != cvc::state_mutation_op::set_value && m.op != cvc::state_mutation_op::set_data &&
      m.op != cvc::state_mutation_op::touch)
    return 0; // a delete or reset frees
  std::vector<std::string> rest;
  if (!below_root(m.path, rest))
    return 0;
  cvc::state *cur = cvc::state::instance(app).findDescendant(_root);
  std::uint64_t made = 0;
  std::size_t i = 0;
  if (!cur) // the root itself is made too
    made += kSandboxStateNodeBytes + (_root_segments.empty() ? 0 : _root_segments.back().size());
  for (; cur && i < rest.size(); ++i) {
    cvc::state *child = cur->findDescendant(rest[i]);
    if (!child)
      break;
    cur = child;
  }
  for (std::size_t j = (cur ? i : 0); j < rest.size(); ++j)
    made += kSandboxStateNodeBytes + rest[j].size();
  if (m.op == cvc::state_mutation_op::set_data) { // what it decodes to, past what it replaces
    const cvc::buffer_check c = m.payload.kind == cvc::state_payload_kind::inline_bytes
                                    ? cvc::check_buffer(m.type_name, m.payload.inline_bytes.data(),
                                                        m.payload.inline_bytes.size())
                                    : cvc::buffer_check{};
    std::uint64_t held = 0;
    {
      std::lock_guard<std::mutex> l(_mu);
      if (const auto it = _data.find(m.path); it != _data.end())
        held = it->second;
    }
    return made + (c.bytes > held ? c.bytes - held : 0);
  }
  const std::uint64_t old = (cur && i == rest.size()) ? cur->value().size() : 0;
  const std::uint64_t now = m.op == cvc::state_mutation_op::set_value ? m.string_value.size() : old;
  return made + (now > old ? now - old : 0);
}

bool MountWriteGate::admit(const std::string &, const cvc::state_mutation &m) const {
  return refusal(m).empty();
}

bool MountWriteGate::admit(const std::string &, const cvc::state_message &m) const {
  std::vector<std::string> rest;
  return below_root(m.path, rest) && m.bytes.size() + m.string_value.size() <= kMountWriteValueMax;
}

} // namespace cvc::ariadne
