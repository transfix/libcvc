/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Jolt backend of cvc::physics.
//
// This file is compiled as its own target (cvc_physics_jolt, src/cvc/CMakeLists.txt)
// with Jolt::Jolt linked PRIVATE, so Jolt's JPH_* compile definitions reach only
// this translation unit, never libcvc's other sources or its consumers. It sees
// the std-only cvc/physics headers and nothing else of libcvc.
//
// Rules from docs/roadmap/NAV-VEHICLE-PHYSICS-ROADMAP.md:
//  - Z up. Jolt's height fields are Y up in shape space; the body that carries one
//    is rotated so shape (x, y, z) lands on world (y, z, x), with rows along +y.
//  - One μ for every plant: friction is combined from cvc materials attached to
//    every shape and height-field cell, so the tire (P2) and a box read one table.
//  - Contact events are sorted by the facade, so worker threads never reorder them.
//  - Jolt is built without exceptions: nothing here throws across a Jolt callback.
//    Callbacks record into a buffer under a mutex and flag, never throw, on failure.

// clang-format off
#include <Jolt/Jolt.h> // first: every other Jolt header needs the configuration it sets
// clang-format on

#include "../backend_impl.h"
#include "jolt_groups.h"
#include "jolt_material.h"
#include "jolt_vehicle_controller.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/IssueReporting.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/PhysicsMaterial.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorder.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/RegisterTypes.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {
namespace physics {
namespace detail {

namespace {

// --- process-wide Jolt setup --------------------------------------------------

void trace_impl(const char *fmt, ...) {
  std::va_list args;
  va_start(args, fmt);
  std::fputs("cvc::physics (Jolt): ", stderr);
  std::vfprintf(stderr, fmt, args);
  std::fputc('\n', stderr);
  va_end(args);
}

#ifdef JPH_ENABLE_ASSERTS
bool assert_impl(const char *expr, const char *msg, const char *file, JPH::uint line) {
  std::fprintf(stderr, "cvc::physics (Jolt): assertion %s failed at %s:%u: %s\n", expr, file,
               static_cast<unsigned>(line), msg ? msg : "");
  return false; // do not break into a debugger
}
#endif

// Jolt keeps its allocator hooks, its factory and its type registry in process
// globals. The library requires them, so they cannot be avoided, only scoped:
// every backend holds a jolt_runtime, the first one sets Jolt up and the last one
// tears it down, so nothing outlives the worlds that use it and there is no
// singleton of ours. If something else in the process set Jolt up first (an
// application using Jolt directly), that setup is used as is and left in place.
//
// The version check comes before RegisterTypes(), which aborts the process on a
// mismatch between the JPH_* options libJolt was built with and the ones this
// file sees; a library should refuse with an error instead.
class jolt_runtime {
public:
  jolt_runtime() {
    shared &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.users == 0) {
      if (JPH::Factory::sInstance != nullptr) {
        s.owned = false;
      } else {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = trace_impl;
        JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = assert_impl;)
        s.owned = true;
      }
      if (!JPH::VerifyJoltVersionID())
        throw std::runtime_error(
            "the Jolt library was built with different JPH_* options than libcvc was compiled "
            "against (JPH_VERSION_ID mismatch); rebuild libcvc against this Jolt");
      if (s.owned) {
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
      }
    }
    ++s.users;
  }

  ~jolt_runtime() {
    shared &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (--s.users == 0 && s.owned) {
      JPH::UnregisterTypes();
      delete JPH::Factory::sInstance;
      JPH::Factory::sInstance = nullptr;
      s.owned = false;
    }
  }

  jolt_runtime(const jolt_runtime &) = delete;
  jolt_runtime &operator=(const jolt_runtime &) = delete;

private:
  // The use count of Jolt's globals: plain data guarding them, not an instance of
  // anything.
  struct shared {
    std::mutex mutex;
    int users = 0;
    bool owned = false;
  };
  static shared &state() {
    static shared s;
    return s;
  }
};

// --- layers ---------------------------------------------------------------------

// A moving body is in `moving`, unless it meets only some (world::set_meets_moving and
// set_meets_statics): `meets_static` (the static ones only), `meets_moving_only` (the moving ones
// only) or `meets_none`, each in the moving bodies' broad phase layer, so rays and queries still
// find it.
namespace layers {
constexpr JPH::ObjectLayer non_moving = 0;
constexpr JPH::ObjectLayer moving = 1;
constexpr JPH::ObjectLayer meets_static = 2;
constexpr JPH::ObjectLayer meets_moving_only = 3;
constexpr JPH::ObjectLayer meets_none = 4;
constexpr JPH::uint count = 2; // broad phase layers: non_moving and moving

// What a body of layer L meets: the static ones, and the moving ones.
inline bool meets_statics(JPH::ObjectLayer l) {
  return l == moving || l == meets_static || l == non_moving;
}
inline bool meets_moving(JPH::ObjectLayer l) {
  return l == moving || l == meets_moving_only || l == non_moving;
}
inline bool is_static(JPH::ObjectLayer l) { return l == non_moving; }
} // namespace layers

class object_pair_filter final : public JPH::ObjectLayerPairFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
    if (layers::is_static(a) && layers::is_static(b))
      return false; // static against static never collides
    // Each meets the other as what it is: a static one, or a moving one.
    const bool a_meets_b =
        layers::is_static(b) ? layers::meets_statics(a) : layers::meets_moving(a);
    const bool b_meets_a =
        layers::is_static(a) ? layers::meets_statics(b) : layers::meets_moving(b);
    return a_meets_b && b_meets_a;
  }
};

class broad_phase_layers final : public JPH::BroadPhaseLayerInterface {
public:
  JPH::uint GetNumBroadPhaseLayers() const override { return layers::count; }
  JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
    return JPH::BroadPhaseLayer(layer == layers::non_moving ? 0 : 1);
  }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
  const char *GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
    return layer == JPH::BroadPhaseLayer(layers::non_moving) ? "non_moving" : "moving";
  }
#endif
};

class object_vs_broad_phase_filter final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
  bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer bp) const override {
    if (bp == JPH::BroadPhaseLayer(layers::non_moving))
      return !layers::is_static(layer) && layers::meets_statics(layer);
    return layers::meets_moving(layer);
  }
};

// --- materials ------------------------------------------------------------------

// cvc_material (jolt_material.h) is a cvc material as Jolt sees it. Every shape
// and height-field cell this backend creates carries one, so the combine functions
// below find a cvc material on both sides of every contact.

const cvc_material *as_cvc(const JPH::PhysicsMaterial *m) {
  if (m == nullptr || m == JPH::PhysicsMaterial::sDefault.GetPtr())
    return nullptr;
  return static_cast<const cvc_material *>(m);
}

material_id material_of(const JPH::Body &b, const JPH::SubShapeID &s) {
  const cvc_material *m = as_cvc(b.GetShape()->GetMaterial(s));
  return m ? m->id : material_id(0);
}

template <combine_rule R> float combine_values(float a, float b) {
  switch (R) {
  case combine_rule::product:
    return a * b;
  case combine_rule::min:
    return std::min(a, b);
  case combine_rule::max:
    return std::max(a, b);
  case combine_rule::geometric_mean:
    return std::sqrt(a * b);
  case combine_rule::average:
    return 0.5f * (a + b);
  }
  return a * b;
}

// Material 0's values stand in for a shape without a cvc material (none should
// exist; this keeps a stray Jolt default material neutral).
template <combine_rule R, bool Friction>
float combine(const JPH::Body &b1, const JPH::SubShapeID &s1, const JPH::Body &b2,
              const JPH::SubShapeID &s2) {
  const cvc_material *m1 = as_cvc(b1.GetShape()->GetMaterial(s1));
  const cvc_material *m2 = as_cvc(b2.GetShape()->GetMaterial(s2));
  const float neutral = Friction ? 1.0f : 0.0f;
  const float a = m1 ? (Friction ? m1->friction : m1->restitution) : neutral;
  const float b = m2 ? (Friction ? m2->friction : m2->restitution) : neutral;
  return combine_values<R>(a, b);
}

template <bool Friction>
JPH::ContactConstraintManager::CombineFunction pick_combine(combine_rule r) {
  switch (r) {
  case combine_rule::product:
    return &combine<combine_rule::product, Friction>;
  case combine_rule::min:
    return &combine<combine_rule::min, Friction>;
  case combine_rule::max:
    return &combine<combine_rule::max, Friction>;
  case combine_rule::geometric_mean:
    return &combine<combine_rule::geometric_mean, Friction>;
  case combine_rule::average:
    return &combine<combine_rule::average, Friction>;
  }
  return &combine<combine_rule::product, Friction>;
}

// --- contacts -------------------------------------------------------------------

// Records contact events from Jolt's worker threads. Never throws: an allocation
// failure sets `overflow` and drops the event.
class contact_collector final : public JPH::ContactListener {
public:
  contact_reporting mode = contact_reporting::added_removed;
  vec3 origin;

  void begin(const vec3 &o) {
    origin = o;
    events.clear();
    removed.clear();
    overflow = false;
  }

  void OnContactAdded(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m,
                      JPH::ContactSettings &s) override {
    if (mode != contact_reporting::none)
      record(contact_event::kind::added, b1, b2, m, s);
  }

  void OnContactPersisted(const JPH::Body &b1, const JPH::Body &b2, const JPH::ContactManifold &m,
                          JPH::ContactSettings &s) override {
    if (mode == contact_reporting::all)
      record(contact_event::kind::persisted, b1, b2, m, s);
  }

  void OnContactRemoved(const JPH::SubShapeIDPair &p) override {
    if (mode == contact_reporting::none)
      return;
    std::lock_guard<std::mutex> lock(mutex);
    try {
      removed.push_back(p);
    } catch (...) {
      overflow = true;
    }
  }

