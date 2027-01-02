/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Meshes as values a program reads and writes. See cvc/state/state_exec/mesh_value.h.

#include "assign_forms.h" // detail::add_number
#include "host_value.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cvc/geometry/geometry.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/mesh_value.h>
#include <cvc/state/state_exec/stdlib.h>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cvc::state_exec {

namespace {

using detail::app_of;
using detail::expect_args;
using detail::fail;
using detail::floats;
using detail::refused_text;
using detail::walk_job;

using geom = cvc::geometry;
using mesh_ptr = std::shared_ptr<const geom>;

// -- a mesh's arrays -----------------------------------------------------------------------------

enum class per : std::uint8_t { point, face, element };

struct array_info {
  const char *name;
  geom::ARRAY_TYPE at;
  per of; // what it has an entry for; an element array has one for each element
};

// Every array, in the order an error lists them.
constexpr std::array<array_info, 14> kArrays{{
    {"points", geom::POINTS, per::point},
    {"normals", geom::NORMALS, per::point},
    {"colors", geom::COLORS, per::point},
    {"tangents", geom::TANGENTS, per::point},
    {"uvs", geom::UVS, per::point},
    {"curvatures", geom::CURVATURES, per::point},
    {"functions", geom::FUNCTIONS, per::point},
    {"boundary", geom::BOUNDARY, per::point},
    {"lines", geom::LINES, per::element},
    {"tris", geom::TRIS, per::element},
    {"quads", geom::QUADS, per::element},
    {"tets", geom::TETS, per::element},
    {"hexs", geom::HEXS, per::element},
    {"materials", geom::FACE_MATERIALS, per::face},
}};

constexpr std::uint32_t bit(geom::ARRAY_TYPE at) { return std::uint32_t{1} << at; }

constexpr std::uint32_t bits(std::optional<per> only) {
  std::uint32_t all = 0;
  for (const array_info &a : kArrays)
    if (!only || a.of == *only)
      all |= bit(a.at);
  return all;
}
constexpr std::uint32_t kAllArrays = bits(std::nullopt);
constexpr std::uint32_t kElementArrays = bits(per::element);

const array_info &info(geom::ARRAY_TYPE at) {
  return *std::find_if(kArrays.begin(), kArrays.end(),
                       [at](const array_info &a) { return a.at == at; });
}

// How to reach an array: to read it, and to write it (which copies a shared one first, so only
// where it is not shared: writable).
template <class C> struct access {
  using container = C;
  const C &(geom::*read)() const;
  C &(geom::*write)();
};

// f(access) for the array `at`.
template <class F> auto with_array(geom::ARRAY_TYPE at, F &&f) {
  switch (at) {
  case geom::POINTS:
    return f(access<geom::points_t>{&geom::const_points, &geom::points});
  case geom::NORMALS:
    return f(access<geom::normals_t>{&geom::const_normals, &geom::normals});
  case geom::COLORS:
    return f(access<geom::colors_t>{&geom::const_colors, &geom::colors});
  case geom::TANGENTS:
    return f(access<geom::tangents_t>{&geom::const_tangents, &geom::tangents});
  case geom::UVS:
    return f(access<geom::uvs_t>{&geom::const_uvs, &geom::uvs});
  case geom::CURVATURES:
    return f(access<geom::curvatures_t>{&geom::const_curvatures, &geom::curvatures});
  case geom::FUNCTIONS:
    return f(access<geom::functions_t>{&geom::const_functions, &geom::functions});
  case geom::BOUNDARY:
    return f(access<geom::boundary_t>{&geom::const_boundary, &geom::boundary});
  case geom::LINES:
    return f(access<geom::lines_t>{&geom::const_lines, &geom::lines});
  case geom::TRIS:
    return f(access<geom::tris_t>{&geom::const_tris, &geom::tris});
  case geom::QUADS:
    return f(access<geom::quads_t>{&geom::const_quads, &geom::quads});
  case geom::TETS:
    return f(access<geom::tets_t>{&geom::const_tets, &geom::tets});
  case geom::HEXS:
    return f(access<geom::hexs_t>{&geom::const_hexs, &geom::hexs});
  case geom::FACE_MATERIALS:
    return f(access<geom::face_materials_t>{&geom::const_face_materials, &geom::face_materials});
  }
  throw std::logic_error("mesh: no such array");
}

std::size_t length_of(const geom &m, geom::ARRAY_TYPE at) {
  return with_array(at, [&](auto a) { return static_cast<std::size_t>((m.*a.read)().size()); });
}

bool has_elements(const geom &m) {
  return std::any_of(kArrays.begin(), kArrays.end(), [&](const array_info &a) {
    return a.of == per::element && length_of(m, a.at) != 0;
  });
}

// -- entries -------------------------------------------------------------------------------------

// What a container holds: a number, a bool, or a tuple of numbers.
template <class C> struct entry_of {
  using type = typename C::value_type;
};
template <> struct entry_of<geom::boundary_t> {
  using type = bool;
};

// A tuple's number type and length; any other entry is its own one number.
template <class E> struct shape {
  using number = E;
  static constexpr std::size_t size = 0; // not a tuple
};
template <class T, std::size_t N> struct shape<boost::array<T, N>> {
  using number = T;
  static constexpr std::size_t size = N;
};

template <class T> value_t number_value(T x, const char *who) {
  if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, double>) {
    return value_t(x);
  } else {
    if constexpr (std::is_same_v<T, std::uint64_t>)
      if (x > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        fail("ValueError", who, "vertex " + std::to_string(x) + " is past the largest int");
    return value_t(static_cast<std::int64_t>(x));
  }
}

template <class E> value_t entry_value(const E &e, const char *who) {
  if constexpr (shape<E>::size == 0) {
    return number_value(e, who);
  } else {
    std::vector<value_t> out;
    out.reserve(e.size());
    for (const auto x : e)
      out.push_back(number_value(x, who));
    return make_list(std::move(out));
  }
}

// `v` as a number of type T of the array `name`, of a mesh of `points` points: a float takes an int
// or a float, a vertex an int that names a point, and so on. Nothing is converted or clamped.
template <class T>
T to_number(const value_t &v, const char *name, std::uint64_t points, const char *who) {
  const auto refuse = [&](const std::string &takes) {
    fail("ValueError", who,
         std::string("\"") + name + "\" takes " + takes + ", not " + refused_text(v));
  };
  if constexpr (std::is_same_v<T, double>) {
    if (const std::optional<double> x = detail::number_of(v))
      return *x;
    refuse("an int or a float");
  } else if constexpr (std::is_same_v<T, bool>) {
    if (const auto *b = std::get_if<bool>(&v.v))
      return *b;
    refuse("a bool");
  } else {
    const auto *n = std::get_if<std::int64_t>(&v.v);
    if constexpr (std::is_same_v<T, std::uint64_t>) {
      if (!n)
        refuse("the index of a point, an int");
      if (*n < 0 || static_cast<std::uint64_t>(*n) >= points)
        fail("ValueError", who,
             std::string("\"") + name + "\" names point " + std::to_string(*n) +
                 ", which a mesh of " + std::to_string(points) +
                 (points == 1 ? " point" : " points") + " hasn't got");
    } else {
      constexpr std::int64_t hi = std::numeric_limits<T>::max();
      if (!n || *n < 0 || *n > hi)
        refuse("an int from 0 to " + std::to_string(hi));
    }
    return static_cast<T>(*n);
  }
  return T{}; // not reached
}

// `v` as an entry: a number, or a list of as many as a tuple has.
template <class E>
E to_entry(const value_t &v, const char *name, std::uint64_t points, const char *who) {
  using number = typename shape<E>::number;
  constexpr std::size_t size = shape<E>::size;
  if constexpr (size == 0) {
    return to_number<number>(v, name, points, who);
  } else {
    const auto *l = std::get_if<list_ptr>(&v.v);
    if (!l || !*l || (*l)->size() != size)
      fail("ValueError", who,
           std::string("\"") + name + "\" takes a list of " + std::to_string(size) +
               (std::is_same_v<number, double> ? " numbers" : " points' indices") + ", not " +
               (l && *l ? "one of " + std::to_string((*l)->size()) : refused_text(v)));
    E out;
    for (std::size_t i = 0; i < size; ++i)
      out[i] = to_number<number>((**l)[i], name, points, who);
    return out;
  }
}

// -- the object ----------------------------------------------------------------------------------

// The mesh `obj` holds, const or not (data_kind.h). While what this returns lives, the mesh has
// another holder, so none of its arrays is written in place (writable).
mesh_ptr held(const data_object &obj) {
  if (const auto *p = boost::any_cast<mesh_ptr>(&obj.payload))
    return *p;
  return *boost::any_cast<std::shared_ptr<geom>>(&obj.payload);
}

// The mesh in `obj`, which is one (as_mesh), for a read that ends before anything can write it.
const geom &peek(const data_object &obj) {
  if (const auto *p = boost::any_cast<mesh_ptr>(&obj.payload))
    return **p;
  return **boost::any_cast<std::shared_ptr<geom>>(&obj.payload);
}

const data_object_ptr &mesh_arg(const value_t &v, const char *who) {
  const data_object_ptr *obj = as_mesh(v);
  if (!obj || view_of(**obj))
    fail("TypeError", who, "expected a mesh, got " + v.type_name());
  return *obj;
}

// The array `v` names.
geom::ARRAY_TYPE array_arg(const value_t &v, const char *who) {
  const auto *name = std::get_if<std::string>(&v.v);
  if (!name)
    fail("TypeError", who,
         "a mesh is indexed by the name of one of its arrays, m[\"points\"], not by " +
             refused_text(v));
  if (const std::optional<std::uint8_t> at = mesh_array_named(*name))
    return static_cast<geom::ARRAY_TYPE>(*at);
  std::string names;
  for (std::size_t i = 0; i < kArrays.size(); ++i) {
    if (i != 0)
      names += i + 1 == kArrays.size() ? " or " : ", ";
    names += kArrays[i].name;
  }
  fail("ValueError", who, "a mesh's array is " + names + ", not " + to_string(v));
}

// The cvc::geometry of `obj` when it was made for the program and nothing but `obj` holds it, else
// null. Its arrays may be shared all the same.
geom *own_shell(data_object &obj) {
  if (!obj.counted)
    return nullptr;
  const auto *p = boost::any_cast<mesh_ptr>(&obj.payload);
  if (!p || !*p || p->use_count() != 1)
    return nullptr;
  // As volume_value.cpp's writable: after the last other holder's reads.
  mesh_ptr(*p).reset();
  return const_cast<geom *>(p->get()); // made below: not a const object
}

// The same, given one over the same arrays when it has none.
geom &shell_of(data_object &obj) {
  if (geom *mine = own_shell(obj))
    return *mine;
  auto next = std::make_shared<geom>(peek(obj).share());
  geom &mine = *next;
  obj.payload = mesh_ptr(std::move(next));
  return mine;
}

// The array of `obj`, to write in place: one made for a program that no other mesh shares, with
// room for `more` entries. Null when a write has to copy it first.
template <class C>
C *writable(data_object &obj, access<C> a, geom::ARRAY_TYPE at, std::size_t more) {
  geom *mine = (obj.counted & bit(at)) ? own_shell(obj) : nullptr;
  if (!mine || !mine->is_unique(at))
    return nullptr;
  const C &c = (mine->*a.read)();
  return more <= c.capacity() - c.size() ? &(mine->*a.write)() : nullptr;
}

// A mesh whose elements are all of another kind than its type says becomes of that kind: its type
// is what a renderer draws, and a program has no other way to set it.
void follow_elements(geom &m) {
  const std::pair<geom::geometry_type, std::uint64_t> kinds[] = {
      {geom::SURFACE_TRI, m.num_tris()},
      {geom::SURFACE_QUAD, m.num_quads()},
      {geom::VOLUME_TET, m.num_tets()},
      {geom::VOLUME_HEX, m.num_hexs()},
  };
  for (const auto &[type, n] : kinds)
    if (m.get_geometry_type() == type && n != 0)
      return;
  if (m.get_geometry_type() == geom::MIXED)
    return;
  for (const auto &[type, n] : kinds)
    if (n != 0)
      return m.set_geometry_type(type);
}

// -- building arrays, a slice at a time ----------------------------------------------------------

// One walk of a build: `run(at, n)` does units [at, at + n).
struct phase {
  std::uint64_t units;
  std::size_t unit_bytes;
  std::function<void(std::uint64_t at, std::uint64_t n)> run;
};

// The walks `phases` lists, one after another; `result` gives the value.
class phases_job final : public data_job {
public:
  phases_job(std::vector<phase> phases, std::function<value_t()> result, std::size_t held,
             const char *who)
      : result_(std::move(result)), held_(held) {
    for (phase &p : phases)
      walks_.push_back(std::make_unique<walk>(std::move(p), who));
  }

