// ImGuiBackend's canvas (Kind::Canvas, docs/roadmap/ARIADNE_CANVAS.md CV4) on a bare ImGui context
// (no GL), checked by its pixels: each frame's draw data is rasterized here as a renderer would
// draw it (each triangle's colours interpolated, times its texture, blended over; pictures sampled
// at the nearest texel or blended, as the draw's sampler says), and the test reads the colours
// back. A renderer's own sampler callbacks and textures are stood in for: the canvas asks for the
// nearest sampler through ImGuiPlatformIO, and its pictures' textures come from canvas_texture.
//
// Pixels inside and outside a shape of each kind, a gradient's two ends, a hairline one px wide at
// two scales, a text turned with its shape, a picture sampled nearest and linear per draw, a click
// at a shape's pixel naming the shape; the draw calls a run of one picture, a sprite batch and
// alternating pictures take; and a canvas past 65,535 vertices drawn whole by a renderer with no
// base vertex once ImGuiVtxSplit hands it the lists (section 6's browser limit), and drawn wrong
// without it.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ImGuiVtxSplit.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <map>
#include <string>
#include <utility>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#define IMGUI_DEFINE_MATH_OPERATORS
#include <imgui.h>
#include <imgui_internal.h>
#endif

namespace ari = cvc::ariadne;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI
constexpr int kW = 800, kH = 640; // room for the window below the main menu bar

// The renderer's sampler callbacks, stood in for: the canvas adds them to the draw list, and the
// rasterizer below samples the following draws as they say, telling them apart by address. Their
// bodies differ: two empty ones are one function to a linker that folds identical code (MSVC's
// /OPT:ICF), and every callback would read as the nearest one.
void sampler_nearest(const ImDrawList *, const ImDrawCmd *) {
  volatile int which = 1;
  (void)which;
}
void sampler_linear(const ImDrawList *, const ImDrawCmd *) {
  volatile int which = 2;
  (void)which;
}

// A picture's texture, stood in for: RGBA8 rows, top first.
struct Picture {
  int w = 0, h = 0;
  std::vector<std::uint8_t> rgba;
};

// ImGui's draw data, rasterized: what a renderer would show, without one.
struct Raster {
  std::vector<float> rgb = std::vector<float>(kW * kH * 3, 0.0f);
  const std::map<ImTextureID, Picture> *pictures = nullptr;
  bool base_vertex = true; // false: draws as WebGL2 does, each command's vertex offset ignored
  bool nearest = false;    // the sampler the last callback asked for

  void draw(const ImDrawData *dd) {
    std::fill(rgb.begin(), rgb.end(), 0.0f);
    nearest = false;
    for (const ImDrawList *dl : dd->CmdLists)
      for (const ImDrawCmd &cmd : dl->CmdBuffer) {
        if (cmd.UserCallback) {
          if (cmd.UserCallback == sampler_nearest)
            nearest = true;
          else if (cmd.UserCallback == sampler_linear)
            nearest = false;
          continue;
        }
        const unsigned off = base_vertex ? cmd.VtxOffset : 0u;
        for (unsigned i = 0; i + 2 < cmd.ElemCount; i += 3) {
          const ImDrawIdx *ix = dl->IdxBuffer.Data + cmd.IdxOffset + i;
          const auto v = [&](int k) -> const ImDrawVert & {
            const unsigned at = off + ix[k];
            static const ImDrawVert none{};
            return at < static_cast<unsigned>(dl->VtxBuffer.Size) ? dl->VtxBuffer[at] : none;
          };
          tri(v(0), v(1), v(2), cmd);
        }
      }
  }

  static float channel(ImU32 c, int shift) {
    return static_cast<float>((c >> shift) & 0xff) / 255.f;
  }

