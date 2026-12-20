#include <algorithm>
#include <atomic>
#include <boost/current_function.hpp>
#include <boost/math/constants/constants.hpp>
#include <boost/thread/thread.hpp>
#include <cmath>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/core/thread_pool.h>
#include <cvc/utility/cuda_utils.h>
#include <cvc/volren/detail/cell_intersect.h>
#include <cvc/volren/detail/occlusion.h>
#include <cvc/volren/detail/sampler.h>
#include <cvc/volren/detail/shading.h>
#include <cvc/volren/detail/shadow_map.h>
#include <cvc/volren/detail/spline_gradient.h>
#include <cvc/volren/raycaster.h>
#include <cvc/volren/raycaster_cuda.h>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace cvc {
namespace volren {

namespace {

// Everything the march needs per volume, resolved once per render() so the
// per-ray loop touches only raw buffers and baked tables.  The `pin` keeps
// the voxel storage alive (and the data pointer valid) even if the caller
// mutates or drops its volume mid-render.
struct prepared_volume {
  detail::grid_sampler grid;
  std::shared_ptr<void> pin;
  const volume_settings *vs = nullptr;
  baked_transfer_function tf;
  bool any_iso = false;
  // This volume's isosurface hits get an ambient-occlusion cone: the scene asked
  // for AO (strength, radius and ambient all non-zero) AND the volume declares
  // itself a signed distance field, which is what makes the cone's field
  // subtraction a distance.
  bool ao_ok = false;
  // Scene-graph placement: world -> volume-local inverse of the model matrix.
  bool transformed = false;
  mat4 world_to_local;
  // Local-space CULL box for the per-ray active-volume test.  grid_sampler::
  // cell_index() can only succeed for local x in (minb - span, minb + span *
  // (dim-1)) -- the truncation-toward-zero entry slack on the low side and the
  // idx <= dim-2 clamp on the high side -- so a box CONTAINING that region can
  // reject a volume for a whole ray without changing a single sample.  One
  // extra voxel of margin per face keeps the rejection immune to the rounding
  // difference between "solve for t on the face" and "divide the marched point
  // by span", which is what makes the culling byte-identical rather than
  // merely close.
  vec3d cull_lo, cull_hi;

  vec3d to_local_point(const vec3d &p) const {
    return transformed ? world_to_local.transform_point(p) : p;
  }
  vec3d to_local_vector(const vec3d &v) const {
    return transformed ? world_to_local.transform_vector(v) : v;
  }
  // Local gradient/normal -> world: transpose(inverse(A)) * n, using the
  // already-inverted linear part (transpose of world_to_local's).
  vec3d normal_to_world(const vec3d &n) const {
    if (!transformed)
      return n;
    const std::array<double, 16> &i = world_to_local.m;
    return {i[0] * n.x + i[4] * n.y + i[8] * n.z, i[1] * n.x + i[5] * n.y + i[9] * n.z,
            i[2] * n.x + i[6] * n.y + i[10] * n.z};
  }
};

// Camera expanded for the inner loop: basis and fov factors computed once,
// not per ray (camera::generate_ray revalidates per call; same math).
struct ray_generator {
  vec3d eye, right, true_up, forward;
  bool perspective = true;
  double tan_half = 1.0, parallel_scale = 1.0, aspect = 1.0;
  int width = 0, height = 0;

  explicit ray_generator(const camera &cam) {
    const view_basis b = cam.basis();
    eye = vec3d(cam.eye);
    right = b.right;
    true_up = b.true_up;
    forward = -b.back;
    perspective = cam.projection == camera::projection_type::perspective;
    tan_half = std::tan(0.5 * cam.vfov_degrees * boost::math::constants::pi<double>() / 180.0);
    parallel_scale = cam.parallel_scale;
    aspect = cam.aspect();
    width = cam.width;
    height = cam.height;
  }

  // The ray through a point INSIDE pixel (px, py): `ox`/`oy` are sub-pixel
  // offsets in [0, 1) from the pixel's top-left corner, so (0.5, 0.5) is the
  // pixel center.  Supersampling passes ((i+0.5)/n, (j+0.5)/n); with n == 1
  // that offset IS 0.5 exactly (0.5 / 1.0 is exact in IEEE), so the single-
  // sample path evaluates the same expression it always did, bit for bit.
  ray at(int px, int py, double ox, double oy) const {
    const double u = (double(px) + ox) / double(width) * 2.0 - 1.0;
    const double v = 1.0 - (double(py) + oy) / double(height) * 2.0;
    if (perspective) {
      return {eye,
              normalized(forward + right * (u * tan_half * aspect) + true_up * (v * tan_half))};
    }
    return {eye + right * (u * parallel_scale * aspect) + true_up * (v * parallel_scale), forward};
  }
};

// Slab-method ray/AABB intersection.  Unlike the legacy vrComputeIntersection
// (which returned "miss" whenever t_near < 0, so a camera inside the volume
// saw background), entry clamps to t = 0.
bool intersect_slab(const ray &r, const double omin[3], const double omax[3], double &t0,
                    double &t1) {
  t0 = 0.0;
  t1 = std::numeric_limits<double>::infinity();
  const double org[3] = {r.origin.x, r.origin.y, r.origin.z};
  const double dir[3] = {r.direction.x, r.direction.y, r.direction.z};
  for (int a = 0; a < 3; ++a) {
    if (dir[a] == 0.0) {
      if (org[a] < omin[a] || org[a] > omax[a])
        return false;
      continue;
    }
    double ta = (omin[a] - org[a]) / dir[a];
    double tb = (omax[a] - org[a]) / dir[a];
    if (ta > tb)
      std::swap(ta, tb);
    t0 = std::max(t0, ta);
    t1 = std::min(t1, tb);
  }
  // Finiteness guard: a NaN/degenerate box (e.g. a transform gone wrong)
  // must produce a miss, not an unbounded march.
  return t0 <= t1 && std::isfinite(t0) && std::isfinite(t1);
}

inline bool intersect_box(const ray &r, const cvc::bounding_box &box, double &t0, double &t1) {
  const double omin[3] = {box.minx, box.miny, box.minz};
  const double omax[3] = {box.maxx, box.maxy, box.maxz};
  return intersect_slab(r, omin, omax, t0, t1);
}

inline bool culled_by_planes(const std::vector<cut_plane> &planes, const vec3d &p) {
  for (const cut_plane &c : planes) {
    const vec3d n(c.normal);
    if (dot(p - vec3d(c.point), n) < 0.0)
      return true;
  }
  return false;
}

// Content-generation stamps for the CUDA backend's resident volume cache.
//
// A freshly registered volume gets generation 0, NOT a fresh stamp: registering
// is not a content change, and cvcGL's VolRenNode rebuilds its raycaster's
// volume list on every single frame (worker::run does clear_volumes() +
// add_volume()).  Stamping there would make every frame a cache miss and undo
// the whole point of keeping voxels resident.  Only invalidate_device_volume()
// draws a stamp, from the counter of the device caches it stamps for (the
// app's raycast_cuda_cache_of(app).caches(), which other apps may share) so
// that no two raycasters sharing those caches and a voxel buffer can collide --
// and a mismatch always means "re-upload the current host bytes", so a
// disagreement costs an upload, never staleness.
inline constexpr std::uint64_t initial_content_generation = 0;

std::uint64_t next_content_generation(cvc::app &app) {
  return raycast_cuda_cache_of(app).caches()->next_generation();
}

inline unsigned char to_byte(float c) {
  // The inverted test maps NaN to 0 instead of an undefined float->uchar cast.
  const float v = !(c > 0.f) ? 0.f : (c < 1.f ? c : 1.f);
  return static_cast<unsigned char>(v * 255.0f + 0.5f);
}

// FNV-1a over the light pass's inputs, so the built shadow maps can be reused
// across camera motion and rebuilt on anything else.  Scalars are hashed one
// at a time rather than whole structs: struct padding is indeterminate, and a
// key that changed with the padding would rebuild at random.
struct fingerprint {
  std::uint64_t h = 14695981039346656037ull;

  void bytes(const void *p, std::size_t n) {
    const unsigned char *b = static_cast<const unsigned char *>(p);
    for (std::size_t i = 0; i < n; ++i) {
      h ^= b[i];
      h *= 1099511628211ull;
    }
  }
  void add(double v) {
    // Normalize the two zeros so -0.0 and 0.0 do not read as different scenes.
    if (v == 0.0)
      v = 0.0;
    bytes(&v, sizeof(v));
  }
  void add(std::int64_t v) { bytes(&v, sizeof(v)); }
  void add(std::uint64_t v) { bytes(&v, sizeof(v)); }
  void add(int v) { add(std::int64_t(v)); }
  void add(bool v) { add(std::int64_t(v ? 1 : 0)); }
  void add(float v) { add(double(v)); }
  void add(const void *p) { add(std::uint64_t(reinterpret_cast<std::uintptr_t>(p))); }
  void add(const std::array<double, 3> &a) {
    add(a[0]);
    add(a[1]);
    add(a[2]);
  }

  // 0 is reserved for "nothing built", so a hash that lands there is nudged.
  std::uint64_t value() const { return h == 0 ? 1 : h; }
};

// Co-owner handed to the CUDA backend's resident block cache for one shadow
// map's two rasters.  cvc::image is a refcounted copy-on-write buffer, so a
// held copy is exactly the guarantee cuda_volume::pin gives for voxels: the
// bytes cannot be freed or moved while the device holds a block keyed on their
// address.  One object for both rasters because they are rebuilt together.
struct shadow_map_pin {
  cvc::image depth;
  cvc::image profile;
  shadow_map_pin(cvc::image d, cvc::image p) : depth(std::move(d)), profile(std::move(p)) {}
};

// Everything the shadow lookup needs, resolved once per render() and shared
// (const) by every tile -- no per-tile scratch beyond the visibility buffer,
// and no allocation inside the march.
struct shadow_context {
  struct entry {
    const shadow_view *view = nullptr;
    const float *depth = nullptr;
    // Non-null exactly for a deep map; view->slices then says how long each
    // texel's payload is.
    const float *profile = nullptr;
  };
  bool active = false;
  bool two_sided = false;
  // The along-ray quantum of the light-view depth latch.  render() sizes it on
  // the latch MECHANISM -- one march step for an exact isosurface intersection,
  // two cells for a transfer-function latch -- and carries the measurements.
  double latch_quantum = 0.0;
  double bias_scale = 0.0;
  double slope_scale = 0.0;
  float strength = 1.f;
  // Percentage-closer filter, resolved (clamped) once per render.  radius 0
  // leaves every lookup on its historical single-tap expression.
  float pcf_radius = 0.f;
  int pcf_taps = 1;
  std::vector<entry> maps;
  // Light index -> index into `maps`, or -1 for a light that never casts.
  std::vector<int> map_of_light;

  // Fills out[0, nlights) with each light's visibility at world point `p` on a
  // surface whose unit world normal is `normal`.
  void visibility(const vec3d &p, const vec3d &normal, float *out, std::size_t nlights) const {
    for (std::size_t i = 0; i < nlights; ++i)
      out[i] = 1.f;
    if (!active)
      return;
    const std::size_t n = std::min(nlights, map_of_light.size());
    for (std::size_t i = 0; i < n; ++i) {
      const int m = map_of_light[i];
      if (m < 0)
        continue;
      const entry &e = maps[std::size_t(m)];
      const vec3d ldir = -vec3d(e.view->forward); // forward == -light direction
      const double n_dot_l = dot(normal, ldir);
      // A one-sided surface facing away from the light already gets neither
      // diffuse nor specular from it, so there is nothing to attenuate --
      // and skipping the lookup deletes the whole grazing/back-facing acne
      // class at negative cost.
      if (!two_sided && !(n_dot_l > 0.0))
        continue;
      // Effective, not raw: with taps == 1 the lookup below is single-tap, so
      // widening the bias for a filter footprint that is not there would break
      // the documented "byte-identical from either end" contract.
      const double bias =
          detail::shadow_bias(*e.view, latch_quantum, bias_scale, slope_scale, n_dot_l,
                              double(detail::pcf_effective_radius(pcf_radius, pcf_taps)));
      out[i] = e.profile != nullptr ? detail::shadow_visibility_deep(*e.view, e.profile, p, bias,
                                                                     strength, pcf_radius, pcf_taps)
                                    : detail::shadow_visibility(*e.view, e.depth, p, bias, strength,
                                                                pcf_radius, pcf_taps);
    }
  }
};

} // namespace

// One raster's march, resolved once by prepare_pass() and walked by run_pass(): everything the
// rays read besides the raycaster's own settings, the frame they fill, and how far they got. The
// pixels go in tile order (row-major within a tile), so a step may stop anywhere.
struct raycaster::pass_state {
  pass_state(const camera &cam, int supersample)
      : rays(cam), width(cam.width), height(cam.height), ss(supersample) {}

