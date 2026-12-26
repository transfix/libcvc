#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/AxisNode.h>
#include <cvc/gl/BBoxNode.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/GridNode.h>
#include <cvc/gl/LightNode.h>
#include <cvc/gl/LodGraphicsNode.h>
#include <cvc/gl/NullGraphicNode.h>
#include <cvc/gl/SceneEventSink.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneNode.h>
#include <cvc/gl/Settings.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/gl/state_publisher.h>
#include <cvc/state/state.h>
#include <cvc/volume/volume.h>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCameraPass.h>
#include <vtkDataObject.h>
#include <vtkGPUVolumeRayCastMapper.h>
#include <vtkImageData.h>
#include <vtkLight.h>
#include <vtkLightCollection.h>
#include <vtkMapper.h>
#include <vtkMath.h>
#include <vtkMatrix4x4.h>
#include <vtkMultiVolume.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLCamera.h>
#include <vtkOpenGLError.h>
#include <vtkOpenGLFramebufferObject.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLRenderer.h>
#include <vtkOpenGLState.h>
#include <vtkOverlayPass.h>
#include <vtkProp.h>
#include <vtkProp3D.h>
#include <vtkPropCollection.h>
#include <vtkRenderPass.h>
#include <vtkRenderPassCollection.h>
#include <vtkRenderState.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkSSAAPass.h>
#include <vtkSequencePass.h>
#include <vtkShaderProgram.h>
#include <vtkShadowMapBakerPass.h>
#include <vtkShadowMapPass.h>
#include <vtkTexture.h>
#include <vtkTextureObject.h>
#include <vtkTranslucentPass.h>
#include <vtkVolumetricPass.h>
#include <vtkWeakPointer.h>
#include <vtk_glad.h> // GL_SCISSOR_TEST, GL_DEPTH_TEST: the focused bake's state

