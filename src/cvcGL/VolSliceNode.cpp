// VolSliceNode -- the cvcGL node for cvc::volslice (see the header for the
// architecture and the OIT note).
#include <algorithm>
#include <cmath>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/VolSliceNode.h>
#include <cvc/volslice/slicer.h>
#include <vtkActor.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkMapper.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLActor.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPropCollection.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkShaderProgram.h>
#include <vtkTextureObject.h>
#include <vtkWeakPointer.h>

namespace cvc {
namespace gl {

namespace {

// Vertex-stage declarations: the slice texcoord is an affine map of the
// LOCAL-space vertex, so it is computed here from vertexMC instead of being
// uploaded as a tcoord array (see the header).
const char *kVertexUniformsDec = "//VTK::CustomUniforms::Dec\n"
                                 "uniform vec3 volsliceTexScale;\n"
                                 "uniform vec3 volsliceTexOffset;\n"
                                 "uniform float volsliceFarClamp;\n"
                                 "out vec3 volsliceSTP;\n"
                                 "out vec3 volsliceMC;\n";

// The anchor is re-emitted first: GeometryNode registers replacements with
// replaceFirst=true, so dropping it would delete VTK's own position code --
// the wasm low-memory mapper populates anchors the desktop path leaves empty
// (see docs/VOLREN_API.md's shader-replacement note). VTK's code fills the
// anchor, gl_Position included, before the lines after it run, so the far
// clamp (setClampToFarPlane) moves the depth VTK computed.
const char *kVertexPositionImpl =
    "//VTK::PositionVC::Impl\n"
    "  volsliceSTP = vertexMC.xyz * volsliceTexScale + volsliceTexOffset;\n"
    "  volsliceMC = vertexMC.xyz;\n"
    "  if (volsliceFarClamp > 0.0 && gl_Position.w > 0.0)\n"
    "    gl_Position.z = min(gl_Position.z, 0.999 * gl_Position.w);\n";

// `highp` on the samplers is for GLES3/WebGL2, where sampler3D has NO default
// precision (unqualified fails to compile) and sampler2D defaults to lowp --
// whose 8-bit fraction cannot address the LUT's 1/512-texel centers.  Desktop
// GLSL accepts the qualifiers as no-ops, so the native build cannot catch
// either mistake (the VOLREN_API.md wasm-shader lesson again).
const char *kFragmentUniformsDec = "//VTK::CustomUniforms::Dec\n"
                                   "uniform highp sampler3D volsliceVolumeTex;\n"
                                   "uniform highp sampler2D volsliceTfTex;\n"
                                   "uniform float volsliceAlphaExp;\n"
                                   "uniform vec3 volsliceEye;\n"
                                   "uniform vec3 volsliceView;\n"
                                   "uniform float volsliceGrowth;\n"
                                   "in vec3 volsliceSTP;\n"
                                   "in vec3 volsliceMC;\n";

// The legacy ARB fragment program in GLSL: sample the normalized density,
// look it up in the 256-entry LUT (texel-center indexing so density 0 and 1
// hit entries 0 and 255 exactly), optionally correct the slice alpha for the
// actual inter-plane spacing, and OVERWRITE the fragment color -- the node
// draws unlit white underneath, so nothing of VTK's shading survives.
const char *kFragmentSampleImpl =
    "//VTK::TCoord::Impl\n"
    "  float vsDensity = texture(volsliceVolumeTex, volsliceSTP).r;\n"
    "  vec4 vsColor = texture(volsliceTfTex,\n"
    "                         vec2((vsDensity * 255.0 + 0.5) / 256.0, 0.5));\n"
    "  vsColor.a = 1.0 - pow(1.0 - vsColor.a, volsliceAlphaExp);\n"
    "  gl_FragData[0] = vsColor;\n";

cvc::volslice::mat4 to_mat4(vtkMatrix4x4 *m) {
  cvc::volslice::mat4 out;
  if (m)
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
        out.m[r * 4 + c] = m->GetElement(r, c);
  return out;
}

} // namespace

// A view's slices (VolSliceNode::viewProp): a plain actor, but for the transfer-function texture of
// its own that its draw activates (onViewShader), which lets go of its texture unit once the draw
// is done, as the node's own actor's textures do (GeometryNode::bindShaderTextures).
class VolSliceViewActor : public vtkOpenGLActor {
public:
  static VolSliceViewActor *New();
  vtkTypeMacro(VolSliceViewActor, vtkOpenGLActor);
  void Render(vtkRenderer *ren, vtkMapper *mapper) override {
    vtkOpenGLActor::Render(ren, mapper);
    for (auto &t : Bound)
      if (t)
        t->Deactivate();
    Bound.clear();
  }
  std::vector<vtkWeakPointer<vtkTextureObject>> Bound; // activated for the draw under way

protected:
  VolSliceViewActor() = default;
  ~VolSliceViewActor() override = default;

private:
  VolSliceViewActor(const VolSliceViewActor &) = delete;
  void operator=(const VolSliceViewActor &) = delete;
};
vtkStandardNewMacro(VolSliceViewActor);

struct VolSliceNode::ViewSlices {
  vtkWeakPointer<vtkRenderer> view;
  vtkSmartPointer<VolSliceViewActor> actor;
  vtkSmartPointer<vtkPolyData> poly;
  vtkSmartPointer<vtkPolyDataMapper> mapper;
  vtkSmartPointer<vtkCallbackCommand> shader_cb;
  std::array<double, 16> applied{};
  std::uint64_t settings = std::uint64_t(-1), volume = std::uint64_t(-1);
  // Its uniforms, its camera's and its slices' (onViewShader).
  float eye[3] = {0.f, 0.f, 0.f}, dir[3] = {0.f, 0.f, -1.f};
  float growth = 0.f, alpha_exp = 1.f;
  // Its own transfer-function texture while it is restyled, and what it was built from.
  vtkSmartPointer<vtkTextureObject> tf;
  VolumeLook look;
  std::uint64_t tf_settings = std::uint64_t(-1), tf_volume = std::uint64_t(-1);