  std::mutex mutex;
  std::vector<contact_event> events;
  std::vector<JPH::SubShapeIDPair> removed; // materials are looked up after the step
  bool overflow = false;

private:
  void record(contact_event::kind k, const JPH::Body &b1, const JPH::Body &b2,
              const JPH::ContactManifold &m, const JPH::ContactSettings &s) {
    contact_event e;
    e.type = k;
    e.body_a.value = b1.GetID().GetIndexAndSequenceNumber();
    e.body_b.value = b2.GetID().GetIndexAndSequenceNumber();
    e.sub_shape_a = m.mSubShapeID1.GetValue();
    e.sub_shape_b = m.mSubShapeID2.GetValue();
    e.material_a = material_of(b1, m.mSubShapeID1);
    e.material_b = material_of(b2, m.mSubShapeID2);
    e.friction = s.mCombinedFriction;
    e.restitution = s.mCombinedRestitution;
    // The midpoint of both surfaces' contact points, so swapping a and b below
    // leaves it unchanged.
    JPH::Vec3 sum = JPH::Vec3::sZero();
    const JPH::uint n1 = m.mRelativeContactPointsOn1.size(),
                    n2 = m.mRelativeContactPointsOn2.size();
    for (JPH::uint i = 0; i < n1; ++i)
      sum += m.mRelativeContactPointsOn1[i];
    for (JPH::uint i = 0; i < n2; ++i)
      sum += m.mRelativeContactPointsOn2[i];
    const JPH::Vec3 rel = (n1 + n2) > 0 ? sum / static_cast<float>(n1 + n2) : JPH::Vec3::sZero();
    e.point = {origin.x + static_cast<double>(m.mBaseOffset.GetX()) + rel.GetX(),
               origin.y + static_cast<double>(m.mBaseOffset.GetY()) + rel.GetY(),
               origin.z + static_cast<double>(m.mBaseOffset.GetZ()) + rel.GetZ()};
    // Jolt's normal moves body 2 out of body 1: it points from 1 toward 2.
    e.normal = {m.mWorldSpaceNormal.GetX(), m.mWorldSpaceNormal.GetY(), m.mWorldSpaceNormal.GetZ()};
    e.depth = m.mPenetrationDepth;
    if (e.body_b < e.body_a) {
      std::swap(e.body_a, e.body_b);
      std::swap(e.sub_shape_a, e.sub_shape_b);
      std::swap(e.material_a, e.material_b);
      e.normal = e.normal * -1.0;
    }
    std::lock_guard<std::mutex> lock(mutex);
    try {
      events.push_back(e);
    } catch (...) {
      overflow = true;
    }
  }
};

// --- saved state ----------------------------------------------------------------

// Jolt's state as bytes. Not JPH::StateRecorderImpl: that keeps a std::stringstream
// behind inline accessors, so a libcvc built against a different C++ runtime than
// libJolt (an MSVC Debug libcvc on a Release Jolt.dll) would disagree with Jolt
// about its layout. Here every byte is stored by this translation unit. Jolt has
// no exceptions, so a failed allocation is recorded, never thrown through it.
class byte_recorder final : public JPH::StateRecorder {
public:
  void WriteBytes(const void *data, size_t n) override {
    try {
      bytes.append(static_cast<const char *>(data), n);
    } catch (...) {
      failed = true;
    }
  }
  void ReadBytes(void *data, size_t n) override {
    if (n > bytes.size() - pos) {
      std::memset(data, 0, n);
      failed = true;
      return;
    }
    std::memcpy(data, bytes.data() + pos, n);
    pos += n;
  }
  bool IsEOF() const override { return pos >= bytes.size(); }
  bool IsFailed() const override { return failed; }

  std::string bytes;
  size_t pos = 0;
  bool failed = false;
};

// Begins the posed bodies' section that follows Jolt's bytes (jolt_backend::save_engine).
constexpr char kPosedMagic[8] = {'c', 'v', 'c', 'p', 'o', 's', 'e', 'd'};

// --- shapes ---------------------------------------------------------------------

// The rotation that carries a Jolt height field (Y up in shape space) into the
// world (Z up): shape x -> world y, shape y -> world z, shape z -> world x. It is
// the 120-degree turn about (1, 1, 1), whose quaternion is exact in float.
JPH::Quat heightfield_rotation() { return JPH::Quat(0.5f, 0.5f, 0.5f, 0.5f); }

JPH::Vec3 to_jolt(const vec3 &v) {
  return JPH::Vec3(static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z));
}
JPH::Quat to_jolt(const quat &q) {
  return JPH::Quat(static_cast<float>(q.x), static_cast<float>(q.y), static_cast<float>(q.z),
                   static_cast<float>(q.w))
      .Normalized();
}
vec3 from_jolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
quat from_jolt(JPH::QuatArg q) { return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}; }

std::string jolt_error(const JPH::ShapeSettings::ShapeResult &r, const char *what) {
  return std::string(what) + ": " + r.GetError().c_str();
}

struct built_shape {
  JPH::ShapeRefC shape;
  bool heightfield = false;
};

// Builds the Jolt shape for a cvc shape. `mats` maps material ids to Jolt
// materials; `body_material` is the body's own.
struct shape_builder {
  const std::vector<JPH::Ref<cvc_material>> &mats;
  material_id body_material;
  double density;

  const JPH::PhysicsMaterial *mat(material_id id) const { return mats.at(id).GetPtr(); }

  JPH::ShapeRefC create(const JPH::ShapeSettings &s, const char *what) const {
    const JPH::ShapeSettings::ShapeResult r = s.Create();
    if (r.HasError())
      throw std::invalid_argument(jolt_error(r, what));
    return r.Get();
  }

  built_shape operator()(const sphere &s) const {
    JPH::SphereShapeSettings settings(static_cast<float>(s.radius), mat(body_material));
    settings.SetDensity(static_cast<float>(density));
    return {create(settings, "sphere"), false};
  }

  built_shape operator()(const box &b) const {
    const JPH::Vec3 half = to_jolt(b.half_extents);
    const float radius = std::min(JPH::cDefaultConvexRadius, 0.5f * half.ReduceMin());
    JPH::BoxShapeSettings settings(half, radius, mat(body_material));
    settings.SetDensity(static_cast<float>(density));
    return {create(settings, "box"), false};
  }

  built_shape operator()(const convex_hull &h) const {
    JPH::Array<JPH::Vec3> points;
    points.reserve(h.points.size());
    for (const vec3 &p : h.points)
      points.push_back(to_jolt(p));
    JPH::ConvexHullShapeSettings settings(points, JPH::cDefaultConvexRadius, mat(body_material));
    settings.SetDensity(static_cast<float>(density));
    return {create(settings, "convex_hull"), false};
  }

  built_shape operator()(const mesh_data &m) const {
    JPH::VertexList vertices;
    vertices.reserve(m.vertices.size());
    for (const vec3 &v : m.vertices)
      vertices.push_back(
          JPH::Float3(static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)));
    // A per-mesh palette of the materials the triangles use.
    JPH::PhysicsMaterialList palette;
    std::map<material_id, JPH::uint32> slot;
    auto slot_of = [&](material_id id) {
      auto it = slot.find(id);
      if (it != slot.end())
        return it->second;
      const JPH::uint32 s = static_cast<JPH::uint32>(palette.size());
      palette.push_back(mat(id));
      slot.emplace(id, s);
      return s;
    };
    JPH::IndexedTriangleList triangles;
    const size_t n = m.indices.size() / 3;
    triangles.reserve(n);
    for (size_t t = 0; t < n; ++t) {
      const material_id id = m.triangle_materials.empty() ? body_material : m.triangle_materials[t];
      triangles.push_back(JPH::IndexedTriangle(m.indices[3 * t], m.indices[3 * t + 1],
                                               m.indices[3 * t + 2], slot_of(id)));
    }
    JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles), std::move(palette));
    return {create(settings, "mesh"), false};
  }

  built_shape operator()(const terrain_data &h) const {
    // Jolt wants a square grid whose side is a multiple of the block size (and at
    // least two blocks). Pad with holes.
    const JPH::uint block = 2;
    JPH::uint n = static_cast<JPH::uint>(std::max(h.rows, h.cols));
    n = std::max<JPH::uint>(2 * block, (n + block - 1) / block * block);
    // Shape sample (x, y) is at shape position (x * dy, height, y * dx), so x is the
    // row and y the column; Jolt stores sample (x, y) at index y * n + x.
    std::vector<float> samples(static_cast<size_t>(n) * n,
                               JPH::HeightFieldShapeConstants::cNoCollisionValue);
    for (int r = 0; r < h.rows; ++r)
      for (int c = 0; c < h.cols; ++c) {
        const float z = h.heights[static_cast<size_t>(r) * h.cols + c];
        if (!std::isnan(z))
          samples[static_cast<size_t>(c) * n + r] = z;
      }
    std::vector<JPH::uint8> cells(static_cast<size_t>(n - 1) * (n - 1), 0);
    if (!h.cells.empty())
      for (int r = 0; r + 1 < h.rows; ++r)
        for (int c = 0; c + 1 < h.cols; ++c)
          cells[static_cast<size_t>(c) * (n - 1) + r] =
              h.cells[static_cast<size_t>(r) * (h.cols - 1) + c];
    JPH::PhysicsMaterialList palette;
    for (material_id id : h.palette)
      palette.push_back(mat(id));
    JPH::HeightFieldShapeSettings settings(
        samples.data(), JPH::Vec3::sZero(),
        JPH::Vec3(static_cast<float>(h.dy), 1.0f, static_cast<float>(h.dx)), n, cells.data(),
        palette);
    settings.mBlockSize = block;
    settings.mBitsPerSample = std::min<JPH::uint32>(
        JPH::HeightFieldShapeConstants::cMaxBitsPerSample,
        settings.CalculateBitsPerSampleForError(static_cast<float>(h.max_error)));
    JPH::ShapeRefC shape = create(settings, "terrain");

    // The compression is lossy: check every sample against max_error rather than
    // trusting the bit count, and refuse a field Jolt cannot hold that closely.
    const auto *hf = static_cast<const JPH::HeightFieldShape *>(shape.GetPtr());
    double worst = 0.0;
    for (int r = 0; r < h.rows; ++r)
      for (int c = 0; c < h.cols; ++c) {
        const float z = h.heights[static_cast<size_t>(r) * h.cols + c];
        if (std::isnan(z))
          continue;
        if (hf->IsNoCollision(static_cast<JPH::uint>(r), static_cast<JPH::uint>(c)))
          throw std::invalid_argument("terrain: a sample became a hole in the engine");
        const double got =
            hf->GetPosition(static_cast<JPH::uint>(r), static_cast<JPH::uint>(c)).GetY();
        worst = std::max(worst, std::fabs(got - static_cast<double>(z)));
      }
    if (worst > h.max_error)
      throw std::invalid_argument("terrain: the engine stores heights within " +
                                  std::to_string(worst) + " m here, more than max_error (" +
                                  std::to_string(h.max_error) +
                                  " m); raise max_error or smooth the terrain");
    return {shape, true};
  }
};

// --- vehicles ---------------------------------------------------------------------

// What the medium under one wheel did this step: written by the wheel's collision test,
// read by the friction combine and the readback.
struct wheel_medium_state {
  bool active = false;
  double depth = 0.0, sinkage = 0.0, modulus = 0.0, traction = 0.0, rut = 0.0;
  std::uint32_t field = 0xffffffffu;
};