namespace cvc {
namespace gl {

SceneGraph::SceneGraph(cvc::app &ctx, const std::string &statePrefix)
    : m_renderer(nullptr), m_ctx(ctx), m_statePrefix(statePrefix), m_gridNode(nullptr),
      m_axisNode(nullptr),
      // Not make_shared: the nodes' weak_ptrs would keep its storage allocated
      // after the last owner let go, hiding a use-after-free from ASan/valgrind.
      m_events(new SceneEventSink()), m_graphicsRoot(nullptr), m_nullGraphic(nullptr),
      m_multiVolumeRenderingEnabled(false) {
  // This scene's own state publisher, running under the injected app — node poses
  // publish through it (SceneGraph::publisher()), coalesced off the render path.
  // Started eagerly, like the scene's pump, and drained in the destructor.
  // Single-threaded wasm cannot start the worker thread: writers still enqueue
  // (bounded, coalesced) and the embedder drains via publisher().flush(). A
  // -pthread wasm build (CVC_WASM_PTHREADS) has real threads and starts it.
  m_publisher = std::make_unique<cvc::gl::state_publisher>(m_ctx);
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
  m_publisher->start();
#endif

  // Create null graphic as THE root graphics node (all graphics go under this)
  // State path: {statePrefix}.graphics.root
  std::string rootStatePath = statePrefix + ".graphics.root";
  m_nullGraphic = std::make_shared<NullGraphicNode>(m_ctx, rootStatePath, "root");

  // Attach the root (and, recursively, its children) to this SceneGraph so their
  // runOnMainThread() work marshals through this scene's pump / owner thread.
  m_nullGraphic->setSceneGraph(this);

  m_nullGraphic->setShowBBox(true);                          // Show bbox by default
  m_nullGraphic->setBounds(-0.5, -0.5, -0.5, 0.5, 0.5, 0.5); // Default unit cube when empty
  m_nullGraphic->setIncludeOwnBounds(
      true); // Include root bounds in visualization (will change to false when children are added)
  m_graphicsRoot = m_nullGraphic; // NullGraphic IS the graphics root
  m_rootNodes.push_back(m_graphicsRoot);

  // Create grid and axis as graphics children of the root null graphic
  // They will live in the null graphic's coordinate system and state tree
  m_gridNode = m_nullGraphic->template addGraphicsChild<GridNode>("grid");
  m_axisNode = m_nullGraphic->template addGraphicsChild<AxisNode>("axis");

  // GridNode and AxisNode initialize their own default state and colors
}

SceneGraph::~SceneGraph() {
  // Process any remaining events before shutdown
  processEvents();

  // Drain the publisher while the nodes are still alive and consistent: stop the
  // worker, then flush queued poses to the state tree so none are dropped. Done
  // here (not left to the member dtor) so the flush's valueChanged fires against
  // live nodes, exactly like a normal flush, rather than mid-teardown.
  if (m_publisher) {
    m_publisher->stop();
    m_publisher->flush();
  }

  if (m_renderer) {
    for (auto &node : m_rootNodes) {
      node->removeFromRenderer(m_renderer);
    }
  }

  // Detach every node from this scene. Dropping the lifetime token does it in one
  // move and, unlike walking m_rootNodes, it reaches the nodes that are NOT in
  // the graph any more: removeGraphics() hands a node back to its caller, and a
  // caller that outlives the scene (a Python proxy, say) would otherwise be left
  // holding a back-pointer to freed memory — a later setPosition() then locks the
  // destroyed publisher's mutex. From here on those nodes see no scene and take
  // their own no-scene path (GraphicsNode::setPosition writes state directly).
  m_alive.reset();
  // THEN close the event sink, in this order. A producer thread that fetched
  // the sink before the reset above holds it alive and may still be on its way
  // to post. A post that lands before close() is queued and dropped by it, as
  // events queued to a dying scene always were. A post after close() is
  // refused -- and because the token is already gone, the refused producer
  // already sees getSceneGraph() == nullptr: runOnMainThread then runs its work
  // inline on the no-scene path (never against this dying scene), and a
  // streaming node keeps what it staged pending for a later attach. Closing
  // first would leave a window where a refused post runs owner-thread work
  // inline on the producer while getSceneGraph() still returns this scene.
  m_events->close();
}

void SceneGraph::postEvent(std::function<void()> callback) { m_events->post(std::move(callback)); }

void SceneGraph::postEventCoalesced(const void *key, std::function<void()> callback) {
  m_events->postCoalesced(key, std::move(callback));
}

void SceneGraph::processEvents() {
  // The queued callbacks first. If one throws, the rest stay queued for the next
  // call (SceneEventSink::processEvents) and so does this follow-up.
  m_events->processEvents();

  // Then the world-bounds follow-up for every tracked node that moved since the
  // last pump -- including the moves the drain above just applied (a pose
  // marshalled from another thread) -- in ONE walk. Moves only raise the flag
  // (see trackNodeBounds); a frame that poses N vehicles used to run N walks
  // here, 2N through setTransform.
  if (m_boundsDirty.exchange(false, std::memory_order_acq_rel)) {
    onGraphicsBoundsChanged();
    // A move is something to draw even when the grid did not have to grow. The
    // slot requested a render when it raised the flag; ask again so a host that
    // consumed that request before pumping still draws the latest poses.
    requestRender();
  }

  // A grow-only walk skipped while nothing showed the world box: run it now if
  // something does again, however it was shown -- setGridVisible (which also
  // catches up at once), the grid/axis node's own setVisible or "visible"
  // state key, setBBoxesVisible, the root's setShowBBox.
  if (m_boundsGrowDeferred.load(std::memory_order_relaxed) && worldBoundsShown() &&
      m_boundsGrowDeferred.exchange(false, std::memory_order_relaxed)) {
    onGraphicsBoundsChanged();
    requestRender();
  }
}

void SceneGraph::requestRender() { m_events->requestRender(); }

bool SceneGraph::checkAndResetRenderNeeded() { return m_events->checkAndResetRenderNeeded(); }

bool SceneGraph::onOwnerThread() const { return m_events->onOwnerThread(); }

void SceneGraph::adoptOwnerThread() { m_events->adoptOwnerThread(); }

void SceneGraph::setRenderer(vtkRenderer *renderer) {
  // The shadow chain belongs to one renderer and its maps to that renderer's
  // window: take it off the old one while the window is still up (a closing
  // ViewportManager detaches its scenes before it finalizes the window).
  const bool moving = renderer != m_renderer;
  if (moving)
    removeShadowPasses();
  if (moving && m_renderer && m_ibl) // the environment goes with the scene, as its lights do
    m_renderer->UseImageBasedLightingOff();

  if (m_renderer) {
    for (auto &node : m_rootNodes) {
      node->removeFromRenderer(m_renderer);
    }
  }

  m_renderer = renderer;

  if (m_renderer) {
    for (auto &node : m_rootNodes) {
      node->addToRenderer(m_renderer);
    }
    applyLights(); // the scene's lighting follows it onto the new renderer
    applyEnvironment();
    if (moving && m_shadowsEnabled)
      installShadowPasses(); // and so do its shadows
  }
}

void SceneGraph::update() {
  for (auto &node : m_rootNodes) {
    node->update();
  }
}

void SceneGraph::setGridVisible(bool visible) {
  m_gridNode->setVisible(visible);
  if (visible)
    catchUpWorldBounds();
}

bool SceneGraph::gridVisible() const { return m_gridNode && m_gridNode->isVisible(); }

void SceneGraph::setAxisVisible(bool visible) {
  m_axisNode->setVisible(visible);
  if (visible)
    catchUpWorldBounds();
}

bool SceneGraph::worldBoundsShown() const {
  // What draws the world box: the grid, the axis (sized from it), and the
  // graphics root's own box (updateGrid sets the root's bounds; shown by default).
  return gridVisible() || axisVisible() || (m_nullGraphic && m_nullGraphic->getShowBBox());
}

void SceneGraph::catchUpWorldBounds() {
  // Moves made while nothing showed the world box: grow it over them now,
  // before the grid that shows it is drawn. Inline on the owner thread (updateGrid
  // touches VTK actors); from another thread the next processEvents() does it.
  if (!m_boundsGrowDeferred.exchange(false, std::memory_order_relaxed))
    return;
  if (onOwnerThread()) {
    onGraphicsBoundsChanged();
  } else {
    m_boundsDirty.store(true, std::memory_order_release);
  }
  requestRender();
}

// The axis node is private and had no accessor at all, so a control could set
// axis visibility but never read it back to draw its own tick.
bool SceneGraph::axisVisible() const { return m_axisNode && m_axisNode->isVisible(); }

void SceneGraph::setBBoxesVisible(bool visible) {
  // getAllGraphicsOfType<GraphicsNode>() already walks the whole tree from
  // m_graphicsRoot INCLUSIVE, so this is a convenience wrapper over existing
  // traversal rather than a second recursion to keep in step.
  for (const auto &n : getAllGraphicsOfType<GraphicsNode>())
    if (n)
      n->setShowBBox(visible);
}

bool SceneGraph::bboxesVisible() const {
  for (const auto &n : const_cast<SceneGraph *>(this)->getAllGraphicsOfType<GraphicsNode>())
    if (n && n->getShowBBox())
      return true;
  return false;
}

void SceneGraph::setExtentLabelsVisible(bool visible) {
  for (const auto &n : getAllGraphicsOfType<GraphicsNode>())
    if (n)
      n->setShowExtentLabels(visible);
}

bool SceneGraph::extentLabelsVisible() const {
  for (const auto &n : const_cast<SceneGraph *>(this)->getAllGraphicsOfType<GraphicsNode>())
    if (n && n->getShowExtentLabels())
      return true;
  return false;
}

void SceneGraph::setDiagnosticChromeVisible(bool visible) {
  setGridVisible(visible);
  setAxisVisible(visible);
  setBBoxesVisible(visible);
  setExtentLabelsVisible(visible);
}

bool SceneGraph::diagnosticChromeVisible() const {
  return gridVisible() || axisVisible() || bboxesVisible() || extentLabelsVisible();
}

void SceneGraph::setGridColor(double r, double g, double b) { m_gridNode->setColor(r, g, b); }

void SceneGraph::updateGrid(const cvc::bounding_box &bounds) {
  // Update the null graphic's own bounds
  m_nullGraphic->setBounds(bounds);

  // Get combined bounds of null graphic (respecting children's local coordinate systems)
  // This automatically excludes grid and axis as they're just visualization helpers
  cvc::bounding_box combinedBounds = m_nullGraphic->getCombinedBoundingBox();

  // Update grid to match combined bounds
  m_gridNode->setBounds(combinedBounds);
  m_worldBounds = combinedBounds; // track for grow-only recompute on node moves
  markContentChanged();           // the set of graphics changed, or the box grew

  // Scale axis length to be proportional to combined bounding box size
  double spanX = combinedBounds[3] - combinedBounds[0];
  double spanY = combinedBounds[4] - combinedBounds[1];
  double spanZ = combinedBounds[5] - combinedBounds[2];
  double maxSpan = std::max({spanX, spanY, spanZ});

  // Set axis to be about 20% of the maximum span
  double axisLength = maxSpan * 0.2;
  if (axisLength > 0.0) {
    m_axisNode->setAxisLength(axisLength);
  }
}

void SceneGraph::setGridPlaneVisibility(bool yz, bool xz, bool xy) {
  m_gridNode->setYZPlaneVisible(yz);
  m_gridNode->setXZPlaneVisible(xz);
  m_gridNode->setXYPlaneVisible(xy);
}

void SceneGraph::setGridDivisions(int x, int y, int z) { m_gridNode->setGridDivisions(x, y, z); }

void SceneGraph::setGridTickIntervals(int x, int y, int z) {
  m_gridNode->setTickIntervals(x, y, z);
}

void SceneGraph::setGridPlaneColors(double yzR, double yzG, double yzB, double xzR, double xzG,
                                    double xzB, double xyR, double xyG, double xyB) {
  m_gridNode->setYZPlaneColor(yzR, yzG, yzB);
  m_gridNode->setXZPlaneColor(xzR, xzG, xzB);
  m_gridNode->setXYPlaneColor(xyR, xyG, xyB);
}

void SceneGraph::setGridTickLabelProperties(double r, double g, double b, int fontSize) {
  m_gridNode->setTickLabelColor(r, g, b);
  m_gridNode->setTickLabelFontSize(fontSize);
}

void SceneGraph::updateTransferFunction(const std::vector<double> &colorTable,
                                        const std::vector<double> &opacityTable) {
  // Apply transfer function to all volume nodes
  auto volumes = getAllVolumeGraphics();
  for (auto &volNode : volumes) {
    volNode->setTransferFunction(colorTable, opacityTable);
  }
}

cvc::bounding_box SceneGraph::computeGraphicsBounds() const {
  m_boundsWalks.fetch_add(1, std::memory_order_relaxed); // boundsWalkCount()
  cvc::bounding_box combinedBounds;
  bool first = true;

  // Process each direct child of the graphics root
  // Each child's getCombinedBoundingBox() already includes its descendants recursively
  if (m_graphicsRoot) {
    for (const auto &childPtr : m_graphicsRoot->getGraphicsChildren()) {
      const GraphicsNode *child = childPtr.get();
      if (!child)
        continue;

      // Skip grid and axis nodes - they don't contribute to scene bounds
      if (child == m_gridNode.get() || child == m_axisNode.get()) {
        continue;
      }

      // Skip LIGHTS. A light draws nothing, but it is a node with a transform,
      // so its (empty) box lands at the light's position and drags the scene
      // bounds out to it. The overhead fill sits at 3x the stage radius, which
      // lifted the whole scene box — and with it the orbit centre that
      // frameBounds() derives, so the camera sat raised and could not be brought
      // back down. (A flag on the node, not a dynamic_cast per child per walk.)
      if (!child->contributesToSceneBounds())
        continue;

      // This child and its descendants in WORLD space: its combined local box
      // through its CACHED world matrix, the same 8-corner AABB re-fit this walk
      // used to do on a fresh vtkMatrix4x4 copy (getWorldTransform) per child.
      // Bit-identical for the affine transforms a scene holds (w stays 1). A
      // descendant kept out of the scene's bounds is left out at any depth: the
      // weather node's rain column, 12 km tall under its group, framed terrain_lab's
      // opening view from 13 km away.
      const cvc::bounding_box b = child->getSceneWorldBoundingBox();

      // Skip invalid bounding boxes (an invalid box comes back unchanged)
      if (b[0] > b[3] || b[1] > b[4] || b[2] > b[5]) {
        continue;
      }

      // Merge with combined bounds
      if (first) {
        combinedBounds = b;
        first = false;
      } else {
        combinedBounds[0] = std::min(combinedBounds[0], b[0]);
        combinedBounds[1] = std::min(combinedBounds[1], b[1]);
        combinedBounds[2] = std::min(combinedBounds[2], b[2]);
        combinedBounds[3] = std::max(combinedBounds[3], b[3]);
        combinedBounds[4] = std::max(combinedBounds[4], b[4]);
        combinedBounds[5] = std::max(combinedBounds[5], b[5]);
      }
    }
  }

  return combinedBounds;
}

// Multi-object graphics management
std::shared_ptr<GraphicsNode> SceneGraph::addGraphics(const std::string &name,
                                                      const cvc::geometry &geom) {
  cvc::thread_info ti(m_ctx, BOOST_CURRENT_FUNCTION);

  // Check if name already exists
  if (m_graphicsNodes.find(name) != m_graphicsNodes.end()) {
    m_ctx.log(0,
              "SceneGraph::addGraphics: Graphics object '" + name + "' already exists, replacing");
    removeGraphics(name);
  }

  // Create new geometry node using template factory (automatically creates proper state path)
  auto graphicsNode = m_graphicsRoot->addGraphicsChild<GeometryNode>(name);
  graphicsNode->setGeometry(geom);

  // One registration path for every node kind: it owns the lookup map, the
  // bounds tracking AND the world-bounds refresh. Inlining those here is what
  // let the grid miss added geometry for so long.
  registerGraphics(name, graphicsNode);

  // Remove null graphic since we now have real graphics
  removeNullGraphicIfPresent();

  // Notify dialogs that children collection has changed
  try {
    m_graphicsRoot->getState("children").touch();
  } catch (...) {
    // State might not exist yet
  }

  // Emit signal for dialogs
  markTreeChanged();
  graphicsChanged();

  return graphicsNode;
}

std::shared_ptr<GraphicsNode> SceneGraph::addGraphics(const std::string &name) {
  cvc::thread_info ti(m_ctx, BOOST_CURRENT_FUNCTION);

  // Check if name already exists
  if (m_graphicsNodes.find(name) != m_graphicsNodes.end()) {
    m_ctx.log(0,
              "SceneGraph::addGraphics: Graphics object '" + name + "' already exists, replacing");
    removeGraphics(name);
  }

  // Create new empty geometry node using template factory (automatically creates proper state path)
  auto graphicsNode = m_graphicsRoot->addGraphicsChild<GeometryNode>(name);

  registerGraphics(name, graphicsNode);

  // Remove null graphic since we now have real graphics
  removeNullGraphicIfPresent();

  // Notify dialogs that children collection has changed
  try {
    m_graphicsRoot->getState("children").touch();
  } catch (...) {
    // State might not exist yet
  }

  // Emit signal for dialogs
  markTreeChanged();
  graphicsChanged();

  return graphicsNode;
}

bool SceneGraph::hasGraphics(const std::string &name) const {
  return m_graphicsNodes.find(name) != m_graphicsNodes.end();
}

void SceneGraph::removeGraphics(const std::string &name) {
  cvc::thread_info ti(m_ctx, BOOST_CURRENT_FUNCTION);

  auto it = m_graphicsNodes.find(name);
  if (it == m_graphicsNodes.end()) {
    m_ctx.log(0, "SceneGraph::removeGraphics: Graphics object '" + name + "' not found");
    return;
  }

  auto graphicsNode = it->second;

  // Unlink from the graphics root and drop it from the lookup map. This may drop
  // the last reference and destroy the node. That is safe: scene nodes run their
  // state handlers synchronously (no handler thread can be touching this node),
  // and any main-thread callback still queued for it is weak-guarded (see
  // SceneNode::runOnMainThread), so it becomes a no-op once the node is gone.
  // No drain or join is needed — teardown here is race-free by construction.
  m_graphicsRoot->removeGraphicsChild(graphicsNode);
  m_graphicsNodes.erase(it);

  // Explicitly notify state tree that children have changed
  // This triggers dataChanged signals that dialogs are listening to
  try {
    m_graphicsRoot->getState("children").touch();
  } catch (...) {
    // State might not exist yet during initialization
  }

  // Emit signal for dialogs
  markTreeChanged();
  graphicsChanged();

  // If scene is now empty, add null graphic back
  ensureNullGraphicIfEmpty();

  // The set of graphics changed: let the grid shrink back to what is left.
  refreshWorldBounds();
}

std::shared_ptr<GraphicsNode> SceneGraph::getGraphics(const std::string &name) {
  auto it = m_graphicsNodes.find(name);
  if (it != m_graphicsNodes.end()) {
    return it->second;
  }
  // An alias, only after a miss: a node of that name itself always wins. One step: an alias of an
  // alias finds nothing.
  if (const auto a = m_aliases.find(name); a != m_aliases.end())
    if (const auto n = m_graphicsNodes.find(a->second); n != m_graphicsNodes.end())
      return n->second;
  return nullptr;
}

void SceneGraph::setAlias(const std::string &alias, const std::string &name) {
  if (alias.empty() || alias == name)
    return;
  m_aliases[alias] = name;
}

void SceneGraph::clearAlias(const std::string &alias) { m_aliases.erase(alias); }

std::string SceneGraph::aliasTarget(const std::string &alias) const {
  const auto a = m_aliases.find(alias);
  return a != m_aliases.end() ? a->second : std::string();
}

void SceneGraph::registerGraphics(const std::string &name, std::shared_ptr<GraphicsNode> node) {
  if (node) {
    m_graphicsNodes[name] = node;
    trackNodeBounds(node);
    // The set of graphics changed: the grid must enclose the new node, and
    // tracking alone would not do it (that only reacts to later MOVES).
    refreshWorldBounds();
  }
}

void SceneGraph::trackNodeBounds(const std::shared_ptr<GraphicsNode> &node) {
  if (!node)
    return;
  // When the node moves, FLAG the world bounds as stale; processEvents() runs
  // the recompute once, on the owner thread (updateGrid touches the VTK
  // grid/axis actors), however many nodes moved. transformChanged fires on the
  // mover's thread, so this only touches atomics and the render flag. The first
  // move since the last pump also requests a render, which the per-move
  // postEvent used to do as a side effect. The connection is owned here and dies
  // with the SceneGraph, so the captured `this` is safe.
  m_boundsConns.push_back(node->transformChanged.connect([this](GraphicsNode *) {
    markContentChanged(); // whether or not it left the world box
    if (!m_boundsDirty.exchange(true, std::memory_order_acq_rel))
      requestRender();
  }));
}

void SceneGraph::refreshWorldBounds() {
  // The grid is sized ONLY from here and from onGraphicsBoundsChanged(). Before
  // this existed the latter was the only caller, and it fires on
  // GraphicsNode::transformChanged — so the grid tracked geometry that MOVED and
  // was blind to geometry that was merely ADDED. A scene built once and never
  // animated therefore drew a grid that did not enclose its own contents, while
  // the graphics root's bbox (which auto-syncs to its children) did — which is
  // how the two came to disagree on screen.
  //
  // Compounding it, addGraphics() did not call registerGraphics(): it inlined
  // the same map-assign + trackNodeBounds pair, so four of five registration
  // sites had drifted apart and a hook added to one of them reached none of the
  // others. They all funnel through registerGraphics() now.
  //
  // Pinned by cvcgl_grid_bounds (8 failing checks before this change).
  //
  // Marshalled onto the owner thread: updateGrid() touches VTK actors.
  //
  // Coalesced: while one recompute is queued, further adds/removes ride on it --
  // it reads the scene when it RUNS, so it sees them all. Building a scene of N
  // nodes therefore costs one walk instead of N walks of up to N nodes each.
  if (m_boundsRefreshQueued.exchange(true, std::memory_order_acq_rel))
    return;
  postEvent([this]() {
    m_boundsRefreshQueued.store(false, std::memory_order_release);
    // This authoritative walk sees every move made so far, so a grow-only
    // follow-up still flagged for them would walk again for nothing. A node
    // that moves AFTER this point (a later event in the same drain) raises the
    // flag again and is covered at the end of processEvents().
    m_boundsDirty.store(false, std::memory_order_release);
    updateGrid(computeGraphicsBounds());
    requestRender();
  });
}

void SceneGraph::onGraphicsBoundsChanged() {
  // The world box sizes the grid, the axis and the graphics root's own box.
  // With all three hidden nothing on screen follows it, so the walk waits until
  // one is shown (catchUpWorldBounds, or the end of processEvents) -- for a
  // scene posing registered nodes every frame under hidden chrome that is a
  // whole walk of the scene per frame saved. Meanwhile the root's bounds (and
  // its "<prefix>.graphics.root.bounds" state key) do not grow over moves;
  // computeGraphicsBounds() is the live answer. A refresh (add/remove) still
  // runs: it is rare.
  if (!worldBoundsShown()) {
    m_boundsGrowDeferred.store(true, std::memory_order_relaxed);
    return;
  }
  cvc::bounding_box b = computeGraphicsBounds();
  // Grow-only: only resize the grid when graphics have moved OUTSIDE the current
  // world box (a node "left" it) — so in-bounds animation never jitters the grid.
  bool outside = false;
  for (int i = 0; i < 3; ++i)
    if (b[i] < m_worldBounds[i] || b[i + 3] > m_worldBounds[i + 3])
      outside = true;
  if (!outside)
    return;
  cvc::bounding_box grown;
  for (int i = 0; i < 3; ++i) {
    grown[i] = std::min(b[i], m_worldBounds[i]);
    grown[i + 3] = std::max(b[i + 3], m_worldBounds[i + 3]);
  }
  updateGrid(grown);
  requestRender();
}

// Volume graphics management
std::shared_ptr<VolumeNode> SceneGraph::addGraphics(const std::string &name,
                                                    const cvc::volume &vol) {
  cvc::thread_info ti(m_ctx, BOOST_CURRENT_FUNCTION);

  // Check if name already exists
  if (m_graphicsNodes.find(name) != m_graphicsNodes.end()) {
    m_ctx.log(0, "SceneGraph::addGraphics: Volume '" + name + "' already exists, replacing");
    removeGraphics(name);
  }

  // Create new volume node using template factory (automatically creates proper state path)
  auto volumeNode = m_graphicsRoot->addGraphicsChild<VolumeNode>(name);
  volumeNode->setVolume(vol);

  registerGraphics(name, volumeNode);

  // Remove null graphic since we now have real graphics
  removeNullGraphicIfPresent();

  // Update multi-volume rendering if needed
  updateVolumeRendering();

  // Notify dialogs that children collection has changed
  try {
    m_graphicsRoot->getState("children").touch();
  } catch (...) {
    // State might not exist yet
  }

  // Emit signal for dialogs
  markTreeChanged();
  graphicsChanged();

  return volumeNode;
}

cvc::bounding_box SceneGraph::computeVolumeBounds() const {
  cvc::bounding_box combinedBounds;
  bool first = true;

  // Helper function to process volume graphics nodes recursively
  std::function<void(const std::shared_ptr<GraphicsNode> &)> processBounds =
      [&](const std::shared_ptr<GraphicsNode> &node) {
        if (!node)
          return;

        // Check if this is a VolumeNode
        if (auto volNode = std::dynamic_pointer_cast<VolumeNode>(node)) {
          // Get volume if available
          if (volNode->hasVolume() && volNode->getVolume()) {
            cvc::bounding_box volBounds = volNode->getVolume()->boundingBox();

            if (first) {
              combinedBounds = volBounds;
              first = false;
            } else {
              // Expand to include this volume
              combinedBounds[0] = std::min(combinedBounds[0], volBounds[0]);
              combinedBounds[1] = std::min(combinedBounds[1], volBounds[1]);
              combinedBounds[2] = std::min(combinedBounds[2], volBounds[2]);
              combinedBounds[3] = std::max(combinedBounds[3], volBounds[3]);
              combinedBounds[4] = std::max(combinedBounds[4], volBounds[4]);
              combinedBounds[5] = std::max(combinedBounds[5], volBounds[5]);
            }
          }
        }

        // Process children recursively
        for (const auto &child : node->getGraphicsChildren()) {
          processBounds(child);
        }
      };

  // Start from unified graphics root (includes volumes)
  if (m_graphicsRoot) {
    processBounds(m_graphicsRoot);
  }

  return combinedBounds;
}

void SceneGraph::enableMultiVolumeRendering(bool enable) {
  if (m_multiVolumeRenderingEnabled == enable) {
    return; // No change
  }

  m_multiVolumeRenderingEnabled = enable;

  if (enable) {
    setupMultiVolumeRendering();
  } else {
    teardownMultiVolumeRendering();
  }
}

bool SceneGraph::isMultiVolumeRenderingEnabled() const { return m_multiVolumeRenderingEnabled; }

void SceneGraph::setupMultiVolumeRendering() {
  if (!m_renderer) {
    return;
  }

  // Create multi-volume if not already created
  if (!m_multiVolume) {
    m_multiVolume = vtkSmartPointer<vtkMultiVolume>::New();
  }

  // Collect all volume graphics nodes
  auto allVolumes = getAllVolumeGraphics();

  if (allVolumes.size() <= 1) {
    return; // No need for multi-volume rendering with 0 or 1 volume
  }

  // TODO: Implement proper multi-volume rendering with GraphicsNode architecture
  // For now, individual volumes are rendered separately
  // Remove individual volume props from renderer
  /*
  for (const auto& volNode : allVolumes) {
      volNode->removeFromRenderer(m_renderer);
  }

  // Add all volumes to the multi-volume
  int port = 0;
  for (const auto& volNode : allVolumes) {
      // Note: vtkMultiVolume SetVolume takes a port number, not a transform
      // Transforms should be already applied to individual vtkVolume actors
      m_multiVolume->SetVolume(vol, port++);
  }

  // Add multi-volume to renderer
  m_renderer->AddViewProp(m_multiVolume);
  */
}

void SceneGraph::teardownMultiVolumeRendering() {
  if (!m_renderer || !m_multiVolume) {
    return;
  }

  // TODO: Implement proper multi-volume teardown with GraphicsNode architecture
  // For now, individual volumes are rendered separately
  /*
  // Remove multi-volume from renderer
  m_renderer->RemoveViewProp(m_multiVolume);

  // Re-add individual volume props
  auto allVolumes = getAllVolumeGraphics();
  for (const auto& volNode : allVolumes) {
      volNode->addToRenderer(m_renderer);
  }
  */
}

void SceneGraph::updateVolumeRendering() {
  if (!m_renderer) {
    return;
  }

  size_t volumeCount = getVolumeGraphicsCount();

  // Enable multi-volume rendering if we have more than 1 volume
  if (volumeCount > 1 && !m_multiVolumeRenderingEnabled) {
    enableMultiVolumeRendering(true);
  } else if (volumeCount <= 1 && m_multiVolumeRenderingEnabled) {
    enableMultiVolumeRendering(false);
  }
}

void SceneGraph::ensureNullGraphicIfEmpty() {
  // With new architecture: NullGraphicNode IS the graphics root, always present
  // No need to add/remove it
}

void SceneGraph::removeNullGraphicIfPresent() {
  // With new architecture: NullGraphicNode IS the graphics root, always present
  // No need to add/remove it
}

// ── lighting ────────────────────────────────────────────────────────────────
// Directional lights, owned by the SCENE rather than by a renderer, so they
// survive setRenderer and can be re-applied to a second renderer. Seen from
// above, a sun at azimuth a sits toward (sin a, -cos a): 0 toward -Y, shining
// toward +Y, and 90 toward +X, growing counter-clockwise (not a compass
// bearing). Elevation is degrees above the horizon. The unit vector is derived
// here so callers never hand-roll the trigonometry.

namespace {
constexpr double kDeg = 3.14159265358979323846 / 180.0;
// Far enough away that vtkLight's position reads as a direction. VTK has no
// "infinite" directional light: a scene light is positional-or-not, and a
// non-positional one uses position-minus-focal-point as its direction.
constexpr double kSunDistance = 1.0e4;

// Where a non-positional vtkLight aimed at the origin sits for a sun at
// (azimuth, elevation). Both kinds of directional light go through this, so a
// LightNode sun and an addDirectionalLight sun are the same vtkLight.
void sunPosition(double azimuthDeg, double elevationDeg, double p[3]) {
  const double ce = std::cos(elevationDeg * kDeg), se = std::sin(elevationDeg * kDeg);
  p[0] = kSunDistance * ce * std::sin(azimuthDeg * kDeg);
  p[1] = -kSunDistance * ce * std::cos(azimuthDeg * kDeg);
  p[2] = kSunDistance * se;
}
} // namespace

std::shared_ptr<cvc::gl::LightNode> SceneGraph::addLight(const std::string &name) {
  cvc::thread_info ti(m_ctx, BOOST_CURRENT_FUNCTION);
  if (m_graphicsNodes.find(name) != m_graphicsNodes.end())
    removeGraphics(name);
  // Same factory the other nodes use, so the light gets a proper state path AND
  // lands in the graphics child list — which is what the light traversal walks.
  auto node = m_graphicsRoot->addGraphicsChild<cvc::gl::LightNode>(name);
  m_graphicsNodes[name] = node;
  removeNullGraphicIfPresent();
  try {
    m_graphicsRoot->getState("children").touch();
  } catch (...) {
  }
  applyLights(); // a new light lights the scene immediately
  return node;
}

void SceneGraph::lightsChanged() { applyLights(); }

void SceneGraph::beginLightBatch() { ++m_lightBatchDepth; }

void SceneGraph::endLightBatch() {
  if (m_lightBatchDepth > 0 && --m_lightBatchDepth == 0 && m_lightsDirty) {
    m_lightsDirty = false;
    applyLights();
  }
}

void SceneGraph::applyLights() {
  // Deferred inside a batch: rebuilding the whole light set per edit is what
  // turns a rig update into a shadow-bake storm.
  if (m_lightBatchDepth > 0) {
    m_lightsDirty = true;
    return;
  }
  if (!m_renderer)
    return;
  m_renderer->RemoveAllLights();
  for (const auto &l : m_lights) {
    vtkSmartPointer<vtkLight> light = vtkSmartPointer<vtkLight>::New();
    light->SetLightTypeToSceneLight();
    if (l.kind == LightDesc::Kind::Spot) {
      // Positional + a cone under 90 degrees. Both matter: VTK's shadow baker
      // skips any positional light whose cone reaches 90, and it is the cone
      // that concentrates the shadow map onto the lit area.
      light->SetPositional(true);
      light->SetPosition(l.px, l.py, l.pz);
      light->SetFocalPoint(l.tx, l.ty, l.tz);
      light->SetConeAngle(l.cone);
    } else {
      light->SetPositional(false); // directional: only the direction matters
      double sp[3];
      sunPosition(l.az, l.el, sp);
      light->SetPosition(sp);
      light->SetFocalPoint(0.0, 0.0, 0.0);
    }
    light->SetColor(l.r, l.g, l.b);
    light->SetIntensity(l.intensity);
    m_renderer->AddLight(light);
  }
  // LIGHTS THAT ARE NODES. Gathered from the graph, so a light is lit simply by
  // being in the scene — and its position is the node's WORLD transform, which
  // is what makes a light parented to a moving actor travel with it.
  std::size_t nodeLights = 0, nodeLightsDefined = 0;
  for (const auto &ln : getAllGraphicsOfType<cvc::gl::LightNode>()) {
    if (!ln)
      continue;
    ++nodeLightsDefined;
    if (!ln->isVisible()) // hiding a light turns it off, as expected
      continue;
    ++nodeLights;
    double px, py, pz, tx, ty, tz, r, g, b;
    ln->worldPosition(px, py, pz);
    ln->target(tx, ty, tz);
    ln->color(r, g, b);
    vtkSmartPointer<vtkLight> light = vtkSmartPointer<vtkLight>::New();
    light->SetLightTypeToSceneLight();
    if (ln->kind() == cvc::gl::LightNode::Kind::Directional) {
      // A sun is aimed by its azimuth/elevation alone. VTK takes a non-positional
      // light's direction from position minus focal point, and those used to be the
      // node's position and target, both the origin unless someone moved them: a
      // zero vector, so a declared sun added no light and its angles did nothing.
      double az, el, sp[3];
      ln->direction(az, el);
      sunPosition(az, el, sp);
      light->SetPositional(false);
      light->SetPosition(sp);
      light->SetFocalPoint(0.0, 0.0, 0.0);
    } else {
      light->SetPositional(true);
      light->SetPosition(px, py, pz);
      light->SetFocalPoint(tx, ty, tz);
      light->SetConeAngle(ln->cone());
    }
    light->SetColor(r, g, b);
    light->SetIntensity(ln->intensity());
    m_renderer->AddLight(light);
  }

  // With NO lights defined at all, hand the renderer back its default headlight
  // rather than leaving the scene unlit. But if the scene HAS light nodes and
  // they are merely hidden, respect that: silently substituting a headlight for
  // the light someone just switched off makes hiding look broken.
  if (m_lights.empty() && nodeLightsDefined == 0)
    m_renderer->CreateLight();
  requestRender();
}

int SceneGraph::addDirectionalLight(double azimuthDeg, double elevationDeg, double r, double g,
                                    double b, double intensity) {
  LightDesc d;
  d.id = m_nextLightId++;
  d.kind = LightDesc::Kind::Directional;
  d.az = azimuthDeg;
  d.el = elevationDeg;
  d.r = r;
  d.g = g;
  d.b = b;
  d.intensity = intensity;
  m_lights.push_back(d);
  applyLights();
  return d.id;
}

namespace {
// VTK drops a positional light with cone >= 90 from the shadow bake, so a cone
// of "90" means no shadow rather than a wide one. Clamp instead of surprising.
inline double clampCone(double deg) { return deg < 0.5 ? 0.5 : (deg > 89.5 ? 89.5 : deg); }
} // namespace

int SceneGraph::addSpotLight(double x, double y, double z, double tx, double ty, double tz,
                             double coneDeg, double r, double g, double b, double intensity) {
  LightDesc d;
  d.id = m_nextLightId++;
  d.kind = LightDesc::Kind::Spot;
  d.px = x;
  d.py = y;
  d.pz = z;
  d.tx = tx;
  d.ty = ty;
  d.tz = tz;
  d.cone = clampCone(coneDeg);
  d.r = r;
  d.g = g;
  d.b = b;
  d.intensity = intensity;
  m_lights.push_back(d);
  applyLights();
  return d.id;
}

int SceneGraph::addFillLight(double x, double y, double z, double tx, double ty, double tz,
                             double r, double g, double b, double intensity) {
  LightDesc d;
  d.id = m_nextLightId++;
  d.kind = LightDesc::Kind::Spot;
  d.px = x;
  d.py = y;
  d.pz = z;
  d.tx = tx;
  d.ty = ty;
  d.tz = tz;
  d.cone = 90.0; // >= 90 on purpose: VTK excludes it from the shadow bake
  d.r = r;
  d.g = g;
  d.b = b;
  d.intensity = intensity;
  m_lights.push_back(d);
  applyLights();
  return d.id;
}

void SceneGraph::setLightPosition(int id, double x, double y, double z) {
  for (auto &l : m_lights)
    if (l.id == id) {
      l.px = x;
      l.py = y;
      l.pz = z;
      applyLights();
      return;
    }
}

void SceneGraph::setLightTarget(int id, double tx, double ty, double tz) {
  for (auto &l : m_lights)
    if (l.id == id) {
      l.tx = tx;
      l.ty = ty;
      l.tz = tz;
      applyLights();
      return;
    }
}

void SceneGraph::setLightCone(int id, double coneDeg) {
  for (auto &l : m_lights)
    if (l.id == id) {
      l.cone = clampCone(coneDeg);
      applyLights();
      return;
    }
}

bool SceneGraph::lightCastsShadow(int id) const {
  for (const auto &l : m_lights)
    if (l.id == id)
      return l.kind == LightDesc::Kind::Directional || l.cone < 90.0;
  return false;
}

void SceneGraph::setLightDirection(int id, double azimuthDeg, double elevationDeg) {
  for (auto &l : m_lights)
    if (l.id == id) {
      l.az = azimuthDeg;
      l.el = elevationDeg;
      applyLights();
      return;
    }
}

void SceneGraph::setLightColor(int id, double r, double g, double b) {
  for (auto &l : m_lights)
    if (l.id == id) {
      l.r = r;
      l.g = g;
      l.b = b;
      applyLights();
      return;
    }
}

void SceneGraph::setLightIntensity(int id, double intensity) {
  for (auto &l : m_lights)
    if (l.id == id) {
      l.intensity = intensity;
      applyLights();
      return;
    }
}

void SceneGraph::removeLight(int id) {
  for (auto it = m_lights.begin(); it != m_lights.end(); ++it)
    if (it->id == id) {
      m_lights.erase(it);
      applyLights();
      return;
    }
}

void SceneGraph::clearLights() {
  m_lights.clear();
  applyLights();
}

std::size_t SceneGraph::numLights() const { return m_lights.size(); }

namespace {
double srgbToLinear(double c) { return std::pow(std::clamp(c, 0.0, 1.0), 2.2); }

unsigned char linearToSrgb8(double c) {
  return static_cast<unsigned char>(
      std::lround(255.0 * std::pow(std::clamp(c, 0.0, 1.0), 1 / 2.2)));
}

// The environment as an equirectangular image, its rows from straight down (the first) to
// straight up: each row is the horizon's colour at the level, blending (in linear light, by the
// square root of the sine of the elevation) toward the sky's straight up and the ground's
// straight down. 8-bit sRGB, so WebGL2 filters it without a float-texture extension.
vtkSmartPointer<vtkTexture> makeEnvironment(const double sky[3], const double horizon[3],
                                            const double ground[3]) {
  const int w = 128, h = 64;
  auto image = vtkSmartPointer<vtkImageData>::New();
  image->SetDimensions(w, h, 1);
  image->AllocateScalars(VTK_UNSIGNED_CHAR, 3);
  auto *px = static_cast<unsigned char *>(image->GetScalarPointer());
  for (int y = 0; y < h; ++y) {
    const double s = std::sin(((y + 0.5) / h - 0.5) * vtkMath::Pi());
    const double *toward = s >= 0.0 ? sky : ground;
    const double t = std::sqrt(std::abs(s));
    unsigned char rgb[3];
    for (int c = 0; c < 3; ++c)
      rgb[c] = linearToSrgb8(srgbToLinear(horizon[c]) * (1.0 - t) + srgbToLinear(toward[c]) * t);
    for (int x = 0; x < w; ++x)
      std::copy(rgb, rgb + 3, px + 3 * (y * w + x));
  }
  auto texture = vtkSmartPointer<vtkTexture>::New();
  texture->SetInputData(image);
  texture->SetColorModeToDirectScalars();
  texture->InterpolateOn();
  texture->MipmapOn();
  return texture;
}
} // namespace

void SceneGraph::setImageBasedLighting(bool on) {
  if (on == m_ibl)
    return;
  m_ibl = on;
  applyEnvironment();
  requestRender();
}

void SceneGraph::setEnvironment(const double sky[3], const double horizon[3],
                                const double ground[3]) {
  for (int c = 0; c < 3; ++c) {
    m_envSky[c] = std::clamp(sky[c], 0.0, 1.0);
    m_envHorizon[c] = std::clamp(horizon[c], 0.0, 1.0);
    m_envGround[c] = std::clamp(ground[c], 0.0, 1.0);
  }
  m_envTexture = nullptr; // made again from these, when lit
  applyEnvironment();
  requestRender();
}

void SceneGraph::resetEnvironment() {
  const double sky[3] = {0.50, 0.53, 0.60}, horizon[3] = {0.42, 0.42, 0.42},
               ground[3] = {0.20, 0.19, 0.18};
  setEnvironment(sky, horizon, ground);
}

void SceneGraph::environment(double sky[3], double horizon[3], double ground[3]) const {
  std::copy(m_envSky, m_envSky + 3, sky);
  std::copy(m_envHorizon, m_envHorizon + 3, horizon);
  std::copy(m_envGround, m_envGround + 3, ground);
}

vtkTexture *SceneGraph::environmentTexture() const { return m_envTexture.Get(); }

void SceneGraph::applyEnvironment() {
  if (!m_renderer)
    return;
  if (!m_ibl) {
    if (m_renderer->GetUseImageBasedLighting())
      m_renderer->UseImageBasedLightingOff();
    return;
  }
  if (!m_envTexture)
    m_envTexture = makeEnvironment(m_envSky, m_envHorizon, m_envGround);
  if (m_renderer->GetEnvironmentTexture() != m_envTexture.Get())
    m_renderer->SetEnvironmentTexture(m_envTexture, /*isSRGB=*/true);
  m_renderer->SetEnvironmentUp(0.0, 0.0, 1.0); // the scene's up, and its east
  m_renderer->SetEnvironmentRight(1.0, 0.0, 0.0);
  m_renderer->UseImageBasedLightingOn();
}

// Free a shadow pass's GL objects against the window they were made in, before
// the last reference to the pass goes. Only the baker holds any -- its FBO and
// shadow maps -- and vtkShadowMapBakerPass's destructor frees neither: it logs
// "FrameBufferObject/ShadowMaps/LightCameras should have been deleted in
// ReleaseGraphicsResources()" and they leak. GL, so the owner thread only.
// False when there is no window to free them against.
static bool releaseShadowGL(vtkRenderer *ren, vtkRenderPass *pass) {
  vtkRenderWindow *w = ren ? ren->GetRenderWindow() : nullptr;
  if (!w || !pass)
    return false;
  if (!w->IsCurrent())
    w->MakeCurrent();
  pass->ReleaseGraphicsResources(w);
  return true;
}

// The shadow bake's framebuffer: VTK's, with a StartNonOrtho that asks the driver whether the
// framebuffer is complete only for attachments it has not asked about yet. VTK's asks on every
// call, so every bake, once per casting light; on WebGL glCheckFramebufferStatus waits on the GPU
// process, and in the browser conference it was 8% of the CPU while walking, all of it in the bake.
// The answer cannot change while the color attachment (the light's map) and the size are the same:
// the depth buffer is the FBO's own, made once and sized with it.
class ShadowBakeFramebuffer : public vtkOpenGLFramebufferObject {
public:
  static ShadowBakeFramebuffer *New();
  vtkTypeMacro(ShadowBakeFramebuffer, vtkOpenGLFramebufferObject);

