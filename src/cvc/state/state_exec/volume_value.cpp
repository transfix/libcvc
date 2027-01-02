/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Volumes as values a program reads and writes. See cvc/state/state_exec/volume_value.h.

#include "assign_forms.h" // detail::add_number

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/stdlib.h>
#include <cvc/state/state_exec/volume_value.h>
#include <cvc/volume/volume.h>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cvc::state_exec {

namespace {

using volume_ptr = std::shared_ptr<const cvc::volume>;

[[noreturn]] void fail(const char *cls, const char *who, const std::string &what) {
  throw dsl_error(cls, std::string(who) + ": " + what);
}

void expect_args(std::span<const value_t> args, std::size_t least, std::size_t most,
                 const char *who) {
  if (args.size() >= least && args.size() <= most)
    return;
  const std::string n =
      least == most ? std::to_string(least) : std::to_string(least) + " to " + std::to_string(most);
  fail("TypeError", who,
       "expected " + n + (most == 1 ? " argument" : " arguments") + ", got " +
           std::to_string(args.size()));
}

// The volume `obj` holds, const or not (data_kind.h); null when it holds none. While what this
// returns lives, the volume has another holder, so it isn't written in place (writable).
volume_ptr held(const data_object &obj) {
  if (const auto *p = boost::any_cast<volume_ptr>(&obj.payload))
    return *p;
  if (const auto *p = boost::any_cast<std::shared_ptr<cvc::volume>>(&obj.payload))
    return *p;
  return nullptr;
}

// The volume in `obj`, which is one (as_volume), for a read that ends before anything can write it.
const cvc::volume &peek(const data_object &obj) {
  if (const auto *p = boost::any_cast<volume_ptr>(&obj.payload))
    return **p;
  return **boost::any_cast<std::shared_ptr<cvc::volume>>(&obj.payload);
}

const data_object_ptr &volume_arg(const value_t &v, const char *who) {
  if (const data_object_ptr *obj = as_volume(v))
    return *obj;
  fail("TypeError", who, "expected a volume, got " + v.type_name());
}

std::string dims_text(const cvc::voxels &v) {
  return std::to_string(v.XDim()) + "x" + std::to_string(v.YDim()) + "x" + std::to_string(v.ZDim());
}

std::uint64_t voxel_count(const cvc::voxels &v) { return v.XDim() * v.YDim() * v.ZDim(); }
std::uint64_t byte_count(const cvc::voxels &v) { return voxel_count(v) * v.voxelSize(); }

// -- voxels --------------------------------------------------------------------------------------

// f(T{}) for the C++ type T of a voxel of type `t`.
template <class F> auto with_type(cvc::data_type t, const char *who, F &&f) {
  switch (t) {
  case cvc::UChar:
    return f(static_cast<unsigned char>(0));
  case cvc::UShort:
    return f(static_cast<unsigned short>(0));
  case cvc::UInt:
    return f(static_cast<unsigned int>(0));
  case cvc::Float:
    return f(static_cast<float>(0));
  case cvc::Double:
    return f(static_cast<double>(0));
  case cvc::UInt64:
    return f(static_cast<std::uint64_t>(0));
  case cvc::Char: // signed whatever the platform's char is, as voxels reads it
    return f(static_cast<signed char>(0));
  case cvc::Int:
    return f(static_cast<int>(0));
  case cvc::Int64:
    return f(static_cast<std::int64_t>(0));
  case cvc::Undefined:
    break;
  }
  fail("ValueError", who, "the volume has no voxel type");
}

template <class T> T load(const unsigned char *data, std::uint64_t at) {
  T x;
  std::memcpy(&x, data + at * sizeof(T), sizeof(T));
  return x;
}

// A voxel as a value, exactly: an int for an integer type, else a float.
template <class T> value_t value_of(T x, const char *who) {
  if constexpr (std::is_floating_point_v<T>) {
    return value_t(static_cast<double>(x));
  } else {
    if constexpr (std::is_same_v<T, std::uint64_t>)
      if (x > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        fail("ValueError", who, "voxel " + std::to_string(x) + " is past the largest int");
    return value_t(static_cast<std::int64_t>(x));
  }
}

value_t read_voxel(const cvc::volume &v, std::uint64_t at, const char *who) {
  const unsigned char *data = v.data_ptr();
  return with_type(v.voxelType(), who,
                   [&](auto t) { return value_of(load<decltype(t)>(data, at), who); });
}

// A value as the bytes of one voxel.
struct voxel_bytes {
  std::array<unsigned char, 8> data{};
  std::size_t size = 0;
};

// "300", "the float 1", "nil", "a string": what a refused value is, for the message. A whole float
// prints as its digits, as an int does.
std::string refused_text(const value_t &v) {
  if (v.is_nil() || std::holds_alternative<std::int64_t>(v.v))
    return to_string(v);
  if (std::holds_alternative<double>(v.v))
    return "the float " + to_string(v);
  return "a " + v.type_name();
}

// `v` as a voxel of type `type`. An integer type takes an int in its range and nothing else, a
// float type an int or a float, rounded to the nearest it holds.
voxel_bytes to_voxel(cvc::data_type type, const value_t &v, const char *who) {
  return with_type(type, who, [&](auto t) {
    using T = decltype(t);
    const auto refuse = [&](const std::string &takes) {
      fail("ValueError", who,
           std::string("a volume of ") + cvc::data_type_strings[type] + " takes " + takes +
               ", not " + refused_text(v));
    };
    const auto *n = std::get_if<std::int64_t>(&v.v);
    T x{};
    if constexpr (std::is_floating_point_v<T>) {
      if (n)
        x = static_cast<T>(*n);
      else if (const auto *d = std::get_if<double>(&v.v))
        x = static_cast<T>(*d);
      else
        refuse("an int or a float");
    } else {
      // The ints a T and an int both hold.
      constexpr std::int64_t lo = static_cast<std::int64_t>(std::numeric_limits<T>::min());
      constexpr std::int64_t hi = std::is_same_v<T, std::uint64_t>
                                      ? std::numeric_limits<std::int64_t>::max()
                                      : static_cast<std::int64_t>(std::numeric_limits<T>::max());
      if (!n || *n < lo || *n > hi)
        refuse("an int from " + std::to_string(lo) + " to " + std::to_string(hi));
      x = static_cast<T>(*n);
    }
    voxel_bytes out;
    out.size = sizeof(T);
    std::memcpy(out.data.data(), &x, sizeof(T));
    return out;
  });
}

// Where v[x, y, z] is in the buffer, in voxels.
std::uint64_t voxel_offset(const cvc::volume &v, std::span<const value_t> index, const char *who) {
  const std::array<std::uint64_t, 3> dims{v.XDim(), v.YDim(), v.ZDim()};
  std::array<std::int64_t, 3> at{};
  if (index.size() != 3)
    fail("TypeError", who,
         "a volume takes three ints, v[x, y, z], got " + std::to_string(index.size()) +
             (index.size() == 1 ? " index" : " indices"));
  for (std::size_t i = 0; i < 3; ++i) {
    const auto *n = std::get_if<std::int64_t>(&index[i].v);
    if (!n)
      fail("TypeError", who,
           "a volume takes three ints, v[x, y, z], got a " + index[i].type_name());
    at[i] = *n;
  }
  for (std::size_t i = 0; i < 3; ++i)
    if (at[i] < 0 || static_cast<std::uint64_t>(at[i]) >= dims[i])
      fail("IndexError", who,
           "[" + std::to_string(at[0]) + ", " + std::to_string(at[1]) + ", " +
               std::to_string(at[2]) + "] is outside a " + dims_text(v) + " volume");
  return static_cast<std::uint64_t>(at[0]) +
         dims[0] *
             (static_cast<std::uint64_t>(at[1]) + dims[1] * static_cast<std::uint64_t>(at[2]));
}

// -- sliced work ---------------------------------------------------------------------------------

// Work over `units` voxels or values, in order, a slice at a time: a node per kDataNodeBytes bytes
// walked, `unit_bytes` of them a unit. A deadline check comes every kPartNodes nodes at most.
class walk_job : public data_job {
public:
  bool step(std::size_t budget) override {
    std::size_t used = 0;
    while (at_ < units_) {
      if (budget != 0 && used >= budget)
        return false;
      const std::size_t nodes = budget == 0 ? kPartNodes : std::min(kPartNodes, budget - used);
      const std::uint64_t n = std::min<std::uint64_t>(units_ - at_, nodes * per_node_);
      eval_deadline_check(ctx_, who_);
      part(at_, n);
      at_ += n;
      const std::size_t walked = static_cast<std::size_t>((n + per_node_ - 1) / per_node_);
      used += walked;
      nodes_ += walked;
    }
    return true;
  }

protected:
  walk_job(std::uint64_t units, std::size_t unit_bytes, const char *who)
      : units_(units), per_node_(std::max<std::size_t>(1, kDataNodeBytes / unit_bytes)), who_(who) {
  }

  // Units [at, at + n).
  virtual void part(std::uint64_t at, std::uint64_t n) = 0;

  const char *who() const { return who_; }

private:
  static constexpr std::size_t kPartNodes = 256; // 64 KiB of voxels
  std::uint64_t units_;
  std::uint64_t per_node_;
  std::uint64_t at_ = 0;
  const char *who_;
};

// What a new volume is, apart from its voxels.
struct volume_shape {
  cvc::app *app;
  cvc::dimension dims;
  cvc::data_type type;
  cvc::bounding_box box;
  std::string desc = "No Name"; // as cvc::volume starts

  std::uint64_t voxels() const { return dims[0] * dims[1] * dims[2]; }
  std::size_t voxel_size() const { return cvc::data_type_sizes[type]; }
  std::uint64_t bytes() const { return voxels() * voxel_size(); }
};

volume_shape shape_of(const cvc::volume &v) {
  return {&v.ctx(), v.voxel_dimensions(), v.voxelType(), v.boundingBox(), v.desc()};
}

// A volume the program made, as a value.
value_t made_value(std::shared_ptr<cvc::volume> v) {
  auto obj = std::make_shared<data_object>();
  obj->payload = volume_ptr(std::move(v));
  obj->type_name = payload_type_name(obj->payload);
  obj->counted = true;
  return value_t(std::move(obj));
}

// Builds a volume: its buffer, not zeroed first, is written by `write(out, at, n)`, which writes
// voxels [at, at + n) starting at `out`.
class build_job final : public walk_job {
public:
  using write_fn = std::function<void(unsigned char *out, std::uint64_t at, std::uint64_t n)>;

  build_job(volume_shape shape, std::size_t unit_bytes, write_fn write, const char *who)
      : walk_job(shape.voxels(), unit_bytes, who), shape_(std::move(shape)),
        write_(std::move(write)) {
    try {
      buffer_.reset(new unsigned char[static_cast<std::size_t>(shape_.bytes())]);
    } catch (const std::bad_alloc &) {
      fail("MemoryError", who, "no memory for " + std::to_string(shape_.bytes()) + " bytes");
    }
  }

  value_t result() override {
    auto v = std::make_shared<cvc::volume>(*shape_.app, std::move(buffer_), shape_.dims,
                                           shape_.type, shape_.box);
    v->desc(shape_.desc);
    return made_value(std::move(v));
  }

  std::size_t held_bytes() const override {
    return sizeof(*this) + static_cast<std::size_t>(shape_.bytes());
  }

protected:
  void part(std::uint64_t at, std::uint64_t n) override {
    write_(buffer_.get() + at * shape_.voxel_size(), at, n);
  }

private:
  volume_shape shape_;
  write_fn write_;
  boost::shared_array<unsigned char> buffer_;
};

// The job that builds a volume of `shape`, its bytes checked against the allocation limit first.
std::unique_ptr<data_job> make_build_job(exec_context *ctx, volume_shape shape,
                                         build_job::write_fn write, const char *who,
                                         std::size_t unit_bytes = 0) {
  const std::uint64_t bytes = shape.bytes();
  eval_alloc_check(ctx,
                   static_cast<std::size_t>(
                       std::min<std::uint64_t>(bytes, std::numeric_limits<std::size_t>::max())),
                   who);
  if (unit_bytes == 0)
    unit_bytes = std::max<std::size_t>(1, shape.voxel_size());
  return std::make_unique<build_job>(std::move(shape), unit_bytes, std::move(write), who);
}

// -- writing -------------------------------------------------------------------------------------

// The volume `obj` holds, to write in place: one made for a program that nothing but `obj` holds,
// nor its voxels. Null when a write has to copy it first.
cvc::volume *writable(data_object &obj) {
  if (!obj.counted)
    return nullptr;
  const auto *p = boost::any_cast<volume_ptr>(&obj.payload);
  if (!p || !*p || p->use_count() != 1)
    return nullptr;
  // The last other holder may have been a thread that read the voxels, and a count orders nothing.
  // Taking and dropping a reference does: it comes after that holder's drop, and so after its
  // reads. No new holder can come meanwhile, since only this thread has `obj`. The same goes for
  // the buffer, which another volume may have shared (volume.set-box).
  volume_ptr(*p).reset();
  if (!(*p)->is_unique())
    return nullptr;
  (*p)->data_as_shared_array().reset();
  return const_cast<cvc::volume *>(p->get()); // made_value's: not a const object
}

void put_voxel(cvc::volume &v, std::uint64_t at, const voxel_bytes &x) {
  unsigned char *data = *v;
  std::memcpy(data + at * x.size, x.data.data(), x.size);
  v.unsetMinMax(); // a host that is given the volume finds the new range
}

build_job::write_fn copy_of(volume_ptr from) {
  return [from = std::move(from)](unsigned char *out, std::uint64_t at, std::uint64_t n) {
    std::memcpy(out, from->data_ptr() + at * from->voxelSize(),
                static_cast<std::size_t>(n * from->voxelSize()));
  };
}

// Gives `obj` a volume of its own (one it can write in place), then `then` that volume; what
// `then` gives is the call's value. The copy may take several steps, in which another process that
// holds `obj` (a fork) may write to it: that one's copy then stands, with its writes, and this one
// is dropped.
value_t with_own_volume(exec_context *ctx, const data_object_ptr &obj, const char *who,
                        std::function<value_t(cvc::volume &)> then) {
  if (cvc::volume *mine = writable(*obj))
    return then(*mine);
  volume_ptr from = held(*obj);
  auto copy = make_build_job(ctx, shape_of(*from), copy_of(from), who);
  return run_data_job(
      ctx, std::move(copy),
      [ctx, obj, who, from = std::move(from), then = std::move(then)](value_t made) mutable {
        const auto take = [&obj](const value_t &v) {
          data_object &copy = *std::get<data_object_ptr>(v.v);
          obj->payload = std::exchange(copy.payload, boost::any());
          obj->counted = true;
        };
        const bool same = held(*obj) == from;
        from.reset();
        if (same)
          take(made);
        cvc::volume *mine = writable(*obj);
        if (!mine) {
          // Written by the other process and then shared again (stored, say): copied here and now.
          const volume_ptr now = held(*obj);
          const auto again = make_build_job(ctx, shape_of(*now), copy_of(now), who);
          take(run_to_completion(ctx, *again));
          mine = writable(*obj);
        }
        return then(*mine);
      });
}

// -- arguments -----------------------------------------------------------------------------------

const std::vector<value_t> &list_of(const value_t &v, std::size_t n, const char *who,
                                    const char *what) {
  const auto *l = std::get_if<list_ptr>(&v.v);
  if (!l || !*l)
    fail("TypeError", who, std::string("expected ") + what + ", got " + v.type_name());
  if ((*l)->size() != n)
    fail("ValueError", who,
         std::string("expected ") + what + ", got a list of " + std::to_string((*l)->size()));
  return **l;
}

std::array<std::int64_t, 3> three_ints(const value_t &v, const char *who, const char *what) {
  const std::vector<value_t> &l = list_of(v, 3, who, what);
  std::array<std::int64_t, 3> out{};
  for (std::size_t i = 0; i < 3; ++i) {
    const auto *n = std::get_if<std::int64_t>(&l[i].v);
    if (!n)
      fail("TypeError", who,
           std::string("expected ") + what + ", got a " + l[i].type_name() + " in it");
    out[i] = *n;
  }
  return out;
}

std::optional<double> number_of(const value_t &v) {
  if (const auto *n = std::get_if<std::int64_t>(&v.v))
    return static_cast<double>(*n);
  if (const auto *d = std::get_if<double>(&v.v))
    return *d;
  return std::nullopt;
}

// The dimensions of a volume to make: as ari.volume_new takes them (the WASM ABI's), each from 1
// to 2^20 and 2^40 voxels in all.
cvc::dimension dims_of(const value_t &v, const char *who) {
  const auto n = three_ints(v, who, "a list of three sizes (nx ny nz)");
  constexpr std::int64_t most = std::int64_t{1} << 20;
  for (const std::int64_t x : n)
    if (x < 1 || x > most)
      fail("ValueError", who, "a size is from 1 to 1048576 voxels, not " + std::to_string(x));
  // At most 2^60: no overflow.
  if (n[0] * n[1] * n[2] > (std::int64_t{1} << 40))
    fail("ValueError", who, "a volume has at most 2^40 voxels");
  return cvc::dimension(static_cast<cvc::uint64>(n[0]), static_cast<cvc::uint64>(n[1]),
                        static_cast<cvc::uint64>(n[2]));
}

cvc::data_type type_of(const value_t &v, const char *who) {
  const auto *name = std::get_if<std::string>(&v.v);
  if (!name)
    fail("TypeError", who, "expected a voxel type's name, got " + v.type_name());
  for (int t = cvc::UChar; t < cvc::Undefined; ++t)
    if (*name == cvc::data_type_strings[t])
      return static_cast<cvc::data_type>(t);
  std::string names;
  for (int t = cvc::UChar; t < cvc::Undefined; ++t) {
    if (t != cvc::UChar)
      names += t + 1 == cvc::Undefined ? " or " : ", ";
    names += cvc::data_type_strings[t];
  }
  fail("ValueError", who, "a voxel type is " + names + ", not " + to_string(v));
}

cvc::bounding_box box_of(const value_t &v, const char *who) {
  const std::vector<value_t> &l = list_of(v, 6, who, "a box (x0 y0 z0 x1 y1 z1)");
  std::array<double, 6> b{};
  for (std::size_t i = 0; i < 6; ++i) {
    const std::optional<double> x = number_of(l[i]);
    if (!x)
      fail("TypeError", who, "a box is six numbers, got a " + l[i].type_name() + " in it");
    if (!std::isfinite(*x))
      fail("ValueError", who, "a box is six finite numbers, got " + to_string(l[i]));
    b[i] = *x;
  }
  for (std::size_t i = 0; i < 3; ++i)
    if (b[i] > b[i + 3])
      fail("ValueError", who,
           "a box's far corner is not before its near one: " + to_string(l[i]) + " is past " +
               to_string(l[i + 3]));
  return cvc::bounding_box(b[0], b[1], b[2], b[3], b[4], b[5]);
}

value_t floats(std::initializer_list<double> xs) {
  std::vector<value_t> out;
  out.reserve(xs.size());
  for (const double x : xs)
    out.emplace_back(x);
  return make_list(std::move(out));
}

// -- the functions -------------------------------------------------------------------------------

value_t volume_dims(call_args args) {
  constexpr const char *who = "volume.dims";
  expect_args(args, 1, 1, who);
  const cvc::volume &v = peek(*volume_arg(args[0], who));
  return make_list({value_t(static_cast<std::int64_t>(v.XDim())),
                    value_t(static_cast<std::int64_t>(v.YDim())),
                    value_t(static_cast<std::int64_t>(v.ZDim()))});
}

value_t volume_type(call_args args) {
  constexpr const char *who = "volume.type";
  expect_args(args, 1, 1, who);
  return value_t(std::string(peek(*volume_arg(args[0], who)).voxelTypeStr()));
}

value_t volume_box(call_args args) {
  constexpr const char *who = "volume.box";
  expect_args(args, 1, 1, who);
  const cvc::bounding_box &b = peek(*volume_arg(args[0], who)).boundingBox();
  return floats({b.minx, b.miny, b.minz, b.maxx, b.maxy, b.maxz});
}

value_t volume_set_box(call_args args) {
  constexpr const char *who = "volume.set-box";
  expect_args(args, 2, 2, who);
  const data_object_ptr &obj = volume_arg(args[0], who);
  const cvc::bounding_box box = box_of(args[1], who);
  if (cvc::volume *mine = writable(*obj)) {
    mine->boundingBox(box);
    return args[0];
  }
  // A volume of the program's own over the same voxels, which stay whoever's they are.
  auto next = std::make_shared<cvc::volume>(peek(*obj));
  next->boundingBox(box);
  obj->payload = volume_ptr(std::move(next));
  return args[0];
}

value_t volume_spacing(call_args args) {
  constexpr const char *who = "volume.spacing";
  expect_args(args, 1, 1, who);
  const cvc::volume &v = peek(*volume_arg(args[0], who));
  return floats({v.XSpan(), v.YSpan(), v.ZSpan()});
}

// The least or greatest voxel, as voxels::calcMinMax finds them: a NaN is passed over anywhere but
// first. Scanned afresh, since a write leaves the volume's own range unset, and never through
// voxels::min(), which writes that range into a volume other threads may be reading.
template <class T> class extreme_job final : public walk_job {
public:
  extreme_job(volume_ptr v, bool greatest, const char *who)
      : walk_job(voxel_count(*v), sizeof(T), who), v_(std::move(v)), greatest_(greatest),
        best_(load<T>(v_->data_ptr(), 0)) {}

  value_t result() override { return value_of(best_, who()); }

protected:
  void part(std::uint64_t at, std::uint64_t n) override {
    const unsigned char *data = v_->data_ptr();
    T best = best_;
    for (std::uint64_t i = at; i < at + n; ++i) {
      const T x = load<T>(data, i);
      if (greatest_ ? x > best : x < best)
        best = x;
    }
    best_ = best;
  }

private:
  volume_ptr v_; // held, so a write meanwhile goes to a copy
  bool greatest_;
  T best_;
};

value_t volume_extreme(call_args args, bool greatest, const char *who) {
  expect_args(args, 1, 1, who);
  volume_ptr v = held(*volume_arg(args[0], who));
  if (voxel_count(*v) == 0)
    fail("ValueError", who, "the volume has no voxels");
  auto job = with_type(v->voxelType(), who, [&](auto t) -> std::unique_ptr<data_job> {
    return std::make_unique<extreme_job<decltype(t)>>(v, greatest, who);
  });
  v.reset();
  return run_data_job(args.context(), std::move(job));
}

value_t volume_copy(call_args args) {
  constexpr const char *who = "volume.copy";
  expect_args(args, 1, 1, who);
  return value_t(own_object(volume_arg(args[0], who)));
}

value_t volume_fill(call_args args) {
  constexpr const char *who = "volume.fill";
  expect_args(args, 2, 2, who);
  const data_object_ptr &obj = volume_arg(args[0], who);
  const volume_ptr v = held(*obj);
  const voxel_bytes x = to_voxel(v->voxelType(), args[1], who);
  auto job = make_build_job(
      args.context(), shape_of(*v),
      [x](unsigned char *out, std::uint64_t, std::uint64_t n) {
        for (std::uint64_t i = 0; i < n; ++i)
          std::memcpy(out + i * x.size, x.data.data(), x.size);
      },
      who);
  return run_data_job(args.context(), std::move(job), [obj](value_t made) {
    const data_object_ptr &filled = std::get<data_object_ptr>(made.v);
    // A box set meanwhile, by a process that shares the volume, stays.
    writable(*filled)->boundingBox(peek(*obj).boundingBox());
    obj->payload = std::exchange(filled->payload, boost::any());
    obj->counted = true;
    return value_t(obj);
  });
}

value_t volume_sample(call_args args) {
  constexpr const char *who = "volume.sample";
  expect_args(args, 4, 4, who);
  const cvc::volume &v = peek(*volume_arg(args[0], who));
  std::array<double, 3> at{};
  for (std::size_t i = 0; i < 3; ++i) {
    const std::optional<double> x = number_of(args[i + 1]);
    if (!x)
      fail("TypeError", who, "a point is three numbers, got a " + args[i + 1].type_name());
    at[i] = *x;
  }
  if (!v.boundingBox().contains(at[0], at[1], at[2]))
    fail("ValueError", who,
         "(" + to_string(args[1]) + " " + to_string(args[2]) + " " + to_string(args[3]) +
             ") is outside the volume's box");
  return value_t(v.interpolate(at[0], at[1], at[2]));
}

value_t volume_sub(call_args args) {
  constexpr const char *who = "volume.sub";
  expect_args(args, 3, 3, who);
  volume_ptr v = held(*volume_arg(args[0], who));
  const auto from = three_ints(args[1], who, "a first voxel (x y z)");
  const cvc::dimension dims = dims_of(args[2], who);
  const std::array<std::uint64_t, 3> whole{v->XDim(), v->YDim(), v->ZDim()};
  std::array<std::uint64_t, 3> first{};
  for (std::size_t i = 0; i < 3; ++i) {
    if (from[i] < 0 || static_cast<std::uint64_t>(from[i]) >= whole[i] ||
        dims[static_cast<int>(i)] > whole[i] - static_cast<std::uint64_t>(from[i]))
      fail("IndexError", who,
           to_string(args[2]) + " voxels from " + to_string(args[1]) + " pass the end of a " +
               dims_text(*v) + " volume");
    first[i] = static_cast<std::uint64_t>(from[i]);
  }
  // Each voxel stays where it was (volume::sub).
  const std::array<double, 3> span{v->XSpan(), v->YSpan(), v->ZSpan()};
  const cvc::bounding_box &b = v->boundingBox();
  const std::array<double, 3> corner{b.minx + span[0] * static_cast<double>(first[0]),
                                     b.miny + span[1] * static_cast<double>(first[1]),
                                     b.minz + span[2] * static_cast<double>(first[2])};
  volume_shape shape = shape_of(*v);
  shape.dims = dims;
  shape.box = cvc::bounding_box(corner[0], corner[1], corner[2],
                                corner[0] + span[0] * static_cast<double>(dims[0] - 1),
                                corner[1] + span[1] * static_cast<double>(dims[1] - 1),
                                corner[2] + span[2] * static_cast<double>(dims[2] - 1));
  const std::uint64_t nx = dims[0], ny = dims[1];
  auto job = make_build_job(
      args.context(), std::move(shape),
      [v, first, whole, nx, ny](unsigned char *out, std::uint64_t at, std::uint64_t n) {
        const std::size_t size = v->voxelSize();
        const unsigned char *data = v->data_ptr();
        while (n > 0) { // the rest of a row at a time
          const std::uint64_t i = at % nx, j = at / nx % ny, k = at / nx / ny;
          const std::uint64_t run = std::min(n, nx - i);
          const std::uint64_t src =
              first[0] + i + whole[0] * (first[1] + j + whole[1] * (first[2] + k));
          std::memcpy(out, data + src * size, static_cast<std::size_t>(run * size));
          out += run * size;
          at += run;
          n -= run;
        }
      },
      who);
  return run_data_job(args.context(), std::move(job));
}

// Every voxel as a value, x fastest.
class to_list_job final : public walk_job {
public:
  to_list_job(volume_ptr v, const char *who)
      : walk_job(voxel_count(*v), kDataNodeBytes, who), v_(std::move(v)) {
    out_.reserve(static_cast<std::size_t>(voxel_count(*v_)));
  }
  value_t result() override { return make_list(std::move(out_)); }
  std::size_t held_bytes() const override {
    return sizeof(*this) + out_.capacity() * sizeof(value_t);
  }

protected:
  void part(std::uint64_t at, std::uint64_t n) override {
    const unsigned char *data = v_->data_ptr();
    with_type(v_->voxelType(), who(), [&](auto t) {
      for (std::uint64_t i = at; i < at + n; ++i)
        out_.push_back(value_of(load<decltype(t)>(data, i), who()));
    });
  }

private:
  volume_ptr v_;
  std::vector<value_t> out_;
};

value_t volume_to_list(call_args args) {
  constexpr const char *who = "volume.to-list";
  expect_args(args, 1, 1, who);
  const volume_ptr v = held(*volume_arg(args[0], who));
  constexpr std::uint64_t most = std::numeric_limits<std::size_t>::max() / sizeof(value_t);
  const std::uint64_t n = voxel_count(*v);
  eval_alloc_check(args.context(),
                   n > most ? std::numeric_limits<std::size_t>::max()
                            : static_cast<std::size_t>(n) * sizeof(value_t),
                   who);
  return run_data_job(args.context(), std::make_unique<to_list_job>(v, who));
}

cvc::app &app_of(const intrinsics_context *ctx, const char *who) {
  if (!ctx || !ctx->root)
    throw std::runtime_error(std::string(who) + ": no state tree here");
  return ctx->root->context();
}

// (volume.new dims type [box]): zeroed.
value_t volume_new(const intrinsics_context *ctx, call_args args) {
  constexpr const char *who = "volume.new";
  expect_args(args, 2, 3, who);
  volume_shape shape{&app_of(ctx, who), dims_of(args[0], who), type_of(args[1], who),
                     cvc::bounding_box(-0.5, -0.5, -0.5, 0.5, 0.5, 0.5)};
  if (args.size() == 3)
    shape.box = box_of(args[2], who);
  const std::size_t size = shape.voxel_size();
  auto job = make_build_job(
      args.context(), std::move(shape),
      [size](unsigned char *out, std::uint64_t, std::uint64_t n) {
        std::memset(out, 0, static_cast<std::size_t>(n * size));
      },
      who);
  return run_data_job(args.context(), std::move(job));
}

// (volume.from-list dims type values [box]): the values x fastest, as volume.to-list gives them.
value_t volume_from_list(const intrinsics_context *ctx, call_args args) {
  constexpr const char *who = "volume.from-list";
  expect_args(args, 3, 4, who);
  volume_shape shape{&app_of(ctx, who), dims_of(args[0], who), type_of(args[1], who),
                     cvc::bounding_box(-0.5, -0.5, -0.5, 0.5, 0.5, 0.5)};
  const auto *l = std::get_if<list_ptr>(&args[2].v);
  if (!l || !*l)
    fail("TypeError", who, "expected a list of voxels, got " + args[2].type_name());
  if (args.size() == 4)
    shape.box = box_of(args[3], who);
  const std::uint64_t want = shape.voxels();
  const auto check = [want](const std::vector<value_t> &values) {
    if (values.size() != want)
      fail("ValueError", who,
           "the volume has " + std::to_string(want) + " voxels, got a list of " +
               std::to_string(values.size()));
  };
  check(**l);
  const cvc::data_type type = shape.type;
  auto job = make_build_job(
      args.context(), std::move(shape),
      [values = *l, check, type](unsigned char *out, std::uint64_t at, std::uint64_t n) {
        check(*values); // it may have changed since the last slice
        for (std::uint64_t i = 0; i < n; ++i) {
          const voxel_bytes x = to_voxel(type, (*values)[static_cast<std::size_t>(at + i)], who);
          std::memcpy(out + i * x.size, x.data.data(), x.size);
        }
      },
      who, kDataNodeBytes);
  return run_data_job(args.context(), std::move(job));
}

} // namespace

// -- indexing ------------------------------------------------------------------------------------

const data_object_ptr *as_volume(const value_t &v) {
  const auto *obj = std::get_if<data_object_ptr>(&v.v);
  return obj && *obj && kind_of(**obj) == data_kind::volume ? obj : nullptr;
}

value_t volume_at(const data_object_ptr &obj, std::span<const value_t> index, const char *who) {
  const cvc::volume &v = peek(*obj);
  return read_voxel(v, voxel_offset(v, index, who), who);
}

value_t volume_set_at(exec_context *ctx, const data_object_ptr &obj, std::span<const value_t> index,
                      const value_t &value, const char *who) {
  const std::uint64_t at = voxel_offset(peek(*obj), index, who);
  const voxel_bytes x = to_voxel(peek(*obj).voxelType(), value, who);
  if (cvc::volume *mine = writable(*obj)) {
    put_voxel(*mine, at, x);
    return value;
  }
  return with_own_volume(ctx, obj, who, [at, x, value](cvc::volume &v) {
    put_voxel(v, at, x);
    return value;
  });
}

value_t volume_add_at(exec_context *ctx, const data_object_ptr &obj, std::span<const value_t> index,
                      const value_t &delta, const char *who, bool fetch) {
  // First on the volume as it is, so a sum that doesn't fit copies nothing.
  const cvc::volume &v = peek(*obj);
  const std::uint64_t at = voxel_offset(v, index, who);
  (void)to_voxel(v.voxelType(), detail::add_number(read_voxel(v, at, who), delta, who), who);
  // Then read and written in one go, once the volume is the program's own: another process that
  // shares it may have written the voxel while the copy was made.
  return with_own_volume(ctx, obj, who, [at, delta, who, fetch](cvc::volume &v) {
    value_t old = read_voxel(v, at, who);
    value_t sum = detail::add_number(old, delta, who);
    put_voxel(v, at, to_voxel(v.voxelType(), sum, who));
    return fetch ? old : sum;
  });
}

std::size_t counted_bytes(const data_object &obj) {
  if (!obj.counted)
    return 0;
  const auto *p = boost::any_cast<volume_ptr>(&obj.payload);
  if (!p || !*p)
    return 0;
  // Holders of the volume times volumes over its buffer (one count is this function's own).
  const std::uint64_t holders = static_cast<std::uint64_t>(std::max(1L, p->use_count()));
  const std::uint64_t volumes =
      static_cast<std::uint64_t>(std::max(1L, (*p)->data_as_shared_array().use_count() - 1));
  return static_cast<std::size_t>(byte_count(**p) / (holders * volumes));
}

// -- registration --------------------------------------------------------------------------------

void register_volume_module(stdlib_registry &registry) {
  const auto reg = [&registry](const char *name, auto fn) {
    registry.register_function("volume", name, fn);
  };
  reg("volume.dims", volume_dims);
  reg("volume.type", volume_type);
  reg("volume.box", volume_box);
  reg("volume.set-box", volume_set_box);
  reg("volume.spacing", volume_spacing);
  reg("volume.min", [](call_args args) { return volume_extreme(args, false, "volume.min"); });
  reg("volume.max", [](call_args args) { return volume_extreme(args, true, "volume.max"); });
  reg("volume.copy", volume_copy);
  reg("volume.fill", volume_fill);
  reg("volume.sample", volume_sample);
  reg("volume.sub", volume_sub);
  reg("volume.to-list", volume_to_list);
}

void register_volume_makers(const environment_ptr &env, intrinsics_context *ctx) {
  builtins::register_fn(env, "volume.new", [ctx](call_args args) { return volume_new(ctx, args); });
  builtins::register_fn(env, "volume.from-list",
                        [ctx](call_args args) { return volume_from_list(ctx, args); });
}

} // namespace cvc::state_exec
