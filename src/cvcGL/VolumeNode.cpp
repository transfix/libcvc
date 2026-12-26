#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/gl/NullGraphicNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/state/state.h>
#include <cvc/tf/model.h> // parse_csv: the strict flat-CSV codec the TF keys share
#include <cvc/volume/volume.h>
#include <iomanip>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string_view>
#include <thread>
#include <vtkColorTransferFunction.h>
#include <vtkImageData.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkOpenGLState.h>
#include <vtkPiecewiseFunction.h>
#include <vtkRenderer.h>
#include <vtkSmartVolumeMapper.h>
#include <vtkTransform.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>
#include <vtk_glad.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#ifdef __EMSCRIPTEN__
// Whether the current WebGL context filters 32-bit float textures linearly
// (OES_texture_float_linear). getExtension also enables it, as Emscripten does for every
// extension the browser offers; a page that hides it (the demo page's ?nofloatlinear) reads 0.
// clang-format off: a JavaScript body (== only: the preprocessor reads it as C++ tokens, and a ===
// would come out split)
EM_JS(int, cvcgl_float_linear, (), {
  if (typeof GLctx == 'undefined' || !GLctx)
    return 1;
  return GLctx.getExtension('OES_texture_float_linear') ? 1 : 0;
});
// clang-format on
#endif

namespace cvc {
namespace gl {

namespace {
// VTK's per-context table of default texture formats (vtkOpenGLState::TextureInternalFormats,
// protected), reached through a member pointer named in a derived class.
struct TextureFormatTable : vtkOpenGLState {
  using Table = int[VTK_OBJECT + 1][3][5];
  static Table &of(vtkOpenGLState *state) {
    return state->*(&TextureFormatTable::TextureInternalFormats);
  }
};

// mode: -1 asks the context, 0 never, 1 always (VolumeNode::setHalfFloatTextures).
bool wantHalfFloatTextures(int mode) {
  if (mode >= 0)
    return mode == 1;
#ifdef __EMSCRIPTEN__
  return cvcgl_float_linear() == 0;
#else
  return false; // desktop GL filters 32-bit float textures linearly
#endif
}

// A vtkVolume that draws with 16-bit float textures where the context cannot filter 32-bit ones.
// VTK's GPU ray caster keeps the transfer functions as float textures -- the colour table RGB32F,
// the scalar and gradient opacity tables R32F, the 2-D transfer function RGBA32F -- filtered with
// the volume's interpolation. WebGL2 filters 32F linearly only with OES_texture_float_linear, and
// iOS Safari lacks it: there a LINEAR 32F sampler is incomplete and reads 0, so the volume samples
// no colour and no opacity. Half floats filter everywhere WebGL2 runs. The formats are switched
// only while this volume draws -- VTK creates and fills those tables in its mapper's render -- and
// a texture keeps the format it was first made with (vtkTextureObject caches it), so the rest of
// the scene's float textures (texture-buffer vertex data above all) stay 32-bit.
class HalfFloatVolume : public vtkVolume {
public:
  static HalfFloatVolume *New();
  vtkTypeMacro(HalfFloatVolume, vtkVolume);

  // -1 asks the context, 0 never, 1 always.
  void setHalfFloatMode(int mode) { m_halfFloatMode = mode < 0 ? -1 : (mode ? 1 : 0); }

