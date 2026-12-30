// Headless functional check for cvcGL graphics *removal*: build a scene graph,
// add a geometry node, pump, then remove it. Exercises the add + remove path
// with no VTK renderer set (m_renderer == nullptr) — the shape the embedded
// Python lab (pycvc.gl) drives when scripting scene nodes headless. Then a node's
// alias (SceneGraph::setAlias, what room_view's entity:<name> is): found by
// getGraphics only after a miss, never a node of its own, so removing by it
// unlinks nothing, and it finds the node again once one is added under the name.
// These tests assert(), and cvcpkg builds them Release -- where NDEBUG makes
// assert() expand to nothing and every check below would pass vacuously.
// Undefine it before <cassert> so the assertions actually run.
#undef NDEBUG
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/SceneGraph.h>

using cvc::gl::SceneGraph;

int main() {
  cvc::app app;
  SceneGraph sg(app);

  cvc::geometry tri;
  cvc::geometry::point_t p;
  for (int i = 0; i < 3; ++i) {
    p[0] = i;
    p[1] = 0;
    p[2] = 0;
    tri.points().push_back(p);
  }
  cvc::geometry::tri_t t;
  t[0] = 0;
  t[1] = 1;
  t[2] = 2;
  tri.tris().push_back(t);

  auto node = sg.addGraphics("tri", tri);
  assert(node);
  sg.processEvents(); // the re-pumpable pump
  assert(sg.hasGraphics("tri"));

  // An alias: getGraphics finds the node by it; it is no node of its own.
  const std::size_t nodes = sg.getAllGraphics().size();
  sg.setAlias("entity:ALPHA 1", "tri");
  assert(sg.aliasTarget("entity:ALPHA 1") == "tri");
  assert(sg.getGraphics("entity:ALPHA 1") == node);
  assert(!sg.hasGraphics("entity:ALPHA 1"));
  assert(sg.getAllGraphics().size() == nodes);
  // Removing by the alias unlinks nothing (it is not in the lookup).
  sg.removeGraphics("entity:ALPHA 1");
  assert(sg.getGraphics("tri") == node && sg.getGraphics("entity:ALPHA 1") == node);
  // A node of the alias's own name wins over it.
  auto own = sg.addGraphics("own", tri);
  sg.setAlias("own", "tri");
  assert(sg.getGraphics("own") == own);
  sg.clearAlias("own");
  sg.removeGraphics("own");
  // An alias of an alias resolves nothing (one step), and an unset one is no error.
  sg.setAlias("second", "entity:ALPHA 1");
  assert(sg.getGraphics("second") == nullptr);
  sg.clearAlias("second");
  sg.clearAlias("never set");
  assert(sg.aliasTarget("never set").empty());

  // The path under test: remove the node headless (no renderer set).
  sg.removeGraphics("tri");
  sg.processEvents();
  assert(!sg.hasGraphics("tri"));
  // The alias outlives its node and finds nothing, then the node built again under the name.
  assert(sg.getGraphics("entity:ALPHA 1") == nullptr);
  auto again = sg.addGraphics("tri", tri);
  assert(again && sg.getGraphics("entity:ALPHA 1") == again);
  // Pointed elsewhere, then cleared.
  auto other = sg.addGraphics("other", tri);
  sg.setAlias("entity:ALPHA 1", "other");
  assert(sg.getGraphics("entity:ALPHA 1") == other);
  sg.clearAlias("entity:ALPHA 1");
  assert(sg.getGraphics("entity:ALPHA 1") == nullptr && sg.aliasTarget("entity:ALPHA 1").empty());
  sg.removeGraphics("other");
  sg.removeGraphics("tri");
  sg.processEvents();

  std::printf("cvcGL remove: OK (nodes=%zu)\n", sg.getAllGraphics().size());
  return 0;
}
