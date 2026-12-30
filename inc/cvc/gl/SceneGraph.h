#ifndef SCENEGRAPH_H
#define SCENEGRAPH_H

#include <atomic>
#include <boost/signals2.hpp>
#include <cstdint>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/volume/bounding_box.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <vtkSmartPointer.h>

class vtkRenderer;
class vtkMultiVolume;
class vtkRenderPass;
class vtkShadowMapBakerPass;
class vtkTexture;

namespace cvc {
class app;
class geometry;
class volume;
class state;
namespace lod {
struct view_params;
}
namespace gl {
class state_publisher;
class ShadowSettings;
class LightNode;

class SceneNode;
class SceneEventSink;
class NullGraphicNode;
class GridNode;
class AxisNode;
class BBoxNode;
class LodGraphicsNode;
struct lod_stats;

class SceneGraph {
public:
  // Run this scene under a HOST-provided cvc::app so its scene state lives in the
  // host's state tree (cvc::state::instance(ctx)), sharing one context with
  // Python / the host. There is no default (singleton) ctor: every scene names
  // the app it runs under. `ctx` must outlive this SceneGraph.
  SceneGraph(cvc::app &ctx, const std::string &statePrefix = "cvcgl");

  ~SceneGraph();

  // Get the state prefix for this scene graph
  std::string getStatePrefix() const { return m_statePrefix; }

  // The app whose state tree / thread pool this scene runs under. A viewer's
  // CameraController roots its state in this same tree so it shares the scene's
  // reactive state graph.
  cvc::app &appContext() const { return m_ctx; }

  // This scene's state publisher — GraphicsNode poses publish through it so state
  // writes are coalesced off the render path (see state_publisher). Owned by the
  // scene and running under appContext(); never a process-wide singleton.
  cvc::gl::state_publisher &publisher() { return *m_publisher; }

  // A weak handle on this scene's lifetime, for the node back-pointers.
  //
  // Nodes can outlive the scene: removeGraphics() drops the scene's reference
  // but a caller (a Python proxy, a local shared_ptr) may still hold one, and
  // that node's raw SceneGraph* would then outlive what it points at. ~SceneGraph
  // resets this token, so every node — attached or long since removed — reads
  // SceneNode::getSceneGraph() == nullptr instead of dereferencing a freed scene
  // (and, through it, a freed publisher mutex). See SceneNode::setSceneGraph.
  std::weak_ptr<void> aliveToken() const { return m_alive; }

  // The event queue / render flag / owner thread behind postEvent,
  // postEventCoalesced, processEvents, requestRender and onOwnerThread, as a
  // shared object a producer thread can hold while it posts: it outlives this
  // scene for as long as someone holds it, and refuses posts once ~SceneGraph
  // has closed it. Nodes reach it through SceneNode::sceneEvents().
  std::shared_ptr<SceneEventSink> eventSink() const { return m_events; }

  // The shadow passes go with the scene: they leave the old renderer (GL objects
  // freed against its window) and, with shadows on, are rebuilt on the new one.
  void setRenderer(vtkRenderer *renderer);

  // ── lighting ──────────────────────────────────────────────────────────────
  // Lighting used to be entirely the host's business: nothing below the
  // renderer could touch it, so a scene had no way to say "this is an
  // afternoon" and a script had no way at all. Lights live here rather than on
  // the renderer so they SURVIVE setRenderer — the scene owns its lighting and
  // re-applies it to whatever renderer it is attached to, including a second
  // one.
  //
  // DIRECTIONAL — a sun, described the way you actually think about one:
  // azimuth (seen from above the sun sits toward (sin a, -cos a): 0 toward -Y,
  // shining toward +Y, 90 toward +X, growing counter-clockwise) and elevation
  // (degrees above the horizon). Returns an id for later edits.
  //
  // SHADOW COST, and why you may want a spot instead: VTK bakes a directional
  // light's shadow map with a PARALLEL projection fitted to the WHOLE scene
  // bounding box (vtkShadowMapBakerPass::BuildCameraLight — parallelScale =
  // max(bboxWidth, bboxHeight)/2). One map is therefore stretched across
  // everything in the scene, so a big scene with small detail gets a handful of
  // shadow texels per object and the shadows read as mush. A wide sky dome or a
  // distant billboard silently makes every shadow in the scene worse.
  int addDirectionalLight(double azimuthDeg, double elevationDeg, double r = 1.0, double g = 1.0,
                          double b = 1.0, double intensity = 1.0);
  void setLightDirection(int id, double azimuthDeg, double elevationDeg);

