/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md 5.5, SH17d-8b (coordinator 2026-12-19, Joe can say no): a
// world subsystem's inputs. These are the keys a document or its user writes and the subsystem
// reads, each relative to the subsystem's key, in one list beside its reader:
//   - kVehicleInputs and kEntityInputs (world_vehicles.h);
//   - kSpawnInputs (world_spawns.h);
//   - kPhysicsInputs and kSceneWorldInputs (scene_world.h).
// While its world runs, an application in a process of its own may write a value on one of them.
// Every other key of the subsystem's is the world's, and the write gate refuses it
// (MountWriteGate). A {name} segment stands for any one segment: a fleet, a rally point's index,
// an entity's id.
//
// A reader names each input it reads as a world_input_name, which is made at compile time from
// its list. A pattern the list lacks does not compile, so a new input cannot be read without
// being listed. A test (ariadne_sandbox_replica_test) checks the other way: each listed input is
// still named by its reader.

#pragma once

#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace cvc::ariadne {

// One of a subsystem's inputs, by its pattern: made only at compile time, from the list.
class world_input_name {
public:
  template <std::size_t N>
  consteval world_input_name(const std::string_view (&list)[N], std::string_view pattern)
      : _pattern(listed(list, pattern)) {}
  constexpr std::string_view pattern() const noexcept { return _pattern; }

private:
  template <std::size_t N>
  static consteval std::string_view listed(const std::string_view (&list)[N],
                                           std::string_view pattern) {
    for (const std::string_view in : list)
      if (in == pattern)
        return in;
    throw "a world input its subsystem's list does not name"; // not constant: does not compile
  }
  std::string_view _pattern;
};

// The key an input names, relative to its subsystem's: each {name} segment filled in turn by
// `fills` (an empty one when there are fewer).
inline std::string world_input_key(const world_input_name &in,
                                   std::initializer_list<std::string_view> fills = {}) {
  const std::string_view p = in.pattern();
  std::string out;
  out.reserve(p.size());
  auto fill = fills.begin();
  for (std::size_t at = 0; at < p.size();) {
    const std::size_t open = p.find('{', at);
    const std::size_t close = open == std::string_view::npos ? open : p.find('}', open);
    if (close == std::string_view::npos) {
      out.append(p.substr(at));
      break;
    }
    out.append(p.substr(at, open - at));
    if (fill != fills.end())
      out.append(*fill++);
    at = close + 1;
  }
  return out;
}

// Whether `segments` (a key relative to its subsystem's, split at its dots) is one of `inputs`.
template <class Segments>
bool world_input_listed(std::span<const std::string_view> inputs, const Segments &segments) {
  for (const std::string_view in : inputs) {
    std::size_t at = 0, n = 0;
    bool same = true;
    for (; same && at <= in.size(); ++n) {
      const std::size_t dot = in.find('.', at);
      const std::string_view seg =
          in.substr(at, dot == std::string_view::npos ? std::string_view::npos : dot - at);
      same =
          n < std::size(segments) && ((seg.size() > 2 && seg.front() == '{' && seg.back() == '}') ||
                                      seg == std::string_view(segments[n]));
      if (dot == std::string_view::npos) {
        ++n;
        break;
      }
      at = dot + 1;
    }
    if (same && n == std::size(segments))
      return true;
  }
  return false;
}

} // namespace cvc::ariadne