  // vtkOpenGLFramebufferObject::StartNonOrtho (VTK 9.5, BSD-3-Clause, Copyright (c) Ken Martin,
  // Will Schroeder, Bill Lorensen) for a bake into `map`, its status asked once per map and size.
  bool startBake(int width, int height, vtkTextureObject *map) {
    this->Bind();
    this->UpdateSize();
    if (this->LastSize[0] != width || this->LastSize[1] != height)
      vtkErrorMacro("FBO size does not match the size of its attachments!.");
    this->ActivateBuffers();
    for (const Checked &c : m_checked)
      if (c.map.GetPointer() == map && c.width == width && c.height == height)
        return true;
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      vtkErrorMacro("Frame buffer object was not initialized correctly.");
      this->CheckFrameBufferStatus(GL_FRAMEBUFFER);
      return false;
    }
    m_checked.push_back(Checked{map, width, height});
    return true;
  }

protected:
  ShadowBakeFramebuffer() = default;

private:
  struct Checked {
    vtkWeakPointer<vtkTextureObject> map; // weak: a new map at an old address is not this one
    int width = 0, height = 0;
  };
  std::vector<Checked> m_checked; // one per casting light, as a rule
  ShadowBakeFramebuffer(const ShadowBakeFramebuffer &) = delete;
  void operator=(const ShadowBakeFramebuffer &) = delete;
};
vtkStandardNewMacro(ShadowBakeFramebuffer);

// The baker's depth pass, restricted to the props that cast. vtkShadowMapBakerPass
// hands its opaque sequence every visible prop; this one passes on only those
// GraphicsNode::propCastsShadow() accepts, so a non-caster is left out of the
// maps rather than frozen into them at its last-baked pose.
//
// It also squares the light's camera. The baker makes the light's camera the
// active one and runs this pass to fill the map, so the projection is the one
// vtkOpenGLCamera::GetKeyMatrices builds, at the RENDERER's aspect
// (ren->GetTiledAspectRatio()). vtkShadowMapPass then looks the map up through
// the same camera at aspect 1 (GetProjectionTransformObject(1, -1, 1)). In a
// view that is not square the two disagree: every receiver reads the depth of a
// point stretched sideways from it by the window's aspect, often one nearer the
// light, so a lit surface shadows itself (under a sun, a ball dark but for a
// rim and wedges across a box's lit faces; spots the same). The tests' square
// windows hid it. Pinned at aspect 1, the bake matches the lookup at any window
// shape, and a resize leaves the maps valid.
class ShadowCasterFilterPass : public vtkRenderPass {
public:
  static ShadowCasterFilterPass *New();
  vtkTypeMacro(ShadowCasterFilterPass, vtkRenderPass);

  vtkSmartPointer<vtkRenderPass> Delegate; // VTK's camera -> lights -> opaque sequence
  cvc::app *App = nullptr; // the scene's: whose props cast (GraphicsNode::propCastsShadow)
  // Draw over what the framebuffer holds instead of clearing it first (StridedShadowBaker's
  // moving casters, over the static casters' depth), only inside Scissor (x, y, width, height)
  // when its width is not negative.
  bool Preserve = false;
  int Scissor[4] = {0, 0, -1, -1};

  void Render(const vtkRenderState *s) override {
    this->NumberOfRenderedProps = 0;
    if (!this->Delegate || !s)
      return;
    if (vtkCamera *light = s->GetRenderer()->GetActiveCamera()) {
      light->SetUseExplicitAspectRatio(true); // vtkSetMacro: no MTime bump once set
      light->SetExplicitAspectRatio(1.0);
    }
    m_props.clear();
    vtkProp **all = s->GetPropArray();
    for (int i = 0; i < s->GetPropArrayCount(); ++i)
      if (GraphicsNode::propCastsShadow(*App, all[i]))
        m_props.push_back(all[i]);
    vtkRenderState casters(s->GetRenderer());
    casters.SetPropArrayAndCount(m_props.data(), static_cast<int>(m_props.size()));
    casters.SetFrameBuffer(s->GetFrameBuffer());
    casters.SetRequiredKeys(s->GetRequiredKeys());
    // vtkCameraPass::Render (VTK 9.5) without its clear: the viewport and scissor over the whole
    // framebuffer, then its delegate.
    auto *camera = vtkCameraPass::SafeDownCast(this->Delegate);
    auto *fbo = vtkOpenGLFramebufferObject::SafeDownCast(s->GetFrameBuffer());
    auto *win = vtkOpenGLRenderWindow::SafeDownCast(s->GetRenderer()->GetRenderWindow());
    if (Preserve && camera && camera->GetDelegatePass() && fbo && win) {
      vtkOpenGLState *ostate = win->GetState();
      int size[2];
      fbo->GetLastSize(size);
      vtkOpenGLState::ScopedglViewport vsaver(ostate);
      vtkOpenGLState::ScopedglScissor ssaver(ostate);
      vtkOpenGLState::ScopedglEnableDisable stsaver(ostate, GL_SCISSOR_TEST);
      ostate->vtkglViewport(0, 0, size[0], size[1]);
      ostate->vtkglEnable(GL_SCISSOR_TEST);
      if (Scissor[2] >= 0)
        ostate->vtkglScissor(Scissor[0], Scissor[1], Scissor[2], Scissor[3]);
      else
        ostate->vtkglScissor(0, 0, size[0], size[1]);
      camera->GetDelegatePass()->Render(&casters);
      this->NumberOfRenderedProps = camera->GetDelegatePass()->GetNumberOfRenderedProps();
      return;
    }
    this->Delegate->Render(&casters);
    this->NumberOfRenderedProps = this->Delegate->GetNumberOfRenderedProps();
  }

