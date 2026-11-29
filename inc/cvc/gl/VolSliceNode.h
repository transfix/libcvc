// VolSliceNode — drop-in scene node for the cvc::volslice view-aligned slice
// renderer, the port of VolumeRover2's classic slice-compositing volume view.
//
// The third volume-rendering path in cvcGL, beside VolumeNode (VTK's own GPU
// raycaster) and VolRenNode (the cvc::volren software raycaster).  One node
// renders ONE volume — like VolumeNode, and unlike VolRenNode's embedded
// multi-volume raycaster — and the scene graph composes several nodes.
//
// How it draws: every frame whose camera, node transform, or settings changed,
// tick() runs cvc::volslice::compute_slices() (the legacy plane sweep) with
// the live camera's local->clip matrix and rewrites this node's polydata with
// the back-to-front slice fans.  The volume is a normalized R8 3D texture, the
// transfer function a 256x1 RGBA LUT texture, and a fragment-shader
// replacement samples volume-then-LUT per pixel — exactly the legacy ARB
// fragment program's dependent lookup, in GLSL.  Slice texcoords are not
// uploaded at all: they are an affine map of local position, computed in the
// vertex shader from vertexMC (two uniforms), which sidesteps VTK's
// texture-conditional tcoord plumbing.
//
// ORDER-DEPENDENT BLENDING — the scene-wide effect to know about:
// slice compositing is sequential by construction (each slice multiplies what
// is behind it by 1-alpha), but VTK 9's default translucent pass is
// order-INDEPENDENT (vtkRenderer::UseOIT, weighted accumulation with
// rgb=(ONE,ONE)): under it the slice stack averages into an X-ray look
// instead of compositing (measured, not theory).  addToRenderer() therefore
// switches its vtkRenderer to sequential translucency (UseOITOff), which VTK
// renders with the legacy renderer's exact blend state
// (SRC_ALPHA/ONE_MINUS_SRC_ALPHA, depth-write off; verified by GL-state
// probe).  Other translucent actors in the scene then depth-sort as props,
// pre-VTK9 style.  The toggle is NOT restored on removeFromRenderer — other
// slice nodes may share the renderer.  A node drawn with the volumes
// (GeometryNode::setDrawWithVolumes, set before it joins the scene) leaves
// the renderer alone: the volume layer blends in prop order already.
//
// Settings are state-tree-bound: the node owns a cvc::volslice::state_settings
// at "<node state path>.volslice" (quality / max_planes / near_plane /
// interpolation / opacity_correction / window / transfer_function.*, the
// shared VolumeNode/volren TF encoding).  There are no node-private keys.
//
// WHY THIS DERIVES FROM GeometryNode AND NOT FROM VolumeNode: the same
// reasoning as VolRenNode (see VolRenNode.h) — VolumeNode is a thin wrapper
// around vtkSmartVolumeMapper, useless to a renderer that produces its own
// primitives, while GeometryNode owns exactly the machinery needed here:
// m_polyData for the per-frame slice fans, addFragment/VertexShaderReplacement
// for the sampling shader, setShaderTexture/setShaderUniform* for the 3D
// volume and LUT textures.  The same KNOWN WART applies: GeometryNode's mesh
// API (setGeometry, updateVertices, ...) is exposed but NOT part of this
// node's contract — calling it corrupts the slice geometry.
//
// Usage (once per frame, before SceneRenderer::render()):
//     auto node = sg.getGraphicsRoot()->addGraphicsChild<cvc::gl::VolSliceNode>("vol");
//     node->setVolume(density_volume);
//     ... in the render loop: node->tick();
#ifndef CVC_GL_VOLSLICENODE_H
#define CVC_GL_VOLSLICENODE_H

#include <array>
#include <cstdint>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/VolumeLook.h>
#include <cvc/volslice/settings.h>
#include <cvc/volslice/slicer.h>
#include <cvc/volslice/state_settings.h>
#include <cvc/volume/volume.h>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>
#include <vtkWeakPointer.h>

class vtkTextureObject;
class vtkPolyDataMapper;
class vtkRenderer;

namespace cvc {
namespace gl {

class VolSliceNode : public GeometryNode {
public:
  VolSliceNode(cvc::app &ctx, const std::string &statePath, const std::string &name);
  ~VolSliceNode() override;

  // The volume is a shallow copy (copy-on-write; the texture upload pins the
  // buffer for its duration).  Replaces any previous volume.
  void setVolume(const cvc::volume &vol);
  bool hasVolume() const;