  int RenderVolumetricGeometry(vtkViewport *viewport) override {
    vtkRenderer *ren = vtkRenderer::SafeDownCast(viewport);
    vtkOpenGLRenderWindow *win =
        ren ? vtkOpenGLRenderWindow::SafeDownCast(ren->GetRenderWindow()) : nullptr;
    vtkOpenGLState *state = win ? win->GetState() : nullptr;
    if (!state || !wantHalfFloatTextures(m_halfFloatMode))
      return vtkVolume::RenderVolumetricGeometry(viewport);
    int(&floats)[5] = TextureFormatTable::of(state)[VTK_FLOAT][1];
    int saved[5];
    std::copy(floats, floats + 5, saved);
    floats[1] = GL_R16F;
    floats[2] = GL_RG16F;
    floats[3] = GL_RGB16F;
    floats[4] = GL_RGBA16F;
    const int drew = vtkVolume::RenderVolumetricGeometry(viewport);
    std::copy(saved, saved + 5, floats);
    return drew;
  }

protected:
  HalfFloatVolume() = default;
  ~HalfFloatVolume() override = default;

private:
  int m_halfFloatMode = -1;
};
vtkStandardNewMacro(HalfFloatVolume);
} // namespace

VolumeNode::VolumeNode(cvc::app &ctx, const std::string &statePath, const std::string &name)
    : GraphicsNode(ctx, statePath, name), m_hasVolume(false),
      m_vtkVolume(vtkSmartPointer<HalfFloatVolume>::New()),
      m_mapper(vtkSmartPointer<vtkSmartVolumeMapper>::New()),
      m_imageData(vtkSmartPointer<vtkImageData>::New()),
      m_colorFunc(vtkSmartPointer<vtkColorTransferFunction>::New()),
      m_opacityFunc(vtkSmartPointer<vtkPiecewiseFunction>::New()),
      m_volumeProperty(vtkSmartPointer<vtkVolumeProperty>::New()), m_dataMin(0.0), m_dataMax(1.0),
      m_shading(true), m_ambient(0.3), m_diffuse(0.6), m_specular(0.2), m_specularPower(10.0),
      m_scalarOpacityUnitDistance(1.0), m_sampleDistance(0.5), m_autoAdjustSampleDistances(true),
      m_volumetricScattering(0.0), m_giReach(0.0), m_scatteringAnisotropy(0.0) {
  // Initialize with empty 1x1x1 volume to avoid VTK errors before data is loaded
  m_imageData->SetDimensions(1, 1, 1);
  m_imageData->AllocateScalars(VTK_UNSIGNED_CHAR, 1);
  unsigned char *ptr = static_cast<unsigned char *>(m_imageData->GetScalarPointer());
  ptr[0] = 0;

  m_mapper->SetInputData(m_imageData);
  m_vtkVolume->SetMapper(m_mapper);

  // Set up volume property
  m_volumeProperty->SetColor(m_colorFunc);
  m_volumeProperty->SetScalarOpacity(m_opacityFunc);
  m_volumeProperty->SetShade(m_shading ? 1 : 0);
  m_volumeProperty->SetInterpolationTypeToLinear();

  // Set lighting properties
  m_volumeProperty->SetAmbient(m_ambient);
  m_volumeProperty->SetDiffuse(m_diffuse);
  m_volumeProperty->SetSpecular(m_specular);
  m_volumeProperty->SetSpecularPower(m_specularPower);

  // Set scalar opacity unit distance
  m_volumeProperty->SetScalarOpacityUnitDistance(m_scalarOpacityUnitDistance);

  // Use composite blending for proper opacity
  m_mapper->SetBlendModeToComposite();

  // Configure the smart volume mapper
  m_mapper->SetAutoAdjustSampleDistances(m_autoAdjustSampleDistances ? 1 : 0);
  m_mapper->SetSampleDistance(m_sampleDistance);
#ifdef CVC_VTK_HAS_FINISH_EVERY_RENDER
  // A still render queues its ray cast and returns, rather than waiting for the GPU to finish the
  // frame so far (VTK's glFinish, kept only for a render that adjusts its sample distance by its
  // time: an interactive one). The pixels are the same. RENDER_PERF_ROADMAP.md Phase 6.
  m_mapper->FinishEveryRenderOff();
#endif

  // Volumetric scattering / self-shadowing (off by default — a plain absorption
  // volume). vtkSmartVolumeMapper forwards these to its GPU ray-cast delegate.
  m_mapper->SetVolumetricScatteringBlending(static_cast<float>(m_volumetricScattering));
  m_mapper->SetGlobalIlluminationReach(static_cast<float>(m_giReach));
  m_volumeProperty->SetScatteringAnisotropy(static_cast<float>(m_scatteringAnisotropy));

  m_vtkVolume->SetProperty(m_volumeProperty);

  // Initialize state tree with all rendering attributes
  if (!statePath.empty()) {
    getState("visible").value(1); // Visible by default

    // Shading properties
    getState("shading").value(m_shading ? 1 : 0);
    getState("ambient").value(m_ambient);
    getState("diffuse").value(m_diffuse);
    getState("specular").value(m_specular);
    getState("specular_power").value(m_specularPower);

    // Sampling properties
    getState("scalar_opacity_unit_distance").value(m_scalarOpacityUnitDistance);
    getState("opacity_per_voxel").value(m_opacityPerVoxel ? 1 : 0);
    getState("sample_distance").value(m_sampleDistance);
    getState("auto_adjust_sample_distances").value(m_autoAdjustSampleDistances ? 1 : 0);

    // Volumetric scattering / self-shadowing
    getState("volumetric_scattering").value(m_volumetricScattering);
    getState("gi_reach").value(m_giReach);
    getState("scattering_anisotropy").value(m_scatteringAnisotropy);

    // Data range (will be updated when volume is loaded)
    getState("data_min").value(m_dataMin);
    getState("data_max").value(m_dataMax);

    // Transfer function state (stored as serialized arrays)
    getState("transfer_function.color").value("");
    getState("transfer_function.opacity").value("");
  }

  // Initialize with default transfer function
  setDefaultTransferFunction();
}

VolumeNode::~VolumeNode() {
  // Disconnect all signal connections to prevent new handlers from queuing
  m_dataConnection.disconnect();
  m_shadingConnection.disconnect();
  m_ambientConnection.disconnect();
  m_diffuseConnection.disconnect();
  m_specularConnection.disconnect();
  m_specularPowerConnection.disconnect();
  m_scalarOpacityUnitDistanceConnection.disconnect();
  m_sampleDistanceConnection.disconnect();
  m_autoAdjustSampleDistancesConnection.disconnect();

  // Disconnecting above is enough: scene nodes run their state handlers
  // synchronously on the owner thread (see SceneNode), so there is no in-flight
  // handler thread that could touch this node's VTK members as they are
  // destroyed. No waitForHandlers()/join is needed.
}

vtkProp *VolumeNode::getProp() { return m_vtkVolume; }

void VolumeNode::applyTransformToVTK() {
  // Use generic helper to apply world transform
  applyWorldTransformToProps({m_vtkVolume});
}

void VolumeNode::applyClipPlanes(vtkPlaneCollection *planes) {
  if (m_mapper) {
    if (planes && planes->GetNumberOfItems() > 0) {
      m_mapper->SetClippingPlanes(planes);
    } else {
      // Detach, not RemoveAllClippingPlanes() (see GeometryNode::applyClipPlanes).
      m_mapper->SetClippingPlanes(static_cast<vtkPlaneCollection *>(nullptr));
    }
  }
}

void VolumeNode::addToRenderer(vtkRenderer *renderer) {
  app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Adding to renderer");
  GraphicsNode::addToRenderer(renderer);

  // Verify it was actually added and log detailed info
  if (renderer && renderer->GetVolumes()->IsItemPresent(m_vtkVolume)) {
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: CONFIRMED - Volume is in renderer");
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Total volumes in renderer: " +
                     std::to_string(renderer->GetVolumes()->GetNumberOfItems()));

    // Log volume property details
    app().log(3, "VolumeNode::addToRenderer[" + getName() +
                     "]: Volume visibility: " + std::to_string(m_vtkVolume->GetVisibility()));
    app().log(3, "VolumeNode::addToRenderer[" + getName() +
                     "]: Volume pickable: " + std::to_string(m_vtkVolume->GetPickable()));

    // Log image data details
    int dims[3];
    m_imageData->GetDimensions(dims);
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Image data dimensions: [" +
                     std::to_string(dims[0]) + ", " + std::to_string(dims[1]) + ", " +
                     std::to_string(dims[2]) + "]");

    double *bounds = m_vtkVolume->GetBounds();
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Volume bounds: [" +
                     std::to_string(bounds[0]) + ", " + std::to_string(bounds[1]) + ", " +
                     std::to_string(bounds[2]) + ", " + std::to_string(bounds[3]) + ", " +
                     std::to_string(bounds[4]) + ", " + std::to_string(bounds[5]) + "]");

    // Log transfer function ranges
    double colorRange[2], opacityRange[2];
    m_colorFunc->GetRange(colorRange);
    m_opacityFunc->GetRange(opacityRange);
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Color TF range: [" +
                     std::to_string(colorRange[0]) + ", " + std::to_string(colorRange[1]) + "]");
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Opacity TF range: [" +
                     std::to_string(opacityRange[0]) + ", " + std::to_string(opacityRange[1]) +
                     "]");

    // Log opacity at a few sample points
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Opacity at dataMin(" +
                     std::to_string(m_dataMin) +
                     "): " + std::to_string(m_opacityFunc->GetValue(m_dataMin)));
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Opacity at dataMid: " +
                     std::to_string(m_opacityFunc->GetValue((m_dataMin + m_dataMax) / 2.0)));
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Opacity at dataMax(" +
                     std::to_string(m_dataMax) +
                     "): " + std::to_string(m_opacityFunc->GetValue(m_dataMax)));

