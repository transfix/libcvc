/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// SceneViews — the `viewport` widget. See inc/cvc/gl/ariadne/scene_views.h.

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cvc/ariadne/bind.h> // resolve_bind, write: where a pick lands
#include <cvc/ariadne/widget.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/MoleculeNode.h> // a molecule's spheres, picked exactly
#include <cvc/gl/NullGraphicNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/TouchScroll.h>
#include <cvc/gl/Viewport.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/gl/VolRenNode.h>
#include <cvc/gl/VolSliceNode.h>
#include <cvc/gl/VolumeLook.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/gl/VolumeSliceNode.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/gl/ariadne/scene_views.h>
#include <cvc/gl/ariadne/vehicle_view.h>       // world_entity_nodes: a hidden world's entities
#include <cvc/gl/ariadne/volume_slice_nodes.h> // transfer_function_value: an override's model
#include <cvc/tf/model.h>
#include <cvc/volume/volume_slice.h> // parse_slice_axis: a slice view's axis
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellPicker.h>
#include <vtkColorTransferFunction.h>
#include <vtkCommand.h>
#include <vtkMapper.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPiecewiseFunction.h>
#include <vtkPlaneCollection.h>
#include <vtkPropCollection.h>
#include <vtkProperty.h>
#include <vtkRenderPass.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkShaderProperty.h>
#include <vtkSmartPointer.h>
#include <vtkSmartVolumeMapper.h>
#include <vtkTransform.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // the window's clip rect: the part of the widget that shows
#endif

namespace cvc {
namespace gl {
namespace ariadne {

namespace ari = cvc::ariadne;

namespace {

// An override:'s look: the fields it sets on a node's actors in one view, the rest as the node has
// them. Later entries win field by field, unless an entry's mode is replace. Its transform is kept
// apart (View::draw composes them).
struct Look {
  int rep = -1; // VTK_POINTS / VTK_WIREFRAME / VTK_SURFACE, -1 unset
  double opacity = -1.0, line_width = -1.0, point_size = -1.0;
  bool has_color = false;
  double color[3] = {1.0, 1.0, 1.0};
  bool replace = false;   // mode: replace: start over from the node's own look
  bool has_xform = false; // transform: { position, rotation, scale }
  double xform[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  // A volume's own transfer function (VolumeLook): a model given in place, or the model string at
  // a state key (`transfer_function: { bind: <key> }`, tf_key; read every frame by the widget).
  bool has_tf = false;
  cvc::tf::model tf;
  std::string tf_key;
  // Nothing for a mesh's actors (a transfer function is a volume's only).
  bool empty() const {
    return rep < 0 && opacity < 0.0 && line_width < 0.0 && point_size < 0.0 && !has_color;
  }
  bool mesh_only() const { return rep >= 0 || line_width >= 0.0 || point_size >= 0.0; }
  void merge(const Look &o) {
    if (o.has_tf || !o.tf_key.empty()) {
      has_tf = o.has_tf;
      tf = o.tf;
      tf_key = o.tf_key;
    }
    if (o.rep >= 0)
      rep = o.rep;
    if (o.opacity >= 0.0)
      opacity = o.opacity;
    if (o.line_width >= 0.0)
      line_width = o.line_width;
    if (o.point_size >= 0.0)
      point_size = o.point_size;
    if (o.has_color) {
      has_color = true;
      std::copy(o.color, o.color + 3, color);
    }
  }
  bool operator==(const Look &o) const {
    return rep == o.rep && opacity == o.opacity && line_width == o.line_width &&
           point_size == o.point_size && has_color == o.has_color &&
           (!has_color || std::equal(color, color + 3, o.color)) && has_tf == o.has_tf &&
           (!has_tf || tf == o.tf) && tf_key == o.tf_key;
  }
};

// What a look does to a volume: its transfer function, colour and opacity, in that order.
VolumeLook volume_look(const Look &l) {
  VolumeLook v;
  v.has_tf = l.has_tf;
  if (l.has_tf)
    v.tf = l.tf;
  v.has_color = l.has_color;
  std::copy(l.color, l.color + 3, v.color.begin());
  v.opacity = l.opacity;
  return v;
}

// A `type: volume` node's property restyled for a view: the view's transfer function (lowered over
// the node's data range [lo, hi]) or a copy of the node's own functions, then every colour point
// in one colour, then every opacity point scaled. New functions: the node's are never touched.
void restyle_volume_property(vtkVolumeProperty *q, vtkVolumeProperty *ap, const VolumeLook &look,
                             double lo, double hi) {
  vtkSmartPointer<vtkColorTransferFunction> c = vtkSmartPointer<vtkColorTransferFunction>::New();
  vtkSmartPointer<vtkPiecewiseFunction> o = vtkSmartPointer<vtkPiecewiseFunction>::New();
  if (look.has_tf) {
    double a = 0.0, b = 1.0;
    cvc::tf::effective_domain(look.tf, true, lo, hi, a, b);
    const std::vector<double> ct = cvc::tf::color_table(look.tf, a, b);
    const std::vector<double> ot = cvc::tf::opacity_table(look.tf, a, b);
    for (std::size_t i = 0; i + 3 < ct.size(); i += 4)
      c->AddRGBPoint(ct[i], ct[i + 1], ct[i + 2], ct[i + 3]);
    for (std::size_t i = 0; i + 1 < ot.size(); i += 2)
      o->AddPoint(ot[i], ot[i + 1]);
    // A transparent model lowers to no points; the mapper would draw a ramp of its own for an empty
    // function, so it gets explicit transparent black instead.
    if (c->GetSize() == 0) {
      c->AddRGBPoint(a, 0.0, 0.0, 0.0);
      c->AddRGBPoint(b, 0.0, 0.0, 0.0);
    }
    if (o->GetSize() == 0) {
      o->AddPoint(a, 0.0);
      o->AddPoint(b, 0.0);
    }
  } else {
    if (vtkColorTransferFunction *f = ap->GetRGBTransferFunction())
      c->DeepCopy(f);
    if (vtkPiecewiseFunction *f = ap->GetScalarOpacity())
      o->DeepCopy(f);
  }
  if (look.has_color)
    for (int i = 0; i < c->GetSize(); ++i) {
      double node[6];
      c->GetNodeValue(i, node);
      std::copy(look.color.begin(), look.color.end(), node + 1);
      c->SetNodeValue(i, node);
    }
  if (look.opacity >= 0.0)
    for (int i = 0; i < o->GetSize(); ++i) {
      double node[4];
      o->GetNodeValue(i, node);
      node[1] = std::clamp(node[1] * look.opacity, 0.0, 1.0);
      o->SetNodeValue(i, node);
    }
  q->SetColor(c);
  q->SetScalarOpacity(o);
}

// A restyled stand-in for one of the main view's actors: its own vtkActor and vtkProperty over the
// SAME mapper (the geometry is not copied), kept in step with the original each frame.
struct Twin {
  vtkSmartPointer<vtkActor> actor;
  vtkSmartPointer<vtkVolume> volume;          // a volume node's stand-in
  vtkSmartPointer<vtkSmartVolumeMapper> vmap; // ... and its own mapper, while it restyles
  vtkSmartPointer<vtkMatrix4x4> placed;       // where a transform: override puts it
  vtkMTimeType copied = 0; // the original's property MTime when it was last copied
  Look look;               // the look last applied
  VolumeLook vlook;        // ... to a volume
  bool seen = false;       // drawn this frame
};

// One override: entry, resolved for this frame: its look, and the props it covers, each with the
// world matrix of the node the entry names (the frame its transform: applies in). "*" covers all,
// in world space.
struct Entry {
  Look look;
  bool all = false;
  std::unordered_map<vtkProp *, std::array<double, 16>> props;
};

// The scene's volume nodes, by prop: how a view from its own camera draws each.
enum class VolumeKind { slices, raycast, gpu };
struct VolumeProp {
  VolumeKind kind = VolumeKind::gpu;
  GraphicsNode *node = nullptr;
};

void identity(double m[16]) {
  for (int i = 0; i < 16; ++i)
    m[i] = (i % 5 == 0) ? 1.0 : 0.0;
}

// b at a's place, or at X times a's place (a transform: override, a world-space premultiplier).
void place(vtkProp3D *b, vtkProp3D *a, const double *X, vtkSmartPointer<vtkMatrix4x4> &placed) {
  if (!X) {
    b->SetPosition(a->GetPosition());
    b->SetOrientation(a->GetOrientation());
    b->SetScale(a->GetScale());
    b->SetOrigin(a->GetOrigin());
    b->SetUserMatrix(a->GetUserMatrix());
    b->SetUserTransform(a->GetUserTransform());
    return;
  }
  if (!placed)
    placed = vtkSmartPointer<vtkMatrix4x4>::New();
  double m[16];
  vtkMatrix4x4::Multiply4x4(X, a->GetMatrix()->GetData(), m);
  placed->DeepCopy(m);
  b->SetUserTransform(nullptr);
  b->SetPosition(0.0, 0.0, 0.0);
  b->SetOrientation(0.0, 0.0, 0.0);
  b->SetScale(1.0, 1.0, 1.0);
  b->SetOrigin(0.0, 0.0, 0.0);
  b->SetUserMatrix(placed);
}

} // namespace

struct SceneViews::View {
  std::string name;  // the viewport's, and its camera's viewer: <prefix>.viewers.<name>.camera
  std::string scene; // the scene it shows: "" the main one, a scenes: entry, or a mount's
  Viewport *vp = nullptr;
  // The scene's own viewport (a mount's scene window, ARIADNE_SHELL.md 4.4), drawn as it is: no
  // mirror filter, no shadow pass of its own, and the scene's, not this view's, to remove.
  bool own_viewport = false;
  std::vector<std::string> show, hide; // tags; show empty = every tag
  bool chrome = true;                  // the scene's grid, axes and bounding box
  ari::SceneCamera start;              // its own camera: mode, track, where its orbit starts
  // mode: slice: the axis it looks down (0 x, 1 y, 2 z), from `axis:` -- a name, or the value of
  // the state key `axis: { bind: <key> }` names (absolute), read every frame.
  int slice_axis = 2;
  std::string axis_key;
  std::string camera;                  // the camera it draws from: "" its own, "main", or a name
  vtkSmartPointer<vtkCamera> own;      // its own vtkCamera, kept while it draws from another
  // Its shadows: "shared" (the maps its scene's renderer bakes), "own" (a baker of its own, for the
  // casters it draws), or "off".
  std::string shadow_mode = "shared";
  std::pair<const void *, double> shadow_key{nullptr, -1.0}; // what shadow_pass was made from
  std::string shadow_built;                                  // ... and in which mode
  vtkSmartPointer<vtkRenderPass> shadow_pass;
  bool input = true;   // drags and the wheel move its camera
  // input: pick: the left button picks instead of turning the camera, writing where it landed
  // under pick_key (absolute) and raising on_pick.
  bool pick = false;
  std::string pick_key, on_pick;
  bool picking = false; // a left press that picks is down
  long pick_seq = 0;
  std::string held_on_pick; // the node on_pick: the press that is down landed on: its drags' and
                            // release's too, wherever they land

  // pointer: where the pointer is, written under pointer_key (absolute) as it moves with no
  // button down (phase "hover").
  std::string pointer_key;
  long pointer_seq = 0;
  bool drawn = false;  // a widget drew it this frame
  bool fresh = true;   // made this frame: the widget readies it before its first draw
  bool framed = false; // its camera has been framed on what it shows
  double region[4] = {-1.0, -1.0, -1.0, -1.0};
  std::unordered_set<vtkProp *> hidden; // the main view's props this one leaves out
  // override: entries in order: a node id, a tag, or "*" (everything), and its look.
  std::vector<std::pair<std::string, Look>> overrides;
  std::vector<Entry> entries; // ... resolved to props, this frame
  long override_nodes = -1;   // the nodes they reached, as last written (.override_nodes)
  std::unordered_map<vtkProp *, VolumeProp> volumes;
  bool own_eye = true; // its camera is not the main view's
  std::unordered_set<std::string> warned; // override: entries already warned about
  // transfer_function: { bind } models, by key: the string last read there and the model it is.
  std::unordered_map<std::string, std::pair<std::string, cvc::tf::model>> bound_tf;
  std::unordered_map<vtkProp *, Twin> twins;
  bool dragging = false, panning = false;
  int settle = 0; // frames a throttled view (refresh_hz) still draws after input on it

