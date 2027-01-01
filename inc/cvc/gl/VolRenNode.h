// VolRenNode — drop-in scene node for the cvc::volren software raycaster.
//
// Renders one or more cvc::volume objects through cvc::volren::raycaster and
// composites the result into the VTK scene as a textured quad:
//
//  - COLOR: the raycast frame (RGBA8, PREMULTIPLIED -- the raycaster's internal
//    background is forced to black, so alpha carries all compositing) uploaded
//    verbatim and blended as it is, because bilinear interpolation is only linear
//    in premultiplied space (filtering straight alpha darkens every silhouette).
//    The quad renders in the OPAQUE layer, after everything else there, so the
//    scene shows through where the volume is thin.
//  - DEPTH: the frame's eye-space depth map goes in as an R32F texture and a
//    //VTK::Depth::Impl fragment replacement converts it to window z with the
//    live camera's near/far (pushed as uniforms every tick), so volume pixels
//    depth-test PER PIXEL against the opaque scene — geometry intersecting
//    the volume occludes it correctly.  A haze too thin to have a depth of its
//    own is tested where its line of sight enters the volumes' box.  The quad
//    draws a second time for its depth alone, where it covers half or more, so
//    that the translucent layer, drawn next, goes behind the volume by depth.
//  - TRANSFORM: the node's composed scene-graph world matrix (parent chain,
//    the standard `matrix`/position/rotation/scale keys) is multiplied into
//    each volume's volume_settings::model_transform before every raycast, so
//    the volume follows the scene graph like any other node.
//
// The raycast re-renders when the camera, node transform, or settings change —
// or every frame with setContinuous(true) — and is marched a few pixels at a
// time (a cvc::volren::render_pass).  Where there are threads it runs on a
// worker thread (one frame in flight, latest camera wins).  Where there are
// none (single-threaded wasm, or CVC_SLICED_THREADING=cooperative in the
// environment) tick() marches it for about volren.slice_ms of each frame, so a
// slow raycast never holds a frame up.  A raycast expected to take longer than
// a few of those slices first marches a coarse preview (volren.preview) that
// shows at once as a stand-in, then fills in the full raster over it; a newer
// camera stops that fill-in and starts again from a fresh preview.  The
// raycast's progress is published as job keys under "<node>.raycast" (busy,
// progress, phase, status, stats.work_ms; cvc/core/job_keys.h), for a progress
// bar.
//
// VIEWS: another renderer that draws the scene from a camera of its own (an
// Ariadne `viewport` widget, a thumbnail) gets a raycast of its own through
// viewProp(): its own camera, picture, depth map and quad, and its own job.
// The jobs, the node's own and every view's, share the node's raycaster on its
// worker thread, taking turns.
//
// Settings are state-tree-bound: the node owns a cvc::volren::state_settings
// at "<node state path>.volren" (renderer + per-volume settings; its
// camera/raster fields are ignored — the LIVE viewer camera drives those),
// plus "volren.resolution_scale", "volren.continuous", "volren.preview" and
// "volren.slice_ms" keys of its own.
//
// Usage (once per frame, before SceneRenderer::render()):
//     auto node = sg.getGraphicsRoot()->addGraphicsChild<cvc::gl::VolRenNode>("vol");
//     node->addVolume(sdf_volume, settings);
//     ... in the render loop: node->tick();
//
// ---------------------------------------------------------------------------
// WHY THIS DERIVES FROM GeometryNode AND NOT FROM VolumeNode
// ---------------------------------------------------------------------------
// The name says "volume", so VolumeNode looks like the obvious base.  It is
// not, because VolumeNode is not a general volume abstraction: it is a thin
// wrapper around vtkSmartVolumeMapper, i.e. VTK's OWN GPU raycaster.  Its
// whole job is to hand a vtkImageData plus transfer functions to VTK and let
// VTK render them.
//
// By the time this node draws, the rendering is already done: cvc::volren has
// produced a finished 2D RGBA image and a depth map on the CPU or in CUDA.
// There is nothing left for a volume mapper to consume.  What the node needs
// instead is exactly the machinery GeometryNode already has, and VolumeNode
// has none of:
//
//   - setTexture(img, zeroCopy) + texture_modified(): per-frame color upload
//     that ALIASES the cvc::image buffer instead of copying it;
//   - addFragmentShaderReplacement(): how the gl_FragDepth write and the
//     picture's own color are injected into VTK's shader;
//   - setShaderTexture(): binding the R32F depth map;
//   - updateVertices(): re-posing the quad across the camera frustum.
//
// Deriving from VolumeNode would mean inheriting a vtkVolume prop and a mapper
// that would then have to be actively suppressed, in exchange for nothing.
// The class models a volume, but its VTK-side representation is an image on a
// quad -- and a textured quad is a GeometryNode.
//
// KNOWN WART of that choice: public inheritance also exposes GeometryNode's
// mesh API -- setGeometry(), updateVertices(), updateColors(), setRenderMode()
// and friends -- which are meaningless here and will corrupt the quad if
// called.  They are NOT part of this node's contract; treat them as private.
// The clean alternatives both cost more than they are worth today: private
// inheritance breaks addGraphicsChild<T>(), which needs a public GraphicsNode
// for the shared_ptr conversion, and composition would mean duplicating the
// texture/shader plumbing listed above.
//
// What IS deliberately shared with VolumeNode is the settings encoding: the
// transfer function round-trips through the same "transfer_function.color" /
// ".opacity" flat-CSV state keys, so one editor drives either renderer.
#ifndef CVC_GL_VOLRENNODE_H
#define CVC_GL_VOLRENNODE_H