    // Log scalar range from image data
    double *scalarRange = m_imageData->GetScalarRange();
    app().log(3, "VolumeNode::addToRenderer[" + getName() + "]: Image data scalar range: [" +
                     std::to_string(scalarRange[0]) + ", " + std::to_string(scalarRange[1]) + "]");
  } else {
    app().log(1, "VolumeNode::addToRenderer[" + getName() + "]: WARNING - Volume NOT in renderer!");
  }
}

void VolumeNode::setVolume(const cvc::volume &vol) {
  cvc::thread_info ti(app(), BOOST_CURRENT_FUNCTION);

  app().log(3, "\n=== VolumeNode::setVolume[" + getName() + "] ===");

  // Store the volume object
  m_volume = std::make_shared<cvc::volume>(vol);

  updateImageData(vol);

  // Take the range from the image data we just uploaded, NOT from vol.min()/
  // max(). cvc::volume CACHES its min/max (minIsSet/maxIsSet), and editing the
  // voxels in place through the zero-copy grid() view does not invalidate that
  // cache — so a volume that was created empty and filled afterwards still
  // reports [0, 0]. That stale range then produced a transfer function with
  // both control points at the same scalar (see setDefaultTransferFunction),
  // which VTK collapses to a single point applying to EVERY value: the volume
  // rendered as a solid opaque block no matter what was in it. The image data
  // cannot be stale here, because updateImageData just wrote it.
  double lo = vol.min();
  double hi = vol.max();
  if (m_imageData && m_imageData->GetNumberOfPoints() > 0) {
    double range[2] = {lo, hi};
    m_imageData->GetScalarRange(range);
    lo = range[0];
    hi = range[1];
  }

  // Publish the range, then adopt it. Each write runs this node's data_min/data_max handler INLINE
  // (on the owner thread), and that handler re-reads BOTH keys: between the two writes it loads the
  // new bound beside the OLD other one into m_dataMin/m_dataMax. Writing the second key from those
  // members wrote the old maximum straight back, so data_max stayed stale whenever the minimum
  // moved (a signed [-2, 3] volume on a node at the default [0, 1] published [-2, 1]). So write
  // from the locals and set the members after. A range lying wholly above the old maximum writes
  // its maximum first, so the pair in between is never inverted for whoever reads it.
  double oldMax = hi;
  try {
    oldMax = getState("data_max").value<double>();
  } catch (const boost::bad_lexical_cast &) {
    // Not a number yet: either order is fine.
  }
  if (lo > oldMax) {
    getState("data_max").value(hi);
    getState("data_min").value(lo);
  } else {
    getState("data_min").value(lo);
    getState("data_max").value(hi);
  }
  m_dataMin = lo;
  m_dataMax = hi;

  app().log(3,
            "  Data range: [" + std::to_string(m_dataMin) + ", " + std::to_string(m_dataMax) + "]");
  app().log(3, "  Dimensions: [" + std::to_string(vol.XDim()) + ", " + std::to_string(vol.YDim()) +
                   ", " + std::to_string(vol.ZDim()) + "]");
  app().log(3, "  Bounding box: [" + std::to_string(vol.XMin()) + "," + std::to_string(vol.XMax()) +
                   "], [" + std::to_string(vol.YMin()) + "," + std::to_string(vol.YMax()) + "], [" +
                   std::to_string(vol.ZMin()) + "," + std::to_string(vol.ZMax()) + "]");
  app().log(3, "  Spans: [" + std::to_string(vol.XSpan()) + ", " + std::to_string(vol.YSpan()) +
                   ", " + std::to_string(vol.ZSpan()) + "]");

  // The scalar opacity unit distance follows the voxel (XSpan is the spacing between samples, not
  // the volume's extent): one voxel, or the legacy voxel diagonal / 100 (opacity_per_voxel).
  m_voxelSpan[0] = vol.XSpan();
  m_voxelSpan[1] = vol.YSpan();
  m_voxelSpan[2] = vol.ZSpan();
  applyOpacityUnit();

  // Re-fit the default ramp to the new range; a transfer function someone authored (an editor's
  // tf_binding, a script, setTransferFunction) is the user's and survives the reload.
  if (transferFunctionIsDefault()) {
    app().log(3, "  Setting default transfer function...");
    setDefaultTransferFunction();
  }
  updateTransferFunctions();
  // A new volume: updateImageData marked the image (the voxels, so the 3D texture) modified; the
  // mapper and the prop re-derive their input and extent from it.
  m_mapper->Modified();
  m_vtkVolume->Modified();
  updateMetadata(vol);
  m_hasVolume = true;
  // The volume's extent may have changed: cameras re-fit their clipping range.
  if (SceneGraph *sg = getSceneGraph())
    sg->markContentChanged();

  // Update bbox (and any clip planes) to match volume bounds
  ownBoundsChanged();

  // Notify parent to resync bounds if it's a NullGraphicNode with auto-sync enabled
  if (m_parent) {
    auto nullParent = dynamic_cast<NullGraphicNode *>(m_parent);
    if (nullParent) {
      nullParent->syncBoundsToChildren();
    }
  }

  app().log(3, "=================================\n");
}