  bool step(std::size_t budget) override {
    std::size_t used = 0;
    for (; next_ < walks_.size(); ++next_) {
      if (budget != 0 && used >= budget)
        return false;
      walk &w = *walks_[next_];
      w.bind(ctx_);
      const std::size_t before = w.nodes();
      const bool done = w.step(budget == 0 ? 0 : budget - used);
      used += w.nodes() - before;
      nodes_ += w.nodes() - before;
      if (!done)
        return false;
      walks_[next_].reset(); // and with it its hold on what it read
    }
    return true;
  }

  value_t result() override { return result_(); }
  std::size_t held_bytes() const override { return sizeof(*this) + held_; }

private:
  class walk final : public walk_job {
  public:
    walk(phase p, const char *who) : walk_job(p.units, p.unit_bytes, who), run_(std::move(p.run)) {}

    value_t result() override { return nil_value(); } // the phases_job's is the call's

  protected:
    void part(std::uint64_t at, std::uint64_t n) override { run_(at, n); }

  private:
    std::function<void(std::uint64_t, std::uint64_t)> run_;
  };

  std::vector<std::unique_ptr<walk>> walks_;
  std::function<value_t()> result_;
  std::size_t held_;
  std::size_t next_ = 0;
};

template <class C> constexpr std::size_t kEntryBytes = sizeof(typename entry_of<C>::type);

// What `n` entries of a C take.
template <class C> std::size_t bytes_for(std::uint64_t n) {
  if constexpr (std::is_same_v<C, geom::boundary_t>)
    return static_cast<std::size_t>(n / 8 + 8);
  constexpr std::uint64_t most = std::numeric_limits<std::size_t>::max() / kEntryBytes<C>;
  return n > most ? std::numeric_limits<std::size_t>::max()
                  : static_cast<std::size_t>(n) * kEntryBytes<C>;
}

// Entries [at, at + n) of `from`, at the end of `to`.
template <class C> void append(C &to, const C &from, std::uint64_t at, std::uint64_t n) {
  if constexpr (std::is_same_v<C, geom::boundary_t>) {
    for (std::uint64_t i = at; i < at + n; ++i)
      to.push_back(from[static_cast<std::size_t>(i)]);
  } else {
    const auto first = from.begin() + static_cast<std::ptrdiff_t>(at);
    to.insert(to.end(), first, first + static_cast<std::ptrdiff_t>(n));
  }
}

// A mesh being built: some arrays of one, which the walks fill and `take` then moves into the
// program's.
class build {
public:
  build(exec_context *ctx, const char *who) : ctx_(ctx), who_(who), made_(new geom) {}