  // The texel at (u, v) of a picture: the nearest, or blended from the four around it.
  void sample(const Picture &p, float u, float v, float out[4]) const {
    sample(p.w, p.h, u, v, out,
           [&](int x, int y, int k) { return p.rgba[(y * p.w + x) * 4 + k] / 255.0f; });
  }
  // The same of ImGui's atlas, an alpha one white where it is not RGBA. Sampled as a picture is:
  // the renderer samples it with the sampler the canvas asked for last (linear for lines, fills and
  // texts), and a 1 px antialiased line's quad, 3 px across, maps its 3 texels onto pixel centres
  // that fall on their edges, so the nearest texel there is rounding's choice.
  void sample(const ImTextureData &t, float u, float v, float out[4]) const {
    sample(t.Width, t.Height, u, v, out, [&](int x, int y, int k) {
      const unsigned char *px = t.Pixels + (x + y * t.Width) * t.BytesPerPixel;
      return t.BytesPerPixel == 4 ? px[k] / 255.0f : k < 3 ? 1.0f : px[0] / 255.0f;
    });
  }
  template <class Texel>
  void sample(int w, int h, float u, float v, float out[4], const Texel &at) const {
    const auto texel = [&](int x, int y, int k) {
      return at(std::clamp(x, 0, w - 1), std::clamp(y, 0, h - 1), k);
    };
    if (nearest) {
      const int x = static_cast<int>(std::floor(u * w)), y = static_cast<int>(std::floor(v * h));
      for (int k = 0; k < 4; ++k)
        out[k] = texel(x, y, k);
      return;
    }
    const float fx = u * w - 0.5f, fy = v * h - 0.5f;
    const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
    const float ax = fx - x0, ay = fy - y0;
    for (int k = 0; k < 4; ++k)
      out[k] = (1 - ax) * (1 - ay) * texel(x0, y0, k) + ax * (1 - ay) * texel(x0 + 1, y0, k) +
               (1 - ax) * ay * texel(x0, y0 + 1, k) + ax * ay * texel(x0 + 1, y0 + 1, k);
  }

  // One triangle: each pixel whose centre it covers, its colour the vertices' mixed by where the
  // centre falls, times the texel there, blended over.
  void tri(const ImDrawVert &a, const ImDrawVert &b, const ImDrawVert &c, const ImDrawCmd &cmd) {
    const ImVec4 &clip = cmd.ClipRect;
    const ImTextureData *atlas = cmd.TexRef._TexData;
    const Picture *pic = nullptr;
    if (!atlas && pictures) {
      const auto it = pictures->find(cmd.TexRef._TexID);
      pic = it != pictures->end() ? &it->second : nullptr;
    }
    const float x0 = std::max({clip.x, std::min({a.pos.x, b.pos.x, c.pos.x}), 0.0f});
    const float x1 = std::min({clip.z, std::max({a.pos.x, b.pos.x, c.pos.x}), float(kW)});
    const float y0 = std::max({clip.y, std::min({a.pos.y, b.pos.y, c.pos.y}), 0.0f});
    const float y1 = std::min({clip.w, std::max({a.pos.y, b.pos.y, c.pos.y}), float(kH)});
    const auto edge = [](const ImVec2 &p, const ImVec2 &q, float x, float y) {
      return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x);
    };
    const float area = edge(a.pos, b.pos, c.pos.x, c.pos.y);
    if (area == 0.0f)
      return;
    for (int y = static_cast<int>(std::floor(y0)); y < static_cast<int>(std::ceil(y1)); ++y)
      for (int x = static_cast<int>(std::floor(x0)); x < static_cast<int>(std::ceil(x1)); ++x) {
        const float px = x + 0.5f, py = y + 0.5f;
        if (px < clip.x || px >= clip.z || py < clip.y || py >= clip.w)
          continue;
        const float wa = edge(b.pos, c.pos, px, py) / area;
        const float wb = edge(c.pos, a.pos, px, py) / area;
        const float wc = 1.0f - wa - wb;
        if (wa < 0.0f || wb < 0.0f || wc < 0.0f)
          continue;
        float col[4];
        for (int k = 0; k < 4; ++k)
          col[k] =
              wa * channel(a.col, 8 * k) + wb * channel(b.col, 8 * k) + wc * channel(c.col, 8 * k);
        const float u = wa * a.uv.x + wb * b.uv.x + wc * c.uv.x;
        const float v = wa * a.uv.y + wb * b.uv.y + wc * c.uv.y;
        if (atlas && atlas->Pixels) {
          float t[4];
          sample(*atlas, u, v, t);
          for (int k = 0; k < 4; ++k)
            col[k] *= t[k];
        } else if (pic) {
          float t[4];
          sample(*pic, u, v, t);
          for (int k = 0; k < 4; ++k)
            col[k] *= t[k];
        }
        float *d = &rgb[(y * kW + x) * 3];
        for (int k = 0; k < 3; ++k)
          d[k] = col[k] * col[3] + d[k] * (1.0f - col[3]);
      }
  }

  void at(float x, float y, int out[3]) const {
    const int xi = std::clamp(static_cast<int>(x), 0, kW - 1);
    const int yi = std::clamp(static_cast<int>(y), 0, kH - 1);
    const float *d = &rgb[(yi * kW + xi) * 3];
    for (int k = 0; k < 3; ++k)
      out[k] = static_cast<int>(std::lround(d[k] * 255.0f));
  }
  bool is(float x, float y, int r, int g, int b, int tol = 2) const {
    int p[3];
    at(x, y, p);
    return std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol;
  }
  int lum(float x, float y) const {
    int p[3];
    at(x, y, p);
    return (p[0] + p[1] + p[2]) / 3;
  }
  std::string text(float x, float y) const {
    int p[3];
    at(x, y, p);
    return "(" + std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]) +
           ")";
  }
};

