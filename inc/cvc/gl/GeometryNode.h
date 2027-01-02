#ifndef GEOMETRYNODE_H
#define GEOMETRYNODE_H

#include <array>
#include <boost/shared_array.hpp>
#include <cvc/geometry/mesh_ops.h> // Eigen-free: colormap_kind and the tet boundary
#include <cvc/gl/GraphicsNode.h>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <vtkSmartPointer.h>
#include <vtkWeakPointer.h>

class vtkActor;
class vtkMapper;
class vtkCellArray;
class vtkPolyDataMapper;
class vtkPolyData;
class vtkTexture;
class vtkTextureObject;
class vtkImageData;
class vtkCallbackCommand;
class vtkObject;
class vtkShaderProgram;

namespace cvc {
class image;
class state;
} // namespace cvc

namespace cvc {
namespace gl {
/**
 * @brief Geometry rendering modes
 */
enum class GeometryRenderMode {
  POINTS, // Render as point cloud
  LINES,  // Render as wireframe
  TRIS,   // Render triangles as solid surface
  QUADS,  // Render quads as solid surface
  TETS,   // Render the tets' boundary surface (needs libigl; else the tet edges)
  HEXS    // Render hexahedral mesh (placeholder)
};

/**
 * @brief GeometryNode renders cvc::geometry objects with full transform support
 *
 * Extends GraphicsNode to provide:
 * - Geometry-specific rendering (triangles, quads)
 * - Bounding box computation from geometry extents
 * - State tree synchronization for geometry data
 *
 * Inherits from GraphicsNode:
 * - Transforms (position, rotation, scale)
 * - Metadata storage
 * - Bounding box display
 * - Hierarchical structure
 */

class GeometryNode : public GraphicsNode {
public:
  GeometryNode(cvc::app &ctx, const std::string &statePath, const std::string &name = "geometry");
  ~GeometryNode() override;

  // Generic setData for template compatibility
  void setData(const cvc::geometry &geom) { setGeometry(geom); }

  void setGeometry(const cvc::geometry &geom);
  bool hasGeometry() const { return m_hasGeometry; }
  const cvc::geometry *getGeometry() const { return m_geometry.get(); }

  // Topology-preserving fast path: overwrite this mesh's vertex COORDINATES in
  // place and mark it modified, WITHOUT rebuilding cells, colours, texture
  // coords, or normals. `xyz` is flat [x,y,z, x,y,z, ...] and MUST have the same
  // point count as the geometry last set via setGeometry() (a point-count
  // mismatch logs and no-ops rather than corrupt the mesh — call setGeometry to
  // change topology). For per-frame deformation of a fixed mesh (e.g. the merged
  // L-system tree re-posed by wind, docs/RENDER_PERFORMANCE.md fix #3): one cheap
  // buffer update instead of one draw call per module. Normals are left at their
  // bind-pose values — the SHADOW map is built from depth (positions), which ARE
  // updated, so cast shadows track the motion; per-frame normal recompute
  // (vtkPolyDataNormals) is exactly the cost this path exists to avoid.
  void updateVertices(const std::vector<double> &xyz);

  // The color twin of updateVertices: overwrite this mesh's per-vertex uchar RGB
  // scalars in place ([r,g,b, ...], same point count as the current geometry) and
  // mark modified — no mesh rebuild. Lets a renderer restyle a merged crowd mesh
  // per frame (agent state colors, trail fading) for the cost of one buffer
  // upload. A mismatch, or a single-color mesh with no per-vertex array, logs and
  // no-ops. Direct like the shader replacements (a per-frame fast path), not
  // state-bound.
  void updateColors(const std::vector<unsigned char> &rgb);