  ray_generator rays;
  int width, height;
  int ss; // rays per pixel per axis
  std::vector<prepared_volume> prep;
  cvc::bounding_box scene;
  double unit_step = 0.0;
  int ao_samples = 0;
  bool ambient_shaped = false;
  std::array<float, 3> flat_ambient{};
  float gain = 1.f;
  shadow_context shadows;
  std::size_t nlights = 0;
  int prof_slices = 0;
  double prof_z0 = 0.0, prof_dz = 0.0;
  std::size_t prof_plane = 0;
  float *prof_px = nullptr;
  frame out;
  unsigned char *color_px = nullptr; // out's buffers, taken once (data() would detach a copy)
  float *depth_px = nullptr;
  bool gpu = false; // the CUDA path rendered `out` whole
  std::size_t nvol = 0;
  bool any_tf = false;
  int tiles_x = 0, tiles_y = 0;
  std::size_t pixels = 0;      // width * height
  std::size_t rendered = 0;    // pixels done
  int next_tile = 0;           // the first tile not finished
  std::size_t tile_offset = 0; // pixels of next_tile done (a step stopped inside it)
};

raycast_cuda_cache &raycast_cuda_cache_of(cvc::app &app) { return app.slot<raycast_cuda_cache>(); }

// The handle is the same with and without CUDA; only cuda_device_caches differs
// (raycast.cu, or raycaster_cuda_stub.cpp's no-ops).
raycast_cuda_cache::raycast_cuda_cache() : _caches(std::make_shared<cuda_device_caches>()) {}
raycast_cuda_cache::~raycast_cuda_cache() = default;

void raycast_cuda_cache::share(std::shared_ptr<cuda_device_caches> caches) {
  if (!caches)
    throw std::invalid_argument("raycast_cuda_cache::share: no caches");
  std::lock_guard<std::mutex> lock(_mutex);
  if (caches == _caches)
    return;
  if (_caches->generations() != 0 || _caches->uploaded() != 0)
    throw std::logic_error("raycast_cuda_cache::share: this app has already staged a block or "
                           "drawn a content-generation stamp from its caches; share before its "
                           "first render");
  _caches = std::move(caches);
}

std::shared_ptr<cuda_device_caches> raycast_cuda_cache::caches() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _caches;
}

void raycast_cuda_cache::set_budget(std::size_t bytes) { caches()->set_budget(bytes); }
std::size_t raycast_cuda_cache::budget() { return caches()->budget(); }
std::size_t raycast_cuda_cache::resident() { return caches()->resident(); }
std::uint64_t raycast_cuda_cache::uploaded() { return caches()->uploaded(); }
void raycast_cuda_cache::forget_host(const void *host) { caches()->forget_host(host); }
void raycast_cuda_cache::clear() { caches()->clear(); }

raycaster::raycaster(cvc::app &ctx) : _ctx(ctx) {}

raycaster::~raycaster() = default;

std::size_t raycaster::add_volume(const cvc::volume &vol, volume_settings vs) {
  if (vol.XDim() < 2 || vol.YDim() < 2 || vol.ZDim() < 2)
    throw volren_error("volumes need at least 2 voxels per axis");
  const cvc::bounding_box &b = vol.boundingBox();
  if (!(b.maxx > b.minx) || !(b.maxy > b.miny) || !(b.maxz > b.minz))
    throw volren_error("volume bounding box has zero extent");
  _volumes.push_back(vol); // shallow copy (COW buffer share)
  _volume_settings.push_back(std::move(vs));
  // Recover an invalidation announced BEFORE this (re-)registration.  cvcGL's
  // VolRenNode rebuilds its volume list every time the scene changes, so
  // invalidate_device_volume() followed by clear_volumes()/add_volume() is the
  // ordinary order, not an exotic one -- and resetting to
  // initial_content_generation there would hand the volume back to the device
  // cache with the very stamp its stale block was installed under.
  const auto announced = _announced_generation.find(vol.data_ptr());
  _volume_generation.push_back(
      announced != _announced_generation.end() ? announced->second : initial_content_generation);
  return _volumes.size() - 1;
}

void raycaster::clear_volumes() {
  _volumes.clear();
  _volume_settings.clear();
  _volume_generation.clear();
}

void raycaster::invalidate_device_volume(std::size_t index) {
  if (index >= _volume_generation.size())
    throw volren_error("volume index out of range");
  const std::uint64_t g = next_content_generation(_ctx);
  _volume_generation[index] = g;
  // Durable so the stamp survives a clear_volumes()/add_volume() cycle.
  _announced_generation[_volumes[index].data_ptr()] = g;
}

void raycaster::invalidate_device_volumes() {
  // ONE generation for the whole call, not one per volume: the device cache is
  // keyed on (device, host pointer, length), so instanced scenes -- nine
  // bunnies sharing one buffer, the case the cache exists for -- would
  // otherwise collide on a single key carrying N distinct stamps, and each
  // volume would evict and re-upload the block the previous one just
  // installed: N uploads and N live device blocks per render instead of one.
  const std::uint64_t g = next_content_generation(_ctx);
  for (std::size_t i = 0; i < _volume_generation.size(); ++i) {
    _volume_generation[i] = g;
    _announced_generation[_volumes[i].data_ptr()] = g;
  }
}

volume_settings &raycaster::volume_config(std::size_t index) {
  if (index >= _volume_settings.size())
    throw volren_error("volume index out of range");
  return _volume_settings[index];
}

const volume_settings &raycaster::volume_config(std::size_t index) const {
  if (index >= _volume_settings.size())
    throw volren_error("volume index out of range");
  return _volume_settings[index];
}

cvc::bounding_box raycaster::scene_bounds() const {
  if (_volumes.empty())
    throw volren_error("no volumes registered");
  // Manual union: bounding_box::operator+ treats zero-volume boxes as null,
  // and the legacy metavol union was zero-initialized (only correct for
  // origin-straddling volumes) -- neither is wanted here.  Each volume's box
  // enters the union through its model transform (the world-space AABB of
  // the transformed local box).
  bool first = true;
  cvc::bounding_box out;
  for (std::size_t i = 0; i < _volumes.size(); ++i) {
    const cvc::bounding_box &b = _volumes[i].boundingBox();
    const mat4 &mt = _volume_settings[i].model_transform;
    for (int corner = 0; corner < 8; ++corner) {
      const vec3d p =
          mt.transform_point({corner & 1 ? b.maxx : b.minx, corner & 2 ? b.maxy : b.miny,
                              corner & 4 ? b.maxz : b.minz});
      if (first) {
        out.minx = out.maxx = p.x;
        out.miny = out.maxy = p.y;
        out.minz = out.maxz = p.z;
        first = false;
      } else {
        out.minx = std::min(out.minx, p.x);
        out.miny = std::min(out.miny, p.y);
        out.minz = std::min(out.minz, p.z);
        out.maxx = std::max(out.maxx, p.x);
        out.maxy = std::max(out.maxy, p.y);
        out.maxz = std::max(out.maxz, p.z);
      }
    }
  }
  return out;
}

cvc::image raycaster::shadow_map_depth(std::size_t i) const {
  if (i >= _shadow_depth.size())
    throw volren_error("shadow map index out of range");
  return _shadow_depth[i];
}

const shadow_view &raycaster::shadow_map_view(std::size_t i) const {
  if (i >= _shadow_views.size())
    throw volren_error("shadow map index out of range");
  return _shadow_views[i];
}

cvc::image raycaster::shadow_map_profile(std::size_t i) const {
  if (i >= _shadow_views.size())
    throw volren_error("shadow map index out of range");
  // Parallel to _shadow_views, but empty in shadow_mode::hard -- so index it
  // only after the size check above has vouched for `i`.
  return i < _shadow_profile.size() ? _shadow_profile[i] : cvc::image();
}

void raycaster::invalidate_shadow_maps() { _shadow_key = 0; }