// The ImGui backend, keeping where each canvas's box starts, what drawing it cost, and textures of
// its own for the pictures (no GL here).
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, ImVec2> origins;
  std::map<std::string, CanvasDrawStats> stats;
  std::map<std::string, std::pair<ImTextureID, const Picture *>> textures;
  ari::CanvasEvent canvas(const char *label, const ari::CanvasSpec &spec) override {
    const std::string l = label ? label : "";
    origins[l] = ImGui::GetCursorScreenPos(); // the label "##..." draws nothing
    const ari::CanvasEvent e = ImGuiBackend::canvas(label, spec);
    stats[l] = last_canvas_draw();
    return e;
  }

protected:
  unsigned int canvas_texture(const char *name, int &W, int &H) override {
    const auto it = textures.find(name ? name : "");
    if (it == textures.end())
      return 0;
    W = it->second.second->w;
    H = it->second.second->h;
    return static_cast<unsigned int>(it->second.first);
  }
};

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, "ui"};
  RecordingBackend be;
  Raster raster;
  std::map<ImTextureID, Picture> pictures;
  explicit Session(ari::Widget root) {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(kW), float(kH));
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset; // as desktop GL's renderer says
    ImGuiPlatformIO &pio = ImGui::GetPlatformIO();
    pio.DrawCallback_SetSamplerNearest = sampler_nearest;
    pio.DrawCallback_SetSamplerLinear = sampler_linear;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    raster.pictures = &pictures;
    rt.set_backend(&be);
    rt.set_root(std::move(root));
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
    ImGui::DestroyContext(ctx);
  }
  // A picture published as `name`, a texture of the test's own.
  void picture(const std::string &name, Picture p) {
    const ImTextureID id = static_cast<ImTextureID>(1000 + pictures.size());
    pictures[id] = std::move(p);
    be.textures[name] = {id, &pictures[id]};
  }
  void frame(bool draw = true) {
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
    if (draw)
      raster.draw(ImGui::GetDrawData());
  }
  void move(ImVec2 p) {
    ImGui::GetIO().AddMousePosEvent(p.x, p.y);
    frame();
  }
  void click(ImVec2 p) {
    move(p);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    frame();
  }
};

ari::Widget window_of(std::vector<ari::Widget> children) {
  ari::Widget win = ari::window("Canvas", std::move(children));
  win.has_pos = true;
  win.pos_x = 4.0f;
  win.pos_y = 4.0f;
  win.size.w = {ari::Unit::Px, 630.0f};
  win.size.h = {ari::Unit::Px, 470.0f};
  return win;
}

// Shape `name`'s leaves under `bind`.shapes.
void shape(cvc::state &st, const std::string &bind, const std::string &name,
           std::vector<std::pair<std::string, std::string>> leaves) {
  for (const auto &[k, v] : leaves)
    st("ui." + bind + ".shapes." + name + "." + k).value(v);
}

// A 2 x 2 picture: red, green / blue, white.
Picture checker() {
  Picture p;
  p.w = p.h = 2;
  p.rgba = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
  return p;
}
// A 2 x 1 sheet of two cells: red, blue.
Picture sheet() {
  Picture p;
  p.w = 2;
  p.h = 1;
  p.rgba = {255, 0, 0, 255, 0, 0, 255, 255};
  return p;
}

// How many rows of column x, from y0 to y1, differ from the canvas's background by more than a
// third of the brightest's difference: a line's width in px.
int line_width(const Raster &r, float x, int y0, int y1, int bg) {
  int top = 0;
  for (int y = y0; y < y1; ++y)
    top = std::max(top, std::abs(r.lum(x, y + 0.5f) - bg));
  int n = 0;
  for (int y = y0; y < y1; ++y)
    n += std::abs(r.lum(x, y + 0.5f) - bg) * 3 > top ? 1 : 0;
  return top > 60 ? n : 0;
}