  // The normal twin of updateVertices/updateColors: overwrite this mesh's
  // per-vertex normals in place ([nx,ny,nz, ...], unit-length, same point count as
  // the current geometry) and mark modified — one buffer upload, no mesh rebuild.
  // Lets a CPU-deformed surface (e.g. an FFT ocean posed by updateVertices) shade
  // correctly per frame without a per-frame vtkPolyDataNormals pass. Requires a
  // mesh that already carries normals — setGeometry's ensureNormals() provides
  // them for any triangle mesh. A point-count/array mismatch logs and no-ops.
  void updateNormals(const std::vector<double> &xyz);

  // ── Scalar-field colouring ───────────────────────────────────────────────────
  // Colour the mesh by one value per vertex through a colormap. The colours are
  // baked on the CPU (cvc::colormap_rgb, available with or without libigl) into
  // the same 3-channel uchar array geom.colors() uses -- no lookup table, so
  // they look the same on WebGL -- and are re-applied by render-mode and
  // use_single_color rebuilds. use_single_color still wins while it is on.
  //
  // setScalarField: `perVertex` needs one value per point of the current
  // geometry (anything else logs and no-ops). A NaN lo/hi is auto: min/max of
  // the finite values. It overrides the color_by state key until
  // clearScalarField(), and a setGeometry() with a different point count drops
  // it. Range and colormap changes recolour in place (no mesh rebuild).
  //
  // State keys (bindable from Ariadne/ImGui):
  //   color_by     none | colors | function | k1 | k2 | mean | gaussian. none and
  //                colors show geom.colors() as before; function reads
  //                geom.functions(); the curvature kinds read geom.curvatures()
  //                (mean = (k1+k2)/2, gaussian = k1*k2), computed once with
  //                cvc::compute_curvature when the geometry has none and libcvc
  //                has libigl. A tet mesh without triangles is measured on its
  //                boundary surface (interior points NaN); points or lines give
  //                no field (hasScalarField() false).
  //   colormap     a colormap name (cvc::colormap_from_string).
  //   scalar_min / scalar_max  empty or non-numeric = auto: the 2-98% percentile
  //                range (cvc::robust_range) for the curvature kinds, min/max
  //                otherwise.
  // Like every setter here these run on the owner thread; the two getters
  // report what the last recolour there used.
  void setScalarField(const std::vector<double> &perVertex,
                      cvc::colormap_kind cm = cvc::colormap_kind::VIRIDIS,
                      double lo = std::numeric_limits<double>::quiet_NaN(),
                      double hi = std::numeric_limits<double>::quiet_NaN());
  void setScalarRange(double lo, double hi);
  void setColorMap(cvc::colormap_kind cm);
  // A colour table the field maps through instead of the colormap: `rgb` holds n >= 2 entries
  // (3n floats, each channel 0..1) uniform over [lo, hi], sampled linearly between entries (a
  // transfer function's baked ramp, cvc::tf::model::bake). It stays across setScalarField,
  // setColorMap and clearScalarField; an empty (or shorter) table goes back to the colormap.
  // Recolours in place. NaN values draw mid-gray, as with a colormap. `alpha`, when it holds one
  // opacity (0..1) per entry, is sampled the same way into a fourth channel, so the field draws
  // translucent where it is below 1 (times the actor's opacity); any other length is opaque.
  void setColorTable(const std::vector<float> &rgb, const std::vector<float> &alpha = {});
  void clearScalarField();
  // True while the mesh has a scalar field to colour by (an explicit one, or a
  // color_by field this geometry carries), shown or hidden by use_single_color.
  bool hasScalarField() const { return m_scalarActive; }
  // The [lo, hi] that field is mapped with; (NaN, NaN) without one.
  std::pair<double, double> scalarRange() const { return m_scalarRangeUsed; }

  // Render tuning (direct VTK property/mapper passthroughs, like the shader
  // replacements). Tubes/spheres make line_width / point_size > 1 survive
  // core-profile GL and WebGL, where raw wide lines/points are silently 1px.
  void setRenderLinesAsTubes(bool on);
  void setRenderPointsAsSpheres(bool on);
  // Positive units pull this node toward the camera at equal depth (relative
  // coincident-topology polygon/line/point offsets on the mapper) — kills
  // z-fighting for route lines and belief decals laid on a ground/satellite quad
  // without hand-tuned z epsilons.
  void setDepthOffset(double units);