  // SPOT — a positional light at (x, y, z) aimed at (tx, ty, tz), limited to a
  // cone. This is the one that gives crisp shadows: VTK bakes a spot's shadow
  // map with a PERSPECTIVE projection whose view angle is the cone, so the map's
  // texels land only inside the lit cone instead of being spread over the scene.
  // Narrow the cone at a subject and the shadow sharpens accordingly.
  //
  // coneDeg is the half-angle and MUST stay below 90: VTK's
  // LightCreatesShadow() drops any positional light with cone >= 90 from the
  // bake entirely, so a "cone" of 90+ silently means no shadow at all. Values
  // are clamped into (0, 89.5] for you.
  int addSpotLight(double x, double y, double z, double tx, double ty, double tz,
                   double coneDeg = 30.0, double r = 1.0, double g = 1.0, double b = 1.0,
                   double intensity = 1.0);
  // FILL — a positional light that deliberately casts NO shadow, for lighting
  // the environment beyond the rig's cones (open water, sky, distant scenery).
  //
  // It works by turning VTK's shadow rule into a feature: LightCreatesShadow()
  // drops any positional light whose cone reaches 90 degrees, so a wide fill is
  // free in the shadow bake. This is the one place a cone >= 90 is correct, and
  // why addSpotLight() clamps below 90 while this does not.
  //
  // Needed because a rig of tight cones leaves everything outside them
  // completely unlit — which is invisible on matte ground but obvious on water,
  // where the specular highlight simply vanishes at grazing view angles because
  // the water it would land on receives no light at all.
  int addFillLight(double x, double y, double z, double tx, double ty, double tz, double r = 1.0,
                   double g = 1.0, double b = 1.0, double intensity = 0.25);

  void setLightPosition(int id, double x, double y, double z);
  void setLightTarget(int id, double tx, double ty, double tz);
  void setLightCone(int id, double coneDeg);

  // BATCHING. Every add/remove/set below rebuilds the renderer's entire light
  // set (VTK gives no way to mutate one light in place), and each rebuild makes
  // the shadow baker re-bake a full-resolution map per casting light. A rig that
  // replaces 14 lights therefore pays ~14x14 light rebuilds and a shadow storm —
  // which is a multi-second freeze, not a hitch.
  //
  // Wrap a batch of light edits in these and the rebuild happens ONCE at the
  // end. Nested begins are counted, so callers can compose safely.
  // A LightNode changed and the renderer's light set must be rebuilt. Called by
  // LightNode itself; honours the batch below, so moving a whole rig is one
  // rebuild.
  // Add a LIGHT as a scene-graph node. This is the way to make a light — it is
  // registered like any other node, so it appears in the hierarchy, can be
  // parented (parent it to a vehicle and the lamp rides along), carries its own
  // state, and is switched off by hiding it.
  std::shared_ptr<cvc::gl::LightNode> addLight(const std::string &name);

  void lightsChanged();

  void beginLightBatch();
  void endLightBatch();

  void setLightColor(int id, double r, double g, double b);
  void setLightIntensity(int id, double intensity);
  void removeLight(int id);
  void clearLights();
  std::size_t numLights() const;
  // True when the light exists and is a shadow-casting kind (see the cone note).
  bool lightCastsShadow(int id) const;

  // ── image-based lighting ──────────────────────────────────────────────────
  // The light a PBR surface (GeometryNode::setPBR) takes from all round, beside the lights: VTK's
  // image-based lighting, from an environment image this scene makes. The image is a vertical
  // gradient: `sky` straight up, `horizon` level, `ground` straight down, about +z (sRGB colours,
  // each channel 0..1, blended in linear light). A Phong surface ignores it.
  //
  // Off by default. On, it lights the scene's renderer, and like the lights it follows the scene
  // onto any renderer setRenderer gives it; a mirror viewport copies it from its source
  // (ViewportManager). Turning it on makes every program in the renderer once again, and VTK
  // filters the image on the GPU the first frame after it is set: a document turns it on when it
  // has a PBR surface to light.
  void setImageBasedLighting(bool on);
  bool imageBasedLighting() const { return m_ibl; }
  void setEnvironment(const double sky[3], const double horizon[3], const double ground[3]);
  // The defaults: a dim grey-blue sky, a mid-grey horizon and a dark ground, about as bright on
  // a PBR surface as a Phong one's ambient 0.2.
  void resetEnvironment();
  void environment(double sky[3], double horizon[3], double ground[3]) const;
  // The image, made when image-based lighting first needs it (null before): an equirectangular
  // sRGB vtkTexture, its rows bottom (straight down) to top (straight up).
  vtkTexture *environmentTexture() const;

