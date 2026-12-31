#ifndef CVC_ARIADNE_CANVAS_H
#define CVC_ARIADNE_CANVAS_H
// A canvas's geometry layer (docs/roadmap/ARIADNE_CANVAS.md, CV1): the display list a document
// keeps in its state tree, read within caps, and what is derived from it: each shape flattened,
// stroked and triangulated in canvas units, the drawing order, the mapping of a `view:` into a
// box, hit testing, and a coverage rasterizer that draws the result into RGBA8 pixels.
//
// GL-free and pure: no widget, no backend and no state of its own. The list is the subtree at
// `<bind>.shapes`, one named child per shape, whose leaves are the shape's fields (section 3.2):
//
//   plan.shapes.top.kind = rect     plan.shapes.top.parent = table     plan.shapes.top.x = -1 ...
//
// read_canvas reads it from an app's state tree; parse_canvas_shape reads one shape's leaves from
// anywhere. build_canvas turns the shapes into geometry (CanvasBuilder keeps each shape's between
// builds, CV1b); canvas_prims_in_box maps it into a box's pixels; canvas_hit finds the shape under
// a point; rasterize_canvas draws primitives into pixels.
//
// CV1b (section 13) adds a text's paragraph (runs, wrap, alignment, rotation), the image leaves for
// sprite sheets (clip, sheet, frame, sampling), the `sprites` kind and the incremental builder.
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace cvc {
class app;
class state;
namespace ariadne {

// ── caps (section 4.4) ──────────────────────────────────────────────────────────────────────────
// Past a canvas-wide cap the rest of the list is left out; past a shape's own cap (its points, its
// path's commands, its text, a number's size) the shape is left out. Each with one warning.
inline constexpr std::size_t kCanvasMaxShapes = 4096;
inline constexpr std::size_t kCanvasMaxPoints = 16384;    // points of a shape (`points`, a path's)
inline constexpr std::size_t kCanvasMaxCommands = 16384;  // path commands of a shape
inline constexpr std::size_t kCanvasMaxVertices = 262144; // in a canvas, after flattening
inline constexpr int kCanvasMaxDepth = 16;                // groups around a shape
inline constexpr std::size_t kCanvasMaxText = 1024;       // bytes of a text
inline constexpr std::size_t kCanvasMaxStops = 16;        // colours of a gradient
inline constexpr std::size_t kCanvasMaxImages = 64;       // distinct pictures in a canvas
inline constexpr double kCanvasMaxNumber = 1e9;           // a number's size; finite
inline constexpr std::size_t kCanvasMaxRuns = 4096;       // runs of a text (CV1b)
inline constexpr std::size_t kCanvasMaxRunsText = 65536;  // bytes of a text's runs together
inline constexpr std::size_t kCanvasMaxInstances = 16384; // instances of a sprites batch
inline constexpr int kCanvasMaxSheet = 1024;              // cells of a sheet across or down

// ── colours and paints ──────────────────────────────────────────────────────────────────────────

// Straight (not premultiplied) RGBA, each 0..1.
struct CanvasColor {
  float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
  bool operator==(const CanvasColor &o) const {
    return r == o.r && g == o.g && b == o.b && a == o.a;
  }
};
// As 8 bits a channel, R in the low byte and A in the high one (ImGui's IM_COL32 order).
std::uint32_t canvas_pack(const CanvasColor &c);

// A colour as spec §10.2 writes one ("#rrggbb", "#rgb", "r,g,b" each 0..1, "c0".."c7"), plus an
// alpha: "#rrggbbaa" and "r,g,b,a". False, `out` untouched, for anything else ("none" included).
bool parse_canvas_color(std::string_view s, CanvasColor &out);

// CSS's linear-gradient(<angle>deg, <colour> [<at>%], ...): two to kCanvasMaxStops colours, the
// angle as CSS and the main window take it (0 runs bottom to top, 90 left to right; 180 when
// left out). `at` holds each colour's place, 0..1, resolved as CSS places them
// (main_window.h's gradient_stops).
struct CanvasGradient {
  float angle = 180.0f;
  std::vector<CanvasColor> colors;
  std::vector<float> at;
};
// False, with why, for anything that is not one; more than kCanvasMaxStops colours is not one.
bool parse_canvas_gradient(std::string_view s, CanvasGradient &out, std::string *why = nullptr);
// The colour at t along it (the first and last colours outside them).
CanvasColor canvas_gradient_color(const CanvasGradient &g, float t);

// Off is `none` (no paint). Not `None`: X11 <X11/X.h> defines `None` as a macro, and widget.h,
// which X11 translation units include, includes this header (BorderShow in widget.h says the same).
struct CanvasPaint {
  enum class Kind { Off, Color, Gradient };
  Kind kind = Kind::Off;
  CanvasColor color;
  CanvasGradient gradient;
};

// ── transforms and the view ─────────────────────────────────────────────────────────────────────

// x' = a x + c y + e, y' = b x + d y + f (SVG's matrix order).
struct CanvasAffine {
  double a = 1.0, b = 0.0, c = 0.0, d = 1.0, e = 0.0, f = 0.0;
  void apply(double x, double y, double &ox, double &oy) const {
    ox = a * x + c * y + e;
    oy = b * x + d * y + f;
  }
  // This one first, then `next`.
  CanvasAffine then(const CanvasAffine &next) const;
  // False (and `out` untouched) when it collapses the plane.
  bool invert(CanvasAffine &out) const;
  // How far it stretches a unit length at most (its largest singular value).
  double max_scale() const;
};

enum class CanvasFit { Contain, Cover, Fill };
bool parse_canvas_fit(std::string_view s, CanvasFit &out);

// The rectangle of canvas units a box shows: x, y, w, h (w and h above 0).
struct CanvasView {
  double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
};
// "x,y,w,h" (commas or spaces; brackets allowed). False for anything else.
bool parse_canvas_view(std::string_view s, CanvasView &out);

// Canvas units to the box's px (0,0 its top left, y down): `contain` keeps the aspect and centres
// the view, `cover` keeps the aspect and crops, `fill` stretches; `y_up` puts the view's y at the
// bottom, growing upward.
CanvasAffine canvas_view_map(double box_w, double box_h, const CanvasView &view, CanvasFit fit,
                             bool y_up);

// ── the shape model (section 3.2) ───────────────────────────────────────────────────────────────

enum class CanvasKind {
  Rect,
  Circle,
  Ellipse,
  Line,
  Polyline,
  Polygon,
  Path,
  Text,
  Image,
  Group,
  Sprites
};
enum class CanvasCap { Butt, Round, Square };
enum class CanvasJoin { Miter, Round, Bevel };
enum class CanvasRule { NonZero, EvenOdd };
// Off is `hit: none` (Off, not None, as CanvasPaint says why).
enum class CanvasHitMode { Auto, Box, Off, Whole };
enum class CanvasAnchor { Start, Middle, End };
enum class CanvasBaseline { Top, Middle, Bottom };

// A path command, absolute, after reading: 'M' (x y), 'L' (x y), 'C' (x1 y1 x2 y2 x y), 'Q' (x1 y1
// x y), 'A' (rx ry rotation large sweep x y) or 'Z'. H and V become L, S and T become C and Q.
struct CanvasPathSeg {
  char op = 'M';
  double v[7] = {0, 0, 0, 0, 0, 0, 0};
};
// SVG path data into absolute commands. A malformed command stops the path there, as SVG does:
// the commands before it are kept and `*why` says where it stopped (empty when all of it read).
// Past kCanvasMaxCommands commands or kCanvasMaxPoints points it stops too, and returns false.
bool parse_canvas_path(std::string_view d, std::vector<CanvasPathSeg> &out, std::string *why);

// One run of a text's paragraph (CV1b, section 13.3): what a `text:`'s run has (its text, its
// style, a link's href and tooltip), plus a colour and a size of its own.
struct CanvasRun {
  std::string text, href, tooltip;
  unsigned style = 0; // text_style bits: bold 1, italic 2, code 4
  bool color_given = false;
  CanvasColor color;
  float size = 0.0f; // px; 0 takes the shape's
  bool operator==(const CanvasRun &o) const {
    return text == o.text && href == o.href && tooltip == o.tooltip && style == o.style &&
           color_given == o.color_given && color == o.color && size == o.size;
  }
};

struct CanvasShape {
  std::string name;
  CanvasKind kind = CanvasKind::Rect;
  // False: the shape is left out (a warning said why).
  bool ok = false;

  // Geometry, in the shape's own units. rect: x y w h r; circle: cx cy r; ellipse: cx cy rx ry;
  // line: x1 y1 x2 y2; polyline and polygon: points (x0, y0, x1, y1, ...); path: path; text: x y
  // (its anchor); image: x y w h.
  double x = 0, y = 0, w = 0, h = 0, r = 0;
  double cx = 0, cy = 0, rx = 0, ry = 0;
  double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  std::vector<double> points;
  std::vector<CanvasPathSeg> path;
  std::string text;
  float size = 0.0f; // px; 0 takes the canvas's text size
  CanvasAnchor anchor = CanvasAnchor::Start;
  CanvasBaseline baseline = CanvasBaseline::Top;
  std::string src, auth;
  CanvasFit fit = CanvasFit::Contain;

  // text (CV1b): its runs (a plain `text` is one run when there are none); the width its lines
  // wrap at (px; 0 breaks only at '\n'); at most max_lines lines (0: any), the last one ending in
  // an ellipsis; each line placed within the paragraph's box by `align`; lines line_height sizes
  // apart.
  std::vector<CanvasRun> runs;
  double wrap = 0.0;
  int max_lines = 0;
  CanvasAnchor align = CanvasAnchor::Start;
  float line_height = 1.2f;
  // image and sprites (CV1b, section 13.5): the part of the picture drawn (`clip`, picture px), a
  // sheet of cols x rows equal cells within it and the cell drawn (`frame`, counted along the
  // rows), and nearest sampling for pixel art.
  bool clip_given = false;
  double clip[4] = {0, 0, 0, 0};
  int cols = 0, rows = 0; // 0: no sheet
  int frame = 0;
  bool nearest = false;
  // sprites: each instance's centre (x y pairs) and, in lists that repeat their last entry when
  // shorter, its frame, angle (degrees), scale and alpha. Each is w x h about its centre.
  std::vector<double> at, frames, angles, scales, alphas;

  // What every shape takes.
  CanvasPaint fill, stroke;
  bool fill_given = false, stroke_given = false;
  double width = 0.0; // 0: a hairline, one px at any scale
  std::vector<double> dash;
  CanvasCap cap = CanvasCap::Butt;
  CanvasJoin join = CanvasJoin::Miter;
  CanvasRule rule = CanvasRule::NonZero;
  float opacity = 1.0f;
  std::string parent;
  double z = 0.0;
  bool visible = true;
  CanvasHitMode hit = CanvasHitMode::Auto;
  std::string tip;
  // Its own transform (matrix, then scale and rotate about origin, then translate): its units to
  // its parent's.
  CanvasAffine transform;
};

// One shape's leaves, as name and text.
using CanvasLeaves = std::vector<std::pair<std::string, std::string>>;

// The shape `name` from its leaves. A style leaf that does not parse warns and keeps its default;
// a geometry or transform leaf that does not parse, an unknown or missing `kind`, or a shape past
// one of its caps leaves the shape out (`ok` false), with one warning. Leaves it does not know are
// the document's own, and are ignored.
CanvasShape parse_canvas_shape(const std::string &name, const CanvasLeaves &leaves,
                               std::vector<std::string> &warns);

// The shape `name` under the node `shapes` (`<bind>.shapes`), its leaves read through links.
// `*live` is set when a link was followed (a write to its target is signalled under the target's
// path, so the caller reads such a shape every frame).
CanvasShape read_canvas_shape(state &shapes, const std::string &name,
                              std::vector<std::string> &warns, bool *live = nullptr);

// The list at `<bind>.shapes` in `app`'s state tree, in the tree's (name) order: the first
// kCanvasMaxShapes shapes, the rest left out with one warning. Empty when there is no such node.
std::vector<CanvasShape> read_canvas(app &ctx, const std::string &bind,
                                     std::vector<std::string> &warns, bool *live = nullptr);

// ── geometry ────────────────────────────────────────────────────────────────────────────────────

// How long a text is and how tall a line of it, in px, at size_px.
using CanvasMeasure = std::function<std::array<float, 2>(const std::string &text, float size_px)>;
// The same in a style (text_style bits), for a backend whose bold or code is wider (CV1b).
using CanvasStyledMeasure =
    std::function<std::array<float, 2>(const std::string &text, float size_px, unsigned style)>;
// 0.6 em a character (UTF-8 code points) by 1.2 em: what the core assumes without a backend's.
std::array<float, 2> canvas_measure_default(const std::string &text, float size_px);

// How a backend that draws vectors (ImGui, the browser) finishes a fill's edge. A terminal's
// rasterizer ignores it.
enum class CanvasEdge : std::uint8_t {
  // A shape's: its triangles, then a one-px antialiased line along each contour of an opaque fill.
  Line,
  // Each contour filled as ImGui fills a convex polygon, antialiased within half a px either side
  // of its edge (each contour must be convex): a fixed widget's marks and its picked outline, as
  // ImGui's AddTriangleFilled and AddRect drew them (CV8b).
  Smooth,
  // Its triangles alone, unantialiased: each px the fill's or not by its centre, so an edge is
  // sharp at any scale and fills that touch leave no seam: a fixed widget's cells, bars and hovered
  // outline (CV8b; ImGui drew the cells and bars with AddRectFilled).
  Hard,
};

// A filled area: triangles with a colour at each vertex, and what drew them (its outline under
// its rule and its paint) for the rasterizer and an antialiased edge.
struct CanvasFill {
  std::vector<float> xy;                    // 2 floats a vertex, 3 vertices a triangle
  std::vector<std::uint32_t> rgba;          // one a vertex (canvas_pack)
  std::vector<std::vector<float>> contours; // closed, x y x y ...
  CanvasRule rule = CanvasRule::NonZero;
  CanvasColor color; // a flat fill's colour, its opacity in its alpha
  // A gradient's: its colours (opacity in their alphas), and t = gt[0] x + gt[1] y + gt[2].
  bool gradient = false;
  CanvasGradient grad;
  double gt[3] = {0, 0, 0};
  // Its edge (CanvasEdge). A gradient's triangles are drawn as they are, with no edge, unless it
  // is Line.
  CanvasEdge edge = CanvasEdge::Line;
};
// A hairline: one px wide at any scale.
struct CanvasStroke {
  std::vector<float> xy;
  bool closed = false;
  float width_px = 1.0f;
  std::uint32_t rgba = 0;
};
// A piece of a paragraph's line: some of one run's text, drawn in its style, colour and size.
// Its y is the top of its em box, set so the pieces of a line share a baseline (0.8 em down).
struct CanvasTextPiece {
  std::string text;
  float x = 0, y = 0; // its top left from the paragraph's box's, px, before the turn
  float w = 0;        // as measured
  float size_px = 0;
  float line_y = 0, line_h = 0; // its line's top (from the box's) and height
  std::uint32_t rgba = 0;
  unsigned style = 0; // text_style bits
  int link = -1;      // into CanvasText::links; -1 none
};
// A text's paragraph (section 3.4; CV1b, 13.3): its lines laid out by rich_text.h, never scaled,
// turned about its anchor by `angle` where a backend draws vectors (upright in a terminal).
struct CanvasText {
  float x = 0, y = 0, size_px = 0; // its anchor; its own size
  std::uint32_t rgba = 0;          // its own colour (a run's may differ)
  CanvasAnchor anchor = CanvasAnchor::Start;
  CanvasBaseline baseline = CanvasBaseline::Top;
  std::string text;   // all its runs' text, one after another
  float angle = 0.0f; // radians, from the box's x axis toward its y axis
  // Its box (as wide as its widest line, as tall as its lines), from the anchor, px, before the
  // turn; its pieces are placed from the box's top left.
  float box_x = 0, box_y = 0, box_w = 0, box_h = 0;
  std::vector<CanvasTextPiece> pieces;
  std::vector<std::string> links;     // each link's href, in the order its runs come
  std::vector<std::string> link_tips; // each link's tooltip (its href when it has none)
};
// A picture on a quad (a parallelogram: its box under the shape's transform), corners in the
// order top left, top right, bottom right, bottom left of the box; `fit` places the picture in
// it once its size is known (canvas_image_placed).
struct CanvasImage {
  std::string image;
  float quad[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  float uv[8] = {0, 0, 1, 0, 1, 1, 0, 1};
  float opacity = 1.0f;
  CanvasFit fit = CanvasFit::Contain;
  // CV1b: the part of the picture drawn (picture px), the sheet within it and its cell, and
  // whether it is sampled at the nearest texel (pixel art) or blended (linear).
  bool clip_given = false;
  float clip[4] = {0, 0, 0, 0};
  int cols = 0, rows = 0, frame = 0;
  bool nearest = false;
};
// A sprites batch (CV1b, section 13.5): one picture drawn on many quads, in their order.
struct CanvasSprites {
  std::string image;
  std::vector<float> quads;         // 8 floats an instance, its corners as a CanvasImage's
  std::vector<std::int32_t> frames; // one an instance: its cell of the sheet
  std::vector<float> alphas;        // one an instance, the shape's opacity in it
  bool clip_given = false;
  float clip[4] = {0, 0, 0, 0};
  int cols = 0, rows = 0;
  bool nearest = false;
};
struct CanvasPrim {
  int shape = -1; // index into the geometry's shapes
  std::variant<CanvasFill, CanvasStroke, CanvasText, CanvasImage, CanvasSprites> what;
  // CV8c: cut at the canvas's box even where the canvas may draw past it (CanvasSpec::bleed): a
  // fixed widget's curves, whose width and antialiasing would reach past the edge their line is
  // cut at, beside handles that overhang it.
  bool clip_to_box = false;
};

// The picture's quad and texture coordinates once the picture's size (img_w x img_h px) is known:
// its clip and its sheet's frame pick the part drawn; then contain shrinks the quad to keep that
// part's aspect (centred), cover keeps the quad and crops it, fill stretches it.
CanvasImage canvas_image_placed(const CanvasImage &im, int img_w, int img_h);
// Instance i's texture coordinates (as a CanvasImage's uv) once the picture's size is known: its
// frame's cell, stretched over its quad. False when that part of the picture is empty.
bool canvas_sprite_uv(const CanvasSprites &s, std::size_t i, int img_w, int img_h, float uv[8]);

struct CanvasBuildOptions {
  // The box's px per canvas unit (the view map's max_scale): curves are flattened to 0.25 px.
  double px_per_unit = 1.0;
  bool y_up = false;                              // gradients' angles read upward
  float text_size = 13.0f;                        // a text's size when it gives none
  CanvasColor text_color{1.0f, 1.0f, 1.0f, 1.0f}; // the default fill and stroke
  CanvasMeasure measure;                          // canvas_measure_default when empty
  CanvasStyledMeasure measure_styled;             // when given, used in place of measure
};

// What one shape became, for hit testing, in canvas units.
struct CanvasShapeGeometry {
  bool drawn = false;    // in the drawing order (ok, its parents found, within the caps)
  bool shown = false;    // drawn, visible, and so are its groups
  bool hittable = false; // shown, and neither it nor a group around it has `hit: none`
  int parent = -1;       // index of its group
  int depth = 0;         // groups around it
  float opacity = 1.0f;  // its own times its groups'
  CanvasAffine world;    // its own units to canvas units
  double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0; // its bounding box in its own units
  bool has_box = false;
  std::vector<std::vector<double>> fill; // filled outlines, canvas units, closed, x y ...
  std::vector<std::pair<std::vector<double>, bool>> strokes; // centre lines and closed flags
  double stroke_width = 0.0;                                 // in its own units; 0 a hairline
  std::vector<double> quads; // a sprites batch's instances, 8 numbers each, canvas units
  int text = -1;             // a text's paragraph: its index in the prims
};

struct CanvasGeometry {
  std::vector<CanvasShape> shapes;      // as read; ok false ones are left out
  std::vector<CanvasShapeGeometry> geo; // one per shape
  std::vector<int> order;               // drawn shapes, in drawing order
  std::vector<CanvasPrim> prims;        // in drawing order, canvas units
  std::size_t vertices = 0;             // flattened vertices in all
};

// The geometry of the list: its order (section 3.3: `z`, then the name, a whole-number name as a
// number; each group's members right after it), each shape's transform composed with its groups',
// curves flattened, strokes outlined, fills triangulated under their rule, gradients split at their
// stops, texts laid out. A `parent` that names no group, a loop or a chain deeper than
// kCanvasMaxDepth leaves the shape out; past kCanvasMaxVertices the rest is left out, and a shape
// whose picture would be the (kCanvasMaxImages + 1)th distinct one. Each with one warning.
CanvasGeometry build_canvas(std::vector<CanvasShape> shapes, const CanvasBuildOptions &opt,
                            std::vector<std::string> &warns);

// What a build did (section 13.4): counts a test asserts, as they do not vary with the machine.
struct CanvasBuildStats {
  std::size_t shapes_built = 0;    // made anew: flattened, outlined, triangulated, laid out
  std::size_t shapes_placed = 0;   // their kept geometry re-placed by their transform
  std::size_t vertices_built = 0;  // flattened anew
  std::size_t vertices_placed = 0; // moved by one affine each
};

// build_canvas that keeps each shape's geometry in its own units between builds, by name. A shape
// whose drawing (every leaf but its place: transform, parent, z, hit, tip) and effective opacity
// are as last time is re-placed by its transform, one affine a vertex, unless its scale in px
// changed by more than 2 since it was flattened (section 4.3's rule, per shape). The options'
// measure is taken to be the same from build to build: clear() when it changes.
class CanvasBuilder {
public:
  CanvasBuilder();
  ~CanvasBuilder();
  CanvasBuilder(const CanvasBuilder &) = delete;
  CanvasBuilder &operator=(const CanvasBuilder &) = delete;

  CanvasGeometry build(std::vector<CanvasShape> shapes, const CanvasBuildOptions &opt,
                       std::vector<std::string> &warns);
  const CanvasBuildStats &stats() const; // the last build's
  void clear();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// The primitives mapped into a box by `view_map` (canvas_view_map): px, y down. Text keeps its
// size and turns as the map turns its x axis; a hairline stays one px.
std::vector<CanvasPrim> canvas_prims_in_box(const std::vector<CanvasPrim> &prims,
                                            const CanvasAffine &view_map);

// A hash of everything a backend draws from the primitives (CanvasSpec::revision): equal for equal
// primitives, and never 0. A backend keeps what it made from them while it stays.
std::uint64_t canvas_geometry_hash(const std::vector<CanvasPrim> &prims);

// ── hit testing (section 3.7) ───────────────────────────────────────────────────────────────────

struct CanvasHit {
  int shape = -1;                   // the shape named; -1 for none
  std::string name;                 // its name; "" for none
  double cx = 0, cy = 0;            // the point in canvas units
  double lx = 0, ly = 0;            // in the named shape's own units (cx, cy for none)
  std::vector<std::string> parents; // the named shape's groups, innermost first
  int index = -1;                   // a sprites batch's instance hit (the last drawn first)
  int link = -1;                    // a text's link hit (its runs' order); -1 none
  std::string href;                 // that link's href
};
// The topmost shape at the box point (px, py): by its fill under its rule, else within
// max(width / 2, 3 px) of its stroke; a text by its paragraph's box (turned with it), and a link by
// its pieces; a picture by its quad; a sprites batch by its instances' quads; `hit: box` by its
// bounding box. `hit: none` passes through (a group's, its members too); a member of a `hit: whole`
// group names the outermost such group. `opt` is the build's (a text is hit by the paragraph the
// build laid out).
CanvasHit canvas_hit(const CanvasGeometry &g, const CanvasAffine &view_map, double px, double py,
                     const CanvasBuildOptions &opt = {});

// ── the coverage rasterizer (section 4.3) ───────────────────────────────────────────────────────

// A picture's pixels for the rasterizer, by name: RGBA8, straight alpha, rows top first. False
// when it has none.
using CanvasImageLookup =
    std::function<bool(const std::string &name, int &w, int &h, const std::uint8_t *&rgba)>;

// Draws primitives in a box's px (canvas_prims_in_box) into w x h RGBA8 (straight alpha, rows
// top first) over `background`: fills under their rule with an exact coverage at each pixel
// (16 sub-scanlines, exact across), hairlines one px wide, pictures sampled at their nearest
// texel. Texts are left to the caller (a terminal draws them as cells). w and h are clamped to
// 1..4096 (canvas_raster_side); past a budget of work (edges visited a sub-scanline, pixels
// composited: 2^27, or `max_work` when it is less, a frame's worth for a UI thread) the rest is
// left out, with one warning in `*warns`.
std::vector<std::uint8_t> rasterize_canvas(const std::vector<CanvasPrim> &prims, int w, int h,
                                           const CanvasColor &background,
                                           const CanvasImageLookup &images = {},
                                           std::vector<std::string> *warns = nullptr,
                                           std::size_t max_work = 0);
// The largest side rasterize_canvas draws, px.
constexpr int canvas_raster_side = 4096;

// ── pieces, for tests and the rasterizer ────────────────────────────────────────────────────────

// Whether (x, y) is inside the closed outlines (x y x y ... each) under `rule`.
bool canvas_inside(const std::vector<std::vector<double>> &outlines, CanvasRule rule, double x,
                   double y);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CANVAS_H