  // Inject GLSL into this mesh's shader (a passthrough to the actor's
  // vtkShaderProperty). `original` is a VTK shader anchor (e.g.
  // "//VTK::Normal::Impl") or a generated line; `replacement` is spliced in for
  // the first occurrence. Enables procedural surface effects the fixed pipeline
  // can't express — e.g. fragment BUMP MAPPING (perturb normalVCVSOutput by the
  // surface-gradient of a procedural height, no tangents), so grass/dirt shades
  // with fine detail instead of a smooth moulded sheen. Caller owns the GLSL;
  // clearShaderReplacements() removes all code injected through these two
  // calls. A subclass's OWN replacements (RibbonNode's clip, DrapedLinkNode's
  // drape) are kept apart: they survive clearShaderReplacements(), and a
  // replacement here on the same anchor is applied after the subclass's
  // (to the anchor it re-emits) instead of replacing it.
  void addVertexShaderReplacement(const std::string &original, const std::string &replacement);
  void addFragmentShaderReplacement(const std::string &original, const std::string &replacement);
  // The same, applied AFTER VTK has filled in its own code, so `original` may be a line VTK
  // generates -- e.g. its lighting sum `gl_FragData[0] = vec4(ambientColor + diffuse + specular,
  // opacity);`, to shade the direct light alone. Kept apart from the replacements above (the
  // same anchor may hold one of each); clearShaderReplacements() removes these too.
  void addFragmentShaderPostReplacement(const std::string &original,
                                        const std::string &replacement);
  void clearShaderReplacements();

  // ── Custom shader inputs (for procedural nodes such as the FFT ocean) ────────
  // Register a uniform / texture that is set on this mesh's shader program every
  // draw (via the mapper's UpdateShaderEvent). YOU declare the uniform/sampler in
  // a shader replacement (`uniform float name;` etc.); these just push the value.
  // A uniform (or sampler) that ends up optimised out of the linked program is
  // skipped. Textures are vtkTextureObjects — NOT owned; the caller keeps them
  // alive. This is what lets a mesh sample a live render-to-texture field (e.g.
  // an OceanFFT displacement map) directly on the GPU with NO CPU readback.
  void setShaderUniformf(const std::string &name, float v);
  void setShaderUniformi(const std::string &name, int v);
  void setShaderUniform3f(const std::string &name, float x, float y, float z);
  // The value setShaderUniform3f gave `name` (what a test reads back; shaderUniformf, below, a
  // float's); false for none.
  bool shaderUniform3f(const std::string &name, std::array<float, 3> &out) const;
  void setShaderTexture(const std::string &name, vtkTextureObject *tex); // nullptr unbinds

  // Shader inputs SHARED by many meshes and changed in one place: a node that owns a scene-wide
  // effect (the cloud deck's shade) fills one set and hands it to every mesh that draws the
  // effect, then updates the set as it likes; each draw reads its values as they are then. The
  // owner changes it on the render thread only. Sets are kept by key, so a source replaces its
  // own; nullptr removes it.
  struct ShaderInputs {
    std::map<std::string, float> f;
    std::map<std::string, std::array<float, 3>> f3;
    std::map<std::string, std::array<float, 4>> f4;
    std::map<std::string, std::array<double, 16>> m4; // row-major, as a vtkMatrix4x4
    std::map<std::string, vtkSmartPointer<vtkTextureObject>> tex;
    // Leave this set out of a shadow map's bake (a vtkShadowMapBakerPass among the actor's render
    // passes): there the fragment writes the occluder's depth into the colour target, so code that
    // recolours a fragment after VTK's own (the water's swash on the ground) would corrupt the map.
    // Never set in the bake's program, the set's uniforms read 0 there: gate such code on one.
    bool skip_shadow_bake = false;
  };
  void setSharedShaderInputs(const std::string &key, std::shared_ptr<const ShaderInputs> in);
  bool hasSharedShaderInputs(const std::string &key) const;
  // The inputs shared under `key` (null if none): what a test reads back.
  std::shared_ptr<const ShaderInputs> sharedShaderInputs(const std::string &key) const;
  // What setShaderUniformf / setShaderTexture last set under `name`, as a test reads it back:
  // false / null when nothing is.
  bool shaderUniformf(const std::string &name, float &v) const;
  vtkTextureObject *shaderTexture(const std::string &name) const;