  // Shadow mapping, via VTK's shadow-map render passes. Returns false if there
  // is no render target yet, so a caller can fall back rather than silently
  // render unshadowed.
  //
  // Requires lit geometry, which now comes for free: GeometryNode generates
  // point normals for any triangle mesh that arrives without them. Before that,
  // the shadow snippet spliced into VTK's lit-surface template failed to compile
  // ("'vertexVC' : undeclared identifier") because a normal-less mesh takes the
  // UNLIT shader path, so the declaration it references never appeared. With
  // normals present the program builds and the passes draw.
  // Shadow settings are ALSO cvc::state, at "<scene prefix>.shadows"
  // (enabled/resolution/interval/supersample), so they are scriptable like everything
  // else; these setters and the state stay in sync in both directions.
  //
  // Enabling while already on keeps the installed passes. Passes taken down
  // (off, or a renderer change) have their GL objects freed against their
  // window first. Call the shadow setters on the owner thread; a state write
  // from another thread is applied at the next processEvents().
  bool setShadowsEnabled(bool enabled);
  bool shadowsEnabled() const { return m_shadowsEnabled; }

  // How often the shadow map is re-baked, in frames. The shadow baker re-renders
  // the whole scene depth from every light whenever geometry moves, so at high
  // deformation rates (e.g. a forest swaying every frame) it dominates. But
  // shadows from slow motion barely change frame-to-frame, so baking every Nth
  // frame and reusing the map between is visually indistinguishable and much
  // cheaper — the shadow analogue of decoupling a simulation from the frame rate.
  // n=1 (default) bakes every frame; n>1 bakes every n-th frame and samples the
  // last-baked map in between. Takes effect immediately, no need to toggle shadows.
  void setShadowUpdateInterval(int frames);
  int shadowUpdateInterval() const { return m_shadowInterval; }

  // Make the NEXT rendered frame bake the shadow maps even if the update
  // interval says to skip it. With an interval of 1 nothing is needed: VTK's
  // baker already re-bakes whenever a prop changes, visibility included. With
  // n > 1 a skipped frame reuses the last maps, so geometry that APPEARED or
  // DISAPPEARED since -- an LOD rung switch above all -- would be shadowed by
  // (and self-shadow against) the old geometry until the next due bake. Call it
  // when selectLOD() reports rung changes; a no-op with shadows off.
  void invalidateShadowBake();

  // How many times the shadow maps have been baked since shadows were last turned
  // on (0 with them off). A bake redraws the maps from every casting light, so a
  // scene where nothing moves should add none per frame: for the tests, and for
  // telling a frame's cost apart.
  std::uint64_t shadowBakes() const;

  // Bake the static casters apart from the moving ones (on by default). Most of a scene holds
  // still while a few casters move -- a city's buildings and terrain, and its vehicles -- and a
  // bake used to redraw them all. With this on, a bake where only moving casters changed leaves
  // the static casters in the maps and redraws just the moving ones: it puts back the static
  // casters' texels it kept aside where the moving casters were, keeps aside those where they are
  // now, and draws them there. The same maps, so a vehicle's shadow follows it in the frame it
  // moves, for the cost of its own draws and a copy on the GPU of the texels it touches. A caster
  // is moving from the bake it first changes in (moves, deforms, is restyled) or appears in, until
  // it has held still for 60 due frames; whatever makes the static casters' depth stale (a light,
  // the shadow focus, a static caster changing or going) bakes everything and sorts the casters
  // again. It needs a second map and depth buffer per casting light, at the shadow resolution,
  // made the first time both kinds of caster are there (and with several casting lights, a depth
  // buffer each). Off, every change redraws every caster. Takes effect at the next change.
  void setShadowStaticCache(bool on);
  bool shadowStaticCache() const { return m_shadowStaticCache; }

  // The bakes since shadows were last turned on: `bakes` is shadowBakes(), `whole` those that
  // drew every caster (the rest drew only the moving ones, over the static maps); and, at the
  // last bake, the static casters and the moving ones drawn over them (both 0 when it drew every
  // caster in one pass, caching nothing), and the share of the maps' texels it drew or copied
  // (over 1 for a whole bake with moving casters: all of it, and what it kept aside; a bake of the
  // moving casters only what they cover now and covered before). All 0 with shadows off.
  struct shadow_bake_stats {
    std::uint64_t bakes = 0;
    std::uint64_t whole = 0;
    std::size_t static_casters = 0;
    std::size_t moving_casters = 0;
    double map_share = 0.0;
  };
  shadow_bake_stats shadowBakeStats() const;

  // Shadow-map texture resolution (pixels per side). VTK defaults to a low 256,
  // which aliases thin casters (a forest of trunks/needles shows torn, "inverted"
  // shadows) and speckles broad surfaces with self-shadow acne. Larger is crisper
  // but costs VRAM/fill. Takes effect immediately: maps already baked are freed
  // and re-made at the new size by the next frame's bake.
  void setShadowResolution(int pixels);
  int shadowResolution() const { return m_shadowResolution; }