// One vehicle's runtime beside Jolt's constraint. Held by pointer, so the collision tester
// and the friction combine can keep pointers into it.
struct jolt_vehicle {
  JPH::Ref<JPH::VehicleConstraint> constraint;
  JPH::BodyID body;
  std::vector<wheel_medium_state> media;
  std::vector<double> loads;    // N, the last step's, for the sinkage
  std::vector<double> friction; // the ground mu each tire used this step
  std::vector<double> width, diameter;
  std::vector<float> steer; // rad, per wheel, set by the facade
  bool neutral = false;
  // Wading (set_vehicle_wading): each tire's mu factor in water, and a flooded engine, which
  // idles at 0 rpm in place of idle_rpm (vehicle_desc::engine_min_rpm), so it stops.
  std::vector<float> grip;
  bool engine_off = false;
  float idle_rpm = 0.0f;
  // The wheels' settings, which the constraint's wheels point at, and each axle's anti-roll
  // bar (-1 for none): tune_vehicle changes them in place.
  std::vector<JPH::Ref<JPH::WheelSettingsWV>> wheel_settings;
  std::vector<int> bar_of_axle;
  energy_tally tally; // the energy ledger's measurements (with a ledger)
  // The shift points with the throttle shut and wide open (rpm).
  std::pair<float, float> shift_up{0.0f, 0.0f}, shift_down{0.0f, 0.0f};
  // The clutch's strength and the converter's K-factor (vehicle_desc), for the converter's
  // capacity each step.
  float clutch_strength = 10.0f, converter_k = 0.0f;
  float converter_stall = 1.0f, converter_coupling = 0.85f; // the converter's torque ratio
  std::vector<float> gears;                                 // the gearbox's own ratios
  float reverse_gear = 0.0f;
  bool ledger = false;
};

// The wheels' ground test: a ray down the suspension, long enough to find the ground under a
// medium too (the facade's reach: its deepest medium). Where a medium lies over the ground hit
// (field.h), the contact is lifted to the medium's compacted surface, depth - sinkage above
// the ground, the sinkage from the wheel's last load (vehicle.h); the wheel touches it only
// within its suspension's travel. So a wheel rides on snow, sinks as far as its load drives
// it, and a vehicle dropped onto deep snow lands on the snow, not on the ground under it.
// A wheel touches surfaces no steeper than 80 degrees.
constexpr float kCosMaxSlope = 0.17364818f; // cos 80 degrees

class medium_tester final : public JPH::VehicleCollisionTester {
public:
  medium_tester(JPH::ObjectLayer layer, const medium_probe *probe, const double *reach,
                const vec3 *origin, jolt_vehicle *v)
      : JPH::VehicleCollisionTester(layer), _probe(probe), _reach(reach), _origin(origin), _v(v) {}

  bool Collide(JPH::PhysicsSystem &ps, const JPH::VehicleConstraint &c, JPH::uint wheel,
               JPH::RVec3Arg origin, JPH::Vec3Arg direction, const JPH::BodyID &vehicle,
               JPH::Body *&body, JPH::SubShapeID &sub_shape, JPH::RVec3 &position,
               JPH::Vec3 &normal, float &length) const override {
    _v->media[wheel] = wheel_medium_state{};
    const JPH::WheelSettings *ws = c.GetWheel(wheel)->GetSettings();
    const float radius = ws->mRadius, max_length = ws->mSuspensionMaxLength;
    const float reach = static_cast<float>(std::max(0.0, *_reach));
    const float ray_length = max_length + radius + reach;
    const JPH::RRayCast ray{origin, ray_length * direction};
    const JPH::Vec3 up = -direction;

    // The closest hit on a surface no steeper than 80 degrees, on a body the vehicle's collision
    // group meets (OW7i: not one in another group).
    class closest final : public JPH::CastRayCollector {
    public:
      closest(const JPH::PhysicsSystem &ps, const JPH::RRayCast &ray, JPH::Vec3Arg up,
              const JPH::CollisionGroup &group)
          : _ps(ps), _ray(ray), _up(up), _group(group) {}
      void AddHit(const JPH::RayCastResult &hit) override {
        if (hit.mFraction >= GetEarlyOutFraction())
          return;
        JPH::Body *b = _ps.GetBodyLockInterfaceNoLock().TryGetBody(hit.mBodyID);
        if (b == nullptr || !_group.CanCollide(b->GetCollisionGroup()))
          return;
        const JPH::RVec3 p = _ray.GetPointOnRay(hit.mFraction);
        const JPH::Vec3 n = b->GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, p);
        if (n.Dot(_up) < kCosMaxSlope)
          return;
        body = b;
        sub_shape = hit.mSubShapeID2;
        position = p;
        normal = n;
        fraction = hit.mFraction;
        UpdateEarlyOutFraction(hit.mFraction);
      }
      JPH::Body *body = nullptr;
      JPH::SubShapeID sub_shape;
      JPH::RVec3 position;
      JPH::Vec3 normal;
      float fraction = 1.0f;

    private:
      const JPH::PhysicsSystem &_ps;
      const JPH::RRayCast &_ray;
      JPH::Vec3 _up;
      const JPH::CollisionGroup &_group;
    };
    const JPH::DefaultBroadPhaseLayerFilter bp = ps.GetDefaultBroadPhaseLayerFilter(mObjectLayer);
    const JPH::DefaultObjectLayerFilter layers = ps.GetDefaultLayerFilter(mObjectLayer);
    const JPH::IgnoreSingleBodyFilter self(vehicle);
    const JPH::Body *chassis = ps.GetBodyLockInterfaceNoLock().TryGetBody(vehicle);
    const JPH::CollisionGroup none;
    closest hit(ps, ray, up, chassis ? chassis->GetCollisionGroup() : none);
    // Inside the step the bodies are locked already: the no-lock query, as Jolt's testers use.
    ps.GetNarrowPhaseQueryNoLock().CastRay(ray, JPH::RayCastSettings(), hit, bp, layers, self);
    if (hit.body == nullptr)
      return false;

    double distance = static_cast<double>(hit.fraction) * ray_length; // attachment to ground
    JPH::RVec3 contact = hit.position;
    wheel_medium m;
    if (_probe && *_probe) {
      const vec3 p{_origin->x + static_cast<double>(contact.GetX()),
                   _origin->y + static_cast<double>(contact.GetY()),
                   _origin->z + static_cast<double>(contact.GetZ())};
      if ((*_probe)(p, {up.GetX(), up.GetY(), up.GetZ()}, m) && m.depth > 0.0) {
        // At least as deep as the rut it finds (field::ruts): pressed snow stays pressed.
        const double z =
            std::min(m.depth, std::max(m.rut, bekker_sinkage(_v->loads[wheel], _v->width[wheel],
                                                             _v->diameter[wheel], m.modulus)));
        const double rise = m.depth - z;
        distance -= rise;
        contact += JPH::RVec3(up) * static_cast<JPH::Real>(rise);
        wheel_medium_state &s = _v->media[wheel];
        s.active = true;
        s.depth = m.depth;
        s.sinkage = z;
        s.modulus = m.modulus;
        s.traction = m.traction;
        s.rut = m.rut;
        s.field = m.field;
      }
    }
    const double travel = distance - radius;
    if (travel > max_length) { // the ground (or the medium on it) is out of the wheel's reach
      _v->media[wheel] = wheel_medium_state{};
      return false;
    }
    body = hit.body;
    sub_shape = hit.sub_shape;
    position = contact;
    normal = hit.normal;
    length = static_cast<float>(std::max(0.0, travel));
    return true;
  }

  // Between collision tests (world steps that skip them): test again.
  void PredictContactProperties(JPH::PhysicsSystem &ps, const JPH::VehicleConstraint &c,
                                JPH::uint wheel, JPH::RVec3Arg origin, JPH::Vec3Arg direction,
                                const JPH::BodyID &vehicle, JPH::Body *&body,
                                JPH::SubShapeID &sub_shape, JPH::RVec3 &position, JPH::Vec3 &normal,
                                float &length) const override {
    Collide(ps, c, wheel, origin, direction, vehicle, body, sub_shape, position, normal, length);
  }

private:
  const medium_probe *_probe;
  const double *_reach;
  const vec3 *_origin;
  jolt_vehicle *_v;
};

// --- the backend ----------------------------------------------------------------