  // Disable VTK's VBO coordinate shift/scale so `vertexMC` in a custom shader is
  // the mesh's ACTUAL (world/model) coordinates rather than an internally-shifted
  // frame. Needed whenever a shader reads vertex position for a WORLD-space
  // procedural effect (e.g. the terrain bump map) — without it the position is
  // offset/scaled and the effect mis-registers. Safe near the origin; a mesh very
  // far from the origin trades a little float precision (jitter) for it.
  void disableCoordinateShiftScale();

  // Draw this mesh in the opaque pass whatever its texture or colours hold (vtkActor::
  // SetForceOpaque). Without it VTK scans a texture's every texel for alpha to choose the pass,
  // which on a large ground texture is a measurable share of a browser frame. A see-through mesh
  // (setOpacity below 1) is not forced: it draws in the translucent pass, and the force comes back
  // once its opacity is 1 again.
  void setForceOpaque(bool on);

  // Keep this mesh out of (or put it back in) the bounds the camera fits and clips to: VTK's
  // (vtkProp UseBounds) and the scene's (contributesToSceneBounds, for a node at the scene's top
  // level). For something that may reach far past the scene, such as a sky drawn to the horizon,
  // that must neither zoom the view out nor push its near plane away. Set it before the mesh has
  // its geometry: the scene's own box only grows until nodes are added or removed. Out of the
  // bounds, the actor has none (its GetBounds is null), so VTK's frustum culler never culls it: a
  // procedural mesh placed by its vertex shader (the rain's streaks, the water's spray) would
  // otherwise be culled by the bounds of the vertices it was given.
  //
  // A null GetBounds is what a 2-D prop gives, and VTK's renderer (ComputeVisiblePropBounds), its
  // pickers (vtkPicker, vtkPropPicker), its shadow map bake and cvcGL's own shadow fit
  // (SceneGraph.cpp's StridedShadowBaker) and bounds walks check for it. vtkAreaPicker does not (it
  // reads the bounds of any pickable prop with a mapper): nothing in libcvc uses it, but one that
  // does must make such a mesh unpickable. The shadow fit leaves these meshes out: the sky's far
  // slices (a VolSliceNode is a GeometryNode), the lightning bolt, the rain's streaks and the
  // spray, none of which casts a shadow, so in a cloud_sky scene the box the light's shadow map is
  // fitted to no longer takes in the far slices (and its depth range changes with it).
  void setUseBounds(bool on);

  // Draw this mesh in VTK's volume layer instead of with the opaque or translucent geometry: in its
  // place in the renderer's prop order among the volumes, blended over what is already drawn,
  // depth-tested against the opaque geometry but writing no depth, and casting no shadow. VTK
  // composites every volume over the translucent layer whatever its depth, so a translucent mesh
  // in front of a volume (a cloud deck above a water volume) is drawn behind it; in the volume
  // layer it comes after the volumes added before it and before those added after it (the owner
  // keeps that order: a node shown again rejoins the renderer at the end).
  void setDrawWithVolumes(bool on);
  bool drawsWithVolumes() const;

  // True when this mesh draws through the low-memory (WebGL2) mapper: its fragment shader names the
  // view-space normal normalizedNormalVCVSOutput, not normalVCVSOutput.
  bool usesLowMemoryMapper() const;