void shapes_and_pixels() {
  ari::Widget c = ari::canvas("##c", "c");
  c.canvas.w = 400.0f;
  c.canvas.h = 300.0f;
  c.pick = "c.sel";
  ari::Widget h = ari::canvas("##h", "h"); // a hairline, under two views
  h.canvas.w = 200.0f;
  h.canvas.h = 100.0f;
  h.canvas.view_src = "h.view";
  Session s(window_of({c, h}));
  cvc::state &st = cvc::state::instance(s.app);
  s.picture("checker", checker());
  s.picture("sheet", sheet());
  shape(
      st, "c", "rect",
      {{"kind", "rect"}, {"x", "10"}, {"y", "10"}, {"w", "60"}, {"h", "40"}, {"fill", "#ff0000"}});
  shape(st, "c", "circle",
        {{"kind", "circle"}, {"cx", "120"}, {"cy", "30"}, {"r", "20"}, {"fill", "#00ff00"}});
  shape(st, "c", "ellipse",
        {{"kind", "ellipse"},
         {"cx", "200"},
         {"cy", "30"},
         {"rx", "30"},
         {"ry", "12"},
         {"fill", "#0000ff"}});
  shape(st, "c", "tri",
        {{"kind", "polygon"}, {"points", "250,10,290,10,270,50"}, {"fill", "#ffff00"}});
  shape(st, "c", "path",
        {{"kind", "path"}, {"d", "M 310 10 L 390 10 L 390 50 Z"}, {"fill", "#ff00ff"}});
  shape(st, "c", "grad",
        {{"kind", "rect"},
         {"x", "10"},
         {"y", "100"},
         {"w", "200"},
         {"h", "40"},
         {"fill", "linear-gradient(90deg, #ff0000, #0000ff)"}});
  shape(st, "c", "word",
        {{"kind", "text"},
         {"x", "250"},
         {"y", "100"},
         {"text", "MW"},
         {"size", "20"},
         {"fill", "#ffffff"}});
  shape(st, "c", "turned",
        {{"kind", "text"},
         {"x", "330"},
         {"y", "150"},
         {"text", "MMMMMM"},
         {"size", "16"},
         {"fill", "#00ffff"},
         {"rotate", "90"},
         {"origin", "330,150"}});
  shape(st, "c", "near",
        {{"kind", "image"},
         {"x", "10"},
         {"y", "160"},
         {"w", "40"},
         {"h", "40"},
         {"src", "checker"},
         {"fit", "fill"},
         {"sampling", "nearest"}});
  shape(st, "c", "soft",
        {{"kind", "image"},
         {"x", "60"},
         {"y", "160"},
         {"w", "40"},
         {"h", "40"},
         {"src", "checker"},
         {"fit", "fill"}});
  shape(st, "c", "zsprites",
        {{"kind", "sprites"},
         {"src", "sheet"},
         {"sheet", "2,1"},
         {"sampling", "nearest"},
         {"w", "10"},
         {"h", "10"},
         {"at", "130,180,150,180,170,180"},
         {"frames", "0,1,0"}});
  st("ui.h.view").value("0,0,200,100");
  shape(st, "h", "line",
        {{"kind", "line"},
         {"x1", "4"},
         {"y1", "20"},
         {"x2", "48"},
         {"y2", "20"},
         {"stroke", "#ffffff"}});
  s.move(ImVec2(790.0f, 630.0f)); // off the window
  for (int f = 0; f < 3; ++f)
    s.frame();

  const ImVec2 o = s.be.origins["##c"];
  const auto px_is = [&](float x, float y, int r, int g, int b, const std::string &what) {
    chk(s.raster.is(o.x + x, o.y + y, r, g, b), what + " " + s.raster.text(o.x + x, o.y + y) +
                                                    " at " + std::to_string(int(x)) + "," +
                                                    std::to_string(int(y)));
  };
  const auto px_not = [&](float x, float y, int r, int g, int b, const std::string &what) {
    chk(!s.raster.is(o.x + x, o.y + y, r, g, b, 40), what + " " + s.raster.text(o.x + x, o.y + y) +
                                                         " at " + std::to_string(int(x)) + "," +
                                                         std::to_string(int(y)));
  };
  px_is(40, 30, 255, 0, 0, "a rect is filled inside");
  px_not(75, 30, 255, 0, 0, "... and not past its edge");
  px_is(120, 30, 0, 255, 0, "a circle is filled at its centre");
  px_not(136, 46, 0, 255, 0, "... and not in its box's corner");
  px_is(200, 30, 0, 0, 255, "an ellipse is filled at its centre");
  px_not(200, 46, 0, 0, 255, "... and not past its short radius");
  px_is(270, 20, 255, 255, 0, "a polygon is filled inside");
  px_not(253, 45, 255, 255, 0, "... and not outside its slanted side");
  px_is(380, 20, 255, 0, 255, "a path is filled inside");
  px_not(320, 45, 255, 0, 255, "... and not across its diagonal");
  {
    int l[3], r[3];
    s.raster.at(o.x + 11.5f, o.y + 120.0f, l);
    s.raster.at(o.x + 208.5f, o.y + 120.0f, r);
    chk(l[0] > 240 && l[2] < 15 && r[2] > 240 && r[0] < 15,
        "a 90deg gradient runs red at its left end " + s.raster.text(o.x + 11.5f, o.y + 120.0f) +
            " to blue at its right " + s.raster.text(o.x + 208.5f, o.y + 120.0f));
    int m[3];
    s.raster.at(o.x + 110.5f, o.y + 120.0f, m);
    chk(std::abs(m[0] - 128) < 12 && std::abs(m[2] - 128) < 12,
        "... half way at its middle " + s.raster.text(o.x + 110.5f, o.y + 120.0f));
    // Its edge follows it: its top row, where the antialiased edge lies over the fill, red near
    // the left end and blue near the right (one colour a segment drew the whole top purple).
    s.raster.at(o.x + 20.5f, o.y + 100.5f, l);
    s.raster.at(o.x + 200.5f, o.y + 100.5f, r);
    chk(l[0] > l[2] + 20 && r[2] > r[0] + 20,
        "... and so does its edge: " + s.raster.text(o.x + 20.5f, o.y + 100.5f) + " near its " +
            "left end, " + s.raster.text(o.x + 200.5f, o.y + 100.5f) + " near its right");
  }
  // The text: lit pixels within its box; the turned one down the column below its anchor (a
  // quarter turn from x toward y runs it down the screen, its glyphs to the anchor's left).
  const auto lit = [&](float x0, float y0, float x1, float y1, int r, int g, int b) {
    int n = 0;
    for (float y = y0; y < y1; y += 1.0f)
      for (float x = x0; x < x1; x += 1.0f)
        n += s.raster.is(o.x + x + 0.5f, o.y + y + 0.5f, r, g, b, 90) ? 1 : 0;
    return n;
  };
  chk(lit(250, 100, 290, 126, 255, 255, 255) > 40, "a text's glyphs are drawn in its box");
  const int down = lit(312, 150, 331, 260, 0, 255, 255);
  const int across = lit(334, 148, 400, 170, 0, 255, 255);
  chk(down > 60 && across == 0, "a text turned 90deg runs down from its anchor (" +
                                    std::to_string(down) + " lit down, " + std::to_string(across) +
                                    " across)");
  // Pictures: the nearest sampler gives the checker's cells whole; the linear one blends them.
  px_is(15, 165, 255, 0, 0, "a picture with sampling: nearest keeps its top-left texel");
  px_is(45, 195, 255, 255, 255, "... and its bottom-right one");
  px_is(30.5f, 180.5f, 255, 255, 255, "... sampled nearest at its middle");
  {
    int m[3];
    s.raster.at(o.x + 80.5f, o.y + 180.5f, m);
    chk(m[0] > 90 && m[0] < 165 && m[1] > 90 && m[1] < 165 && m[2] > 90 && m[2] < 165,
        "the same picture sampled linear blends its four texels at its middle " +
            s.raster.text(o.x + 80.5f, o.y + 180.5f));
  }
  px_is(130, 180, 255, 0, 0, "a sprite draws its frame's cell: 0, red");
  px_is(150, 180, 0, 0, 255, "... 1, blue");
  px_is(170, 180, 255, 0, 0, "... 0 again");
  const cvc::gl::ImGuiBackend::CanvasDrawStats &cs = s.be.stats["##c"];
  chk(cs.prims == 11 && cs.pictures == 3, "every primitive drawn: " + std::to_string(cs.prims) +
                                              " prims, " + std::to_string(cs.pictures) +
                                              " pictures");
  // In name order: nearest for `near`, linear for `path`, nearest for `zsprites`, linear after.
  chk(cs.samplers == 4, "the sampler changes per draw: " + std::to_string(cs.samplers));

  // The hairline: one px wide at one px a unit, and still at four.
  const ImVec2 ho = s.be.origins["##h"];
  const int bg = s.raster.lum(ho.x + 150.0f, ho.y + 60.0f);
  const int w1 = line_width(s.raster, ho.x + 30.0f, static_cast<int>(ho.y),
                            static_cast<int>(ho.y + 100.0f), bg);
  st("ui.h.view").value("0,0,50,25");
  s.frame();
  s.frame();
  const int w4 = line_width(s.raster, ho.x + 100.0f, static_cast<int>(ho.y),
                            static_cast<int>(ho.y + 100.0f), bg);
  chk(w1 >= 1 && w1 <= 2 && w4 >= 1 && w4 <= 2, "a hairline is a px wide at one px a unit (" +
                                                    std::to_string(w1) + ") and at four (" +
                                                    std::to_string(w4) + ")");

  // A click on the rect's pixel picks it; one on the circle picks that.
  s.click(ImVec2(o.x + 40.0f, o.y + 30.0f));
  chk(st("ui.c.sel").value() == "rect",
      "a click on the rect's pixel names it: '" + st("ui.c.sel").value() + "'");
  s.click(ImVec2(o.x + 120.0f, o.y + 30.0f));
  chk(st("ui.c.sel").value() == "circle",
      "a click on the circle's names it: '" + st("ui.c.sel").value() + "'");
  s.click(ImVec2(o.x + 150.0f, o.y + 280.0f));
  chk(st("ui.c.sel").value().empty(),
      "a click on no shape names none: '" + st("ui.c.sel").value() + "'");
}