  // The array `at`, empty with room for `n` entries, checked against the allocation limit first.
  // It lives as long as the job.
  template <class C> C &array(access<C> a, geom::ARRAY_TYPE at, std::uint64_t n) {
    const std::size_t bytes = bytes_for<C>(n);
    total_ = bytes > std::numeric_limits<std::size_t>::max() - total_
                 ? std::numeric_limits<std::size_t>::max()
                 : total_ + bytes;
    // Checked as one result with the arrays before it, and noted by itself.
    if (const std::optional<std::size_t> limit = eval_alloc_limit(ctx_); limit && total_ > *limit)
      eval_alloc_check(ctx_, total_, who_);
    eval_alloc_note(ctx_, bytes);
    C &c = (made_.get()->*a.write)();
    try {
      c.reserve(static_cast<std::size_t>(n));
    } catch (const std::bad_alloc &) {
      fail("MemoryError", who_, "no memory for " + std::to_string(bytes) + " bytes");
    } catch (const std::length_error &) {
      fail("MemoryError", who_, "no memory for " + std::to_string(bytes) + " bytes");
    }
    arrays_ |= bit(at);
    return c;
  }

  void walk(std::uint64_t units, std::size_t unit_bytes,
            std::function<void(std::uint64_t, std::uint64_t)> run) {
    phases_.push_back({units, unit_bytes, std::move(run)});
  }