  // Apply a texture (a cvc::image) to this mesh — sampled through the geometry's
  // UVs (SetTCoords). Meaningful only when the geometry carries uvs.
  //
  // zeroCopy (default): when `img` is already RGBA8, the vtkTexture ALIASES the
  // image's pixel buffer (vtkUnsignedCharArray::SetArray, no memcpy) — the
  // GeometryNode holds a ref to the buffer for the texture's lifetime, so a later
  // in-place pixel edit (e.g. via pycvc image.numpy()) followed by
  // texture_modified() shows live with no re-upload copy. The top-left-origin vs
  // VTK-bottom-left mismatch is resolved by flipping the TCoords' V (no pixel
  // copy). When `img` is not RGBA8, or zeroCopy is false, it falls back to the
  // convert-flip-and-copy path. clearTexture() removes the texture and drops the
  // aliased buffer.
  //
  // While a texture is set it supplies the surface colour: geom.colors() are not
  // shown over it (they come back on clearTexture()). A scalar field -- from
  // setScalarField or color_by -- is an explicit request and still shows.
  void setTexture(const cvc::image &img, bool zeroCopy = true);
  // Draw `from`'s texture on this mesh too: the same vtkTexture, so the GPU holds one copy however
  // many meshes sample it (a ground cut into LOD chunks, all on one texture over its extent). It
  // is the texture `from` has now: after a new setTexture on `from`, share it again.
  void shareTexture(std::shared_ptr<const GeometryNode> from);
  void clearTexture();
  // How the texture is sampled between texel centres: linearly (the default) or from the nearest
  // texel, so each texel draws as a sharp square (a volume slice's voxels). Holds for the texture
  // set now and every later one.
  void setTextureInterpolate(bool on);
  bool textureInterpolate() const { return m_textureInterpolate; }
  // Whether a texture is set, and its size in pixels (0 x 0 when none). Read on the owner
  // thread, where setTexture/clearTexture land.
  bool hasTexture() const;
  int textureWidth() const;
  int textureHeight() const;
  // Signal that the texture's pixels were edited in place (through an aliased
  // zero-copy buffer): marks the vtkTexture + its input image data Modified() so
  // the next render re-samples the new bytes WITHOUT any re-copy.
  void texture_modified();
  // texture_modified() for an edit confined to image rows [row0, row1) (rows of
  // the cvc::image as stored, top row 0) or to the pixel rectangle
  // [x0, x1) x [y0, y1). Copies just that part into the live GL texture
  // (glTexSubImage2D, desktop GL and GLES3/WebGL2 alike) and marks NOTHING
  // modified: texture_modified() re-uploads the whole texture on the next frame
  // and, because vtkActor::GetMTime() includes the texture's, makes the shadow
  // baker re-render the scene -- for a 1024^2 fog layer repainting ~1% of its
  // texels, a 4 MiB upload plus a bake. Owner thread (marshalled from others,
  // like every texture call). The range is clamped to the image; an empty one
  // does nothing. The pixels go up when this is called, so call it after the edit.
  // Falls back to texture_modified() for a texture that is not zero-copy (its
  // pixels are a private copy). Before the texture's first draw there is nothing
  // to patch: that draw uploads every pixel anyway. Use texture_modified() for an
  // edit that turns an opaque texture translucent (or back): VTK caches that
  // classification and only re-derives it for a modified texture.
  void texture_modified_rows(int row0, int row1);
  void texture_modified_rect(int x0, int y0, int x1, int y1);

  // Render mode control
  void setRenderMode(GeometryRenderMode mode);
  GeometryRenderMode getRenderMode() const { return m_renderMode; }

  // Single color mode control
  void setUseSingleColor(bool useSingleColor);
  bool getUseSingleColor() const { return m_useSingleColor; }

  // Material property setters (sync with state tree)
  void setColor(double r, double g, double b);
  void setSpecular(double value);
  void setSpecularPower(double value);
  void setAmbient(double value);
  void setDiffuse(double value);
  void setOpacity(double value);
  void setPointSize(double size);
  void setLineWidth(double width);