class jolt_backend final : public world_backend {
public:
  explicit jolt_backend(const world_config &cfg) : _cfg(cfg), _origin(cfg.origin) {
#ifndef JPH_CROSS_PLATFORM_DETERMINISTIC
    if (cfg.determinism == determinism::cross_platform)
      throw std::runtime_error("this Jolt build is not cross-platform deterministic");
#endif
    _temp =
        std::make_unique<JPH::TempAllocatorImpl>(static_cast<JPH::uint>(cfg.temp_allocator_bytes));
    if (cfg.threads > 0) {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
      throw std::runtime_error("worker threads are not available in a wasm build without pthreads");
#else
      _jobs = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs,
                                                         JPH::cMaxPhysicsBarriers, cfg.threads);
#endif
    } else {
      _jobs = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
    }
    _ps = std::make_unique<JPH::PhysicsSystem>();
    _ps->Init(cfg.max_bodies, 0, cfg.max_body_pairs, cfg.max_contact_constraints, _bp_layers,
              _object_vs_bp, _object_pairs);
    _ps->SetContactListener(&_contacts);
    reconfigure(cfg);
  }

  // The settings that may change between steps (world::reconfigure).
  void reconfigure(const world_config &cfg) override {
    _ps->SetGravity(to_jolt(cfg.gravity));
    JPH::PhysicsSettings settings = _ps->GetPhysicsSettings();
    settings.mNumVelocitySteps = static_cast<JPH::uint>(cfg.velocity_steps);
    settings.mNumPositionSteps = static_cast<JPH::uint>(cfg.position_steps);
    settings.mPenetrationSlop = static_cast<float>(cfg.penetration_slop);
    settings.mDeterministicSimulation = true;
    _ps->SetPhysicsSettings(settings);
    _ps->SetCombineFriction(pick_combine<true>(cfg.friction));
    _ps->SetCombineRestitution(pick_combine<false>(cfg.restitution));
    _contacts.mode = cfg.contacts;
    _cfg.gravity = cfg.gravity;
    _cfg.collision_steps = cfg.collision_steps;
    _cfg.velocity_steps = cfg.velocity_steps;
    _cfg.position_steps = cfg.position_steps;
    _cfg.penetration_slop = cfg.penetration_slop;
    _cfg.friction = cfg.friction;
    _cfg.restitution = cfg.restitution;
    _cfg.contacts = cfg.contacts;
  }

  ~jolt_backend() override {
    // Vehicles before their bodies, bodies before the system; materials (refcounted) after
    // all of them.
    for (auto &v : _vehicles)
      drop_vehicle(*v.second);
    _vehicles.clear();
    JPH::BodyIDVector ids;
    _ps->GetBodies(ids);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    for (const JPH::BodyID &id : ids) {
      bi.RemoveBody(id);
      bi.DestroyBody(id);
    }
    _ps.reset();
  }

  void add_material(material_id id, const material &m) override {
    if (_mats.size() <= id)
      _mats.resize(static_cast<size_t>(id) + 1);
    _mats[id] = new cvc_material(id, m.friction, m.restitution);
  }

  // Between steps only (the world is driven from one thread), so the combine
  // functions never read a value mid-change.
  void set_material(material_id id, const material &m) override {
    _mats.at(id)->friction = m.friction;
    _mats.at(id)->restitution = m.restitution;
  }

  body_id add_body(const body_desc &d, const engine_shape &shape) override {
    const built_shape s = std::visit(shape_builder{_mats, d.material, d.density}, shape);
    vec3 position = d.position;
    JPH::Quat rotation = to_jolt(d.rotation);
    if (s.heightfield) {
      position = std::get<terrain_data>(shape).origin;
      rotation = heightfield_rotation();
    }
    const JPH::EMotionType motion = d.motion == motion_type::static_ ? JPH::EMotionType::Static
                                    : d.motion == motion_type::kinematic
                                        ? JPH::EMotionType::Kinematic
                                        : JPH::EMotionType::Dynamic;
    const JPH::ObjectLayer layer =
        d.motion == motion_type::static_ ? layers::non_moving : layers::moving;
    JPH::BodyCreationSettings bcs(s.shape, to_engine(position), rotation, motion, layer);
    if (d.motion != motion_type::static_) {
      bcs.mLinearVelocity = to_jolt(d.linear_velocity);
      bcs.mAngularVelocity = to_jolt(d.angular_velocity);
    }
    bcs.mLinearDamping = static_cast<float>(d.linear_damping);
    bcs.mAngularDamping = static_cast<float>(d.angular_damping);
    bcs.mAllowSleeping = d.allow_sleeping;
    bcs.mUserData = d.user_data;
    if (d.motion == motion_type::dynamic && d.mass > 0.0) {
      bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      bcs.mMassPropertiesOverride.mMass = static_cast<float>(d.mass);
    }
    const JPH::EActivation activation = d.motion == motion_type::static_
                                            ? JPH::EActivation::DontActivate
                                            : JPH::EActivation::Activate;
    const JPH::BodyID id = _ps->GetBodyInterface().CreateAndAddBody(bcs, activation);
    if (id.IsInvalid())
      throw std::length_error("the engine is out of bodies (world_config::max_bodies)");
    _added_since_step = true;
    body_id out;
    out.value = id.GetIndexAndSequenceNumber();
    return out;
  }

  double body_mass(body_id id) const override {
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), checked(id));
    if (!lock.Succeeded())
      throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
    const JPH::Body &b = lock.GetBody();
    if (!b.IsDynamic())
      return 0.0;
    const float inverse = b.GetMotionProperties()->GetInverseMass();
    return inverse > 0.0f ? 1.0 / static_cast<double>(inverse) : 0.0;
  }

  // Between steps only, like set_material: the friction combine reads a convex shape's
  // material from the next step on.
  void set_body_settings(body_id id, const body_settings &s, bool new_mass) override {
    const JPH::BodyID jid = alive(id);
    bool moving = false;
    {
      JPH::BodyLockWrite lock(_ps->GetBodyLockInterface(), jid);
      if (!lock.Succeeded())
        throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
      JPH::Body &b = lock.GetBody();
      // Each body has its own shape (add_body builds one per body), so this changes no other.
      if (b.GetShape()->GetType() == JPH::EShapeType::Convex)
        const_cast<JPH::ConvexShape *>(static_cast<const JPH::ConvexShape *>(b.GetShape()))
            ->SetMaterial(_mats.at(s.material).GetPtr());
      if (!b.IsStatic()) {
        JPH::MotionProperties *mp = b.GetMotionProperties();
        mp->SetLinearDamping(static_cast<float>(s.linear_damping));
        mp->SetAngularDamping(static_cast<float>(s.angular_damping));
        b.SetAllowSleeping(s.allow_sleeping);
        if (new_mass && b.IsDynamic())
          mp->ScaleToMass(static_cast<float>(s.mass));
        moving = true;
      }
    }
    if (moving)
      _ps->GetBodyInterface().ActivateBody(jid);
  }

  void set_collision_group(body_id id, std::uint32_t group) override {
    const JPH::BodyID jid = alive(id);
    _ps->GetBodyInterface().SetCollisionGroup(
        jid, group == 0
                 ? JPH::CollisionGroup()
                 : JPH::CollisionGroup(_groups, static_cast<JPH::CollisionGroup::GroupID>(group),
                                       JPH::CollisionGroup::SubGroupID(0)));
  }

  void remove_body(body_id id) override {
    const JPH::BodyID jid = alive(id);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    bi.RemoveBody(jid);
    bi.DestroyBody(jid);
    _posing.erase(id.value);
    _posed.erase(id.value);
  }

  bool contains(body_id id) const override {
    if (!id.valid())
      return false;
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), JPH::BodyID(id.value));
    return lock.Succeeded();
  }

  std::size_t body_count() const override { return _ps->GetNumBodies(); }

  body_state state(body_id id) const override {
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), checked(id));
    if (!lock.Succeeded())
      throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
    const JPH::Body &b = lock.GetBody();
    body_state s;
    s.position = from_engine(b.GetPosition());
    // A height field's body carries the Y-up-to-Z-up turn; in world terms it is
    // unrotated.
    s.rotation = is_heightfield(b) ? quat{} : from_jolt(b.GetRotation());
    s.linear_velocity = from_jolt(b.GetLinearVelocity());
    s.angular_velocity = from_jolt(b.GetAngularVelocity());
    s.active = b.IsActive();
    return s;
  }

  // One pass without per-body locks: the facade calls it under the world's lock, so no
  // step or other call changes a body meanwhile.
  void states(const std::vector<body_id> &ids, std::vector<body_state> &out) const override {
    const JPH::BodyLockInterfaceNoLock &bodies = _ps->GetBodyLockInterfaceNoLock();
    out.clear();
    out.reserve(ids.size());
    for (const body_id id : ids) {
      const JPH::Body *b = bodies.TryGetBody(checked(id));
      if (b == nullptr)
        throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
      body_state s;
      s.position = from_engine(b->GetPosition());
      s.rotation = is_heightfield(*b) ? quat{} : from_jolt(b->GetRotation());
      s.linear_velocity = from_jolt(b->GetLinearVelocity());
      s.angular_velocity = from_jolt(b->GetAngularVelocity());
      s.active = b->IsActive();
      out.push_back(s);
    }
  }

  void set_state(body_id id, const body_state &s) override {
    const JPH::BodyID jid = alive(id);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    const bool hf = [&] {
      JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), jid);
      return is_heightfield(lock.GetBody());
    }();
    const JPH::Quat q = hf ? heightfield_rotation() : to_jolt(s.rotation);
    if (bi.GetMotionType(jid) == JPH::EMotionType::Static) {
      bi.SetPositionAndRotation(jid, to_engine(s.position), q, JPH::EActivation::DontActivate);
    } else {
      bi.SetPositionRotationAndVelocity(jid, to_engine(s.position), q, to_jolt(s.linear_velocity),
                                        to_jolt(s.angular_velocity));
      // Jolt wakes it only for a velocity that is not zero: a sleeping body put at rest in the
      // air (a vehicle set back on its wheels) would hang there.
      bi.ActivateBody(jid);
    }
    // A kinematic body moves on at these velocities, posed no more.
    _posing.erase(id.value);
    _posed.erase(id.value);
  }

  void add_force(body_id id, const vec3 &f) override {
    _ps->GetBodyInterface().AddForce(alive(id), to_jolt(f));
  }

  // Jolt adds (point - com) x force to the body's torque; the point goes to the
  // engine's frame like every other position.
  void add_force_at(body_id id, const vec3 &f, const vec3 &p) override {
    _ps->GetBodyInterface().AddForce(alive(id), to_jolt(f), to_engine(p));
  }

  void add_torque(body_id id, const vec3 &t) override {
    _ps->GetBodyInterface().AddTorque(alive(id), to_jolt(t));
  }

  void add_impulse(body_id id, const vec3 &j) override {
    _ps->GetBodyInterface().AddImpulse(alive(id), to_jolt(j));
  }

  void add_angular_impulse(body_id id, const vec3 &l) override {
    _ps->GetBodyInterface().AddAngularImpulse(alive(id), to_jolt(l));
  }

  void set_meets(body_id id, bool moving, bool statics) override {
    const JPH::ObjectLayer l = moving ? (statics ? layers::moving : layers::meets_moving_only)
                                      : (statics ? layers::meets_static : layers::meets_none);
    _ps->GetBodyInterface().SetObjectLayer(alive(id), l);
  }

  void static_faces(const vec3 &lo, const vec3 &hi, std::size_t max,
                    std::vector<static_face> &out) const override {
    const JPH::AABox box(JPH::Vec3(to_engine(lo)), JPH::Vec3(to_engine(hi)));
    JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> found;
    const JPH::SpecifiedBroadPhaseLayerFilter statics{JPH::BroadPhaseLayer{layers::non_moving}};
    const JPH::SpecifiedObjectLayerFilter static_layer{layers::non_moving};
    _ps->GetBroadPhaseQuery().CollideAABox(box, found, statics, static_layer);
    std::vector<JPH::BodyID> ids(found.mHits.begin(), found.mHits.end());
    std::sort(ids.begin(), ids.end()); // id order, whatever order the broad phase found them in
    constexpr int batch = JPH::Shape::cGetTrianglesMinTrianglesRequested;
    JPH::Float3 corners[3 * batch];
    const JPH::PhysicsMaterial *mats[batch];
    for (const JPH::BodyID &jid : ids) {
      if (out.size() >= max)
        return;
      JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), jid);
      if (!lock.Succeeded() || !lock.GetBody().IsStatic())
        continue;
      const JPH::Body &b = lock.GetBody();
      const JPH::Shape *shape = b.GetShape();
      static_face f;
      f.body.value = jid.GetIndexAndSequenceNumber();
      const JPH::EShapeSubType sub = shape->GetSubType();
      if (sub == JPH::EShapeSubType::Box || sub == JPH::EShapeSubType::Sphere) {
        f.material = material_of(b, JPH::SubShapeID());
        f.centre = from_engine(b.GetCenterOfMassPosition());
        if (sub == JPH::EShapeSubType::Box) {
          f.type = static_face::kind::box;
          f.rotation = from_jolt(b.GetRotation());
          f.half_extents = from_jolt(static_cast<const JPH::BoxShape *>(shape)->GetHalfExtent());
        } else {
          f.type = static_face::kind::sphere;
          f.radius = static_cast<const JPH::SphereShape *>(shape)->GetRadius();
        }
        out.push_back(f);
        continue;
      }
      // Anything else as its triangles in the box (engine space, as the box is).
      JPH::Shape::GetTrianglesContext ctx;
      shape->GetTrianglesStart(ctx, box, JPH::Vec3(b.GetCenterOfMassPosition()), b.GetRotation(),
                               JPH::Vec3::sReplicate(1.0f));
      f.type = static_face::kind::triangle;
      for (;;) {
        const int n = shape->GetTrianglesNext(ctx, batch, corners, mats);
        if (n <= 0)
          break;
        for (int i = 0; i < n; ++i) {
          if (out.size() >= max)
            return;
          const auto at = [&](int k) {
            const JPH::Float3 &p = corners[3 * i + k];
            return from_engine(JPH::RVec3(p.x, p.y, p.z));
          };
          f.a = at(0);
          f.b = at(1);
          f.c = at(2);
          const cvc_material *m = as_cvc(mats[i]);
          f.material = m ? m->id : material_id(0);
          out.push_back(f);
        }
      }
    }
  }

  bool outside_view(body_id id, outside_body &o, vec3 &lo, vec3 &hi) const override {
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), checked(id));
    if (!lock.Succeeded())
      throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
    const JPH::Body &b = lock.GetBody();
    if (b.IsStatic())
      return false;
    const JPH::AABox wb = b.GetWorldSpaceBounds();
    lo = from_engine(JPH::RVec3(wb.mMin));
    hi = from_engine(JPH::RVec3(wb.mMax));
    o.state.position = from_engine(b.GetPosition());
    o.state.rotation = from_jolt(b.GetRotation());
    o.state.linear_velocity = from_jolt(b.GetLinearVelocity());
    o.state.angular_velocity = from_jolt(b.GetAngularVelocity());
    o.state.active = b.IsActive();
    o.com = from_engine(b.GetCenterOfMassPosition());
    o.rotation = o.state.rotation;
    const JPH::Shape *shape = b.GetShape();
    if (shape->GetSubType() == JPH::EShapeSubType::Sphere) {
      o.sphere = true;
      o.radius = static_cast<const JPH::SphereShape *>(shape)->GetRadius();
      o.centre = o.com;
    } else { // its bounding box about its centre of mass, in its own axes
      const JPH::AABox local = shape->GetLocalBounds();
      o.half_extents = from_jolt(local.GetExtent());
      o.centre = o.com + from_jolt(b.GetRotation() * local.GetCenter());
    }
    if (b.IsDynamic()) {
      const JPH::MotionProperties *mp = b.GetMotionProperties();
      const float im = mp->GetInverseMass();
      o.mass = im > 0.0f ? 1.0 / static_cast<double>(im) : 0.0;
      const JPH::Vec3 ii = mp->GetInverseInertiaDiagonal();
      const auto moment = [](float inv) {
        return inv > 0.0f ? 1.0 / static_cast<double>(inv) : 0.0;
      };
      o.inertia = {moment(ii.GetX()), moment(ii.GetY()), moment(ii.GetZ())};
      o.inertia_rotation = from_jolt(b.GetRotation() * mp->GetInertiaRotation());
    }
    return true;
  }

  bool shape_interior(body_id id, const std::vector<vec3> &points,
                      std::vector<std::uint8_t> &inside, double &volume,
                      vec3 &center_of_mass) const override {
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), checked(id));
    if (!lock.Succeeded())
      throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
    const JPH::Shape *shape = lock.GetBody().GetShape();
    // Body-local coordinates are about the body's origin; CollidePoint wants them
    // about the shape's centre of mass.
    const JPH::Vec3 com = shape->GetCenterOfMass();
    center_of_mass = from_jolt(com);
    volume = shape->GetVolume();
    inside.assign(points.size(), 0);
    for (size_t i = 0; i < points.size(); ++i) {
      JPH::AnyHitCollisionCollector<JPH::CollidePointCollector> hit;
      shape->CollidePoint(to_jolt(points[i]) - com, JPH::SubShapeIDCreator(), hit);
      inside[i] = hit.HadHit() ? 1 : 0;
    }
    return true;
  }

  void add_field_load(body_id id, const vec3 &f, const vec3 &t) override {
    _ps->GetBodyInterface().AddForceAndTorque(alive(id), to_jolt(f), to_jolt(t),
                                              JPH::EActivation::DontActivate);
  }

  void wake(body_id id) override {
    const JPH::BodyID jid = alive(id);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    if (bi.GetMotionType(jid) == JPH::EMotionType::Dynamic)
      bi.ActivateBody(jid);
  }

  void move_kinematic(body_id id, const vec3 &p, const quat &q) override {
    const JPH::BodyID jid = alive(id);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    if (bi.GetMotionType(jid) != JPH::EMotionType::Kinematic)
      throw std::invalid_argument("move_kinematic: the body is not kinematic");
    bi.MoveKinematic(jid, to_engine(p), to_jolt(q), static_cast<float>(_cfg.fixed_dt));
    _posing.insert(id.value);
  }

  void step(std::vector<contact_event> &out, step_report &report) override {
    if (_added_since_step) {
      _ps->OptimizeBroadPhase();
      _added_since_step = false;
    }
    // MoveKinematic only sets a body's velocities, and Jolt keeps them: a body the last step
    // moved to its pose, given none since, would drift on along them. It holds still there.
    {
      JPH::BodyInterface &bi = _ps->GetBodyInterface();
      for (const std::uint32_t v : _posed)
        if (_posing.count(v) == 0)
          bi.SetLinearAndAngularVelocity(JPH::BodyID(v), JPH::Vec3::sZero(), JPH::Vec3::sZero());
      _posed.swap(_posing);
      _posing.clear();
    }
    _contacts.begin(_origin);
    for (auto &entry : _vehicles) {
      energy_tally &t = entry.second->tally;
      t.gravity[0] = _cfg.gravity.x;
      t.gravity[1] = _cfg.gravity.y;
      t.gravity[2] = _cfg.gravity.z;
      t.origin[0] = _origin.x;
      t.origin[1] = _origin.y;
      t.origin[2] = _origin.z;
    }
    const JPH::EPhysicsUpdateError err = _ps->Update(
        static_cast<float>(_cfg.fixed_dt), _cfg.collision_steps, _temp.get(), _jobs.get());
    report.saturated = err != JPH::EPhysicsUpdateError::None || _contacts.overflow;
    report.active_bodies = _ps->GetNumActiveBodies(JPH::EBodyType::RigidBody);
    out.insert(out.end(), _contacts.events.begin(), _contacts.events.end());
    // A removed contact names its sub-shapes; look their materials up now that
    // the step is over and the bodies can be locked (a removed body reads as 0).
    for (const JPH::SubShapeIDPair &p : _contacts.removed) {
      contact_event e;
      e.type = contact_event::kind::removed;
      e.body_a.value = p.GetBody1ID().GetIndexAndSequenceNumber();
      e.body_b.value = p.GetBody2ID().GetIndexAndSequenceNumber();
      e.sub_shape_a = p.GetSubShapeID1().GetValue();
      e.sub_shape_b = p.GetSubShapeID2().GetValue();
      e.material_a = material_or_zero(p.GetBody1ID(), p.GetSubShapeID1());
      e.material_b = material_or_zero(p.GetBody2ID(), p.GetSubShapeID2());
      if (e.body_b < e.body_a) {
        std::swap(e.body_a, e.body_b);
        std::swap(e.sub_shape_a, e.sub_shape_b);
        std::swap(e.material_a, e.material_b);
      }
      out.push_back(e);
    }
  }

  std::optional<ray_hit> raycast(const vec3 &from, const vec3 &to) const override {
    const JPH::RRayCast ray(to_engine(from), to_jolt(to - from));
    JPH::RayCastResult hit;
    if (!_ps->GetNarrowPhaseQuery().CastRay(ray, hit))
      return std::nullopt;
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), hit.mBodyID);
    if (!lock.Succeeded())
      return std::nullopt;
    const JPH::Body &b = lock.GetBody();
    const JPH::RVec3 p = ray.GetPointOnRay(hit.mFraction);
    ray_hit h;
    h.body.value = hit.mBodyID.GetIndexAndSequenceNumber();
    h.fraction = hit.mFraction;
    h.point = from_engine(p);
    h.normal = from_jolt(b.GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, p));
    h.material = material_of(b, hit.mSubShapeID2);
    h.sub_shape = hit.mSubShapeID2.GetValue();
    return h;
  }

  // --- vehicles ---------------------------------------------------------------------

  void set_medium_probe(medium_probe probe) override { _probe = std::move(probe); }
  void set_medium_reach(double reach) override { _medium_reach = reach; }

  bool add_vehicle(const vehicle_setup &s, body_id &chassis, std::uint32_t &handle) override {
    const vehicle_desc &d = *s.desc;
    // The chassis: a box about the body origin, its mass at center_of_mass.
    const JPH::Vec3 half = to_jolt(d.half_extents);
    const float radius = std::min(JPH::cDefaultConvexRadius, 0.5f * half.ReduceMin());
    // Settings are reference counted: the box must live on the heap.
    JPH::Ref<JPH::BoxShapeSettings> box =
        new JPH::BoxShapeSettings(half, radius, _mats.at(0).GetPtr());
    JPH::OffsetCenterOfMassShapeSettings shifted(to_jolt(d.center_of_mass), box);
    const JPH::ShapeSettings::ShapeResult shape = shifted.Create();
    if (shape.HasError())
      throw std::invalid_argument(jolt_error(shape, "vehicle chassis"));
    // A cabin (vehicle_desc::cabin_half_extents) joins the box in a compound, its centre of mass
    // moved back to center_of_mass, with the box's mass properties at the vehicle's mass (as
    // CalculateInertia gives the box alone): it changes what the chassis collides with, not how
    // the vehicle handles.
    JPH::RefConst<JPH::Shape> chassis_shape = shape.Get();
    const vec3 &cab = d.cabin_half_extents, &under = d.underbody_half_extents;
    const bool has_cabin = cab.x > 0.0 && cab.y > 0.0 && cab.z > 0.0;
    const bool has_under = under.x > 0.0 && under.y > 0.0 && under.z > 0.0;
    const bool cabin = has_cabin || has_under; // an outline beyond the box: a compound
    JPH::MassProperties mass;
    if (cabin) {
      mass = shape.Get()->GetMassProperties();
      mass.ScaleToMass(static_cast<float>(d.mass));
      mass.mInertia(3, 3) = 1.0f;
      const JPH::Vec3 ch = to_jolt(cab);
      JPH::Ref<JPH::StaticCompoundShapeSettings> outline = new JPH::StaticCompoundShapeSettings;
      outline->AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), box);
      if (has_cabin)
        outline->AddShape(to_jolt(d.cabin_center), JPH::Quat::sIdentity(),
                          new JPH::BoxShapeSettings(
                              ch, std::min(JPH::cDefaultConvexRadius, 0.5f * ch.ReduceMin()),
                              _mats.at(0).GetPtr()));
      if (has_under) { // the underbody (vehicle_desc::underbody_half_extents), as the cabin
        const JPH::Vec3 uh = to_jolt(under);
        outline->AddShape(to_jolt(d.underbody_center), JPH::Quat::sIdentity(),
                          new JPH::BoxShapeSettings(
                              uh, std::min(JPH::cDefaultConvexRadius, 0.5f * uh.ReduceMin()),
                              _mats.at(0).GetPtr()));
      }
      const JPH::ShapeSettings::ShapeResult compound = outline->Create();
      if (compound.HasError())
        throw std::invalid_argument(jolt_error(compound, "vehicle chassis and cabin"));
      JPH::OffsetCenterOfMassShapeSettings moved(
          to_jolt(d.center_of_mass) - compound.Get()->GetCenterOfMass(), compound.Get());
      const JPH::ShapeSettings::ShapeResult whole = moved.Create();
      if (whole.HasError())
        throw std::invalid_argument(jolt_error(whole, "vehicle chassis and cabin"));
      chassis_shape = whole.Get();
    }
    JPH::BodyCreationSettings bcs(chassis_shape, to_engine(s.position), to_jolt(s.rotation),
                                  JPH::EMotionType::Dynamic, layers::moving);
    if (cabin) {
      bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
      bcs.mMassPropertiesOverride = mass;
    } else {
      bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      bcs.mMassPropertiesOverride.mMass = static_cast<float>(d.mass);
    }
    bcs.mLinearDamping = 0.0f; // its resistance is the vehicle model's
    bcs.mAngularDamping = 0.05f;
    // Swept against what it meets, so two vehicles closing fast stop on each other's outlines
    // rather than a step carrying one deep into (or through) the other.
    bcs.mMotionQuality = JPH::EMotionQuality::LinearCast;
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    const JPH::BodyID id = bi.CreateAndAddBody(bcs, JPH::EActivation::Activate);
    if (id.IsInvalid())
      throw std::length_error("the engine is out of bodies (world_config::max_bodies)");
    _added_since_step = true;

    auto v = std::make_unique<jolt_vehicle>();
    v->body = id;
    const size_t n = 2 * d.axles.size();
    v->media.resize(n);
    v->loads.assign(n, 0.0);
    v->friction.assign(n, 0.0);
    v->steer.assign(n, 0.0f);
    v->grip.assign(n, 1.0f);
    v->idle_rpm = static_cast<float>(d.engine_min_rpm);

    JPH::VehicleConstraintSettings vs;
    vs.mUp = JPH::Vec3(0, 0, 1);
    vs.mForward = JPH::Vec3(1, 0, 0);
    vs.mMaxPitchRollAngle = JPH::JPH_PI;
    int driven = 0;
    for (const axle_desc &a : d.axles)
      driven += a.driven ? 1 : 0;
    auto controller = new ackermann_settings;
    // The driveline's losses are the engine torque it does not deliver: Jolt gets the
    // delivered share, and the ledger counts the rest.
    controller->mEngine.mMaxTorque =
        static_cast<float>(d.engine_max_torque * d.driveline_efficiency);
    controller->mEngine.mMinRPM = static_cast<float>(d.engine_min_rpm);
    controller->mEngine.mMaxRPM = static_cast<float>(d.engine_max_rpm);
    controller->mEngine.mInertia = static_cast<float>(d.engine_inertia);
    if (!d.torque_curve.empty()) {
      controller->mEngine.mNormalizedTorque.Clear();
      for (const auto &p : d.torque_curve)
        controller->mEngine.mNormalizedTorque.AddPoint(
            static_cast<float>(p.first / d.engine_max_rpm), static_cast<float>(p.second));
    }
    // Closed-throttle friction is Jolt's engine damping, which set_vehicle_inputs sets.
    controller->mEngine.mAngularDamping = 0.0f;
    controller->mTransmission.mClutchStrength = static_cast<float>(d.clutch_strength);
    controller->mTransmission.mMode = JPH::ETransmissionMode::Auto;
    controller->mTransmission.mGearRatios.clear();
    for (const double g : d.gear_ratios)
      controller->mTransmission.mGearRatios.push_back(static_cast<float>(g));
    controller->mTransmission.mReverseGearRatios = {static_cast<float>(d.reverse_ratio)};
    controller->mTransmission.mShiftUpRPM = static_cast<float>(d.shift_up_rpm);
    controller->mTransmission.mShiftDownRPM = static_cast<float>(d.shift_down_rpm);
    controller->mDifferentials.clear();
    for (size_t ai = 0; ai < d.axles.size(); ++ai) {
      const axle_desc &a = d.axles[ai];
      for (int side = 0; side < 2; ++side) {
        auto w = new JPH::WheelSettingsWV;
        w->mPosition = JPH::Vec3(static_cast<float>(a.x),
                                 static_cast<float>(side == 0 ? a.half_track : -a.half_track),
                                 static_cast<float>(a.z));
        w->mSuspensionDirection = JPH::Vec3(0, 0, -1);
        w->mSteeringAxis = JPH::Vec3(0, 0, 1);
        w->mWheelUp = JPH::Vec3(0, 0, 1);
        w->mWheelForward = JPH::Vec3(1, 0, 0);
        w->mSuspensionMinLength = static_cast<float>(a.suspension_min);
        w->mSuspensionMaxLength = static_cast<float>(a.suspension_max);
        w->mSuspensionSpring.mFrequency = static_cast<float>(a.suspension_frequency);
        w->mSuspensionSpring.mDamping = static_cast<float>(a.suspension_damping);
        w->mRadius = static_cast<float>(a.wheel_radius);
        w->mWidth = static_cast<float>(a.wheel_width);
        w->mInertia = static_cast<float>(a.wheel_inertia);
        w->mAngularDamping = static_cast<float>(a.wheel_angular_damping);
        w->mMaxSteerAngle = 0.5f * JPH::JPH_PI; // the facade sets each wheel's angle
        w->mMaxBrakeTorque = static_cast<float>(a.max_brake_torque);
        w->mMaxHandBrakeTorque = static_cast<float>(a.max_hand_brake_torque);
        // Peak 1.0 at the peak slip, tire_sliding at full slide: times the ground's mu.
        w->mLongitudinalFriction.Clear();
        w->mLongitudinalFriction.AddPoint(0.0f, 0.0f);
        w->mLongitudinalFriction.AddPoint(static_cast<float>(d.tire_peak_slip), 1.0f);
        w->mLongitudinalFriction.AddPoint(1.0f, static_cast<float>(d.tire_sliding));
        w->mLateralFriction.Clear();
        w->mLateralFriction.AddPoint(0.0f, 0.0f);
        w->mLateralFriction.AddPoint(
            static_cast<float>(JPH::RadiansToDegrees(static_cast<float>(d.tire_peak_slip_angle))),
            1.0f);
        w->mLateralFriction.AddPoint(90.0f, static_cast<float>(d.tire_sliding));
        vs.mWheels.push_back(w);
        v->wheel_settings.push_back(w);
        v->width.push_back(a.wheel_width);
        v->diameter.push_back(2.0 * a.wheel_radius);
      }
      v->bar_of_axle.push_back(
          a.anti_roll_stiffness > 0.0 ? static_cast<int>(vs.mAntiRollBars.size()) : -1);
      if (a.anti_roll_stiffness > 0.0) {
        JPH::VehicleAntiRollBar bar;
        bar.mLeftWheel = static_cast<int>(2 * ai);
        bar.mRightWheel = static_cast<int>(2 * ai + 1);
        bar.mStiffness = static_cast<float>(a.anti_roll_stiffness);
        vs.mAntiRollBars.push_back(bar);
      }
      if (a.driven) {
        JPH::VehicleDifferentialSettings diff;
        diff.mLeftWheel = static_cast<int>(2 * ai);
        diff.mRightWheel = static_cast<int>(2 * ai + 1);
        diff.mDifferentialRatio = static_cast<float>(d.differential_ratio);
        diff.mEngineTorqueRatio = 1.0f / static_cast<float>(driven);
        controller->mDifferentials.push_back(diff);
      }
    }
    vs.mController = controller;

    {
      JPH::BodyLockWrite lock(_ps->GetBodyLockInterface(), id);
      v->constraint = new JPH::VehicleConstraint(lock.GetBody(), vs);
    }
    auto *ctl = static_cast<ackermann_controller *>(v->constraint->GetController());
    ctl->steer = &v->steer;
    ctl->driveline_efficiency = d.driveline_efficiency;
    ctl->engine_friction = d.engine_friction_curve;
    ctl->accessory_power = d.energy.accessory_power;
    v->clutch_strength = static_cast<float>(d.clutch_strength);
    v->converter_k = static_cast<float>(d.converter_k);
    v->converter_stall = static_cast<float>(d.converter_stall);
    v->converter_coupling = static_cast<float>(d.converter_coupling);
    for (const double g : d.gear_ratios)
      v->gears.push_back(static_cast<float>(g));
    v->reverse_gear = static_cast<float>(d.reverse_ratio);
    v->shift_up = {
        static_cast<float>(d.shift_up_rpm_light > 0.0 ? d.shift_up_rpm_light : d.shift_up_rpm),
        static_cast<float>(d.shift_up_rpm)};
    v->shift_down = {static_cast<float>(d.shift_down_rpm_light > 0.0 ? d.shift_down_rpm_light
                                                                     : d.shift_down_rpm),
                     static_cast<float>(d.shift_down_rpm)};
    for (const axle_desc &a : d.axles)
      ctl->anti_roll.push_back(std::max(0.0, a.anti_roll_stiffness));
    if (d.energy_ledger) {
      v->tally.resize(n);
      v->ledger = true;
      ctl->tally = &v->tally;
    }
    v->constraint->SetVehicleCollisionTester(
        new medium_tester(layers::moving, &_probe, &_medium_reach, &_origin, v.get()));
    jolt_vehicle *vp = v.get();
    v->constraint->SetCombineFriction([vp](JPH::uint wheel, float &lon, float &lat,
                                           const JPH::Body &ground, const JPH::SubShapeID &sub) {
      // The ground's mu (its cell's or face's material), or a medium's own traction.
      float mu = ground.GetFriction();
      if (const cvc_material *m = as_cvc(ground.GetShape()->GetMaterial(sub)))
        mu = m->friction;
      const wheel_medium_state &ms = vp->media[wheel];
      if (ms.active && ms.traction > 0.0)
        mu = static_cast<float>(ms.traction);
      mu *= vp->grip[wheel]; // in water (vehicle.h's wading); 1 otherwise
      vp->friction[wheel] = mu;
      lon *= mu;
      lat *= mu;
    });
    _ps->AddConstraint(v->constraint);
    _ps->AddStepListener(v->constraint);
    handle = _next_vehicle++;
    chassis.value = id.GetIndexAndSequenceNumber();
    _vehicles.emplace(handle, std::move(v));
    return true;
  }

  void tune_vehicle(std::uint32_t handle, const vehicle_desc &d) override {
    jolt_vehicle &v = *_vehicles.at(handle);
    auto *ctl = static_cast<ackermann_controller *>(v.constraint->GetController());
    JPH::VehicleEngine &engine = ctl->GetEngine();
    engine.mMaxTorque = static_cast<float>(d.engine_max_torque * d.driveline_efficiency);
    ctl->driveline_efficiency = d.driveline_efficiency;
    ctl->engine_friction = d.engine_friction_curve;
    v.clutch_strength = static_cast<float>(d.clutch_strength);
    v.converter_k = static_cast<float>(d.converter_k);
    v.converter_stall = static_cast<float>(d.converter_stall);
    v.converter_coupling = static_cast<float>(d.converter_coupling);
    v.shift_up = {
        static_cast<float>(d.shift_up_rpm_light > 0.0 ? d.shift_up_rpm_light : d.shift_up_rpm),
        static_cast<float>(d.shift_up_rpm)};
    v.shift_down = {static_cast<float>(d.shift_down_rpm_light > 0.0 ? d.shift_down_rpm_light
                                                                    : d.shift_down_rpm),
                    static_cast<float>(d.shift_down_rpm)};
    ctl->GetTransmission().mClutchStrength = static_cast<float>(d.clutch_strength);
    v.idle_rpm = static_cast<float>(d.engine_min_rpm);
    engine.mMinRPM = v.engine_off ? 0.0f : v.idle_rpm; // a flooded engine stays stopped
    engine.mMaxRPM = static_cast<float>(d.engine_max_rpm);
    JPH::VehicleTransmission &gearbox = ctl->GetTransmission();
    gearbox.mShiftUpRPM = static_cast<float>(d.shift_up_rpm);
    gearbox.mShiftDownRPM = static_cast<float>(d.shift_down_rpm);
    JPH::VehicleAntiRollBars &bars = v.constraint->GetAntiRollBars();
    for (size_t ai = 0; ai < d.axles.size() && 2 * ai + 1 < v.wheel_settings.size(); ++ai) {
      const axle_desc &a = d.axles[ai];
      for (size_t w = 2 * ai; w < 2 * ai + 2; ++w) {
        JPH::WheelSettingsWV &ws = *v.wheel_settings[w];
        ws.mMaxBrakeTorque = static_cast<float>(a.max_brake_torque);
        ws.mMaxHandBrakeTorque = static_cast<float>(a.max_hand_brake_torque);
        ws.mSuspensionSpring.mFrequency = static_cast<float>(a.suspension_frequency);
        ws.mSuspensionSpring.mDamping = static_cast<float>(a.suspension_damping);
      }
      if (ai < v.bar_of_axle.size() && v.bar_of_axle[ai] >= 0)
        bars[static_cast<size_t>(v.bar_of_axle[ai])].mStiffness =
            static_cast<float>(a.anti_roll_stiffness);
    }
    for (size_t ai = 0; ai < d.axles.size() && ai < ctl->anti_roll.size(); ++ai)
      ctl->anti_roll[ai] = std::max(0.0, d.axles[ai].anti_roll_stiffness);
    // A sleeping vehicle wakes to its new settings.
    _ps->GetBodyInterface().ActivateBody(v.body);
  }

  void remove_vehicle(std::uint32_t handle) override {
    auto it = _vehicles.find(handle);
    if (it == _vehicles.end())
      throw std::invalid_argument("unknown vehicle");
    drop_vehicle(*it->second);
    _vehicles.erase(it);
  }

  void set_vehicle_inputs(std::uint32_t handle, const std::vector<double> &steer,
                          const std::vector<double> &load, double forward, double brake,
                          double hand_brake, bool neutral) override {
    jolt_vehicle &v = *_vehicles.at(handle);
    bool turned = false;
    for (size_t i = 0; i < v.steer.size() && i < steer.size(); ++i) {
      const float a = static_cast<float>(steer[i]);
      turned = turned || a != v.steer[i];
      v.steer[i] = a;
    }
    for (size_t i = 0; i < v.loads.size() && i < load.size(); ++i)
      v.loads[i] = load[i];
    auto *ctl = static_cast<ackermann_controller *>(v.constraint->GetController());
    // Any change of input wakes a sleeping vehicle: a released brake on a grade must roll.
    const bool changed = turned || neutral != v.neutral ||
                         static_cast<float>(forward) != ctl->GetForwardInput() ||
                         static_cast<float>(brake) != ctl->GetBrakeInput() ||
                         static_cast<float>(hand_brake) != ctl->GetHandBrakeInput();
    ctl->SetDriverInput(static_cast<float>(forward), 0.0f, static_cast<float>(brake),
                        static_cast<float>(hand_brake));
    // The torque curve is net: the engine's friction shows only with the throttle shut, as
    // Jolt's damping w *= 1 - c dt, with c = friction / (I w) at the speed now.
    {
      JPH::VehicleEngine &engine = ctl->GetEngine();
      const float rpm = std::max(engine.GetCurrentRPM(), std::max(engine.mMinRPM, 1.0f));
      const float w = rpm / JPH::VehicleEngine::cAngularVelocityToRPM;
      engine.mAngularDamping =
          forward != 0.0
              ? 0.0f
              : static_cast<float>(ctl->friction_torque(rpm) / (double(engine.mInertia) * w));
    }
    // The torque converter (vehicle_desc::converter_k > 0). With the engine at w_e and the
    // gearbox input at w_t (the wheels through the gearing), the speed ratio is w_t / w_e:
    //  - below the coupling point it multiplies the engine's torque, from converter_stall at
    //    stall to 1 at the coupling point. Scaling the gear ratios by that torque ratio does it
    //    without making energy: Jolt's clutch then slips against TR x w_t, and its loss is
    //    T (w_e - TR w_t), which a converter's efficiency TR x SR <= 1 keeps >= 0;
    //  - it carries at most (rpm / K)^2: the clutch's linear coupling, at the slip it has now,
    //    is cut to that, so an idling engine creeps the vehicle as a converter does rather than
    //    with Jolt's idle clamp behind the whole clutch.
    // slip_rpm is how far the slip lifts the engine above the gearbox input, for the shifts.
    float slip_rpm = 0.0f;
    if (v.converter_k > 0.0f) {
      JPH::VehicleTransmission &tr = ctl->GetTransmission();
      const JPH::VehicleEngine &engine = ctl->GetEngine();
      const int gear = tr.GetCurrentGear();
      const float base = gear > 0 && gear <= static_cast<int>(v.gears.size())
                             ? v.gears[static_cast<std::size_t>(gear - 1)]
                             : (gear < 0 ? v.reverse_gear : 0.0f);
      float strength = v.clutch_strength, torque_ratio = 1.0f;
      if (base != 0.0f) {
        float out = 0.0f, share = 0.0f;
        for (const JPH::VehicleDifferentialSettings &d : ctl->GetDifferentials()) {
          float w = 0.0f;
          int k = 0;
          for (const int idx : {d.mLeftWheel, d.mRightWheel})
            if (idx >= 0) {
              w += v.constraint->GetWheel(static_cast<JPH::uint>(idx))->GetAngularVelocity();
              ++k;
            }
          if (k > 0) {
            out += d.mEngineTorqueRatio * d.mDifferentialRatio * w / static_cast<float>(k);
            share += d.mEngineTorqueRatio;
          }
        }
        if (share > 0.0f) {
          const float w_t = base * out / share, w_e = engine.GetAngularVelocity();
          const float sr = w_e > 0.0f ? std::min(std::max(w_t / w_e, 0.0f), 1.0f) : 1.0f;
          if (sr < v.converter_coupling)
            torque_ratio =
                v.converter_stall - (v.converter_stall - 1.0f) * sr / v.converter_coupling;
          slip_rpm = std::max(0.0f, engine.GetCurrentRPM() -
                                        std::fabs(w_t) * JPH::VehicleEngine::cAngularVelocityToRPM);
          const float slip = std::fabs(w_e - torque_ratio * w_t);
          const float r = engine.GetCurrentRPM() / v.converter_k;
          if (slip * strength > r * r)
            strength = r * r / slip;
        }
      }
      for (std::size_t g = 0; g < v.gears.size() && g < tr.mGearRatios.size(); ++g)
        tr.mGearRatios[g] = v.gears[g] * torque_ratio;
      if (!tr.mReverseGearRatios.empty())
        tr.mReverseGearRatios[0] = v.reverse_gear * torque_ratio;
      tr.mClutchStrength = strength;
    }
    // The automatic shifts early when driven gently, late at full throttle, on its output's
    // speed as a real one does: Jolt shifts on the engine's, which a slipping converter lifts,
    // so the converter's slip is added to the shift points.
    {
      const float th = std::min(1.0f, std::fabs(static_cast<float>(forward)));
      JPH::VehicleTransmission &gears = ctl->GetTransmission();
      gears.mShiftUpRPM = v.shift_up.first + (v.shift_up.second - v.shift_up.first) * th + slip_rpm;
      gears.mShiftDownRPM =
          v.shift_down.first + (v.shift_down.second - v.shift_down.first) * th + slip_rpm;
    }
    JPH::VehicleTransmission &tr = ctl->GetTransmission();
    if (neutral) {
      tr.mMode = JPH::ETransmissionMode::Manual;
      tr.Set(0, 0.0f);
    } else if (v.neutral) {
      tr.mMode = JPH::ETransmissionMode::Auto;
    }
    v.neutral = neutral;
    if (forward != 0.0 || changed)
      _ps->GetBodyInterface().ActivateBody(v.body);
  }

  void set_vehicle_wading(std::uint32_t handle, const std::vector<double> &grip,
                          bool engine_off) override {
    jolt_vehicle &v = *_vehicles.at(handle);
    for (size_t i = 0; i < v.grip.size(); ++i)
      v.grip[i] = i < grip.size() ? static_cast<float>(grip[i]) : 1.0f;
    // A flooded engine: no idle speed to hold, so its friction runs it down to a stop (the
    // facade gives it no throttle and the transmission in neutral), and it burns no fuel.
    auto *ctl = static_cast<ackermann_controller *>(v.constraint->GetController());
    v.engine_off = engine_off;
    ctl->engine_off = engine_off;
    ctl->GetEngine().mMinRPM = engine_off ? 0.0f : v.idle_rpm;
  }

  void set_vehicle_loads(std::uint32_t handle, const vehicle_loads &l) override {
    energy_tally &t = _vehicles.at(handle)->tally;
    for (int k = 0; k < 4; ++k) {
      t.loads[k][0] = l.force[k].x;
      t.loads[k][1] = l.force[k].y;
      t.loads[k][2] = l.force[k].z;
      t.loads[k][3] = l.torque[k].x;
      t.loads[k][4] = l.torque[k].y;
      t.loads[k][5] = l.torque[k].z;
    }
  }

  // The ledger's last sample, field by field (no padding in the bytes).
  void save_vehicle(std::uint32_t handle, std::string &out) const override {
    const energy_tally &t = _vehicles.at(handle)->tally;
    const auto put = [&out](double x) { out.append(reinterpret_cast<const char *>(&x), sizeof x); };
    put(t.sampled ? 1.0 : 0.0);
    put(t.h);
    put(t.kinetic);
    put(t.potential);
    put(t.spring);
    put(t.rot_kinetic);
    for (int k = 0; k < 3; ++k) {
      put(t.v[k]);
      put(t.w[k]);
    }
    for (int k = 0; k < 4; ++k)
      for (int j = 0; j < 6; ++j)
        put(t.interval_loads[k][j]);
    put(static_cast<double>(t.compression.size()));
    for (std::size_t i = 0; i < t.compression.size(); ++i) {
      put(t.compression[i]);
      put(t.damping[i]);
    }
  }

  void restore_vehicle(std::uint32_t handle, const std::string &in, std::size_t &pos) override {
    energy_tally &t = _vehicles.at(handle)->tally;
    const auto get = [&in, &pos]() {
      double x = 0.0;
      if (pos + sizeof x > in.size())
        throw std::invalid_argument("the vehicle state is truncated");
      std::memcpy(&x, in.data() + pos, sizeof x);
      pos += sizeof x;
      return x;
    };
    t.sampled = get() != 0.0;
    t.h = get();
    t.kinetic = get();
    t.potential = get();
    t.spring = get();
    t.rot_kinetic = get();
    for (int k = 0; k < 3; ++k) {
      t.v[k] = get();
      t.w[k] = get();
    }
    for (int k = 0; k < 4; ++k)
      for (int j = 0; j < 6; ++j)
        t.interval_loads[k][j] = get();
    const double n = get();
    if (n != static_cast<double>(t.compression.size()))
      throw std::invalid_argument("the vehicle state has a different number of wheels");
    for (std::size_t i = 0; i < t.compression.size(); ++i) {
      t.compression[i] = get();
      t.damping[i] = get();
    }
    t.clear_sums();
  }

  void read_vehicle(std::uint32_t handle, vehicle_readback &out) const override {
    jolt_vehicle &v = *_vehicles.at(handle);
    // The ledger's sums over the step, which it starts again from zero.
    {
      energy_tally &t = v.tally;
      vehicle_readback::energy_step &e = out.energy;
      e.measured = v.ledger;
      e.sampled = t.sampled;
      e.engine = t.engine;
      e.idle = t.idle;
      e.supplied = t.supplied;
      e.drivetrain = t.drivetrain;
      e.split = t.split;
      e.split_braked = t.split_braked;
      e.indicated = t.indicated;
      e.brake = t.brake;
      e.tire = t.tire;
      for (int k = 0; k < 4; ++k)
        e.work[k] = t.work[k];
      e.suspension = t.suspension;
      e.chassis_damping = t.chassis_damping;
      e.stored = t.stored;
      e.distance = t.distance;
      e.kinetic = t.kinetic;
      e.potential = t.potential;
      e.spring = t.spring;
      t.clear_sums();
    }
    const auto *ctl = static_cast<const ackermann_controller *>(v.constraint->GetController());
    out.gear = ctl->GetTransmission().GetCurrentGear();
    out.engine_rpm = ctl->GetEngine().GetCurrentRPM();
    // The suspension's impulse is over the last collision sub-step.
    const double dt = _cfg.fixed_dt / std::max(1, _cfg.collision_steps);
    const JPH::Wheels &wheels = v.constraint->GetWheels();
    out.wheels.resize(wheels.size());
    for (size_t i = 0; i < wheels.size(); ++i) {
      const auto *w = static_cast<const JPH::WheelWV *>(wheels[i]);
      vehicle_readback::wheel &o = out.wheels[i];
      wheel_state &ws = o.state;
      ws = wheel_state{};
      o.longitudinal = vec3{};
      o.medium_modulus = 0.0;
      o.medium_field = 0xffffffffu;
      ws.steer = w->GetSteerAngle();
      ws.angular_velocity = w->GetAngularVelocity();
      ws.rotation = w->GetRotationAngle();
      ws.suspension_length = w->GetSuspensionLength();
      ws.contact = w->HasContact();
      if (ws.contact) {
        ws.contact_point = from_engine(w->GetContactPosition());
        ws.contact_normal = from_jolt(w->GetContactNormal());
        ws.contact_body.value = w->GetContactBodyID().GetIndexAndSequenceNumber();
        ws.contact_material = material_or_zero(w->GetContactBodyID(), w->GetContactSubShapeID());
        o.longitudinal = from_jolt(w->GetContactLongitudinal());
        ws.load = std::max(0.0, static_cast<double>(w->GetSuspensionLambda()) / dt);
        ws.longitudinal_slip = w->mLongitudinalSlip;
        ws.lateral_slip = w->mLateralSlip;
        ws.friction = v.friction[i];
      }
      const wheel_medium_state &m = v.media[i];
      if (m.active) {
        ws.medium_depth = m.depth;
        ws.sinkage = m.sinkage;
        o.medium_modulus = m.modulus;
        o.medium_field = m.field;
        ws.rut = m.rut;
      }
    }
  }

  // Jolt's state, then, only while a kinematic body is posed (move_kinematic), the bodies posed
  // since the last step and those the last step posed: a world with none saves as before.
  std::string save_engine() const override {
    byte_recorder rec;
    _ps->SaveState(rec);
    if (rec.failed)
      throw std::bad_alloc();
    if (!_posing.empty() || !_posed.empty()) {
      rec.bytes.append(kPosedMagic, sizeof(kPosedMagic));
      for (const std::set<std::uint32_t> *ids : {&_posing, &_posed}) {
        const std::uint32_t n = static_cast<std::uint32_t>(ids->size());
        rec.bytes.append(reinterpret_cast<const char *>(&n), sizeof(n));
        for (const std::uint32_t v : *ids)
          rec.bytes.append(reinterpret_cast<const char *>(&v), sizeof(v));
      }
    }
    return std::move(rec.bytes);
  }

  void restore_engine(const std::string &bytes, const vec3 &origin) override {
    byte_recorder rec;
    rec.bytes = bytes;
    if (!_ps->RestoreState(rec) || rec.IsFailed())
      throw std::runtime_error("the engine refused the saved state (a different body set?)");
    std::set<std::uint32_t> posing, posed;
    if (!rec.IsEOF()) {
      char magic[sizeof(kPosedMagic)];
      rec.ReadBytes(magic, sizeof(magic));
      if (rec.IsFailed() || std::memcmp(magic, kPosedMagic, sizeof(magic)) != 0)
        throw std::runtime_error("the engine refused the saved state (a different body set?)");
      for (std::set<std::uint32_t> *ids : {&posing, &posed}) {
        std::uint32_t n = 0;
        rec.ReadBytes(&n, sizeof(n));
        for (std::uint32_t i = 0; i < n && !rec.IsFailed(); ++i) {
          std::uint32_t v = 0;
          rec.ReadBytes(&v, sizeof(v));
          ids->insert(v);
        }
      }
      const auto kinematic = [&](std::uint32_t v) {
        JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), JPH::BodyID(v));
        return lock.Succeeded() && lock.GetBody().IsKinematic();
      };
      if (rec.IsFailed() || !rec.IsEOF() || !std::all_of(posing.begin(), posing.end(), kinematic) ||
          !std::all_of(posed.begin(), posed.end(), kinematic))
        throw std::runtime_error("the engine refused the saved state (its posed bodies)");
    }
    _posing = std::move(posing);
    _posed = std::move(posed);
    _origin = origin;
  }

  void rebase(const vec3 &new_origin) override {
    JPH::BodyIDVector ids;
    _ps->GetBodies(ids);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    for (const JPH::BodyID &id : ids) {
      const vec3 world = from_engine(bi.GetPosition(id));
      bi.SetPosition(id, to_engine(world, new_origin), JPH::EActivation::DontActivate);
    }
    _origin = new_origin;
  }