  std::unique_ptr<data_job> job() {
    return std::make_unique<phases_job>(
        std::move(phases_),
        [made = std::move(made_), arrays = arrays_]() mutable {
          auto obj = std::make_shared<data_object>();
          obj->payload = mesh_ptr(std::move(made));
          obj->type_name = payload_type_name(obj->payload);
          obj->counted = arrays;
          return value_t(std::move(obj));
        },
        total_, who_);
  }

private:
  exec_context *ctx_;
  const char *who_;
  std::shared_ptr<geom> made_;
  std::uint32_t arrays_ = 0;
  std::size_t total_ = 0;
  std::vector<phase> phases_;
};

// Gives `obj` the arrays a build made, in place of its own. Nothing else of its mesh changes.
void take(data_object &obj, const value_t &built) {
  data_object &from = *std::get<data_object_ptr>(built.v);
  const boost::any payload = std::exchange(from.payload, boost::any());
  geom &made = const_cast<geom &>(**boost::any_cast<mesh_ptr>(&payload)); // build's
  geom &mine = shell_of(obj);
  for (const array_info &i : kArrays)
    if (from.counted & bit(i.at))
      with_array(i.at, [&](auto a) {
        mine.drop(i.at);
        (mine.*a.write)().swap((made.*a.write)());
      });
  obj.counted |= from.counted;
  if (from.counted & kElementArrays)
    follow_elements(mine);
}

// How many entries to make room for when `more` are added to `size` of `entry` bytes each: twice
// as many, so that adding one at a time copies each entry a few times at most, or fewer when twice
// is over the allocation limit.
std::uint64_t room_for(exec_context *ctx, std::uint64_t size, std::uint64_t more,
                       std::size_t entry) {
  const std::uint64_t least = size + more;
  if (more == 0)
    return least;
  std::uint64_t want = std::max<std::uint64_t>(16, 2 * size);
  if (const std::optional<std::size_t> limit = eval_alloc_limit(ctx))
    want = std::min<std::uint64_t>(want, *limit / entry);
  return std::max(least, want);
}

// Does `op(mesh, array)` on the array `at` of `obj`'s mesh once the program may write it in place,
// with room for `more` entries; what it gives is the call's value. First `op(mesh, null)` checks
// the write on the mesh as it is, so a refused one copies nothing. The copy may take several steps,
// in which another process that holds `obj` (a fork) may write the array: that one's copy then
// stands, and `op`, which checks the write again, runs on it.
template <class C, class Op>
value_t change(exec_context *ctx, const data_object_ptr &obj, access<C> a, geom::ARRAY_TYPE at,
               std::size_t more, const char *who, Op op) {
  op(peek(*obj), static_cast<C *>(nullptr));
  if (C *mine = writable(*obj, a, at, more))
    return op(peek(*obj), mine);
  const auto copy_of = [a, at, more, who](exec_context *ctx, mesh_ptr from) {
    build b(ctx, who);
    const std::uint64_t n = (from.get()->*a.read)().size();
    C &to = b.array(a, at, room_for(ctx, n, more, kEntryBytes<C>));
    b.walk(n, kEntryBytes<C>, [a, from, &to](std::uint64_t i, std::uint64_t n) {
      append(to, (from.get()->*a.read)(), i, n);
    });
    return b.job();
  };
  mesh_ptr from = held(*obj);
  auto job = copy_of(ctx, from);
  return run_data_job(ctx, std::move(job),
                      [ctx, obj, a, at, more, copy_of, from = std::move(from),
                       op = std::move(op)](value_t made) mutable {
                        const bool same = &(peek(*obj).*a.read)() == &(from.get()->*a.read)();
                        from.reset();
                        if (same)
                          take(*obj, made);
                        C *mine = writable(*obj, a, at, more);
                        if (!mine) {
                          // Written by the other process, and shared again (stored, say) or full:
                          // copied here.
                          const auto again = copy_of(ctx, held(*obj));
                          take(*obj, run_to_completion(ctx, *again));
                          mine = writable(*obj, a, at, more);
                        }
                        return op(peek(*obj), mine);
                      });
}

// -- places --------------------------------------------------------------------------------------

// What an index names: an array of a mesh, and the indices that are left.
struct place {
  const data_object_ptr &mesh;
  geom::ARRAY_TYPE at;
  std::span<const value_t> index;
};
place place_of(const data_object_ptr &obj, std::span<const value_t> index, const char *who) {
  if (const mesh_view *view = view_of(*obj))
    return {view->mesh, static_cast<geom::ARRAY_TYPE>(view->array), index};
  return {obj, array_arg(index.front(), who), index.subspan(1)};
}

// An entry, and the number in it if one is named.
struct entry_index {
  std::size_t entry;
  std::optional<std::size_t> number;
};

// `index` as one into the array `name`, of entries of `numbers` numbers (0: not lists). Whether the
// array has the entry is `in_range`'s to say, which a write asks again.
entry_index entry_at(std::span<const value_t> index, const char *name, std::size_t numbers,
                     const char *who) {
  const std::size_t most = numbers == 0 ? 1 : 2;
  const std::string in = std::string("m[\"") + name + "\"]";
  if (index.size() > most)
    fail("TypeError", who,
         in + " takes " + (most == 1 ? "one index" : "one or two indices") + ", got " +
             std::to_string(index.size()));
  std::array<std::int64_t, 2> at{};
  for (std::size_t i = 0; i < index.size(); ++i) {
    const auto *n = std::get_if<std::int64_t>(&index[i].v);
    if (!n)
      fail("TypeError", who, in + " takes an int index, got " + refused_text(index[i]));
    at[i] = *n;
  }
  if (at[0] < 0)
    fail("IndexError", who, in + " has no entry " + std::to_string(at[0]));
  entry_index out{static_cast<std::size_t>(at[0]), std::nullopt};
  if (index.size() == 2) {
    if (at[1] < 0 || static_cast<std::uint64_t>(at[1]) >= numbers)
      fail("IndexError", who,
           "an entry of " + in + " has " + std::to_string(numbers) + " numbers, and no number " +
               std::to_string(at[1]));
    out.number = static_cast<std::size_t>(at[1]);
  }
  return out;
}

void in_range(std::size_t entry, std::size_t size, const char *name, const char *who) {
  if (entry >= size)
    fail("IndexError", who,
         std::string("m[\"") + name + "\"] has " + std::to_string(size) +
             (size == 1 ? " entry" : " entries") + ", and no entry " + std::to_string(entry));
}

// The value at `at` in `c`.
template <class C> value_t read_entry(const C &c, const entry_index &at, const char *who) {
  using entry = typename entry_of<C>::type;
  const entry e = c[at.entry];
  if constexpr (shape<entry>::size != 0)
    if (at.number)
      return number_value(e[*at.number], who);
  return entry_value(e, who);
}

// `v`, checked, at `at` in `c`, or only checked when `c` is null.
template <class C>
void write_entry(C *c, const entry_index &at, const value_t &v, const char *name,
                 std::uint64_t points, const char *who) {
  using entry = typename entry_of<C>::type;
  if constexpr (shape<entry>::size != 0)
    if (at.number) {
      const auto x = to_number<typename shape<entry>::number>(v, name, points, who);
      if (c)
        (*c)[at.entry][*at.number] = x;
      return;
    }
  const entry e = to_entry<entry>(v, name, points, who);
  if (c)
    (*c)[at.entry] = e;
}

// What the program may not do to a mesh's points: leave its elements naming ones that are gone.
void keep_points(const geom &m, std::uint64_t points, const char *who) {
  if (points < m.num_points() && has_elements(m))
    fail("ValueError", who,
         "the mesh's lines, tris, quads, tets and hexs name its points, so \"points\" can't get "
         "shorter (" +
             std::to_string(m.num_points()) + " to " + std::to_string(points) +
             ") until they are empty");
}

// `m["points"] <- list`: every entry of the list, in order, in place of the array's.
value_t assign_array(exec_context *ctx, const data_object_ptr &obj, geom::ARRAY_TYPE at,
                     const value_t &value, const char *who) {
  const auto *l = std::get_if<list_ptr>(&value.v);
  if (!l || !*l)
    fail("ValueError", who,
         std::string("\"") + info(at).name + "\" takes a list of its entries, not " +
             refused_text(value));
  const std::uint64_t points = peek(*obj).num_points();
  if (at == geom::POINTS)
    keep_points(peek(*obj), (*l)->size(), who);
  return with_array(at, [&](auto a) {
    using C = typename decltype(a)::container;
    build b(ctx, who);
    const std::size_t n = (*l)->size();
    C &to = b.array(a, at, n);
    b.walk(n, kDataNodeBytes,
           [&to, from = *l, n, at, points, who](std::uint64_t i, std::uint64_t count) {
             if (from->size() != n) // by another process, since the last slice
               fail("ValueError", who, "the list of entries changed while it was read");
             for (std::uint64_t k = i; k < i + count; ++k)
               to.push_back(to_entry<typename entry_of<C>::type>(
                   (*from)[static_cast<std::size_t>(k)], info(at).name, points, who));
           });
    return run_data_job(ctx, b.job(), [obj, at, n, points, value, who](value_t made) {
      // Another process that shares the mesh may have changed it meanwhile.
      const geom &m = peek(*obj);
      if (at == geom::POINTS)
        keep_points(m, n, who);
      if (info(at).of == per::element && n != 0 && m.num_points() < points)
        fail("ValueError", who, "the mesh's points changed while its elements were checked");
      take(*obj, made);
      return value;
    });
  });
}

// -- the functions -------------------------------------------------------------------------------

value_t mesh_count(call_args args) {
  constexpr const char *who = "mesh.count";
  expect_args(args, 2, 2, who);
  const data_object_ptr &obj = mesh_arg(args[0], who);
  return value_t(static_cast<std::int64_t>(length_of(peek(*obj), array_arg(args[1], who))));
}

value_t mesh_copy(call_args args) {
  constexpr const char *who = "mesh.copy";
  expect_args(args, 1, 1, who);
  return value_t(own_object(mesh_arg(args[0], who)));
}

// (mesh.add m name entry): the entry's index.
value_t mesh_add(call_args args) {
  constexpr const char *who = "mesh.add";
  expect_args(args, 3, 3, who);
  const data_object_ptr &obj = mesh_arg(args[0], who);
  const geom::ARRAY_TYPE at = array_arg(args[1], who);
  return with_array(at, [&](auto a) {
    using C = typename decltype(a)::container;
    return change(args.context(), obj, a, at, 1, who,
                  [obj, at, v = args[2]](const geom &m, C *c) -> value_t {
                    const auto e =
                        to_entry<typename entry_of<C>::type>(v, info(at).name, m.num_points(), who);
                    if (!c)
                      return nil_value();
                    c->push_back(e);
                    if (info(at).of == per::element && c->size() == 1)
                      follow_elements(shell_of(*obj));
                    return value_t(static_cast<std::int64_t>(c->size() - 1));
                  });
  });
}

// (mesh.fill m name entry): one for every point, or for every face.
value_t mesh_fill(call_args args) {
  constexpr const char *who = "mesh.fill";
  expect_args(args, 3, 3, who);
  const data_object_ptr &obj = mesh_arg(args[0], who);
  const geom::ARRAY_TYPE at = array_arg(args[1], who);
  const geom &m = peek(*obj);
  if (at == geom::POINTS || info(at).of == per::element)
    fail("ValueError", who,
         std::string("\"") + info(at).name +
             "\" is the mesh itself: what it has for every point (colors, say) or face "
             "(materials) is what can be filled");
  const std::uint64_t n = info(at).of == per::face ? m.num_faces() : m.num_points();
  return with_array(at, [&](auto a) {
    using C = typename decltype(a)::container;
    const auto e =
        to_entry<typename entry_of<C>::type>(args[2], info(at).name, m.num_points(), who);
    build b(args.context(), who);
    C &to = b.array(a, at, n);
    b.walk(n, kEntryBytes<C>, [&to, e](std::uint64_t, std::uint64_t count) {
      to.resize(to.size() + static_cast<std::size_t>(count), e);
    });
    return run_data_job(args.context(), b.job(), [obj](value_t made) {
      take(*obj, made);
      return value_t(obj);
    });
  });
}

// (mesh.compute-normals m): geometry::compute_normals, a slice at a time.
value_t mesh_compute_normals(call_args args) {
  constexpr const char *who = "mesh.compute-normals";
  expect_args(args, 1, 1, who);
  const data_object_ptr &obj = mesh_arg(args[0], who);
  const mesh_ptr m = held(*obj);
  build b(args.context(), who);
  const std::uint64_t points = m->num_points();
  geom::normals_t &to =
      b.array(access<geom::normals_t>{&geom::const_normals, &geom::normals}, geom::NORMALS, points);

  // The cross product of (p - o) and (q - o): a face's normal, as long as twice its area.
  const auto normal = [](const geom::point_t &o, const geom::point_t &p, const geom::point_t &q) {
    const geom::vector_t u{{p[0] - o[0], p[1] - o[1], p[2] - o[2]}};
    const geom::vector_t v{{q[0] - o[0], q[1] - o[1], q[2] - o[2]}};
    return geom::vector_t{
        {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]}};
  };
  // Adds `face` to the normal of each of an element's points; an element that names one the mesh
  // hasn't got (a host's can) is passed over.
  const auto inside = [points](const auto &element) {
    return std::all_of(element.begin(), element.end(),
                       [points](std::uint64_t p) { return p < points; });
  };
  const auto add = [&to](const auto &element, const geom::vector_t &face) {
    for (const std::uint64_t p : element)
      for (std::size_t i = 0; i < 3; ++i)
        to[static_cast<std::size_t>(p)][i] += face[i];
  };
  b.walk(points, sizeof(geom::normal_t), [&to](std::uint64_t, std::uint64_t n) {
    to.resize(to.size() + static_cast<std::size_t>(n), geom::normal_t{{0.0, 0.0, 0.0}});
  });
  b.walk(m->num_tris(), sizeof(geom::normal_t),
         [m, normal, inside, add](std::uint64_t at, std::uint64_t n) {
           const geom::points_t &p = m->const_points();
           for (std::uint64_t i = at; i < at + n; ++i) {
             const geom::tri_t &t = m->const_tris()[static_cast<std::size_t>(i)];
             if (inside(t))
               add(t, normal(p[t[0]], p[t[1]], p[t[2]]));
           }
         });
  b.walk(m->num_quads(), sizeof(geom::normal_t),
         [m, normal, inside, add](std::uint64_t at, std::uint64_t n) {
           const geom::points_t &p = m->const_points();
           for (std::uint64_t i = at; i < at + n; ++i) {
             const geom::quad_t &q = m->const_quads()[static_cast<std::size_t>(i)];
             if (!inside(q))
               continue;
             const geom::vector_t one = normal(p[q[0]], p[q[1]], p[q[2]]);
             const geom::vector_t two = normal(p[q[0]], p[q[2]], p[q[3]]);
             add(q, geom::vector_t{{(one[0] + two[0]) * 0.5, (one[1] + two[1]) * 0.5,
                                    (one[2] + two[2]) * 0.5}});
           }
         });
  b.walk(points, sizeof(geom::normal_t), [&to](std::uint64_t at, std::uint64_t n) {
    for (std::uint64_t i = at; i < at + n; ++i) {
      geom::normal_t &v = to[static_cast<std::size_t>(i)];
      const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
      if (length > 1e-9)
        v = geom::normal_t{{v[0] / length, v[1] / length, v[2] / length}};
      else
        v = geom::normal_t{{0.0, 0.0, 1.0}}; // of no face, or of ones that cancel out
    }
  });
  return run_data_job(args.context(), b.job(), [obj](value_t made) {
    take(*obj, made);
    return value_t(obj);
  });
}