  // Settings round-trip through the state tree (the source of truth).
  cvc::volslice::render_settings config() const;
  void setConfig(const cvc::volslice::render_settings &s);

  // Recompute slices / re-upload textures if anything changed since the last
  // call.  Call once per frame before rendering (the VolRenNode contract).
  // Returns true if the on-screen geometry changed.
  bool tick();

  // Slice planes drawn by the last tick() — the legacy
  // getNumberOfPlanesRendered(), the number the demos' HUDs show.
  std::size_t planesRendered() const { return m_planesRendered; }

  // DISTANCE SLICING, instead of the legacy even sweep over the box: planes
  // facing the camera at distances from its eye that grow by a fixed fraction
  // (cvc::volslice::compute_slices_at), each at least `growth` further than
  // the last, from `start` (local units) out to the box's farthest corner,
  // at most `max_planes` of them (the growth widens to fit). For a volume
  // far wider than what must be resolved near the camera, such as a cloud
  // deck kilometres across: the slices are close where the detail is and
  // few far off. Each plane stands for the slab behind it, up to the next
  // one out, and is cut to the box grown by `slab_pad` times that slab's
  // depth, for a sample shader that marches the slab (setSampleShader): a
  // plane just outside the box can own a slab that crosses it. The default
  // sample shader takes one sample per plane, uncorrected for the spacing.
  // nullopt (the default) is the even sweep. The quality / max_planes
  // settings do not apply while it is on.
  struct distance_slicing {
    double start = 1.0;
    double growth = 0.06;
    int max_planes = 64;
    double slab_pad = 0.0;
  };
  void setDistanceSlicing(const std::optional<distance_slicing> &d);
  // The growth the last tick() sliced with: the slab behind a plane at
  // distance s is s * sliceGrowth() deep. 0 for the even sweep.
  double sliceGrowth() const { return m_sliceGrowth; }

  // THE SAMPLE SHADER: GLSL (ES 3.0 for WebGL2) that replaces the per-fragment
  // volume-then-LUT lookup. `declarations` go after the node's own; `body`
  // runs in their place and must write gl_FragData[0]. In scope:
  // volsliceVolumeTex (the volume, normalized bytes, sampler3D),
  // volsliceTfTex, volsliceAlphaExp, volsliceSTP (the fragment's texcoord
  // over the box), volsliceMC (its position, local space), volsliceEye (the
  // eye, local space), volsliceView (the unit view direction, local space)
  // and volsliceGrowth (sliceGrowth(): 0 for the even sweep). For a
  // volume whose look is more than a colour per density: lighting, cut-outs,
  // a march across each slab. Empty strings restore the default. A view
  // prop (viewProp) has its own volsliceEye, volsliceView, volsliceGrowth and
  // volsliceAlphaExp, its camera's and its slices', so a shader lit by the eye
  // is lit right in every view.
  void setSampleShader(const std::string &declarations, const std::string &body);

  // The volume texture's wrap on each axis: clamp (the default) or repeat,
  // for a periodic volume a sample shader reads past [0, 1].
  void setVolumeWrap(bool repeatS, bool repeatT, bool repeatR);

  // Draw slice vertices past the far clipping plane on it: their depth only,
  // where they land on screen is unchanged. For slices that reach past the
  // scene's bounds, which the camera's clipping range is fitted to (a node
  // kept out of them with setUseBounds(false)).
  void setClampToFarPlane(bool on);

  cvc::bounding_box getBoundingBox() const override;
  void addToRenderer(vtkRenderer *renderer) override;

  // MULTI-NODE scenes: with UseOIT off, VTK renders translucent props in ADD
  // order, not depth order (measured -- the "traditional depth sorting" the
  // UseOIT docs mention does not reorder props), so a slice volume added
  // earlier is painted over by one added later even when it is nearer.  This
  // reorders the given nodes' actors inside `renderer`'s prop list so they
  // draw back to front for the CURRENT camera.  Call it each frame (cheap:
  // it re-adds actors only when the order actually changed) before
  // rendering a scene with more than one slice node.
  static void depthSortSliceProps(vtkRenderer *renderer, const std::vector<VolSliceNode *> &nodes);