// Draw calls: consecutive pictures of one texture are one, alternating pictures one each.
void draw_calls() {
  ari::Widget c = ari::canvas("##b", "b");
  c.canvas.w = 400.0f;
  c.canvas.h = 300.0f;
  Session s(window_of({c}));
  cvc::state &st = cvc::state::instance(s.app);
  s.picture("checker", checker());
  s.picture("sheet", sheet());
  for (int i = 0; i < 100; ++i)
    shape(st, "b", std::to_string(i),
          {{"kind", "image"},
           {"x", std::to_string(4 * (i % 50))},
           {"y", std::to_string(4 * (i / 50))},
           {"w", "4"},
           {"h", "4"},
           {"src", "checker"}});
  s.frame();
  s.frame();
  const auto &one = s.be.stats["##b"];
  chk(one.pictures == 100 && one.draw_calls == 1,
      "100 pictures of one texture are one draw call (" + std::to_string(one.draw_calls) + ")");

  for (int i = 0; i < 100; ++i)
    st("ui.b.shapes." + std::to_string(i) + ".src").value(i % 2 ? "sheet" : "checker");
  s.frame();
  s.frame();
  const auto &two = s.be.stats["##b"];
  chk(two.pictures == 100 && two.draw_calls == 100,
      "alternating two textures takes one each (" + std::to_string(two.draw_calls) + ")");
}

