/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The `volume_grid` scene node type. See inc/cvc/gl/ariadne/volume_grid_nodes.h.

#include "volume_grid_contour_props.h"

#include <algorithm>
#include <cstdint>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/scene.h>
#include <cvc/core/app.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/VolumeGridContours.h>
#include <cvc/gl/VolumeGridNode.h>
#include <cvc/gl/VolumeGridSegmentation.h>
#include <cvc/gl/VolumeRenderNode.h>
#include <cvc/gl/VolumeSliceNode.h>
#include <cvc/gl/ariadne/node_data.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/gl/ariadne/tf_binding.h>
#include <cvc/gl/ariadne/volume_grid_nodes.h>
#include <cvc/gl/ariadne/volume_slice_nodes.h> // transfer_function_prop
#include <cvc/state/state.h>
#include <cvc/volume/segmentation_params.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_grid.h>
#include <cvc/volume/volume_grid_segment.h>
#include <cvc/volume/volume_slice.h>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace gl {
namespace ariadne {

namespace ari = cvc::ariadne;

namespace {

void warn(std::vector<std::string> *w, const std::string &m) {
  if (w)
    w->push_back(m);
}

// Seed `key` from `text` while it is empty (a reload over a live tree keeps the live value).
void seed(cvc::state &key, const std::string &text) {
  if (key.value().empty() && !text.empty())
    key.value(text);
}

// A colour prop ([r, g, b] or "r,g,b") as the "r,g,b" a row and a color: widget hold.
std::string color_text(const ari::Value &v) {
  if (!v.is_seq())
    return v.scalar;
  std::string out;
  for (std::size_t i = 0; i < v.items.size(); ++i)
    out += (i ? "," : "") + v.items[i].scalar;
  return out;
}

// The volume: source: { data: <name>, item }, { state: <key> } or { node: <id>, key: <key> }
// (node_data.h). Says what to write when the source: names none of them.
NodeDataSource grid_volume_source(SceneGraph &sg, const RealizedScene &out, const ari::SceneNode &n,
                                  std::vector<std::string> *warnings) {
  if (NodeDataSource s = volume_data_source(sg, out, n))
    return s;
  if (!n.source_file.empty() || !n.source_sdf_mesh.empty()) {
    const std::string entry =
        !n.source_file.empty() ? n.source_file
                               : "{ generate: sdf, params: { mesh: " + n.source_sdf_mesh + " } }";
    warn(warnings, "ari: scene node '" + n.id +
                       "' (volume_grid) reads no file: load it as app data (data: { " + n.id +
                       ": " + entry + " }) and give source: { data: " + n.id + " }");
  } else {
    warn(warnings, "ari: scene node '" + n.id +
                       "' (volume_grid) has no source: give source: { data: <name> }, "
                       "{ state: <key> } or { node: <id> }");
  }
  return {};
}

// The grid's transfer-function binding, one for its model at a time. While nothing draws the
// volume in the 3D view it is the planes' (volume_slice: they read the model themselves, and the
// binding keeps <tf>.range and the overlays on the volume); with display.render set it is that
// renderer's, bound to the grid's model (tf_binding_options::model_key), so the planes and the
// volume colour through one transfer function. Made again whenever the renderer is replaced or
// handed a new volume (VolumeRenderNode::rendererVersion).
struct grid_tf {
  tf_binding_options opt;
  std::shared_ptr<tf_binding> binding;
  std::uint64_t bound = std::numeric_limits<std::uint64_t>::max();