// (mesh.extents m): the box its points fill, as volume.box gives one. Found afresh, and never
// through geometry::extents(), which stores it in a mesh other threads may be reading.
value_t mesh_extents(call_args args) {
  constexpr const char *who = "mesh.extents";
  expect_args(args, 1, 1, who);
  const mesh_ptr m = held(*mesh_arg(args[0], who));
  if (m->num_points() == 0)
    fail("ValueError", who, "the mesh has no points");
  struct box {
    geom::point_t lo, hi;
  };
  const auto b = std::make_shared<box>(box{m->const_points()[0], m->const_points()[0]});
  std::vector<phase> scan;
  scan.push_back(
      {m->num_points(), sizeof(geom::point_t), [m, b](std::uint64_t at, std::uint64_t n) {
         for (std::uint64_t i = at; i < at + n; ++i) {
           const geom::point_t &p = m->const_points()[static_cast<std::size_t>(i)];
           for (std::size_t k = 0; k < 3; ++k) {
             if (p[k] < b->lo[k])
               b->lo[k] = p[k];
             if (p[k] > b->hi[k])
               b->hi[k] = p[k];
           }
         }
       }});
  return run_data_job(
      args.context(),
      std::make_unique<phases_job>(
          std::move(scan),
          [b] { return floats({b->lo[0], b->lo[1], b->lo[2], b->hi[0], b->hi[1], b->hi[2]}); }, 0,
          who));
}