  void ReleaseGraphicsResources(vtkWindow *w) override {
    if (this->Delegate)
      this->Delegate->ReleaseGraphicsResources(w);
  }

protected:
  ShadowCasterFilterPass() = default;

private:
  std::vector<vtkProp *> m_props;
  ShadowCasterFilterPass(const ShadowCasterFilterPass &) = delete;
  void operator=(const ShadowCasterFilterPass &) = delete;
};
vtkStandardNewMacro(ShadowCasterFilterPass);

// A shadow baker that only re-bakes every Nth frame. The base pass re-renders the
// whole scene depth from every light whenever geometry has moved; for a scene that
// deforms every frame (a swaying forest) that is the dominant cost, yet the shadows
// barely change between frames. On a skip frame we call SetUpToDate() instead of
// baking, which leaves the last-baked depth maps in place and tells the downstream
// vtkShadowMapPass they are current, so it samples them — a stale-by-a-frame shadow
// that is invisible for slow motion. Interval is read live from the SceneGraph.
//
// It also bakes the casters that hold still apart from the ones that move (CacheStatic). Over a
// city, a frame where vehicles moved used to re-draw every building and the terrain into the maps
// as well, and that was the bake's whole cost. Each caster is sorted by what it has done: one
// that changed (moved, deformed, restyled) within the last kStaticAfter checks, or joined since
// the last whole bake, is moving; the rest are static. A whole bake draws the static casters,
// keeps aside their colour and depth where the moving casters are about to be drawn (their
// bounds through the light's camera), and draws the moving casters over them, depth-tested: the
// maps hold what one draw of every caster would. While only moving casters change, a bake puts
// back the texels it kept aside, keeps aside those under the moving casters' new places, and
// draws them there: a few small copies and the moving casters' draws, never the static ones.
// Whatever makes the static casters' depth stale -- a light, the focus, a static caster changing,
// joining the static set or leaving it, a moving one leaving the bounds the light cameras were
// fitted to -- makes a whole bake, which sorts the casters again. The saved texels cost a second
// map and depth buffer per casting light, made the first time both kinds of caster are there.
class StridedShadowBaker : public vtkShadowMapBakerPass {
public:
  static StridedShadowBaker *New();
  vtkTypeMacro(StridedShadowBaker, vtkShadowMapBakerPass);

  cvc::app *App = nullptr; // the scene's: whose props cast (GraphicsNode::propCastsShadow)
  int Interval = 1;
  // Set by SceneGraph::invalidateShadowBake(): bake on the next Render() however
  // the interval falls, then clear. The cadence counter is left alone.
  bool ForceNext = false;
  // SceneGraph::setShadowFocus: each light's map aimed at this sphere (FocusRadius > 0).
  double Focus[3] = {0.0, 0.0, 0.0};
  double FocusRadius = 0.0;
  // SceneGraph::setShadowStaticCache: keep the static casters' maps, re-draw only moving ones.
  bool CacheStatic = true;
  // SceneGraph::shadowBakeStats: bakes made (shadowBakes), of them the whole ones, and the casters
  // in the static maps and drawn over them at the last bake (0 and 0 while nothing is cached).
  std::uint64_t Bakes = 0;
  std::uint64_t WholeBakes = 0;
  std::size_t StaticCasters = 0;
  std::size_t MovingCasters = 0;
  double MapShare = 0.0; // of the maps' texels, the share the last bake drew into

  // Where `p` stood at the last bake (its vtkProp3D matrix, row-major), if it was a caster then
  // and is still alive; else null. The shadow pass shades a caster that has moved since as it
  // stood then (FilteredShadowMapPass::SetShaderParameters).
  const double *BakedPose(const vtkProp *p) const {
    const auto it = m_bakedPoses.find(p);
    return it != m_bakedPoses.end() && it->second.prop.Get() == p ? it->second.matrix : nullptr;
  }

  // GL objects made by a bake: the FBO and the shadow maps, the static ones too. None before the
  // first bake (or after a release), when the window may have no context yet.
  bool HoldsGLObjects() const {
    return this->FrameBufferObject != nullptr || this->ShadowMaps != nullptr || !m_static.empty() ||
           !m_live.empty();
  }

  // VTK's release, and the static maps'. With the maps gone, the next Render() bakes new ones
  // whatever changed: the shadow pass would otherwise read maps that are not there.
  void ReleaseGraphicsResources(vtkWindow *w) override {
    releaseStatic(w, 0);
    this->Superclass::ReleaseGraphicsResources(w);
    this->LastRenderTime = vtkTimeStamp();
    ForceNext = true;
  }

  // The map size, applied to maps already baked too. VTK reads Resolution only
  // when it creates a map, so a baker that has baked would go on drawing into
  // its old maps: free them and the FBO against ren's window, and make the next
  // Render() bake new ones (VTK's own test then sees every light as changed).
  void SetMapResolution(unsigned int pixels, vtkRenderer *ren) {
    if (pixels == this->Resolution)
      return;
    this->SetResolution(pixels);
    if (!HoldsGLObjects() || !releaseShadowGL(ren, this))
      return;
    this->LastRenderTime = vtkTimeStamp();
    ForceNext = true;
  }

  void Render(const vtkRenderState *s) override {
    // Skipping a bake is only safe while the SET OF SHADOW-CASTING LIGHTS is unchanged.
    //
    // vtkShadowMapBakerPass sizes its ShadowMaps vector inside Render(), and
    // only when NeedUpdate is set. SetUpToDate() clears NeedUpdate without
    // resizing, so on a skipped frame the downstream vtkShadowMapPass walks the
    // renderer's CURRENT light list while indexing the PREVIOUS bake's vector:
    //
    //     map = (*GetShadowMaps())[shadowingLightIndex];   // no bounds check
    //     map->Activate();
    //
    // Add a caster (raise the wash count, un-hide a light, "All on") and that
    // index runs past size() and dereferences garbage. REMOVE one and the loop
    // just ends early with every index valid — which is exactly why decreasing
    // the wash count looked fine and increasing it did not.
    const std::size_t casters = countShadowCasters(s);
    const bool due = (Interval <= 1) || (m_counter % static_cast<unsigned long>(Interval)) == 0;
    // On a due frame, bake only if something that can change the maps changed
    // (scan). VTK alone re-bakes when ANY prop changed: a vehicle
    // marked a non-caster moving, a fog texture repainted, an overlay restyled.
    // A focus that moved a fiftieth of its radius (or changed size, or came or went) is a new
    // map: the maps cover a different patch of the scene. Due frames only, like the rest.
    const bool focusMoved = due && focusChanged();
    Scan sc;
    const bool scanned = due && scan(s, sc);
    const bool inputsChanged =
        (scanned && (sc.lights || sc.staticChanged || sc.escaped)) || focusMoved;
    // Only moving casters changed: draw them over the static maps, if there are any to draw over
    // and the moving casters are not mostly ones that have stopped (a whole bake makes those
    // static, and the bakes after it cheaper).
    const bool moving = scanned && sc.movingChanged;
    const bool cache = CacheStatic && cacheUsable(s);
    const bool redraw = moving && cache && m_staticValid && this->ShadowMaps &&
                        m_static.size() == this->ShadowMaps->size() && !sc.settled();
    if (ForceNext || casters != m_bakedCasters || inputsChanged || (moving && !redraw)) {
      // VTK's own test can miss what ours saw: a prop that started or stopped
      // casting has not itself changed. Make it bake whatever its test says.
      if (inputsChanged || moving)
        this->LastRenderTime = vtkTimeStamp();
      if (!scanned)
        scan(s, sc); // the casters to sort
      std::vector<vtkProp *> still, moved;
      sortCasters(sc, still, moved);
      const bool layered = cache && !still.empty() && !moved.empty();
      // Bakes if anything at all changed; resizes ShadowMaps.
      m_drawnTexels = 0.0;
      bake(s, layered ? &still : nullptr, layered ? &moved : nullptr);
      m_bakedCasters = casters;
      ForceNext = false;
      if (this->GetNeedUpdate()) {
        ++Bakes;
        ++WholeBakes;
        noteBake(still, moved, layered);
        noteShare(casters);
        std::copy(Focus, Focus + 3, m_bakedFocus);
        m_bakedFocusRadius = FocusRadius;
      }
    } else if (redraw) {
      m_drawnTexels = 0.0;
      bake(s, nullptr, &sc.movingProps, /*movingOnly=*/true);
      for (vtkProp *p : sc.movingProps) // the maps hold them where they stand now
        notePose(p);
      ++Bakes;
      noteShare(casters);
      m_movingSet = sc.movingSet;
      MovingCasters = sc.movingSet.count;
      m_lastBake.Modified();
    } else {
      this->SetUpToDate(); // reuse the last-baked maps this frame
    }
    ++m_counter;
  }

protected:
  StridedShadowBaker() = default;

  // VTK's bake fragment, plus one: each texel drawn holds 1 + exp(c * depth), so it can never be
  // mistaken for the clear (the renderer's background, at most 1). See bake().
  bool PreReplaceShaderValues(std::string &vertexShader, std::string &geometryShader,
                              std::string &fragmentShader, vtkAbstractMapper *mapper,
                              vtkProp *prop) override {
    if (!this->Superclass::PreReplaceShaderValues(vertexShader, geometryShader, fragmentShader,
                                                  mapper, prop))
      return false;
    vtkShaderProgram::Substitute(fragmentShader, "gl_FragData[0].r = exp(depthC * ldepth);",
                                 "gl_FragData[0].r = 1.0 + exp(depthC * ldepth);", false);
    return true;
  }

  // A textured caster's bake: VTK's texture code runs after the depth is written and multiplies
  // gl_FragData[0] by the texture's colour, so the stored 1 + exp(c * depth) was scaled by each
  // texel's brightness and read back nearer the light than the surface: a textured ground (a
  // city's aerial image) shadowed itself, darker where the image is darker, and a dark enough
  // texel fell under the "nothing drawn" threshold and read lit. The bake keeps its depth; the
  // texture only contributes its alpha, so a cut-out (a leaf's transparent texels) still casts
  // nothing where it is clear.
  bool PostReplaceShaderValues(std::string &vertexShader, std::string &geometryShader,
                               std::string &fragmentShader, vtkAbstractMapper *mapper,
                               vtkProp *prop) override {
    vtkShaderProgram::Substitute(fragmentShader, "gl_FragData[0] = gl_FragData[0] * tcolor;",
                                 "gl_FragData[0].a = gl_FragData[0].a * tcolor.a;", true);
    return this->Superclass::PostReplaceShaderValues(vertexShader, geometryShader, fragmentShader,
                                                     mapper, prop);
  }

  bool focusChanged() const {
    if ((FocusRadius > 0.0) != (m_bakedFocusRadius > 0.0))
      return true;
    if (FocusRadius <= 0.0)
      return false;
    const double step = 0.02 * FocusRadius;
    const double d = std::sqrt((Focus[0] - m_bakedFocus[0]) * (Focus[0] - m_bakedFocus[0]) +
                               (Focus[1] - m_bakedFocus[1]) * (Focus[1] - m_bakedFocus[1]) +
                               (Focus[2] - m_bakedFocus[2]) * (Focus[2] - m_bakedFocus[2]));
    return d > step || std::fabs(FocusRadius - m_bakedFocusRadius) > step;
  }

  // Aim a light camera VTK built (BuildCameraLight, fitted to the whole scene) at the focus
  // sphere by its window alone. The camera stays where VTK put it, looking the same way, with the
  // same depth range (the whole scene's along its view, so anything between the light and the
  // sphere still casts into it); its window narrows to the sphere and moves over it
  // (vtkCamera::SetWindowCenter: an off-axis view). The window's half-size is a step of a fixed
  // ladder, kFocusSteps to a doubling, and its centre a whole number of texels from the view's
  // axis. So as the focus moves, the map moves over the scene in whole texels at one texel
  // size: a caster that stands still is drawn into the same texels relative to the scene, and a
  // receiver that stands still reads the same taps, bake after bake. It used to be aimed at the
  // sphere instead (a spot's axis turned toward it, a parallel view centred on it, each just as
  // wide), so each re-aim turned, moved and resized the texel grid by a fraction of a texel, and
  // every shadow's edge, and the acne on any surface the light grazes, jumped with it at once:
  // under a focus that followed a moving camera the shadows flashed every few frames.
  //
  // A step is kept until the sphere needs one two steps smaller (a step of hysteresis), so a
  // sphere whose size hovers at a step's edge does not resize the map at every re-aim. A sphere
  // the light's own view does not narrow (as wide as the cone or the scene, or reaching behind a
  // spot) leaves VTK's view.
  static constexpr int kFocusSteps = 8;
  static constexpr int kNoStep = std::numeric_limits<int>::min();
  static constexpr double kParallelSnap = 4.0; // texels; see the centre below
  void aimAtFocus(vtkCamera *cam, std::size_t light) {
    if (m_focusSteps.size() <= light)
      m_focusSteps.resize(light + 1, kNoStep);
    double q[4] = {Focus[0], Focus[1], Focus[2], 1.0};
    cam->GetViewTransformMatrix()->MultiplyPoint(q, q); // the focus in the light's view
    const double r = FocusRadius;
    double lo[2], hi[2], full;
    if (cam->GetParallelProjection()) {
      // Across a parallel view the sphere covers its centre +- its radius.
      for (int k = 0; k < 2; ++k) {
        lo[k] = q[k] - r;
        hi[k] = q[k] + r;
      }
      full = cam->GetParallelScale();
    } else {
      // On a spot's image plane, a unit ahead: where the planes through the eye that touch the
      // sphere cut it, per axis, (x - u z)^2 = r^2 (1 + u^2) for the sphere's centre at x across
      // and z ahead.
      const double z = -q[2];
      if (z <= r)
        return; // the sphere reaches the light
      const double zr = z * z - r * r;
      for (int k = 0; k < 2; ++k) {
        const double x = q[k], d = r * std::sqrt(x * x + zr);
        lo[k] = (x * z - d) / zr;
        hi[k] = (x * z + d) / zr;
      }
      full = std::tan(vtkMath::RadiansFromDegrees(0.5 * cam->GetViewAngle()));
    }
    const double need = 0.5 * std::max(hi[0] - lo[0], hi[1] - lo[1]);
    if (!(need > 0.0) || !(need < full))
      return;
    int &held = m_focusSteps[light];
    int step = static_cast<int>(std::ceil(kFocusSteps * std::log2(need)));
    if (held != kNoStep && step == held - 1)
      step = held;
    held = step;
    const double half = std::exp2(static_cast<double>(step) / kFocusSteps);
    if (!(half < full))
      return;
    // A texel is 2 / Resolution of the window's half-size, the unit of its centre. A parallel
    // view's centre moves in steps of kParallelSnap texels. On Apple's software renderer (macOS
    // CI) a directional light's map moved by 11 texels across moved its shadows (about 15,500
    // px of 230k a step in cvcgl_shadow_focus_stable), and by 12 moved next to none (0, 127
    // and 0 px); a spot's moved by 13 changed 1 px there. VTK fits a directional light's view
    // to every prop's bounds, so its window can lie hundreds of half-widths off the axis
    // (about 780 in that test); a spot's lies near its axis.
    const double texels = 0.5 * std::max(1u, this->Resolution);
    const double snap = cam->GetParallelProjection() ? kParallelSnap : 1.0;
    const double cx = snap * std::round(0.5 * (lo[0] + hi[0]) / half * texels / snap) / texels;
    const double cy = snap * std::round(0.5 * (lo[1] + hi[1]) / half * texels / snap) / texels;
    if (cam->GetParallelProjection())
      cam->SetParallelScale(half);
    else
      cam->SetViewAngle(2.0 * vtkMath::DegreesFromRadians(std::atan(half)));
    cam->SetWindowCenter(cx, cy);
  }