  // What the mirror draws for the main view's prop p (Viewport::setMirrorFilter).
  vtkProp *draw(vtkProp *p) {
    if (hidden.count(p))
      return nullptr;
    // Its look: the entries that cover it, in order; their transforms compose, each in the frame of
    // the node it names.
    Look look;
    double X[16];
    identity(X);
    bool moved = false;
    for (const Entry &e : entries) {
      const std::array<double, 16> *frame = nullptr;
      if (!e.all) {
        auto it = e.props.find(p);
        if (it == e.props.end())
          continue;
        frame = &it->second;
      }
      if (e.look.replace) {
        look = Look{};
        identity(X);
        moved = false;
      }
      look.merge(e.look);
      if (e.look.has_xform) {
        double F[16], Fi[16], M[16], N[16];
        if (frame)
          std::copy(frame->begin(), frame->end(), F);
        else
          identity(F);
        vtkMatrix4x4::Invert(F, Fi);
        vtkMatrix4x4::Multiply4x4(F, e.look.xform, M);
        vtkMatrix4x4::Multiply4x4(M, Fi, N);
        vtkMatrix4x4::Multiply4x4(N, X, M);
        std::copy(M, M + 16, X);
        moved = true;
      }
    }
    // The volumes take their own restyling (VolumeLook: transfer function, colour, opacity); a
    // drawstyle, line_width or point_size means nothing to them (prepare warns once).
    const VolumeLook vlook = volume_look(look);
    const VolumeLook *styled = vlook.empty() ? nullptr : &vlook;
    auto vi = volumes.find(p);
    if (vi != volumes.end()) {
      switch (vi->second.kind) {
      case VolumeKind::raycast:
        // A volren node's picture is raycast for one camera and one size, so every view draws a
        // raycast of its own (camera: main too, at its own size), with the view's look. A
        // transform: does not move it.
        return static_cast<VolRenNode *>(vi->second.node)->viewProp(vp->renderer(), styled);
      case VolumeKind::slices: {
        // A volslice node's slices face the camera they were swept for: a view from another camera,
        // or a restyled one, draws slices of its own, with uniforms of its own and its look's
        // transfer-function texture. A transform: moves them.
        vtkProp *src = p;
        if (own_eye || styled)
          src = static_cast<VolSliceNode *>(vi->second.node)->viewProp(vp->renderer(), styled);
        if (!src || !moved)
          return src;
        if (vtkActor *a = vtkActor::SafeDownCast(src))
          return actor_twin(p, a, Look{}, X);
        return src;
      }
      case VolumeKind::gpu:
        if (!styled && !moved)
          return p;
        if (vtkVolume *vol = vtkVolume::SafeDownCast(p))
          return volume_twin(p, vol, vlook, moved ? X : nullptr,
                             static_cast<VolumeNode *>(vi->second.node));
        return p;
      }
    }
    if (vtkVolume *vol = vtkVolume::SafeDownCast(p)) // another node's volume
      return styled || moved ? volume_twin(p, vol, vlook, moved ? X : nullptr, nullptr) : p;
    if (look.empty() && !moved)
      return p;
    vtkActor *a = vtkActor::SafeDownCast(p);
    if (!a || !a->GetMapper())
      return p;
    return actor_twin(p, a, look, moved ? X : nullptr);
  }

  // A restyled or moved stand-in for actor a (the main view's prop p, or a volslice view's slices):
  // an actor of its own over a's mapper, with a's property and `look`, at a's place or X times it.
  vtkProp *actor_twin(vtkProp *p, vtkActor *a, const Look &look, const double *X) {
    Twin &t = twins[p];
    if (!t.actor)
      t.actor = vtkSmartPointer<vtkActor>::New();
    vtkActor *b = t.actor;
    if (b->GetMapper() != a->GetMapper())
      b->SetMapper(a->GetMapper());
    b->SetShaderProperty(a->GetShaderProperty()); // the node's shader: replacements, shared
    b->SetTexture(a->GetTexture());
    place(b, a, X, t.placed);
    b->SetVisibility(a->GetVisibility()); // an LOD ladder shows one rung
    b->SetPickable(false);
    const vtkMTimeType m = a->GetProperty()->GetMTime();
    if (m != t.copied || !(look == t.look)) {
      vtkProperty *q = b->GetProperty();
      q->DeepCopy(a->GetProperty());
      if (look.rep >= 0)
        q->SetRepresentation(look.rep);
      if (look.opacity >= 0.0)
        q->SetOpacity(look.opacity);
      if (look.line_width >= 0.0)
        q->SetLineWidth(look.line_width);
      if (look.point_size >= 0.0)
        q->SetPointSize(look.point_size);
      if (look.has_color)
        q->SetColor(look.color[0], look.color[1], look.color[2]);
      t.copied = m;
      t.look = look;
    }
    // A see-through override draws in the translucent pass even where the node is forced opaque.
    const bool see_through = look.opacity >= 0.0 && look.opacity < 1.0;
    b->SetForceOpaque(see_through ? false : a->GetForceOpaque());
    b->SetForceTranslucent(see_through || a->GetForceTranslucent());
    t.seen = true;
    return b;
  }