// The job that builds the arrays of `parts` one after another as one mesh. An array none of the
// parts but the first has is left out: the first's stays.
std::unique_ptr<data_job> merge_job(exec_context *ctx, std::vector<mesh_ptr> parts,
                                    const char *who) {
  const auto all = std::make_shared<const std::vector<mesh_ptr>>(std::move(parts));
  build b(ctx, who);
  for (const array_info &i : kArrays) {
    if (i.of == per::face)
      continue;
    std::uint64_t total = 0, added = 0;
    for (const mesh_ptr &m : *all) {
      const std::uint64_t n = length_of(*m, i.at);
      total += n;
      if (&m != &all->front())
        added += n;
      // Entry k is point k's, in the merged mesh too: so one a point in every part, or none in any.
      if (i.of == per::point && n != m->num_points()) {
        const bool none = std::all_of(all->begin(), all->end(),
                                      [&](const mesh_ptr &p) { return length_of(*p, i.at) == 0; });
        if (!none)
          fail("ValueError", who,
               std::string("either every mesh has a \"") + i.name +
                   "\" entry for each of its points, or none has any: mesh.fill gives one to each, "
                   "and m[\"" +
                   i.name + "\"] <- (list) drops them");
      }
    }
    if (added == 0)
      continue;
    with_array(i.at, [&](auto a) {
      using C = typename decltype(a)::container;
      using entry = typename entry_of<C>::type;
      C &to = b.array(a, i.at, total);
      std::uint64_t before = 0; // points of the parts before
      for (std::size_t k = 0; k < all->size(); ++k) {
        b.walk(length_of(*(*all)[k], i.at), kEntryBytes<C>,
               [a, all, k, &to, before](std::uint64_t at, std::uint64_t n) {
                 append(to, ((*all)[k].get()->*a.read)(), at, n);
                 if constexpr (std::is_same_v<typename shape<entry>::number, std::uint64_t>)
                   for (auto e = to.end() - static_cast<std::ptrdiff_t>(n); e != to.end(); ++e)
                     for (std::uint64_t &p : *e)
                       p += before;
               });
        before += (*all)[k]->num_points();
      }
    });
  }
  // Materials: the triangles' of every part, then the quads'. A part without them gives 0s, as
  // geometry::merge does, and ones that no longer go with their faces are dropped, as it drops
  // them.
  const bool any = std::any_of(all->begin(), all->end(),
                               [](const mesh_ptr &m) { return m->has_face_materials(); });
  std::uint64_t faces = 0;
  for (const mesh_ptr &m : *all)
    faces += m->num_faces();
  if (any || !all->front()->const_face_materials().empty()) {
    geom::face_materials_t &to =
        b.array(access<geom::face_materials_t>{&geom::const_face_materials, &geom::face_materials},
                geom::FACE_MATERIALS, any ? faces : 0);
    for (const bool quads : {false, true})
      for (std::size_t k = 0; any && k < all->size(); ++k) {
        const geom &m = *(*all)[k];
        const std::uint64_t first = quads ? m.num_tris() : 0;
        b.walk(quads ? m.num_quads() : m.num_tris(), sizeof(geom::face_material_t),
               [all, k, &to, first](std::uint64_t at, std::uint64_t n) {
                 for (std::uint64_t i = first + at; i < first + at + n; ++i)
                   to.push_back((*all)[k]->face_material(i));
               });
      }
  }
  return b.job();
}