  // vtkShadowMapBakerPass::Render (VTK 9.5, BSD-3-Clause, Copyright (c) Ken Martin, Will
  // Schroeder, Bill Lorensen), with five changes:
  //   - each light camera's window is moved onto the focus (aimAtFocus) after BuildCameraLight,
  //     when there is one;
  //   - the bake's shader keys go on EVERY prop it draws (PreRender(&s2)), not only on those the
  //     main camera kept after culling (VTK's PreRender(s)). A caster out of view otherwise draws
  //     into the map with its own shader -- its colour, not its depth -- which the exponential
  //     lookup happened to read as an occluder in front of everything, and a depth lookup cannot;
  //   - (PreReplaceShaderValues) a drawn texel holds 1 + exp(c * depth), at least 2: the renderer
  //     clears each map to its background (its red, or a gradient's), anywhere in [0, 1], and
  //     FilteredShadowMapPass must tell an empty texel from a caster at the light's near plane,
  //     whose exp(c * 0) = 1 a pale background's red comes close to;
  //   - its framebuffer is a ShadowBakeFramebuffer, which checks that it is complete once per
  //     light's map rather than in every bake;
  //   - the static casters' maps (see the class comment): given `still` and `moving`, it draws
  //     `still` into the static maps and then `moving` over a copy of them (the layered whole
  //     bake); with `movingOnly`, only the second half, with the light cameras and static maps
  //     of the last whole bake and no update test (Render has seen a moving caster change).
  // Otherwise as VTK has it: the same props, update test, maps, FBO and passes. But not VTK's
  // vtkOpenGL{Clear,Check}ErrorMacro around it: those report only in a build without NDEBUG, so
  // VTK's own compile away in the VTK we link, and here they would report in libcvc's Debug
  // builds the draws VTK raises on its own. VTK's low-memory mapper raises GL_INVALID_OPERATION in
  // the first bake after vtkOpenGLShaderCache::ReleaseGraphicsResources() (and
  // GL_INVALID_VALUE in that frame's main pass), on its stock draw path and through
  // vtkShadowMapBakerPass::Render alike (cvcgl_lowmem_fastdraw's lifecycle step).
  void bake(const vtkRenderState *s, const std::vector<vtkProp *> *still,
            const std::vector<vtkProp *> *moving, bool movingOnly = false) {
    this->NumberOfRenderedProps = 0;
    auto *r = static_cast<vtkOpenGLRenderer *>(s->GetRenderer());
    auto *context = static_cast<vtkOpenGLRenderWindow *>(r->GetRenderWindow());
    vtkOpenGLState *ostate = context->GetState();
    if (!this->OpaqueSequence)
      return;
    vtkOpenGLState::ScopedglEnableDisable ssaver(ostate, GL_SCISSOR_TEST);
    ostate->vtkglDisable(GL_SCISSOR_TEST);

    vtkLightCollection *lights = r->GetLights();
    std::vector<vtkProp *> propArray;
    if (!movingOnly) {
      this->HasShadows = false;
      bool hasLight = false;
      lights->InitTraversal();
      for (vtkLight *l = lights->GetNextItem(); !hasLight && l; l = lights->GetNextItem())
        hasLight = l->GetSwitch() && this->LightCreatesShadow(l);
      vtkMTimeType latestPropTime = 0;
      if (hasLight) {
        vtkCollectionSimpleIterator pit;
        vtkPropCollection *props = r->GetViewProps();
        props->InitTraversal(pit);
        while (vtkProp *p = props->GetNextProp(pit)) {
          latestPropTime = std::max(latestPropTime, p->GetMTime());
          if (p->GetVisibility())
            propArray.push_back(p);
        }
      }
      this->HasShadows = !propArray.empty();
      if (!this->HasShadows)
        return;

      this->NeedUpdate = this->LastRenderTime < lights->GetMTime();
      lights->InitTraversal();
      for (vtkLight *l = lights->GetNextItem(); !this->NeedUpdate && l; l = lights->GetNextItem())
        this->NeedUpdate = this->LastRenderTime < l->GetMTime();
      if (!this->NeedUpdate)
        this->NeedUpdate = this->LastRenderTime < r->GetViewProps()->GetMTime() ||
                           this->LastRenderTime < latestPropTime;
      for (std::size_t i = 0; !this->NeedUpdate && i < propArray.size(); ++i)
        this->NeedUpdate = this->LastRenderTime < propArray[i]->GetMTime();
      if (!this->NeedUpdate)
        return;
    }
    this->NeedUpdate = true;

    const bool autoLight = r->GetAutomaticLightCreation() == 1;
    vtkCamera *realCamera = r->GetActiveCamera();
    realCamera->Register(this);
    if (!this->FrameBufferObject) {
      this->FrameBufferObject = ShadowBakeFramebuffer::New();
      this->FrameBufferObject->SetContext(context);
      context->GetState()->PushFramebufferBindings();
      this->FrameBufferObject->Resize(this->Resolution, this->Resolution);
      this->FrameBufferObject->Bind();
      this->FrameBufferObject->AddDepthAttachment();
    } else {
      context->GetState()->PushFramebufferBindings();
    }
    this->FrameBufferObject->Bind();

    std::size_t numberOfShadowLights = 0;
    lights->InitTraversal();
    for (vtkLight *l = lights->GetNextItem(); l; l = lights->GetNextItem())
      if (l->GetSwitch() && this->LightCreatesShadow(l))
        ++numberOfShadowLights;
    if (this->ShadowMaps && this->ShadowMaps->size() != numberOfShadowLights) {
      delete this->ShadowMaps;
      this->ShadowMaps = nullptr;
    }
    if (!this->ShadowMaps) {
      this->ShadowMaps = new std::vector<vtkSmartPointer<vtkTextureObject>>();
      this->ShadowMaps->resize(numberOfShadowLights);
    }
    if (this->LightCameras && this->LightCameras->size() != numberOfShadowLights) {
      delete this->LightCameras;
      this->LightCameras = nullptr;
    }
    if (!this->LightCameras) {
      this->LightCameras = new std::vector<vtkSmartPointer<vtkCamera>>();
      this->LightCameras->resize(numberOfShadowLights);
    }
    if (still)
      releaseStatic(context, numberOfShadowLights); // a light fewer: its saved map
    else if (!movingOnly && !CacheStatic)
      releaseStatic(context, 0); // the cache switched off
    if (still) {
      m_static.resize(numberOfShadowLights);
      if (numberOfShadowLights <= 1)
        releaseLive(context); // one light: it draws through the baker's own framebuffer
    }
    r->SetAutomaticLightCreation(false);
    r->UpdateLightsGeometryToFollowCamera();

    if (!movingOnly) {
      vtkMath::UninitializeBounds(m_bakedBounds);
      bool first = true;
      vtkCollectionSimpleIterator cookie;
      vtkPropCollection *props = r->GetViewProps();
      props->InitTraversal(cookie);
      while (vtkProp *prop = props->GetNextProp(cookie)) {
        const double *b = prop->GetBounds();
        if (!b)
          continue;
        for (int k = 0; k < 6; k += 2) {
          m_bakedBounds[k] = first ? b[k] : std::min(m_bakedBounds[k], b[k]);
          m_bakedBounds[k + 1] = first ? b[k + 1] : std::max(m_bakedBounds[k + 1], b[k + 1]);
        }
        first = false;
      }
    }

    // Each light camera's render updates the light transforms relative to it: keep the
    // originals to restore before building the next light's camera.
    std::map<vtkLight *, vtkSmartPointer<vtkMatrix4x4>> cached;
    lights->InitTraversal();
    for (vtkLight *l = lights->GetNextItem(); l; l = lights->GetNextItem()) {
      if (!l->GetSwitch() || !this->LightCreatesShadow(l) || !l->GetTransformMatrix()) {
        cached[l] = nullptr;
      } else {
        cached[l] = vtkSmartPointer<vtkMatrix4x4>::New();
        cached[l]->DeepCopy(l->GetTransformMatrix());
      }
    }

    if (movingOnly) {
      drawLayer(r, *moving, Layer::Moving, cached);
    } else if (still) {
      drawLayer(r, *still, Layer::Static, cached);
      drawLayer(r, *moving, Layer::OverStatic, cached);
    } else {
      drawLayer(r, propArray, Layer::All, cached);
    }
    this->LastRenderTime.Modified();
    context->GetState()->PopFramebufferBindings();
    r->SetActiveCamera(realCamera);
    realCamera->UnRegister(this);
    ostate->vtkglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    ostate->vtkglEnable(GL_DEPTH_TEST);
    ostate->vtkglDepthFunc(GL_LEQUAL);
    r->SetAutomaticLightCreation(autoLight);
  }

  // Free the per-light framebuffers (liveFramebuffer) against w (current).
  void releaseLive(vtkWindow *w) {
    for (auto &f : m_live)
      if (f)
        f->ReleaseGraphicsResources(w);
    m_live.clear();
  }

  // Free the saved maps from light `from` on, against w (current); with them all, none is valid,
  // and the per-light framebuffers go too.
  void releaseStatic(vtkWindow *w, std::size_t from) {
    for (std::size_t i = from; i < m_static.size(); ++i) {
      if (m_static[i].fbo)
        m_static[i].fbo->ReleaseGraphicsResources(w);
      if (m_static[i].map)
        m_static[i].map->ReleaseGraphicsResources(w);
    }
    if (from < m_static.size())
      m_static.resize(from);
    if (from == 0) {
      m_staticValid = false;
      releaseLive(w);
    }
  }

  // What a drawLayer() draws into each casting light's map, the one the lookup reads: every caster
  // (All), or the static ones (Static, a whole bake's first half), each light's camera fitted to
  // the scene first and the map cleared; or, with the cameras as they are, the moving casters over
  // it (see drawLayer's save-under): right after the static ones (OverStatic), or in place of the
  // last bake's moving casters (Moving).
  enum class Layer { All, Static, OverStatic, Moving };

  // Texels [x0, x1) x [y0, y1) of a map.
  struct TexelRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
    TexelRect &operator|=(const TexelRect &o) {
      if (o.empty())
        return *this;
      if (empty())
        return *this = o;
      x0 = std::min(x0, o.x0);
      y0 = std::min(y0, o.y0);
      x1 = std::max(x1, o.x1);
      y1 = std::max(y1, o.y1);
      return *this;
    }
    bool overlaps(const TexelRect &o) const {
      return !empty() && !o.empty() && x0 < o.x1 && o.x0 < x1 && y0 < o.y1 && o.y0 < y1;
    }
    double area() const {
      return empty() ? 0.0 : static_cast<double>(x1 - x0) * static_cast<double>(y1 - y0);
    }
  };

  // The props' footprints (see footprint) as a few rectangles: merged where one rectangle around
  // two covers at most twice what they do (a vehicle and its wheels, the vehicles of a convoy, a
  // caster now and at the last bake), and all of them as one past 16, so a bake makes a few
  // copies, not one a caster, while casters far apart are not copied with all between them.
  static void footprints(vtkCamera *cam, const std::vector<vtkProp *> &props, int res,
                         std::vector<TexelRect> &out) {
    vtkMatrix4x4 *m = cam->GetCompositeProjectionTransformMatrix(1.0, -1.0, 1.0);
    for (vtkProp *p : props) {
      const TexelRect r = footprint(m, p, res);
      if (!r.empty())
        out.push_back(r);
    }
  }
  static void mergeRects(std::vector<TexelRect> &rects) {
    for (bool merged = true; merged;) {
      merged = false;
      for (std::size_t i = 0; i < rects.size() && !merged; ++i)
        for (std::size_t j = i + 1; j < rects.size(); ++j)
          if (rects[i].overlaps(rects[j]) || [&] {
                TexelRect u = rects[i];
                u |= rects[j];
                return u.area() <= 2.0 * (rects[i].area() + rects[j].area());
              }()) {
            rects[i] |= rects[j];
            rects.erase(rects.begin() + static_cast<std::ptrdiff_t>(j));
            merged = true;
            break;
          }
    }
    if (rects.size() > 16) {
      TexelRect all;
      for (const TexelRect &r : rects)
        all |= r;
      rects.assign(1, all);
    }
  }

  // The texels of a res x res map drawn through `m` (a light camera's, at aspect 1, as
  // ShadowCasterFilterPass draws) that a prop's bounds cover, two texels wider all round; none
  // for empty bounds, and the whole map where they cannot be projected (a corner behind a spot's
  // eye, a prop without bounds).
  static TexelRect footprint(vtkMatrix4x4 *m, vtkProp *p, int res) {
    const TexelRect whole{0, 0, res, res};
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    const double *b = p->GetBounds();
    if (!b)
      return whole;
    if (b[0] > b[1])
      return TexelRect{}; // nothing to draw
    for (int c = 0; c < 8; ++c) {
      const double in[4] = {b[c & 1], b[2 + ((c >> 1) & 1)], b[4 + ((c >> 2) & 1)], 1.0};
      double out[4];
      m->MultiplyPoint(in, out);
      if (!(out[3] > 1e-12))
        return whole;
      for (int k = 0; k < 2; ++k) {
        const double t = (0.5 * out[k] / out[3] + 0.5) * res;
        lo[k] = std::min(lo[k], t);
        hi[k] = std::max(hi[k], t);
      }
    }
    auto clamp = [res](double v) {
      return static_cast<int>(std::max(0.0, std::min(static_cast<double>(res), v)));
    };
    return TexelRect{clamp(std::floor(lo[0]) - 2.0), clamp(std::floor(lo[1]) - 2.0),
                     clamp(std::ceil(hi[0]) + 2.0), clamp(std::ceil(hi[1]) + 2.0)};
  }

  // One map per casting light, as bake() reads them: R32F, NEAREST, clamped.
  static vtkSmartPointer<vtkTextureObject> newMap(vtkOpenGLRenderWindow *context,
                                                  unsigned int resolution) {
    auto map = vtkSmartPointer<vtkTextureObject>::New();
    // NEAREST, not linear: the map is R32F, and WebGL2 filters R32F linearly only with
    // OES_texture_float_linear. iOS Safari lacks it; there a linear R32F sampler is
    // incomplete and reads 0, which calcShadow takes for "nothing drawn here", so nothing
    // was ever in the sun's shadow. calcShadow reads each of a tap's four texels at its centre
    // and compares it on its own before it blends them, so the soft edge never came from the
    // filter.
    map->SetMagnificationFilter(vtkTextureObject::Nearest);
    map->SetMinificationFilter(vtkTextureObject::Nearest);
    map->SetWrapS(vtkTextureObject::ClampToEdge);
    map->SetWrapT(vtkTextureObject::ClampToEdge);
    map->SetWrapR(vtkTextureObject::ClampToEdge);
    map->SetContext(context);
    map->Allocate2D(resolution, resolution, 1, VTK_FLOAT);
    return map;
  }

  // `fbo` bound to draw into `map`, res x res, its completeness checked once per map.
  static void bindForBake(ShadowBakeFramebuffer *fbo, vtkTextureObject *map, int res) {
    fbo->Bind(); // the buffers below are set on the bound framebuffer
    fbo->AddColorAttachment(0, map);
    fbo->ActivateBuffer(0);
    fbo->Resize(res, res);
    fbo->startBake(res, res, map);
  }

  // The framebuffer light i's map is drawn through for the cache: the baker's own while one light
  // casts (only it writes that depth buffer), else one of its own per light.
  ShadowBakeFramebuffer *liveFramebuffer(std::size_t i, vtkOpenGLRenderWindow *context, int res) {
    if (this->ShadowMaps->size() <= 1)
      return ShadowBakeFramebuffer::SafeDownCast(this->FrameBufferObject);
    if (m_live.size() != this->ShadowMaps->size())
      m_live.resize(this->ShadowMaps->size());
    vtkSmartPointer<ShadowBakeFramebuffer> &f = m_live[i];
    if (!f) {
      f = vtkSmartPointer<ShadowBakeFramebuffer>::New();
      f->SetContext(context);
      f->Resize(res, res);
      f->Bind();
      f->AddDepthAttachment();
    }
    return f;
  }

  // The framebuffer of light i's saved map (the save-under's), made the first time it is needed.
  ShadowBakeFramebuffer *savedFramebuffer(std::size_t i, vtkOpenGLRenderWindow *context, int res) {
    StaticMap &st = m_static[i];
    if (!st.map)
      st.map = newMap(context, this->Resolution);
    if (!st.fbo) {
      st.fbo = vtkSmartPointer<ShadowBakeFramebuffer>::New();
      st.fbo->SetContext(context);
      st.fbo->Resize(res, res);
      st.fbo->Bind();
      st.fbo->AddDepthAttachment();
      bindForBake(st.fbo, st.map, res);
    }
    return st.fbo;
  }

  // The colour and depth of `rects`, from one res x res framebuffer to the other.
  void copyRects(ShadowBakeFramebuffer *from, ShadowBakeFramebuffer *to,
                 const std::vector<TexelRect> &rects) {
    if (rects.empty())
      return;
    from->Bind(GL_READ_FRAMEBUFFER);
    from->ActivateReadBuffer(0);
    to->Bind(GL_DRAW_FRAMEBUFFER);
    to->ActivateDrawBuffer(0);
    for (const TexelRect &c : rects) {
      const int ext[4] = {c.x0, c.x1, c.y0, c.y1};
      vtkOpenGLFramebufferObject::Blit(ext, ext, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
                                       GL_NEAREST);
      m_drawnTexels += static_cast<double>(c.x1 - c.x0) * (c.y1 - c.y0);
    }
  }