  // Spend the shadow maps on a sphere around (x, y, z) of `radius` world units instead of the
  // whole scene. VTK fits each light's map to everything there is, so over a city a 4096 map
  // gives several metres a texel and a vehicle no shadow at all. Focused, each light's map covers
  // the sphere: the light's view stays the one it has unfocused (a spot's from its position, a
  // directional light's along its direction) and only its window narrows to the sphere, with
  // whatever lies between the light and the sphere still casting into it. Outside the map the
  // scene is lit, unshadowed, and the shadows fade out over its last tenth so its edge never
  // shows. A follow camera's subject is the usual focus: move it every frame, and the maps
  // re-bake when it has moved a fiftieth of the radius. The window moves over the scene in whole
  // texels and takes its size from a fixed ladder (eight steps to a doubling, held a step down),
  // so a moving focus moves no shadow; the map is up to a step or two wider than the sphere.
  // radius <= 0 is clearShadowFocus().
  void setShadowFocus(double x, double y, double z, double radius);
  void clearShadowFocus();
  bool shadowFocused() const { return m_shadowFocusRadius > 0.0; }

  // The shadow edges' softness: the radius, in shadow-map texels, of the disc the lookup filters
  // over (16 taps, each blending the depth tests of the 2x2 texels around it, so the shade is
  // continuous across an edge; 0 = one tap, an edge a texel wide). Default 2.
  void setShadowSoftness(double texels);
  double shadowSoftness() const { return m_shadowSoftness; }

  // Supersampling over the shadowed picture, off by default: the chain this scene installs on its
  // renderer draws the picture sqrt(5) times as wide and tall and filters it down (VTK's
  // vtkSSAAPass around its camera pass), so edges, a shadow's included, no longer step a whole
  // pixel at a time as the view moves. It shades five times the pixels: a 960 x 600 frame of a
  // city took about 40% longer on Mesa llvmpipe. It needs shadows on, and the chains
  // makeShadowPasses and makeShadowReceiverPass make for other renderers do not have it.
  // Takes effect immediately: the chain, its baker and its maps are kept. The window's depth
  // buffer is not written under it (VTK 9.5's pass copies colour only). CVCGL_SSAA in the
  // environment, where set, overrides the setting (1 on, 0 off) for a host that cannot reach it.
  //
  // Why a pass: under a pass of its own (the shadow chain) a renderer skips its UseFXAA switch
  // (VTK runs it only without one). Window multisampling (SetMultiSamples; VTK asks for 8)
  // anti-aliases only where geometry covers part of a pixel and shades each pixel once, so it
  // leaves a shadow's edge as it is; supersampling shades every sample. And in cvcdbg's demo3 on
  // offscreen Mesa EGL, multisampling did not change the frames and vtkOpenGLFXAAPass around this
  // chain rendered them black (both measured there; neither happens in a SceneRenderer's window,
  // which is multisampled by default).
  void setShadowSupersampling(bool on);
  bool shadowSupersampling() const { return m_shadowSupersample; }

  // Shadows in a second renderer that draws this scene's props (a mirror viewport, from its own
  // camera): a pass chain that RECEIVES the maps this scene's renderer bakes and bakes none of its
  // own. The maps are in light space, so any camera reads them. The other renderer must hold the
  // same lights in the same order (a mirror copies them) and draw after this scene's renderer in
  // the frame (a higher layer). Null while shadows are off. The pass reads the current baker and
  // softness: when shadowReceiverKey() changes (shadows switched off and on, a new renderer, a new
  // softness), make a new one.
  vtkSmartPointer<vtkRenderPass> makeShadowReceiverPass() const;
  // A whole shadow chain of its own for another renderer, as installShadowPasses builds for this
  // scene's: a baker of its own (this scene's resolution, interval, softness and focus when made)
  // that bakes the casters THAT renderer draws. For a view that leaves some of the scene out and
  // must not show their shadows. Null while shadows are off; remake it when shadowReceiverKey()
  // changes, as for a receiver.
  vtkSmartPointer<vtkRenderPass> makeShadowPasses() const;
  // What a receiver pass was made from; a pass made under another key is stale. Null while off.
  std::pair<const void *, double> shadowReceiverKey() const;
  void update();

  // Process pending events on the main thread
  // This MUST be called regularly from the main event loop. After the queue is
  // drained it runs the world-bounds follow-up for any registered node that
  // moved since the last call -- once, however many moved (boundsWalkCount()).
  // If a callback throws, the exception propagates and the callbacks not yet
  // run stay queued, ahead of later posts, for the next call (a coalesced key
  // keeps its slot -- see postEventCoalesced).
  void processEvents();

  // Post a callback to be executed on the main thread during processEvents()
  // This is thread-safe and can be called from any thread
  void postEvent(std::function<void()> callback);