// (mesh.merge m other...): every array of the others, added to m's.
value_t mesh_merge(call_args args) {
  constexpr const char *who = "mesh.merge";
  if (args.size() < 2)
    fail("TypeError", who,
         "expected a mesh and the meshes to add to it, got " + std::to_string(args.size()) +
             (args.size() == 1 ? " argument" : " arguments"));
  const data_object_ptr &obj = mesh_arg(args[0], who);
  std::vector<mesh_ptr> others;
  for (std::size_t i = 1; i < args.size(); ++i)
    others.push_back(held(*mesh_arg(args[i], who)));
  const auto parts = [others = std::move(others)](mesh_ptr first) {
    std::vector<mesh_ptr> all{std::move(first)};
    all.insert(all.end(), others.begin(), others.end());
    return all;
  };
  exec_context *ctx = args.context();
  mesh_ptr from = held(*obj);
  auto job = merge_job(ctx, parts(from), who);
  return run_data_job(ctx, std::move(job),
                      [ctx, obj, parts, from = std::move(from)](value_t made) mutable {
                        // Written meanwhile by a process that shares it: merged again, as it is.
                        if (held(*obj) != from)
                          made = run_to_completion(ctx, *merge_job(ctx, parts(held(*obj)), who));
                        from.reset();
                        take(*obj, made);
                        return value_t(obj);
                      });
}