void VolumeNode::updateScalars(const std::vector<float> &data) {
  if (!m_imageData || data.empty())
    return;
  // Capture the scalars BY VALUE: runOnMainThread runs inline on the owner thread but
  // MARSHALS to the event queue off it (see SceneNode), and a marshalled callback runs
  // after this returns — a by-reference capture of the parameter would then dangle.
  // The copy is still orders of magnitude cheaper than setVolume (no realloc, no range
  // rescan, no transfer-function reset, no logging). Same pattern as updateVertices.
  runOnMainThread([this, data]() {
    int dims[3];
    m_imageData->GetDimensions(dims);
    const size_t n = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
    if (n != data.size() || m_imageData->GetScalarType() != VTK_FLOAT ||
        m_imageData->GetNumberOfScalarComponents() != 1)
      return; // dimensions/type must match the volume last set via setVolume()
    if (void *dst = m_imageData->GetScalarPointer())
      std::memcpy(dst, data.data(), n * sizeof(float));
    m_imageData->Modified(); // mapper re-uploads the changed field on next render
  });
}

void VolumeNode::updateScalars(const std::vector<float> &colour,
                               const std::vector<float> &opacity) {
  if (!m_imageData || colour.empty() || colour.size() != opacity.size())
    return;
  runOnMainThread([this, colour, opacity]() { // by value, as the one-component refresh
    int dims[3];
    m_imageData->GetDimensions(dims);
    const size_t n = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
    if (n != colour.size())
      return;
    if (m_imageData->GetScalarType() != VTK_FLOAT ||
        m_imageData->GetNumberOfScalarComponents() != 2) {
      m_imageData->AllocateScalars(VTK_FLOAT, 2); // keeps the dimensions, origin and spacing
      m_volumeProperty->IndependentComponentsOff();
    }
    float *dst = static_cast<float *>(m_imageData->GetScalarPointer());
    if (!dst)
      return;
    for (size_t k = 0; k < n; ++k) {
      dst[2 * k] = colour[k];
      dst[2 * k + 1] = opacity[k];
    }
    m_imageData->Modified();
  });
}

vtkImageData *VolumeNode::getImageData() const { return m_imageData.Get(); }

void VolumeNode::setHalfFloatTextures(int mode) {
  // m_vtkVolume is always the HalfFloatVolume the constructor made.
  static_cast<HalfFloatVolume *>(m_vtkVolume.Get())->setHalfFloatMode(mode);
}

void VolumeNode::updateScalars(const std::vector<unsigned char> &data) {
  if (!m_imageData || data.empty())
    return;
  runOnMainThread([this, data]() { // by value, as the float refresh
    int dims[3];
    m_imageData->GetDimensions(dims);
    const size_t n = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
    if (n != data.size())
      return;
    if (m_imageData->GetScalarType() != VTK_UNSIGNED_CHAR ||
        m_imageData->GetNumberOfScalarComponents() != 1)
      m_imageData->AllocateScalars(VTK_UNSIGNED_CHAR, 1); // keeps dimensions, origin, spacing
    if (void *dst = m_imageData->GetScalarPointer())
      std::memcpy(dst, data.data(), n);
    m_imageData->Modified();
  });
}

void VolumeNode::updateScalars(const std::vector<unsigned char> &colour,
                               const std::vector<unsigned char> &opacity) {
  if (!m_imageData || colour.empty() || colour.size() != opacity.size())
    return;
  runOnMainThread([this, colour, opacity]() {
    int dims[3];
    m_imageData->GetDimensions(dims);
    const size_t n = static_cast<size_t>(dims[0]) * dims[1] * dims[2];
    if (n != colour.size())
      return;
    if (m_imageData->GetScalarType() != VTK_UNSIGNED_CHAR ||
        m_imageData->GetNumberOfScalarComponents() != 2) {
      m_imageData->AllocateScalars(VTK_UNSIGNED_CHAR, 2);
      m_volumeProperty->IndependentComponentsOff();
    }
    auto *dst = static_cast<unsigned char *>(m_imageData->GetScalarPointer());
    if (!dst)
      return;
    for (size_t k = 0; k < n; ++k) {
      dst[2 * k] = colour[k];
      dst[2 * k + 1] = opacity[k];
    }
    m_imageData->Modified();
  });
}