  void tick(const std::shared_ptr<VolumeGridNode> &g, std::vector<std::string> *warnings) {
    const std::shared_ptr<VolumeRenderNode> v = g->volumeRender();
    const std::uint64_t version = v ? v->rendererVersion() : 0;
    if (!binding || version != bound) {
      bound = version;
      binding.reset(); // the old binding stops before the new one owns the key
      std::shared_ptr<GraphicsNode> node = v ? v->renderer() : nullptr;
      tf_target target = tf_target::volume_slice;
      if (node)
        switch (v->rendererKind()) {
        case VolumeRenderNode::kind::vtk:
          target = tf_target::volume;
          break;
        case VolumeRenderNode::kind::volren:
          target = tf_target::volren;
          break;
        case VolumeRenderNode::kind::volslice:
          target = tf_target::volslice;
          break;
        default:
          node.reset();
          break;
        }
      tf_binding_options o = opt;
      if (node)
        o.model_key = g->modelKey();
      else
        node = g;
      const std::shared_ptr<const cvc::volume> now = g->histogramVolume();
      binding = make_transfer_function(node, target, now ? *now : cvc::volume(g->app()),
                                       std::move(o), warnings);
    }
    if (binding)
      binding->tick();
  }
};

// Whether data may still come at `path`, the key a grid's points or session source names
// (absolute; VolumeGridNode::setSourceComing). A dataset's output, as { data: <name> } names it
// (<scope>.data.<name>.<item>, or the root's data.<name>.<item>), comes while the dataset loads,
// and not once it is ready without it, failed, lazy with nothing asking for it, or not there.
// Any other key (a program's: { state: <key> }) may come until it is written.
bool source_may_come(cvc::app &app, const std::string &scope, const std::string &path) {
  const std::string own = ari::resolve_bind(scope, ari::kDataRoot) + cvc::state::SEPARATOR;
  const std::string root = std::string(ari::kDataRoot) + cvc::state::SEPARATOR;
  if (path.rfind(own, 0) != 0 && path.rfind(root, 0) != 0)
    return true;
  return dataset_loading(app, path.substr(0, path.rfind(cvc::state::SEPARATOR)));
}

// The props that seed <node>.grid.*.
void seed_keys(VolumeGridNode &g, const ari::SceneNode &n, const NodeDataSource &volume,
               const NodeDataSource &points, const NodeDataSource &session,
               const NodeDataSource &labels, std::vector<std::string> *warnings) {
  cvc::state &grid = g.getState("grid");
  for (const char *k : {"view", "tool"})
    if (n.props.has(k))
      seed(grid(k), n.props.str(k));
  if (const ari::Value *s = n.props.find("slice")) {
    if (s->is_map()) {
      for (const char *a : {"x", "y", "z"})
        if (s->has(a))
          seed(grid(std::string("slice.") + a), s->str(a));
    } else {
      warn(warnings, "ari: scene node '" + n.id + "': slice: must be a map of x, y, z");
    }
  }
  if (const ari::Value *d = n.props.find("display")) {
    if (d->is_map()) {
      const std::vector<std::string> names = cvc::param_names<cvc::volume_grid_display_params>();
      for (const auto &e : d->entries) {
        if (std::find(names.begin(), names.end(), e.first) == names.end())
          warn(warnings, "ari: scene node '" + n.id + "': display: '" + e.first +
                             "' is not one of its keys -- ignored");
        else
          seed(grid("display." + e.first), e.second.scalar);
      }
    } else {
      warn(warnings, "ari: scene node '" + n.id + "': display: must be a map");
    }
  }
  // segment: the Segmentation tab's keys: seeded_segmentation_params' and the view's, and under
  // mesh: class_surface_params'.
  if (const ari::Value *s = n.props.find("segment")) {
    if (s->is_map()) {
      std::vector<std::string> names = cvc::param_names<cvc::seeded_segmentation_params>();
      const std::vector<std::string> view =
          cvc::param_names<cvc::volume_grid_segment_view_params>();
      names.insert(names.end(), view.begin(), view.end());
      const std::vector<std::string> mesh = cvc::param_names<cvc::class_surface_params>();
      const auto has = [](const std::vector<std::string> &v, const std::string &k) {
        return std::find(v.begin(), v.end(), k) != v.end();
      };
      for (const auto &e : s->entries) {
        if (e.first == "mesh" && e.second.is_map()) {
          for (const auto &m : e.second.entries) {
            if (has(mesh, m.first))
              seed(grid("segment.mesh." + m.first), color_text(m.second));
            else
              warn(warnings, "ari: scene node '" + n.id + "': segment: mesh: '" + m.first +
                                 "' is not one of its keys -- ignored");
          }
        } else if (has(names, e.first)) {
          seed(grid("segment." + e.first), e.second.scalar);
        } else {
          warn(warnings, "ari: scene node '" + n.id + "': segment: '" + e.first +
                             "' is not one of its keys -- ignored");
        }
      }
    } else {
      warn(warnings, "ari: scene node '" + n.id + "': segment: must be a map");
    }
  }
  // request: one command the grid runs once its volume is there, and the points and session it
  // names (request: segment: a document that opens segmented, from the seeds it names).
  if (n.props.has("request"))
    seed(grid("request"), n.props.str("request"));
  seed(grid("source.volume"), volume.path);
  seed(grid("source.points"), points.path);
  seed(grid("source.session"), session.path);
  seed(grid("source.labels"), labels.path);
  for (const char *k : {"var", "time"})
    if (n.props.has(k))
      seed(grid(std::string("source.") + k), n.props.str(k));
  // classes: the rows a list: binds, while there are none.
  if (const ari::Value *c = n.props.find("classes")) {
    cvc::state &rows = grid("classes");
    if (!c->is_seq()) {
      warn(warnings, "ari: scene node '" + n.id + "': classes: must be a list");
    } else if (rows.value().empty()) {
      for (std::size_t i = 0; i < c->items.size(); ++i) {
        const ari::Value &row = c->items[i];
        cvc::state &r = rows(std::to_string(i));
        if (!row.is_map() || !row.has("name")) {
          warn(warnings,
               "ari: scene node '" + n.id + "': classes[" + std::to_string(i) + "] needs a name");
          continue;
        }
        r("name").value(row.str("name"));
        if (const ari::Value *col = row.find("color"))
          r("color").value(color_text(*col));
        if (row.has("radius"))
          r("radius").value(row.str("radius"));
      }
      rows.value(std::to_string(c->items.size()));
    }
  }
}

std::shared_ptr<GraphicsNode> realize_volume_grid(SceneGraph &sg, const ari::SceneNode &n,
                                                  GraphicsNode *parent, RealizedScene &out,
                                                  std::vector<std::string> *warnings) {
  cvc::app &app = sg.appContext();
  const std::string prefix = out.bind_prefix;
  const NodeDataSource volume = grid_volume_source(sg, out, n, warnings);
  const NodeDataSource points = prop_data_source(app, prefix, n, "points", "classes", warnings);
  const NodeDataSource session = prop_data_source(app, prefix, n, "session", "session", warnings);
  const NodeDataSource labels = prop_data_source(app, prefix, n, "labels", "labels", warnings);
  if (n.props.has("region_reads"))
    warn(warnings, "ari: scene node '" + n.id +
                       "': region_reads: the node reads no file (a host gives a large one read "
                       "plane by plane as a slice_source on the volume's key) -- ignored");

  GraphicsNode *pr = parent ? parent : sg.getGraphicsRoot().get();
  if (!parent && sg.hasGraphics(n.id)) // last-wins parity with sg.addGraphics (see volren)
    sg.removeGraphics(n.id);
  std::shared_ptr<VolumeGridNode> g = pr->addGraphicsChild<VolumeGridNode>(n.id);
  if (!g)
    return nullptr;
  if (!parent)
    sg.registerGraphics(n.id, g);
  g->setScope(prefix);
  g->ensureChildren();
  // The transfer function's model: the grid's own, or (transfer_function: { follow: <id> }) the
  // model of the node beside it, which the planes and the 3D view then draw through as a follower.
  tf_binding_options opt;
  opt.seed = transfer_function_prop(n, warnings);
  if (const std::string followed = apply_transfer_function_options(n, *g, opt, true, warnings);
      !followed.empty())
    g->setModelKey(followed);
  seed_keys(*g, n, volume, points, session, labels, warnings);
  const std::string contour_data = seed_volume_grid_contour_props(app, prefix, *g, n, warnings);

  // The views find the planes by their tags: the grid's id (a view showing this grid alone) and
  // their own name (slice_xy ...).
  for (cvc::slice_axis a : {cvc::slice_axis::z, cvc::slice_axis::y, cvc::slice_axis::x}) {
    std::vector<std::string> tags = n.tags;
    tags.push_back(n.id);
    tags.push_back(VolumeGridNode::sliceName(a));
    out.nodes.push_back({n.id + "_" + VolumeGridNode::sliceName(a), tags, g->slice(a)});
  }
  std::vector<std::string> tags = n.tags;
  tags.push_back(n.id);
  tags.push_back("surfaces");
  out.nodes.push_back({n.id + "_surfaces", tags, g->surfaces()});

  // A request waits for the points and the session the node names while they may still come.
  {
    cvc::app *ap = &app;
    g->setSourceComing(
        [ap, prefix](const std::string &path) { return source_may_come(*ap, prefix, path); });
  }
  g->tick(); // a volume already on the tree is taken now, so the scene frames on it

  // The transfer function, over the volume (or the stand-in plane of a slice_source read plane by
  // plane); it follows the volume as it changes, and has none until the first arrives.
  std::weak_ptr<VolumeGridNode> weak = g;
  opt.volume_source = [weak]() -> std::shared_ptr<const cvc::volume> {
    const std::shared_ptr<VolumeGridNode> node = weak.lock();
    return node ? node->histogramVolume() : nullptr;
  };
  auto tf = std::make_shared<grid_tf>();
  tf->opt = std::move(opt);
  tf->tick(g, warnings);

  out.custom_ticks.push_back([weak, tf](vtkRenderer *) {
    const std::shared_ptr<VolumeGridNode> node = weak.lock();
    if (!node) {
      tf->binding.reset();
      return;
    }
    node->tick();
    tf->tick(node, nullptr); // after the node's tick: a renderer it made is bound this frame
  });
  // While a segmentation runs, or a request waits for the volume, points or session the node names
  // (the node keeps grid.request until they come), the scene has work in flight.
  out.pending_work.push_back([weak]() {
    const std::shared_ptr<VolumeGridNode> node = weak.lock();
    return node && (node->segmentation().running() ||
                    (node->source() && !node->getState("grid.request").value().empty()));
  });
  // The contours' tile (running, asked for, or due once the contours load) is work in flight too.
  {
    cvc::app *ap = &app;
    out.pending_work.push_back([weak, ap, contour_data]() {
      const std::shared_ptr<VolumeGridNode> node = weak.lock();
      if (!node)
        return false;
      if (!contour_data.empty() && dataset_loading(*ap, contour_data))
        return true;
      // A request waits for the volume: a document's trace or tile is work to come.
      return node->contours().busy() || !node->getState("grid.request").value().empty();
    });
  }
  // While a dataset the node follows is loading, the scene has work in flight.
  wait_for_datasets(out, app, g, {volume, points, session, labels});
  return g;
}

} // namespace

void register_volume_grid_node_type(cvc::app &app) {
  NodeTypeOptions options;
  options.reads_data = true; // source: { data } is the volume the node follows
  register_scene_node_type(app, "volume_grid", realize_volume_grid, options);
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