void raycaster::ensure_shadow_maps(const cvc::bounding_box &scene) {
  const shadow_settings &sh = _settings.shadows;
  if (!sh.enabled) {
    _shadow_views.clear();
    _shadow_depth.clear();
    _shadow_profile.clear();
    _shadow_key = 0;
    return;
  }

  // Which lights cast, in order, deduplicated: a repeated index would pay for
  // a second identical pass and then be shadowed by whichever map won.
  std::vector<int> casters;
  if (sh.lights.empty()) {
    for (std::size_t i = 0; i < _settings.lights.size(); ++i)
      casters.push_back(int(i));
  } else {
    for (const int idx : sh.lights)
      if (std::find(casters.begin(), casters.end(), idx) == casters.end())
        casters.push_back(idx);
  }
  const int resolution =
      std::max(limits::min_shadow_resolution, std::min(sh.resolution, limits::max_raster_dim));
  const bool deep = sh.mode == shadow_mode::deep;
  // 0 == hard: fit_light_camera leaves the view's knot grid empty and the light
  // pass captures no profile.
  const int slices = deep ? std::max(limits::min_shadow_depth_slices,
                                     std::min(sh.depth_slices, limits::max_shadow_depth_slices))
                          : 0;

  // ---- cache key ---------------------------------------------------------
  // Everything the light pass reads, and deliberately NOT the camera: the maps
  // are camera-independent, which is what makes shadows free while the user
  // orbits.  `strength`, `bias_scale` and `slope_scale` are consumed by the
  // MAIN march, not by the light pass, so they are absent here on purpose.
  fingerprint fp;
  fp.add(resolution);
  // The payload's shape is part of the map's identity: flipping the mode or the
  // slice count has to rebuild, not reinterpret bytes laid out for the other.
  fp.add(int(slices));
  // Only hard mode consumes it -- deep mode represents a low-opacity surface
  // rather than filtering it -- so hashing it in deep mode would rebuild for a
  // knob the light pass did not read.
  if (!deep)
    fp.add(sh.min_occluder_opacity);
  fp.add(int(casters.size()));
  for (const int c : casters) {
    fp.add(c);
    fp.add(_settings.lights[std::size_t(c)].direction);
  }
  fp.add(_settings.steps);
  fp.add(_settings.opacity_cutoff);
  fp.add(_settings.depth_alpha_threshold);
  fp.add(scene.minx);
  fp.add(scene.miny);
  fp.add(scene.minz);
  fp.add(scene.maxx);
  fp.add(scene.maxy);
  fp.add(scene.maxz);
  fp.add(int(_settings.cut_planes.size()));
  for (const cut_plane &c : _settings.cut_planes) {
    fp.add(c.point);
    fp.add(c.normal);
  }
  fp.add(int(_volumes.size()));
  for (std::size_t v = 0; v < _volumes.size(); ++v) {
    const cvc::volume &vol = _volumes[v];
    const volume_settings &vs = _volume_settings[v];
    // The voxel BUFFER identity, not its contents: an in-place write through
    // voxels::data_ptr() keeps the pointer and is invisible here, which is
    // exactly what invalidate_shadow_maps() exists to announce.  Every write
    // through the supported API copy-on-writes to a new buffer and lands on a
    // different key.
    fp.add(static_cast<const void *>(*vol));
    fp.add(_volume_generation[v]);
    fp.add(std::int64_t(vol.XDim()));
    fp.add(std::int64_t(vol.YDim()));
    fp.add(std::int64_t(vol.ZDim()));
    fp.add(int(vol.voxelType()));
    fp.add(vol.XMin());
    fp.add(vol.YMin());
    fp.add(vol.ZMin());
    fp.add(vol.XSpan());
    fp.add(vol.YSpan());
    fp.add(vol.ZSpan());
    for (const double m : vs.model_transform.m)
      fp.add(m);
    fp.add(vs.shaded);
    fp.add(vs.unshaded);
    fp.add(vs.window_enabled);
    fp.add(vs.window_min);
    fp.add(vs.window_max);
    fp.add(vs.gradient_ramp.enabled);
    fp.add(vs.gradient_ramp.ramp0);
    fp.add(vs.gradient_ramp.ramp1);
    fp.add(vs.gradient_ramp.ramp2);
    fp.add(vs.gradient_ramp.plateau);
    fp.add(vs.tf_auto_domain);
    // The bake domain, which decides what alpha a sample gets and therefore
    // where the depth latch fires.  min()/max() are cached on the volume and
    // were already forced by the volume prep above for exactly these volumes.
    if ((vs.shaded || vs.unshaded) && vs.tf_auto_domain) {
      fp.add(vol.min());
      fp.add(vol.max());
    }
    fp.add(int(vs.tf.points().size()));
    for (const transfer_point &p : vs.tf.points()) {
      fp.add(p.value);
      fp.add(p.r);
      fp.add(p.g);
      fp.add(p.b);
      fp.add(p.a);
    }
    fp.add(int(vs.isosurfaces.size()));
    for (const isosurface &s : vs.isosurfaces) {
      fp.add(s.value);
      fp.add(s.opacity); // decides whether it casts at all
    }
  }

  const std::uint64_t key = fp.value();
  if (key == _shadow_key)
    return;

  std::vector<shadow_view> views;
  std::vector<cvc::image> depths;
  std::vector<cvc::image> profiles;
  for (const int li : casters) {
    camera light_cam;
    shadow_view sv;
    // A degenerate light direction simply casts no shadow -- consistent with
    // blinn_phong, where it already contributes nothing (ndotl == 0).
    if (!detail::fit_light_camera(_settings.lights[std::size_t(li)], scene, resolution, light_cam,
                                  sv, slices))
      continue;
    sv.light_index = li;

    raycaster light_rc(_ctx);
    for (std::size_t v = 0; v < _volumes.size(); ++v) {
      volume_settings cs = _volume_settings[v];
      // HARD mode only: keep just the surfaces opaque enough to be believable
      // occluders.  The depth latch fires on the FIRST isosurface hit whatever
      // that surface's opacity, so an unfiltered decorative shell (volren_bunny
      // --shell, at opacity 0.16 and four world units out) would become the
      // occluder and drop the entire body it wraps into its own shadow -- an
      // offset no bias can rescue.  Transfer-function volumes still cast
      // through the alpha latch and are not filtered.
      //
      // DEEP mode keeps every surface: the profile records a 0.16 surface as a
      // 0.16 step and dims what it wraps by 16%.  Filtering there would delete
      // an occluder the payload can represent exactly.
      if (!deep)
        cs.isosurfaces.erase(std::remove_if(cs.isosurfaces.begin(), cs.isosurfaces.end(),
                                            [&](const isosurface &s) {
                                              return !(s.opacity >= sh.min_occluder_opacity);
                                            }),
                             cs.isosurfaces.end());
      light_rc.add_volume(_volumes[v], std::move(cs));
    }
    // Inherit the content stamps, or a volume the owner announced as changed
    // would be served to the light pass out of the resident device cache.
    light_rc._volume_generation = _volume_generation;

    render_settings ls = _settings;
    ls.shadows = shadow_settings(); // the light pass casts no shadows of its own
    // The depth latch is driven by accumulated ALPHA only, so shading the
    // light pass would change nothing and cost a Blinn-Phong evaluation per
    // contribution.  Clearing the lights makes that explicit.
    ls.lights.clear();
    // Same argument, with teeth: an ambient-occlusion cone is `samples`
    // trilinear fetches per isosurface hit, and the light pass would pay them
    // to compute a COLOUR it discards.  Clearing them keeps the map's cost
    // independent of the ambient rig -- and cannot change the map, which is a
    // function of accumulated alpha alone.
    ls.ao = ao_settings();
    ls.ambient_hemisphere = hemisphere_ambient();
    // A depth map has no color to filter, and the supersampled resolve keeps
    // the NEAREST sub-sample depth -- which would dilate every occluder by
    // half a pixel of its silhouette.  One ray per texel center.
    ls.supersample = 1;
    light_rc.settings() = std::move(ls);
    light_rc.view() = light_cam;
    // Ask the light pass for the transmittance profile.  Sound only because
    // light_cam is ORTHOGRAPHIC: every ray shares direction == forward and
    // starts on the eye plane, so a contribution's ray parameter t IS its
    // light-space depth -- the same quantity shadow_view::project() returns.
    light_rc._profile_req.slices = slices;
    light_rc._profile_req.z_near = sv.depth_min;
    light_rc._profile_req.dz = sv.slice_dz;
    // NEVER backend::cuda (strict), even when the parent asked for it: the
    // light pass is an INTERNAL pass and can fall outside the device scope for
    // reasons the caller cannot control, and failing the whole frame because
    // of that would be surprising.  A CPU-built map consumed by a CUDA main
    // pass is the same data either way.
    light_rc.set_backend(_backend == backend::cpu ? backend::cpu : backend::automatic);
    if (_settings.threads != 1) {
      // Safe to share: the light pass runs to completion before the main march
      // fans out, so there is never a second in-flight parallel_for.
      if (!_pool && !_own_pool)
        _own_pool = std::make_unique<cvc::thread_pool>();
      light_rc.set_thread_pool(_pool ? _pool : _own_pool.get());
    }

    frame lf = light_rc.render();
    views.push_back(sv);
    depths.push_back(lf.depth);
    profiles.push_back(light_rc._profile_out);
  }

  // Drop the superseded rasters from the resident device cache BEFORE letting
  // go of them.  The cache retires a stale block only when the same key
  // (device, host pointer, length) comes back with a new generation, and a
  // rebuild allocates fresh cvc::images -- so the replacement never lands on
  // the old address and that check can never fire for shadow maps.  Left
  // alone the dead block sits in the budget, evicting live volume blocks and
  // pinning a host raster nobody will read again.
  raycast_cuda_cache &cache = raycast_cuda_cache_of(_ctx);
  for (const cvc::image &d : _shadow_depth)
    if (!d.empty())
      cache.forget_host(d.data());
  for (const cvc::image &pr : _shadow_profile)
    if (!pr.empty())
      cache.forget_host(pr.data());

  _shadow_views = std::move(views);
  _shadow_depth = std::move(depths);
  _shadow_profile = std::move(profiles);
  _shadow_key = key;
}

frame raycaster::render() {
  cvc::app::thread_info ti(_ctx, BOOST_CURRENT_FUNCTION);
  std::unique_ptr<pass_state> P = prepare_pass(_camera, _settings.supersample, false);
  if (!P->gpu)
    run_pass(*P, 0, true, nullptr);
  _ctx.threadProgress(1.0);
  return std::move(P->out);
}