void VolumeNode::updateImageData(const cvc::volume &vol) {
  app().log(3, "\n  VolumeNode::updateImageData - Copying volume data to VTK...");

  // Get dimensions
  int dims[3] = {static_cast<int>(vol.XDim()), static_cast<int>(vol.YDim()),
                 static_cast<int>(vol.ZDim())};

  app().log(3, "    CVC Volume bounds: X=[" + std::to_string(vol.XMin()) + ", " +
                   std::to_string(vol.XMax()) + "]");
  app().log(3, "                       Y=[" + std::to_string(vol.YMin()) + ", " +
                   std::to_string(vol.YMax()) + "]");
  app().log(3, "                       Z=[" + std::to_string(vol.ZMin()) + ", " +
                   std::to_string(vol.ZMax()) + "]");
  app().log(3, "    CVC XSpan/YSpan/ZSpan: [" + std::to_string(vol.XSpan()) + ", " +
                   std::to_string(vol.YSpan()) + ", " + std::to_string(vol.ZSpan()) + "]");

  // CRITICAL FIX: Calculate spacing directly from bounding box, not from Span() methods
  // The Span() methods appear to return incorrect values for some volumes
  double spacing[3] = {(vol.XMax() - vol.XMin()) / vol.XDim(),
                       (vol.YMax() - vol.YMin()) / vol.YDim(),
                       (vol.ZMax() - vol.ZMin()) / vol.ZDim()};

  app().log(3, "    Calculated spacing: [" + std::to_string(spacing[0]) + ", " +
                   std::to_string(spacing[1]) + ", " + std::to_string(spacing[2]) + "]");

  // Get origin
  double origin[3] = {vol.XMin(), vol.YMin(), vol.ZMin()};

  app().log(3, "    Origin: [" + std::to_string(origin[0]) + ", " + std::to_string(origin[1]) +
                   ", " + std::to_string(origin[2]) + "]");

  // Determine VTK scalar type
  int scalarType;
  std::string scalarTypeName;
  switch (vol.voxelType()) {
  case cvc::UChar:
    scalarType = VTK_UNSIGNED_CHAR;
    scalarTypeName = "UChar";
    break;
  case cvc::UShort:
    scalarType = VTK_UNSIGNED_SHORT;
    scalarTypeName = "UShort";
    break;
  case cvc::UInt:
    scalarType = VTK_UNSIGNED_INT;
    scalarTypeName = "UInt";
    break;
  case cvc::Float:
    scalarType = VTK_FLOAT;
    scalarTypeName = "Float";
    break;
  case cvc::Double:
    scalarType = VTK_DOUBLE;
    scalarTypeName = "Double";
    break;
  default:
    scalarType = VTK_FLOAT;
    scalarTypeName = "Float (default)";
    break;
  }

  app().log(3, "    Voxel type: " + scalarTypeName);

  // Set up image data
  m_imageData->SetDimensions(dims);
  m_imageData->SetSpacing(spacing);
  m_imageData->SetOrigin(origin);
  m_imageData->AllocateScalars(scalarType, 1);
  m_volumeProperty->IndependentComponentsOn(); // one component (after a two-component refresh)

  // Copy voxel data
  void *vtkPtr = m_imageData->GetScalarPointer();
  const unsigned char *cvcPtr = *vol;

  size_t numVoxels = vol.XDim() * vol.YDim() * vol.ZDim();
  size_t bytesPerVoxel = vol.voxelSize();
  size_t totalBytes = numVoxels * bytesPerVoxel;

  app().log(3, "    Total voxels: " + std::to_string(numVoxels) + ", bytes per voxel: " +
                   std::to_string(bytesPerVoxel) + ", total bytes: " + std::to_string(totalBytes));
  app().log(3, "    CVC data pointer: " + std::string(cvcPtr ? "VALID" : "NULL"));
  app().log(3, "    VTK data pointer: " + std::string(vtkPtr ? "VALID" : "NULL"));

  if (cvcPtr && vtkPtr) {
    std::memcpy(vtkPtr, cvcPtr, totalBytes);
    app().log(3, "    \u2713 Data copied successfully");
  } else {
    app().log(0, "    \u2717 ERROR: Cannot copy data - null pointer!");
  }

  m_imageData->Modified();
}

void VolumeNode::setTransferFunction(const std::vector<double> &colorTable,
                                     const std::vector<double> &opacityTable) {
  app().log(3, "\nVolumeNode::setTransferFunction[" + getName() +
                   "]: " + std::to_string(colorTable.size() / 4) + " color pts, " +
                   std::to_string(opacityTable.size() / 2) + " opacity pts");

  // DEBUG: Log first few color values to see what we're getting
  if (colorTable.size() >= 8) {
    app().log(3, "  First 2 color points:");
    app().log(3, "    [0]: scalar=" + std::to_string(colorTable[0]) + ", rgb=(" +
                     std::to_string(colorTable[1]) + "," + std::to_string(colorTable[2]) + "," +
                     std::to_string(colorTable[3]) + ")");
    app().log(3, "    [1]: scalar=" + std::to_string(colorTable[4]) + ", rgb=(" +
                     std::to_string(colorTable[5]) + "," + std::to_string(colorTable[6]) + "," +
                     std::to_string(colorTable[7]) + ")");
  }

  for (size_t i = 0; i < opacityTable.size() / 2 && i < 3; ++i) // Log first few points
    app().log(3, "  Opacity[" + std::to_string(i) +
                     "]: scalar=" + std::to_string(opacityTable[i * 2]) +
                     ", opacity=" + std::to_string(opacityTable[i * 2 + 1]));

  applyTablesToVTK(colorTable, opacityTable);

  // Save to state tree only if values changed
  // Build strings for comparison
  std::ostringstream colorStr, opacityStr;
  for (size_t i = 0; i < colorTable.size(); ++i) {
    if (i > 0)
      colorStr << ",";
    colorStr << std::fixed << std::setprecision(6) << colorTable[i];
  }
  for (size_t i = 0; i < opacityTable.size(); ++i) {
    if (i > 0)
      opacityStr << ",";
    opacityStr << std::fixed << std::setprecision(6) << opacityTable[i];
  }

  // Only update state if values actually changed. VTK already holds the exact tables, so the
  // handler must not re-apply this 6-decimal mirror (mirrorTfKey).
  const std::string color = colorStr.str(), opacity = opacityStr.str();
  if (color != getState("transfer_function.color").value())
    mirrorTfKey("transfer_function.color", color);
  if (opacity != getState("transfer_function.opacity").value())
    mirrorTfKey("transfer_function.opacity", opacity);
}

void VolumeNode::mirrorTfKey(const std::string &key, const std::string &value) {
  const std::thread::id self = std::this_thread::get_id();
  {
    std::lock_guard<std::mutex> lock(m_ownTfMutex);
    m_ownTfWrites.push_back({self, &key, &value});
  }
  struct Pop {
    VolumeNode &node;
    const std::string &key;
    ~Pop() { // this thread's write of `key`: the innermost one it has
      std::lock_guard<std::mutex> lock(node.m_ownTfMutex);
      for (auto it = node.m_ownTfWrites.rbegin(); it != node.m_ownTfWrites.rend(); ++it)
        if (it->thread == std::this_thread::get_id() && it->key == &key) {
          node.m_ownTfWrites.erase(std::next(it).base());
          break;
        }
    }
  } pop{*this, key};
  getState(key).value(value); // the handler runs here, on this thread (isOwnTfEcho)
}