  // bake()'s loop over the casting lights, drawing `props` (see Layer). Between bake()'s
  // framebuffer push and pop.
  void drawLayer(vtkOpenGLRenderer *r, const std::vector<vtkProp *> &props, Layer layer,
                 const std::map<vtkLight *, vtkSmartPointer<vtkMatrix4x4>> &cached) {
    auto *context = static_cast<vtkOpenGLRenderWindow *>(r->GetRenderWindow());
    vtkOpenGLState *ostate = context->GetState();
    vtkLightCollection *lights = r->GetLights();
    vtkCamera *realCamera = r->GetActiveCamera();
    const int res = static_cast<int>(this->Resolution);
    auto *filter = ShadowCasterFilterPass::SafeDownCast(this->OpaqueSequence);
    vtkRenderState s2(r);
    s2.SetPropArrayAndCount(const_cast<vtkProp **>(props.data()), static_cast<int>(props.size()));
    this->CurrentLightIndex = 0;
    this->PreRender(&s2);
    lights->InitTraversal();
    for (vtkLight *l = lights->GetNextItem(); l; l = lights->GetNextItem()) {
      if (!l->GetSwitch() || !this->LightCreatesShadow(l))
        continue;
      if (vtkMatrix4x4 *m = cached.at(l))
        vtkMatrix4x4::DeepCopy(*l->GetTransformMatrix()->Element, *m->Element);
      else
        l->SetTransformMatrix(nullptr);
      const std::size_t i = static_cast<std::size_t>(this->CurrentLightIndex);
      vtkSmartPointer<vtkTextureObject> &live = (*this->ShadowMaps)[i];
      if (!live)
        live = newMap(context, this->Resolution);
      vtkCamera *lightCamera = (*this->LightCameras)[i];
      if (!lightCamera) {
        lightCamera = vtkOpenGLCamera::New();
        (*this->LightCameras)[i] = lightCamera;
        lightCamera->Delete();
      }
      const bool over = layer == Layer::OverStatic || layer == Layer::Moving;
      if (!over) {
        double *bb = m_bakedBounds;
        this->BuildCameraLight(l, bb, lightCamera);
        const double *wc = lightCamera->GetWindowCenter(); // BuildCameraLight leaves the last
        if (wc[0] != 0.0 || wc[1] != 0.0)
          lightCamera->SetWindowCenter(0.0, 0.0);
        if (FocusRadius > 0.0)
          aimAtFocus(lightCamera, i);
      }
      r->SetActiveCamera(lightCamera);
      // Every layer draws into the map the lookup reads; the cache's through a framebuffer whose
      // depth this light alone writes, as its moving casters are drawn against it bake after bake.
      vtkTextureObject *map = live;
      ShadowBakeFramebuffer *target =
          layer == Layer::All ? ShadowBakeFramebuffer::SafeDownCast(this->FrameBufferObject)
                              : liveFramebuffer(i, context, res);
      bindForBake(target, map, res);
      TexelRect rect{0, 0, res, res};
      if (over) {
        // Save-under: the static casters' colour and depth where the moving casters are about to
        // be drawn are kept aside first (the saved map), and put back before the next bake of the
        // moving casters draws them elsewhere. Outside those texels the map holds the static
        // casters alone, as the whole bake drew them, so a bake of the moving casters copies only
        // what they cover now and covered then, and a whole bake costs no more than drawing them
        // all.
        ShadowBakeFramebuffer *saved = savedFramebuffer(i, context, res);
        if (m_movingRects.size() != this->ShadowMaps->size())
          m_movingRects.assign(this->ShadowMaps->size(), std::vector<TexelRect>());
        std::vector<TexelRect> now;
        footprints(lightCamera, props, res, now);
        mergeRects(now);
        if (layer == Layer::Moving)
          copyRects(saved, target, m_movingRects[i]); // where they were: the static casters
        copyRects(target, saved, now);                // where they will be: kept aside
        m_movingRects[i] = now;
        rect = TexelRect{};
        for (const TexelRect &c : now)
          rect |= c;
        bindForBake(target, map, res);
      } else {
        m_drawnTexels += static_cast<double>(res) * res;
      }
      s2.SetFrameBuffer(target);
      ostate->vtkglDepthMask(GL_TRUE);
      ostate->vtkglEnable(GL_DEPTH_TEST);
      if (filter) {
        filter->Preserve = over;
        const int sc[4] = {rect.x0, rect.y0, rect.x1 - rect.x0, rect.y1 - rect.y0};
        std::copy(sc, sc + 4, filter->Scissor);
      }
      if (!rect.empty()) {
        this->OpaqueSequence->Render(&s2);
        this->NumberOfRenderedProps += this->OpaqueSequence->GetNumberOfRenderedProps();
      }
      if (filter) {
        filter->Preserve = false;
        filter->Scissor[2] = -1;
      }
      if (this->CompositeZPass)
        this->CompositeZPass->Render(&s2);
      r->SetActiveCamera(realCamera);
      map->Deactivate();
      ++this->CurrentLightIndex;
    }
    this->PostRender(&s2);
  }

  // What the downstream pass will count when it walks the light list: a light
  // that is switched on AND satisfies LightCreatesShadow (positional with a
  // cone below 90, or directional). Must match that predicate exactly, or the
  // guard above protects the wrong number.
  std::size_t countShadowCasters(const vtkRenderState *s) {
    if (!s || !s->GetRenderer())
      return 0;
    vtkLightCollection *lc = s->GetRenderer()->GetLights();
    if (!lc)
      return 0;
    std::size_t n = 0;
    lc->InitTraversal();
    while (vtkLight *l = lc->GetNextItem())
      if (l->GetSwitch() && this->LightCreatesShadow(l))
        ++n;
    return n;
  }

  // The props whose depth the maps hold: visible, and not marked non-casters
  // (GraphicsNode::setCastsShadow). Identified by count and two order-free
  // sums of their addresses, so one joining or leaving shows.
  struct CasterSet {
    std::size_t count = 0;
    std::uint64_t sum = 0, mix = 0;
    void add(const vtkProp *p) {
      std::uint64_t z = reinterpret_cast<std::uintptr_t>(p) + 0x9e3779b97f4a7c15ull; // splitmix64
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
      sum += reinterpret_cast<std::uintptr_t>(p);
      mix += z ^ (z >> 31);
      ++count;
    }
    bool operator!=(const CasterSet &o) const {
      return count != o.count || sum != o.sum || mix != o.mix;
    }
  };

  // The casters as one check found them: visible, not marked non-casters, in the layer each was
  // in, and what changed. VTK's own test, narrowed to what the maps depend on: a light (as VTK
  // checks them), or a CASTING prop -- changed since the last bake, joined or left. A
  // non-caster's MTime is ignored, which is the point: moving or repainting one never forces a
  // bake. (The bake itself draws only casters, through ShadowCasterFilterPass.)
  struct Scan {
    bool lights = false;        // a light changed (or nothing is baked yet)
    bool staticChanged = false; // a static caster changed or left, or one joined the static set
    bool movingChanged = false; // a moving caster changed, joined or left
    bool escaped = false; // a moving caster reaches past the bounds the cameras were fitted to
    std::size_t idle = 0; // moving casters that have not changed for kStaticAfter checks
    std::vector<vtkProp *> staticProps, movingProps;
    CasterSet staticSet, movingSet;
    // Several casters that have stopped, and most of the moving ones: worth a whole bake that
    // makes them static. (Not one parked car among moving ones: it would cost a whole bake now
    // and another when it drives off, to save its own draws.)
    bool settled() const { return idle >= 4 && 2 * idle >= movingSet.count; }
  };

  // A caster that has not changed for this many checks (due frames) is static at the next whole
  // bake: about a second at one bake a frame.
  static constexpr std::uint64_t kStaticAfter = 60;

  bool scan(const vtkRenderState *s, Scan &sc) {
    vtkRenderer *r = s ? s->GetRenderer() : nullptr;
    if (!r)
      return false;
    ++m_checks;
    const vtkMTimeType t = m_lastBake.GetMTime();
    vtkLightCollection *lights = r->GetLights();
    sc.lights = !m_baked || lights->GetMTime() > t;
    vtkCollectionSimpleIterator lit;
    lights->InitTraversal(lit);
    while (vtkLight *l = lights->GetNextLight(lit))
      sc.lights = sc.lights || l->GetMTime() > t;
    // Casters seen for the first time are static in a baker's first scene (nothing has moved yet)
    // and moving after that (a vehicle added to a city).
    const bool firstScene = m_casters.empty();
    vtkPropCollection *props = r->GetViewProps();
    vtkCollectionSimpleIterator pit;
    props->InitTraversal(pit);
    while (vtkProp *p = props->GetNextProp(pit)) {
      // Only a 3-D prop draws into a depth map: a 2-D one (a HUD's text, an overlay image) that
      // changes every frame must not make every frame bake.
      if (!p->GetVisibility() || !vtkProp3D::SafeDownCast(p) ||
          !GraphicsNode::propCastsShadow(*App, p))
        continue;
      const bool changed = m_baked && (p->GetMTime() > t || casterGeometryChanged(p, t));
      const auto at = m_casters.try_emplace(p);
      Caster &c = at.first->second;
      if (at.second) {
        c.moving = !firstScene;
        c.changed = firstScene ? 0 : m_checks;
      } else if (changed) {
        c.changed = m_checks;
      }
      if (c.moving) {
        sc.movingProps.push_back(p);
        sc.movingSet.add(p);
        sc.movingChanged = sc.movingChanged || changed;
        if (c.changed + kStaticAfter <= m_checks)
          ++sc.idle;
        sc.escaped = sc.escaped || ((changed || at.second) && escapes(p));
      } else {
        sc.staticProps.push_back(p);
        sc.staticSet.add(p);
        sc.staticChanged = sc.staticChanged || changed;
      }
    }
    sc.staticChanged = sc.staticChanged || sc.staticSet != m_staticSet;
    sc.movingChanged = sc.movingChanged || sc.movingSet != m_movingSet;
    // Forget mappers no longer drawn (a key whose address a new mapper reuses
    // is harmless: the new one's MTime differs, so its input is looked up).
    const std::size_t count = sc.staticSet.count + sc.movingSet.count;
    if (m_mapperInputs.size() > 2 * count + 64)
      m_mapperInputs.clear();
    return true;
  }

  // The layers for a whole bake: moving, a caster that changed within the last kStaticAfter
  // checks; static, the rest.
  void sortCasters(const Scan &sc, std::vector<vtkProp *> &still, std::vector<vtkProp *> &moving) {
    for (const std::vector<vtkProp *> *layer : {&sc.staticProps, &sc.movingProps})
      for (vtkProp *p : *layer) {
        const Caster &c = m_casters[p];
        (c.changed != 0 && c.changed + kStaticAfter > m_checks ? moving : still).push_back(p);
      }
  }

  // The static maps stay valid while the light cameras do, which is not so for a casting light
  // that follows the view camera (VTK moves it with the camera every frame), nor under VTK's
  // compositing depth pass.
  bool cacheUsable(const vtkRenderState *s) {
    vtkRenderer *r = s ? s->GetRenderer() : nullptr;
    if (!r || this->CompositeZPass)
      return false;
    vtkLightCollection *lights = r->GetLights();
    vtkCollectionSimpleIterator lit;
    lights->InitTraversal(lit);
    while (vtkLight *l = lights->GetNextLight(lit))
      if (l->GetSwitch() && this->LightCreatesShadow(l) && l->LightTypeIsCameraLight())
        return false;
    return true;
  }

  // A moving caster reaching past the bounds the last whole bake fitted the light cameras to: a
  // whole bake now would fit them differently.
  bool escapes(vtkProp *p) const {
    if (m_bakedBounds[0] > m_bakedBounds[1])
      return false;
    const double *b = p->GetBounds();
    if (!b)
      return false;
    for (int k = 0; k < 6; k += 2)
      if (b[k] < m_bakedBounds[k] || b[k + 1] > m_bakedBounds[k + 1])
        return true;
    return false;
  }

  // vtkActor::GetMTime() leaves out the mapper and its input, so a caster
  // deformed in place (GeometryNode::updateVertices / updateNormals /
  // updateColors -- a swaying tree) changes only those. Their MTimes, read
  // as they are: no Update(), no GetRedrawMTime().
  //
  // Finding the input is an executive lookup (vtkAlgorithm::GetInputDataObject:
  // port checks and two information-key reads), several times the cost of the
  // rest of this check, and it runs for every caster on every due frame. The
  // input changes only through SetInputData / SetInputConnection, which mark
  // the mapper modified, so it is looked up again only when the mapper's MTime
  // moves (or the input it named is gone).
  bool casterGeometryChanged(vtkProp *p, vtkMTimeType t) {
    auto *actor = vtkActor::SafeDownCast(p);
    vtkMapper *mapper = actor ? actor->GetMapper() : nullptr;
    if (!mapper)
      return false;
    const vtkMTimeType mapperTime = mapper->GetMTime();
    if (mapperTime > t)
      return true;
    MapperInput &in = m_mapperInputs[mapper];
    if (in.mapperTime != mapperTime || !in.input) {
      in.mapperTime = mapperTime;
      in.input = mapper->GetInputDataObject(0, 0);
    }
    vtkDataObject *input = in.input;
    return input && input->GetMTime() > t;
  }

  // MapShare after a bake into `lights` maps.
  void noteShare(std::size_t lights) {
    const double res = static_cast<double>(this->Resolution);
    MapShare = lights ? m_drawnTexels / (res * res * static_cast<double>(lights)) : 0.0;
  }

  // Where `p` stands now is where the maps hold it (BakedPose).
  void notePose(vtkProp *p) {
    if (auto *p3 = vtkProp3D::SafeDownCast(p)) {
      BakedPoseEntry &e = m_bakedPoses[p];
      e.prop = p;
      const double *m = &p3->GetMatrix()->Element[0][0];
      std::copy(m, m + 16, e.matrix);
    }
  }

  // A whole bake made: the layers it drew (`layered`: the static ones into the static maps) are
  // the layers from now on, and the casters no longer drawn are forgotten.
  void noteBake(const std::vector<vtkProp *> &still, const std::vector<vtkProp *> &moving,
                bool layered) {
    m_lastBake.Modified();
    m_baked = true;
    m_bakedPoses.clear();
    std::unordered_map<const vtkProp *, Caster> kept;
    kept.reserve(still.size() + moving.size());
    m_staticSet = CasterSet();
    m_movingSet = CasterSet();
    for (vtkProp *p : still) {
      Caster &c = kept[p] = m_casters[p];
      c.moving = false;
      m_staticSet.add(p);
      notePose(p);
    }
    for (vtkProp *p : moving) {
      Caster &c = kept[p] = m_casters[p];
      c.moving = true;
      m_movingSet.add(p);
      notePose(p);
    }
    m_casters.swap(kept);
    m_staticValid = layered;
    StaticCasters = layered ? still.size() : 0;
    MovingCasters = layered ? moving.size() : 0;
  }

private:
  unsigned long m_counter = 0;
  // (std::size_t)-1 so the first frame always bakes rather than matching 0.
  std::size_t m_bakedCasters = static_cast<std::size_t>(-1);
  bool m_baked = false;                     // has a real bake happened yet
  vtkTimeStamp m_lastBake;                  // when it did
  double m_bakedFocus[3] = {0.0, 0.0, 0.0}; // the focus it baked at
  double m_bakedFocusRadius = 0.0;
  std::vector<int> m_focusSteps; // per light, the ladder step its focused window last took
  double m_bakedBounds[6] = {1.0, -1.0, 1.0, -1.0, 1.0, -1.0}; // what its cameras were fitted to
  // The layers: per caster, which it is in and the check it last changed at (0: never seen to);
  // each layer's set as last drawn; and whether the static maps hold the static layer.
  struct Caster {
    bool moving = false;
    std::uint64_t changed = 0;
  };
  std::unordered_map<const vtkProp *, Caster> m_casters;
  std::uint64_t m_checks = 0; // scan()s made
  CasterSet m_staticSet, m_movingSet;
  bool m_staticValid = false;
  // Per casting light, the saved map: the static casters' colour and depth under the moving
  // casters (drawLayer's save-under), in a framebuffer with its own depth buffer.
  struct StaticMap {
    vtkSmartPointer<vtkTextureObject> map;
    vtkSmartPointer<ShadowBakeFramebuffer> fbo;
  };
  std::vector<StaticMap> m_static;
  // Per casting light, the texels the moving casters were drawn into at the last bake, saved.
  std::vector<std::vector<TexelRect>> m_movingRects;
  // With several casting lights, each one's framebuffer for the cache (liveFramebuffer).
  std::vector<vtkSmartPointer<ShadowBakeFramebuffer>> m_live;
  double m_drawnTexels = 0.0; // texels a bake drew into the maps the lookup reads (MapShare)
  // Where each caster stood when the maps last drew it (BakedPose); weak, so a prop freed since,
  // or a new one at its address, reads as no pose.
  struct BakedPoseEntry {
    vtkWeakPointer<vtkProp> prop;
    double matrix[16] = {};
  };
  std::unordered_map<const vtkProp *, BakedPoseEntry> m_bakedPoses;
  // casterGeometryChanged's cache: per mapper, its MTime when its input was
  // last looked up, and that input (weak: the mapper owns it).
  struct MapperInput {
    vtkMTimeType mapperTime = 0;
    vtkWeakPointer<vtkDataObject> input;
  };
  std::unordered_map<const vtkMapper *, MapperInput> m_mapperInputs;
  StridedShadowBaker(const StridedShadowBaker &) = delete;
  void operator=(const StridedShadowBaker &) = delete;
};
vtkStandardNewMacro(StridedShadowBaker);

