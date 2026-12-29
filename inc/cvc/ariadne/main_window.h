#ifndef CVC_ARIADNE_MAIN_WINDOW_H
#define CVC_ARIADNE_MAIN_WINDOW_H
// What the main window shows while no application has taken it over (docs/ARIADNE.md §5.31,
// docs/roadmap/ARIADNE_SHELL.md 4.14): the document's 3D scene, a picture, a video, a colour, a
// gradient at an angle, or a display list (docs/roadmap/ARIADNE_CANVAS.md 5.1). A document names it
// in its top-level `main_window:` block: literal fields, and a state subtree (`bind:`) whose leaves
// win over them, read each frame. `override` is the user's answer to an application that asks to
// take the main window over.
//
// Pure: the description, its leaves (the subtree's keys, which a saver keeps and writes back),
// and the geometry a backend draws (the gradient's bands, a picture's quads for each fit).
#include <array>
#include <cvc/ariadne/canvas.h> // CanvasFit, CanvasView: show: canvas's leaves
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

enum class MainWindowShow { Scene, Image, Video, Color, Gradient, Canvas };
// cover: the area filled, aspect kept, the middle cropped (a desktop's "Fill"); contain: all of it,
// centred, the colour around it ("Fit"); fill: stretched to the area ("Stretch"); tile: at its own
// size, repeated from the top left; center: at its own size, centred.
enum class MainWindowFit { Cover, Contain, Fill, Tile, Center };
enum class MainWindowOverride { Never, Ask, Always };

// The two colours a gradient has when none are given: #2b3a55 down to #0b0f18, a dark blue sky to
// near black.
inline constexpr std::array<float, 3> kDefaultGradient[2] = {
    {{43.0f / 255.0f, 58.0f / 255.0f, 85.0f / 255.0f}},
    {{11.0f / 255.0f, 15.0f / 255.0f, 24.0f / 255.0f}}};

struct MainWindow {
  MainWindowShow show = MainWindowShow::Scene;
  std::string image_src; // a URI (§5.11) or a published image's name
  MainWindowFit image_fit = MainWindowFit::Cover;
  // ARIADNE_SHELL_SH18b.md 9.2 the name of the credential an http(s) source is fetched with, as an
  // image:'s auth: (§5.11): only to an origin it is bound to. "" = none.
  std::string image_auth;
  std::string video_src; // a video URI (§5.13)
  MainWindowFit video_fit = MainWindowFit::Cover;
  std::string video_auth; // as image_auth, for video_src
  bool video_loop = true;
  bool video_muted = true;
  std::array<float, 3> color = {0.09f, 0.10f, 0.12f};
  // Two or more colours (one is drawn flat); `gradient_at` is empty, or one place per colour, 0..1,
  // a negative one spread evenly between its placed neighbours.
  std::vector<std::array<float, 3>> gradient_colors = {kDefaultGradient[0], kDefaultGradient[1]};
  std::vector<float> gradient_at;
  float gradient_angle = 180.0f; // degrees, as CSS's linear-gradient: 0 runs bottom to top
  // show: canvas (docs/roadmap/ARIADNE_CANVAS.md 5.1): the display list's key, relative to the
  // document's prefix as any bind ("" for none: the colour shows), and how its units meet the
  // main window, as a canvas: widget's view:, fit: and y_up:. Without a view, one unit is one of
  // the main window's px.
  std::string canvas_bind;
  bool canvas_has_view = false;
  CanvasView canvas_view;
  CanvasFit canvas_fit = CanvasFit::Contain;
  bool canvas_y_up = false;
  MainWindowOverride override = MainWindowOverride::Ask;

  bool operator==(const MainWindow &o) const;
  bool operator!=(const MainWindow &o) const { return !(*this == o); }
};

struct Widget;

// A document's `main_window:` block (Widget::main_window on its root): the key its subtree is read
// from ("" for none, relative to the document's prefix as any bind), and its literal fields as
// leaves (leaf path, text), the defaults for leaves the subtree does not hold. `canvas` is the
// block's `canvas:` as a canvas: widget (docs/roadmap/ARIADNE_CANVAS.md 5.1): its handlers,
// `pick:`, `pointer:` and `tooltip:`, which are the document's programs and never leaves, and a
// `view:` that is a key or an expression; null when the block has no `canvas:`.
struct MainWindowSpec {
  std::string bind;
  std::vector<std::pair<std::string, std::string>> defaults;
  std::shared_ptr<const Widget> canvas;
};