std::unique_ptr<raycaster::pass_state> raycaster::prepare_pass(const camera &cam, int supersample,
                                                               bool clear) {
  if (_volumes.empty())
    throw volren_error("no volumes registered");
  if (_settings.steps < 1)
    throw volren_error("render_settings::steps must be >= 1");
  if (!(_settings.opacity_cutoff > 0.f) || _settings.opacity_cutoff > 1.f)
    throw volren_error("render_settings::opacity_cutoff must be in (0, 1]");
  if (_settings.supersample < 1 || _settings.supersample > limits::max_supersample)
    throw volren_error("render_settings::supersample must be in [1, limits::max_supersample]");
  // Refused loudly, like shadows.strength and for the same reason: a strength
  // above 1 would drive the ambient term NEGATIVE, which is not a look, it is a
  // caller bug.  `radius` and `samples` are resources and are clamped instead.
  if (!(_settings.ao.strength >= 0.f) || _settings.ao.strength > 1.f)
    throw volren_error("render_settings::ao.strength must be in [0, 1]");
  if (_settings.shadows.enabled) {
    const shadow_settings &sh = _settings.shadows;
    std::size_t casters = _settings.lights.size(); // empty list == every light casts
    if (!sh.lights.empty()) {
      std::vector<int> unique;
      for (const int idx : sh.lights) {
        if (idx < 0 || std::size_t(idx) >= _settings.lights.size())
          throw volren_error("render_settings::shadows.lights holds an index with no light");
        if (std::find(unique.begin(), unique.end(), idx) == unique.end())
          unique.push_back(idx);
      }
      casters = unique.size();
    }
    // Each caster is a full extra render pass, so the cap is refused loudly
    // rather than silently dropping a light.
    if (casters > std::size_t(limits::max_shadow_maps))
      throw volren_error("more shadow-casting lights than limits::max_shadow_maps");
    if (!(sh.strength >= 0.f) || sh.strength > 1.f)
      throw volren_error("render_settings::shadows.strength must be in [0, 1]");
  }

  auto P = std::make_unique<pass_state>(cam, supersample);
  const int width = cam.width;
  const int height = cam.height;

  // Resolve volumes once: raw buffer + pin, geometry, baked TF.
  std::vector<prepared_volume> &prep = P->prep;
  prep.resize(_volumes.size());
  for (std::size_t i = 0; i < _volumes.size(); ++i) {
    const cvc::volume &vol = _volumes[i];
    prepared_volume &p = prep[i];
    p.pin = vol.active_storage();
    p.grid.data = *vol;
    p.grid.type = vol.voxelType();
    p.grid.dimx = std::int64_t(vol.XDim());
    p.grid.dimy = std::int64_t(vol.YDim());
    p.grid.dimz = std::int64_t(vol.ZDim());
    p.grid.minb = {vol.XMin(), vol.YMin(), vol.ZMin()};
    p.grid.span = {vol.XSpan(), vol.YSpan(), vol.ZSpan()};
    p.vs = &_volume_settings[i];
    p.any_iso = !p.vs->isosurfaces.empty();
    for (const double m : p.vs->model_transform.m)
      if (!std::isfinite(m))
        throw volren_error("volume model_transform must be finite");
    p.transformed = !p.vs->model_transform.is_identity();
    if (p.transformed)
      p.world_to_local = p.vs->model_transform.affine_inverse();
    p.cull_lo = {p.grid.minb.x - 2.0 * p.grid.span.x, p.grid.minb.y - 2.0 * p.grid.span.y,
                 p.grid.minb.z - 2.0 * p.grid.span.z};
    p.cull_hi = {p.grid.minb.x + p.grid.span.x * double(p.grid.dimx),
                 p.grid.minb.y + p.grid.span.y * double(p.grid.dimy),
                 p.grid.minb.z + p.grid.span.z * double(p.grid.dimz)};
    if (p.vs->shaded || p.vs->unshaded) {
      const double lo = p.vs->tf_auto_domain ? vol.min() : p.vs->tf.domain_min();
      const double hi = p.vs->tf_auto_domain ? vol.max() : p.vs->tf.domain_max();
      p.tf = baked_transfer_function(p.vs->tf, lo, hi);
    }
  }

  const cvc::bounding_box scene = scene_bounds();
  const double diag = std::sqrt((scene.maxx - scene.minx) * (scene.maxx - scene.minx) +
                                (scene.maxy - scene.miny) * (scene.maxy - scene.miny) +
                                (scene.maxz - scene.minz) * (scene.maxz - scene.minz));
  const double unit_step = diag / double(_settings.steps);
  const render_settings &rs = _settings;

  // ---- ambient shaping: hemisphere + ambient occlusion --------------------
  // Both shape the AMBIENT term and nothing else (detail::ambient_scale carries
  // why), so both are inert when `ambient` is exactly 0 -- and AO is skipped
  // outright there rather than run and multiplied away, which is the difference
  // between "free" and "several trilinear fetches per hit for nothing".
  const int ao_samples =
      std::max(limits::min_ao_samples, std::min(rs.ao.samples, limits::max_ao_samples));
  // Inverted comparisons: a NaN strength or radius leaves AO off.
  const bool ao_active =
      rs.ao.strength > 0.f && rs.ao.radius > 0.0 && rs.ambient != 0.f && !std::isnan(rs.ambient);
  for (prepared_volume &p : prep)
    p.ao_ok = ao_active && p.vs->distance_field && p.any_iso;
  // With neither shaping term live, every shading site passes the SAME flat
  // triple -- built once here, outside the ray loop -- so the ambient
  // expression is `ambient * base` exactly as it has always been.
  bool ambient_shaped = rs.ambient_hemisphere.enabled;
  for (const prepared_volume &p : prep)
    ambient_shaped = ambient_shaped || p.ao_ok;
  const std::array<float, 3> flat_ambient{rs.ambient, rs.ambient, rs.ambient};
  const float gain = rs.shading_gain;

  // ---- volumetric shadows -------------------------------------------------
  // Built (or reused) BEFORE the backend split, so both marchers consume the
  // same maps: a shadow map is data, and the parity contract between the two
  // backends is about how that data is consumed, not where it was produced.
  ensure_shadow_maps(scene);

  // ---- the along-ray quantum of the light-view depth latch ----------------
  // It depends on HOW the light pass latched, and the two mechanisms differ by
  // an order of magnitude:
  //
  //  * An ISOSURFACE latch is an exact ray/MC intersection -- not quantized at
  //    all -- so `unit_step` is already generous.  Measured on a self-shadowing
  //    64^3 sphere: worst disagreement 0.42 unit_steps overhead, 0.66 at 30
  //    degrees elevation, against a bias of one.
  //
  //  * A TRANSFER-FUNCTION latch fires on the first march SAMPLE whose
  //    contribution pushed accumulated alpha past the threshold, and the volren
  //    sampling model contributes at most once per CELL.  So the latch walks in
  //    cells, and the receiver SAMPLE the main march shades is cell-quantized
  //    the same way along its own (different) ray -- two independent cells of
  //    slack, one per ray.  Measured on the same sphere with a one-cell-thick
  //    shaded-TF shell: worst 1.3 cell diagonals, and FLAT in world units from
  //    128 to 1024 steps while growing from 4 to 28 unit_steps.  The step is
  //    measurably the wrong unit; two cells is the right one.
  //
  // Deliberately NOT applying the cell quantum to a pure-isosurface scene:
  // that would peter-pan every crease shadow on the renderer's flagship
  // content (an opaque SDF isosurface) by several cells to pay for a latch
  // mechanism it does not use.
  double latch_quantum = unit_step;
  for (const prepared_volume &p : prep) {
    if (!(p.vs->shaded || p.vs->unshaded) || p.tf.empty())
      continue;
    // The cell is a parallelepiped once a model transform is involved; its
    // world diagonal is the linear part applied to the local span.
    const vec3d local_diag(p.grid.span.x, p.grid.span.y, p.grid.span.z);
    const vec3d world_diag =
        p.transformed ? p.vs->model_transform.transform_vector(local_diag) : local_diag;
    latch_quantum = std::max(latch_quantum, 2.0 * length(world_diag));
  }

  shadow_context shadows;
  shadows.active = rs.shadows.enabled && !_shadow_views.empty() && rs.shadows.strength > 0.f;
  if (shadows.active) {
    shadows.two_sided = rs.two_sided_lighting;
    shadows.latch_quantum = latch_quantum;
    shadows.bias_scale = double(rs.shadows.bias_scale);
    shadows.slope_scale = double(rs.shadows.slope_scale);
    shadows.strength = rs.shadows.strength;
    // Clamped here, once, so the per-sample lookup carries no validation and
    // both backends filter with the same numbers.  An out-of-range radius is an
    // implementation resource with a defensible range (like `resolution`), not
    // a contract the caller can violate meaningfully.
    shadows.pcf_radius = !(rs.shadows.pcf_radius > 0.f) // inverted: NaN -> 0
                             ? 0.f
                             : std::min(rs.shadows.pcf_radius, limits::max_pcf_radius);
    shadows.pcf_taps = rs.shadows.pcf_taps;
    shadows.maps.resize(_shadow_views.size());
    shadows.map_of_light.assign(rs.lights.size(), -1);
    for (std::size_t i = 0; i < _shadow_views.size(); ++i) {
      // A const reference so image::data() does not copy-on-write detach.
      const cvc::image &img = _shadow_depth[i];
      shadows.maps[i].view = &_shadow_views[i];
      shadows.maps[i].depth = reinterpret_cast<const float *>(img.data());
      if (_shadow_views[i].slices > 0 && i < _shadow_profile.size() &&
          _shadow_profile[i].width() > 0) {
        const cvc::image &prof = _shadow_profile[i]; // const: no COW detach
        shadows.maps[i].profile = reinterpret_cast<const float *>(prof.data());
      }
      const int li = _shadow_views[i].light_index;
      if (li >= 0 && std::size_t(li) < shadows.map_of_light.size())
        shadows.map_of_light[std::size_t(li)] = int(i);
    }
  }
  const std::size_t nlights = rs.lights.size();

  // ---- deep-shadow profile capture ----------------------------------------
  // A new OUTPUT of the marcher, requested only by ensure_shadow_maps() on the
  // orthographic light-view pass (raycaster.h::profile_request).  slices == 0
  // -- every user-driven render -- leaves `prof_px` null and both marchers on
  // exactly the pre-deep-shadow code path.
  //
  // The buffer is ALLOCATED before the backend split so the device path fills
  // the same host image: a shadow map is data, and which marcher produced it is
  // not part of the contract.  It is PRE-FILLED only for the CPU march, below;
  // the capture kernel writes every slot of its own pixel before it marches, so
  // pre-filling here would cost a 17.8 MB host memset the device path throws
  // away (7 ms at 64 slices, on a rebuild that is already the expensive frame).
  //
  // Pre-filling at all -- rather than relying on the march to write every slot
  // -- is what makes the rays that return early (missed the scene box, reached
  // no volume) correct for free: nothing occludes them, which is exactly zero
  // alpha everywhere and a +inf terminal.
  const int prof_slices = _profile_req.slices;
  const double prof_z0 = _profile_req.z_near; // light-space depth of knot 0
  const double prof_dz = _profile_req.dz;     // knot spacing
  const std::size_t prof_plane = std::size_t(width) * std::size_t(height);
  float *prof_px = nullptr;
  if (prof_slices > 0) {
    // PLANE-major (detail::shadow_visibility_deep): one width x height plane
    // for the terminal depth, then one per knot, stacked into a single GRAY f32
    // image of height * (slices + 1) rows.
    _profile_out = cvc::image(width, height * (prof_slices + 1), cvc::image::pixel_format::GRAY,
                              cvc::image::data_type::f32);
    prof_px = reinterpret_cast<float *>(_profile_out.data());
  } else {
    _profile_out = cvc::image();
  }

  // ---- CUDA backend ------------------------------------------------------
  // Opt-in: the default is backend::cpu, so nothing here runs for an existing
  // caller.  The device path covers the scope in raycaster_cuda.h; a scene
  // outside it falls back silently under backend::automatic and throws under
  // backend::cuda, so an explicit request never quietly costs a CPU march.  A
  // device-side failure (cvc::cuda_error) always falls back.
  _backend_used = backend::cpu;
  if (_backend != backend::cpu) {
    const char *reason = nullptr;
    if (!raycast_cuda_available())
      reason = "no usable CUDA device";
    else if (prep.size() > std::size_t(cuda_limits::max_volumes))
      reason = "more volumes than cuda_limits::max_volumes";
    else if (_settings.lights.size() > std::size_t(cuda_limits::max_lights))
      reason = "more lights than cuda_limits::max_lights";
    else if (_settings.cut_planes.size() > std::size_t(cuda_limits::max_cut_planes))
      reason = "more cut planes than cuda_limits::max_cut_planes";
    else
      for (const prepared_volume &p : prep)
        if (p.vs->isosurfaces.size() > std::size_t(cuda_limits::max_isosurfaces)) {
          reason = "more isosurfaces on one volume than cuda_limits::max_isosurfaces";
          break;
        }

    if (reason != nullptr) {
      if (_backend == backend::cuda)
        throw volren_error(std::string("render(): backend::cuda unusable -- ") + reason);
    } else {
      raycast_cuda_request req;
      req.cam = cam;
      req.volume_count = int(prep.size());

      // The request holds raw pointers into the baked LUTs, so they must
      // outlive the raycast_cuda() call below -- one owner per volume, kept
      // alive by this scope.
      std::vector<std::vector<float>> luts(prep.size());

      for (std::size_t v = 0; v < prep.size(); ++v) {
        const prepared_volume &p = prep[v];
        const volume_settings &vs = *p.vs;
        cuda_volume &cv = req.volumes[v];
        // The buffer stays valid for the call -- and stays identifiable for
        // the resident device cache -- through the pin.
        cv.data = p.grid.data;
        cv.pin = p.pin;
        cv.generation = _volume_generation[v];
        // The resident cache's whole invalidation rule rests on the pin
        // forcing copy-on-write: because the cache co-owns the block, any
        // write through the supported cvc::volume API detaches to a DIFFERENT
        // buffer, so a mutated volume misses by construction.
        //
        // That is true only for HOST-resident volumes.  When using_cuda() is
        // set, active_storage() hands back the CUDA unified block while
        // voxels::preWrite() still tests the separate host shared_array for
        // uniqueness -- our pin is invisible to that test, so a supported
        // write lands IN PLACE and the cache would keep serving pre-mutation
        // voxels.  Stamp a fresh generation every render for such volumes so
        // they are always treated as dirty.
        if (_volumes[v].using_cuda())
          cv.generation = next_content_generation(_ctx);
        cv.type = p.grid.type;
        cv.dimx = p.grid.dimx;
        cv.dimy = p.grid.dimy;
        cv.dimz = p.grid.dimz;
        cv.minb[0] = p.grid.minb.x;
        cv.minb[1] = p.grid.minb.y;
        cv.minb[2] = p.grid.minb.z;
        cv.span[0] = p.grid.span.x;
        cv.span[1] = p.grid.span.y;
        cv.span[2] = p.grid.span.z;
        cv.transformed = p.transformed;
        for (int i = 0; i < 16; ++i)
          cv.world_to_local[i] = p.world_to_local.m[i];

        // Flatten the baked LUT.  baked_transfer_function exposes no raw view,
        // but entry i IS sample() at the i-th uniform domain value (the
        // nearest-entry lookup round-trips exactly), so the table is
        // reconstructed without touching the public transfer_function header.
        if (!p.tf.empty()) {
          const std::size_t n = p.tf.size();
          const double lo = p.tf.domain_min();
          const double hi = p.tf.domain_max();
          std::vector<float> &lut = luts[v];
          lut.resize(n * 4);
          for (std::size_t i = 0; i < n; ++i) {
            const rgba_f c = p.tf.sample(lo + (hi - lo) * double(i) / double(n - 1));
            lut[i * 4 + 0] = c.r;
            lut[i * 4 + 1] = c.g;
            lut[i * 4 + 2] = c.b;
            lut[i * 4 + 3] = c.a;
          }
          cv.tf_active = true;
          cv.lut = lut.data();
          cv.lut_size = int(n);
          cv.tf_lo = lo;
          cv.tf_hi = hi;
        }

        cv.gradient_ramp_enabled = vs.gradient_ramp.enabled;
        cv.ramp0 = vs.gradient_ramp.ramp0;
        cv.ramp1 = vs.gradient_ramp.ramp1;
        cv.ramp2 = vs.gradient_ramp.ramp2;
        cv.gradient_plateau = vs.gradient_ramp.plateau;

        cv.isosurface_count = int(vs.isosurfaces.size());
        for (std::size_t i = 0; i < vs.isosurfaces.size(); ++i) {
          const isosurface &s = vs.isosurfaces[i];
          cv.isosurfaces[i].value = s.value;
          cv.isosurfaces[i].opacity = s.opacity;
          cv.isosurfaces[i].color[0] = s.color[0];
          cv.isosurfaces[i].color[1] = s.color[1];
          cv.isosurfaces[i].color[2] = s.color[2];
          cv.isosurfaces[i].shininess = s.shininess;
        }

        cv.shaded = vs.shaded;
        cv.unshaded = vs.unshaded;
        cv.window_enabled = vs.window_enabled;
        cv.window_min = vs.window_min;
        cv.window_max = vs.window_max;
        cv.ao_ok = p.ao_ok;
      }

      req.light_count = int(rs.lights.size());
      for (std::size_t i = 0; i < rs.lights.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
          req.lights[i].color[c] = rs.lights[i].color[c];
          req.lights[i].direction[c] = rs.lights[i].direction[c];
        }
      }
      req.cut_plane_count = int(rs.cut_planes.size());
      for (std::size_t i = 0; i < rs.cut_planes.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
          req.cut_planes[i].point[c] = rs.cut_planes[i].point[c];
          req.cut_planes[i].normal[c] = rs.cut_planes[i].normal[c];
        }
      }

      req.scene_min[0] = scene.minx;
      req.scene_min[1] = scene.miny;
      req.scene_min[2] = scene.minz;
      req.scene_max[0] = scene.maxx;
      req.scene_max[1] = scene.maxy;
      req.scene_max[2] = scene.maxz;
      req.steps = rs.steps;
      req.unit_step = unit_step;
      req.opacity_cutoff = rs.opacity_cutoff;
      req.depth_alpha_threshold = rs.depth_alpha_threshold;
      req.ambient = rs.ambient;
      req.two_sided = rs.two_sided_lighting;
      req.ambient_shaped = ambient_shaped;
      req.ambient_hemisphere = rs.ambient_hemisphere.enabled;
      for (int c = 0; c < 3; ++c) {
        req.ambient_sky[c] = rs.ambient_hemisphere.sky[c];
        req.ambient_ground[c] = rs.ambient_hemisphere.ground[c];
        req.ambient_up[c] = rs.ambient_hemisphere.up[c];
      }
      req.ao_strength = rs.ao.strength;
      req.ao_radius = rs.ao.radius;
      req.ao_samples = ao_samples;
      req.shading_gain = gain;
      req.specular = rs.specular;
      req.background[0] = rs.background[0];
      req.background[1] = rs.background[1];
      req.background[2] = rs.background[2];
      req.tf_shininess = defaults::shininess;
      req.supersample = supersample;

      // Deep-shadow profile capture: the device writes the same host image the
      // CPU marcher would have.  Only ever set on the light-view pass.
      req.profile_slices = prof_slices;
      req.profile_z_near = prof_z0;
      req.profile_dz = prof_dz;
      req.profile_out = prof_px;

      // The maps ride as HOST pointers into _shadow_depth, which outlives the
      // call; raycast_cuda stages them into one device allocation like `lut`.
      if (shadows.active) {
        req.shadow_map_count = int(shadows.maps.size());
        for (std::size_t i = 0; i < shadows.maps.size(); ++i) {
          const shadow_view &sv = *shadows.maps[i].view;
          cuda_shadow_map &cm = req.shadow_maps[i];
          for (int c = 0; c < 3; ++c) {
            cm.eye[c] = sv.eye[c];
            cm.right[c] = sv.right[c];
            cm.up[c] = sv.up[c];
            cm.forward[c] = sv.forward[c];
          }
          cm.parallel_scale = sv.parallel_scale;
          cm.texel_world = sv.texel_world;
          cm.width = sv.width;
          cm.height = sv.height;
          cm.light_index = sv.light_index;
          cm.depth = shadows.maps[i].depth;
          // A deep map rides as one more host raster, staged exactly like the
          // depth one; `profile` null keeps the kernel on the hard lookup.
          cm.profile = shadows.maps[i].profile;
          cm.slices = shadows.maps[i].profile != nullptr ? sv.slices : 0;
          cm.depth_min = sv.depth_min;
          cm.slice_dz = sv.slice_dz;
          // Both rasters go into the resident device cache.  The pin co-owns
          // the host images the same way cuda_volume::pin co-owns a voxel
          // block: cvc::image is refcounted copy-on-write, so while the cache
          // holds a copy the bytes cannot move under it and a rebuild -- which
          // always allocates fresh images -- lands on a different key.  The
          // fingerprint rides as the generation so the entry is invalidated by
          // content, not only by address, at zero cost.
          cm.generation = _shadow_key;
          cm.pin = std::make_shared<shadow_map_pin>(
              _shadow_depth[i], i < _shadow_profile.size() ? _shadow_profile[i] : cvc::image());
        }
        req.shadow_strength = shadows.strength;
        // The constant term is scene-scaled, not view-scaled, so it is folded
        // host-side and the kernel only adds the per-sample slope term.
        req.shadow_bias_constant = shadows.bias_scale * shadows.latch_quantum;
        req.shadow_slope_scale = shadows.slope_scale;
        // The filter's clamped half-width and its bias widening factor, both
        // frame constants, folded here so the kernel re-derives neither.  A
        // half-width of 0 keeps the device on the single-tap lookup.
        req.shadow_pcf_half = detail::pcf_half_width(shadows.pcf_radius, shadows.pcf_taps);
        req.shadow_pcf_radius = double(shadows.pcf_radius);
        // Same effective-radius rule as the CPU path (detail::shadow_bias):
        // taps == 1 is a single-tap lookup, so it must not widen the bias.
        req.shadow_pcf_widen =
            1.0 + 2.0 * double(detail::pcf_effective_radius(shadows.pcf_radius, shadows.pcf_taps));
      }

      try {
        P->out = raycast_cuda(raycast_cuda_cache_of(_ctx), req);
        _backend_used = backend::cuda;
        P->gpu = true;
        return P;
      } catch (const cvc::cuda_error &) {
        // A device-side failure is recoverable: fall through to the CPU march
        // (voxels.cpp uses the same catch-and-degrade contract).
        if (_backend == backend::cuda)
          throw;
        _backend_used = backend::cpu;
      } catch (const cvc::volren_error &) {
        // raycast_cuda validates the request itself and can reject a scene the
        // host-side scope check above accepted.  backend::automatic promises a
        // SILENT fallback, so only an explicit backend::cuda propagates.
        if (_backend == backend::cuda)
          throw;
        _backend_used = backend::cpu;
      }
    }
  }

  // The CPU march reached: pre-fill the profile it is about to write into (see
  // the allocation above for why this is not done before the backend split).
  if (prof_px != nullptr) {
    for (std::size_t i = 0; i < prof_plane; ++i)
      prof_px[i] = std::numeric_limits<float>::infinity();
    std::fill(prof_px + prof_plane, prof_px + prof_plane * std::size_t(prof_slices + 1), 0.f);
  }

  frame &out = P->out;
  out.color = cvc::image(width, height, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  out.depth = cvc::image(width, height, cvc::image::pixel_format::GRAY, cvc::image::data_type::f32);
  P->color_px = out.color.data();
  P->depth_px = reinterpret_cast<float *>(out.depth.data());
  P->pixels = std::size_t(width) * std::size_t(height);
  // A pass shows its frame before every ray has run: what is not rendered yet is clear (no
  // colour, no coverage, no depth) rather than whatever the allocation held.
  if (clear) {
    std::memset(P->color_px, 0, P->pixels * 4);
    std::fill(P->depth_px, P->depth_px + P->pixels, std::numeric_limits<float>::infinity());
  }

  const std::size_t nvol = prep.size();

  // Does ANY volume ask for a transfer-function sample?  An isosurface-only
  // scene has nothing for the march loop to composite, so it is skipped
  // wholesale below -- the hits still merge in through composite_hits_up_to.
  bool any_tf = false;
  for (const prepared_volume &p : prep)
    any_tf = any_tf || p.vs->shaded || p.vs->unshaded;

  P->scene = scene;
  P->unit_step = unit_step;
  P->ao_samples = ao_samples;
  P->ambient_shaped = ambient_shaped;
  P->flat_ambient = flat_ambient;
  P->gain = gain;
  P->shadows = std::move(shadows);
  P->nlights = nlights;
  P->prof_slices = prof_slices;
  P->prof_z0 = prof_z0;
  P->prof_dz = prof_dz;
  P->prof_plane = prof_plane;
  P->prof_px = prof_px;
  P->nvol = nvol;
  P->any_tf = any_tf;
  P->tiles_x = (width + defaults::tile_size - 1) / defaults::tile_size;
  P->tiles_y = (height + defaults::tile_size - 1) / defaults::tile_size;
  return P;
}