  // This node as a renderer with a camera of its own draws it (a view of the scene: Ariadne's
  // `viewport` widget): an actor of its own holding slices swept for `view`'s active camera, over
  // this node's shaders, textures and property. tick() uploads the textures it samples, so call
  // tick() first each frame. The slices are swept again when that camera, the node's place, its
  // settings or its volume change. It turns `view`'s order-independent translucency off, as
  // addToRenderer does for the node's own renderer. The actor lives as long as this node, or until
  // releaseViewProp. Null before the node has a volume. Owner thread.
  //
  // The actor's uniforms that depend on the camera or on its slices are its
  // own (volsliceEye, volsliceView, volsliceGrowth, volsliceAlphaExp), set on
  // each of its draws. `look` restyles the volume in that view only
  // (VolumeLook.h): the actor samples a transfer-function texture of its own,
  // built from the node's transfer function with the look applied (the view's
  // own transfer function over the volume's range, then one colour, then the
  // opacity scaled) over the node's window, and rebuilt when the look, the
  // settings or the volume change. It shares the volume texture, the large
  // one. Null or empty: the node's own transfer function.
  vtkActor *viewProp(vtkRenderer *view, const VolumeLook *look = nullptr);
  void releaseViewProp(vtkRenderer *view);

private:
  void rebuildSliceGeometry(const cvc::volslice::mat4 &localToClip,
                            const cvc::volslice::render_settings &s);
  bool uploadVolumeTexture(const cvc::volslice::render_settings &s);
  bool uploadTransferFunction(const cvc::volslice::render_settings &s);
  // The normalization window actually in effect: explicit window if set,
  // else the volume's data range (see settings.h).
  std::pair<double, double> effectiveWindow(const cvc::volslice::render_settings &s) const;

  std::unique_ptr<cvc::volslice::state_settings> m_stateSettings;
  std::uint64_t m_settingsVersion = 0; // bumped by the state apply callback
  mutable std::mutex m_volumeMutex;
  std::optional<cvc::volume> m_volume;
  std::uint64_t m_volumeVersion = 0;

  vtkSmartPointer<vtkTextureObject> m_volumeTexture;
  vtkSmartPointer<vtkTextureObject> m_tfTexture;

  // Change detection for tick(): what the on-screen geometry was built from.
  std::array<double, 16> m_appliedMatrix{};
  std::uint64_t m_appliedSettings = std::uint64_t(-1);
  std::uint64_t m_appliedVolume = std::uint64_t(-1);
  std::uint64_t m_uploadedVolume = std::uint64_t(-1);
  std::uint64_t m_uploadedTf = std::uint64_t(-1);
  double m_uploadedWindowLo = 0.0, m_uploadedWindowHi = 0.0;
  int m_uploadedFilter = -1;

  std::size_t m_planesRendered = 0;
  std::optional<distance_slicing> m_distance;
  double m_sliceGrowth = 0.0;
  bool m_wrap[3] = {false, false, false};
  std::uint64_t m_wrapVersion = 0, m_uploadedWrap = std::uint64_t(-1);
  // The slices for `localToClip`, with the camera's eye and view direction in local space and the
  // growth they used.
  cvc::volslice::slice_geometry sliceFor(vtkRenderer *renderer,
                                         const cvc::volslice::mat4 &localToClip,
                                         const cvc::volslice::render_settings &s,
                                         const cvc::volslice::box3d &box, double eye[3],
                                         double view[3], double &growth) const;

  // `renderer`'s camera eye and unit view direction in this node's local space; false (both left
  // as they are) without a camera or with its eye on its focal point.
  bool localEyeAndView(vtkRenderer *renderer, double eye[3], double view[3]) const;
  // The opacity correction's exponent for slices `geo` of `box` (see volslice/types.h): 1 unless
  // s.opacity_correction.
  static float alphaExponent(const cvc::volslice::render_settings &s,
                             const cvc::volslice::slice_geometry &geo,
                             const cvc::volslice::box3d &box);
  // 256 RGBA8 entries of `tf` over [lo, hi]: entry i <-> density byte i (the legacy coldentbl).
  static std::array<unsigned char, 256 * 4> bakeLut(const cvc::volren::transfer_function &tf,
                                                    double lo, double hi);

  // viewProp: one actor per view, with the slices last swept for it, its own uniforms and, when
  // restyled, its own transfer-function texture. Held by pointer: the actor's shader callback
  // keeps its address.
  struct ViewSlices;
  std::vector<std::unique_ptr<ViewSlices>> m_views;
  cvc::volslice::mat4 localToClip(vtkRenderer *renderer) const;
  static void onViewShader(vtkObject *caller, unsigned long event, void *clientData,
                           void *callData);
};

} // namespace gl
} // namespace cvc

#endif // CVC_GL_VOLSLICENODE_H