bool VolumeNode::isOwnTfEcho(const std::string &key) const {
  const std::thread::id self = std::this_thread::get_id();
  std::vector<std::string> values; // what this thread is writing to `key`, read outside the lock
  {
    std::lock_guard<std::mutex> lock(m_ownTfMutex);
    for (const OwnTfWrite &w : m_ownTfWrites)
      if (w.thread == self && *w.key == key)
        values.push_back(*w.value);
  }
  if (values.empty())
    return false;
  const std::string now = getState(key).value();
  return std::find(values.begin(), values.end(), now) != values.end();
}

void VolumeNode::applyTablesToVTK(const std::vector<double> &colorTable,
                                  const std::vector<double> &opacityTable) {
  m_colorFunc->RemoveAllPoints();
  m_opacityFunc->RemoveAllPoints();
  for (size_t i = 0; i + 3 < colorTable.size(); i += 4)
    m_colorFunc->AddRGBPoint(colorTable[i], colorTable[i + 1], colorTable[i + 2],
                             colorTable[i + 3]);
  for (size_t i = 0; i + 1 < opacityTable.size(); i += 2)
    m_opacityFunc->AddPoint(opacityTable[i], opacityTable[i + 1]);
  updateTransferFunctions();
}

bool VolumeNode::applyTransferFunctionState() {
  // An empty key is an empty table (a fully transparent transfer function), not an error.
  const auto parse = [](const std::string &s, std::vector<double> &out) {
    out.clear();
    return s.empty() || cvc::tf::parse_csv(s, out);
  };
  std::vector<double> color, opacity;
  if (!parse(getState("transfer_function.color").value(), color) ||
      !parse(getState("transfer_function.opacity").value(), opacity) || color.size() % 4 != 0 ||
      opacity.size() % 2 != 0)
    return false;
  applyTablesToVTK(color, opacity);
  return true;
}

bool VolumeNode::transferFunctionIsDefault() const {
  return getState("transfer_function.color").value() == m_defaultColorState &&
         getState("transfer_function.opacity").value() == m_defaultOpacityState;
}

void VolumeNode::setDefaultTransferFunction() {
  m_colorFunc->RemoveAllPoints();
  m_opacityFunc->RemoveAllPoints();

  double lo = m_dataMin;
  double hi = m_dataMax;

  // A DEGENERATE range — an empty volume, or one whose voxels are all the same
  // value — must not be fed to the transfer functions as-is. Both control
  // points would land on the same scalar, VTK keeps only one, and a piecewise
  // function with a single point returns that value for EVERY input: opacity
  // 1.0 everywhere, i.e. a solid opaque block. That is the worst possible
  // default, because it hides the rest of the scene behind a volume that has
  // nothing in it. Give the ramp a real span and make it invisible instead.
  const bool degenerate = !(hi > lo);
  if (degenerate)
    hi = lo + 1.0;
  const double topOpacity = degenerate ? 0.0 : 1.0;

  // Default grayscale color map over the data range
  m_colorFunc->AddRGBPoint(lo, 0.0, 0.0, 0.0);
  m_colorFunc->AddRGBPoint(hi, 1.0, 1.0, 1.0);

  // Default opacity ramp over the data range
  m_opacityFunc->AddPoint(lo, 0.0);
  m_opacityFunc->AddPoint(hi, topOpacity);

  // Save to state tree (VTK already has the exact ramp: mirrorTfKey keeps the handler off it)
  std::ostringstream colorStr, opacityStr;
  colorStr << lo << ",0,0,0," << hi << ",1,1,1";
  opacityStr << lo << ",0," << hi << "," << topOpacity;
  const std::string color = colorStr.str(), opacity = opacityStr.str();
  m_defaultColorState = color;
  m_defaultOpacityState = opacity;
  mirrorTfKey("transfer_function.color", color);
  mirrorTfKey("transfer_function.opacity", opacity);
}

// Read back from VTK, not the state mirror: the mirror can hold an edit the handler refused (a
// malformed pair) or a value rounded to 6 decimals, and callers want what is drawn.
std::vector<double> VolumeNode::getTransferFunctionColorTable() const {
  std::vector<double> table;
  const int n = m_colorFunc->GetSize();
  table.reserve(static_cast<std::size_t>(n) * 4);
  double node[6];
  for (int i = 0; i < n; ++i)
    if (m_colorFunc->GetNodeValue(i, node) == 1)
      table.insert(table.end(), {node[0], node[1], node[2], node[3]});
  return table;
}

std::vector<double> VolumeNode::getTransferFunctionOpacityTable() const {
  std::vector<double> table;
  const int n = m_opacityFunc->GetSize();
  table.reserve(static_cast<std::size_t>(n) * 2);
  double node[4];
  for (int i = 0; i < n; ++i)
    if (m_opacityFunc->GetNodeValue(i, node) == 1)
      table.insert(table.end(), {node[0], node[1]});
  return table;
}

void VolumeNode::setShading(bool enabled) { getState("shading").value(enabled ? 1 : 0); }

void VolumeNode::setAmbient(double value) { getState("ambient").value(value); }

void VolumeNode::setDiffuse(double value) { getState("diffuse").value(value); }

void VolumeNode::setSpecular(double value) { getState("specular").value(value); }

void VolumeNode::setSpecularPower(double value) { getState("specular_power").value(value); }

void VolumeNode::setScalarOpacityUnitDistance(double value) {
  getState("scalar_opacity_unit_distance").value(value);
}

void VolumeNode::setSampleDistance(double value) { getState("sample_distance").value(value); }

void VolumeNode::setOpacityPerVoxel(bool enabled) {
  getState("opacity_per_voxel").value(enabled ? 1 : 0);
}

void VolumeNode::setOpacityUnitScale(double worldPerUnit) {
  if (!(worldPerUnit > 0.0) || !std::isfinite(worldPerUnit) || worldPerUnit == m_opacityUnitScale)
    return;
  m_opacityUnitScale = worldPerUnit;
  applyOpacityUnit();
}