  // A `type: volume` node's stand-in (or another node's volume, `node` null): a vtkVolume of its
  // own, moved by a transform: override, over the node's own mapper; restyled, with a property of
  // its own (restyle_volume_property, over the node's data range). With cvcpkg's VTK (9.5.0+cvc.8,
  // vtkGPUVolumeRayCastMapper::TransferFunctionsPerProperty) the node's mapper draws them all: it
  // uploads the volume once and keeps each property's transfer-function tables. With an older VTK
  // a GPU volume mapper uploads its volume again whenever another vtkVolume draws it, so a restyled
  // stand-in gets a mapper of its own, which holds a second copy of the volume.
  vtkProp *volume_twin(vtkProp *p, vtkVolume *a, const VolumeLook &look, const double *X,
                       VolumeNode *node) {
    vtkVolumeProperty *ap = a->GetProperty();
    if (!a->GetMapper() || !ap)
      return a;
    Twin &t = twins[p];
    if (!t.volume)
      t.volume = vtkSmartPointer<vtkVolume>::New();
    vtkVolume *b = t.volume;
    place(b, a, X, t.placed);
    b->SetVisibility(a->GetVisibility());
    b->SetPickable(false);
    b->SetShaderProperty(a->GetShaderProperty()); // the node's shader replacements, shared
    t.seen = true;
    auto *am = vtkSmartVolumeMapper::SafeDownCast(a->GetMapper());
#ifdef CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY
    if (am)
      am->TransferFunctionsPerPropertyOn(); // stays on: the node and every stand-in share it
#endif
    if (look.empty()) {
      t.vmap = nullptr;
      if (b->GetMapper() != a->GetMapper())
        b->SetMapper(a->GetMapper());
      if (b->GetProperty() != ap)
        b->SetProperty(ap);
      return b;
    }
    if (!am)
      return a; // only VolumeNode's mapper is restyled
#ifdef CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY
    t.vmap = nullptr;
    if (b->GetMapper() != am)
      b->SetMapper(am);
#else
    if (!t.vmap)
      t.vmap = vtkSmartPointer<vtkSmartVolumeMapper>::New();
    vtkSmartVolumeMapper *bm = t.vmap;
    if (bm->GetInputDataObject(0, 0) != am->GetInputDataObject(0, 0))
      bm->SetInputDataObject(am->GetInputDataObject(0, 0));
    bm->SetBlendMode(am->GetBlendMode());
    bm->SetAutoAdjustSampleDistances(am->GetAutoAdjustSampleDistances());
#ifdef CVC_VTK_HAS_FINISH_EVERY_RENDER
    bm->FinishEveryRenderOff(); // as the node's: a still render does not wait for the GPU
#endif
    bm->SetSampleDistance(am->GetSampleDistance());
    bm->SetVolumetricScatteringBlending(am->GetVolumetricScatteringBlending());
    bm->SetGlobalIlluminationReach(am->GetGlobalIlluminationReach());
    bm->SetClippingPlanes(am->GetClippingPlanes());
    if (b->GetMapper() != bm)
      b->SetMapper(bm);
#endif
    // Its property: the node's, restyled, made again when the node's property (or one of its
    // functions) or the look changes.
    vtkMTimeType m = ap->GetMTime();
    if (vtkPiecewiseFunction *f = ap->GetScalarOpacity())
      m = std::max(m, f->GetMTime());
    if (vtkColorTransferFunction *f = ap->GetRGBTransferFunction())
      m = std::max(m, f->GetMTime());
    if (b->GetProperty() == ap || m != t.copied || look != t.vlook) {
      double lo = 0.0, hi = 1.0;
      if (node)
        node->dataRange(lo, hi);
      else if (vtkColorTransferFunction *f = ap->GetRGBTransferFunction())
        f->GetRange(lo, hi);
      vtkSmartPointer<vtkVolumeProperty> q = vtkSmartPointer<vtkVolumeProperty>::New();
      q->DeepCopy(ap);
      restyle_volume_property(q, ap, look, lo, hi);
      b->SetProperty(q);
      t.copied = m;
      t.vlook = look;
    }
    return b;
  }
};

namespace {

// A tag list: a YAML sequence, or one string of names split at commas and spaces.
std::vector<std::string> tag_list(const ari::Value *v) {
  std::vector<std::string> out;
  if (!v)
    return out;
  auto add_words = [&out](const std::string &s) {
    std::string cur;
    for (char c : s + " ") {
      if (c == ',' || c == ' ' || c == '\t') {
        if (!cur.empty())
          out.push_back(cur);
        cur.clear();
      } else {
        cur += c;
      }
    }
  };
  if (v->is_seq()) {
    for (const ari::Value &i : v->items)
      if (i.is_scalar())
        add_words(i.scalar);
  } else if (v->is_scalar()) {
    add_words(v->scalar);
  }
  return out;
}

bool has_any(const std::vector<std::string> &tags, const std::vector<std::string> &names) {
  for (const std::string &t : tags)
    if (std::find(names.begin(), names.end(), t) != names.end())
      return true;
  return false;
}

// Whether a node with `tags` is in a view that shows `show` (every tag when empty) and hides
// `hide`. A node's tags hold for its subtree, so a node out of the view takes its children along
// (an entry with subtree false only its own props); an untagged node is in every view.
bool in_view(const std::vector<std::string> &tags, const std::vector<std::string> &show,
             const std::vector<std::string> &hide) {
  if (tags.empty())
    return true;
  if (has_any(tags, hide))
    return false;
  return show.empty() || has_any(tags, show);
}

// The tagged nodes a view of a scene walks for its show: / hide:, override: and framing: its
// realized scene's, then those the host draws into it itself (SceneSlot::extra). Either is null
// when there are none.
using TaggedList = std::vector<RealizedScene::TaggedNode>;
std::array<const TaggedList *, 2> tagged_lists(const RealizedScene *rs, const TaggedList *extra) {
  return {rs ? &rs->nodes : nullptr, extra};
}

void collect(const std::shared_ptr<GraphicsNode> &n, std::unordered_set<vtkProp *> &out,
             bool subtree = true) {
  if (!n)
    return;
  std::vector<vtkProp *> props;
  n->collectViewProps(props, subtree);
  out.insert(props.begin(), props.end());
}

// One override: entry's look: { drawstyle: surface | wireframe | points, opacity, color: [r, g, b],
// line_width, point_size }.
Look look_of(const ari::Value &v) {
  Look l;
  if (!v.is_map())
    return l;
  l.replace = v.str("mode") == "replace";
  // transform: { position: [x, y, z], rotation: [rx, ry, rz] (degrees), scale: s | [sx, sy, sz] },
  // as a node's transform: spells it (translate, then rotate z, y, x, then scale).
  if (const ari::Value *tf = v.find("transform"))
    if (tf->is_map()) {
      auto vec = [tf](const char *key, double def, double out[3]) {
        out[0] = out[1] = out[2] = def;
        if (const ari::Value *x = tf->find(key)) {
          if (x->is_seq() && x->items.size() >= 3)
            for (int i = 0; i < 3; ++i)
              out[i] = x->items[i].as_double();
          else if (x->is_scalar())
            out[0] = out[1] = out[2] = x->as_double();
        }
      };
      double pos[3], rot[3], scl[3];
      vec("position", 0.0, pos);
      vec("rotation", 0.0, rot);
      vec("scale", 1.0, scl);
      vtkNew<vtkTransform> t;
      t->Translate(pos);
      t->RotateZ(rot[2]);
      t->RotateY(rot[1]);
      t->RotateX(rot[0]);
      t->Scale(scl);
      const double *d = t->GetMatrix()->GetData();
      std::copy(d, d + 16, l.xform);
      l.has_xform = true;
    }
  const std::string ds = v.str("drawstyle");
  if (ds == "wireframe")
    l.rep = VTK_WIREFRAME;
  else if (ds == "points")
    l.rep = VTK_POINTS;
  else if (ds == "surface")
    l.rep = VTK_SURFACE;
  l.opacity = v.num("opacity", -1.0);
  l.line_width = v.num("line_width", -1.0);
  l.point_size = v.num("point_size", -1.0);
  // transfer_function: a volume's own (VolumeLook): `preset:` and the cvc::tf::model keys, as a
  // volume node's transfer_function: takes them, or { bind: <key> } (resolved by the widget).
  if (const ari::Value *tf = v.find("transfer_function")) {
    if (tf->is_map() && tf->has("bind")) {
      l.tf_key = tf->str("bind");
    } else {
      l.tf = transfer_function_value(*tf, "viewport override", nullptr);
      l.has_tf = true;
    }
  }
  if (const ari::Value *c = v.find("color"))
    if (c->is_seq() && c->items.size() >= 3) {
      l.has_color = true;
      for (int i = 0; i < 3; ++i)
        l.color[i] = c->items[i].as_double();
    }
  // material: { color, opacity } spells the same fields, as a node's material: does.
  if (const ari::Value *m = v.find("material"))
    if (m->is_map()) {
      Look ml = look_of(*m);
      ml.replace = false;
      ml.has_xform = false;
      l.merge(ml);
    }
  return l;
}

// Two override: lists, entry by entry: a throttled view (refresh_hz) draws at once when they
// differ.
bool same_overrides(const std::vector<std::pair<std::string, Look>> &a,
                    const std::vector<std::pair<std::string, Look>> &b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const Look &x = a[i].second, &y = b[i].second;
    if (a[i].first != b[i].first || !(x == y) || x.replace != y.replace ||
        x.has_xform != y.has_xform || !std::equal(x.xform, x.xform + 16, y.xform))
      return false;
  }
  return true;
}

bool same_start(const ari::SceneCamera &a, const ari::SceneCamera &b) {
  return a.mode == b.mode && a.track == b.track && a.has_azimuth == b.has_azimuth &&
         a.azimuth == b.azimuth && a.has_elevation == b.has_elevation &&
         a.elevation == b.elevation && a.zoom == b.zoom && a.has_position == b.has_position &&
         std::equal(a.position, a.position + 3, b.position) && a.has_target == b.has_target &&
         std::equal(a.target, a.target + 3, b.target) && a.has_up == b.has_up &&
         std::equal(a.up, a.up + 3, b.up) && a.fov == b.fov && a.near_clip == b.near_clip &&
         a.far_clip == b.far_clip && a.orthographic == b.orthographic && a.height == b.height;
}

// Frame `cam` on the bounds b as `s` says: a top-down map, or an orbit (then fly or track) that
// starts at s's azimuth / elevation / zoom, set through the camera's own state keys (what a drag
// changes), or at its authored viewpoint (position, target), with its lens (fov, near, far,
// orthographic, height) and up axis.
void frame_camera(CameraController &cam, const double b[6], const ari::SceneCamera &s,
                  SceneGraph &sg, int slice_axis = 2) {
  cam.setClipRange(s.near_clip, s.far_clip); // 0, 0: fitted, as before
  if (s.mode == "slice") {
    cam.setSliceAxis(slice_axis);
    cam.frameSlice(b[0], b[2], b[4], b[1], b[3], b[5]);
    return;
  }
  if (s.mode == "map") {
    const double hw = std::max(0.5 * (b[1] - b[0]), 1e-6);
    const double hh = std::max(0.5 * (b[3] - b[2]), 1e-6);
    cam.frameMap(0.5 * (b[0] + b[1]), 0.5 * (b[2] + b[3]), hh, hw);
    return;
  }
  // The up axis and the lens before the pose, which is taken about that axis.
  if (s.has_up)
    cam.setUpAxis(s.up[0], s.up[1], s.up[2]);
  if (s.fov > 0.0)
    cam.setFieldOfView(s.fov);
  cam.setOrthographic(s.orthographic);
  cam.frameBounds(b[0], b[2], b[4], b[1], b[3], b[5]);
  cam.setMode(CameraController::Mode::Orbit); // from a map, say
  if (s.has_azimuth)
    cam.getState("orbit.azimuth").value(s.azimuth);
  if (s.has_elevation)
    cam.getState("orbit.elevation").value(s.elevation);
  if (s.zoom > 0.0 && s.zoom != 1.0)
    cam.getState("orbit.distance").value(cam.orbitDistance() / s.zoom);
  // An authored viewpoint. Both: exactly that. A target alone: the framed view, moved to look at
  // it from the same angle and distance. A position alone: from there at what the view framed.
  if (s.has_position || s.has_target) {
    double e[3], f[3], u[3];
    cam.getPose(e, f, u);
    double eye[3], target[3];
    for (int i = 0; i < 3; ++i) {
      target[i] = s.has_target ? s.target[i] : f[i];
      eye[i] = s.has_position ? s.position[i] : target[i] + (e[i] - f[i]);
    }
    cam.lookAt(eye, target);
  }
  // Orthographic, `height` tall at the target: the orbit's distance that makes it so (the view's
  // half-height is that distance times tan(fov / 2); 30 degrees is VTK's own field of view).
  if (s.orthographic && s.height > 0.0) {
    const double fov = cam.fieldOfView() > 0.0 ? cam.fieldOfView() : 30.0;
    cam.getState("orbit.distance")
        .value(0.5 * s.height / std::tan(0.5 * fov * 3.14159265358979 / 180.0));
  }
  if (s.mode == "fly") {
    cam.setMode(CameraController::Mode::Fly);
  } else if (s.mode == "track" && !s.track.empty()) {
    cam.setScene(&sg);
    cam.setTrackTarget(s.track);
    cam.setMode(CameraController::Mode::Track);
  }
}

bool valid_bounds(const double b[6]) { return b[0] <= b[1] && b[2] <= b[3] && b[4] <= b[5]; }

// The view's volume_slice nodes on `axis` (drawn down it), by node id.
std::vector<std::pair<std::string, std::shared_ptr<VolumeSliceNode>>>
slices_on(const RealizedScene &rs, int axis) {
  std::vector<std::pair<std::string, std::shared_ptr<VolumeSliceNode>>> out;
  for (const RealizedScene::TaggedNode &t : rs.nodes) {
    auto s = std::dynamic_pointer_cast<VolumeSliceNode>(t.node.lock());
    if (s && static_cast<int>(s->params().axis) == axis)
      out.emplace_back(t.id, s);
  }
  return out;
}

// The on_pick: a pick on `node` runs: its own, else that of its nearest ancestor that has one.
std::string on_pick_of(const RealizedScene &rs, const GraphicsNode *node) {
  std::unordered_map<const GraphicsNode *, const std::string *> handler;
  for (const RealizedScene::TaggedNode &t : rs.nodes)
    if (!t.on_pick.empty())
      if (const std::shared_ptr<GraphicsNode> g = t.node.lock())
        handler.emplace(g.get(), &t.on_pick);
  if (handler.empty())
    return {};
  for (const GraphicsNode *p = node; p; p = p->getParentNode()) {
    const auto it = handler.find(p);
    if (it != handler.end())
      return *it->second;
  }
  return {};
}
#ifdef CVC_ENABLE_IMGUI
// The modifier keys held, as a pick's `mods` field: shift, ctrl, alt, super, comma-separated.
std::string pointer_mods() {
  const ImGuiIO &io = ImGui::GetIO();
  std::string mods;
  for (const auto &[on, name] : {std::pair<bool, const char *>{io.KeyShift, "shift"},
                                 {io.KeyCtrl, "ctrl"},
                                 {io.KeyAlt, "alt"},
                                 {io.KeySuper, "super"}})
    if (on)
      mods += (mods.empty() ? "" : ",") + std::string(name);
  return mods;
}
#endif

// The world ray through display point (x, y) of `ren`: the near plane's point and the direction to
// the far plane's.
bool display_ray(vtkRenderer *ren, double x, double y, double origin[3], double dir[3]) {
  double p[2][3];
  for (int k = 0; k < 2; ++k) {
    ren->SetDisplayPoint(x, y, k);
    ren->DisplayToWorld();
    double w[4];
    ren->GetWorldPoint(w);
    if (!(std::fabs(w[3]) > 1e-300))
      return false;
    for (int c = 0; c < 3; ++c)
      p[k][c] = w[c] / w[3];
  }
  for (int c = 0; c < 3; ++c) {
    origin[c] = p[0][c];
    dir[c] = p[1][c] - p[0][c];
  }
  return true;
}

// Fill `hit`'s voxel from slice `s` along the ray: the point on its plane, the voxel and value.
bool slice_hit(const VolumeSliceNode &s, const double origin[3], const double dir[3],
               SceneViews::PickHit &hit) {
  double w[3], value = 0.0;
  std::int64_t ijk[3];
  bool inside = false;
  if (!s.pickRay(origin, dir, w, ijk, value, inside))
    return false;
  std::copy(w, w + 3, hit.world);
  hit.plane = true;
  hit.voxel = inside;
  for (int c = 0; c < 3; ++c)
    hit.ijk[c] = ijk[c];
  hit.value = value;
  hit.axis = static_cast<int>(s.params().axis);
  return true;
}

// The bounds of the visible 3-D props among `props`; false when none has any.
bool props_bounds(const std::unordered_set<vtkProp *> &props, double out[6]) {
  bool any = false;
  for (vtkProp *p : props) {
    if (!p || !p->GetVisibility())
      continue;
    const double *b = p->GetBounds();
    if (!b || !valid_bounds(b))
      continue;
    for (int i = 0; i < 3; ++i) {
      out[2 * i] = any ? std::min(out[2 * i], b[2 * i]) : b[2 * i];
      out[2 * i + 1] = any ? std::max(out[2 * i + 1], b[2 * i + 1]) : b[2 * i + 1];
    }
    any = true;
  }
  return any;
}

// Adds the world box `bb` to `out`. A box with no extent at all is none (an empty geometry's box
// is the point at its origin), nor is an inverted one; a flat box (a plane) is.
void add_box(const cvc::bounding_box &bb, double out[6], bool &any) {
  const double b[6] = {bb.minx, bb.maxx, bb.miny, bb.maxy, bb.minz, bb.maxz};
  if (!valid_bounds(b) || !(b[1] - b[0] + b[3] - b[2] + b[5] - b[4] > 0.0))
    return;
  for (int i = 0; i < 3; ++i) {
    out[2 * i] = any ? std::min(out[2 * i], b[2 * i]) : b[2 * i];
    out[2 * i + 1] = any ? std::max(out[2 * i + 1], b[2 * i + 1]) : b[2 * i + 1];
  }
  any = true;
}

// What the shown node `n` draws, in world space: its own box and, with `subtree`, its shown
// descendants'. A hidden node is left out with what is under it (an overlay with nothing to draw),
// and a group's own box counts only when it says so (a NullGraphicNode's default box is no
// geometry). So an empty overlay or group does not stretch the box to the origin.
void add_shown(const GraphicsNode &n, bool subtree, double out[6], bool &any) {
  const auto *group = dynamic_cast<const NullGraphicNode *>(&n);
  if (!group || group->getIncludeOwnBounds())
    add_box(n.getWorldBoundingBox(), out, any);
  if (subtree)
    for (const std::shared_ptr<GraphicsNode> &c : n.getGraphicsChildren())
      if (c && c->isVisible())
        add_shown(*c, true, out, any);
}

// The world bounds of the tagged nodes `show` / `hide` let in, with their subtrees (the untagged
// left out): what a view, or the main view, that names tags to show is framed on. A node an entry
// out of the view takes along is left out as the view leaves it out: an entry's own node, and
// with subtree every node under it (a mesh_lab tagged lab takes its skeleton children, tagged lab
// and skeleton, out of show: [skeleton]). Each gives what it draws (add_shown): a plane's flat
// box counts, a hidden child's or an empty group's does not. A node hidden (or under a hidden
// one) is let in but gives no bounds: a view whose nodes wait for their data (a volume_grid's
// planes, before the app's volume is there) frames once they show. False when none has any.
// `matched`, when given, counts the nodes let in, with bounds or not.
bool shown_bounds(const RealizedScene *rs, const TaggedList *extra,
                  const std::vector<std::string> &show, const std::vector<std::string> &hide,
                  double out[6], int *matched = nullptr) {
  const std::array<const TaggedList *, 2> lists = tagged_lists(rs, extra);
  std::vector<std::pair<const GraphicsNode *, bool>> outs; // node, subtree
  for (const TaggedList *list : lists)
    if (list)
      for (const RealizedScene::TaggedNode &t : *list)
        if (!t.tags.empty() && !in_view(t.tags, show, hide))
          if (std::shared_ptr<GraphicsNode> n = t.node.lock())
            outs.emplace_back(n.get(), t.subtree);
  const auto left_out = [&outs](const GraphicsNode *n, bool subtree) {
    for (const auto &[o, osub] : outs) {
      if (o == n) {
        if (osub || !subtree) // its own props out, and the entry's covered no more than those
          return true;
        continue;
      }
      if (osub)
        for (const GraphicsNode *p = n->getParentNode(); p; p = p->getParentNode())
          if (p == o)
            return true;
    }
    return false;
  };
  bool any = false;
  for (const TaggedList *list : lists)
    if (list)
      for (const RealizedScene::TaggedNode &t : *list) {
        if (t.tags.empty() || !in_view(t.tags, show, hide))
          continue;
        std::shared_ptr<GraphicsNode> n = t.node.lock();
        if (!n || left_out(n.get(), t.subtree))
          continue;
        if (matched)
          ++*matched;
        if (n->isVisibleInHierarchy())
          add_shown(*n, t.subtree, out, any);
      }
  return any;
}

// A viewport's `fill:` as the share of the room below it in its window that it takes: true (or 1)
// the whole of it; "N%", or a number between 0 and 1, that share; a share over 100% the whole.
// 0: it does not fill (false, unset, or anything else).
double fill_share(const ari::Value *v) {
  if (!v || !v->is_scalar())
    return 0.0;
  std::string s = v->scalar;
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.pop_back();
  double share = 0.0;
  if (!s.empty() && s.back() == '%') {
    ari::Value n;
    n.scalar = s.substr(0, s.size() - 1);
    share = n.as_double(0.0) / 100.0;
  } else {
    const double d = v->as_double(-1.0);
    share = d > 0.0 && d < 1.0 ? d : (v->as_bool(false) ? 1.0 : 0.0);
  }
  return share > 0.0 ? std::min(share, 1.0) : 0.0;
}

} // namespace

void frame_scene_camera(CameraController &cam, const double b[6], const ari::SceneCamera &s,
                        SceneGraph &sg) {
  frame_camera(cam, b, s, sg);
}

// A named camera: its own vtkCamera, which every viewport bound to it draws from, and the
// controller a drag in any of them moves. The controller reads its aspect from the first viewport
// bound to it (`driver`).
struct SceneViews::Camera {
  std::string scene; // the scene that declares it
  ari::SceneCamera spec;
  vtkSmartPointer<vtkCamera> cam;
  std::unique_ptr<CameraController> ctl;
  vtkRenderer *driver = nullptr;
  bool framed = false;
  bool used = false; // a shown view drew from it this frame
};

SceneViews::SceneViews(SceneRenderer &view, ImGuiBackend &backend,
                       std::function<bool(const std::string &, SceneSlot &)> scenes,
                       CameraController *main)
    : view_(&view), backend_(&backend), scenes_(std::move(scenes)), main_(main) {}

SceneViews::~SceneViews() {
  clear();
  if (!view_->isClosed())
    if (vtkRenderer *r = view_->renderer()) {
      if (main_start_tag_)
        r->RemoveObserver(main_start_tag_);
      if (main_end_tag_)
        r->RemoveObserver(main_end_tag_);
    }
}

void SceneViews::main_view_begin() {
  vtkRenderer *r = view_->renderer();
  if (!r)
    return;
  // Each prop with its place in the renderer's list: main_view_end puts it back there, not at the
  // end. The order the renderer draws in decides how coplanar and translucent props blend, so a
  // prop moved to the end would change the picture once it is drawn again.
  vtkPropCollection *props = r->GetViewProps();
  for (void *q : main_hidden_) {
    vtkProp *p = static_cast<vtkProp *>(q);
    if (const int at = props->IndexOfFirstOccurence(p); at >= 0) {
      p->Register(nullptr); // alive until it is back
      main_removed_.emplace_back(at, p);
    }
  }
  // From the last place to the first, so each place still names its prop when it is taken out.
  std::sort(main_removed_.begin(), main_removed_.end(),
            [](const auto &a, const auto &b) { return a.first > b.first; });
  for (const auto &[at, q] : main_removed_)
    r->RemoveViewProp(static_cast<vtkProp *>(q));
}

void SceneViews::main_view_end() {
  vtkRenderer *r = view_->renderer();
  vtkPropCollection *props = r ? r->GetViewProps() : nullptr;
  // From the first place to the last: each goes back where it was, the ones before it being back.
  for (auto it = main_removed_.rbegin(); it != main_removed_.rend(); ++it) {
    vtkProp *p = static_cast<vtkProp *>(it->second);
    if (props && !props->IsItemPresent(p)) {
      // After the item before its place (-1: first). InsertItem does nothing on an empty list or
      // past the end, so those append.
      const int n = props->GetNumberOfItems();
      if (n > 0 && it->first <= n)
        props->InsertItem(it->first - 1, p);
      else
        props->AddItem(p);
      p->AddConsumer(r); // as vtkViewport::AddViewProp does
    }
    p->UnRegister(nullptr);
  }
  main_removed_.clear();
}

void SceneViews::clear() {
  main_hidden_.clear();
  world_hidden_.clear();
  world_hidden_nodes_ = 0;
  main_framed_ = nullptr;
  if (view_->isClosed()) { // the viewports went with the view's manager
    views_.clear();
    cameras_.clear();
    anchors_on_.clear();
    return;
  }
  ViewportManager &vm = view_->viewportManager();
  for (const std::string &a : anchors_on_)
    if (vm.hasViewport(a))
      vm.viewport(a).setVisible(false);
  anchors_on_.clear();
  for (auto &kv : views_)
    release(*kv.second);
  views_.clear();
  cameras_.clear();
}

void SceneViews::release(View &v) {
  if (view_->isClosed())
    return;
  ViewportManager &vm = view_->viewportManager();
  if (v.own_viewport) { // the scene's own viewport: hidden, and left to its scene
    if (vm.hasViewport(v.vp->name()))
      v.vp->setVisible(false);
    return;
  }
  if (v.shadow_pass) { // its shadow pass's GL objects, while the window is still there
    v.shadow_pass->ReleaseGraphicsResources(vm.renderWindow());
    v.vp->renderer()->SetPass(nullptr);
  }
  if (vm.hasViewport(v.vp->name()))
    vm.removeViewport(v.vp->name());
}

void SceneViews::set_mount_lookup(std::function<std::string(const std::string &)> mount_at) {
  mount_at_ = std::move(mount_at);
}

void SceneViews::drop_scene(const std::string &scene) {
  const auto of = [&scene](const std::string &s) {
    return s == scene || (s.size() > scene.size() && s.compare(0, scene.size(), scene) == 0 &&
                          s[scene.size()] == '/');
  };
  for (auto it = views_.begin(); it != views_.end();) {
    if (!of(it->second->scene)) {
      ++it;
      continue;
    }
    release(*it->second);
    it = views_.erase(it);
  }
  for (auto it = cameras_.begin(); it != cameras_.end();)
    it = of(it->second->scene) ? cameras_.erase(it) : std::next(it);
  drawn_scenes_.erase(scene);
}

SceneViews::Camera *SceneViews::named_camera(const std::string &scene, const std::string &name) {
  const std::string key = scene + "|" + name;
  auto it = cameras_.find(key);
  if (it != cameras_.end())
    return it->second.get();
  SceneSlot slot;
  if (!scenes_ || !scenes_(scene, slot) || !slot.realized || !slot.sg)
    return nullptr;
  for (const ari::SceneCamera &s : slot.realized->cameras) {
    if (s.id != name)
      continue;
    SceneGraph &sg = *slot.sg;
    auto c = std::make_unique<Camera>();
    c->scene = scene;
    c->spec = s;
    c->cam = vtkSmartPointer<vtkCamera>::New();
    c->ctl = std::make_unique<CameraController>(
        sg.appContext(), CameraController::viewerStatePath(sg.getStatePrefix(), name));
    c->ctl->setCamera(c->cam);
    c->ctl->setScene(&sg);
    Camera *raw = c.get();
    cameras_[key] = std::move(c);
    return raw;
  }
  return nullptr;
}

void SceneViews::bind_camera(View &v, const std::string &name) {
  if (name == v.camera)
    return;
  vtkRenderer *r = v.vp->renderer();
  if (!r)
    return;
  vtkCamera *target = nullptr;
  std::string bound = name;
  if (name == "main" && main_) {
    target = view_->renderer() ? view_->renderer()->GetActiveCamera() : nullptr;
  } else if (!name.empty()) {
    if (Camera *c = named_camera(v.scene, name)) {
      target = c->cam;
      if (!c->driver) {
        c->ctl->setRenderer(r);
        c->driver = r;
      }
    }
  }
  if (!target) { // its own camera: "", or a name the scene does not declare
    bound.clear();
    target = v.own;
  }
  if (!v.own)
    v.own = r->GetActiveCamera(); // kept: its own controller still points at it
  if (target && target != r->GetActiveCamera())
    r->SetActiveCamera(target);
  v.camera = bound;
}

bool SceneViews::pick_at(View &v, double wx, double wy, PickHit &hit) const {
  hit = PickHit{};
  vtkRenderer *ren = v.vp ? v.vp->renderer() : nullptr;
  if (!ren)
    return false;
  // The point in its renderer's display coordinates: the view draws into a texture, whose pixels
  // those are (Viewport::windowToRenderer).
  double at[2];
  v.vp->windowToRenderer(wx, wy, at);
  const double x = at[0], y = at[1];
  double origin[3], dir[3];
  const bool ray = display_ray(ren, x, y, origin, dir);
  // A slice view: the plane of the nearest volume_slice node on its axis that it draws, met
  // exactly (no cell tolerance, overlays on top of it ignored).
  if (ray && v.start.mode == "slice" && v.camera.empty()) {
    SceneSlot slot;
    if (scenes_ && scenes_(v.scene, slot) && slot.realized) {
      double best = 0.0;
      for (const auto &s : slices_on(*slot.realized, v.slice_axis)) {
        if (v.hidden.count(s.second->prop()))
          continue;
        PickHit h;
        if (!slice_hit(*s.second, origin, dir, h))
          continue;
        const double t = (h.world[0] - origin[0]) * dir[0] + (h.world[1] - origin[1]) * dir[1] +
                         (h.world[2] - origin[2]) * dir[2];
        if (hit.plane && t >= best)
          continue;
        best = t;
        hit = h;
        hit.node = s.first;
        hit.hit = h.voxel;
        // Past the volume's edge the point is on the plane, not on the node.
        hit.on_pick = hit.hit ? on_pick_of(*slot.realized, s.second.get()) : std::string();
      }
      if (hit.plane)
        return hit.hit;
    }
  }
  // What the scene's nodes draw, each node's own props by prop (with the node), and an override's
  // stand-in by its original's: the pick sees only these, never the chrome (grid, axes, bounds).
  std::unordered_map<vtkProp *, std::pair<std::string, const GraphicsNode *>> node_of;
  SceneSlot slot;
  if (scenes_ && scenes_(v.scene, slot) && slot.realized)
    for (const RealizedScene::TaggedNode &t : slot.realized->nodes) {
      const std::shared_ptr<GraphicsNode> g = t.node.lock();
      std::unordered_set<vtkProp *> own;
      collect(g, own, false);
      for (vtkProp *p : own)
        node_of.emplace(p, std::make_pair(t.id, g.get()));
    }
  for (const auto &t : v.twins) {
    const auto it = node_of.find(t.first);
    if (it == node_of.end())
      continue;
    if (t.second.actor)
      node_of.emplace(t.second.actor.GetPointer(), it->second);
    if (t.second.volume)
      node_of.emplace(t.second.volume.GetPointer(), it->second);
  }
  return pick_props(ren, x, y, node_of, slot.realized, hit);
}

bool SceneViews::pick_props(
    vtkRenderer *ren, double x, double y,
    const std::unordered_map<vtkProp *, std::pair<std::string, const GraphicsNode *>> &node_of,
    const RealizedScene *realized, PickHit &hit) const {
  double origin[3], dir[3];
  const bool ray = display_ray(ren, x, y, origin, dir);
  // A real geometry hit test, as SceneRenderer::pickWorld: a miss over empty space is a miss.
  vtkNew<vtkCellPicker> picker;
  picker->SetTolerance(0.0005);
  picker->PickFromListOn();
  vtkPropCollection *props = ren->GetViewProps();
  vtkCollectionSimpleIterator it;
  props->InitTraversal(it);
  int listed = 0;
  while (vtkProp *p = props->GetNextProp(it))
    if (node_of.count(p)) {
      picker->AddPickList(p);
      ++listed;
    }
  const bool cell = listed > 0 && picker->Pick(x, y, 0.0, ren) && picker->GetCellId() >= 0;
  double cell_world[3] = {0.0, 0.0, 0.0};
  const GraphicsNode *cell_node = nullptr;
  if (cell) {
    picker->GetPickPosition(cell_world);
    if (vtkProp *prop = picker->GetViewProp()) {
      const auto n = node_of.find(prop);
      if (n != node_of.end())
        cell_node = n->second.second;
    }
  }
  // A molecule's spheres, met exactly: impostors have no cells for the picker to meet
  // (MoleculeNode::pickRay). The nearer of that and the cell picker's hit wins.
  const MoleculeNode *molecule = nullptr;
  int atom = -1;
  double atom_world[3] = {0.0, 0.0, 0.0};
  if (ray && realized) {
    double best = cell ? std::sqrt((cell_world[0] - origin[0]) * (cell_world[0] - origin[0]) +
                                   (cell_world[1] - origin[1]) * (cell_world[1] - origin[1]) +
                                   (cell_world[2] - origin[2]) * (cell_world[2] - origin[2]))
                       : std::numeric_limits<double>::infinity();
    for (const RealizedScene::TaggedNode &t : realized->nodes)
      if (auto m = std::dynamic_pointer_cast<MoleculeNode>(t.node.lock())) {
        if (!node_of.count(m->prop())) // not in this view
          continue;
        double w[3], d = 0.0;
        const int a = m->pickRay(origin, dir, w, &d);
        if (a < 0 || d >= best)
          continue;
        best = d;
        molecule = m.get();
        atom = a;
        std::copy(w, w + 3, atom_world);
      }
  }
  if (!cell && !molecule)
    return false;
  hit.hit = true;
  if (molecule) {
    std::copy(atom_world, atom_world + 3, hit.world);
    cell_node = molecule;
  } else {
    std::copy(cell_world, cell_world + 3, hit.world);
  }
  if (cell_node && realized) {
    for (const RealizedScene::TaggedNode &t : realized->nodes)
      if (t.node.lock().get() == cell_node) {
        hit.node = t.id;
        break;
      }
    hit.on_pick = on_pick_of(*realized, cell_node);
  }
  // On a molecule (its spheres, or one of its parts): the atom.
  if (!molecule && cell_node)
    if (const auto *m = dynamic_cast<const MoleculeNode *>(cell_node->getParentNode()))
      if ((atom = m->atomNear(hit.world)) >= 0)
        molecule = m;
  if (molecule)
    hit.fields = molecule->atomFields(atom);
  // On a volume_slice node: the point on its plane exactly, and the voxel there.
  if (ray && !hit.node.empty() && realized)
    for (const RealizedScene::TaggedNode &t : realized->nodes)
      if (t.id == hit.node)
        if (auto s = std::dynamic_pointer_cast<VolumeSliceNode>(t.node.lock())) {
          PickHit h;
          if (slice_hit(*s, origin, dir, h)) {
            std::copy(h.world, h.world + 3, hit.world);
            hit.plane = true;
            hit.voxel = h.voxel;
            std::copy(h.ijk, h.ijk + 3, hit.ijk);
            hit.value = h.value;
            hit.axis = h.axis;
          }
        }
  return true;
}

std::vector<std::pair<std::string, std::string>>
SceneViews::pick_fields(View &v, const char *phase, long &seq, PickHit &hit) const {
  hit = PickHit{};
#ifdef CVC_ENABLE_IMGUI
  const ImGuiIO &io = ImGui::GetIO();
  // The pointer in VTK display coordinates: framebuffer pixels from the lower left.
  const double x = io.MousePos.x * io.DisplayFramebufferScale.x;
  const double y = (io.DisplaySize.y - io.MousePos.y) * io.DisplayFramebufferScale.y;
  pick_at(v, x, y, hit);
  std::vector<std::pair<std::string, std::string>> f = hit_fields(hit, v.scene);
  f.emplace_back("button", std::string(phase) == "hover" ? "0" : "1");
  f.emplace_back("mods", pointer_mods());
  f.emplace_back("phase", phase);
  f.emplace_back("view", v.name);
  f.emplace_back("seq", std::to_string(++seq));
  return f;
#else
  (void)v, (void)phase, (void)seq;
  return {};
#endif
}

std::vector<std::pair<std::string, std::string>>
SceneViews::hit_fields(const PickHit &hit, const std::string &scene) const {
  const auto num = [](double d) {
    char b[64];
    std::snprintf(b, sizeof b, "%.9g", d);
    return std::string(b);
  };
  const bool at = hit.hit || hit.plane; // a slice view reports the plane's point past its edge
  const auto ijk = [&hit](int c) { return hit.voxel ? std::to_string(hit.ijk[c]) : std::string(); };
  const char *axes[] = {"x", "y", "z"};
  // §5.30 the node's own tags:, so a right-click menu's items can show over the nodes they act on.
  std::string tags;
  SceneSlot slot;
  if (!hit.node.empty() && scenes_ && scenes_(scene, slot) && slot.realized)
    for (const RealizedScene::TaggedNode &t : slot.realized->nodes)
      if (t.id == hit.node) {
        for (const std::string &tag : t.tags)
          tags += (tags.empty() ? "" : " ") + tag;
        break;
      }
  std::vector<std::pair<std::string, std::string>> f = {
      {"x", at ? num(hit.world[0]) : ""},
      {"y", at ? num(hit.world[1]) : ""},
      {"z", at ? num(hit.world[2]) : ""},
      {"hit", hit.hit ? "1" : "0"},
      {"node", hit.node},
      {"i", ijk(0)},
      {"j", ijk(1)},
      {"k", ijk(2)},
      {"value", hit.voxel ? num(hit.value) : ""},
      {"axis", hit.plane && hit.axis >= 0 && hit.axis < 3 ? axes[hit.axis] : ""},
      {"tags", tags},
      {"app", app_of(scene)}};
  // What the node says of the point (a molecule's atom), after the usual fields.
  f.insert(f.end(), hit.fields.begin(), hit.fields.end());
  return f;
}

std::string SceneViews::app_of(const std::string &scene) const {
  if (scene.rfind("mount:", 0) != 0)
    return std::string(); // the document's own scene, or one of its scenes:
  const std::string sub = scene.substr(
      6, scene.find('/') == std::string::npos ? std::string::npos : scene.find('/') - 6);
  const std::string &doc = view_->scene().getStatePrefix();
  const std::string sep = cvc::state::SEPARATOR;
  if (doc.empty())
    return sub;
  if (sub.size() > doc.size() + sep.size() && sub.compare(0, doc.size(), doc) == 0 &&
      sub.compare(doc.size(), sep.size(), sep) == 0)
    return sub.substr(doc.size() + sep.size());
  return sub;
}

void SceneViews::set_front(const std::string &scene) { front_ = scene; }

std::string SceneViews::own_viewport(const std::string &scene) const {
  for (const auto &kv : views_)
    if (kv.second->own_viewport && kv.second->scene == scene)
      return kv.second->vp->name();
  return std::string();
}

void SceneViews::place_front() {
  if (front_.empty() || view_->isClosed())
    return;
  View *v = view_for("main", front_, true);
  if (!v)
    return; // its scene is not realized (yet, or any more)
  Viewport &vp = *v->vp;
  if (vp.textured())
    vp.setTextureSize(0, 0); // into the window's frame, under every window
  static const double whole[4] = {0.0, 0.0, 1.0, 1.0};
  bool moved = false;
  for (int i = 0; i < 4; ++i)
    moved = moved || std::fabs(whole[i] - v->region[i]) > 1e-9;
  if (moved) { // setRegion writes the layout to state, so only when it moves
    vp.setRegion(whole[0], whole[1], whole[2], whole[3]);
    std::copy(whole, whole + 4, v->region);
  }
  if (!vp.visible())
    vp.setVisible(true);
  v->fresh = false;
  v->drawn = true;
}

std::vector<std::pair<std::string, std::string>> SceneViews::main_pick_fields() const {
#ifdef CVC_ENABLE_IMGUI
  // An application in front (ARIADNE_SHELL.md 4.4): the main view shows its scene, from its own
  // viewport, so the pick is in that scene, as its scene window's would be.
  if (!front_.empty())
    for (const auto &kv : views_)
      if (kv.second->own_viewport && kv.second->scene == front_) {
        const ImGuiIO &io = ImGui::GetIO();
        PickHit hit;
        pick_at(*kv.second, io.MousePos.x * io.DisplayFramebufferScale.x,
                (io.DisplaySize.y - io.MousePos.y) * io.DisplayFramebufferScale.y, hit);
        std::vector<std::pair<std::string, std::string>> f = hit_fields(hit, front_);
        f.emplace_back("view", "main");
        f.emplace_back("mods", pointer_mods());
        return f;
      }
  vtkRenderer *ren = view_->renderer();
  SceneSlot slot;
  if (!ren || !scenes_ || !scenes_("", slot))
    return {};
  // The main scene's nodes, less what main_view: leaves out of the main view.
  std::unordered_map<vtkProp *, std::pair<std::string, const GraphicsNode *>> node_of;
  if (slot.realized)
    for (const RealizedScene::TaggedNode &t : slot.realized->nodes) {
      const std::shared_ptr<GraphicsNode> g = t.node.lock();
      std::unordered_set<vtkProp *> own;
      collect(g, own, false);
      for (vtkProp *p : own)
        if (std::find(main_hidden_.begin(), main_hidden_.end(), static_cast<void *>(p)) ==
            main_hidden_.end())
          node_of.emplace(p, std::make_pair(t.id, g.get()));
    }
  const ImGuiIO &io = ImGui::GetIO();
  PickHit hit;
  pick_props(ren, io.MousePos.x * io.DisplayFramebufferScale.x,
             (io.DisplaySize.y - io.MousePos.y) * io.DisplayFramebufferScale.y, node_of,
             slot.realized, hit);
  std::vector<std::pair<std::string, std::string>> f = hit_fields(hit, "");
  f.emplace_back("view", "main");
  f.emplace_back("mods", pointer_mods());
  return f;
#else
  return {};
#endif
}

void SceneViews::pick(View &v, const char *phase, ari::CustomEdit &edit) {
  PickHit hit;
  std::vector<std::pair<std::string, std::string>> f = pick_fields(v, phase, v.pick_seq, hit);
  if (f.empty())
    return;
  SceneSlot slot;
  if (!v.pick_key.empty() && scenes_ && scenes_(v.scene, slot) && slot.sg) {
    cvc::app &app = slot.sg->appContext();
    for (const auto &kv : f) // seq last: a watcher on it sees the rest written
      ari::write<std::string>(app, v.pick_key + "." + kv.first, kv.second);
  }
  // The node the press landed on keeps the press: its on_pick: runs on the press's drags and its
  // release too, wherever they land, in the document's scope (the scene's, not this widget's).
  const std::string ph = phase;
  if (ph == "down")
    v.held_on_pick = hit.on_pick;
  if (!v.held_on_pick.empty())
    edit.events.push_back({v.held_on_pick, f, /*document=*/true});
  if (ph == "up")
    v.held_on_pick.clear();
  if (!v.on_pick.empty())
    edit.events.push_back({v.on_pick, std::move(f), /*document=*/false});
}

void SceneViews::pointer(View &v) {
  SceneSlot slot;
  if (v.pointer_key.empty() || !scenes_ || !scenes_(v.scene, slot) || !slot.sg)
    return;
  cvc::app &app = slot.sg->appContext();
  PickHit hit;
  for (const auto &kv : pick_fields(v, "hover", v.pointer_seq, hit)) // seq last, as a pick's
    ari::write<std::string>(app, v.pointer_key + "." + kv.first, kv.second);
}

bool SceneViews::pick(const std::string &view, double x, double y, PickHit &hit) const {
  const auto it = views_.find(view);
  return it != views_.end() && pick_at(*it->second, x, y, hit);
}

CameraController &SceneViews::controller(View &v) {
  if (v.camera == "main" && main_)
    return *main_;
  if (!v.camera.empty()) {
    auto it = cameras_.find(v.scene + "|" + v.camera);
    if (it != cameras_.end())
      return *it->second->ctl;
  }
  return v.vp->camera();
}

// A viewport's keys resolve as its bind: does, in the scope its widget sits in: the document's
// prefix, or a load:ed module's <prefix>.includes.<as> (§6.3), so a module's view writes its picks
// inside its sandbox. A view of a scenes: entry keeps them under that scene's scenes.<id> in that
// scope, as it always has at the document's. The camera does not follow: it is the viewport's own
// (<scene prefix>.viewers.<view>.camera, beside the viewer's other keys), one per view name.
std::string SceneViews::key_scope(const SceneGraph &sg) const {
  const std::string &own = sg.getStatePrefix();
  const std::string &doc = view_->scene().getStatePrefix(); // the document's (AriRuntime's prefix)
  const std::string &scope = backend_->custom_scope();
  if (scope.empty() || scope == doc)
    return own; // not in a mount (or drawn outside the walk): the scene's prefix, as always
  const std::string sep = cvc::state::SEPARATOR;
  if (own.size() > doc.size() + sep.size() && own.compare(0, doc.size(), doc) == 0 &&
      own.compare(doc.size(), sep.size(), sep) == 0)
    return scope + own.substr(doc.size()); // <scope>.scenes.<id>
  return scope;
}

SceneViews::View *SceneViews::view_for(const std::string &name, const std::string &scene,
                                       bool own) {
  ViewportManager &vm = view_->viewportManager();
  // A view of a mounted document's scene is named after the mount, so two documents' views of one
  // name never meet; its camera keeps the name (<sub>.viewers.<name>.camera), as alone. A scene
  // window's view is the scene's own viewport, by its own name.
  const bool mounted = scene.rfind("mount:", 0) == 0;
  SceneSlot slot;
  const bool found =
      scenes_ && scenes_(scene, slot) && !slot.source.empty() && vm.hasViewport(slot.source);
  if (own && !found)
    return nullptr;
  const std::string key = own ? slot.source : mounted ? scene + "|" + name : name;
  auto it = views_.find(key);
  if (it != views_.end()) {
    if (it->second->scene == scene && it->second->own_viewport == own)
      return it->second.get();
    // It shows another scene now: a new view of that one.
    release(*it->second);
    views_.erase(it);
  }
  if (!own && vm.hasViewport(key)) // the host's own viewport of that name: not the widget's
    return nullptr;
  if (!found)
    return nullptr;
  auto v = std::make_unique<View>();
  v->name = name;
  v->scene = scene;
  if (own) {
    v->own_viewport = true;
    v->framed = true; // its scene framed its camera as it realized it
    v->vp = &vm.viewport(slot.source);
    // Where a double-click puts its camera back: where the scene starts it, its cameras: main.
    if (slot.realized)
      for (const ari::SceneCamera &c : slot.realized->cameras)
        if (c.id == "main")
          v->start = c;
    View *raw = v.get();
    views_[key] = std::move(v);
    return raw;
  }
  const double hidden_region[4] = {0.0, 0.0, 0.0, 0.0};
  // Over the main view (layer 1), and over a scene's own viewport (layer 1, a pixel of it drawn
  // under one of its views): layer 2.
  Viewport &vp = vm.addMirrorViewport(key, slot.source, hidden_region, scene.empty() ? 1 : 2, true,
                                      mounted ? name : std::string());
  vp.setVisible(false);
  vp.setInputEnabled(false); // the widget feeds its camera; the manager's router never does
  // Its scene's background, until the widget says otherwise.
  if (vtkRenderer *main = vm.viewport(slot.source).renderer()) {
    double bg[3];
    main->GetBackground(bg);
    vp.setBackground(bg[0], bg[1], bg[2], true);
    if (vtkRenderer *r = vp.renderer()) {
      r->SetGradientBackground(main->GetGradientBackground());
      double bg2[3];
      main->GetBackground2(bg2);
      r->SetBackground2(bg2);
    }
  }
  View *raw = v.get();
  vp.setMirrorFilter([raw](vtkProp *p) { return raw->draw(p); });
  v->vp = &vp;
  views_[key] = std::move(v);
  return raw;
}

void SceneViews::end_walk() {
  walked_ = true;
  place_front(); // the application in front: its own viewport, the whole frame (4.4)
  // The scenes a view drew (a mount's world that holds in the background follows it), and the
  // scenes' own viewports a scene window drew, at the window's size.
  drawn_scenes_.clear();
  std::set<std::string> owned;
  for (auto &kv : views_)
    if (kv.second->drawn) {
      drawn_scenes_.insert(kv.second->scene);
      if (kv.second->own_viewport)
        owned.insert(kv.second->vp->name());
    }
  // A scenes: entry's own viewport bakes its shadow maps when it draws, so while one of its views
  // shows and it casts shadows, it draws one pixel, into a texture of its own that nothing shows
  // (unless its scene window draws it whole this frame).
  std::vector<std::string> anchors;
  ViewportManager &vm = view_->viewportManager();
  for (auto &kv : views_) {
    View &v = *kv.second;
    if (!v.drawn || v.scene.empty() || v.own_viewport)
      continue;
    SceneSlot slot;
    if (!scenes_ || !scenes_(v.scene, slot) || !slot.anchor || !slot.sg ||
        !slot.sg->shadowsEnabled() || !vm.hasViewport(slot.source))
      continue;
    if (std::find(anchors.begin(), anchors.end(), slot.source) != anchors.end() ||
        owned.count(slot.source))
      continue;
    Viewport &a = vm.viewport(slot.source);
    a.setTextureSize(1, 1);
    if (!a.visible()) {
      // Shown again after frames unseen: bake its maps on this frame, whatever its stride, so the
      // views never draw maps from before (the anchor draws first, a layer under them).
      a.setVisible(true);
      slot.sg->invalidateShadowBake();
    }
    anchors.push_back(slot.source);
  }
  for (const std::string &old : anchors_on_)
    if (std::find(anchors.begin(), anchors.end(), old) == anchors.end() && !owned.count(old) &&
        vm.hasViewport(old))
      vm.viewport(old).setVisible(false);
  anchors_on_ = std::move(anchors);
  for (auto &kv : views_) {
    View &v = *kv.second;
    // An own viewport a view of its scene still needs (its shadows) stays, at one pixel.
    if (!v.drawn && v.vp->visible() &&
        !(v.own_viewport &&
          std::find(anchors_on_.begin(), anchors_on_.end(), v.vp->name()) != anchors_on_.end()))
      v.vp->setVisible(false);
    if (!v.drawn && (v.dragging || v.panning)) { // its window went away mid-drag
      if (v.panning)
        controller(v).endPan();
      else
        controller(v).endDrag();
      v.dragging = v.panning = false;
    }
    v.drawn = false;
  }
}

void SceneViews::update(double dt) {
  if (view_->isClosed()) {
    views_.clear();
    cameras_.clear();
    anchors_on_.clear();
    return;
  }
  // No widget walk last frame (the host hid the UI): no widget drew a view, so none shows, and the
  // scenes: entries' viewports, drawn only under a view, stop too.
  const bool walked = walked_;
  walked_ = false;
  if (!walked) {
    drawn_scenes_.clear();
    ViewportManager &vm = view_->viewportManager();
    for (const std::string &a : anchors_on_)
      if (vm.hasViewport(a))
        vm.viewport(a).setVisible(false);
    anchors_on_.clear();
  }
  // main_view: { show, hide }: what the main view leaves out, taken out of the main renderer for
  // the length of its draw (main_view_begin / _end), so the views, which mirror it, keep it.
  // A hidden world's entities (RealizedScene::world_hidden) are left out of the main view the same
  // way, and out of every view of the main scene too (prepare). Gathered again each frame, after
  // the world's nodes for this frame are made, so a vehicle promoted while hidden is never drawn.
  main_hidden_.clear();
  world_hidden_.clear();
  world_hidden_nodes_ = 0;
  SceneSlot mainSlot;
  const bool haveMain = scenes_ && scenes_("", mainSlot) && mainSlot.realized;
  std::unordered_set<vtkProp *> world;
  if (haveMain && mainSlot.realized->world_hidden) {
    std::vector<std::shared_ptr<GraphicsNode>> nodes;
    world_entity_nodes(*mainSlot.realized, nodes);
    world_hidden_nodes_ = nodes.size();
    for (const std::shared_ptr<GraphicsNode> &n : nodes)
      collect(n, world); // with its subtree: wheels, models, overlay meshes
    world_hidden_.assign(world.begin(), world.end());
  }
  // A throttled view (refresh_hz) draws at once when the world is hidden or drawn again.
  const bool hidden_now = haveMain && mainSlot.realized->world_hidden;
  world_hidden_flipped_ = hidden_now != world_hidden_was_;
  world_hidden_was_ = hidden_now;
  const bool mainView = haveMain && mainSlot.realized->has_main_view;
  if (mainView || !world.empty()) {
    std::unordered_set<vtkProp *> out = world;
    if (mainView)
      for (const TaggedList *list : tagged_lists(mainSlot.realized, mainSlot.extra.get()))
        if (list)
          for (const RealizedScene::TaggedNode &t : *list)
            if (!in_view(t.tags, mainSlot.realized->main_show, mainSlot.realized->main_hide))
              collect(t.node.lock(), out, t.subtree);
    main_hidden_.assign(out.begin(), out.end());
    if (!main_start_tag_)
      if (vtkRenderer *r = view_->renderer()) {
        main_start_tag_ =
            r->AddObserver(vtkCommand::StartEvent, this, &SceneViews::main_view_begin);
        main_end_tag_ = r->AddObserver(vtkCommand::EndEvent, this, &SceneViews::main_view_end);
      }
    // The host framed the main camera on the whole scene; once per document, frame it on what the
    // main view draws: the tagged nodes it shows (or all it draws, when it names none to show).
    if (mainView && main_ && main_framed_ != mainSlot.realized) {
      double b[6];
      bool ok = false;
      if (!mainSlot.realized->main_show.empty())
        ok = shown_bounds(mainSlot.realized, mainSlot.extra.get(), mainSlot.realized->main_show,
                          mainSlot.realized->main_hide, b);
      if (!ok)
        if (vtkRenderer *r = view_->renderer()) {
          std::unordered_set<vtkProp *> drawn;
          vtkPropCollection *props = r->GetViewProps();
          vtkCollectionSimpleIterator it;
          props->InitTraversal(it);
          while (vtkProp *p = props->GetNextProp(it))
            if (!out.count(p))
              drawn.insert(p);
          ok = props_bounds(drawn, b);
        }
      if (ok)
        main_->frameBounds(b[0], b[2], b[4], b[1], b[3], b[5]);
      main_framed_ = mainSlot.realized;
    }
  }
  for (auto &kv : views_) {
    View &v = *kv.second;
    if (!walked && v.vp->visible())
      v.vp->setVisible(false);
    prepare(v, dt);
  }
  // The application in front is drawn with or without a walk: it is the main view (4.4).
  if (!walked && !front_.empty()) {
    place_front();
    for (auto &kv : views_)
      if (kv.second->own_viewport && kv.second->scene == front_) {
        drawn_scenes_.insert(front_); // its world runs while it is the main view
        kv.second->drawn = false;     // as end_walk leaves every view
      }
  }

  // The named cameras: each framed on its whole scene the first time a view shows it, then moved
  // once a frame however many views draw from it. Its near / far planes span the whole scene, so
  // no view that draws from it clips what it shows.
  for (auto &kv : cameras_) {
    Camera &c = *kv.second;
    double whole[6];
    const bool bounded = frame_named(c, whole);
    c.ctl->update(dt);
    double clip_near = 0.0, clip_far = 0.0; // near: and far: fix them instead
    if (c.driver && c.driver->GetActiveCamera() == c.cam && bounded &&
        !c.ctl->clipRange(clip_near, clip_far))
      c.driver->ResetCameraClippingRange(whole);
    c.used = false;
  }
}

bool SceneViews::frame_named(Camera &c, double whole[6]) {
  for (int i = 0; i < 6; ++i)
    whole[i] = i % 2 ? -1.0 : 1.0;
  ViewportManager &vm = view_->viewportManager();
  SceneSlot slot;
  if (scenes_ && scenes_(c.scene, slot) && vm.hasViewport(slot.source))
    if (vtkRenderer *src = vm.viewport(slot.source).renderer())
      src->ComputeVisiblePropBounds(whole);
  if (!c.framed && c.used && c.driver && valid_bounds(whole) && slot.sg) {
    frame_camera(*c.ctl, whole, c.spec, *slot.sg);
    c.framed = true;
  }
  return valid_bounds(whole);
}

void SceneViews::prepare(View &v, double dt) {
  SceneSlot slot;
  if (!scenes_ || !scenes_(v.scene, slot) || !slot.sg)
    return;
  SceneGraph &sg = *slot.sg;
  const RealizedScene *rs = slot.realized;
  // What it leaves out: the tagged nodes its show: / hide: rule out, and the chrome.
  v.hidden.clear();
  const std::array<const TaggedList *, 2> tagged = tagged_lists(rs, slot.extra.get());
  if (!v.show.empty() || !v.hide.empty())
    for (const TaggedList *list : tagged)
      if (list)
        for (const RealizedScene::TaggedNode &t : *list)
          if (!in_view(t.tags, v.show, v.hide))
            collect(t.node.lock(), v.hidden, t.subtree);
  // A view of the main scene leaves out its hidden world's entities (update gathered them).
  if (v.scene.empty())
    for (void *q : world_hidden_)
      v.hidden.insert(static_cast<vtkProp *>(q));
  // A slice view leaves out the volume_slice nodes on the other two axes, with their overlays:
  // seen edge-on, each would only draw a line across its own.
  const bool slice_view = v.start.mode == "slice" && v.camera.empty();
  if (rs && slice_view)
    for (const RealizedScene::TaggedNode &t : rs->nodes)
      if (auto s = std::dynamic_pointer_cast<VolumeSliceNode>(t.node.lock()))
        if (static_cast<int>(s->params().axis) != v.slice_axis)
          collect(s, v.hidden);
  // How it restyles the rest: each override: entry's look on the props of the nodes it names (by
  // id or tag, with their subtrees), in order; a transform applies in the named node's frame.
  v.entries.clear();
  long reached = 0; // the nodes its entries reach, one per entry and node ("*" not counted)
  for (const auto &o : v.overrides) {
    Entry e;
    e.look = o.second;
    e.all = o.first == "*";
    if (!e.all)
      for (const TaggedList *list : tagged)
        if (list)
          for (const RealizedScene::TaggedNode &t : *list) {
            if (t.id != o.first && std::find(t.tags.begin(), t.tags.end(), o.first) == t.tags.end())
              continue;
            std::shared_ptr<GraphicsNode> n = t.node.lock();
            if (!n)
              continue;
            ++reached;
            std::array<double, 16> frame;
            identity(frame.data());
            if (o.second.has_xform)
              if (vtkSmartPointer<vtkMatrix4x4> w = n->getWorldTransform())
                std::copy(w->GetData(), w->GetData() + 16, frame.begin());
            std::unordered_set<vtkProp *> props;
            collect(n, props, t.subtree);
            for (vtkProp *p : props)
              e.props.emplace(p, frame); // an outer named node's frame wins over one inside it
          }
    v.entries.push_back(std::move(e));
  }
  // That count, beside its camera (<scene prefix>.viewers.<view>.override_nodes), when it changes:
  // a document sees its override: reach what it names (nodes that arrive late, a relay's vehicles).
  if (!v.overrides.empty() && reached != v.override_nodes) {
    v.override_nodes = reached;
    ari::write<std::string>(sg.appContext(),
                            sg.getStatePrefix() + ".viewers." + v.name + ".override_nodes",
                            std::to_string(reached));
  }
  // Its volumes, which a view from a camera of its own draws as its own eye needs.
  v.own_eye = v.camera != "main";
  v.volumes.clear();
  if (rs)
    for (const RealizedScene::TaggedNode &t : rs->nodes) {
      std::shared_ptr<GraphicsNode> n = t.node.lock();
      VolumeProp vol;
      if (auto *sl = dynamic_cast<VolSliceNode *>(n.get()))
        vol = {VolumeKind::slices, sl};
      else if (auto *rc = dynamic_cast<VolRenNode *>(n.get()))
        vol = {VolumeKind::raycast, rc};
      else if (dynamic_cast<VolumeNode *>(n.get()))
        vol = {VolumeKind::gpu, n.get()};
      else
        continue;
      if (vtkProp *own = n->prop())
        v.volumes[own] = vol;
    }
  // drawstyle, line_width and point_size mean nothing to a volume: an entry that sets one over a
  // volume node is warned about once a view, and the volume draws without them.
  for (std::size_t i = 0; i < v.overrides.size() && i < v.entries.size(); ++i) {
    if (!v.overrides[i].second.mesh_only() || v.warned.count(v.overrides[i].first))
      continue;
    const Entry &e = v.entries[i];
    for (const auto &vol : v.volumes)
      if (e.all || e.props.count(vol.first)) {
        v.warned.insert(v.overrides[i].first);
        sg.appContext().log(1, "ari: viewport '" + v.name + "': override '" + v.overrides[i].first +
                                   "' sets drawstyle, line_width or point_size on a volume, which "
                                   "ignores them");
        break;
      }
  }
  // The twins of props no longer drawn (a node removed, an override dropped) go.
  for (auto it = v.twins.begin(); it != v.twins.end();) {
    if (!it->second.seen)
      it = v.twins.erase(it);
    else
      (it++)->second.seen = false;
  }
  // The scene's shadows: a pass reading the maps its scene's renderer bakes, or a chain of its
  // own that bakes what this view draws, remade when the scene's shadows change.
  const std::pair<const void *, double> key = v.shadow_mode != "off"
                                                  ? sg.shadowReceiverKey()
                                                  : std::pair<const void *, double>(nullptr, 0.0);
  // The scene's own viewport bakes and reads its maps itself (its graph's passes).
  if (!v.own_viewport && (key != v.shadow_key || v.shadow_mode != v.shadow_built)) {
    vtkRenderer *r = v.vp->renderer();
    if (v.shadow_pass)
      v.shadow_pass->ReleaseGraphicsResources(view_->viewportManager().renderWindow());
    v.shadow_pass = !key.first               ? nullptr
                    : v.shadow_mode == "own" ? sg.makeShadowPasses()
                                             : sg.makeShadowReceiverPass();
    r->SetPass(v.shadow_pass);
    v.shadow_key = key;
    v.shadow_built = v.shadow_mode;
  }
  if (!v.chrome) {
    if (std::shared_ptr<GraphicsNode> root = sg.getGraphicsRoot()) {
      collect(root->findChildByName("grid"), v.hidden);
      collect(root->findChildByName("axis"), v.hidden);
      collect(root, v.hidden, false); // the root's own bounding box, not the scene under it
    }
  }
  if (!v.camera.empty()) { // a named camera, moved by update() (or the main one, by its host)
    auto it = cameras_.find(v.scene + "|" + v.camera);
    if (it != cameras_.end() && v.vp->visible())
      it->second->used = true;
    return;
  }
  CameraController &cam = v.vp->camera();
  // Framed once it has drawn something: the bounds of what this view shows (the tagged nodes it
  // names, when it names some to show).
  if (!v.framed && v.vp->visible()) {
    // Its renderer re-syncs as the render reaches it, so a view made in this frame's walk still
    // holds the main view's props as they were primed: what it leaves out, and a volren's picture
    // for the main camera instead of its own. Re-synced now, it holds what it will draw.
    view_->viewportManager().syncMirror(v.vp->name());
    double b[6];
    vtkRenderer *r = v.vp->renderer();
    if (r && r->GetViewProps()->GetNumberOfItems() > 0) {
      // A slice view frames on the slices on its axis that it draws, when there are any.
      bool own = false;
      if (slice_view && rs)
        for (const auto &s : slices_on(*rs, v.slice_axis)) {
          if (v.hidden.count(s.second->prop()))
            continue;
          // A slice is flat (no volume, which bounding_box::isNull calls null): only an
          // inverted or empty box is skipped.
          const cvc::bounding_box bb = s.second->getWorldBoundingBox();
          if (bb.minx > bb.maxx || bb.miny > bb.maxy || bb.minz > bb.maxz ||
              !(bb.maxx - bb.minx + bb.maxy - bb.miny + bb.maxz - bb.minz > 0.0))
            continue;
          const double sb[6] = {bb.minx, bb.maxx, bb.miny, bb.maxy, bb.minz, bb.maxz};
          for (int i = 0; i < 3; ++i) {
            b[2 * i] = own ? std::min(b[2 * i], sb[2 * i]) : sb[2 * i];
            b[2 * i + 1] = own ? std::max(b[2 * i + 1], sb[2 * i + 1]) : sb[2 * i + 1];
          }
          own = true;
        }
      // A view naming tags to show waits while the nodes it lets in have no bounds yet (a
      // mesh_lab's skeleton before its run ends), rather than framing on what else it holds.
      bool wait = false;
      if (!own) {
        int matched = 0;
        if (v.show.empty() || !shown_bounds(rs, slot.extra.get(), v.show, v.hide, b, &matched)) {
          wait = matched > 0;
          if (!wait) {
            r->ComputeVisiblePropBounds(b);
            // A volren node it draws, by its volumes' box (as VolRenNode's view picture gives its
            // bounds): that picture joins the renderer only once its first raycast lands, after
            // the view is framed.
            for (const auto &[prop, vol] : v.volumes) {
              if (vol.kind != VolumeKind::raycast || v.hidden.count(prop) || !prop->GetVisibility())
                continue;
              const cvc::bounding_box bb = vol.node->getWorldBoundingBox();
              if (bb.minx > bb.maxx || bb.miny > bb.maxy || bb.minz > bb.maxz)
                continue;
              const double vb[6] = {bb.minx, bb.maxx, bb.miny, bb.maxy, bb.minz, bb.maxz};
              for (int i = 0; i < 3; ++i) {
                b[2 * i] = std::min(b[2 * i], vb[2 * i]);
                b[2 * i + 1] = std::max(b[2 * i + 1], vb[2 * i + 1]);
              }
            }
          }
        }
      }
      if (!wait && valid_bounds(b)) {
        frame_camera(cam, b, v.start, sg, v.slice_axis);
        v.framed = true;
      }
    }
  }
  cam.update(dt);
}

void SceneViews::register_widget() {
#ifdef CVC_ENABLE_IMGUI
  backend_->register_widget(
      view_->scene().appContext(), "viewport",
      [this](const std::string &current, const ari::Widget &w) -> ari::CustomEdit {
        std::string name = w.props.str("view");
        if (name.empty())
          name = w.id.empty() ? std::string("view") : w.id;
        // Its scene: the document's scene: ("") or one of its scenes: (an id). Inside a mount with
        // a scene (ARIADNE_SHELL.md 4.3) those are the mount's, as when it runs alone;
        // `scene: { mount: <as> }` is the scene of the document mounted as <as> beside it; and a
        // mount's scene window (scene_window, which the loader gives it) is its scene's own view.
        const bool own = w.props.flag("scene_window", false);
        const std::string &scope = backend_->custom_scope();
        std::string scene = w.props.str("scene");
        std::string named = scene; // as the document names it, for the message below
        if (own) {
          scene = "mount:" + scope;
          // In the main view (4.4): its own viewport draws the whole frame, not this window's
          // texture. Its window is hidden then; this keeps one that a document shows anyway empty.
          if (scene == front_) {
            ImGui::TextDisabled("[in the main view]");
            return {};
          }
        } else if (const ari::Value *sv = w.props.find("scene"); sv && sv->is_map()) {
          const std::string as = sv->str("mount");
          named = "mount: " + as;
          scene =
              "mount:" + (as.empty() ? std::string() : ari::resolve_bind(scope, "includes." + as));
        } else if (mount_at_) {
          const std::string m = mount_at_(scope);
          if (!m.empty())
            scene = "mount:" + m + (scene.empty() ? std::string() : "/" + scene);
        }
        View *v = view_for(name, scene, own);
        if (!v) {
          if (own)
            return {}; // its scene is not realized (yet, or any more)
          if (!named.empty())
            ImGui::TextDisabled("[viewport %s: no scene '%s']", name.c_str(), named.c_str());
          else
            ImGui::TextDisabled("[viewport %s: the host has a viewport of that name]",
                                name.c_str());
          return {};
        }
        // What it shows, before this frame's props: a throttled view (refresh_hz) draws at once
        // when that changes, not at its next refresh.
        const std::vector<std::string> show0 = v->show, hide0 = v->hide;
        const bool chrome0 = v->chrome;
        const std::string camera0 = v->camera, shadow0 = v->shadow_mode;
        const std::vector<std::pair<std::string, Look>> overrides0 = v->overrides;
        v->show = tag_list(w.props.find("show"));
        v->hide = tag_list(w.props.find("hide"));
        if (!w.bind.empty()) { // a bound view shows the tags its state key holds
          ari::Value bound;
          bound.scalar = current;
          v->show = tag_list(&bound);
        }
        v->chrome = w.props.flag("chrome", true);
        // input: true (drags turn the camera) | false | pick (the left button picks).
        v->pick = w.props.str("input") == "pick";
        v->input = v->pick || w.props.flag("input", true);
        v->on_pick = w.props.str("on_pick");
        v->pick_key.clear();
        if (v->pick) {
          SceneSlot slot;
          if (scenes_ && scenes_(v->scene, slot) && slot.sg)
            v->pick_key = ari::resolve_bind(key_scope(*slot.sg),
                                            w.props.str("pick", "viewers." + name + ".pick"));
        }
        v->pointer_key.clear();
        if (w.props.has("pointer")) {
          SceneSlot slot;
          if (scenes_ && scenes_(v->scene, slot) && slot.sg)
            v->pointer_key = ari::resolve_bind(key_scope(*slot.sg), w.props.str("pointer"));
        }
        // Its camera: `camera: <id>` draws from a named camera (or `main`); otherwise its own,
        // which `mode:` (orbit | fly | map | track), `track:`, `azimuth:`, `elevation:` and `zoom:`
        // start. `camera: orbit` and the like name a mode, as #1005 spelled it.
        std::string camera = w.props.str("camera");
        ari::SceneCamera start;
        start.mode = w.props.str("mode", "orbit");
        if (camera == "orbit" || camera == "fly" || camera == "map" || camera == "track" ||
            camera == "slice") {
          if (!w.props.has("mode"))
            start.mode = camera;
          camera.clear();
        }
        start.track = w.props.str("track");
        start.has_azimuth = w.props.has("azimuth");
        start.azimuth = w.props.num("azimuth", 0.0);
        start.has_elevation = w.props.has("elevation");
        start.elevation = w.props.num("elevation", 0.0);
        start.zoom = w.props.num("zoom", 1.0);
        ari::read_scene_camera_viewpoint(w.props, start); // position, target, up, fov, ...
        if (!own && !same_start(start, v->start)) {       // a scene window starts as its scene says
          v->start = start;
          v->framed = false;
        }
        // mode: slice's axis: `axis: x | y | z` (or a view's name: xy, xz, zy), or
        // `axis: { bind: <key> }`, whose value is read every frame, so one view follows a switch.
        // A value that names no axis keeps the last.
        if (start.mode == "slice") {
          v->axis_key.clear();
          std::string axis_text;
          if (const ari::Value *a = w.props.find("axis")) {
            if (a->is_map()) {
              SceneSlot slot;
              if (a->has("bind") && scenes_ && scenes_(v->scene, slot) && slot.sg) {
                v->axis_key = ari::resolve_bind(key_scope(*slot.sg), a->str("bind"));
                axis_text = ari::read_or<std::string>(slot.sg->appContext(), v->axis_key, "");
              }
            } else {
              axis_text = a->scalar;
            }
          }
          cvc::slice_axis axis = static_cast<cvc::slice_axis>(v->slice_axis);
          if (cvc::parse_slice_axis(axis_text, axis) && static_cast<int>(axis) != v->slice_axis) {
            v->slice_axis = static_cast<int>(axis);
            v->framed = false; // look down the new axis, framed on its slices
          }
        }
        bind_camera(*v, camera);
        // shadows: true (the scene's maps) | own (a bake of what it draws) | false
        const std::string shadows = w.props.str("shadows", "true");
        v->shadow_mode =
            shadows == "own" ? "own"
            : (shadows == "false" || shadows == "0" || shadows == "off" || shadows == "no")
                ? "off"
                : "shared";
        // override: { <node id | tag | "*">: { drawstyle, opacity, color, line_width,
        // point_size, transfer_function, transform }, ... }, in order.
        v->overrides.clear();
        if (const ari::Value *ov = w.props.find("override"))
          if (ov->is_map()) {
            SceneSlot slot;
            const bool scoped = scenes_ && scenes_(v->scene, slot) && slot.sg;
            for (const auto &e : ov->entries) {
              Look l = look_of(e.second);
              // transfer_function: { bind: <key> }: the model string at that key (a tf_editor's),
              // read every frame. Unset or malformed: the node's own transfer function.
              if (!l.tf_key.empty()) {
                l.has_tf = false;
                if (scoped) {
                  l.tf_key = ari::resolve_bind(key_scope(*slot.sg), l.tf_key);
                  const std::string s =
                      ari::read_or<std::string>(slot.sg->appContext(), l.tf_key, "");
                  auto &cached = v->bound_tf[l.tf_key];
                  cvc::tf::model m;
                  if (!s.empty() && (s == cached.first || cvc::tf::from_string(s, m))) {
                    if (s != cached.first)
                      cached = {s, std::move(m)};
                    l.has_tf = true;
                    l.tf = cached.second;
                  }
                }
              }
              v->overrides.emplace_back(e.first, std::move(l));
            }
          }
        if (const ari::Value *bg = w.props.find("clear_color"))
          if (bg->is_seq() && bg->items.size() >= 3) {
            v->vp->setBackground(bg->items[0].as_double(), bg->items[1].as_double(),
                                 bg->items[2].as_double(), true);
            if (vtkRenderer *vr = v->vp->renderer()) // one colour, not the main view's gradient
              vr->SetGradientBackground(false);
          }
        // refresh_hz: draw its scene at most this many times a second and show its last pixels in
        // between (Viewport::setRefreshHz), for a map or an overview whose picture changes slowly
        // and costs a second draw of the scene every frame. 0 or unset: every frame.
        const double hz = std::max(0.0, w.props.num("refresh_hz", 0.0));
        if (hz != v->vp->refreshHz())
          v->vp->setRefreshHz(hz);
        else if (hz > 0.0 && (v->show != show0 || v->hide != hide0 || v->chrome != chrome0 ||
                              v->camera != camera0 || v->shadow_mode != shadow0 || !v->framed ||
                              world_hidden_flipped_ || !same_overrides(v->overrides, overrides0)))
          v->vp->invalidate();

        // Its rect: `width` (logical px; the room across when unset) by `height` (3/4 of the
        // width when unset). `fill:` makes it the room across by the room left below it in its
        // window (ImGuiBackend::room_below), or by a share of that room, so views stacked in a
        // window share its height (the first `fill: 50%`, the last `fill: true`). A window that
        // fits its content has no room to share: there a filling view is its width by its
        // height, which is the size the window opens at, and from the user's first resize on (the
        // window no longer fits) it follows the window.
        const ImGuiStyle &style = ImGui::GetStyle(); // a logical px at the UI's size (ui_px)
        const float unit = style.FontScaleMain * style.FontScaleDpi;
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        float wpx = static_cast<float>(w.props.num("width", 0.0)) * unit;
        if (!(wpx > 0.0f))
          wpx = std::max(avail.x, 32.0f);
        float hpx = static_cast<float>(w.props.num("height", 0.0)) * unit;
        if (!(hpx > 0.0f))
          hpx = wpx * 0.75f;
        const double share = fill_share(w.props.find("fill"));
        const float below = share > 0.0 ? ImGuiBackend::room_below() : -1.0f;
        if (below >= 0.0f) {
          wpx = std::max(avail.x, 32.0f);
          hpx = std::max(std::floor(below * static_cast<float>(share)), 32.0f);
        }
        const std::string id = "##viewport." + name;
        ImGui::InvisibleButton(id.c_str(), ImVec2(wpx, hpx),
                               ImGuiButtonFlags_MouseButtonLeft |
                                   ImGuiButtonFlags_MouseButtonRight |
                                   ImGuiButtonFlags_MouseButtonMiddle);
        // The whole widget, and the part of it the window shows (it clips and scrolls it).
        const ImRect whole(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        ImRect r = whole;
        r.ClipWithFull(ImGui::GetCurrentWindow()->ClipRect);
        const ImGuiIO &gio = ImGui::GetIO();
        const ImVec2 disp = gio.DisplaySize;
        if (r.GetWidth() < 1.0f || r.GetHeight() < 1.0f || disp.x <= 0.0f || disp.y <= 0.0f)
          return {}; // scrolled out of sight: not drawn this frame
        // It draws into a texture of its own, the widget's size in framebuffer pixels, which the
        // window shows as an image (below), so the window stacks, clips and scrolls the view as it
        // does any of its content (Viewport::setTextureSize).
        const ImVec2 fbs = gio.DisplayFramebufferScale;
        v->vp->setTextureSize(
            std::max(1, static_cast<int>(std::lround(whole.GetWidth() * fbs.x))),
            std::max(1, static_cast<int>(std::lround(whole.GetHeight() * fbs.y))));
        // Where it shows: the whole widget, normalized in VTK's y-up window space (past the
        // window's edges when it is partly out of sight). A pick there lands in its texture.
        const double reg[4] = {whole.Min.x / disp.x, 1.0 - whole.Max.y / disp.y,
                               whole.Max.x / disp.x, 1.0 - whole.Min.y / disp.y};
        bool moved = false;
        for (int i = 0; i < 4; ++i)
          moved = moved || std::fabs(reg[i] - v->region[i]) > 1e-6;
        if (moved) { // setRegion writes the layout to state, so only when it moves
          v->vp->setRegion(reg[0], reg[1], reg[2], reg[3]);
          std::copy(reg, reg + 4, v->region);
        }
        if (!v->vp->visible())
          v->vp->setVisible(true);
        v->drawn = true;
        // Made this frame: what it leaves out, its shadows and its camera's framing now, as the
        // next update() would, so its first frame already shows the view.
        if (v->fresh) {
          v->fresh = false;
          prepare(*v, 0.0);
          auto it = cameras_.find(v->scene + "|" + v->camera);
          if (it != cameras_.end() && !it->second->framed) {
            double bounds[6], clip_near = 0.0, clip_far = 0.0; // near: and far: fix them
            if (frame_named(*it->second, bounds) && it->second->driver &&
                it->second->driver->GetActiveCamera() == it->second->cam) {
              it->second->ctl->update(0.0);
              if (!it->second->ctl->clipRange(clip_near, clip_far))
                it->second->driver->ResetCameraClippingRange(bounds);
            }
          }
        }

        // The view, as an image of its texture (GL's rows run bottom-up), then its caption in the
        // corner, and an outline while the pointer is over it or drags it.
        ImDrawList *dl = ImGui::GetWindowDrawList();
        if (const unsigned int tex = v->vp->texture())
          dl->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)), whole.Min,
                       whole.Max, ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f));
        const std::string caption = w.props.str("caption");
        if (!caption.empty()) {
          const ImVec2 pad(4.0f * unit, 2.0f * unit);
          const ImVec2 at(r.Min.x + pad.x, r.Min.y + pad.y);
          const ImVec2 ts = ImGui::CalcTextSize(caption.c_str());
          dl->AddRectFilled(ImVec2(at.x - pad.x * 0.5f, at.y - pad.y * 0.5f),
                            ImVec2(at.x + ts.x + pad.x * 0.5f, at.y + ts.y + pad.y * 0.5f),
                            IM_COL32(0, 0, 0, 150), 3.0f * unit);
          dl->AddText(at, IM_COL32(235, 235, 235, 255), caption.c_str());
        }
        if (v->input && (ImGui::IsItemHovered() || ImGui::IsItemActive()))
          dl->AddRect(r.Min, r.Max, ImGui::GetColorU32(ImGuiCol_NavHighlight), 0.0f, 0,
                      ImGui::IsItemActive() ? 2.0f * unit : 1.0f * unit);