#include <atomic>
#include <condition_variable>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/VolumeLook.h>
#include <cvc/volren/raycaster.h>
#include <cvc/volren/state_settings.h>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class vtkActor;
class vtkObject;
class vtkRenderer;
class vtkTextureObject;

namespace cvc {
class job_keys;
namespace gl {

class VolRenNode : public GeometryNode {
public:
  VolRenNode(cvc::app &ctx, const std::string &statePath, const std::string &name);
  ~VolRenNode() override;

  // Volumes are shallow copies (buffers pinned during each raycast).
  // Settings changes go through the state tree (the source of truth).
  std::size_t addVolume(const cvc::volume &vol,
                        cvc::volren::volume_settings vs = cvc::volren::volume_settings());
  void clearVolumes();
  // Volume `index` becomes `vol` (a shallow copy, as addVolume's), its settings kept: a node that
  // follows its volume on the state tree takes each new one this way. Throws cvc::volren_error for
  // an index past the last.
  void setVolume(std::size_t index, const cvc::volume &vol);
  std::size_t volumeCount() const;
  cvc::volren::volume_settings volumeConfig(std::size_t index) const;
  void setVolumeConfig(std::size_t index, const cvc::volren::volume_settings &vs);
  cvc::volren::render_settings renderConfig() const;
  void setRenderConfig(const cvc::volren::render_settings &rs);

  // --- real-world units (map the rendered volume's world state to a regime) ---
  // A VolRenNode is a GraphicsNode, so it already inherits realDimensions() /
  // localPointToReal() / worldToLocal() for the node as a whole. These two add
  // the piece those cannot see: the per-volume model_transform between a volume's
  // OWN object/voxel coordinates and this node's local frame.
  //
  // volumePointToReal: a point in volume `index`'s object coordinates reported as
  // a real-world coordinate in the given regime — composing the volume's
  // model_transform (object -> node-local), this node's world transform (the
  // parent chain), and world_units (world -> canonical metres -> the display unit
  // m/km or ft/mi). So a voxel/feature location in a digital-twin volume reads
  // out in true metres/kilometres/miles.
  //
  // volumeRealDimensions: the real-world size of volume `index` — the extents of
  // its object bounding box taken through the same chain, three axes sharing one
  // unit. "How big, in the real world, is the volume the raycaster is drawing."
  //
  // Both throw cvc::index_out_of_bounds if `index` is not a registered volume.
  cvc::world_units::coordinate volumePointToReal(std::size_t index, double ox, double oy, double oz,
                                                 const cvc::world_units &units) const;
  cvc::world_units::coordinate volumeRealDimensions(std::size_t index,
                                                    const cvc::world_units &units) const;