private:
  JPH::RVec3 to_engine(const vec3 &p) const { return to_engine(p, _origin); }
  static JPH::RVec3 to_engine(const vec3 &p, const vec3 &origin) {
    return JPH::RVec3(static_cast<JPH::Real>(p.x - origin.x),
                      static_cast<JPH::Real>(p.y - origin.y),
                      static_cast<JPH::Real>(p.z - origin.z));
  }
  vec3 from_engine(JPH::RVec3Arg p) const {
    return {_origin.x + static_cast<double>(p.GetX()), _origin.y + static_cast<double>(p.GetY()),
            _origin.z + static_cast<double>(p.GetZ())};
  }

  static bool is_heightfield(const JPH::Body &b) {
    return b.GetShape()->GetSubType() == JPH::EShapeSubType::HeightField;
  }

  static JPH::BodyID checked(body_id id) {
    if (!id.valid())
      throw std::invalid_argument("invalid body id");
    return JPH::BodyID(id.value);
  }

  JPH::BodyID alive(body_id id) const {
    const JPH::BodyID jid = checked(id);
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), jid);
    if (!lock.Succeeded())
      throw std::invalid_argument("unknown or removed body id " + std::to_string(id.value));
    return jid;
  }

  // A vehicle's constraint off the system, then its chassis.
  void drop_vehicle(jolt_vehicle &v) {
    _ps->RemoveStepListener(v.constraint);
    _ps->RemoveConstraint(v.constraint);
    JPH::BodyInterface &bi = _ps->GetBodyInterface();
    bi.RemoveBody(v.body);
    bi.DestroyBody(v.body);
  }

  material_id material_or_zero(const JPH::BodyID &id, const JPH::SubShapeID &s) const {
    JPH::BodyLockRead lock(_ps->GetBodyLockInterface(), id);
    return lock.Succeeded() ? material_of(lock.GetBody(), s) : material_id(0);
  }

  jolt_runtime _runtime; // first: constructed before, and destroyed after, every Jolt object
  world_config _cfg;
  vec3 _origin;
  std::vector<JPH::Ref<cvc_material>> _mats;
  std::unique_ptr<JPH::TempAllocatorImpl> _temp;
  std::unique_ptr<JPH::JobSystem> _jobs;
  broad_phase_layers _bp_layers;
  object_vs_broad_phase_filter _object_vs_bp;
  object_pair_filter _object_pairs;
  contact_collector _contacts;
  JPH::Ref<collision_groups> _groups = new collision_groups; // set_collision_group's filter
  std::unique_ptr<JPH::PhysicsSystem> _ps;
  bool _added_since_step = false;
  // Kinematic bodies (body_id values) given a pose since the last step, and those the last step
  // moved to one: a body in _posed and not in _posing holds still from the next step on.
  // Sorted, so a save lists them in one order.
  std::set<std::uint32_t> _posing, _posed;
  medium_probe _probe;        // the media vehicles' wheels sink into (the facade's fields)
  double _medium_reach = 0.0; // how far below a wheel's reach the ground may lie under one
  std::map<std::uint32_t, std::unique_ptr<jolt_vehicle>> _vehicles;
  std::uint32_t _next_vehicle = 0;
};

} // namespace

std::unique_ptr<world_backend> make_jolt_backend(const world_config &cfg) {
  return std::make_unique<jolt_backend>(cfg);
}

std::uint32_t jolt_capabilities() {
  std::uint32_t caps = cap_dynamics | cap_collision | cap_heightfield | cap_mesh | cap_raycast |
                       cap_determinism_same_binary | cap_exact_save_restore | cap_vehicles;
#ifdef JPH_CROSS_PLATFORM_DETERMINISTIC
  caps |= cap_determinism_cross_platform;
#endif
#if !(defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__))
  caps |= cap_threads;
#endif
  return caps;
}

std::string jolt_version() {
  std::string v = "Jolt " + std::to_string(JPH_VERSION_MAJOR) + "." +
                  std::to_string(JPH_VERSION_MINOR) + "." + std::to_string(JPH_VERSION_PATCH);
#ifdef JPH_CROSS_PLATFORM_DETERMINISTIC
  v += " (cross-platform deterministic)";
#endif
#ifdef JPH_DOUBLE_PRECISION
  v += " (double precision)";
#endif
  return v;
}

} // namespace detail
} // namespace physics
} // namespace cvc