std::size_t raycaster::run_pass(pass_state &P, std::size_t budget, bool report,
                                const std::atomic<bool> *stop,
                                const std::chrono::steady_clock::time_point *deadline) {
  // The pass's resolved inputs, under the names the march below reads them by.
  const ray_generator &rays = P.rays;
  const int width = P.width;
  const int height = P.height;
  const std::vector<prepared_volume> &prep = P.prep;
  const cvc::bounding_box &scene = P.scene;
  const render_settings &rs = _settings;
  const double unit_step = P.unit_step;
  const int ao_samples = P.ao_samples;
  const bool ambient_shaped = P.ambient_shaped;
  const std::array<float, 3> &flat_ambient = P.flat_ambient;
  const float gain = P.gain;
  const shadow_context &shadows = P.shadows;
  const std::size_t nlights = P.nlights;
  const int prof_slices = P.prof_slices;
  const double prof_z0 = P.prof_z0;
  const double prof_dz = P.prof_dz;
  const std::size_t prof_plane = P.prof_plane;
  float *const prof_px = P.prof_px;
  unsigned char *const color_px = P.color_px;
  float *const depth_px = P.depth_px;
  const std::size_t nvol = P.nvol;
  const bool any_tf = P.any_tf;

  // Per-tile scratch, reused across the tile's rays: the spline-gradient
  // neighborhood cache (valid across rays -- it is keyed on the cell index)
  // and the per-ray last-cell tracker.
  struct iso_hit {
    double t;
    std::array<float, 3> color;
    float opacity;
  };
  // One volume this ray can actually reach, with the world-t window in which
  // it can contribute.  Built once per ray so the march loop never pays for a
  // volume the ray misses entirely -- see prepared_volume::cull_lo/cull_hi.
  struct active_volume {
    std::size_t index;
    double t_lo, t_hi; // clipped to the scene span, padded by one step
    vec3d lorg, ldir;  // the ray in this volume's local frame (t is preserved)
  };
  struct tile_scratch {
    std::vector<detail::spline_gradient_cache> spline;
    std::vector<std::array<std::int64_t, 3>> last_cell;
    std::vector<iso_hit> hits;
    std::vector<active_volume> active;
    // Per-light shadow visibility for the sample being shaded.  Sized once
    // per tile rather than kept as a fixed array so the CPU path's unbounded
    // light count survives; the shading sites never allocate.
    std::vector<float> vis;
  };
  // What one ray leaves behind: the ASSOCIATED (premultiplied) color it
  // accumulated, its opacity, and its latched eye-space depth.  The background
  // over-blend is deliberately NOT applied here -- see the resolve below.
  struct ray_result {
    float r, g, b, a;
    float depth;
  };

  // `prof` is this ray's slot in the pre-filled deep-shadow payload -- the
  // terminal depth, with knot k+1 at prof[(1 + k) * prof_plane] -- or null for
  // every ordinary render.
  const auto march_ray = [&](const ray &r, tile_scratch &scratch, ray_result &out, float *prof) {
    out.r = out.g = out.b = out.a = 0.f;
    out.depth = std::numeric_limits<float>::infinity();

    double t0 = 0.0, t1 = 0.0;
    const bool hit_scene = intersect_box(r, scene, t0, t1);

    // ---- Per-ray volume culling -------------------------------------------
    // Hoisted out of the march: each volume's [t_enter, t_exit] against ITS
    // box (through the model transform, exactly as the isosurface DDA already
    // does) is solved once, so a step visits only the volumes whose window
    // contains t instead of calling cell_index() on every volume at every
    // step and usually missing.  Pure work elimination: the cull box strictly
    // contains cell_index()'s acceptance region and the window is padded by a
    // step, so no sample that used to contribute can be skipped.
    scratch.active.clear();
    if (hit_scene) {
      for (std::size_t v = 0; v < nvol; ++v) {
        const prepared_volume &p = prep[v];
        active_volume a;
        a.index = v;
        a.lorg = p.to_local_point(r.origin);
        a.ldir = p.to_local_vector(r.direction); // unnormalized: t preserved
        const double lo[3] = {p.cull_lo.x, p.cull_lo.y, p.cull_lo.z};
        const double hi[3] = {p.cull_hi.x, p.cull_hi.y, p.cull_hi.z};
        double tv0 = 0.0, tv1 = 0.0;
        if (!intersect_slab(ray{a.lorg, a.ldir}, lo, hi, tv0, tv1))
          continue;
        tv0 = std::max(tv0, t0);
        tv1 = std::min(tv1, t1);
        if (!(tv0 <= tv1))
          continue;
        a.t_lo = tv0 - unit_step;
        a.t_hi = tv1 + unit_step;
        scratch.active.push_back(a);
      }
    }

    // A ray that reaches no volume composites nothing, so the loop below would
    // walk every step to produce exactly this: zero accumulation, depth +inf
    // (the resolve then over-blends the full residual transparency with the
    // background, exactly as it does for a ray that marched and hit nothing).
    if (scratch.active.empty())
      return;

    const vec3d view_vec = -r.direction; // toward the viewer, unit
    const double z_scale = dot(r.direction, rays.forward);

    float acc_r = 0.f, acc_g = 0.f, acc_b = 0.f, acc_a = 0.f;
    bool depth_set = false;

    // ---- deep-shadow profile capture state --------------------------------
    // Contributions reach composite() in non-decreasing t (the march loop is
    // monotone and composite_hits_up_to drains the hit stream ahead of each
    // step), so the profile streams out with a single forward cursor -- no
    // per-ray slice array on either backend, and each knot written exactly
    // once.  `prof_done` freezes it at the terminal depth.
    int prof_cursor = 0;
    bool prof_done = false;

    // Only the reachable volumes need resetting -- the rest are never visited
    // by this ray, so their tracker is never read.  (An isosurface-only scene
    // never runs the march loop at all, so it never reads them either.)
    if (any_tf)
      for (const active_volume &a : scratch.active)
        scratch.last_cell[a.index] = {-1, -1, -1};

    // Front-to-back associated-color compositing; also latches the depth map
    // the first time accumulated alpha crosses the threshold.
    const auto composite = [&](const std::array<float, 3> &c, float a, double t) {
      // The deep-shadow capture is written so that an ordinary render evaluates
      // NOTHING extra here: the light-space depth is computed inside the capture
      // branches, not hoisted above them.  `t * z_scale` rather than plain t so
      // the terminal depth below is the SAME expression frame::depth latches,
      // which is what lets an opaque occluder's deep lookup agree with the hard
      // map bit for bit.
      if (prof != nullptr && !prof_done) {
        // Every knot strictly in front of this contribution closes at the alpha
        // accumulated so far.
        const double zd = t * z_scale;
        while (prof_cursor < prof_slices && prof_z0 + double(prof_cursor + 1) * prof_dz < zd)
          prof[std::size_t(1 + prof_cursor++) * prof_plane] = acc_a;
      }
      const float pre = acc_a; // read before the update; used only when capturing
      const float ratio = a * (1.f - acc_a);
      acc_r += c[0] * ratio;
      acc_g += c[1] * ratio;
      acc_b += c[2] * ratio;
      acc_a += ratio;
      if (!depth_set && acc_a >= rs.depth_alpha_threshold) {
        out.depth = float(t * z_scale);
        depth_set = true;
      }
      if (prof != nullptr && !prof_done && acc_a >= rs.opacity_cutoff) {
        // The light ray is done here, at an EXACT depth.  Record it, and freeze
        // the remaining knots at the alpha from BEFORE this contribution: the
        // slices describe only what lies strictly in front of the terminal
        // depth, so a receiver ahead of an opaque occluder is never dimmed by
        // the interpolation ramping into the step.
        prof[0] = float(t * z_scale);
        while (prof_cursor < prof_slices)
          prof[std::size_t(1 + prof_cursor++) * prof_plane] = pre;
        prof_done = true;
      }
    };

    // ---- Isosurface hits: exact per-cell ray traversal ---------------------
    // The legacy tracer tested a cell only when a march SAMPLE landed in it,
    // so cells the ray merely clipped (traversal shorter than one step) were
    // skipped -- the famous black-speckle artifact, worse at finer grids.
    // Here every cell the ray actually crosses is enumerated with an
    // Amanatides-Woo DDA and MC-intersected exactly; the hits are then merged
    // into the compositing stream at their ray parameter, preserving the
    // front-to-back interleave with the transfer-function samples.
    scratch.hits.clear();

    // Insert keeping `hits` sorted by t, AFTER any equal-t entry.  That is
    // exactly the order the collect-then-stable_sort this replaces produced
    // (insertion sort and stable_sort agree on the unique stable ordering),
    // but it is available DURING collection, which is what lets the DDA below
    // ask "is everything nearer than this cell already opaque?".  Returns the
    // index the hit landed at.
    const auto push_hit = [&](const iso_hit &h) {
      std::size_t pos = scratch.hits.size();
      while (pos > 0 && scratch.hits[pos - 1].t > h.t)
        --pos;
      scratch.hits.insert(scratch.hits.begin() + std::ptrdiff_t(pos), h);
      return pos;
    };

    for (const active_volume &av : scratch.active) {
      const std::size_t v = av.index;
      const prepared_volume &p = prep[v];
      const volume_settings &vs = *p.vs;
      if (!p.any_iso)
        continue;

      // The local ray was solved for the cull test; vbox below sits a full
      // voxel inside the cull box, so a culled volume could not have produced
      // a DDA cell either.
      const vec3d lorg = av.lorg;
      const vec3d ldir = av.ldir; // unnormalized: t preserved
      const ray local_ray{lorg, ldir};

      // Clip the world-t range to this volume's local box.
      const cvc::bounding_box vbox(p.grid.minb.x, p.grid.minb.y, p.grid.minb.z,
                                   p.grid.minb.x + p.grid.span.x * double(p.grid.dimx - 1),
                                   p.grid.minb.y + p.grid.span.y * double(p.grid.dimy - 1),
                                   p.grid.minb.z + p.grid.span.z * double(p.grid.dimz - 1));
      double tv0 = 0.0, tv1 = 0.0;
      if (!intersect_box(local_ray, vbox, tv0, tv1))
        continue;
      tv0 = std::max(tv0, t0);
      tv1 = std::min(tv1, t1);
      if (!(tv0 <= tv1))
        continue;

      // Start half a hair inside so the entry cell resolves.
      const double t_start = tv0 + (tv1 - tv0) * 1e-9;
      std::int64_t idx[3];
      if (!p.grid.cell_index(lorg + ldir * t_start, idx))
        continue;

      const double ld[3] = {ldir.x, ldir.y, ldir.z};
      const double lmin[3] = {p.grid.minb.x, p.grid.minb.y, p.grid.minb.z};
      const double lspan[3] = {p.grid.span.x, p.grid.span.y, p.grid.span.z};
      const std::int64_t dims[3] = {p.grid.dimx, p.grid.dimy, p.grid.dimz};
      const double lorg_a[3] = {lorg.x, lorg.y, lorg.z};
      std::int64_t stepc[3];
      double t_max[3], t_delta[3];
      for (int a = 0; a < 3; ++a) {
        if (ld[a] > 0.0) {
          stepc[a] = 1;
          t_delta[a] = lspan[a] / ld[a];
          t_max[a] = ((lmin[a] + double(idx[a] + 1) * lspan[a]) - lorg_a[a]) / ld[a];
        } else if (ld[a] < 0.0) {
          stepc[a] = -1;
          t_delta[a] = -lspan[a] / ld[a];
          t_max[a] = ((lmin[a] + double(idx[a]) * lspan[a]) - lorg_a[a]) / ld[a];
        } else {
          stepc[a] = 0;
          t_delta[a] = std::numeric_limits<double>::infinity();
          t_max[a] = std::numeric_limits<double>::infinity();
        }
      }

      // ---- Occlusion cutoff for this walk ---------------------------------
      // Collection and compositing are separate phases, so the march loop's
      // opacity cutoff -- which bounds VISIBLE work -- cannot bound the DDA:
      // without this the ray walks every cell of every volume even when the
      // very first surface it crossed is opaque.  `hits` is kept sorted, so
      // the alpha the strictly-nearer hits will already have accumulated by
      // the time anything found from here on composites is just a forward scan
      // over that prefix, run with the exact recurrence composite() uses.
      // Once it reaches the cutoff, composite_hits_up_to would refuse every
      // remaining hit of this walk.  Alpha only ever grows (later volumes and
      // transfer-function samples add to it), so a prefix that saturates now
      // still saturates then.
      std::size_t sat_cursor = 0;
      float sat_alpha = 0.f;

      const std::int64_t max_cells = dims[0] + dims[1] + dims[2] + 3;
      double t_cell = tv0;
      for (std::int64_t n = 0; n < max_cells && t_cell <= tv1; ++n) {
        // Hits found from here on have t >= t_cell, so everything already
        // recorded strictly nearer than t_cell composites ahead of them.
        while (sat_cursor < scratch.hits.size() && scratch.hits[sat_cursor].t < t_cell) {
          const float a = scratch.hits[sat_cursor++].opacity;
          sat_alpha += a * (1.f - sat_alpha);
        }
        if (sat_alpha >= rs.opacity_cutoff)
          break;

        float vals[8];
        p.grid.corners(idx[0], idx[1], idx[2], vals);
        float min_val = vals[0], max_val = vals[0];
        for (int j = 1; j < 8; ++j) {
          min_val = std::min(min_val, vals[j]);
          max_val = std::max(max_val, vals[j]);
        }

        detail::mc_cell cell;
        bool cell_filled = false;
        for (const isosurface &surf : vs.isosurfaces) {
          if (surf.value < min_val || surf.value > max_val)
            continue;
          if (!cell_filled) {
            cell.id[0] = idx[0];
            cell.id[1] = idx[1];
            cell.id[2] = idx[2];
            cell.orig = p.grid.minb;
            cell.span = p.grid.span;
            cell.from_binary_corners(vals);
            cell_filled = true;
          }
          float w[3];
          double t_hit = 0.0;
          if (!detail::intersect_isosurface_in_cell(local_ray, float(surf.value), cell, w, t_hit))
            continue;
          if (t_hit < t0 || t_hit > tv1 + unit_step)
            continue;
          // One world hit point, used by the cut-plane test and the shadow
          // lookup alike (six flops once per accepted MC intersection).
          const vec3d hit_p = r.origin + r.direction * t_hit;
          if (!rs.cut_planes.empty() && culled_by_planes(rs.cut_planes, hit_p))
            continue;
          const vec3d grad = scratch.spline[v].evaluate(p.grid, idx, w);
          const vec3d normal = normalized(p.normal_to_world(grad));
          // The hit is shaded here, at collection time, and visibility depends
          // only on (p, N) -- never on accumulated alpha -- so the lookup
          // belongs here and composite_hits_up_to stays untouched.
          const float *vis = nullptr;
          if (shadows.active) {
            shadows.visibility(hit_p, normal, scratch.vis.data(), nlights);
            vis = scratch.vis.data();
          }
          // Ambient occlusion, in the volume's LOCAL frame: the cone marches a
          // signed distance field, and the hit point and the outward direction
          // are already local here (the DDA solved the ray there), so no
          // round trip through world space is needed or wanted.
          float ao_vis = 1.f;
          if (p.ao_ok)
            ao_vis =
                1.f - rs.ao.strength * detail::sdf_occlusion(p.grid, lorg + ldir * t_hit,
                                                             detail::local_outward(p.grid, grad),
                                                             surf.value, rs.ao.radius, ao_samples);
          const std::array<float, 3> amb =
              ambient_shaped
                  ? detail::ambient_scale(rs.ambient, rs.ambient_hemisphere, normal, ao_vis)
                  : flat_ambient;
          const std::array<float, 3> shaded =
              detail::blinn_phong(surf.color, normal, view_vec, rs.lights, rs.two_sided_lighting,
                                  amb, surf.shininess, gain, rs.specular, vis);
          if (push_hit({t_hit, shaded, surf.opacity}) < sat_cursor) {
            // The hit landed BEHIND the occlusion scan cursor, which the
            // walk's monotone t only allows if the cell solve returned a t a
            // hair below the cell's own entry parameter.  sat_alpha no longer
            // describes hits[0, sat_cursor), so rebuild it.
            sat_cursor = 0;
            sat_alpha = 0.f;
          }
        }

        // Advance to the neighboring cell across the nearest boundary.
        int axis = 0;
        if (t_max[1] < t_max[axis])
          axis = 1;
        if (t_max[2] < t_max[axis])
          axis = 2;
        t_cell = t_max[axis];
        idx[axis] += stepc[axis];
        if (idx[axis] < 0 || idx[axis] > dims[axis] - 2)
          break;
        t_max[axis] += t_delta[axis];
      }
    }
    // No sort here: push_hit already maintains the stable t order the
    // stable_sort this replaces produced, because the occlusion cutoff above
    // has to read the ordering while collection is still running.
    std::size_t hit_cursor = 0;

    const auto composite_hits_up_to = [&](double t_limit) {
      while (hit_cursor < scratch.hits.size() && scratch.hits[hit_cursor].t <= t_limit &&
             acc_a < rs.opacity_cutoff) {
        const iso_hit &h = scratch.hits[hit_cursor++];
        // An isosurface hit latches the depth map on its own -- the frame
        // contract is "first iso hit or first threshold-crossing sample,
        // whichever comes first".
        if (!depth_set) {
          out.depth = float(h.t * z_scale);
          depth_set = true;
        }
        composite(h.color, h.opacity, h.t);
      }
    };

    // An isosurface-only scene has nothing for the march loop to composite: its
    // body would run the window test, to_local_point and cell_index at every
    // one of `steps` samples and take neither transfer-function branch.
    // Skipping straight to the tail composites the same hits in the same order
    // against the same t limit, so the frame is byte-identical.
    if (any_tf) {
      for (double t = t0; t <= t1 && acc_a < rs.opacity_cutoff; t += unit_step) {
        composite_hits_up_to(t);
        const vec3d pnt = r.origin + r.direction * t;
        if (!rs.cut_planes.empty() && culled_by_planes(rs.cut_planes, pnt))
          continue;

        for (const active_volume &av : scratch.active) {
          // Skip the volumes whose slab window this step is outside of: the
          // to_local_point + cell_index below could only miss there.
          if (t < av.t_lo || t > av.t_hi)
            continue;
          const std::size_t v = av.index;
          const prepared_volume &p = prep[v];
          const volume_settings &vs = *p.vs;

          // Sample in volume-local space (the scene-graph model transform).
          const vec3d lpnt = p.to_local_point(pnt);
          std::int64_t idx[3];
          if (!p.grid.cell_index(lpnt, idx))
            continue;
          std::array<std::int64_t, 3> &last = scratch.last_cell[v];
          if (idx[0] == last[0] && idx[1] == last[1] && idx[2] == last[2])
            continue; // one contribution per cell (the volren sampling model)
          last = {idx[0], idx[1], idx[2]};

          float vals[8];
          float min_val = 0.f, max_val = 0.f;
          bool have_corners = false;
          const auto fetch_corners = [&] {
            if (have_corners)
              return;
            p.grid.corners(idx[0], idx[1], idx[2], vals);
            min_val = max_val = vals[0];
            for (int j = 1; j < 8; ++j) {
              min_val = std::min(min_val, vals[j]);
              max_val = std::max(max_val, vals[j]);
            }
            have_corners = true;
          };

          // (Isosurface hits were collected exactly by the DDA above and are
          // merged in by composite_hits_up_to.)

          // 2. Unshaded transfer function (legacy COL_DENSITY).
          if (vs.unshaded) {
            fetch_corners();
            const bool in_window = !vs.window_enabled || (double(min_val) <= vs.window_max &&
                                                          double(max_val) >= vs.window_min);
            if (in_window) {
              float w[3];
              p.grid.local_weights(lpnt, idx[0], idx[1], idx[2], w);
              const float den = detail::trilinear(w, vals);
              const rgba_f s = p.tf.sample(den);
              if (s.a > 0.f)
                composite({s.r, s.g, s.b}, s.a, t);
            }
          }

          // 3. Shaded transfer function (legacy RAY_CASTING).
          if (vs.shaded) {
            fetch_corners();
            float w[3];
            p.grid.local_weights(lpnt, idx[0], idx[1], idx[2], w);
            const float den = detail::trilinear(w, vals);
            if (vs.window_enabled && (double(den) < vs.window_min || double(den) > vs.window_max))
              continue;
            const vec3d grad = scratch.spline[v].evaluate(p.grid, idx, w);
            const rgba_f s = p.tf.sample(den);
            const float a = s.a * vs.gradient_ramp.factor(length(grad));
            if (a > 0.f) {
              const vec3d normal = normalized(p.normal_to_world(grad));
              const float *vis = nullptr;
              if (shadows.active) {
                shadows.visibility(pnt, normal, scratch.vis.data(), nlights);
                vis = scratch.vis.data();
              }
              // NO ambient-occlusion cone here: a shaded transfer-function
              // sample fires once per CELL ENTERED -- hundreds of times along a
              // ray, against one or two isosurface hits -- and "distance to the
              // surface" has no meaning for a medium with no surface.  The
              // hemisphere still applies; it costs a dot product.
              const std::array<float, 3> amb =
                  ambient_shaped
                      ? detail::ambient_scale(rs.ambient, rs.ambient_hemisphere, normal, 1.f)
                      : flat_ambient;
              const std::array<float, 3> shaded = detail::blinn_phong(
                  {s.r, s.g, s.b}, normal, view_vec, rs.lights, rs.two_sided_lighting, amb,
                  defaults::shininess, gain, rs.specular, vis);
              composite(shaded, a, t);
            }
          }
        }
      }
    }
    // Hits between the last sample and the exit point.
    composite_hits_up_to(t1);

    // The ray ended without saturating: every remaining knot sees the whole
    // accumulation.  (A ray that returned early above never got here and keeps
    // the pre-filled zeros, which is the same statement.)
    if (prof != nullptr && !prof_done)
      while (prof_cursor < prof_slices)
        prof[std::size_t(1 + prof_cursor++) * prof_plane] = acc_a;

    out.r = acc_r;
    out.g = acc_g;
    out.b = acc_b;
    out.a = acc_a;
  };

  // ---- Supersampled resolve ------------------------------------------------
  // `supersample` sub-samples per pixel EDGE on a REGULAR grid: offsets
  // ((i+0.5)/n, (j+0.5)/n), n^2 rays, no jitter.  Determinism is a documented
  // contract of this renderer (byte-identical across runs and thread counts),
  // and a fixed grid also makes the placement checkable: an n-supersampled
  // W x W render lands its rays on exactly the pixel centers of an
  // (n*W) x (n*W) single-sampled one, which is what pins the offsets in the
  // tests.  A rotated grid would resolve near-axis-aligned edges into more
  // levels for the same ray count, but it is not expressible as "the raster
  // you would have rendered", so the identity above -- the only cheap exact
  // check on sub-pixel placement -- would be gone.
  //
  // COLOR resolve, and why it is a plain unweighted mean of the STRAIGHT RGBA:
  // frame::color's RGB channel is the color you display -- the volume's
  // associated color already over-blended with the background -- so it is NOT
  // premultiplied by the alpha stored beside it (a missed ray carries the full
  // background color at alpha 0).  Multiplying it by alpha before averaging,
  // the reflex when a resolve is described as "premultiplied", would erase the
  // background contribution of every partially covered pixel: a pixel half
  // covered by an opaque red surface over a white background would resolve to
  // half red and half BLACK instead of half red and half white -- a dark fringe
  // around every silhouette on any non-black background.  Averaging the
  // resolved straight values is also exactly right rather than merely safe:
  // the over-blend `rgb + background * (1 - a)` is affine in (rgb, a), so a box
  // filter commutes with it -- resolving each sub-sample and averaging equals
  // averaging the associated colors and over-blending once.
  //
  // DEPTH resolve: the NEAREST finite sub-sample depth, never an average.  The
  // depth map exists to depth-test volume pixels against opaque scene geometry
  // per pixel (cvcGL's VolRenNode converts it to window z).  Averaging across a
  // silhouette invents a surface at a depth NO sub-sample saw -- halfway
  // between the foreground and the +inf background, i.e. behind the object --
  // so geometry passing between them would punch through the edge.  The
  // nearest hit is a depth some sub-sample actually measured, and it is the
  // conservative one: a pixel with any foreground coverage occludes at the
  // foreground's depth.  min is also order-independent, so the resolve cannot
  // become a determinism hazard.
  const int ss = P.ss;
  // Reciprocal taken in DOUBLE so the CUDA mirror can match it exactly:
  // raycast.cu is compiled with --use_fast_math, which routes float division
  // to an approximate reciprocal but leaves double division correctly rounded.
  const float inv_samples = float(1.0 / double(ss * ss));

  const auto render_ray = [&](int px, int py, tile_scratch &scratch) {
    unsigned char *cpx = color_px + (std::size_t(py) * width + px) * 4;
    float *dpx = depth_px + (std::size_t(py) * width + px);
    // The light pass forces supersample == 1, so a captured pixel owns exactly
    // one ray and one payload -- there is no resolve to define for a profile.
    float *prof = prof_px ? prof_px + std::size_t(py) * width + px : nullptr;

    float sum_r = 0.f, sum_g = 0.f, sum_b = 0.f, sum_a = 0.f;
    float nearest = std::numeric_limits<float>::infinity();

    for (int sj = 0; sj < ss; ++sj)
      for (int si = 0; si < ss; ++si) {
        ray_result rr;
        march_ray(rays.at(px, py, (double(si) + 0.5) / double(ss), (double(sj) + 0.5) / double(ss)),
                  scratch, rr, prof);
        // Over-blend the remaining transparency with the background (replaces
        // the legacy divide-by-alpha normalization of saturated rays), then
        // accumulate the resolved straight RGBA.
        const float rest = 1.f - rr.a;
        sum_r += rr.r + rs.background[0] * rest;
        sum_g += rr.g + rs.background[1] * rest;
        sum_b += rr.b + rs.background[2] * rest;
        sum_a += rr.a;
        if (rr.depth < nearest)
          nearest = rr.depth;
      }

    // ss == 1 scales by an exact 1.0f and mins one value against +inf, both
    // exact, so the single-sample path is bit-identical to the
    // pre-supersampling one.
    cpx[0] = to_byte(sum_r * inv_samples);
    cpx[1] = to_byte(sum_g * inv_samples);
    cpx[2] = to_byte(sum_b * inv_samples);
    cpx[3] = to_byte(sum_a * inv_samples);
    *dpx = nearest;
  };

  // Tile decomposition: disjoint pixel regions, so any scheduling order and
  // thread count produce byte-identical output.
  // Tile decomposition: disjoint pixel regions, so any scheduling order, thread count and step
  // budget produce byte-identical output.
  const int tile = defaults::tile_size;
  const int tiles_x = P.tiles_x;
  const int ntiles = P.tiles_x * P.tiles_y;

  struct rect {
    int x, y, w, h;
  };
  const auto tile_rect = [&](int tid) {
    const int tx = (tid % tiles_x) * tile;
    const int ty = (tid / tiles_x) * tile;
    return rect{tx, ty, std::min(tile, width - tx), std::min(tile, height - ty)};
  };
  const auto render_tile = [&](int tid, tile_scratch &scratch) {
    const rect r = tile_rect(tid);
    for (int py = r.y; py < r.y + r.h; ++py)
      for (int px = r.x; px < r.x + r.w; ++px)
        render_ray(px, py, scratch);
  };

  const auto make_scratch = [&] {
    tile_scratch s;
    s.spline.resize(nvol);
    s.last_cell.resize(nvol);
    s.active.reserve(nvol);
    s.vis.assign(nlights, 1.f);
    return s;
  };

  const auto stopped = [stop] { return stop != nullptr && stop->load(std::memory_order_relaxed); };
  const auto late = [deadline] {
    return deadline != nullptr && std::chrono::steady_clock::now() >= *deadline;
  };
  std::size_t left = budget == 0 ? std::numeric_limits<std::size_t>::max() : budget;
  const std::size_t before = P.rendered;

  // A pixel at a time from the cursor, finishing tiles as it goes: the whole march where there are
  // no threads to fan out to (or threads == 1), else only a tile an earlier step left part done.
  const auto serial = [&](bool finish_only) {
    tile_scratch scratch = make_scratch();
    while (left > 0 && P.next_tile < ntiles && !stopped()) {
      if (finish_only && P.tile_offset == 0)
        return;
      if (report)
        boost::this_thread::interruption_point();
      const rect r = tile_rect(P.next_tile);
      const std::size_t n = std::size_t(r.w) * std::size_t(r.h);
      while (P.tile_offset < n && left > 0) {
        render_ray(r.x + int(P.tile_offset % std::size_t(r.w)),
                   r.y + int(P.tile_offset / std::size_t(r.w)), scratch);
        ++P.tile_offset;
        ++P.rendered;
        --left;
        // A cancel or the deadline lands within a few rays, not a whole tile.
        if ((P.tile_offset & 15u) == 0 && (stopped() || late()))
          return;
      }
      if (P.tile_offset == n) {
        ++P.next_tile;
        P.tile_offset = 0;
        if (report)
          _ctx.threadProgress(double(P.next_tile) / double(ntiles));
      }
    }
  };

  if (_settings.threads == 1 || !cvc::threads_available()) {
    serial(false);
    return P.rendered - before;
  }

  serial(true);
  if (left == 0 || P.next_tile >= ntiles || stopped())
    return P.rendered - before;

  // Whole tiles across the pool: as many as the budget covers, at least one.
  const std::size_t tile_px = std::size_t(tile) * std::size_t(tile);
  const int want = budget == 0 ? ntiles - P.next_tile
                               : int(std::min<std::size_t>(std::max<std::size_t>(left / tile_px, 1),
                                                           std::size_t(ntiles - P.next_tile)));
  const int last = P.next_tile + want;
  if (!_pool && !_own_pool)
    _own_pool = std::make_unique<cvc::thread_pool>();
  cvc::thread_pool &pool = _pool ? *_pool : *_own_pool;
  const int max_par = int(_settings.threads); // 0 => whole pool
  std::atomic<bool> failed{false};
  std::exception_ptr first_error;
  std::mutex error_mutex;
  // Slabs keep interruption + progress responsive without throwing from
  // inside pool tasks.  A throwing tile (e.g. bad_alloc in make_scratch)
  // records the first exception and turns the remaining tiles into no-ops;
  // the orchestrator rethrows it -- an exception must never escape a pool
  // task.
  const int slab = std::max(1, int(pool.concurrency()) * 4);
  const int first = P.next_tile;
  for (int base = P.next_tile; base < last && !failed.load(std::memory_order_relaxed);
       base += slab) {
    if (report)
      boost::this_thread::interruption_point();
    if (stopped() || (base != first && late()))
      break;
    const int count = std::min(slab, last - base);
    pool.parallel_for(
        count,
        [&](int i) {
          if (failed.load(std::memory_order_relaxed))
            return;
          try {
            tile_scratch scratch = make_scratch();
            render_tile(base + i, scratch);
          } catch (...) {
            std::lock_guard<std::mutex> lock(error_mutex);
            if (!first_error)
              first_error = std::current_exception();
            failed.store(true, std::memory_order_relaxed);
          }
        },
        max_par);
    if (first_error)
      std::rethrow_exception(first_error);
    for (int t = base; t < base + count; ++t) {
      const rect r = tile_rect(t);
      P.rendered += std::size_t(r.w) * std::size_t(r.h);
    }
    P.next_tile = base + count;
    if (report)
      _ctx.threadProgress(double(P.next_tile) / double(ntiles));
  }
  return P.rendered - before;
}