  // Raycast raster = viewport * scale, clamped to
  // [MinResolutionScale, MaxResolutionScale]; the quad rescales to fill the
  // viewport either way.  The main performance knob.  State key:
  // volren.resolution_scale.
  //
  // Above 1.0 it is an anti-aliasing knob too: the quad's texture filter is
  // bilinear, so a 2x raster lands exactly four texels under each screen pixel
  // and the two bilinear taps average all four (a screen pixel center falls on
  // the midpoint between texel centers, weights 0.5/0.5 in both axes) -- an
  // exact 2x2 box downsample.  That is why MaxResolutionScale is 2.0 and not
  // more: at 3x, bilinear still reads 4 of the 9 texels under the pixel, so a
  // third of the rays paid for would be discarded.  Past 2x, supersample is
  // the knob that averages every ray it casts.
  //
  // Distinct from render_settings::supersample, the EDGE-QUALITY knob, which
  // this node carries through the state tree like every other renderer
  // setting: scale trades output resolution for latency (below 1.0 everything,
  // edges included, gets blurrier), supersampling spends n^2 rays per pixel to
  // anti-alias silhouettes at whatever raster the scale picked.  Both are
  // priced in rays and they compose -- see docs/VOLREN_API.md.
  static constexpr double MinResolutionScale = 0.05;
  static constexpr double MaxResolutionScale = 2.0;
  void setResolutionScale(double scale);
  double resolutionScale() const;

  // Thin accessors for the renderer settings a UI reaches for; each one is a
  // read-modify-write of renderConfig() and therefore goes through the
  // embedded state_settings (the source of truth) exactly like a full
  // setRenderConfig() would.
  //
  // Anti-aliasing: n x n rays per pixel, n^2 x the cost, output size
  // unchanged.  Must be in [1, cvc::volren::limits::max_supersample] --
  // render() rejects anything else rather than silently clamping, so a bad
  // value throws on the worker thread and the node keeps the previous frame.
  void setSupersample(int n);
  int supersample() const;

  // Volumetric shadows.  Off by default; enabling costs one extra light-view
  // raycast per casting light, CACHED across camera motion (the fingerprint
  // excludes the camera), so orbiting is free and a scene change pays one
  // rebuild frame.  The volume shadows itself and the other registered
  // volumes; it does not yet cast onto cvcGL scene geometry (docs/VOLREN_API.md
  // spells out the two VTK-side blockers).
  void setShadowsEnabled(bool on);
  bool shadowsEnabled() const;
  cvc::volren::shadow_settings shadowConfig() const;
  void setShadowConfig(const cvc::volren::shadow_settings &ss);

  // What one light-view texel stores, and therefore what a shadow can say.
  // hard (the default) is one depth: every occluder is opaque and every shadow
  // is binary.  deep is a transmittance profile, so a translucent occluder
  // casts a partial shadow and stacked occluders multiply -- at
  // `deepShadowSlices() + 1` floats per texel per casting light on the host AND
  // the device (17.8 MB at the shipped 512^2 x 16), which is why it is opt-in.
  // An OPAQUE occluder renders identically in either mode, by construction.
  void setShadowMode(cvc::volren::shadow_mode m);
  cvc::volren::shadow_mode shadowMode() const;
  // Knots in that profile; clamped by state_settings into
  // [limits::min_shadow_depth_slices, limits::max_shadow_depth_slices] and
  // ignored in hard mode.  Memory is linear in it.
  void setDeepShadowSlices(int slices);
  int deepShadowSlices() const;

  // Percentage-closer filtering, the SOFTNESS knob, orthogonal to the mode
  // above (either representation can be filtered).  `radiusTexels` sets the
  // penumbra WIDTH in light-map texels -- 0, the default, is the single-tap
  // comparison the renderer has always taken, evaluated bit for bit -- and
  // `taps` sets how many levels that band resolves into, at taps^2 texel reads
  // per shaded sample (each of them TWO loads in deep mode).  Both are clamped
  // by state_settings; taps is inert at radius 0.  Set as a PAIR because a tap
  // count with no radius does nothing and a radius with one tap is not a
  // filter, so the two are one decision.
  void setSoftShadows(float radiusTexels, int taps);
  float softShadowRadius() const;
  int softShadowTaps() const;