// A sprite batch of 2000 instances from one sheet: one draw call.
void sprite_batch() {
  ari::Widget c = ari::canvas("##s", "s");
  c.canvas.w = 400.0f;
  c.canvas.h = 300.0f;
  Session s(window_of({c}));
  cvc::state &st = cvc::state::instance(s.app);
  s.picture("sheet", sheet());
  std::string at;
  for (int i = 0; i < 2000; ++i)
    at += (at.empty() ? "" : ",") + std::to_string(5 + (i % 80) * 5) + "," +
          std::to_string(5 + (i / 80) * 5);
  shape(st, "s", "batch",
        {{"kind", "sprites"},
         {"src", "sheet"},
         {"sheet", "2,1"},
         {"w", "4"},
         {"h", "4"},
         {"at", at}});
  s.frame();
  s.frame();
  const auto &batch = s.be.stats["##s"];
  chk(batch.draw_calls == 1 && batch.vertices == 4 * 2000,
      "2000 sprites of one sheet are one draw call (" + std::to_string(batch.draw_calls) + ", " +
          std::to_string(batch.vertices) + " vertices)");
}

// Past 65,535 vertices: 4096 small circles in one window (a fan and an antialiased edge each, some
// 30 vertices). With a base vertex it is drawn whole; a renderer with none draws it wrong as ImGui
// hands it, and whole once ImGuiVtxSplit has split it.
void past_16_bits() {
  ari::Widget c = ari::canvas("##big", "big");
  c.canvas.w = 512.0f;
  c.canvas.h = 384.0f;
  Session s(window_of({c}));
  cvc::state &st = cvc::state::instance(s.app);
  for (int i = 0; i < 4096; ++i) {
    const int col = i % 64, row = i / 64;
    shape(st, "big", std::to_string(i),
          {{"kind", "circle"},
           {"cx", std::to_string(col * 8 + 3)},
           {"cy", std::to_string(row * 6 + 3)},
           {"r", "2.5"},
           {"fill", i == 4095 ? "#00ff00" : (i % 2 ? "#ff0000" : "#0000ff")}});
  }
  s.frame(false);
  s.frame(false);
  const auto &big = s.be.stats["##big"];
  chk(big.vertices > 65535, "4096 circles write " + std::to_string(big.vertices) + " vertices");
  ImDrawData *dd = ImGui::GetDrawData();
  int offsets = 0;
  for (const ImDrawList *l : dd->CmdLists)
    for (const ImDrawCmd &cmd : l->CmdBuffer)
      offsets += cmd.VtxOffset != 0 ? 1 : 0;
  chk(offsets > 0, "ImGui moved to a vertex offset past 16 bits");
  const ImVec2 o = s.be.origins["##big"];
  const ImVec2 last(o.x + 63 * 8 + 3, o.y + 63 * 6 + 3); // the last circle's middle, green
  const ImVec2 first(o.x + 3, o.y + 3);                  // the first's, blue
  s.raster.draw(dd);
  chk(s.raster.is(last.x, last.y, 0, 255, 0) && s.raster.is(first.x, first.y, 0, 0, 255),
      "with a base vertex the last circle is drawn " + s.raster.text(last.x, last.y));
  s.raster.base_vertex = false;
  s.raster.draw(dd);
  chk(!s.raster.is(last.x, last.y, 0, 255, 0),
      "without one, as ImGui hands it, the last circle is wrong " + s.raster.text(last.x, last.y));
  cvc::gl::ImGuiVtxSplit split;
  ImDrawData *out = split.split(dd);
  bool clean = out != dd && split.lists_made() >= 2;
  for (const ImDrawList *l : out->CmdLists) {
    for (const ImDrawCmd &cmd : l->CmdBuffer)
      clean = clean && cmd.VtxOffset == 0;
    for (const ImDrawIdx ix : l->IdxBuffer)
      clean = clean && ix < l->VtxBuffer.Size;
  }
  chk(clean, "split, every list's commands have no offset and index only its own vertices (" +
                 std::to_string(split.lists_made()) + " lists made)");
  s.raster.draw(out);
  chk(s.raster.is(last.x, last.y, 0, 255, 0) && s.raster.is(first.x, first.y, 0, 0, 255),
      "split, a renderer with no base vertex draws the last circle " +
          s.raster.text(last.x, last.y) + " and the first " + s.raster.text(first.x, first.y));
  int same = 0, all = 0;
  std::vector<float> want = s.raster.rgb;
  s.raster.base_vertex = true;
  s.raster.draw(dd);
  for (std::size_t k = 0; k < want.size(); ++k, ++all)
    same += std::fabs(want[k] - s.raster.rgb[k]) < 1e-6f ? 1 : 0;
  chk(same == all, "... and the whole frame as a renderer with a base vertex draws it (" +
                       std::to_string(all - same) + " channels differ)");
  ImDrawData *again = split.split(dd);
  chk(again == out && split.lists_made() >= 2, "a second split reuses its lists");
  // What the split costs a frame (printed, not asserted: 13.4 records times, never asserts them).
  const auto t0 = std::chrono::steady_clock::now();
  constexpr int kRuns = 200;
  for (int k = 0; k < kRuns; ++k)
    split.split(dd);
  const double us =
      std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() /
      kRuns;
  std::printf("     the split: %.1f us a frame for %d vertices, %d indices in %zu lists\n", us,
              dd->TotalVtxCount, dd->TotalIdxCount, split.lists_made());
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  shapes_and_pixels();
  draw_calls();
  sprite_batch();
  past_16_bits();
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