  // Physically based shading (VTK's PBR) in place of the Phong model the setters above drive.
  // - The base colour is what a Phong surface shows: the colour (setColor), the texture or the
  //   per-vertex colours, read as sRGB and made linear in the shader, which writes sRGB again.
  // - metallic: 0 a dielectric .. 1 a metal. roughness: 0 a mirror .. 1 matte. emissive (sRGB,
  //   0..1): the colour it glows with, lit or not. A clear coat of `strength` 0..1 with a
  //   roughness of its own (strength 0: none). All clamped to 0..1.
  // - A light lights it face on as brightly as it lights a Phong surface with diffuse 1: VTK's
  //   BRDF divides the light by pi, and the shader multiplies it back (the non-physical light
  //   units three.js used before its physical ones).
  // - The light from all round is the scene's environment (SceneGraph::setImageBasedLighting).
  //   Without it only the lights light the surface, and a side they miss is black.
  // - ambient, diffuse, specular and specular_power do not apply. setPBR(true) sets diffuse to 1,
  //   because VTK scales the base colour by it.
  // State: pbr, metallic, roughness, emissive_r/g/b, coat and coat_roughness, made when first
  // set. Off by default; off again, the surface is Phong-shaded as before.
  void setPBR(bool on);
  bool pbr() const { return m_pbr; }
  void setMetallic(double value);
  void setRoughness(double value);
  void setEmissive(double r, double g, double b);
  void setCoat(double strength, double roughness);

  // Helper to convert render mode to/from string
  static std::string renderModeToString(GeometryRenderMode mode);
  static GeometryRenderMode stringToRenderMode(const std::string &str);

  // Implement GraphicsNode abstract methods
  cvc::bounding_box getBoundingBox() const override;

  // Check if a metadata key is computed (read-only)
  static bool isComputedMetadata(const std::string &key);

  // Clip planes: 6 (VTK's poly-data mapper), or 0 under the low-memory mapper,
  // which has no clipping-plane support.
  int maxClipPlanes() const override;

  // Draw from `donor`'s VTK arrays (points, cells, normals, texture coordinates) instead of
  // building its own, whenever both nodes were built from the same cvc::geometry buffers in the
  // same render mode: an Ariadne asset's nodes (`source: { asset }`) share one copy, and so share
  // the GPU buffers VTK makes from it. Applied at once when the two match, and again on each
  // rebuild. Copy-on-write: an in-place write (updateVertices, updateNormals) first gives the
  // writer arrays of its own, the donor's writes included. Per-vertex colours are always the node's
  // own. Null stops sharing at the next rebuild. Owner thread.
  void shareArraysFrom(const std::shared_ptr<GeometryNode> &donor);
  // Whether this node's polydata holds arrays another node draws from too.
  bool sharesArrays() const { return m_arraysShared; }

  // Bind this node's shader uniforms and textures (setShaderUniform*, setShaderTexture,
  // setSharedShaderInputs) in `other` too: another mapper that draws with this node's shader
  // property, such as a view's stand-in for it. The observer is removed in the destructor; a
  // stand-in must not draw after its node is gone. Owner thread.
  void observeShaderInputs(vtkMapper *other);

protected:
  // For subclasses that need a specific vtkPolyDataMapper instead of the
  // factory one the public constructor creates (vtkPolyDataMapper::New(), i.e.
  // vtkOpenGLPolyDataMapper on desktop GL and vtkOpenGLLowMemoryPolyDataMapper
  // on GLES/WebGL2). StreamingGeometryNode passes its streaming mapper here.
  // The mapper is wired to this node's actor and polydata exactly like the
  // default one; a null mapper falls back to the factory mapper.
  GeometryNode(cvc::app &ctx, const std::string &statePath, const std::string &name,
               vtkSmartPointer<vtkPolyDataMapper> mapper);