  // ---- the ambient/lighting rig ------------------------------------------
  // All of these are read-modify-writes of renderConfig() like the shadow
  // accessors above, and all of them are neutral at their defaults.
  //
  // NAMING, deliberately not setAmbient/setSpecular: GeometryNode already owns
  // those names for the QUAD's VTK material (the constructor sets ambient 1 /
  // specular 0 to show the raycast image unlit), and overloading them here
  // would silently give one call site two meanings.  These knobs belong to the
  // raycaster's shading model, not to the polygon the frame is pasted on.

  // The flat ambient constant added to every sample.  It is also the ceiling on
  // what the two knobs below can do: the hemisphere only TINTS this term and
  // occlusion only ATTENUATES it, so at ambient 0 -- the renderer's own default
  // -- both are invisible by arithmetic rather than by being switched off.
  void setAmbientLevel(float a);
  float ambientLevel() const;

  // Shape that constant by a sky/ground hemisphere mixed by the sample's own
  // normal.  Neutral with both colours white for any normal, so enabling it
  // with the defaults changes no pixel.
  cvc::volren::hemisphere_ambient hemisphereConfig() const;
  void setHemisphereConfig(const cvc::volren::hemisphere_ambient &h);

  // SDF cone-traced ambient occlusion.  Applies to isosurface hits on volumes
  // whose volumeConfig(i).distance_field is set; strength 0 (the default)
  // skips the cone entirely.
  cvc::volren::ao_settings occlusionConfig() const;
  void setOcclusionConfig(const cvc::volren::ao_settings &ao);

  // Output gain over the whole shaded colour (the legacy 0.9 damping, which
  // also scales ambient) and the scene-level specular reflectance multiplying
  // every light's highlight (1.0 is the legacy no-material-term expression).
  // Neither is range-checked here for the same reason state_settings does not
  // check them: a gain above 1 is an exposure choice the per-channel clamp
  // already handles.
  void setShadingGain(float g);
  float shadingGain() const;
  void setSpecularLevel(float s);
  float specularLevel() const;

  // Announce that a registered volume's voxels changed UNDER THE SAME BUFFER
  // (an in-place write through the unchecked legacy voxels::data_ptr()).  The
  // node re-copies its volumes into the raycaster every raycast, so every
  // write through the supported cvc::volume API copy-on-writes and needs no
  // announcement; this is the escape hatch for the one case that does not.
  //
  // Deferred, not immediate: the raycaster lives on the worker thread, so this
  // only arms a flag that the worker consumes after re-registering the volumes
  // and before marching.  It drops the CUDA resident blocks AND (through the
  // content generation those blocks are stamped with) the cached shadow maps.
  void invalidateVolumeData();

  // Re-raycast every tick instead of only when camera/transform/settings
  // change.  State key: volren.continuous.
  void setContinuous(bool on);
  bool continuous() const;

  // The preview a raycast marches first, as its linear factor: the full
  // raster divided by it on each side, shown scaled up until the full raster's
  // pixels replace it.  0 (the default) picks one from the measured cost of
  // the last raycasts, aiming the preview at about one slice (cooperative) or
  // 30 ms (threaded), and none when the whole raycast takes less than three
  // times that; 1 never previews; 2..32 always previews at that factor.
  // State key: volren.preview.
  void setPreview(int factor);
  int preview() const;

  // Cooperative marching only: the wall time tick() gives the raycast each
  // frame, in ms (default 10, clamped to [1, 100]).  State key: volren.slice_ms.
  void setSliceMs(double ms);
  double sliceMs() const;

  // Whether tick() marches the raycast on the owner thread (no worker thread:
  // single-threaded wasm, or CVC_SLICED_THREADING=cooperative at construction).
  bool cooperative() const;

  // Which raycaster backend to ask for.  Defaults to the raycaster's own
  // default (CPU); backend::automatic uses CUDA when the device and the scene
  // both allow it and silently falls back otherwise.
  void setBackend(cvc::volren::backend b);
  cvc::volren::backend backendUsed() const;

  // Call once per frame BEFORE the viewer's render(): snapshots the live
  // camera + composed world transform, refreshes the depth-conversion
  // uniforms, and (a)synchronously raycasts when needed.  Returns true when a
  // freshly raycast frame was applied to the quad since the previous tick.
  bool tick();