// Names, as the leaves spell them. parse_* return false (and leave `out`) for anything else;
// `stretch` is a fit too (fill).
const char *main_window_show_name(MainWindowShow s);
const char *main_window_fit_name(MainWindowFit f);
const char *main_window_override_name(MainWindowOverride o);
bool parse_main_window_show(std::string_view s, MainWindowShow &out);
bool parse_main_window_fit(std::string_view s, MainWindowFit &out);
bool parse_main_window_override(std::string_view s, MainWindowOverride &out);

// The description from its leaves: `get(leaf)` gives a leaf's text ("" when unset, which takes
// the default). A leaf that does not parse keeps the default and adds a warning to `warns`.
using MainWindowLeafFn = std::function<std::string(std::string_view leaf)>;
MainWindow main_window_from_leaves(const MainWindowLeafFn &get,
                                   std::vector<std::string> *warns = nullptr);

// Every leaf of `mw`, in a fixed order: what a Settings page and a saver write. Reading them back
// gives `mw` again (main_window_from_leaves). The gradient's colours are written whether or not
// they are the default, so a page has a key to bind each picker to.
std::vector<std::pair<std::string, std::string>> main_window_leaves(const MainWindow &mw);

// The state tree: `key` is an absolute path (the document's prefix resolved). read_main_window
// takes each leaf from the subtree, else from `defaults` (a spec's literal fields), else the
// built-in default; it never writes. write_main_window writes every leaf.
MainWindow read_main_window(cvc::app &app, const std::string &key,
                            const std::vector<std::pair<std::string, std::string>> &defaults = {},
                            std::vector<std::string> *warns = nullptr);
void write_main_window(cvc::app &app, const std::string &key, const MainWindow &mw);

// What `image.src` or `video.src` names, as the picture cache and a player read it, from the text
// a user typed or pasted into the Settings page's field: the spaces and line breaks around it, and
// the quotes Windows' Copy as path puts around it, taken off; a local path (C:\..., C:/...,
// \\host\share\..., /...) made a file URI; and a file URI as a browser or a file manager writes one
// (file:///C:/..., file://localhost/..., file:/..., a space as %20) made one whose path is the
// file's own. Anything else (another URI, a relative file:// one, a published image's name) is left
// as it is.
std::string main_window_source(std::string_view typed);

// ── geometry, in the area's own pixels (0,0 its top left; y down) ──────────────────────────────

// A gradient's colours and where each sits (0..1, non-decreasing), as CSS places them: a colour
// with no place is spread evenly between its placed neighbours, the first at 0 and the last at 1
// when unplaced, and a place before an earlier one's is moved up to it.
struct GradientStops {
  std::vector<std::array<float, 3>> colors;
  std::vector<float> at;
};
GradientStops gradient_stops(const MainWindow &mw);

// Where along the gradient (0 at its start, 1 at its end) the point (x, y) of a w x h area falls:
// CSS's gradient line through the centre at `angle` degrees, as long as |w sin a| + |h cos a|, so
// the corners reach 0 and 1.
float gradient_param(float angle_deg, float w, float h, float x, float y);

// The colour of the stops at parameter t (clamped to the first and last colours outside them).
std::array<float, 3> gradient_color(const GradientStops &s, float t);

// The gradient as convex polygons covering the area, one per stretch between neighbouring stops
// (and one before the first and after the last, flat), each vertex with its colour: drawn with
// colours interpolated across each polygon, they give the gradient exactly.
struct GradientVertex {
  float x, y;
  std::array<float, 3> rgb;
};
using GradientPolygon = std::vector<GradientVertex>;
std::vector<GradientPolygon> gradient_polygons(const GradientStops &s, float angle_deg, float w,
                                               float h);

// A picture drawn into a w x h area: quads, each a rectangle of the area and the part of the
// picture (texture coordinates, 0..1) it shows. img_w x img_h is the picture's size in the area's
// pixels. cover and fill give one quad over the area; contain and center one quad, centred, maybe
// smaller than the area (center's clipped to it); tile one per tile, clipped at the right and
// bottom edges.
struct ImageQuad {
  float x0, y0, x1, y1;
  float u0, v0, u1, v1;
};
std::vector<ImageQuad> image_quads(MainWindowFit fit, float w, float h, float img_w, float img_h);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_MAIN_WINDOW_H