  // postEvent, coalesced by `key`: at most ONE callback per key runs per
  // processEvents(), and it is the LATEST one posted (latest wins). Any thread.
  //
  // For change-driven producers that may post many times between two frames --
  // a geometry worker staging vertex ranges into a streaming node, say -- where
  // only the newest state matters and running every intermediate apply would be
  // wasted main-thread work. The callback keeps the queue position of the FIRST
  // post for its key since the last drain, so it still runs after any ordinary
  // postEvent() queued before it (e.g. the node's construction) and before any
  // queued after that first post. A post that arrives while processEvents() is
  // draining replaces the callback of a slot that has not run yet; once the
  // slot has run, the next post queues a new slot for the next drain. The
  // callback must guard its own lifetime, as runOnMainThread's do.
  //
  // Keys are compared by address only, so a key must be PRIVATE to one
  // producer: use the address of a member (or static) that nothing else posts
  // under -- never a node pointer such as `this` or `node.get()`. Two producers
  // sharing a key silently replace each other's callbacks (a streaming node keys
  // its own applies by a private member for exactly this reason). The key must
  // also stay allocated until its slot has drained; a freed and reused address
  // would coalesce with an unrelated producer.
  void postEventCoalesced(const void *key, std::function<void()> callback);

  // True when called from this SceneGraph's owner thread — the thread that
  // constructed it and drives processEvents() (main/GUI thread, or the sole
  // thread in a headless/scripted context). Node work initiated on the owner
  // thread runs inline; work from any other thread is marshalled through the
  // event queue. See SceneNode::runOnMainThread().
  bool onOwnerThread() const;

  // Rebind the owner thread to the caller. Use only if a different thread will
  // henceforth own the scene and drive processEvents().
  void adoptOwnerThread();

  // Check if a render is needed and reset the flag
  bool checkAndResetRenderNeeded();

  // Mark the scene as needing a render, WITHOUT rendering. The host's frame
  // loop picks it up via checkAndResetRenderNeeded(). Nodes reacting to state
  // changes must use this rather than calling vtkRenderWindow::Render()
  // themselves: a synchronous render per state change turns N per-frame
  // property updates into N full scene renders per displayed frame (measured
  // in VolRover3: ~5 ms per update on a city-scale scene — 63 animated nodes
  // dragged the app from 60 FPS to under 3).
  void requestRender();

  // Multi-object graphics management (unified for both geometry and volumes)
  std::shared_ptr<GraphicsNode> addGraphics(const std::string &name, const cvc::geometry &geom);
  std::shared_ptr<VolumeNode> addGraphics(const std::string &name, const cvc::volume &vol);
  std::shared_ptr<GraphicsNode>
  addGraphics(const std::string &name); // Empty graphics node for hierarchy
  bool hasGraphics(const std::string &name) const;
  void removeGraphics(const std::string &name);
  // `name`'s node; failing that, the node an alias of that name stands for (setAlias).
  std::shared_ptr<GraphicsNode> getGraphics(const std::string &name);
  // A second name for a node, which getGraphics resolves only when no node has that name itself:
  // a camera's track: can follow "entity:ALPHA 1", which room_view keeps pointing at whichever
  // entity_<id> node carries that name. The alias names the node by its name, not the node, so it
  // finds a node built again under the same name, and nothing while there is none. It is not a
  // node: hasGraphics, removeGraphics and getAllGraphics do not see it. Setting an alias again
  // points it elsewhere; clearAlias drops it (an alias that is not set is no error).
  void setAlias(const std::string &alias, const std::string &name);
  void clearAlias(const std::string &alias);
  // The name `alias` stands for, or "" when it is not set.
  std::string aliasTarget(const std::string &alias) const;
  std::shared_ptr<GraphicsNode> getGraphicsRoot() { return m_graphicsRoot; }
  std::shared_ptr<GridNode> getGridNode() { return m_gridNode; }
  std::shared_ptr<AxisNode> getAxisNode() { return m_axisNode; }
  const std::map<std::string, std::shared_ptr<GraphicsNode>> &getAllGraphics() const {
    return m_graphicsNodes;
  }
  void registerGraphics(const std::string &name,
                        std::shared_ptr<GraphicsNode> node); // For manual registration

  // Generic templated method to recursively get all graphics nodes of a specific type
  template <typename T> std::vector<std::shared_ptr<T>> getAllGraphicsOfType() const {
    std::vector<std::shared_ptr<T>> result;

    // Helper lambda for recursive traversal
    std::function<void(std::shared_ptr<GraphicsNode>)> collectNodes;
    collectNodes = [&](std::shared_ptr<GraphicsNode> node) {
      if (!node)
        return;

      // Check if this node is of type T
      auto typedNode = std::dynamic_pointer_cast<T>(node);
      if (typedNode) {
        result.push_back(typedNode);
      }

      // Recursively check all children
      for (const auto &child : node->getGraphicsChildren()) {
        collectNodes(child);
      }
    };

    // Start traversal from graphics root
    if (m_graphicsRoot) {
      collectNodes(m_graphicsRoot);
    }

    return result;
  }