// (mesh.new): an empty mesh.
value_t mesh_new(const intrinsics_context *ctx, call_args args) {
  constexpr const char *who = "mesh.new";
  expect_args(args, 0, 0, who);
  auto obj = std::make_shared<data_object>();
  obj->payload = mesh_ptr(std::make_shared<geom>(app_of(ctx, who)));
  obj->type_name = payload_type_name(obj->payload);
  obj->counted = kAllArrays;
  return value_t(std::move(obj));
}

} // namespace

// -- indexing ------------------------------------------------------------------------------------

const data_object_ptr *as_mesh(const value_t &v) {
  const auto *obj = std::get_if<data_object_ptr>(&v.v);
  if (!obj || !*obj)
    return nullptr;
  const data_kind kind = kind_of(**obj);
  return kind == data_kind::mesh || kind == data_kind::mesh_view ? obj : nullptr;
}

value_t mesh_at(const data_object_ptr &obj, std::span<const value_t> index, const char *who) {
  const place p = place_of(obj, index, who);
  if (p.index.empty())
    return value_t(make_view(p.mesh, static_cast<std::uint8_t>(p.at)));
  return with_array(p.at, [&](auto a) {
    using C = typename decltype(a)::container;
    const C &c = (peek(*p.mesh).*a.read)();
    const char *name = info(p.at).name;
    const entry_index at = entry_at(p.index, name, shape<typename entry_of<C>::type>::size, who);
    in_range(at.entry, c.size(), name, who);
    return read_entry(c, at, who);
  });
}

value_t mesh_set_at(exec_context *ctx, const data_object_ptr &obj, std::span<const value_t> index,
                    const value_t &value, const char *who) {
  const place p = place_of(obj, index, who);
  if (p.index.empty())
    return assign_array(ctx, p.mesh, p.at, value, who);
  return with_array(p.at, [&](auto a) {
    using C = typename decltype(a)::container;
    const char *name = info(p.at).name;
    const entry_index at = entry_at(p.index, name, shape<typename entry_of<C>::type>::size, who);
    return change(ctx, p.mesh, a, p.at, 0, who, [a, at, name, value, who](const geom &m, C *c) {
      in_range(at.entry, (m.*a.read)().size(), name, who);
      write_entry(c, at, value, name, m.num_points(), who);
      return value;
    });
  });
}

value_t mesh_add_at(exec_context *ctx, const data_object_ptr &obj, std::span<const value_t> index,
                    const value_t &delta, const char *who, bool fetch) {
  const place p = place_of(obj, index, who);
  if (p.index.empty())
    fail("TypeError", who, std::string("m[\"") + info(p.at).name + "\"] is an array, not a number");
  return with_array(p.at, [&](auto a) {
    using C = typename decltype(a)::container;
    const char *name = info(p.at).name;
    const entry_index at = entry_at(p.index, name, shape<typename entry_of<C>::type>::size, who);
    // Read and written in one go, once the array is the program's own: another process that shares
    // it may have written the number while the copy was made.
    return change(ctx, p.mesh, a, p.at, 0, who,
                  [a, at, name, delta, who, fetch](const geom &m, C *c) {
                    const C &now = (m.*a.read)();
                    in_range(at.entry, now.size(), name, who);
                    value_t old = read_entry(now, at, who);
                    value_t sum = detail::add_number(old, delta, who);
                    write_entry(c, at, sum, name, m.num_points(), who);
                    return fetch ? old : sum;
                  });
  });
}

const char *mesh_array_name(std::uint8_t array) {
  const auto i = std::find_if(kArrays.begin(), kArrays.end(),
                              [array](const array_info &a) { return a.at == array; });
  return i == kArrays.end() ? "" : i->name;
}

std::optional<std::uint8_t> mesh_array_named(std::string_view name) {
  const auto i = std::find_if(kArrays.begin(), kArrays.end(),
                              [name](const array_info &a) { return a.name == name; });
  return i == kArrays.end() ? std::nullopt
                            : std::optional<std::uint8_t>(static_cast<std::uint8_t>(i->at));
}

std::size_t mesh_view_length(const mesh_view &view) {
  return length_of(peek(*view.mesh), static_cast<geom::ARRAY_TYPE>(view.array));
}

std::size_t mesh_counted_bytes(const data_object &obj) {
  if (!obj.counted)
    return 0;
  const auto *p = boost::any_cast<mesh_ptr>(&obj.payload);
  if (!p || !*p)
    return 0;
  const auto holders = static_cast<std::size_t>(std::max(1L, p->use_count()));
  std::size_t total = sizeof(geom) / holders;
  for (const array_info &i : kArrays)
    if (obj.counted & bit(i.at))
      total += with_array(i.at, [&](auto a) {
        using C = typename decltype(a)::container;
        const std::size_t room = ((**p).*a.read)().capacity();
        const auto meshes = static_cast<std::size_t>(std::max(1L, (*p)->holders(i.at)));
        return room == 0 ? 0 : bytes_for<C>(room) / (holders * meshes);
      });
  return total;
}

// -- registration --------------------------------------------------------------------------------

void register_mesh_module(stdlib_registry &registry) {
  const auto reg = [&registry](const char *name, auto fn) {
    registry.register_function("mesh", name, fn);
  };
  reg("mesh.count", mesh_count);
  reg("mesh.add", mesh_add);
  reg("mesh.fill", mesh_fill);
  reg("mesh.copy", mesh_copy);
  reg("mesh.compute-normals", mesh_compute_normals);
  reg("mesh.extents", mesh_extents);
  reg("mesh.merge", mesh_merge);
}

void register_mesh_makers(const environment_ptr &env, intrinsics_context *ctx) {
  builtins::register_fn(env, "mesh.new", [ctx](call_args args) { return mesh_new(ctx, args); });
}

} // namespace cvc::state_exec