  ~ViewSlices() {
    // A renderer may still hold the actor until its mirror re-syncs: its draws must not reach
    // this record through the callback once it is gone.
    if (mapper && shader_cb)
      mapper->RemoveObserver(shader_cb);
    if (actor)
      actor->VisibilityOff();
  }
};

VolSliceNode::VolSliceNode(cvc::app &ctx, const std::string &statePath, const std::string &name)
    : GeometryNode(ctx, statePath, name) {
  m_stateSettings = std::make_unique<cvc::volslice::state_settings>(
      ctx, stateName("volslice"), [this](const cvc::volslice::render_settings &) {
        ++m_settingsVersion;
        if (SceneGraph *sg = getSceneGraph())
          sg->requestRender();
      });

  // Unlit: the fragment replacement overwrites the color, and white
  // ambient-only underneath keeps every earlier shader stage harmless
  // (the VolRenNode quad trick).
  setUseSingleColor(true);
  setColor(1.0, 1.0, 1.0);
  setAmbient(1.0);
  setDiffuse(0.0);
  setSpecular(0.0);

  addVertexShaderReplacement("//VTK::CustomUniforms::Dec", kVertexUniformsDec);
  addVertexShaderReplacement("//VTK::PositionVC::Impl", kVertexPositionImpl);
  addFragmentShaderReplacement("//VTK::CustomUniforms::Dec", kFragmentUniformsDec);
  addFragmentShaderReplacement("//VTK::TCoord::Impl", kFragmentSampleImpl);
  setShaderUniform3f("volsliceTexScale", 1.f, 1.f, 1.f);
  setShaderUniform3f("volsliceTexOffset", 0.f, 0.f, 0.f);
  setShaderUniformf("volsliceAlphaExp", 1.f);
  setShaderUniformf("volsliceFarClamp", 0.f);
  setShaderUniform3f("volsliceEye", 0.f, 0.f, 0.f);
  setShaderUniform3f("volsliceView", 0.f, 0.f, -1.f);
  setShaderUniformf("volsliceGrowth", 0.f);

  // The slice stack must blend sequentially; an "opaque" classification would
  // give it depth writes and no blending at all.  There is no vtkTexture on
  // the actor and opacity is 1.0, so VTK needs telling explicitly.
  if (auto *actor = vtkActor::SafeDownCast(getProp())) {
    actor->ForceTranslucentOn();
    // The vertex shader computes the volume texcoord from vertexMC, which is
    // only the TRUE model coordinate while the mapper's AUTO shift-scale is
    // off: with it on (it engages for boxes big enough or far enough from
    // the origin -- a volume at z in [0,100] triggered it, the unit ball in
    // the tests did not), the VBO holds re-centered coordinates and the
    // compensation lives in MCDCMatrix, so the texcoord map reads garbage
    // and the whole stack samples one corner of the volume.  Found as "the
    // demo bunny is invisible but the test ball renders" -- density 0 at the
    // sampled corner made every slice fully transparent.
    if (auto *pdm = vtkPolyDataMapper::SafeDownCast(actor->GetMapper()))
      pdm->SetVBOShiftScaleMethod(vtkPolyDataMapper::ShiftScaleMethodType::DISABLE_SHIFT_SCALE);
  }
}

VolSliceNode::~VolSliceNode() = default;

void VolSliceNode::setVolume(const cvc::volume &vol) {
  {
    std::lock_guard<std::mutex> lock(m_volumeMutex);
    m_volume = vol; // shallow copy (copy-on-write buffers)
    ++m_volumeVersion;
  }
  ownBoundsChanged(); // the box is the volume's
  if (SceneGraph *sg = getSceneGraph())
    sg->requestRender();
}

bool VolSliceNode::hasVolume() const {
  std::lock_guard<std::mutex> lock(m_volumeMutex);
  return m_volume.has_value();
}

cvc::volslice::render_settings VolSliceNode::config() const { return m_stateSettings->get(); }

void VolSliceNode::setConfig(const cvc::volslice::render_settings &s) {
  m_stateSettings->set(s);
  ++m_settingsVersion;
  if (SceneGraph *sg = getSceneGraph())
    sg->requestRender();
}

cvc::bounding_box VolSliceNode::getBoundingBox() const {
  std::lock_guard<std::mutex> lock(m_volumeMutex);
  if (m_volume)
    return m_volume->boundingBox();
  return cvc::bounding_box(0, 0, 0, 0, 0, 0);
}

void VolSliceNode::setDistanceSlicing(const std::optional<distance_slicing> &d) {
  runOnMainThread([this, d]() {
    m_distance = d;
    ++m_settingsVersion; // the slices are cut again on the next tick
    if (SceneGraph *sg = getSceneGraph())
      sg->requestRender();
  });
}

void VolSliceNode::setSampleShader(const std::string &declarations, const std::string &body) {
  if (declarations.empty() && body.empty()) {
    addFragmentShaderReplacement("//VTK::CustomUniforms::Dec", kFragmentUniformsDec);
    addFragmentShaderReplacement("//VTK::TCoord::Impl", kFragmentSampleImpl);
    return;
  }
  addFragmentShaderReplacement("//VTK::CustomUniforms::Dec",
                               std::string(kFragmentUniformsDec) + declarations + "\n");
  addFragmentShaderReplacement("//VTK::TCoord::Impl", "//VTK::TCoord::Impl\n" + body + "\n");
}

void VolSliceNode::setVolumeWrap(bool repeatS, bool repeatT, bool repeatR) {
  runOnMainThread([this, repeatS, repeatT, repeatR]() {
    m_wrap[0] = repeatS;
    m_wrap[1] = repeatT;
    m_wrap[2] = repeatR;
    ++m_wrapVersion;
    if (SceneGraph *sg = getSceneGraph())
      sg->requestRender();
  });
}

void VolSliceNode::setClampToFarPlane(bool on) {
  setShaderUniformf("volsliceFarClamp", on ? 1.f : 0.f);
}

void VolSliceNode::addToRenderer(vtkRenderer *renderer) {
  GeometryNode::addToRenderer(renderer);
  // In the volume layer the slices blend in prop order whatever the renderer's
  // translucency mode, so the renderer is left as it is (see the header).
  if (renderer && renderer->GetUseOIT() && !drawsWithVolumes()) {
    // See the header: OIT would average the slice stack instead of
    // compositing it.  Deliberately NOT restored on removal -- other slice
    // nodes may share this renderer.
    renderer->UseOITOff();
    app().log(3, "VolSliceNode: switched renderer to sequential translucency "
                 "(UseOITOff) -- slice compositing is order-dependent");
  }
}

std::pair<double, double>
VolSliceNode::effectiveWindow(const cvc::volslice::render_settings &s) const {
  // Caller holds m_volumeMutex.
  double lo = s.window_min, hi = s.window_max;
  if (!(hi > lo)) { // unset (0,0) or degenerate: fall back to the data range
    lo = m_volume->min();
    hi = m_volume->max();
  }
  if (!(hi > lo))
    hi = lo + 1.0; // constant volume: any non-empty window works
  return {lo, hi};
}

bool VolSliceNode::uploadVolumeTexture(const cvc::volslice::render_settings &s) {
  if (!m_renderer || !m_renderer->GetRenderWindow())
    return false;
  auto *oglWin = vtkOpenGLRenderWindow::SafeDownCast(m_renderer->GetRenderWindow());
  if (!oglWin || !oglWin->GetInitialized())
    return false;

  std::lock_guard<std::mutex> lock(m_volumeMutex);
  if (!m_volume)
    return false;
  const auto [lo, hi] = effectiveWindow(s);
  const bool dataDirty =
      m_uploadedVolume != m_volumeVersion || m_uploadedWindowLo != lo || m_uploadedWindowHi != hi;
  const bool filterDirty = m_uploadedFilter != int(s.filter);
  const bool wrapDirty = m_uploadedWrap != m_wrapVersion;
  if (!dataDirty && !filterDirty && !wrapDirty)
    return true;

  if (!m_volumeTexture) {
    m_volumeTexture = vtkSmartPointer<vtkTextureObject>::New();
    m_volumeTexture->SetContext(oglWin);
  }

  if (dataDirty) {
    // The legacy UChar coercion: normalize [lo,hi] into a byte texture.  R8 is
    // filterable everywhere (an R32F upload would silently lose LINEAR
    // filtering on WebGL2 without OES_texture_float_linear).
    const auto w = unsigned(m_volume->XDim()), h = unsigned(m_volume->YDim()),
               d = unsigned(m_volume->ZDim());
    std::vector<unsigned char> bytes(std::size_t(w) * h * d);
    const double scale = 255.0 / (hi - lo);
    std::size_t idx = 0;
    for (unsigned k = 0; k < d; ++k)
      for (unsigned j = 0; j < h; ++j)
        for (unsigned i = 0; i < w; ++i) {
          double v = ((*m_volume)(i, j, k) - lo) * scale;
          bytes[idx++] = static_cast<unsigned char>(v < 0.0 ? 0.0 : (v > 255.0 ? 255.0 : v));
        }
    m_volumeTexture->Create3DFromRaw(w, h, d, 1, VTK_UNSIGNED_CHAR, bytes.data());
    m_uploadedVolume = m_volumeVersion;
    m_uploadedWindowLo = lo;
    m_uploadedWindowHi = hi;
  }

  auto wrap = [](bool repeat) {
    return repeat ? vtkTextureObject::Repeat : vtkTextureObject::ClampToEdge;
  };
  m_volumeTexture->SetWrapS(wrap(m_wrap[0]));
  m_volumeTexture->SetWrapT(wrap(m_wrap[1]));
  m_volumeTexture->SetWrapR(wrap(m_wrap[2]));
  m_uploadedWrap = m_wrapVersion;
  const bool linear = s.filter == cvc::volslice::interpolation::linear;
  m_volumeTexture->SetMinificationFilter(linear ? vtkTextureObject::Linear
                                                : vtkTextureObject::Nearest);
  m_volumeTexture->SetMagnificationFilter(linear ? vtkTextureObject::Linear
                                                 : vtkTextureObject::Nearest);
  m_uploadedFilter = int(s.filter);
  setShaderTexture("volsliceVolumeTex", m_volumeTexture);
  return true;
}

bool VolSliceNode::uploadTransferFunction(const cvc::volslice::render_settings &s) {
  if (!m_renderer || !m_renderer->GetRenderWindow())
    return false;
  auto *oglWin = vtkOpenGLRenderWindow::SafeDownCast(m_renderer->GetRenderWindow());
  if (!oglWin || !oglWin->GetInitialized())
    return false;

  double lo, hi;
  {
    std::lock_guard<std::mutex> lock(m_volumeMutex);
    if (!m_volume)
      return false;
    std::tie(lo, hi) = effectiveWindow(s);
  }
  if (m_uploadedTf == m_settingsVersion && m_uploadedWindowLo == lo && m_uploadedWindowHi == hi &&
      m_tfTexture)
    return true;

  // 256 RGBA8 entries over the normalization window, so LUT index i
  // corresponds exactly to density byte i (the legacy coldentbl layout).
  std::array<unsigned char, 256 * 4> lut = bakeLut(s.tf, lo, hi);

  if (!m_tfTexture) {
    m_tfTexture = vtkSmartPointer<vtkTextureObject>::New();
    m_tfTexture->SetContext(oglWin);
  }
  m_tfTexture->Create2DFromRaw(256, 1, 4, VTK_UNSIGNED_CHAR, lut.data());
  m_tfTexture->SetWrapS(vtkTextureObject::ClampToEdge);
  m_tfTexture->SetWrapT(vtkTextureObject::ClampToEdge);
  m_tfTexture->SetMinificationFilter(vtkTextureObject::Linear);
  m_tfTexture->SetMagnificationFilter(vtkTextureObject::Linear);
  m_uploadedTf = m_settingsVersion;
  setShaderTexture("volsliceTfTex", m_tfTexture);
  return true;
}

cvc::volslice::slice_geometry VolSliceNode::sliceFor(vtkRenderer *renderer,
                                                     const cvc::volslice::mat4 &localToClip,
                                                     const cvc::volslice::render_settings &s,
                                                     const cvc::volslice::box3d &box, double eye[3],
                                                     double view[3], double &growth) const {
  growth = 0.0;
  // The camera's eye and view direction in the node's local space: the sample shader's
  // volsliceEye / volsliceView with either sweep, and what distance slicing measures from.
  const bool posed = localEyeAndView(renderer, eye, view);
  if (!m_distance || !renderer || !renderer->GetActiveCamera())
    return cvc::volslice::compute_slices(localToClip, box, s.slices);
  cvc::volslice::slice_geometry out;
  if (!posed)
    return out;
  // From `start` out to the box's farthest corner along the view, each plane a fixed fraction
  // further than the last; far to near, the draw order.
  const distance_slicing &d = *m_distance;
  double far = 0.0;
  for (int c = 0; c < 8; ++c) {
    const double x = (c & 1) ? box.max.x : box.min.x, y = (c & 2) ? box.max.y : box.min.y,
                 z = (c & 4) ? box.max.z : box.min.z;
    far = std::max(far, (x - eye[0]) * view[0] + (y - eye[1]) * view[1] + (z - eye[2]) * view[2]);
  }
  const double s0 = std::max(d.start, 1e-9);
  if (far <= s0)
    return out;
  growth =
      std::max({d.growth, 1e-3, std::exp(std::log(far / s0) / std::max(1, d.max_planes)) - 1.0});
  std::vector<double> dist;
  for (double at = s0; at < far; at *= 1.0 + growth)
    dist.push_back(at);
  std::reverse(dist.begin(), dist.end());
  // Each plane cut to the box grown by its slab's reach (slab_pad), one at a time.
  for (double at : dist) {
    const double pad = d.slab_pad * growth * at;
    cvc::volslice::box3d g = box;
    g.min = {box.min.x - pad, box.min.y - pad, box.min.z - pad};
    g.max = {box.max.x + pad, box.max.y + pad, box.max.z + pad};
    const cvc::volslice::slice_geometry one =
        cvc::volslice::compute_slices_at({eye[0], eye[1], eye[2]}, {view[0], view[1], view[2]}, g,
                                         std::vector<double>{at}, s.slices);
    const auto base = static_cast<std::uint32_t>(out.vertices());
    out.positions.insert(out.positions.end(), one.positions.begin(), one.positions.end());
    out.texcoords.insert(out.texcoords.end(), one.texcoords.begin(), one.texcoords.end());
    for (std::size_t k = 0; k < one.planes(); ++k) {
      out.fan_offset.push_back(base + one.fan_offset[k]);
      out.fan_count.push_back(one.fan_count[k]);
    }
  }
  return out;
}

void VolSliceNode::rebuildSliceGeometry(const cvc::volslice::mat4 &localToClip,
                                        const cvc::volslice::render_settings &s) {
  cvc::volslice::box3d box;
  {
    std::lock_guard<std::mutex> lock(m_volumeMutex);
    const cvc::bounding_box bb = m_volume->boundingBox();
    box.min = {bb.minx, bb.miny, bb.minz};
    box.max = {bb.maxx, bb.maxy, bb.maxz};
  }

  double eye[3] = {0.0, 0.0, 0.0}, view[3] = {0.0, 0.0, -1.0}, growth = 0.0;
  const cvc::volslice::slice_geometry geo =
      sliceFor(m_renderer, localToClip, s, box, eye, view, growth);
  m_planesRendered = geo.planes();
  m_sliceGrowth = growth;
  setShaderUniform3f("volsliceEye", float(eye[0]), float(eye[1]), float(eye[2]));
  setShaderUniform3f("volsliceView", float(view[0]), float(view[1]), float(view[2]));
  setShaderUniformf("volsliceGrowth", float(growth));

  // Rebuild the mesh: fan-triangulated slices, appended in sweep (= draw)
  // order -- GL rasterizes cells in order, which IS the back-to-front
  // compositing.  Topology changes with every camera move (fan counts vary as
  // planes cross corners), so this goes through setGeometry() rather than the
  // fixed-topology updateVertices() path.
  cvc::geometry mesh;
  mesh.points().reserve(geo.vertices());
  for (std::size_t v = 0; v < geo.vertices(); ++v) {
    cvc::geometry::point_t pt;
    pt[0] = geo.positions[v * 3 + 0];
    pt[1] = geo.positions[v * 3 + 1];
    pt[2] = geo.positions[v * 3 + 2];
    mesh.points().push_back(pt);
  }
  for (std::size_t p = 0; p < geo.planes(); ++p) {
    const auto off = geo.fan_offset[p], cnt = geo.fan_count[p];
    for (std::uint32_t v = 1; v + 1 < cnt; ++v) {
      cvc::geometry::tri_t t;
      t[0] = off;
      t[1] = off + v;
      t[2] = off + v + 1;
      mesh.tris().push_back(t);
    }
  }
  setGeometry(mesh);

  // Texcoord map: stp = p * scale + offset over the volume box.
  const double dx = box.max.x - box.min.x, dy = box.max.y - box.min.y, dz = box.max.z - box.min.z;
  const double sx = dx > 0 ? 1.0 / dx : 1.0, sy = dy > 0 ? 1.0 / dy : 1.0,
               sz = dz > 0 ? 1.0 / dz : 1.0;
  setShaderUniform3f("volsliceTexScale", float(sx), float(sy), float(sz));
  setShaderUniform3f("volsliceTexOffset", float(-box.min.x * sx), float(-box.min.y * sy),
                     float(-box.min.z * sz));

  setShaderUniformf("volsliceAlphaExp", alphaExponent(s, geo, box));
}

float VolSliceNode::alphaExponent(const cvc::volslice::render_settings &s,
                                  const cvc::volslice::slice_geometry &geo,
                                  const cvc::volslice::box3d &box) {
  // Opacity correction (see volslice/types.h): exponent = actual spacing over
  // the spacing at DEFAULT quality for this box, so TF alpha is authored at
  // default quality and other qualities change sharpness, not density.
  float alphaExp = 1.f;
  if (s.opacity_correction && geo.plane_spacing > 0.0) {
    const double dx = box.max.x - box.min.x, dy = box.max.y - box.min.y, dz = box.max.z - box.min.z;
    cvc::volslice::slice_params ref; // defaults
    const double longest = std::fmax(dx, std::fmax(dy, dz));
    if (longest > 0.0) {
      const double minr = std::fmin(dx, std::fmin(dy, dz)) / longest;
      const double refN = 2.0 * (10.0 + ref.max_planes * ref.quality * ref.quality * ref.quality);
      const double refSpacing = minr / refN * longest;
      if (refSpacing > 0.0)
        alphaExp = float(geo.plane_spacing / refSpacing);
    }
  }
  return alphaExp;
}

bool VolSliceNode::localEyeAndView(vtkRenderer *renderer, double eye[3], double view[3]) const {
  vtkCamera *cam = renderer ? renderer->GetActiveCamera() : nullptr;
  if (!cam)
    return false;
  double cp[4] = {0.0, 0.0, 0.0, 1.0}, fp[4] = {0.0, 0.0, 0.0, 1.0};
  cam->GetPosition(cp);
  cam->GetFocalPoint(fp);
  // (getWorldTransform() hands back a copy: held here, not as a raw pointer to a temporary that
  // is gone by the next line)
  if (const vtkSmartPointer<vtkMatrix4x4> w = getWorldTransform()) {
    vtkNew<vtkMatrix4x4> inv;
    vtkMatrix4x4::Invert(w, inv);
    inv->MultiplyPoint(cp, cp);
    inv->MultiplyPoint(fp, fp);
  }
  const double f[3] = {fp[0] - cp[0], fp[1] - cp[1], fp[2] - cp[2]};
  const double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
  if (!(fl > 0.0))
    return false;
  for (int k = 0; k < 3; ++k) {
    eye[k] = cp[k];
    view[k] = f[k] / fl;
  }
  return true;
}

std::array<unsigned char, 256 * 4> VolSliceNode::bakeLut(const cvc::volren::transfer_function &tf,
                                                         double lo, double hi) {
  std::array<unsigned char, 256 * 4> lut{};
  for (int i = 0; i < 256; ++i) {
    const double v = lo + (hi - lo) * (double(i) / 255.0);
    const cvc::volslice::rgba_f c = tf.sample(v);
    lut[i * 4 + 0] = static_cast<unsigned char>(std::fmin(1.f, std::fmax(0.f, c.r)) * 255.f + 0.5f);
    lut[i * 4 + 1] = static_cast<unsigned char>(std::fmin(1.f, std::fmax(0.f, c.g)) * 255.f + 0.5f);
    lut[i * 4 + 2] = static_cast<unsigned char>(std::fmin(1.f, std::fmax(0.f, c.b)) * 255.f + 0.5f);
    lut[i * 4 + 3] = static_cast<unsigned char>(std::fmin(1.f, std::fmax(0.f, c.a)) * 255.f + 0.5f);
  }
  return lut;
}

void VolSliceNode::onViewShader(vtkObject *, unsigned long, void *clientData, void *callData) {
  auto *v = static_cast<ViewSlices *>(clientData);
  auto *program = static_cast<vtkShaderProgram *>(callData);
  if (!v || !program)
    return;
  // After the node's own inputs (observeShaderInputs): the uniforms that are the view's.
  if (program->IsUniformUsed("volsliceEye"))
    program->SetUniform3f("volsliceEye", v->eye);
  if (program->IsUniformUsed("volsliceView"))
    program->SetUniform3f("volsliceView", v->dir);
  if (program->IsUniformUsed("volsliceGrowth"))
    program->SetUniformf("volsliceGrowth", v->growth);
  if (program->IsUniformUsed("volsliceAlphaExp"))
    program->SetUniformf("volsliceAlphaExp", v->alpha_exp);
  if (v->tf && v->tf->GetContext() && program->IsUniformUsed("volsliceTfTex")) {
    const bool wasActive = v->tf->GetTextureUnit() >= 0;
    v->tf->Activate();
    const int unit = v->tf->GetTextureUnit();
    if (unit >= 0) {
      program->SetUniformi("volsliceTfTex", unit);
      if (!wasActive && v->actor)
        v->actor->Bound.emplace_back(v->tf);
    }
  }
}

void VolSliceNode::depthSortSliceProps(vtkRenderer *renderer,
                                       const std::vector<VolSliceNode *> &nodes) {
  if (!renderer || nodes.size() < 2)
    return;
  vtkCamera *cam = renderer->GetActiveCamera();
  if (!cam)
    return;
  double pos[3], dop[3];
  cam->GetPosition(pos);
  cam->GetDirectionOfProjection(dop);

  // View depth of each node's transformed box center.
  struct entry {
    double depth;
    VolSliceNode *node;
  };
  std::vector<entry> order;
  order.reserve(nodes.size());
  for (VolSliceNode *n : nodes) {
    if (!n)
      continue;
    const cvc::bounding_box bb = n->getBoundingBox();
    double c[4] = {(bb.minx + bb.maxx) * 0.5, (bb.miny + bb.maxy) * 0.5, (bb.minz + bb.maxz) * 0.5,
                   1.0};
    if (const vtkSmartPointer<vtkMatrix4x4> w = n->getWorldTransform()) // a copy: held
      w->MultiplyPoint(c, c);
    const double d = (c[0] - pos[0]) * dop[0] + (c[1] - pos[1]) * dop[1] + (c[2] - pos[2]) * dop[2];
    order.push_back({d, n});
  }
  // Back to front: FARTHEST first in the prop list.
  std::stable_sort(order.begin(), order.end(),
                   [](const entry &a, const entry &b) { return a.depth > b.depth; });

  // Only touch the renderer when the relative order actually changed --
  // Remove+Add is how VTK exposes reordering, and it dirties the renderer.
  bool sorted = true;
  int lastIndex = -1;
  vtkPropCollection *props = renderer->GetViewProps();
  for (const entry &e : order) {
    vtkProp *p = e.node->getProp();
    const int idx = props->IsItemPresent(p); // 1-based; 0 = absent
    if (idx == 0 || idx <= lastIndex) {
      sorted = false;
      break;
    }
    lastIndex = idx;
  }
  if (sorted)
    return;
  for (const entry &e : order) {
    vtkProp *p = e.node->getProp();
    if (renderer->GetViewProps()->IsItemPresent(p)) {
      p->Register(renderer); // keep alive across the Remove/Add hop
      renderer->RemoveViewProp(p);
      renderer->AddViewProp(p);
      p->UnRegister(renderer);
    }
  }
}

// local -> clip for `renderer`'s active camera, with clip z flipped for the slicer (see tick()).
cvc::volslice::mat4 VolSliceNode::localToClip(vtkRenderer *renderer) const {
  vtkCamera *cam = renderer->GetActiveCamera();
  const double aspect = renderer->GetTiledAspectRatio();
  cvc::volslice::mat4 worldToClip =
      to_mat4(cam->GetCompositeProjectionTransformMatrix(aspect, -1, 1));
  worldToClip.m[8] = -worldToClip.m[8];
  worldToClip.m[9] = -worldToClip.m[9];
  worldToClip.m[10] = -worldToClip.m[10];
  worldToClip.m[11] = -worldToClip.m[11];
  return worldToClip * to_mat4(getWorldTransform());
}

vtkActor *VolSliceNode::viewProp(vtkRenderer *view, const VolumeLook *look) {
  if (!view || !view->GetActiveCamera() || !hasVolume())
    return nullptr;
  m_views.erase(std::remove_if(m_views.begin(), m_views.end(),
                               [](const std::unique_ptr<ViewSlices> &v) { return !v->view; }),
                m_views.end());
  ViewSlices *vs = nullptr;
  for (const std::unique_ptr<ViewSlices> &v : m_views)
    if (v->view.GetPointer() == view)
      vs = v.get();
  if (!vs) {
    auto v = std::make_unique<ViewSlices>();
    v->view = view;
    v->poly = vtkSmartPointer<vtkPolyData>::New();
    v->mapper = vtkSmartPointer<vtkPolyDataMapper>::New();
    v->mapper->SetInputData(v->poly);
    v->mapper->ScalarVisibilityOff();
    // The vertex shader reads the true model coordinate (see the constructor).
    v->mapper->SetVBOShiftScaleMethod(vtkPolyDataMapper::ShiftScaleMethodType::DISABLE_SHIFT_SCALE);
    v->actor = vtkSmartPointer<VolSliceViewActor>::New();
    v->actor->SetMapper(v->mapper);
    v->actor->SetShaderProperty(actor()->GetShaderProperty()); // the sampling shader
    v->actor->SetProperty(actor()->GetProperty());             // unlit white, as the node's
    v->actor->ForceTranslucentOn();
    v->actor->SetPickable(false);
    observeShaderInputs(v->mapper); // the volume and LUT textures, the uniforms
    // Then the view's own: a lower priority runs after the node's inputs.
    v->shader_cb = vtkSmartPointer<vtkCallbackCommand>::New();
    v->shader_cb->SetClientData(v.get());
    v->shader_cb->SetCallback(&VolSliceNode::onViewShader);
    v->mapper->AddObserver(vtkCommand::UpdateShaderEvent, v->shader_cb, -1.0f);
    m_views.push_back(std::move(v));
    vs = m_views.back().get();
  }
  if (view->GetUseOIT())
    view->UseOITOff(); // sequential blending, as addToRenderer (see the header)
  // A texture a draw of its slices activated that no draw of its own actor let go (a stand-in drew
  // them: a view's transform: override) is let go before the next.
  for (auto &t : vs->actor->Bound)
    if (t)
      t->Deactivate();
  vs->actor->Bound.clear();
  // The slices are in the node's own frame, as its own actor's are: place it as that one is.
  vtkActor *own = actor();
  vs->actor->SetPosition(own->GetPosition());
  vs->actor->SetOrientation(own->GetOrientation());
  vs->actor->SetScale(own->GetScale());
  vs->actor->SetOrigin(own->GetOrigin());
  vs->actor->SetUserMatrix(own->GetUserMatrix());
  vs->actor->SetUserTransform(own->GetUserTransform());
  vs->actor->SetVisibility(actor()->GetVisibility());

  // Its look: a transfer-function texture of its own while it is restyled, rebuilt when the look,
  // the settings or the volume change.
  if (!look || look->empty()) {
    vs->tf = nullptr;
    vs->look = VolumeLook{};
  } else if (!vs->tf || vs->look != *look || vs->tf_settings != m_settingsVersion ||
             vs->tf_volume != m_volumeVersion) {
    auto *win = vtkOpenGLRenderWindow::SafeDownCast(view->GetRenderWindow());
    if (win && win->GetInitialized()) {
      const cvc::volslice::render_settings s = m_stateSettings->get();
      double lo = 0.0, hi = 1.0, rlo = 0.0, rhi = 1.0;
      {
        std::lock_guard<std::mutex> lock(m_volumeMutex);
        std::tie(lo, hi) = effectiveWindow(s);
        rlo = m_volume->min();
        rhi = m_volume->max();
      }
      std::vector<double> coupled;
      for (const cvc::volren::transfer_point &p : s.tf.points())
        coupled.insert(coupled.end(),
                       {p.value, double(p.r), double(p.g), double(p.b), double(p.a)});
      look->apply_coupled(coupled, rlo, rhi);
      cvc::volren::transfer_function tf;
      for (std::size_t i = 0; i + 4 < coupled.size(); i += 5)
        tf.add({coupled[i], float(coupled[i + 1]), float(coupled[i + 2]), float(coupled[i + 3]),
                float(coupled[i + 4])});
      std::array<unsigned char, 256 * 4> lut = bakeLut(tf, lo, hi);
      if (!vs->tf) {
        vs->tf = vtkSmartPointer<vtkTextureObject>::New();
        vs->tf->SetContext(win);
      }
      vs->tf->Create2DFromRaw(256, 1, 4, VTK_UNSIGNED_CHAR, lut.data());
      vs->tf->SetWrapS(vtkTextureObject::ClampToEdge);
      vs->tf->SetWrapT(vtkTextureObject::ClampToEdge);
      vs->tf->SetMinificationFilter(vtkTextureObject::Linear);
      vs->tf->SetMagnificationFilter(vtkTextureObject::Linear);
      vs->look = *look;
      vs->tf_settings = m_settingsVersion;
      vs->tf_volume = m_volumeVersion;
    }
  }

  const cvc::volslice::mat4 l2c = localToClip(view);
  if (l2c.m == vs->applied && vs->settings == m_settingsVersion && vs->volume == m_volumeVersion)
    return vs->actor;
  const cvc::volslice::render_settings s = m_stateSettings->get();
  cvc::volslice::box3d box;
  {
    std::lock_guard<std::mutex> lock(m_volumeMutex);
    const cvc::bounding_box bb = m_volume->boundingBox();
    box.min = {bb.minx, bb.miny, bb.minz};
    box.max = {bb.maxx, bb.maxy, bb.maxz};
  }
  double eye[3] = {0.0, 0.0, 0.0}, dir[3] = {0.0, 0.0, -1.0}, growth = 0.0;
  const cvc::volslice::slice_geometry geo = sliceFor(view, l2c, s, box, eye, dir, growth);
  vtkNew<vtkPoints> pts;
  pts->SetDataTypeToFloat();
  pts->SetNumberOfPoints(static_cast<vtkIdType>(geo.vertices()));
  for (std::size_t v = 0; v < geo.vertices(); ++v)
    pts->SetPoint(static_cast<vtkIdType>(v), geo.positions[v * 3 + 0], geo.positions[v * 3 + 1],
                  geo.positions[v * 3 + 2]);
  vtkNew<vtkCellArray> tris; // fans, back to front: the draw order is the compositing
  for (std::size_t p = 0; p < geo.planes(); ++p) {
    const auto off = geo.fan_offset[p], cnt = geo.fan_count[p];
    for (std::uint32_t v = 1; v + 1 < cnt; ++v) {
      const vtkIdType t[3] = {static_cast<vtkIdType>(off), static_cast<vtkIdType>(off + v),
                              static_cast<vtkIdType>(off + v + 1)};
      tris->InsertNextCell(3, t);
    }
  }
  vs->poly->SetPoints(pts);
  vs->poly->SetPolys(tris);
  vs->poly->Modified();
  // Its uniforms: its camera's eye and view direction, its slices' growth and opacity correction.
  for (int k = 0; k < 3; ++k) {
    vs->eye[k] = static_cast<float>(eye[k]);
    vs->dir[k] = static_cast<float>(dir[k]);
  }
  vs->growth = static_cast<float>(growth);
  vs->alpha_exp = alphaExponent(s, geo, box);
  vs->applied = l2c.m;
  vs->settings = m_settingsVersion;
  vs->volume = m_volumeVersion;
  return vs->actor;
}

void VolSliceNode::releaseViewProp(vtkRenderer *view) {
  m_views.erase(std::remove_if(m_views.begin(), m_views.end(),
                               [view](const std::unique_ptr<ViewSlices> &v) {
                                 return !v->view || v->view == view;
                               }),
                m_views.end());
}

bool VolSliceNode::tick() {
  if (!m_renderer)
    return false;
  vtkCamera *cam = m_renderer->GetActiveCamera();
  if (!cam || !hasVolume())
    return false;

  const cvc::volslice::render_settings s = m_stateSettings->get();

  bool changed = false;
  changed |= uploadVolumeTexture(s);
  // uploadVolumeTexture returning false just means GL is not ready yet;
  // "changed" only matters for geometry, tracked below.
  changed = false;
  uploadTransferFunction(s);

  // local -> clip = (world -> clip) * (local -> world).  The same matrices
  // VTK's vertex shader will use, so the sweep sees exactly the on-screen
  // orientation (the legacy renderer read these from the GL matrix stack).
  const double aspect = m_renderer->GetTiledAspectRatio();
  cvc::volslice::mat4 worldToClip =
      to_mat4(cam->GetCompositeProjectionTransformMatrix(aspect, -1, 1));
  // Flip clip Z before handing the matrix to the slicer. compute_slices()
  // extracts the near/view-plane normal and marches planes from the farthest
  // inward -- back-to-front ONLY when clip depth increases toward the eye, the
  // convention the slicer is written and unit-tested against (identity clip ==
  // camera down -z with the far plane at the MOST NEGATIVE z). VTK hands back a
  // GL-NDC projection where the far plane is at +z instead, so without this flip
  // the extracted normal points into the scene, the sweep runs front-to-back,
  // and the slice stack composites the volume's FAR face over its near face --
  // the renderer then shows the side facing AWAY from the camera (bunny base for
  // an overhead view, apparent rotation reversed). Negating the depth row
  // (clip.z = -clip.z) restores the slicer's expected sense.
  worldToClip.m[8] = -worldToClip.m[8];
  worldToClip.m[9] = -worldToClip.m[9];
  worldToClip.m[10] = -worldToClip.m[10];
  worldToClip.m[11] = -worldToClip.m[11];
  cvc::volslice::mat4 localToWorld = to_mat4(getWorldTransform());
  const cvc::volslice::mat4 localToClip = worldToClip * localToWorld;

  const bool stale = localToClip.m != m_appliedMatrix || m_appliedSettings != m_settingsVersion ||
                     m_appliedVolume != m_volumeVersion;
  if (stale) {
    rebuildSliceGeometry(localToClip, s);
    m_appliedMatrix = localToClip.m;
    m_appliedSettings = m_settingsVersion;
    m_appliedVolume = m_volumeVersion;
    changed = true;
  }
  return changed;
}

} // namespace gl
} // namespace cvc