// ---- render_pass --------------------------------------------------------------------------------

namespace {

const char *const kPhasePreview = "preview";
const char *const kPhaseRaycast = "raycast";
const char *const kPhaseDone = "done";
const char *const kPhaseCancelled = "cancelled";
const char *const kPhaseFailed = "failed";

// Lay a preview raster into the full one, both seeing the same frustum through pixel centres:
// colour bilinear (the RGBA is premultiplied, so it interpolates correctly), depth nearest (a depth
// interpolated across a silhouette is a depth nothing in the scene has).
void lay_preview(const frame &from, unsigned char *color, float *depth, int w, int h) {
  const int fw = from.color.width();
  const int fh = from.color.height();
  const unsigned char *src = from.color.data();
  const float *src_depth = reinterpret_cast<const float *>(from.depth.data());
  const double sx = double(fw) / double(w);
  const double sy = double(fh) / double(h);
  for (int y = 0; y < h; ++y) {
    const double v = (double(y) + 0.5) * sy - 0.5;
    const int vy = int(std::floor(v));
    const float fy = float(v - double(vy));
    const int y0 = std::clamp(vy, 0, fh - 1);
    const int y1 = std::clamp(vy + 1, 0, fh - 1);
    const int yn = std::clamp(int((double(y) + 0.5) * sy), 0, fh - 1);
    for (int x = 0; x < w; ++x) {
      const double u = (double(x) + 0.5) * sx - 0.5;
      const int ux = int(std::floor(u));
      const float fx = float(u - double(ux));
      const int x0 = std::clamp(ux, 0, fw - 1);
      const int x1 = std::clamp(ux + 1, 0, fw - 1);
      const unsigned char *a = src + (std::size_t(y0) * fw + x0) * 4;
      const unsigned char *b = src + (std::size_t(y0) * fw + x1) * 4;
      const unsigned char *c = src + (std::size_t(y1) * fw + x0) * 4;
      const unsigned char *d = src + (std::size_t(y1) * fw + x1) * 4;
      unsigned char *o = color + (std::size_t(y) * w + x) * 4;
      for (int k = 0; k < 4; ++k) {
        const float top = float(a[k]) + (float(b[k]) - float(a[k])) * fx;
        const float bottom = float(c[k]) + (float(d[k]) - float(c[k])) * fx;
        o[k] = static_cast<unsigned char>(
            std::lround(std::clamp(top + (bottom - top) * fy, 0.f, 255.f)));
      }
      const int xn = std::clamp(int((double(x) + 0.5) * sx), 0, fw - 1);
      depth[std::size_t(y) * w + x] = src_depth[std::size_t(yn) * fw + xn];
    }
  }
}

} // namespace