  // True when the frame ON SCREEN was raycast from the current camera,
  // transform and settings, and no further raycast is pending -- in the node's
  // own renderer and in every view that drew it since the last tick() or has a
  // raycast in flight (viewProp).  Updated by tick() and viewProp().  Poll this
  // before capturing a frame: "no new frame this tick" is ambiguous between
  // settled and still-working, and under load the latter is what you get.
  bool converged() const {
    return m_converged.load(std::memory_order_relaxed) &&
           m_viewsConverged.load(std::memory_order_relaxed);
  }

  // ---- views: other renderers that draw this node --------------------------
  // This node as `view` draws it (a view of the scene from a camera of its own:
  // Ariadne's `viewport` widget): a quad of its own showing a raycast of its
  // own, made for `view`'s active camera at `view`'s size times
  // resolutionScale(), depth-tested against what `view` draws with that
  // camera's near and far (read at each draw).  Each view has its own camera,
  // picture, depth map, quad and job; the jobs share this node's raycaster (one
  // thread pool, its cached shadow maps, the app's CUDA device cache) on its
  // worker thread, taking turns, so a view's job never replaces another's.
  //
  // A view raycasts again only when its camera or size, this node's transform
  // or clip planes, or the settings change (every call, with continuous()),
  // and never while it is hidden (vtkRenderer::GetDraw() off) or this node is.
  // Call it each time `view` draws -- a mirror filter does
  // (Viewport::setMirrorFilter) -- so a view that draws less often (a
  // throttled one, Viewport::setRefreshHz) raycasts less often too.
  //
  // Null until the view's first raycast lands (its picture then shows from the
  // next call), and before the node has a volume.  It lives until
  // releaseViewProp(view), or until `view` is gone, which the next tick() or
  // viewProp() notices.  Owner thread.
  //
  // `look` restyles the volume in that view only (VolumeLook.h): the view's
  // raycast takes the node's settings with the look applied to each volume's
  // transfer function -- the view's own transfer function lowered over that
  // volume's range (its isocontours become the volume's isosurfaces, as the
  // node's tf_binding lowers them), then one colour (the isosurfaces' too),
  // then every opacity scaled (the isosurfaces' too).  A change of look
  // raycasts the view again.  The volumes are the node's: nothing is copied.
  // Null or empty: the node's own look.
  vtkActor *viewProp(vtkRenderer *view, const VolumeLook *look = nullptr);
  void releaseViewProp(vtkRenderer *view);

  // How many views hold a prop now (owner thread).
  std::size_t viewCount() const;
  // One view's raycasts, for tests and readouts: `launched` jobs submitted (or
  // run inline on single-threaded wasm), `applied` frames shown, the raster of
  // the last one, and whether what it shows matches its live camera with
  // nothing in flight.  False when `view` holds no prop.  Owner thread.
  struct view_stats {
    std::uint64_t launched = 0;
    std::uint64_t applied = 0;
    int width = 0, height = 0;
    bool converged = false;
  };
  bool viewStats(vtkRenderer *view, view_stats &out) const;

  // Perf/testing introspection.  lastRenderSeconds is the last raycast's, in
  // any renderer; framesRendered counts the frames applied in the node's own
  // renderer (a view's are in viewStats).
  double lastRenderSeconds() const { return m_lastRenderSeconds.load(); }
  std::uint64_t framesRendered() const { return m_framesRendered.load(); }
  // Raster of the last APPLIED frame, 0 before the first one.  This is the
  // authoritative ray count for a readout: viewport * resolutionScale()
  // rounded and floored the way buildSnapshot() does it, not re-derived.
  int raycastWidth() const { return m_appliedW; }  // owner thread
  int raycastHeight() const { return m_appliedH; } // owner thread

  // Union of the registered volumes' boxes under their model transforms
  // (this node's own scene transform is applied by the scene graph).
  cvc::bounding_box getBoundingBox() const override;

  // Clip planes: 8, what the CUDA backend takes (cuda_limits::max_cut_planes;
  // more falls back to the CPU raycaster).
  int maxClipPlanes() const override { return 8; }

protected:
  // The quad is glued to the raycast camera pose, not the scene transform;
  // the scene transform instead feeds the raycaster's model matrices.
  void applyTransformToVTK() override;
  void handleStateChanged(const std::string &childState) override;
  // Clip planes clip the VOLUME: they become the raycaster's cut planes (world
  // space, the same keep side), on top of any in its own render settings. They
  // never reach the quad's mapper -- the quad is a camera-facing billboard, and
  // clipping it would cut the picture, not the volume.
  void applyClipPlanes(vtkPlaneCollection *planes) override;

private:
  struct snapshot; // camera + composed matrix + settings for one raycast
  struct worker;
  struct view_quad; // a view's quad, picture, depth map and raycast identity (viewProp)