        // Its camera: a drag orbits (the middle or right button pans), the wheel zooms. With input:
        // pick, the left button picks instead.
        ari::CustomEdit edit;
        if (v->input) {
          cvc::gl::keepTouchDrag(); // a finger's drag here turns the camera, not the window
          CameraController &cam = controller(*v);
          const ImGuiIO &io = ImGui::GetIO();
          if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f) {
            // At the pointer, in its renderer's display coordinates (its texture's pixels): a slice
            // view zooms about it.
            double at[2];
            v->vp->windowToRenderer(
                io.MousePos.x * io.DisplayFramebufferScale.x,
                (io.DisplaySize.y - io.MousePos.y) * io.DisplayFramebufferScale.y, at);
            cam.mouseWheelAt(io.MouseWheel, static_cast<int>(std::lround(at[0])),
                             static_cast<int>(std::lround(at[1])));
          }
          if (!v->pick && ImGui::IsItemHovered() &&
              ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            v->framed = false; // back to where it started (a named camera, for all its views)
            auto it = cameras_.find(v->camera);
            if (it != cameras_.end())
              it->second->framed = false;
          }
          const bool moved_ptr = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
          if (ImGui::IsItemActivated()) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && v->pick) {
              v->picking = true;
              pick(*v, "down", edit);
            } else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
              cam.beginDrag();
              v->dragging = true;
            } else {
              cam.beginPan();
              v->panning = true;
            }
          } else if (v->picking && ImGui::IsItemActive() && moved_ptr) {
            pick(*v, "drag", edit);
          }
          if (ImGui::IsItemActive() && moved_ptr && (v->dragging || v->panning))
            cam.mouseLook(static_cast<int>(std::lround(io.MouseDelta.x)),
                          -static_cast<int>(std::lround(io.MouseDelta.y))); // VTK's y is up
          if (ImGui::IsItemDeactivated()) {
            if (v->picking)
              pick(*v, "up", edit);
            else if (v->panning)
              cam.endPan();
            else if (v->dragging)
              cam.endDrag();
            v->dragging = v->panning = v->picking = false;
          }
          // A throttled view answers input at once: its camera moves, or a pick changes what the
          // host shows, so it draws now and for a few frames after, not at its rate.
          constexpr int kSettleFrames = 3;
          if (ImGui::IsItemActive() || ImGui::IsItemDeactivated() ||
              (ImGui::IsItemHovered() &&
               (io.MouseWheel != 0.0f || ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))))
            v->settle = kSettleFrames;
        }
        // pointer: the pointer over the view with no button down, once per frame it moves.
        if (!v->pointer_key.empty() && ImGui::IsItemHovered() && !ImGui::IsAnyMouseDown()) {
          const ImGuiIO &io = ImGui::GetIO();
          if (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f || v->pointer_seq == 0)
            pointer(*v);
        }
        if (v->settle > 0) {
          --v->settle;
          v->vp->invalidate();
        }
        // §5.30 a right-click menu over it gets the pick at the pointer, taken as it opens.
        if (w.context_menu)
          edit.context_pick = [this, v] {
            const ImGuiIO &io = ImGui::GetIO();
            PickHit hit;
            pick_at(*v, io.MousePos.x * io.DisplayFramebufferScale.x,
                    (io.DisplaySize.y - io.MousePos.y) * io.DisplayFramebufferScale.y, hit);
            std::vector<std::pair<std::string, std::string>> f = hit_fields(hit, v->scene);
            f.emplace_back("view", v->name);
            f.emplace_back("mods", pointer_mods());
            return f;
          };
        return edit;
      });
#endif
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