  // The VTK objects behind this node, for subclasses that drive them directly.
  // Owner thread only, like every other VTK access in cvcGL.
  vtkActor *actor() const;
  vtkPolyDataMapper *mapper() const;
  vtkPolyData *polyData() const;

  // Bind `textures` to `program` on units above the ones the low-memory mapper
  // hands its emulated vertex buffers (see onUpdateShader for why), setting each
  // sampler uniform that the program actually uses. For UpdateShaderEvent
  // observers; textures without a context, or unused by the program, are skipped.
  // Each texture holds its unit only for the draw under way: this node's actor
  // releases it once that draw is done. `drawingMapper` is the mapper whose draw
  // fired the event (default: this node's): the units its vertex data takes are
  // kept clear (LowMemoryPolyDataMapper::arrayTextureUnits). `bound`, for a draw
  // of another actor (a view's stand-in with textures of its own): the textures
  // this activates go there instead, for that actor to release after its draw.
  void bindShaderTextures(vtkShaderProgram *program,
                          const std::vector<std::pair<std::string, vtkTextureObject *>> &textures,
                          vtkObject *drawingMapper = nullptr,
                          std::vector<vtkWeakPointer<vtkTextureObject>> *bound = nullptr);

  // Draws this node as a picture already rendered, for good: in the opaque layer after everything
  // else there (in a renderer given to drawPicturesLast), blended over it, then again for its
  // depth alone. Its fragment shader reads `uniform int cvcPicturePass`: 0, write the premultiplied
  // colour; 1, write the part that hides what is behind it, and its depth
  // (src/cvcGL/blended_picture.h). Nothing is drawn while it is not `ready`: no picture yet.
  void drawAsPicture(bool ready);

  // Shader replacements a SUBCLASS needs for itself. Kept out of reach of the
  // public add*ShaderReplacement / clearShaderReplacements (see there), and
  // composed with a caller's replacement on the same anchor. `text` must
  // re-emit `anchor`. Before attach, or on the owner thread.
  void addInternalVertexShaderReplacement(const std::string &anchor, const std::string &text);
  void addInternalFragmentShaderReplacement(const std::string &anchor, const std::string &text);

  vtkProp *getProp() override;
  void handleStateChanged(const std::string &childState) override;
  void applyTransformToVTK() override;                       // Apply transform to actor
  void applyClipPlanes(vtkPlaneCollection *planes) override; // Apply clip planes to mapper
  void updatePolyData(const cvc::geometry &geom);
  // Generate point normals for triangle meshes that arrive without them.
  void ensureNormals();
  void updateRenderModeVTK(); // Helper to update VTK properties from render mode
  void updateMetadata(const cvc::geometry &geom);
  void onDataChanged();
  // Give the polydata arrays of its own when it shares them (shareArraysFrom): call before writing
  // into its arrays in place. Owner thread.
  void detachSharedArrays();

private:
  // shareArraysFrom: the donor, whether the polydata's arrays are shared (as donor or taker), and
  // whether its points or normals were written since the last build (then no longer the geometry's,
  // and not to be taken).
  std::weak_ptr<GeometryNode> m_arrayDonor;
  bool m_arraysShared = false;
  bool m_arraysEdited = false;
  bool adoptDonorArrays(const cvc::geometry &geom);
  std::vector<vtkWeakPointer<vtkMapper>> m_observedMappers; // observeShaderInputs
  bool m_hasGeometry;
  std::shared_ptr<cvc::geometry> m_geometry;
  GeometryRenderMode m_renderMode;
  bool m_useSingleColor; // When true, use single color; when false, use per-vertex colors