void VolumeNode::applyOpacityUnit() {
  double unit = 1.0;
  if (m_opacityPerVoxel) {
    double sum = 0.0;
    int sides = 0;
    for (const double s : m_voxelSpan)
      if (s > 0.0) {
        sum += s;
        ++sides;
      }
    if (sides)
      unit = sum / sides;
  } else {
    const double d = std::sqrt(m_voxelSpan[0] * m_voxelSpan[0] + m_voxelSpan[1] * m_voxelSpan[1] +
                               m_voxelSpan[2] * m_voxelSpan[2]);
    if (d > 0.0)
      unit = d / 100.0;
  }
  unit *= m_opacityUnitScale; // in world units (setOpacityUnitScale)
  app().log(3, "  ScalarOpacityUnitDistance: " + std::to_string(unit) +
                   (m_opacityPerVoxel ? " (one voxel)" : " (the voxel's diagonal / 100)"));
  m_scalarOpacityUnitDistance = unit;
  if (m_volumeProperty)
    m_volumeProperty->SetScalarOpacityUnitDistance(unit);
  getState("scalar_opacity_unit_distance").value(unit); // the key says what VTK uses
}

void VolumeNode::setVolumetricScattering(double value) {
  getState("volumetric_scattering").value(value);
}
void VolumeNode::setGlobalIlluminationReach(double value) { getState("gi_reach").value(value); }
void VolumeNode::setScatteringAnisotropy(double value) {
  getState("scattering_anisotropy").value(value);
}

void VolumeNode::setAutoAdjustSampleDistances(bool enabled) {
  getState("auto_adjust_sample_distances").value(enabled ? 1 : 0);
}

void VolumeNode::updateTransferFunctions() {
  if (!m_loggedTfUpdate) {
    m_loggedTfUpdate = true;
    app().log(3, "\nVolumeNode::updateTransferFunctions[" + getName() + "]: First call");
    app().log(3, "  Data range: [" + std::to_string(m_dataMin) + ", " + std::to_string(m_dataMax) +
                     "]");
  }

  // The transfer functions and the property holding them, nothing more: the GPU mapper rebuilds
  // its 1D lookup tables from their MTimes. Never the image data -- its MTime is what makes the
  // mapper re-upload the whole 3D scalar texture, which a TF edit (every frame of an editor drag)
  // must not cost. setVolume and updateScalars mark the image themselves.
  m_colorFunc->Modified();
  m_opacityFunc->Modified();
  m_volumeProperty->Modified();
}

cvc::bounding_box VolumeNode::getBoundingBox() const {
  if (m_volume) {
    try {
      return cvc::bounding_box(m_volume->XMin(), m_volume->YMin(), m_volume->ZMin(),
                               m_volume->XMax(), m_volume->YMax(), m_volume->ZMax());
    } catch (...) {
      // Bounding box calculations can throw for empty/invalid volumes
      return cvc::bounding_box(0, 0, 0, 0, 0, 0);
    }
  }
  // Return empty bounding box
  return cvc::bounding_box(0, 0, 0, 0, 0, 0);
}

// Note: syncToState and syncFromState removed - state_object handles state synchronization
// automatically

void VolumeNode::handleStateChanged(const std::string &childState) {
  app().log(3, str(boost::format("VolumeNode::handleStateChanged(%s) for '%s'") % childState %
                   getName()));

  // Handle volume-specific state changes
  if (childState == "shading") {
    runOnMainThread([this]() {
      m_shading = getState("shading").value<bool>();
      if (m_volumeProperty) {
        m_volumeProperty->SetShade(m_shading ? 1 : 0);
      }
    });
  } else if (childState == "ambient") {
    runOnMainThread([this]() {
      m_ambient = getState("ambient").value<double>();
      if (m_volumeProperty) {
        m_volumeProperty->SetAmbient(m_ambient);
      }
    });
  } else if (childState == "diffuse") {
    runOnMainThread([this]() {
      m_diffuse = getState("diffuse").value<double>();
      if (m_volumeProperty) {
        m_volumeProperty->SetDiffuse(m_diffuse);
      }
    });
  } else if (childState == "specular") {
    runOnMainThread([this]() {
      m_specular = getState("specular").value<double>();
      if (m_volumeProperty) {
        m_volumeProperty->SetSpecular(m_specular);
      }
    });
  } else if (childState == "specular_power") {
    runOnMainThread([this]() {
      m_specularPower = getState("specular_power").value<double>();
      if (m_volumeProperty) {
        m_volumeProperty->SetSpecularPower(m_specularPower);
      }
    });
  } else if (childState == "scalar_opacity_unit_distance") {
    runOnMainThread([this]() {
      m_scalarOpacityUnitDistance = getState("scalar_opacity_unit_distance").value<double>();
      if (m_volumeProperty) {
        m_volumeProperty->SetScalarOpacityUnitDistance(m_scalarOpacityUnitDistance);
      }
    });
  } else if (childState == "opacity_per_voxel") {
    runOnMainThread([this]() {
      bool on = false;
      try {
        on = getState("opacity_per_voxel").value<int>() != 0;
      } catch (const boost::bad_lexical_cast &) {
      }
      if (on != m_opacityPerVoxel) {
        m_opacityPerVoxel = on;
        applyOpacityUnit();
      }
    });
  } else if (childState == "sample_distance") {
    runOnMainThread([this]() {
      m_sampleDistance = getState("sample_distance").value<double>();
      if (m_mapper) {
        m_mapper->SetSampleDistance(m_sampleDistance);
      }
    });
  } else if (childState == "auto_adjust_sample_distances") {
    runOnMainThread([this]() {
      m_autoAdjustSampleDistances = getState("auto_adjust_sample_distances").value<bool>();
      if (m_mapper) {
        m_mapper->SetAutoAdjustSampleDistances(m_autoAdjustSampleDistances ? 1 : 0);
      }
    });
  } else if (childState == "volumetric_scattering") {
    runOnMainThread([this]() {
      m_volumetricScattering = getState("volumetric_scattering").value<double>();
      if (m_mapper)
        m_mapper->SetVolumetricScatteringBlending(static_cast<float>(m_volumetricScattering));
    });
  } else if (childState == "gi_reach") {
    runOnMainThread([this]() {
      m_giReach = getState("gi_reach").value<double>();
      if (m_mapper)
        m_mapper->SetGlobalIlluminationReach(static_cast<float>(m_giReach));
    });
  } else if (childState == "scattering_anisotropy") {
    runOnMainThread([this]() {
      m_scatteringAnisotropy = getState("scattering_anisotropy").value<double>();
      if (m_volumeProperty)
        m_volumeProperty->SetScatteringAnisotropy(static_cast<float>(m_scatteringAnisotropy));
    });
  } else if (childState == "data_min" || childState == "data_max") {
    runOnMainThread([this]() {
      try {
        // Data range changed: re-fit the default ramp, but leave an authored transfer function
        // alone (its owner -- e.g. a tf_binding following an `auto` domain -- re-fits it).
        m_dataMin = getState("data_min").value<double>();
        m_dataMax = getState("data_max").value<double>();
        if (transferFunctionIsDefault())
          setDefaultTransferFunction();
        updateTransferFunctions();
      } catch (const boost::bad_lexical_cast &) {
        // Ignore - state initialization may trigger before all components are set
      }
    });
  } else if (childState == "transfer_function.color" || childState == "transfer_function.opacity") {
    // A transfer function written through state (an editor, a script, a peer -- on any thread)
    // applies live. Only the echo of our own mirror write is skipped: VTK already has those tables
    // at full precision.
    if (isOwnTfEcho(childState))
      return;
    runOnMainThread([this]() {
      if (applyTransferFunctionState())
        if (SceneGraph *sg = getSceneGraph())
          sg->requestRender();
    });
  } else if (childState == "transfer_function" ||
             childState.compare(0, 18, "transfer_function.") == 0) {
    // The editable model and its overlays (tf_binding): they draw nothing until the binding
    // lowers them into the two keys above.
    return;
  } else {
    // Delegate to parent for common graphics fields
    GraphicsNode::handleStateChanged(childState);
  }
}