// VTK's shadow lookup with the baker's maps read as depths, filtered (percentage-closer).
//
// vtkShadowMapPass is an exponential shadow map: the shadow factor is exp(c * (occluder depth -
// receiver depth)), the depths normalised over the light camera's whole depth range and c = 11.
// That attenuates by how far behind its occluder a receiver lies AS A FRACTION OF THAT RANGE, so
// it shadows in a scene a few units deep and fades away in a big one: over a 3 km city lit from
// 4.7 km out, a 50 m building darkens the ground behind it by a fifth of its light and a 2 m
// vehicle by a hundredth -- no visible shadow at all.
//
// The maps are baked as VTK bakes them, plus one (1 + exp(c * depth): StridedShadowBaker, so
// log(texel - 1) / c is the occluder's depth again) and the lookup becomes a depth test per tap
// over a 16-tap Poisson disc
// of Softness texels, averaged: shadowed or not whatever the scale, with a soft edge. Each tap
// tests the four texels around it and blends the four results by where it falls between their
// centres (bilinear percentage-closer filtering), so the lit fraction is continuous in the
// receiver's position rather than stepping a sixteenth wherever a tap crosses a texel. Acne is held
// off by moving the receiver along its normal and comparing against a depth bias, both measured
// in shadow-map texels at the receiver (a perspective texel grows with distance from the light),
// so neither depends on the scene's units, and each tap is compared at the depth the receiver's
// own plane has under it (a receiver-plane bias, from the screen derivatives), so a surface the
// light grazes does not shadow itself across the disc. A tap on a texel nothing was drawn into
// (StridedShadowBaker stores 1 + exp(c * depth), at least 2, over a clear of at most 1) reads
// lit (each of a tap's texels on its own), and the shadow fades out
// over the map's outer tenth: with a focus (StridedShadowBaker) the map covers part of the scene,
// and its edge must not show.
//
// Between bakes (an update interval over 1) the maps hold every caster where it stood at the last
// bake. A caster that has moved since is looked up there too: its shadow transforms are composed
// with its motion since the bake, carried into view coordinates (SetShaderParameters), so its own
// surface agrees with the depth the maps hold for it. Looked up where it is now, it shadowed itself
// wherever it had moved behind its baked surface, and a bobbing body flashed at the bake cadence.
// The shadows it throws on others lag to the next bake as before; so does the shade it receives,
// read at its pose then (as eaf5524a reads a swaying tree's at rest).
class FilteredShadowMapPass : public vtkShadowMapPass {
public:
  static FilteredShadowMapPass *New();
  vtkTypeMacro(FilteredShadowMapPass, vtkShadowMapPass);

  double Softness = 2.0; // the disc's radius, texels (0: one tap)

  // The frame's view (world to view coordinates, the space of vertexVC), for carrying a moved
  // caster's motion into it (movedSinceBake); then VTK's pass.
  void Render(const vtkRenderState *s) override {
    m_haveView = false;
    if (vtkRenderer *r = s ? s->GetRenderer() : nullptr)
      if (vtkCamera *cam = r->GetActiveCamera()) {
        const double *v = &cam->GetModelViewTransformMatrix()->Element[0][0];
        std::copy(v, v + 16, m_view);
        vtkMatrix4x4::Invert(m_view, m_viewInv);
        m_haveView = true;
      }
    this->Superclass::Render(s);
  }

  bool PreReplaceShaderValues(std::string &vertexShader, std::string &geometryShader,
                              std::string &fragmentShader, vtkAbstractMapper *mapper,
                              vtkProp *prop) override {
    this->BuildShaderCode(); // VTK's, for its per-light uniforms; calcShadow is replaced
    std::string dec = this->FragmentDeclaration;
    const std::string head = "vec2 calcShadow(in vec4 vert,\n";
    const std::string tail =
        "  return vec2(1.0 - attenuation + attenuation*expFactor, thickness);\n}\n";
    const std::size_t a = dec.find(head), b = dec.find(tail);
    if (a == std::string::npos || b == std::string::npos) // not the VTK this was written for
      return this->Superclass::PreReplaceShaderValues(vertexShader, geometryShader, fragmentShader,
                                                      mapper, prop);
    dec.replace(a, b + tail.size() - a, lookup());
    std::string impl;
    int n = 0;
    for (std::size_t i = 0; i < this->ShadowTextureUnits.size(); ++i) {
      impl += "vec2 factor" + std::to_string(i) + " = ";
      if (this->ShadowTextureUnits[i] >= 0) {
        const std::string k = std::to_string(n++);
        dec += "uniform float cvcShadowTexel" + k + ";\n";
        impl += "calcShadow(vertexVC, cvcShadowNormal, shadowMap" + k + ", shadowTransform" + k +
                ", shadowAttenuation" + k + ", shadowParallel" + k + ", shadowNearZ" + k +
                ", shadowFarZ" + k + ", cvcShadowTexel" + k + ");\n";
      } else {
        impl += "vec2(1.0);\n";
      }
    }
    impl += "//VTK::Light::Impl\n";
    vtkShaderProgram::Substitute(fragmentShader, "//VTK::Light::Dec", dec, false);
    vtkShaderProgram::Substitute(fragmentShader, "//VTK::Light::Impl", impl, false);
    return true;
  }

  // After the mapper's own replacements: the receiver's normal, where the program has one (a lit
  // surface normalises normalVCVSOutput, front-facing, before the lighting); none, no normal
  // offset.
  bool PostReplaceShaderValues(std::string &vertexShader, std::string &geometryShader,
                               std::string &fragmentShader, vtkAbstractMapper *mapper,
                               vtkProp *prop) override {
    const bool hasNormal =
        fragmentShader.find("vec3 normalVCVSOutput = normalize(normalVCVSOutput)") !=
        std::string::npos;
    vtkShaderProgram::Substitute(fragmentShader, "cvcShadowNormal",
                                 hasNormal ? "normalVCVSOutput" : "vec3(0.0)", true);
    return this->Superclass::PostReplaceShaderValues(vertexShader, geometryShader, fragmentShader,
                                                     mapper, prop);
  }

  bool SetShaderParameters(vtkShaderProgram *program, vtkAbstractMapper *mapper, vtkProp *prop,
                           vtkOpenGLVertexArrayObject *vao = nullptr) override {
    this->Superclass::SetShaderParameters(program, mapper, prop, vao);
    const double res = std::max(1u, this->ShadowMapBakerPass->GetResolution());
    program->SetUniformf("cvcShadowInvRes", static_cast<float>(1.0 / res));
    program->SetUniformf("cvcShadowSoft", static_cast<float>(Softness));
    int n = 0;
    for (std::size_t i = 0; i < this->ShadowTextureUnits.size(); ++i) {
      if (this->ShadowTextureUnits[i] < 0)
        continue;
      // One texel's width in world units: per unit of distance along a spot's axis, or flat
      // across a directional light's parallel view.
      vtkCamera *cam = (*this->ShadowMapBakerPass->GetLightCameras())[static_cast<std::size_t>(n)];
      const double texel =
          cam->GetParallelProjection()
              ? 2.0 * cam->GetParallelScale() / res
              : 2.0 * std::tan(vtkMath::RadiansFromDegrees(0.5 * cam->GetViewAngle())) / res;
      program->SetUniformf(("cvcShadowTexel" + std::to_string(n)).c_str(),
                           static_cast<float>(texel));
      ++n;
    }
    // A caster that moved since the bake: each shadow transform T (view coordinates to the map,
    // as VTK uploads it: column-major, one per casting light in order) becomes T * D, D its motion
    // back to its baked pose. Every other prop keeps the transforms VTK set above.
    double d[16];
    if (movedSinceBake(prop, d)) {
      const std::size_t maps = std::min<std::size_t>(n, this->ShadowTransforms.size() / 16);
      for (std::size_t k = 0; k < maps; ++k) {
        const double *t = &this->ShadowTransforms[k * 16];
        float td[16];
        for (int c = 0; c < 4; ++c)
          for (int r = 0; r < 4; ++r) {
            double sum = 0.0;
            for (int j = 0; j < 4; ++j)
              sum += t[j * 4 + r] * d[j * 4 + c]; // T(r, j) * D(j, c)
            td[c * 4 + r] = static_cast<float>(sum);
          }
        program->SetUniformMatrix4x4(("shadowTransform" + std::to_string(k)).c_str(), td);
      }
    }
    return true;
  }

  // The shader this pass writes (PreReplaceShaderValues) changes with which of the renderer's
  // lights cast -- ShadowTextureUnits, which Render sets before its draws -- and with nothing else
  // from frame to frame: the units, transforms, ranges and softness are uniforms. VTK's pass
  // reports 0 here, so nothing told a mapper to rebuild when a light started or stopped casting
  // (with the light count unchanged, which VTK's light mod does check) other than the bake's
  // alternation, which rebuilt every caster's shader every frame. Now that a mapper keeps its
  // shader per pass set (LowMemoryPolyDataMapper), say when that pattern last changed.
  vtkMTimeType GetShaderStageMTime() override {
    const std::vector<int> &units = this->ShadowTextureUnits;
    bool same = m_casting.size() == units.size();
    for (std::size_t i = 0; same && i < units.size(); ++i)
      same = m_casting[i] == (units[i] >= 0);
    if (!same) {
      m_casting.resize(units.size());
      for (std::size_t i = 0; i < units.size(); ++i)
        m_casting[i] = units[i] >= 0;
      m_shaderStage.Modified();
    }
    return m_shaderStage.GetMTime();
  }

protected:
  FilteredShadowMapPass() = default;

  static std::string lookup() {
    return "uniform float cvcShadowInvRes;\n"
           "uniform float cvcShadowSoft;\n"
           "const vec2 cvcPoisson[16] = vec2[16](\n"
           "  vec2(-0.94201624, -0.39906216), vec2(0.94558609, -0.76890725),\n"
           "  vec2(-0.09418410, -0.92938870), vec2(0.34495938, 0.29387760),\n"
           "  vec2(-0.91588581, 0.45771432), vec2(-0.81544232, -0.87912464),\n"
           "  vec2(-0.38277543, 0.27676845), vec2(0.97484398, 0.75648379),\n"
           "  vec2(0.44323325, -0.97511554), vec2(0.53742981, -0.47373420),\n"
           "  vec2(-0.26496911, -0.41893023), vec2(0.79197514, 0.19090188),\n"
           "  vec2(-0.24188840, 0.99706507), vec2(-0.81409955, 0.91437590),\n"
           "  vec2(0.19984126, 0.78641367), vec2(0.14383161, -0.14100790));\n"
           "vec2 calcShadow(in vec4 vert, in vec3 nrm, in sampler2D shadowMap,\n"
           "                in mat4 shadowTransform, in float attenuation,\n"
           "                in int shadowParallel, in float sNearZ, in float sFarZ,\n"
           "                in float texel)\n"
           "{\n"
           "  vec4 sc = shadowTransform*vert;\n"
           "  float tw = shadowParallel == 0 ? texel*max(sc.w, 0.0) : texel;\n" // a texel, world
           "  float nl = length(nrm);\n"
           "  if (nl > 0.0) { sc = shadowTransform*(vert + vec4(nrm*(tw/nl), 0.0)); }\n"
           "  float w = sc.w > 0.0 ? sc.w : 1.0;\n"
           "  vec2 p = sc.xy/w;\n"
           "  float ldepth = shadowParallel == 0 ? (sc.w - sNearZ)/(sFarZ - sNearZ) : sc.z;\n"
           // The receiver's depth slope across the map (receiver-plane depth bias), from the
           // screen derivatives, taken before any branch: each tap is compared at the depth the
           // receiver's own plane has there, not at its centre's, or a surface the light grazes
           // shadows itself across a wide disc.
           "  vec3 ddx = dFdx(vec3(p, ldepth)), ddy = dFdy(vec3(p, ldepth));\n"
           "  if (sc.w <= 0.0) { return vec2(1.0, 0.0); }\n"
           "  if (p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) { return vec2(1.0, 0.0); }\n"
           "  float det = ddx.x*ddy.y - ddx.y*ddy.x;\n"
           "  vec2 g = abs(det) > 1e-14 ? vec2(ddx.z*ddy.y - ddx.y*ddy.z,\n"
           "                                   ddx.x*ddy.z - ddx.z*ddy.x)/det : vec2(0.0);\n"
           "  float span = max(sFarZ - sNearZ, 1e-6);\n"
           "  float bias = 0.5*tw/span;\n"
           "  float lim = 8.0*tw/span;\n" // a slope worth at most 8 texels of depth per tap
           "  float r = cvcShadowSoft*cvcShadowInvRes;\n"
           "  int taps = cvcShadowSoft > 0.0 ? 16 : 1;\n"
           "  float lit = 0.0;\n"
           "  for (int k = 0; k < 16; ++k) {\n"
           "    if (k >= taps) { break; }\n"
           "    vec2 o = cvcPoisson[k]*r;\n"
           "    float zr = ldepth + clamp(dot(o, g), -lim, lim) - bias;\n"
           // Bilinear: the four texels around the tap, each read NEAREST at its centre and
           // compared on its own, blended by where the tap falls between their centres. One
           // texel a tap stepped the lit fraction by a sixteenth wherever a tap crossed a texel's
           // edge, a grain a moving view or receiver resampled frame by frame; blended, the
           // fraction is continuous in the receiver's position. (The map stays NEAREST: see
           // StridedShadowBaker::newMap.)
           "    vec2 tc = (p + o)/cvcShadowInvRes - 0.5;\n"
           "    vec2 fr = fract(tc);\n"
           "    vec2 c0 = (floor(tc) + 0.5)*cvcShadowInvRes;\n"
           "    vec4 t = vec4(texture2D(shadowMap, c0).r,\n"
           "                  texture2D(shadowMap, c0 + vec2(cvcShadowInvRes, 0.0)).r,\n"
           "                  texture2D(shadowMap, c0 + vec2(0.0, cvcShadowInvRes)).r,\n"
           "                  texture2D(shadowMap, c0 + vec2(cvcShadowInvRes)).r);\n"
           "    vec4 zo = log(max(t - 1.0, vec4(1e-30)))/depthC;\n" // each texel's occluder
           "    vec4 lt = vec4(greaterThanEqual(zo, vec4(zr)));\n"
           // Nothing drawn there: the clear is at most 1, a drawn texel 1 + exp(c*z) >= 2
           // (StridedShadowBaker::PreReplaceShaderValues).
           "    lt = mix(lt, vec4(1.0), vec4(lessThan(t, vec4(1.5))));\n"
           "    lit += mix(mix(lt.x, lt.y, fr.x), mix(lt.z, lt.w, fr.x), fr.y);\n"
           "  }\n"
           "  lit /= float(taps);\n"
           "  float edge = 2.0*max(abs(p.x - 0.5), abs(p.y - 0.5));\n"
           "  lit = mix(lit, 1.0, smoothstep(0.9, 1.0, edge));\n"
           "  return vec2(1.0 - attenuation + attenuation*lit, 0.0);\n"
           "}\n";
  }

private:
  // Whether `prop` is a caster that has moved since the maps were baked; if so `d` (row-major)
  // takes a view-space point on it now to where that point stood at the bake:
  // D = V * M_bake * M_now^-1 * V^-1, V this frame's view.
  bool movedSinceBake(vtkProp *prop, double d[16]) {
    auto *baker = StridedShadowBaker::SafeDownCast(this->ShadowMapBakerPass);
    auto *p3 = vtkProp3D::SafeDownCast(prop);
    const double *was = m_haveView && baker && p3 ? baker->BakedPose(prop) : nullptr;
    if (!was)
      return false;
    const double *now = &p3->GetMatrix()->Element[0][0];
    if (std::equal(was, was + 16, now))
      return false;
    double nowInv[16], a[16], b[16];
    vtkMatrix4x4::Invert(now, nowInv);
    vtkMatrix4x4::Multiply4x4(was, nowInv, a);  // world now -> world at the bake
    vtkMatrix4x4::Multiply4x4(m_view, a, b);    // ... then to view
    vtkMatrix4x4::Multiply4x4(b, m_viewInv, d); // from view now
    return true;
  }

  bool m_haveView = false; // Render found the frame's camera
  double m_view[16] = {};  // its world to view matrix (row-major)
  double m_viewInv[16] = {};
  std::vector<bool> m_casting; // per light: casting, when GetShaderStageMTime last looked
  vtkTimeStamp m_shaderStage;  // when that changed
  FilteredShadowMapPass(const FilteredShadowMapPass &) = delete;
  void operator=(const FilteredShadowMapPass &) = delete;
};
vtkStandardNewMacro(FilteredShadowMapPass);

// VTK's supersampling (vtkSSAAPass) for a renderer anywhere in its window: SceneGraph::
// setShadowSupersampling puts it around the shadow chain. It draws the picture sqrt(5) times as
// wide and tall into a framebuffer of its own and filters it down, so an edge no longer steps a
// whole pixel at a time as the view moves. VTK 9.5's pass copies the result to the bottom-left
// corner of the framebuffer whatever the renderer's viewport (later VTK places it at the
// renderer's origin), so a renderer whose viewport starts anywhere else, a ViewportManager scene's
// region, had its picture drawn in the wrong place. Such a renderer's picture is drawn into a
// texture of its size first, and that into the renderer's rectangle. Neither way writes the
// window's depth buffer: VTK 9.5's pass copies colour only.
class SupersamplePass : public vtkSSAAPass {
public:
  static SupersamplePass *New();
  vtkTypeMacro(SupersamplePass, vtkSSAAPass);