  void seedOwnState();
  // Owner thread; false when not renderable yet. `ren` is the renderer whose camera and size the
  // raycast is for, `view` its id (0 the node's own renderer), `look` a view's restyling.
  bool buildSnapshot(snapshot &out, vtkRenderer *ren, std::uint64_t view,
                     const VolumeLook *look = nullptr);
  // Owner thread. `final`: the finished frame (counted), else a raycast's picture so far.
  void applyFrame(const cvc::volren::frame &f, const snapshot &snap, bool final);
  void applyViewFrame(const cvc::volren::frame &f, const snapshot &snap, bool final);
  void poseQuad(const snapshot &snap); // owner thread; every tick, hugs the live camera
  void pushDepthUniforms();            // owner thread, every tick
  void ensureQuad();
  void launchOrRun(const snapshot &snap);
  // A raycast's picture reached the owner thread: `final` the finished frame, else a pass's frame
  // so far (its preview, filling in). Owner thread.
  void landFrame(const cvc::volren::frame &f, const snapshot &snap, bool final);
  void publishJob();           // owner thread, every tick: the raycast job keys
  void pruneViews();           // owner thread: the views whose renderer is gone go
  void updateViewsConverged(); // owner thread: m_viewsConverged from the views
  static void onViewShader(vtkObject *caller, unsigned long, void *clientData, void *callData);

  mutable std::mutex m_configMutex;                         // guards m_snapshotSettings + m_volumes
  cvc::volren::state_settings::snapshot m_snapshotSettings; // settings source of truth
  std::vector<cvc::volume> m_volumes;
  std::unique_ptr<cvc::volren::state_settings> m_stateSettings;
  std::uint64_t m_settingsVersion = 0; // bumped on every settings/volume change

  std::unique_ptr<worker> m_worker; // owns the raycaster + render thread
  std::atomic<double> m_lastRenderSeconds{0.0};
  std::atomic<std::uint64_t> m_framesRendered{0};

  double m_resolutionScale = 0.5;
  bool m_continuous = false;
  int m_preview = 0;                        // volren.preview: 0 automatic, 1 never, else the factor
  double m_sliceMs = 10.0;                  // volren.slice_ms: cooperative marching per frame
  std::unique_ptr<cvc::job_keys> m_jobKeys; // "<node>.raycast": busy, progress, phase, status
  bool m_jobShown = false;                  // the keys say busy
  // The node's own renderer's last submitted raycast, to tell a camera that moved on while it runs.
  std::unique_ptr<snapshot> m_launched;
  std::atomic<int> m_backendUsed{0}; // cvc::volren::backend ordinal of the last frame
  std::atomic<bool> m_converged{false};

  // Last-applied raycast identity (owner thread only).
  std::uint64_t m_appliedVersion = ~0ull;
  std::array<double, 16> m_appliedMatrix{};
  std::array<double, 11> m_appliedCamera{}; // eye3 focal3 up3 fov scale
  int m_appliedW = 0, m_appliedH = 0;
  std::vector<double> m_appliedClip; // the scene clip planes of the last frame

  vtkSmartPointer<vtkPlaneCollection> m_sceneClip; // from applyClipPlanes (owner thread)

  // GL-side resources (owner thread only).
  cvc::image m_colorImage; // persistent aliased texture buffer
  vtkSmartPointer<vtkTextureObject> m_depthTexture;
  vtkSmartPointer<vtkTextureObject>
      m_colorTexObj; // raycast RGBA, sampled by our shader (wasm-safe)
  bool m_quadReady = false;
  bool m_frameAppliedSinceTick = false;

  // The views (viewProp), owner thread only. Ids are never reused: a job of a view that went lands
  // with an id no view has.
  std::vector<std::unique_ptr<view_quad>> m_views;
  std::uint64_t m_nextViewId = 1;
  std::atomic<bool> m_viewsConverged{true};
};

} // namespace gl
} // namespace cvc

#endif // CVC_GL_VOLRENNODE_H