bool VolumeNode::isComputedMetadata(const std::string &key) {
  // These metadata keys are computed from volume data and should be read-only
  static constexpr std::string_view computedKeys[] = {
      "dim_x",
      "dim_y",
      "dim_z",
      "bbox_min_x",
      "bbox_min_y",
      "bbox_min_z",
      "bbox_max_x",
      "bbox_max_y",
      "bbox_max_z",
      "spacing_x",
      "spacing_y",
      "spacing_z",
      "data_range_min",
      "data_range_max",
      "voxel_type",
      "bounding_box",
      "filename",
      "combined_bbox_min_x",
      "combined_bbox_min_y",
      "combined_bbox_min_z",
      "combined_bbox_max_x",
      "combined_bbox_max_y",
      "combined_bbox_max_z",
      "combined_extent_x",
      "combined_extent_y",
      "combined_extent_z",
      "combined_center_x",
      "combined_center_y",
      "combined_center_z",
  };

  return std::find(std::begin(computedKeys), std::end(computedKeys), key) != std::end(computedKeys);
}

void VolumeNode::updateMetadata(const cvc::volume &vol) {
  // Store volume dimensions
  setMetadata("dim_x", static_cast<int>(vol.XDim()));
  setMetadata("dim_y", static_cast<int>(vol.YDim()));
  setMetadata("dim_z", static_cast<int>(vol.ZDim()));

  // Store bounding box
  setMetadata("bbox_min_x", vol.XMin());
  setMetadata("bbox_min_y", vol.YMin());
  setMetadata("bbox_min_z", vol.ZMin());
  setMetadata("bbox_max_x", vol.XMax());
  setMetadata("bbox_max_y", vol.YMax());
  setMetadata("bbox_max_z", vol.ZMax());

  // Store combined bounding box string for computeGraphicsBounds()
  std::string bboxStr = std::to_string(vol.XMin()) + "," + std::to_string(vol.YMin()) + "," +
                        std::to_string(vol.ZMin()) + "," + std::to_string(vol.XMax()) + "," +
                        std::to_string(vol.YMax()) + "," + std::to_string(vol.ZMax());
  setMetadata("bounding_box", bboxStr);

  // Store spacing
  setMetadata("spacing_x", vol.XSpan() / vol.XDim());
  setMetadata("spacing_y", vol.YSpan() / vol.YDim());
  setMetadata("spacing_z", vol.ZSpan() / vol.ZDim());

  // Store data range
  setMetadata("data_min", vol.min());
  setMetadata("data_max", vol.max());

  // Store volume type
  std::string typeStr;
  switch (vol.voxelType()) {
  case cvc::UChar:
    typeStr = "unsigned_char";
    break;
  case cvc::UShort:
    typeStr = "unsigned_short";
    break;
  case cvc::UInt:
    typeStr = "unsigned_int";
    break;
  case cvc::Float:
    typeStr = "float";
    break;
  case cvc::Double:
    typeStr = "double";
    break;
  default:
    typeStr = "unknown";
    break;
  }
  setMetadata("voxel_type", typeStr);
}

void VolumeNode::onDataChanged() {
  // Called when state data changes - reload volume from state
  // Note: With state_object, we access state via getState() instead of m_stateNode
  if (getState().isData<cvc::volume>()) {
    try {
      // By value: state::data() returns the boost::any BY VALUE (a temporary), so
      // any_cast<const volume&>(that) would bind a reference into a temporary that dies at the
      // semicolon (a use-after-free in setVolume). data<T>() copies the volume out (a shallow
      // shared_array bump), which is cheap and outlives the call.
      const cvc::volume vol = getState().data<cvc::volume>();
      setVolume(vol);
    } catch (...) {
      // Failed to load volume from state
    }
  }
}

} // namespace gl
} // namespace cvc