  void Render(const vtkRenderState *s) override {
    vtkRenderer *r = s ? s->GetRenderer() : nullptr;
    int w = 0, h = 0, x0 = 0, y0 = 0;
    if (r)
      r->GetTiledSizeAndOrigin(&w, &h, &x0, &y0);
    if (!r || s->GetFrameBuffer() || (x0 == 0 && y0 == 0) || w < 1 || h < 1) {
      this->Superclass::Render(s);
      return;
    }
    auto *win = static_cast<vtkOpenGLRenderWindow *>(r->GetRenderWindow());
    vtkOpenGLState *ostate = win->GetState();
    if (!m_picture) {
      m_picture = vtkSmartPointer<vtkTextureObject>::New();
      m_picture->SetContext(win);
    }
    if (m_picture->GetWidth() != static_cast<unsigned int>(w) ||
        m_picture->GetHeight() != static_cast<unsigned int>(h))
      m_picture->Create2D(static_cast<unsigned int>(w), static_cast<unsigned int>(h), 4,
                          VTK_UNSIGNED_CHAR, false);
    if (!m_framebuffer) {
      m_framebuffer = vtkSmartPointer<vtkOpenGLFramebufferObject>::New();
      m_framebuffer->SetContext(win);
    }
    ostate->PushFramebufferBindings();
    m_framebuffer->Bind();
    m_framebuffer->AddColorAttachment(0, m_picture);
    m_framebuffer->ActivateDrawBuffer(0);
    m_framebuffer->Start(w, h);
    vtkRenderState into(r); // the renderer's picture, at the origin of a framebuffer its size
    into.SetPropArrayAndCount(s->GetPropArray(), s->GetPropArrayCount());
    into.SetFrameBuffer(m_framebuffer);
    into.SetRequiredKeys(s->GetRequiredKeys());
    this->Superclass::Render(&into);
    ostate->PopFramebufferBindings();
    // Into the renderer's rectangle as it is: nothing blended, depth-tested or scissored off.
    vtkOpenGLState::ScopedglEnableDisable bsaver(ostate, GL_BLEND);
    vtkOpenGLState::ScopedglEnableDisable dsaver(ostate, GL_DEPTH_TEST);
    vtkOpenGLState::ScopedglEnableDisable ssaver(ostate, GL_SCISSOR_TEST);
    ostate->vtkglDisable(GL_BLEND);
    ostate->vtkglDisable(GL_DEPTH_TEST);
    ostate->vtkglDisable(GL_SCISSOR_TEST);
    m_picture->CopyToFrameBuffer(0, 0, w - 1, h - 1, x0, y0, w, h, nullptr, nullptr);
  }

  void ReleaseGraphicsResources(vtkWindow *w) override {
    if (m_picture)
      m_picture->ReleaseGraphicsResources(w);
    if (m_framebuffer)
      m_framebuffer->ReleaseGraphicsResources(w);
    this->Superclass::ReleaseGraphicsResources(w);
  }

protected:
  SupersamplePass() = default;

private:
  vtkSmartPointer<vtkTextureObject> m_picture;               // a renderer off the origin's
  vtkSmartPointer<vtkOpenGLFramebufferObject> m_framebuffer; // drawing into it
  SupersamplePass(const SupersamplePass &) = delete;
  void operator=(const SupersamplePass &) = delete;
};
vtkStandardNewMacro(SupersamplePass);

// setShadowSupersampling's setting, unless CVCGL_SSAA is set: then that (1 on, 0 off), so a host
// with no way to reach the setting (a prebuilt app) can still switch it.
static bool shadowSupersampled(bool setting) {
  if (const char *env = std::getenv("CVCGL_SSAA"))
    if (*env)
      return std::atoi(env) > 0;
  return setting;
}

// The shadow chain's camera pass: the root of what buildShadowPasses makes, or what the
// supersampling pass around it draws.
static vtkCameraPass *shadowCameraPass(vtkRenderPass *root) {
  if (auto *ss = vtkSSAAPass::SafeDownCast(root))
    root = ss->GetDelegatePass();
  return vtkCameraPass::SafeDownCast(root);
}

// Shadow settings mirrored into cvc::state at "<prefix>.shadows". Created lazily
// (the ctor runs before the renderer exists) and guarded against re-entry: a
// state write calls the setter, which would otherwise write state again.
void SceneGraph::syncShadowState() {
  if (m_applyingShadowState)
    return;
  // Capture the CURRENT values BEFORE creating the settings object. Its
  // constructor seeds its own defaults, which fires handleStateChanged, which
  // calls back into the setters — so building `v` afterwards would read values
  // the seeding had already clobbered (a setShadowResolution(2048) landed as
  // 1024, the default). The guard also covers construction, because that
  // callback re-enters this function and would otherwise create a second
  // settings object while the first is still being built.
  cvc::gl::ShadowSettings::Values v;
  v.enabled = m_shadowsEnabled;
  v.resolution = m_shadowResolution;
  v.interval = m_shadowInterval;
  v.supersample = m_shadowSupersample;

  if (!m_shadowSettings) {
    m_applyingShadowState = true;
    m_shadowSettings = std::make_unique<cvc::gl::ShadowSettings>(
        m_ctx, cvc::gl::ShadowSettings::sceneStatePath(m_statePrefix),
        [this](cvc::gl::ShadowSettings::Values nv) {
          auto apply = [this, nv]() {
            m_applyingShadowState = true;
            setShadowSupersampling(nv.supersample); // first: a chain enabled here is built with it
            setShadowsEnabled(nv.enabled);
            setShadowResolution(nv.resolution);
            setShadowUpdateInterval(nv.interval);
            m_applyingShadowState = false;
          };
          // The setters build render passes and free GL objects, so they run on
          // the owner thread; a write from elsewhere (a replicated peer, a script
          // thread) is applied at the next processEvents().
          if (onOwnerThread())
            apply();
          else
            postEvent(apply);
        });
    m_applyingShadowState = false;
  }
  m_shadowSettings->set(v);
}

void SceneGraph::setShadowUpdateInterval(int frames) {
  m_shadowInterval = frames < 1 ? 1 : frames;
  if (auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker))
    b->Interval = m_shadowInterval;
  syncShadowState();
  requestRender();
}

void SceneGraph::invalidateShadowBake() {
  if (auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker)) {
    b->ForceNext = true;
    requestRender();
  }
}

std::uint64_t SceneGraph::shadowBakes() const {
  const auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker);
  return b ? b->Bakes : 0;
}

void SceneGraph::setShadowStaticCache(bool on) {
  m_shadowStaticCache = on;
  if (auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker))
    b->CacheStatic = on;
  requestRender();
}

SceneGraph::shadow_bake_stats SceneGraph::shadowBakeStats() const {
  shadow_bake_stats st;
  if (const auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker)) {
    st.bakes = b->Bakes;
    st.whole = b->WholeBakes;
    st.static_casters = b->StaticCasters;
    st.moving_casters = b->MovingCasters;
    st.map_share = b->MapShare;
  }
  return st;
}

void SceneGraph::setShadowResolution(int pixels) {
  m_shadowResolution = pixels < 64 ? 64 : pixels;
  if (auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker))
    b->SetMapResolution(static_cast<unsigned int>(m_shadowResolution), m_renderer);
  syncShadowState();
  requestRender();
}

void SceneGraph::setShadowFocus(double x, double y, double z, double radius) {
  if (!(radius > 0.0)) {
    clearShadowFocus();
    return;
  }
  m_shadowFocus[0] = x;
  m_shadowFocus[1] = y;
  m_shadowFocus[2] = z;
  m_shadowFocusRadius = radius;
  if (auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker)) {
    std::copy(m_shadowFocus, m_shadowFocus + 3, b->Focus);
    b->FocusRadius = radius; // the baker re-bakes once it has moved enough (focusChanged)
  }
  requestRender();
}

void SceneGraph::clearShadowFocus() {
  m_shadowFocusRadius = 0.0;
  if (auto *b = StridedShadowBaker::SafeDownCast(m_shadowBaker))
    b->FocusRadius = 0.0;
  requestRender();
}

void SceneGraph::setShadowSoftness(double texels) {
  m_shadowSoftness = std::max(0.0, texels);
  if (m_shadowPass)
    if (auto *cam = shadowCameraPass(m_shadowPass))
      if (auto *seq = vtkSequencePass::SafeDownCast(cam->GetDelegatePass()))
        if (vtkRenderPassCollection *passes = seq->GetPasses()) {
          passes->InitTraversal();
          while (vtkRenderPass *p = passes->GetNextRenderPass())
            if (auto *f = FilteredShadowMapPass::SafeDownCast(p))
              f->Softness = m_shadowSoftness;
        }
  requestRender();
}

bool SceneGraph::setShadowsEnabled(bool enabled) {
  if (!m_renderer) {
    m_shadowsEnabled = false;
    return false;
  }
  if (enabled && m_shadowPass && m_renderer->GetPass() == m_shadowPass) {
    // Already on: keep the chain and its baked maps. Each setter's state echo
    // lands here, so rebuilding would replace the baker on every interval or
    // resolution change.
    m_shadowsEnabled = true;
    return true;
  }
  removeShadowPasses();
  m_shadowsEnabled = false;
  if (!enabled) {
    m_renderer->SetPass(nullptr);
    syncShadowState();
    requestRender();
    return true;
  }
  installShadowPasses();
  m_shadowsEnabled = true;
  syncShadowState();
  requestRender();
  return true;
}

void SceneGraph::installShadowPasses() {
  vtkSmartPointer<vtkShadowMapBakerPass> baker;
  vtkSmartPointer<vtkRenderPass> cam = buildShadowPasses(baker);
  m_renderer->SetPass(cam);
  m_shadowPass = cam;
  m_shadowBaker = baker;
  applyShadowSupersampling(); // around it, when on
}

void SceneGraph::setShadowSupersampling(bool on) {
  m_shadowSupersample = on;
  applyShadowSupersampling();
  syncShadowState();
  requestRender();
}

// The supersampling pass put around the installed chain's camera pass, or taken off it, in place:
// the chain under it, its baker and its maps are kept. m_shadowPass stays the pass the renderer
// holds, whichever its root is.
void SceneGraph::applyShadowSupersampling() {
  if (!m_renderer || !m_shadowPass || m_renderer->GetPass() != m_shadowPass)
    return;
  vtkSmartPointer<vtkRenderPass> root = shadowCameraPass(m_shadowPass);
  auto *ss = vtkSSAAPass::SafeDownCast(m_shadowPass);
  const bool on = shadowSupersampled(m_shadowSupersample);
  if (!root || on == (ss != nullptr))
    return;
  if (on) {
    vtkSmartPointer<SupersamplePass> s = vtkSmartPointer<SupersamplePass>::New();
    s->SetDelegatePass(root);
    root = s;
  } else {
    ss->SetDelegatePass(nullptr); // so that only its own buffers are freed
    releaseShadowGL(m_renderer, ss);
  }
  m_renderer->SetPass(root);
  m_shadowPass = root;
}

vtkSmartPointer<vtkRenderPass> SceneGraph::makeShadowPasses() const {
  if (!m_shadowsEnabled)
    return nullptr;
  vtkSmartPointer<vtkShadowMapBakerPass> baker;
  return buildShadowPasses(baker);
}

vtkSmartPointer<vtkRenderPass>
SceneGraph::buildShadowPasses(vtkSmartPointer<vtkShadowMapBakerPass> &bakerOut) const {
  // VTK's shadow maps are render PASSES, not a renderer flag: the baker renders
  // the scene once per light into a depth map, and the shadow pass consumes
  // those while drawing. They have to sit inside a camera pass, or the light's
  // view never gets set up.
  vtkSmartPointer<StridedShadowBaker> baker = vtkSmartPointer<StridedShadowBaker>::New();
  baker->App = &m_ctx;
  baker->Interval = m_shadowInterval;
  baker->CacheStatic = m_shadowStaticCache;
  baker->SetResolution(m_shadowResolution); // crisper than VTK's low 256 default
  std::copy(m_shadowFocus, m_shadowFocus + 3, baker->Focus);
  baker->FocusRadius = m_shadowFocusRadius;
  // Bake casters only (GraphicsNode::setCastsShadow): wrap VTK's own depth pass.
  vtkSmartPointer<ShadowCasterFilterPass> casterFilter =
      vtkSmartPointer<ShadowCasterFilterPass>::New();
  casterFilter->Delegate = baker->GetOpaqueSequence();
  casterFilter->App = &m_ctx;
  baker->SetOpaqueSequence(casterFilter);
  // VTK's maps, read as depths and filtered (FilteredShadowMapPass): shadows at any scale.
  vtkSmartPointer<FilteredShadowMapPass> shadows = vtkSmartPointer<FilteredShadowMapPass>::New();
  shadows->Softness = m_shadowSoftness;
  shadows->SetShadowMapBakerPass(baker);

  // The shadow pass draws only the OPAQUE layer (with shadows). On its own it
  // silently drops everything else — translucent geometry, volumes, 2-D overlays —
  // so a scene with a VolumeNode (sea, cloud slab, any transfer-function volume)
  // renders as if the volume weren't there the moment shadows are switched on.
  // Follow it with the rest of VTK's standard layer order so the full scene draws:
  // translucent geometry, then volumes (ray-cast over the shadowed opaque depth,
  // so they are correctly occluded by terrain yet composite over open sky), then
  // the 2-D overlay layer (captions, axis/grid labels).
  vtkSmartPointer<vtkTranslucentPass> translucent = vtkSmartPointer<vtkTranslucentPass>::New();
  vtkSmartPointer<vtkVolumetricPass> volumetric = vtkSmartPointer<vtkVolumetricPass>::New();
  vtkSmartPointer<vtkOverlayPass> overlay = vtkSmartPointer<vtkOverlayPass>::New();

  vtkSmartPointer<vtkRenderPassCollection> passes = vtkSmartPointer<vtkRenderPassCollection>::New();
  passes->AddItem(baker);
  passes->AddItem(shadows);
  passes->AddItem(translucent);
  passes->AddItem(volumetric);
  passes->AddItem(overlay);
  vtkSmartPointer<vtkSequencePass> seq = vtkSmartPointer<vtkSequencePass>::New();
  seq->SetPasses(passes);
  vtkSmartPointer<vtkCameraPass> cam = vtkSmartPointer<vtkCameraPass>::New();
  cam->SetDelegatePass(seq);
  bakerOut = baker;
  return cam;
}

std::pair<const void *, double> SceneGraph::shadowReceiverKey() const {
  return {m_shadowsEnabled ? static_cast<const void *>(m_shadowBaker.GetPointer()) : nullptr,
          m_shadowSoftness};
}

vtkSmartPointer<vtkRenderPass> SceneGraph::makeShadowReceiverPass() const {
  if (!m_shadowsEnabled || !m_shadowBaker)
    return nullptr;
  // installShadowPasses' chain without the baker: the shadowed opaque layer reads this scene's
  // maps, then the rest of VTK's layers.
  vtkSmartPointer<FilteredShadowMapPass> shadows = vtkSmartPointer<FilteredShadowMapPass>::New();
  shadows->Softness = m_shadowSoftness;
  shadows->SetShadowMapBakerPass(m_shadowBaker);
  vtkSmartPointer<vtkRenderPassCollection> passes = vtkSmartPointer<vtkRenderPassCollection>::New();
  passes->AddItem(shadows);
  passes->AddItem(vtkSmartPointer<vtkTranslucentPass>::New());
  passes->AddItem(vtkSmartPointer<vtkVolumetricPass>::New());
  passes->AddItem(vtkSmartPointer<vtkOverlayPass>::New());
  vtkSmartPointer<vtkSequencePass> seq = vtkSmartPointer<vtkSequencePass>::New();
  seq->SetPasses(passes);
  vtkSmartPointer<vtkCameraPass> cam = vtkSmartPointer<vtkCameraPass>::New();
  cam->SetDelegatePass(seq);
  return cam;
}

void SceneGraph::removeShadowPasses() {
  auto *baker = StridedShadowBaker::SafeDownCast(m_shadowBaker);
  if (m_renderer && m_shadowPass) {
    if (baker && baker->HoldsGLObjects())
      releaseShadowGL(m_renderer, m_shadowPass);
    if (m_renderer->GetPass() == m_shadowPass)
      m_renderer->SetPass(nullptr);
  }
  m_shadowPass = nullptr;
  m_shadowBaker = nullptr;
}

int SceneGraph::selectLOD(const cvc::lod::view_params &view, lod_stats *stats) {
  if (stats)
    stats->reset();
  int changes = 0;
  for (const auto &node : getAllGraphicsOfType<LodGraphicsNode>()) {
    if (!node || node->rungCount() == 0)
      continue;
    // Compare ACTIVE rungs: a node's first selection landing on rung 0, which it
    // was already drawing, is not a switch.
    const int before = node->activeRung();
    const int rung = m_lodEnabled ? node->select(view) : node->setRung(0);
    if (rung != before)
      ++changes;
    if (!stats)
      continue;
    ++stats->nodes;
    if (static_cast<std::size_t>(rung) >= stats->rung_nodes.size())
      stats->rung_nodes.resize(static_cast<std::size_t>(rung) + 1, 0);
    ++stats->rung_nodes[static_cast<std::size_t>(rung)];
    if (!node->isVisibleInHierarchy()) {
      ++stats->hidden;
      continue;
    }
    stats->drawn_tris += node->rungTriangles(rung);
    stats->full_tris += node->rungTriangles(0);
  }
  if (stats)
    stats->changes = changes;
  if (changes > 0)
    requestRender();
  return changes;
}

void SceneGraph::setLODEnabled(bool enabled) {
  if (m_lodEnabled == enabled)
    return;
  m_lodEnabled = enabled;
  requestRender();
}

} // namespace gl
} // namespace cvc