std::unique_ptr<render_pass> raycaster::begin_render(const pass_options &opt) {
  return std::unique_ptr<render_pass>(new render_pass(*this, opt));
}

render_pass::render_pass(raycaster &rc, const pass_options &opt) : _rc(rc) {
  _full = rc.prepare_pass(rc._camera, rc._settings.supersample, true);
  _backend = rc._backend_used;
  if (_full->gpu) {
    _preview_shown.store(true);
    _revision.store(1);
    finish(kPhaseDone);
    return;
  }
  const int k = std::clamp(opt.preview, 1, 64);
  if (k > 1) {
    // (Not `small`: windows.h defines that as `char`.)
    camera coarse = rc._camera;
    coarse.width = std::max(1, int(std::lround(double(coarse.width) / double(k))));
    coarse.height = std::max(1, int(std::lround(double(coarse.height) / double(k))));
    if (std::size_t(coarse.width) * std::size_t(coarse.height) < _full->pixels) {
      // The coarse look is for showing, not for measuring: one ray per pixel.
      _preview = rc.prepare_pass(coarse, 1, false);
      _factor = k;
    }
  }
  _total = _full->pixels + (_preview ? _preview->pixels : 0);
  if (!_preview)
    _preview_shown.store(true);
  _phase.store(_preview ? kPhasePreview : kPhaseRaycast);
  if (_total == 0)
    finish(kPhaseDone);
}