  // Scalar-field colouring (see setScalarField). Owner thread only.
  bool m_hasScalarField = false;     // an explicit setScalarField() field is set
  std::vector<double> m_scalarField; // ... and its values
  std::string m_colorBy = "none";    // the color_by state key
  cvc::colormap_kind m_colorMap = cvc::colormap_kind::VIRIDIS;
  std::vector<float> m_colorTable; // setColorTable: replaces m_colorMap while it has >= 2 entries
  std::vector<float> m_alphaTable; // ... and its opacities, one per entry, or empty (opaque)
  double m_scalarMin, m_scalarMax; // scalar_min / scalar_max; NaN = auto
  bool m_scalarActive = false;     // the last recolour mapped a field
  std::pair<double, double> m_scalarRangeUsed;
  // Per-geometry caches, reset by setGeometry: curvatures computed for color_by
  // when the geometry carries none, and the TETS-mode boundary surface.
  cvc::geometry::curvatures_t m_curvatures;
  bool m_curvaturesTried = false;
  cvc::geometry::tris_t m_tetSurface;
  bool m_tetSurfaceTried = false;

  bool readScalarState(const std::string &key);
  void writeScalarState();
  void recolor();
  void applyVertexColors(const cvc::geometry &geom, bool inPlace);
  bool resolveScalarField(const cvc::geometry &geom, std::vector<double> &values, bool &robust);
  const cvc::geometry::curvatures_t *vertexCurvatures(const cvc::geometry &geom);
  const cvc::geometry::tris_t &tetBoundaryTris(const cvc::geometry &geom,
                                               cvc::geometry::tris_t &scratch);
  bool tetSurfaceCells(const cvc::geometry &geom, vtkCellArray *cells);

  vtkSmartPointer<vtkActor> m_actor;
  vtkSmartPointer<vtkPolyDataMapper> m_mapper;
  vtkSmartPointer<vtkPolyData> m_polyData;
  vtkSmartPointer<vtkTexture> m_texture;
  vtkSmartPointer<vtkImageData> m_textureImageData; // the texture's input (for texture_modified())
  boost::shared_array<unsigned char> m_textureStorage; // keeps the aliased zero-copy buffer alive
  bool m_textureFlipV; // true when a texture is active: UVs' V is flipped (top-left image -> VTK)
  bool m_textureInterpolate = true; // setTextureInterpolate: linear (true) or nearest sampling
  bool m_forceOpaque = false; // setForceOpaque's ask, kept while the mesh is see-through
  bool m_pbr = false;         // setPBR, as applied to the actor (owner thread)
  int m_interpolationWithoutPBR = 1; // the property's interpolation before PBR (VTK_GOURAUD)
  void applyPBR(bool on);            // the property and the shader edits, owner thread
  void applyPBRValue(const std::string &key);

  boost::signals2::connection m_dataConnection;

  // Custom shader inputs set on the program via the mapper's UpdateShaderEvent
  // (see setShaderUniform*/setShaderTexture). Textures are not owned; refs held.
  std::map<std::string, float> m_uniformsF;
  std::map<std::string, int> m_uniformsI;
  std::map<std::string, std::array<float, 3>> m_uniforms3F;
  std::map<std::string, vtkSmartPointer<vtkTextureObject>> m_shaderTextures;
  std::map<std::string, std::shared_ptr<const ShaderInputs>> m_sharedInputs;
  vtkSmartPointer<vtkCallbackCommand> m_shaderTexCb;
  bool m_shaderTexObserverInstalled = false;
  bool m_unitsWarned = false; // bindShaderTextures said once that a draw ran out of units

  // Shader replacements by (stage: 0 vertex, 1 fragment, 2 fragment after VTK's; anchor): the
  // caller's (public API) and the subclass's own. The actor's shader property holds one entry per
  // anchor -- their composition -- rebuilt by installShaderReplacement.
  using ShaderReplKey = std::pair<int, std::string>;
  std::map<ShaderReplKey, std::string> m_userShaderRepl;
  std::map<ShaderReplKey, std::string> m_internalShaderRepl;
  void installShaderReplacement(const ShaderReplKey &key);
  void ensureShaderTexObserver();
  static void onUpdateShader(vtkObject *caller, unsigned long eid, void *clientData,
                             void *callData);
};

} // namespace gl
} // namespace cvc

#endif // GEOMETRYNODE_H