  // Convenience wrappers for common types
  std::vector<std::shared_ptr<VolumeNode>> getAllVolumeGraphics() const {
    return getAllGraphicsOfType<VolumeNode>();
  }
  size_t getVolumeGraphicsCount() const { return getAllVolumeGraphics().size(); }
  std::vector<std::shared_ptr<GeometryNode>> getAllGeometryGraphics() const {
    return getAllGraphicsOfType<GeometryNode>();
  }
  size_t getGeometryGraphicsCount() const { return getAllGeometryGraphics().size(); }

  // Per-frame LOD pass: choose the rung for every LodGraphicsNode in the scene
  // from this camera view (cvc::lod::view_params: eye, viewport height, fov or
  // orthographic scale, error budget -- cvc::gl::make_view_params builds one
  // from the renderer), toggling each node's visible rung. Call once per frame,
  // immediately before render.
  //
  // Returns the number of nodes whose active rung changed this call (0 when
  // nothing switched, or there are no LOD nodes). A node's first selection
  // landing on the rung 0 it was already drawing is not a change. Hidden nodes
  // are selected too -- so they come back on the right rung -- and counted, but
  // draw nothing. With a shadow update interval > 1, a non-zero return is the
  // cue for invalidateShadowBake(). `stats`, when given, is reset and filled:
  // rung histogram, drawn vs rung-0 triangles (see lod_stats).
  int selectLOD(const cvc::lod::view_params &view, lod_stats *stats = nullptr);

  // Master LOD switch, on by default. Off pins every LodGraphicsNode to rung 0
  // (full detail) -- the A/B toggle for "what is LOD costing me / buying me".
  // It takes effect in selectLOD(), which keeps pinning while off (so nodes
  // added later are pinned too) and counts the switches back to rung 0 in its
  // return value; keep calling it every frame either way. Back on, the next
  // selectLOD() resumes normal selection from rung 0.
  void setLODEnabled(bool enabled);
  bool lodEnabled() const { return m_lodEnabled; }

  // Multi-volume rendering control
  void enableMultiVolumeRendering(bool enable);
  bool isMultiVolumeRenderingEnabled() const;

  // ---- diagnostic chrome ---------------------------------------------------
  // The grid, the origin axis marker, and the per-node bounding boxes with their
  // extent labels. Invaluable while you are asking "why does this look wrong?",
  // and wrong in a captured frame or a shipped view.
  //
  // The bbox/label setters are SCENE-WIDE. GraphicsNode::setShowBBox() and
  // setShowExtentLabels() touch only the node they are called on, which is a
  // sharp edge: six call sites across the demos did
  // `getGraphicsRoot()->setShowBBox(false)` and silently left every child's box
  // AND every extent label switched on. That is also the world-bounds box the
  // constructor turns on (m_nullGraphic IS the graphics root), which is why
  // setGridVisible(false) alone never suppressed it.
  void setGridVisible(bool visible);
  bool gridVisible() const;
  void setAxisVisible(bool visible);
  bool axisVisible() const;
  // Applied to every graphics node, root included. The matching getters are
  // DERIVED from the nodes ("is any box drawn?") rather than mirroring the last
  // value passed in: GraphicsNode observes its own `show_bbox` state key, so a
  // script, a config or a replicated peer can turn one on without going through
  // here, and a remembered flag would then be reporting a value nothing else
  // agreed with. They exist so a checkbox can show real state instead of the
  // pair of on/off actions this used to need.
  void setBBoxesVisible(bool visible);
  bool bboxesVisible() const;
  void setExtentLabelsVisible(bool visible);
  bool extentLabelsVisible() const;
  // All four at once — what a "presentation mode" or an offscreen capture wants.
  // The getter is true when ANY of the four is showing, so a single master
  // checkbox reads honestly ("something diagnostic is on screen") and clearing
  // it clears everything.
  void setDiagnosticChromeVisible(bool visible);
  bool diagnosticChromeVisible() const;

  // Scene element colors
  void setGridColor(double r, double g, double b);

  // Grid plane visibility
  void setGridPlaneVisibility(bool yz, bool xz, bool xy);

  // Grid divisions
  void setGridDivisions(int x, int y, int z);

  // Grid tick intervals
  void setGridTickIntervals(int x, int y, int z);

  // Per-plane grid colors
  void setGridPlaneColors(double yzR, double yzG, double yzB, double xzR, double xzG, double xzB,
                          double xyR, double xyG, double xyB);

  // Grid tick label properties
  void setGridTickLabelProperties(double r, double g, double b, int fontSize);

  // Update grid to match bounds
  void updateGrid(const cvc::bounding_box &bounds);

  // Compute combined bounding box of all graphics
  cvc::bounding_box computeGraphicsBounds() const; // public: lights are excluded