render_pass::~render_pass() = default;

void render_pass::finish(const char *phase) {
  _phase.store(phase);
  _done.store(true, std::memory_order_release);
}

bool render_pass::step(std::size_t budget) { return advance(budget, nullptr); }

bool render_pass::step_until(std::chrono::steady_clock::time_point deadline) {
  return advance(0, &deadline);
}

bool render_pass::advance(std::size_t budget,
                          const std::chrono::steady_clock::time_point *deadline) {
  if (_done.load(std::memory_order_acquire))
    return true;
  if (_stop.load(std::memory_order_relaxed)) {
    _cancelled.store(true);
    finish(kPhaseCancelled);
    return true;
  }
  try {
    std::size_t left = budget;
    std::size_t ran = 0; // this call's rays: a late call still marches at least one
    if (_preview) {
      const std::size_t n = _rc.run_pass(*_preview, left, false, &_stop, deadline);
      ran += n;
      _marched.fetch_add(n, std::memory_order_relaxed);
      if (_preview->rendered == _preview->pixels) {
        lay_preview(_preview->out, _full->color_px, _full->depth_px, _full->width, _full->height);
        _preview.reset();
        _preview_shown.store(true);
        _phase.store(kPhaseRaycast);
        _revision.fetch_add(1, std::memory_order_release);
      }
      if (budget != 0)
        left = left > n ? left - n : 0;
    }
    const bool late =
        ran > 0 && deadline != nullptr && std::chrono::steady_clock::now() >= *deadline;
    if (!_preview && (budget == 0 || left > 0) && !late && !_stop.load(std::memory_order_relaxed)) {
      const std::size_t n = _rc.run_pass(*_full, left, false, &_stop, deadline);
      _marched.fetch_add(n, std::memory_order_relaxed);
      if (n > 0)
        _revision.fetch_add(1, std::memory_order_release);
    }
  } catch (const std::exception &e) {
    _error = e.what();
    _failed.store(true);
    finish(kPhaseFailed);
    return true;
  } catch (...) {
    // cvc::volren_error is a boost::exception, not a std::exception.
    _error = "the raycast threw";
    _failed.store(true);
    finish(kPhaseFailed);
    return true;
  }
  if (_stop.load(std::memory_order_relaxed)) {
    _cancelled.store(true);
    finish(kPhaseCancelled);
    return true;
  }
  if (!_preview && _full->rendered == _full->pixels) {
    finish(kPhaseDone);
    return true;
  }
  return false;
}

bool render_pass::done() const { return _done.load(std::memory_order_acquire); }

void render_pass::cancel() { _stop.store(true, std::memory_order_relaxed); }

bool render_pass::cancelled() const { return _cancelled.load(); }

bool render_pass::failed() const { return _failed.load(); }

const char *render_pass::phase() const { return _phase.load(); }

double render_pass::progress() const {
  if (_done.load(std::memory_order_acquire))
    return 1.0;
  if (_total == 0)
    return 0.0;
  return std::min(1.0, double(_marched.load(std::memory_order_relaxed)) / double(_total));
}

std::string render_pass::status() const {
  if (_failed.load())
    return "raycast failed: " + _error;
  if (_cancelled.load())
    return "cancelled";
  if (_done.load(std::memory_order_acquire))
    return "raycast " + std::to_string(width()) + "x" + std::to_string(height());
  const int pct = int(progress() * 100.0);
  return std::string(phase()) + " " + std::to_string(pct) + "%";
}

const frame &render_pass::image() const { return _full->out; }

std::uint64_t render_pass::revision() const { return _revision.load(std::memory_order_acquire); }

bool render_pass::preview_shown() const { return _preview_shown.load(); }

int render_pass::width() const { return _full->width; }

int render_pass::height() const { return _full->height; }

frame render_pass::take() {
  if (!_done.load(std::memory_order_acquire) || _cancelled.load() || _failed.load())
    throw volren_error("render_pass::take(): the pass has not finished");
  return std::move(_full->out);
}

} // namespace volren
} // namespace cvc