  // How many computeGraphicsBounds() walks this scene has run, by anyone -- the
  // scene's own world-bounds tracking and outside callers alike. A diagnostic
  // counter for perf HUDs and tests. Node moves only FLAG the scene; the walk
  // that follows them runs once per processEvents() however many registered
  // nodes moved since the previous pump (and adds/removes coalesce the same
  // way), so a frame that poses N vehicles should read one walk, not N or 2N.
  std::uint64_t boundsWalkCount() const { return m_boundsWalks.load(std::memory_order_relaxed); }

  // A counter bumped whenever the scene's content may have changed EXTENT: a
  // graphics node registered or removed (the world box refreshed or grown), a
  // registered node moved, a node shown or hidden (an LOD rung switched), a
  // node's geometry or volume replaced, or a streaming node's reserved box
  // grown or re-derived. Something
  // that caches a value derived from where the content is -- CameraController's
  // clipping range -- compares it to know when to work it out again. Any thread.
  std::uint64_t contentVersion() const { return m_contentVersion.load(std::memory_order_acquire); }
  // Bump contentVersion() for a change the scene cannot see on its own: vertices
  // rewritten in place (GeometryNode::updateVertices) so that a mesh now reaches
  // well outside where it was, a prop's UseBounds turned back on. Any thread.
  void markContentChanged() { m_contentVersion.fetch_add(1, std::memory_order_acq_rel); }

  // A counter bumped whenever a node joins or leaves the tree: a graphics node
  // registered or removed, or a child added to or removed from any node in the
  // scene (an LOD rung made late, a regenerated world's new meshes). Something
  // that decorates the scene's meshes -- cloud_sky giving its receivers the
  // deck's shade -- compares it to know when to look for new ones, instead of
  // walking the tree on a timer. Unlike contentVersion() it ignores moves,
  // visibility and geometry swaps: those keep a node's decoration. Any thread.
  std::uint64_t treeVersion() const { return m_treeVersion.load(std::memory_order_acquire); }
  void markTreeChanged() { m_treeVersion.fetch_add(1, std::memory_order_acq_rel); }

  // Compute combined bounding box of all volumes
  cvc::bounding_box computeVolumeBounds() const;

  // Transfer function update
  void updateTransferFunction(const std::vector<double> &colorTable,
                              const std::vector<double> &opacityTable);

  // Signal emitted when graphics are added or removed
  boost::signals2::signal<void()> graphicsChanged;

private:
  vtkRenderer *m_renderer;

  // Lights are kept as descriptions, not just vtkLights, so they can be
  // re-created against a renderer attached later (or a second one).
  struct LightDesc {
    enum class Kind { Directional, Spot };
    int id;
    Kind kind = Kind::Directional;
    double az = 0, el = 45;        // Directional: where in the sky it hangs
    double px = 0, py = 0, pz = 0; // Spot: position
    double tx = 0, ty = 0, tz = 0; // Spot: what it is aimed at
    double cone = 30.0;            // Spot: half-angle, < 90 or VTK drops the shadow
    double r = 1, g = 1, b = 1, intensity = 1;
  };
  void syncShadowState();     // mirror the shadow setters into cvc::state
  void installShadowPasses(); // build the pass chain on m_renderer
  // The chain installShadowPasses puts on m_renderer (and makeShadowPasses on another), and its
  // baker.
  vtkSmartPointer<vtkRenderPass>
  buildShadowPasses(vtkSmartPointer<vtkShadowMapBakerPass> &bakerOut) const;
  void removeShadowPasses();  // free its GL objects, then take it off m_renderer
  void applyShadowSupersampling(); // put it around the installed chain, or take it off, in place
  std::unique_ptr<cvc::gl::ShadowSettings> m_shadowSettings;
  bool m_applyingShadowState = false; // re-entry guard: state -> setter -> state
  int m_lightBatchDepth = 0;          // >0 defers applyLights()
  bool m_lightsDirty = false;         // an edit happened while batching
  std::vector<LightDesc> m_lights;
  int m_nextLightId = 1;
  bool m_shadowsEnabled = false;
  int m_shadowInterval = 1;                             // re-bake every N frames
  int m_shadowResolution = 1024;                        // shadow-map pixels per side
  bool m_shadowStaticCache = true;                      // setShadowStaticCache
  bool m_shadowSupersample = false;                     // setShadowSupersampling

  // setShadowFocus (a radius of 0: the whole scene) and setShadowSoftness (texels).
  double m_shadowFocus[3] = {0.0, 0.0, 0.0};
  double m_shadowFocusRadius = 0.0;
  double m_shadowSoftness = 2.0;
  // The installed chain (its root pass) and its baker, held so the interval and
  // resolution stay live. Only ever a chain on m_renderer, so its GL objects can
  // be freed against m_renderer's window.
  vtkSmartPointer<vtkRenderPass> m_shadowPass;
  vtkSmartPointer<vtkShadowMapBakerPass> m_shadowBaker;
  bool m_lodEnabled = true;                             // see setLODEnabled
  void applyLights();
  // setImageBasedLighting / setEnvironment: the colours, and the image made from them (null until
  // needed, and again after the colours change).
  bool m_ibl = false;
  double m_envSky[3] = {0.50, 0.53, 0.60};
  double m_envHorizon[3] = {0.42, 0.42, 0.42};
  double m_envGround[3] = {0.20, 0.19, 0.18};
  vtkSmartPointer<vtkTexture> m_envTexture;
  void applyEnvironment(); // onto m_renderer
  cvc::app &m_ctx; // app whose state tree / thread pool this scene runs under
  std::unique_ptr<cvc::gl::state_publisher> m_publisher; // scene-owned, runs under m_ctx
  // Owned half of aliveToken(). Held by nothing else, and reset in ~SceneGraph,
  // which is what detaches every node at once.
  std::shared_ptr<void> m_alive = std::make_shared<char>();
  std::string m_statePrefix;

  std::shared_ptr<GridNode> m_gridNode;
  std::shared_ptr<AxisNode> m_axisNode;

  // Event queue, render flag and owner thread (see eventSink()). Closed, not
  // just released, in ~SceneGraph: producers may still hold it.
  std::shared_ptr<SceneEventSink> m_events;

  std::vector<std::shared_ptr<SceneNode>> m_rootNodes;

  // Multi-object graphics system (includes both geometry and volume graphics)
  std::shared_ptr<GraphicsNode> m_graphicsRoot; // Root node for all graphics
  std::map<std::string, std::shared_ptr<GraphicsNode>> m_graphicsNodes; // Flat lookup by name
  std::map<std::string, std::string> m_aliases;   // setAlias: alias -> the name it stands for
  std::shared_ptr<NullGraphicNode> m_nullGraphic; // Placeholder when scene is empty

  // World-bounds tracking: the grid box GROWS to follow a node that moves out of
  // it. Each registered node's transformChanged signal is connected (connections
  // owned here, so they die with the scene) to a slot that only raises
  // m_boundsDirty; processEvents() then runs onGraphicsBoundsChanged() ONCE, on
  // the owner thread, after draining the queue -- so every move up to and
  // including those the drain itself applied is covered by one walk. It used to
  // post one walk per move, and setTransform's echo made that two: N moving
  // nodes cost 2N full walks a frame. Grow-only so in-bounds animation never
  // resizes the grid.
  cvc::bounding_box m_worldBounds;
  // The flags are declared BEFORE the connections that write them, so the
  // connections are dropped first at destruction.
  std::atomic<bool> m_boundsDirty{false};              // a tracked node moved since the last pump
  std::atomic<bool> m_boundsRefreshQueued{false};      // one refreshWorldBounds() event is queued
  mutable std::atomic<std::uint64_t> m_boundsWalks{0}; // see boundsWalkCount()
  std::atomic<std::uint64_t> m_contentVersion{0};      // see contentVersion()
  std::atomic<std::uint64_t> m_treeVersion{0};         // see treeVersion()
  // A grow-only walk skipped while nothing showed the world box (grid, axis and
  // root box all hidden); run by catchUpWorldBounds() or processEvents() once
  // one of them is shown again.
  std::atomic<bool> m_boundsGrowDeferred{false};
  bool worldBoundsShown() const;
  void catchUpWorldBounds();
  std::vector<boost::signals2::scoped_connection> m_boundsConns;
  void trackNodeBounds(const std::shared_ptr<GraphicsNode> &node);
  void onGraphicsBoundsChanged();
  // Authoritative world-bounds recompute, for when the SET of graphics changes
  // (add/remove) rather than one of them moving. onGraphicsBoundsChanged() is
  // deliberately grow-only so in-bounds animation cannot jitter the grid; that
  // is wrong here — an added node must be enclosed even from a degenerate start,
  // and a removed one should let the grid shrink back. Coalesced: one queued
  // recompute covers every add/remove made before it runs, so building a scene
  // of N nodes is N registrations and ONE walk, not N walks over up to N nodes.
  void refreshWorldBounds();

  // Multi-volume rendering state
  bool m_multiVolumeRenderingEnabled;
  vtkSmartPointer<vtkMultiVolume> m_multiVolume; // For multi-volume rendering when needed

  // Private helper methods for multi-volume rendering
  void setupMultiVolumeRendering();
  void teardownMultiVolumeRendering();
  void updateVolumeRendering();

  // Null graphic management
  void ensureNullGraphicIfEmpty();
  void removeNullGraphicIfPresent();
};

} // namespace gl
} // namespace cvc

#endif // SCENEGRAPH_H
