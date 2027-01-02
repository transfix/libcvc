/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// ImGuiBackend::canvas — Kind::Canvas on the ImGui draw list (docs/roadmap/ARIADNE_CANVAS.md
// section 6, CV4), with no GL of its own: desktop GL and WebGL2 alike, so the browser draws it with
// this same code. The label, then one item, the box (an InvisibleButton, which takes the pointer),
// and in it, clipped to it, the background and the core's primitives in their order:
//
// - a fill by its CanvasEdge. Line (a shape's): its triangles as they are, each vertex in its
//   colour, then its outline as an antialiased one-px line in its colour, so the edge is smooth and
//   the seams between triangles never show (an opaque fill's only: over a translucent one the line
//   would draw a darker rim). Hard: its triangles alone, unantialiased, each px the fill's or not,
//   as AddRectFilled draws (a rectangle's two as AddRectFilled writes them: four vertices). Smooth:
//   each contour as AddConvexPolyFilled fills it, antialiased half a px either side of its edge (a
//   gradient's triangles as they are);
// - a hairline as ImGui's antialiased polyline;
// - a text's pieces in the faces rich_text draws them in (ImGuiBackend::text_faces), placed from
//   its anchor and turned there by its angle;
// - a picture on its quad, and a sprite batch's instances, each from its cell of the sheet.
//
// Each primitive's vertices go straight from canvas units to the screen, one affine a vertex: no
// copy of the geometry is made (canvas_prims_in_box would make one). Consecutive primitives with
// the same picture, or none (the font atlas: fills, lines and texts), are one draw command, which
// ImGui's draw list merges by itself; a picture's `sampling: nearest` asks the renderer for its
// nearest sampler around it (ImGuiPlatformIO's DrawCallback_SetSamplerNearest), and for the
// linear one again before anything else is drawn. Past 65,535 vertices ImGui starts a new vertex
// offset; a renderer without a base vertex (WebGL2) gets them as lists of their own
// (ImGuiVtxSplit, ImGuiOverlay), so a canvas of any size is drawn whole.
//
// The box is the document's px at the UI's size. The core maps the pointer (px from the box's top
// left, reported here, with a press's count and, for a fixed widget that asks, Delete or Backspace
// over the box) into canvas units, hit tests and runs the handlers; this file only lays out, draws
// and reports.

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/canvas.h>
#include <cvc/core/text.h>      // for_each_drawable: the characters a face draws
#include <cvc/gl/TouchScroll.h> // keepTouchDrag: a finger's drag on a canvas is the canvas's
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/gl/ariadne/ui_theme_imgui.h> // ui_color_rgba: the look's chart slots
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#ifdef CVC_ENABLE_IMGUI
#define IMGUI_DEFINE_MATH_OPERATORS // must precede imgui.h (imgui_internal asserts it)
#include <imgui.h>
#include <imgui_internal.h> // FindRenderedTextEnd, ImDrawListSharedData's white pixel
#endif

namespace cvc {
namespace gl {

#ifdef CVC_ENABLE_IMGUI
void reserve_label_width(const char *label, bool in_row); // ImGuiBackend.cpp, with the sliders
#endif

namespace ariadne = cvc::ariadne;

#ifdef CVC_ENABLE_IMGUI
namespace {

// A document's px at the UI's size (as ImGuiBackend.cpp's ui_px).
float px(float v) {
  const ImGuiStyle &s = ImGui::GetStyle();
  return v * s.FontScaleMain * s.FontScaleDpi;
}

// The UI's scale, never 0.
float ui_scale() {
  const float s = px(1.0f);
  return s > 0.0f ? s : 1.0f;
}

// Canvas units to the screen: the view's map into the box (document px), times the UI's scale,
// then the box's place.
struct ToScreen {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
  ImVec2 operator()(double x, double y) const {
    return ImVec2(static_cast<float>(a * x + c * y + e), static_cast<float>(b * x + d * y + f));
  }
};
ToScreen to_screen(const ariadne::CanvasAffine &m, float s, ImVec2 at) {
  ToScreen t;
  t.a = m.a * s;
  t.b = m.b * s;
  t.c = m.c * s;
  t.d = m.d * s;
  t.e = m.e * s + at.x;
  t.f = m.f * s + at.y;
  return t;
}

// The direction the map turns an angle's (radians) into (canvas.cpp's `turned`).
float turned(const ToScreen &t, double angle) {
  const double dx = std::cos(angle), dy = std::sin(angle);
  const double vx = t.a * dx + t.c * dy, vy = t.b * dx + t.d * dy;
  if (vx == 0.0 && vy == 0.0)
    return static_cast<float>(angle);
  return static_cast<float>(std::atan2(vy, vx));
}

ImTextureRef texture_ref(unsigned int tex) {
  return ImTextureRef(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)));
}

// The faces a text's styles draw with, as rich_text's (ImGuiBackend::text_faces): the font's own
// file for a style where it has one, else the nearest, what is left synthesized (bold drawn twice,
// italic slanted); code in the monospace font where there is one.
struct Face {
  ImFont *font = nullptr;
  bool bold = false, italic = false;
};
// A text's pieces as `f`'s font draws them, as ImGuiBackend.cpp's rich text has them
// (cvc::text::for_each_drawable): a character the face lacks is a box.
template <class Emit> void for_each_drawable(const Face &f, std::string_view t, Emit &&emit) {
  cvc::text::for_each_drawable(
      t,
      [&f](char32_t cp) {
        return cp <= IM_UNICODE_CODEPOINT_MAX && f.font->IsGlyphInFont(static_cast<ImWchar>(cp));
      },
      emit);
}
struct Faces {
  ImFont *own[4] = {nullptr, nullptr, nullptr, nullptr}; // by bold | italic
  ImFont *mono[4] = {nullptr, nullptr, nullptr, nullptr};

  Face of(unsigned style) const {
    constexpr unsigned kBold = ariadne::text_style::bold, kItalic = ariadne::text_style::italic;
    const unsigned st = style & (kBold | kItalic);
    ImFont *const *faces = (style & ariadne::text_style::code) && mono[0] ? mono : own;
    if (faces[st])
      return Face{faces[st], false, false};
    if (st == (kBold | kItalic) && faces[kBold])
      return Face{faces[kBold], false, true};
    if (st == (kBold | kItalic) && faces[kItalic])
      return Face{faces[kItalic], true, false};
    return Face{faces[0], (st & kBold) != 0, (st & kItalic) != 0};
  }
};

// A synthesized bold's second pass, px right of the first (rich_text's).
float bold_dx(float fs) { return std::max(1.0f, std::floor(fs / 14.0f)); }

// How wide `text` is in a face at fs screen px, as it is drawn: a character the face lacks is a box
// as wide as ImGui's fallback glyph.
float width_in(const Face &f, float fs, std::string_view text) {
  float w = f.bold ? bold_dx(fs) : 0.0f;
  for_each_drawable(f, text, [&](std::string_view s, char32_t) {
    w += f.font->CalcTextSizeA(fs, FLT_MAX, 0.0f, s.data(), s.data() + s.size()).x;
  });
  return w;
}

// Whether there is a font to measure a text of that size in.
bool measurable(float size_px) {
  return ImGui::GetCurrentContext() && ImGui::GetFont() && size_px > 0.0f;
}

// The clip rect ImGui's text drawing culls glyphs by, opened wide while a text that turns after is
// laid out: it is placed upright first and turned after, so what lies outside the box upright may
// lie inside it turned. Only the template header is changed, not the command: the renderer still
// clips the canvas's commands to its box. A command ImGui starts meanwhile (a new vertex offset
// past 65,535 vertices) copies the header, so it gets the box's clip rect back after.
struct OpenCulling {
  ImDrawList *dl;
  ImVec4 kept;
  int cmd0;
  bool on;
  OpenCulling(ImDrawList *d, bool turn)
      : dl(d), kept(d->_CmdHeader.ClipRect), cmd0(d->CmdBuffer.Size), on(turn) {
    if (on)
      dl->_CmdHeader.ClipRect = ImVec4(-FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX);
  }
  ~OpenCulling() {
    if (!on)
      return;
    dl->_CmdHeader.ClipRect = kept;
    for (int c = cmd0; c < dl->CmdBuffer.Size; ++c)
      if (dl->CmdBuffer[c].ClipRect.x == -FLT_MAX)
        dl->CmdBuffer[c].ClipRect = kept;
  }
  OpenCulling(const OpenCulling &) = delete;
  OpenCulling &operator=(const OpenCulling &) = delete;
};

// What drawing a canvas keeps while it draws: the draw list, the map, the sampler it last asked
// for, and the scratch points of a line.
struct Pen {
  ImDrawList *dl = nullptr;
  ToScreen to;
  float s = 1.0f;
  ImVec2 white;
  bool nearest = false; // the renderer samples pictures at the nearest texel now
  std::size_t samplers = 0, pictures = 0;
  std::vector<ImVec2> pts;
  std::vector<std::size_t> cuts;

  // The sampler `want` (nearest or not) before the next draw, asked of the renderer only when it
  // changes. Without a renderer that offers one (a test's bare context) nothing is asked.
  void sampler(bool want) {
    if (want == nearest)
      return;
    const ImGuiPlatformIO &pio = ImGui::GetPlatformIO();
    const ImDrawCallback cb =
        want ? pio.DrawCallback_SetSamplerNearest : pio.DrawCallback_SetSamplerLinear;
    nearest = want;
    if (cb) {
      dl->AddCallback(cb, nullptr);
      ++samplers;
    }
  }

  // A polyline of n points, in pieces of at most kLinePiece so that no one reserve passes 16-bit
  // indices (ImGui's antialiased line takes up to 3 vertices a point).
  void polyline(const ImVec2 *p, std::size_t n, ImU32 col, bool closed, float thick) {
    constexpr std::size_t kLinePiece = 16000;
    if (n < 2)
      return;
    if (n <= kLinePiece) {
      dl->AddPolyline(p, static_cast<int>(n), col, closed ? ImDrawFlags_Closed : ImDrawFlags_None,
                      thick);
      return;
    }
    for (std::size_t i = 0; i + 1 < n; i += kLinePiece - 1) {
      const std::size_t k = std::min(kLinePiece, n - i);
      dl->AddPolyline(p + i, static_cast<int>(k), col, ImDrawFlags_None, thick);
    }
    if (closed)
      dl->AddLine(p[n - 1], p[0], col, thick);
  }

  // An outline (a fill's edge or a hairline) as antialiased lines: its points within a hundredth
  // of a px of the last one kept dropped, and cut where it turns by more than 60deg. ImGui joins a
  // polyline's segments with a miter of up to ten half-widths, past the shape: a wide stroke's
  // fill has its pieces' outlines (each segment's quad, each join's wedge), which turn back on
  // themselves inside every curve and turn square where a quad's side meets its end, so drawn
  // whole they throw spikes and nubs. Cut, a corner's pieces meet end to end; a curve's turns are
  // small, so it keeps its joins (a miter under 60deg is at most 1.15 half-widths).
  void outline(std::vector<ImVec2> &p, ImU32 col, bool closed, float thick) {
    std::size_t n = 0;
    for (std::size_t k = 0; k < p.size(); ++k)
      if (n == 0 || ImLengthSqr(p[k] - p[n - 1]) > 1e-4f)
        p[n++] = p[k];
    if (closed && n > 2 && ImLengthSqr(p[n - 1] - p[0]) <= 1e-4f)
      --n;
    p.resize(n);
    if (n < 2)
      return;
    const auto sharp = [&](std::size_t k) { // the turn at point k, from k-1 to k+1
      const ImVec2 a = p[k] - p[(k + n - 1) % n], b = p[(k + 1) % n] - p[k];
      return ImDot(a, b) < 0.5f * std::sqrt(ImLengthSqr(a) * ImLengthSqr(b));
    };
    cuts.clear();
    for (std::size_t k = closed ? 0 : 1; k + (closed ? 0 : 1) < n; ++k)
      if (sharp(k))
        cuts.push_back(k);
    if (cuts.empty()) {
      polyline(p.data(), n, col, closed, thick);
      return;
    }
    if (closed) { // start at the first cut and come back to it, so every piece is open
      const std::size_t c0 = cuts[0];
      std::rotate(p.begin(), p.begin() + static_cast<std::ptrdiff_t>(c0), p.end());
      p.push_back(p[0]);
      for (std::size_t &c : cuts)
        c -= c0;
      cuts.push_back(n);
      n = p.size();
    }
    std::size_t from = 0;
    for (const std::size_t c : cuts) {
      if (c > from)
        polyline(p.data() + from, c - from + 1, col, false, thick);
      from = c;
    }
    if (from + 1 < n)
      polyline(p.data() + from, n - from, col, false, thick);
  }

  // A fixed widget's rectangle (CanvasEdge::Hard, CV8c): its two triangles as ImGui's
  // AddRectFilled writes one, four vertices and six indices, the shared diagonal kept, so it covers
  // the same px in the same colours. False where the fill is anything else (more triangles, or two
  // that are not one rectangle's corners in one colour a corner).
  bool rect(const ariadne::CanvasFill &f, ImU32 flat) {
    if (f.xy.size() != 12 || f.contours.size() != 1 || f.contours[0].size() != 8)
      return false;
    const std::vector<float> &c = f.contours[0];
    float x0 = c[0], x1 = c[0], y0 = c[1], y1 = c[1];
    for (std::size_t k = 0; k < 4; ++k) {
      x0 = std::min(x0, c[2 * k]);
      x1 = std::max(x1, c[2 * k]);
      y0 = std::min(y0, c[2 * k + 1]);
      y1 = std::max(y1, c[2 * k + 1]);
    }
    // Each vertex one of the corners (x0|x1, y0|y1): its corner's number, its colour the corner's.
    int corner[6];
    ImU32 col[4] = {0, 0, 0, 0};
    bool seen[4] = {false, false, false, false};
    for (std::size_t v = 0; v < 6; ++v) {
      const float x = f.xy[2 * v], y = f.xy[2 * v + 1];
      if ((x != x0 && x != x1) || (y != y0 && y != y1))
        return false;
      const int k = (x == x0 ? 0 : 1) + (y == y0 ? 0 : 2);
      const ImU32 cv = v < f.rgba.size() ? f.rgba[v] : flat;
      if (seen[k] && col[k] != cv)
        return false;
      seen[k] = true;
      col[k] = cv;
      corner[v] = k;
    }
    if (!(seen[0] && seen[1] && seen[2] && seen[3]) || x0 == x1 || y0 == y1)
      return false;
    // The diagonal: the two corners both triangles hold; then each triangle's third.
    int diag[2], nd = 0, third[2] = {-1, -1};
    for (int a = 0; a < 3; ++a) {
      bool both = false;
      for (int b = 3; b < 6; ++b)
        both = both || corner[a] == corner[b];
      if (both && nd < 2)
        diag[nd++] = corner[a];
      else
        third[0] = corner[a];
    }
    for (int b = 3; b < 6; ++b)
      if (nd == 2 && corner[b] != diag[0] && corner[b] != diag[1])
        third[1] = corner[b];
    if (nd != 2 || third[0] < 0 || third[1] < 0 || third[0] == third[1])
      return false;
    const int order[4] = {diag[0], third[0], diag[1], third[1]};
    dl->PrimReserve(6, 4);
    const ImDrawIdx i0 = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    for (const int k : order)
      dl->PrimWriteVtx(to(k & 1 ? x1 : x0, k & 2 ? y1 : y0), white, col[k]);
    const ImDrawIdx idx[6] = {0, 1, 2, 0, 2, 3};
    for (const ImDrawIdx i : idx)
      dl->PrimWriteIdx(static_cast<ImDrawIdx>(i0 + i));
    return true;
  }

  void fill(const ariadne::CanvasFill &f) {
    const ImU32 flat = ariadne::canvas_pack(f.color);
    // A fixed widget's mark or outline (CanvasEdge::Smooth, CV8b): each contour as ImGui fills a
    // convex polygon, antialiased within half a px either side of the edge, its points turned
    // clockwise (y down) where they run the other way.
    if (f.edge == ariadne::CanvasEdge::Smooth && !f.gradient) { // a flat fill's rgba is its colour
      for (const std::vector<float> &c : f.contours) {
        const std::size_t n = c.size() / 2;
        if (n < 3)
          continue;
        pts.resize(n);
        double area = 0.0;
        for (std::size_t k = 0; k < n; ++k)
          pts[k] = to(c[2 * k], c[2 * k + 1]);
        for (std::size_t k = 0; k < n; ++k) {
          const ImVec2 &a = pts[k], &b = pts[(k + 1) % n];
          area += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
        }
        if (area < 0.0)
          std::reverse(pts.begin(), pts.end());
        dl->AddConvexPolyFilled(pts.data(), static_cast<int>(n), flat);
      }
      return;
    }
    if (f.edge == ariadne::CanvasEdge::Hard && rect(f, flat))
      return;
    // The triangles: a chunk a reserve, each under 65,536 vertices (ImGui moves to a new vertex
    // offset between reserves where one would pass it).
    constexpr std::size_t kChunk = 8192; // triangles
    const std::size_t verts = f.xy.size() / 2, tris = verts / 3;
    for (std::size_t t0 = 0; t0 < tris; t0 += kChunk) {
      const std::size_t n = std::min(kChunk, tris - t0);
      dl->PrimReserve(static_cast<int>(3 * n), static_cast<int>(3 * n));
      for (std::size_t v = 3 * t0; v < 3 * (t0 + n); ++v) {
        const ImU32 col = v < f.rgba.size() ? f.rgba[v] : flat;
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(dl->_VtxCurrentIdx));
        dl->PrimWriteVtx(to(f.xy[2 * v], f.xy[2 * v + 1]), white, col);
      }
    }
    // The edge: an opaque fill's outlines as antialiased one-px lines in its colour (a gradient's
    // segment by segment, in pieces each in the colour at its middle); none on a fixed widget's,
    // whose triangles (CanvasEdge::Hard) cover each px or not, as AddRectFilled's did.
    if (f.edge != ariadne::CanvasEdge::Line || !(dl->Flags & ImDrawListFlags_AntiAliasedFill))
      return;
    for (const std::vector<float> &c : f.contours) {
      const std::size_t n = c.size() / 2;
      if (n < 2)
        continue;
      pts.resize(n);
      for (std::size_t k = 0; k < n; ++k)
        pts[k] = to(c[2 * k], c[2 * k + 1]);
      if (!f.gradient) {
        if (f.color.a >= 1.0f)
          outline(pts, flat, true, 1.0f);
        continue;
      }
      const auto t_at = [&](std::size_t i) {
        return f.gt[0] * c[2 * i] + f.gt[1] * c[2 * i + 1] + f.gt[2];
      };
      for (std::size_t k = 0; k < n; ++k) {
        const std::size_t j = (k + 1) % n;
        // A segment along the gradient changes colour along its length: in pieces, each in the
        // colour at its middle, each at most a 64th of the gradient's run.
        const double t0 = t_at(k), t1 = t_at(j);
        const int m = std::clamp(static_cast<int>(std::ceil(std::fabs(t1 - t0) * 64.0)), 1, 64);
        for (int q = 0; q < m; ++q) {
          const ariadne::CanvasColor at = ariadne::canvas_gradient_color(
              f.grad, static_cast<float>(t0 + (t1 - t0) * (q + 0.5) / m));
          if (at.a >= 1.0f)
            dl->AddLine(ImLerp(pts[k], pts[j], static_cast<float>(q) / m),
                        ImLerp(pts[k], pts[j], static_cast<float>(q + 1) / m),
                        ariadne::canvas_pack(at), 1.0f);
        }
      }
    }
  }

  void stroke(const ariadne::CanvasStroke &st) {
    const std::size_t n = st.xy.size() / 2;
    if (n < 2 || (st.rgba & IM_COL32_A_MASK) == 0)
      return;
    pts.resize(n);
    for (std::size_t k = 0; k < n; ++k)
      pts[k] = to(st.xy[2 * k], st.xy[2 * k + 1]);
    outline(pts, st.rgba, st.closed, std::max(1.0f, st.width_px * s));
  }

  // A text's pieces from its anchor: each piece upright where the layout put it (its em box's top
  // left, from the box's), its glyphs on the line's baseline 0.8 em down, then the whole text
  // turned about the anchor.
  void text(const ariadne::CanvasText &t, const Faces &faces) {
    if (t.pieces.empty())
      return;
    const ImVec2 at = to(t.x, t.y);
    const float angle = turned(to, t.angle);
    const bool turn = std::fabs(angle) > 1e-6f;
    const int vtx0 = dl->VtxBuffer.Size;
    const ImU32 code_bg = ImGui::GetColorU32(ImGuiCol_FrameBg);
    {
      OpenCulling open(dl, turn);
      for (const ariadne::CanvasTextPiece &p : t.pieces) {
        if ((p.rgba & IM_COL32_A_MASK) == 0 || p.text.empty())
          continue;
        const Face f = faces.of(p.style);
        const float fs = std::max(p.size_px * s, 1.0f);
        const ImFontBaked *baked = f.font->GetFontBaked(fs);
        const float ascent = baked ? baked->Ascent : 0.8f * fs;
        const float x0 = at.x + (t.box_x + p.x) * s;
        const float top = at.y + (t.box_y + p.y) * s;
        const float base_y = top + 0.8f * fs;  // the line's baseline
        const float glyph_y = base_y - ascent; // where ImGui puts the face's top
        if (p.style & ariadne::text_style::code) {
          const float pad = std::max(1.0f, std::floor(fs * 0.15f));
          dl->AddRectFilled(ImVec2(x0 - pad, at.y + (t.box_y + p.line_y) * s),
                            ImVec2(x0 + p.w * s + pad, at.y + (t.box_y + p.line_y + p.line_h) * s),
                            code_bg, pad);
        }
        const int gv0 = dl->VtxBuffer.Size;
        float x = x0;
        for_each_drawable(f, p.text, [&](std::string_view sv, char32_t missing) {
          const char *b = sv.data(), *e = sv.data() + sv.size();
          const float w = f.font->CalcTextSizeA(fs, FLT_MAX, 0.0f, b, e).x;
          if (missing == 0) {
            dl->AddText(f.font, fs, ImVec2(x, glyph_y), p.rgba, b, e);
            if (f.bold)
              dl->AddText(f.font, fs, ImVec2(x + bold_dx(fs), glyph_y), p.rgba, b, e);
          } else { // a box from the x-height's top to the baseline (rich_text's)
            const float in = std::max(1.0f, std::floor(w * 0.15f));
            dl->AddRect(ImVec2(std::round(x + in), std::round(base_y - 0.7f * ascent)),
                        ImVec2(std::round(x + w - in), std::round(base_y)), p.rgba, 0.0f, 0,
                        std::max(1.0f, std::floor(fs / 14.0f)));
          }
          x += w;
        });
        if (f.italic) // lean the glyphs right about the baseline
          for (int v = gv0; v < dl->VtxBuffer.Size; ++v)
            dl->VtxBuffer[v].pos.x += (base_y - dl->VtxBuffer[v].pos.y) * 0.2f;
        if (p.link >= 0 || (p.style & ariadne::text_style::underline)) {
          const float uy = std::floor(base_y + std::max(1.0f, fs / 12.0f));
          dl->AddLine(ImVec2(x0, uy), ImVec2(x0 + p.w * s, uy), p.rgba, 1.0f);
        }
      }
    }
    if (!turn)
      return;
    // Turned about the anchor: from x toward y (clockwise on the screen), as the core hit tests it.
    // The vertices written since vtx0 are the text's, whatever vertex offset ImGui moved to.
    const float c = std::cos(angle), sn = std::sin(angle);
    for (int v = vtx0; v < dl->VtxBuffer.Size; ++v) {
      ImVec2 &q = dl->VtxBuffer[v].pos;
      const float dx = q.x - at.x, dy = q.y - at.y;
      q = ImVec2(at.x + c * dx - sn * dy, at.y + sn * dx + c * dy);
    }
  }
};

// The background (spec §10.2's), filling the box: its colour, then its picture.
void paint_background(ImDrawList *dl, const ariadne::Backdrop &bd, unsigned int tex, int W, int H,
                      ImVec2 mn, ImVec2 mx) {
  if (bd.has_fill)
    dl->AddRectFilled(mn, mx,
                      ImGui::GetColorU32(ImVec4(bd.fill[0], bd.fill[1], bd.fill[2],
                                                std::clamp(bd.opacity, 0.0f, 1.0f))));
  if (tex == 0 || W <= 0 || H <= 0)
    return;
  const float rw = mx.x - mn.x, rh = mx.y - mn.y;
  ImVec2 p0 = mn, p1 = mx, uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
  if (bd.fit == ariadne::ImageFit::Cover) { // the middle of the picture, the box filled
    const float k = std::max(rw / W, rh / H);
    const float u = std::min(1.0f, rw / (W * k)), v = std::min(1.0f, rh / (H * k));
    uv0 = ImVec2((1.0f - u) * 0.5f, (1.0f - v) * 0.5f);
    uv1 = ImVec2(uv0.x + u, uv0.y + v);
  } else if (bd.fit == ariadne::ImageFit::Contain) { // all of the picture, centred
    const float k = std::min(rw / W, rh / H);
    const ImVec2 size(W * k, H * k);
    p0 = ImVec2(mn.x + (rw - size.x) * 0.5f, mn.y + (rh - size.y) * 0.5f);
    p1 = ImVec2(p0.x + size.x, p0.y + size.y);
  }
  const int alpha = std::clamp(static_cast<int>(bd.opacity * 255.0f + 0.5f), 0, 255);
  dl->AddImage(texture_ref(tex), p0, p1, uv0, uv1, IM_COL32(255, 255, 255, alpha));
}

} // namespace
#endif

unsigned int ImGuiBackend::canvas_texture(const char *name, int &W, int &H) {
#ifdef CVC_ENABLE_IMGUI
  return image_texture(name, W, H);
#else
  (void)name;
  W = H = 0;
  return 0;
#endif
}

std::array<float, 2> ImGuiBackend::measure_text(const std::string &text, float size_px) const {
#ifdef CVC_ENABLE_IMGUI
  if (measurable(size_px)) { // the current font: a plain text's own face, its others not looked up
    const float s = ui_scale();
    return {width_in(Face{ImGui::GetFont(), false, false}, size_px * s, text) / s, size_px};
  }
  return ariadne::canvas_measure_default(text, size_px);
#else
  return Backend::measure_text(text, size_px);
#endif
}

std::array<float, 2> ImGuiBackend::measure_styled_text(const std::string &text, float size_px,
                                                       unsigned style) const {
#ifdef CVC_ENABLE_IMGUI
  if (measurable(size_px)) { // as the canvas draws it, in document px
    const float s = ui_scale();
    Faces faces;
    text_faces(faces.own, faces.mono);
    return {width_in(faces.of(style), size_px * s, text) / s, size_px};
  }
  return ariadne::canvas_measure_default(text, size_px);
#else
  return Backend::measure_styled_text(text, size_px, style);
#endif
}

float ImGuiBackend::canvas_text_size() const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext() && ImGui::GetFont() && ImGui::GetFontSize() > 0.0f)
    return ImGui::GetFontSize() / ui_scale(); // the UI font's, in the document's px
#endif
  return Backend::canvas_text_size();
}

void ImGuiBackend::text_rgb(float rgb[3]) const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext()) {
    const ImVec4 &c = ImGui::GetStyle().Colors[ImGuiCol_Text];
    rgb[0] = c.x;
    rgb[1] = c.y;
    rgb[2] = c.z;
    return;
  }
#endif
  Backend::text_rgb(rgb);
}

// The style's colours for the roles a fixed widget draws with (CV8a: a chart's, a plot's), which
// the look gave it, and the chart slots: the look's c0 to c7 (docs/roadmap/ARIADNE_THEMES.md 5.2);
// with no look yet, ui_theme.h's set for the window's luminance.
bool ImGuiBackend::ui_rgba(ariadne::UiRole role, float rgba[4]) const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext()) {
    const ImVec4 *cs = ImGui::GetStyle().Colors;
    const auto set = [&](const ImVec4 &c) {
      rgba[0] = c.x, rgba[1] = c.y, rgba[2] = c.z, rgba[3] = c.w;
      return true;
    };
    using ariadne::UiRole;
    switch (role) {
    case UiRole::text:
      return set(cs[ImGuiCol_Text]);
    case UiRole::muted:
      return set(cs[ImGuiCol_TextDisabled]);
    case UiRole::border:
      return set(cs[ImGuiCol_Border]);
    case UiRole::control:
      return set(cs[ImGuiCol_FrameBg]);
    case UiRole::background:
    case UiRole::surface:
      return set(cs[ImGuiCol_WindowBg]);
    case UiRole::raised:
      return set(cs[ImGuiCol_PopupBg]);
    default:
      break;
    }
    const int slot = static_cast<int>(role) - static_cast<int>(UiRole::c0);
    if (slot >= 0 && slot < 8) {
      if (m_look) {
        ui_color_rgba(m_look->role(role), rgba);
        return true;
      }
      const ImVec4 &bg = cs[ImGuiCol_WindowBg];
      const bool light = 0.2126f * bg.x + 0.7152f * bg.y + 0.0722f * bg.z > 0.5f;
      const unsigned c = (light ? ariadne::kUiSlotsLight : ariadne::kUiSlotsDark)[slot];
      return set(ImVec4(((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f,
                        (c & 0xff) / 255.0f, 1.0f));
    }
    return false;
  }
#endif
  return Backend::ui_rgba(role, rgba);
}

// A plot's line is ImGui's own, which a look sets from c0 or its `imgui:` entry and the `default`
// look leaves as the host has it (imgui_style_for_look).
bool ImGuiBackend::plot_rgba(bool hovered, float rgba[4]) const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext()) {
    const ImVec4 &c =
        ImGui::GetStyle().Colors[hovered ? ImGuiCol_PlotLinesHovered : ImGuiCol_PlotLines];
    rgba[0] = c.x, rgba[1] = c.y, rgba[2] = c.z, rgba[3] = c.w;
    return true;
  }
#endif
  return Backend::plot_rgba(hovered, rgba);
}

float ImGuiBackend::control_rounding() const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext())
    return ImGui::GetStyle().FrameRounding / ui_scale();
#endif
  return Backend::control_rounding();
}

ariadne::CanvasEvent ImGuiBackend::canvas(const char *label, const ariadne::CanvasSpec &spec) {
#ifdef CVC_ENABLE_IMGUI
  ariadne::CanvasEvent ev;
  m_canvasDraw = CanvasDrawStats{};
  const char *end = label ? ImGui::FindRenderedTextEnd(label) : label;
  const bool labelled = label && end != label;
  // A fixed widget's label beside it (CV8a: a plot's): the box fills the line but leaves the
  // label's width, as a slider does, and the label follows it.
  const bool beside = labelled && spec.label_beside;
  if (labelled && !beside)
    ImGui::TextUnformatted(label, end);
  if (beside)
    reserve_label_width(label, in_flow_row());
  const auto finish = [&] {
    ImGui::PopID();
    if (beside) {
      const ImGuiLastItemData box = ImGui::GetCurrentContext()->LastItemData;
      ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
      ImGui::AlignTextToFramePadding(); // on the line a slider's label is on
      ImGui::TextUnformatted(label, end);
      // One item, as a slider and its label are: a tooltip set next is for the pointer on either.
      ImGuiLastItemData &item = ImGui::GetCurrentContext()->LastItemData;
      const ImRect text = item.Rect;
      item = box;
      item.Rect.Add(text);
      if (ImGui::IsMouseHoveringRect(item.Rect.Min, item.Rect.Max))
        item.StatusFlags |= ImGuiItemStatusFlags_HoveredRect;
    }
  };
  // Its id: spec.id where its label is computed (a chart's or a plot's title), so a title that
  // changes keeps a press under way.
  ImGui::PushID(!spec.id.empty() ? spec.id.c_str() : label ? label : "canvas");

  // The box: its size at the UI's, or (fill:) the line's width by a share of the room left below
  // it, as a viewport's (a window that fits its content has no room to share: the size, there).
  const float s = ui_scale();
  float bw = std::max(spec.w, 1.0f) * s, bh = std::max(spec.h, 1.0f) * s;
  if (spec.fill > 0.0) {
    const float below = room_below();
    if (below >= 0.0f) {
      bw = std::max(ImGui::GetContentRegionAvail().x, px(32.0f));
      bh = std::max(std::floor(below * static_cast<float>(std::min(spec.fill, 1.0))), px(32.0f));
    }
  }
  // A fixed widget's (CV8a): the line's width, less a label beside it; in a window that fits its
  // content (no width of its own to give) the authored width, as fill:'s.
  if (spec.line_width && beside)
    bw = std::max(ImGui::CalcItemWidth(), 1.0f);
  else if (spec.line_width && room_below() >= 0.0f)
    bw = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
  const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + bw, p0.y + bh);
  const bool pressed = ImGui::InvisibleButton("##canvas", ImVec2(bw, bh));

  // The pointer, in the box's document px. A click is a tap: a press and a release over the box
  // with the pointer not dragged past ImGui's threshold (a drag is the drag handlers').
  const ImGuiIO &io = ImGui::GetIO();
  const float slop = io.MouseDragThreshold;
  const bool tap = io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] <= slop * slop;
  ev.box_w = bw / s;
  ev.box_h = bh / s;
  ev.hovered = ImGui::IsItemHovered();
  ev.x = (io.MousePos.x - p0.x) / s;
  ev.y = (io.MousePos.y - p0.y) / s;
  ev.clicked = pressed && tap;
  ev.drag_started = ImGui::IsItemActivated();
  ev.dragging = ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
  ev.drag_ended = ImGui::IsItemDeactivated();
  ev.held = ImGui::IsItemActive();
  const ImVec2 drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
  ev.dx = drag.x / s;
  ev.dy = drag.y / s;
  ev.button = ImGui::IsMouseDown(ImGuiMouseButton_Left) || ev.clicked || ev.drag_ended ? 1 : 0;
  // CV8c: the press's count (2: a double-click, within ImGui's time and distance), and a fixed
  // widget's Delete or Backspace with the pointer over it, while its window has the focus and no
  // field takes the keyboard: a key typed for another window, or for the application in front, is
  // not its. In no window of Ariadne's it is the main view's, which has the focus when ImGui has no
  // focused window (focus_main_view).
  ev.clicks = ev.drag_started ? io.MouseClickedCount[ImGuiMouseButton_Left] : 0;
  const bool window_has_focus =
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) ||
      (m_windowStylePushes.empty() && ImGui::GetCurrentContext()->NavWindow == nullptr);
  if (spec.hover_keys && ev.hovered && window_has_focus && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false))
      ev.key = "Delete";
    else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false))
      ev.key = "Backspace";
  }
  ev.input = true; // prims_for gets this whole event
  // The wheel over a box that takes it is its own: its window does not scroll with it.
  if (spec.takes_wheel && ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY))
    ev.wheel = io.MouseWheel;
  if (spec.interactive)
    keepTouchDrag();

  if (ImGui::IsItemVisible()) { // else scrolled out of its window's view: nothing to draw
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (spec.prims_for) { // a fixed widget's prims (CV8a), for this box and this pointer
      ariadne::CanvasSpec fixed = spec;
      fixed.prims = spec.prims_for(ev, fixed.revision);
      draw_canvas_on(dl, fixed, p0.x, p0.y, p1.x, p1.y, s);
    } else {
      draw_canvas_on(dl, spec, p0.x, p0.y, p1.x, p1.y, s);
    }
    // The frame a control beside its label has: a look's control_border, none in ImGui's styles.
    if (spec.label_beside)
      ImGui::RenderFrameBorder(p0, p1, ImGui::GetStyle().FrameRounding);
  }
  finish();
  return ev;
#else
  return Backend::canvas(label, spec);
#endif
}

void ImGuiBackend::draw_canvas_on(ImDrawList *dl, const ariadne::CanvasSpec &spec, float x0,
                                  float y0, float x1, float y1, float s) {
#ifdef CVC_ENABLE_IMGUI
  m_canvasDraw = CanvasDrawStats{};
  const ImVec2 p0(x0, y0), p1(x1, y1);
  const float bw = x1 - x0, bh = y1 - y0;
  const int cmd0 = dl->CmdBuffer.Size, vtx0 = dl->VtxBuffer.Size, idx0 = dl->IdxBuffer.Size;
  // The box, and as far past it as the drawing may reach (CV8b: a heatmap's picked cell's outline).
  const float bleed = std::max(spec.bleed, 0.0f) * s;
  dl->PushClipRect(ImVec2(p0.x - bleed, p0.y - bleed), ImVec2(p1.x + bleed, p1.y + bleed), true);
  if (spec.has_background) {
    int W = 0, H = 0;
    const unsigned int tex =
        spec.background.image.empty() ? 0u : canvas_texture(spec.background.image.c_str(), W, H);
    paint_background(dl, spec.background, tex, W, H, p0, p1);
  }

  Pen pen;
  pen.dl = dl;
  pen.s = s;
  pen.to = to_screen(spec.map_for(bw / s, bh / s), s, p0);
  pen.white = dl->_Data->TexUvWhitePixel;
  Faces faces;
  text_faces(faces.own, faces.mono);
  std::size_t prims = 0;
  // A picture's texture and size by its src, looked up once a canvas (a sheet's sprites share it).
  struct Tex {
    std::string src;
    unsigned int tex = 0;
    int w = 0, h = 0;
  };
  std::vector<Tex> texs;
  const auto texture_of = [&](const std::string &src) -> const Tex * {
    for (const Tex &t : texs)
      if (t.src == src)
        return t.tex ? &t : nullptr;
    Tex t;
    t.src = src;
    const auto it = spec.pictures.find(src);
    if (it != spec.pictures.end() && !it->second.empty())
      t.tex = canvas_texture(it->second.c_str(), t.w, t.h);
    if (t.w <= 0 || t.h <= 0)
      t.tex = 0;
    texs.push_back(t);
    return texs.back().tex ? &texs.back() : nullptr;
  };

  const std::size_t nprims = spec.prims ? spec.prims->size() : 0;
  bool boxed = false; // the clip is the box alone (CanvasPrim::clip_to_box), not the box and bleed
  for (std::size_t pi = 0; pi < nprims; ++pi) {
    const ariadne::CanvasPrim &p = (*spec.prims)[pi];
    if (bleed > 0.0f && p.clip_to_box != boxed) {
      boxed = p.clip_to_box;
      const float g = boxed ? 0.0f : bleed;
      dl->PopClipRect();
      dl->PushClipRect(ImVec2(p0.x - g, p0.y - g), ImVec2(p1.x + g, p1.y + g), true);
    }
    if (const auto *f = std::get_if<ariadne::CanvasFill>(&p.what)) {
      pen.sampler(false);
      pen.fill(*f);
    } else if (const auto *st = std::get_if<ariadne::CanvasStroke>(&p.what)) {
      pen.sampler(false);
      pen.stroke(*st);
    } else if (const auto *t = std::get_if<ariadne::CanvasText>(&p.what)) {
      pen.sampler(false);
      pen.text(*t, faces);
    } else if (const auto *im = std::get_if<ariadne::CanvasImage>(&p.what)) {
      const Tex *tx = texture_of(im->image);
      if (!tx || !(im->opacity > 0.0f)) // still loading, or failed (status: says which)
        continue;
      ariadne::CanvasImage q = *im;
      for (int k = 0; k < 4; ++k) {
        const ImVec2 v = pen.to(im->quad[2 * k], im->quad[2 * k + 1]);
        q.quad[2 * k] = v.x;
        q.quad[2 * k + 1] = v.y;
      }
      q = ariadne::canvas_image_placed(q, tx->w, tx->h);
      pen.sampler(im->nearest);
      const int alpha = std::clamp(static_cast<int>(im->opacity * 255.0f + 0.5f), 0, 255);
      dl->AddImageQuad(texture_ref(tx->tex), ImVec2(q.quad[0], q.quad[1]),
                       ImVec2(q.quad[2], q.quad[3]), ImVec2(q.quad[4], q.quad[5]),
                       ImVec2(q.quad[6], q.quad[7]), ImVec2(q.uv[0], q.uv[1]),
                       ImVec2(q.uv[2], q.uv[3]), ImVec2(q.uv[4], q.uv[5]), ImVec2(q.uv[6], q.uv[7]),
                       IM_COL32(255, 255, 255, alpha));
      ++pen.pictures;
    } else if (const auto *sp = std::get_if<ariadne::CanvasSprites>(&p.what)) {
      const Tex *tx = texture_of(sp->image);
      const std::size_t n = sp->quads.size() / 8;
      if (!tx || n == 0)
        continue;
      pen.sampler(sp->nearest);
      dl->PushTexture(texture_ref(tx->tex));
      // Every instance from its cell of the sheet, a chunk a reserve (each under 65,536 vertices).
      constexpr std::size_t kChunk = 8192; // instances
      float uv[8];
      for (std::size_t i0 = 0; i0 < n; i0 += kChunk) {
        const std::size_t k = std::min(kChunk, n - i0);
        dl->PrimReserve(static_cast<int>(6 * k), static_cast<int>(4 * k));
        std::size_t drawn = 0;
        for (std::size_t i = i0; i < i0 + k; ++i) {
          const float a = i < sp->alphas.size() ? sp->alphas[i] : 1.0f;
          if (!(a > 0.0f) || !ariadne::canvas_sprite_uv(*sp, i, tx->w, tx->h, uv))
            continue;
          const float *qd = &sp->quads[8 * i];
          const ImU32 col =
              IM_COL32(255, 255, 255, std::clamp(static_cast<int>(a * 255.0f + 0.5f), 0, 255));
          dl->PrimQuadUV(pen.to(qd[0], qd[1]), pen.to(qd[2], qd[3]), pen.to(qd[4], qd[5]),
                         pen.to(qd[6], qd[7]), ImVec2(uv[0], uv[1]), ImVec2(uv[2], uv[3]),
                         ImVec2(uv[4], uv[5]), ImVec2(uv[6], uv[7]), col);
          ++drawn;
        }
        if (drawn < k)
          dl->PrimUnreserve(static_cast<int>(6 * (k - drawn)), static_cast<int>(4 * (k - drawn)));
      }
      dl->PopTexture();
      ++pen.pictures;
    } else {
      continue;
    }
    ++prims;
  }
  pen.sampler(false); // linear again for what follows the canvas
  dl->PopClipRect();

  // What it cost: the vertices and indices written, and the draw commands that hold them.
  CanvasDrawStats &st = m_canvasDraw;
  st.prims = prims;
  st.vertices = static_cast<std::size_t>(dl->VtxBuffer.Size - vtx0);
  st.indices = static_cast<std::size_t>(dl->IdxBuffer.Size - idx0);
  st.samplers = pen.samplers;
  st.pictures = pen.pictures;
  for (int c = std::max(cmd0 - 1, 0); c < dl->CmdBuffer.Size; ++c) {
    const ImDrawCmd &cmd = dl->CmdBuffer[c];
    if (!cmd.UserCallback && cmd.ElemCount > 0 &&
        cmd.IdxOffset + cmd.ElemCount > static_cast<unsigned int>(idx0))
      ++st.draw_calls;
  }
#else
  (void)dl, (void)spec, (void)x0, (void)y0, (void)x1, (void)y1, (void)s;
#endif
}

// ARIADNE_CANVAS.md 5.1 the main window: the display, in the document's px (the UI's scale off),
// and the pointer (SDL's and the browser's window coordinates, as ImGui's) at the UI's scale.
std::array<float, 4> ImGuiBackend::main_window_area() const {
#ifdef CVC_ENABLE_IMGUI
  if (!ImGui::GetCurrentContext())
    return {0.0f, 0.0f, 1.0f, 1.0f};
  const ImGuiIO &io = ImGui::GetIO();
  const float s = ui_scale();
  return {std::max(io.DisplaySize.x, 0.0f) / s, std::max(io.DisplaySize.y, 0.0f) / s, s, s};
#else
  return Backend::main_window_area();
#endif
}

void ImGuiBackend::draw_main_canvas(const ariadne::CanvasSpec &spec) {
#ifdef CVC_ENABLE_IMGUI
  m_canvasDraw = CanvasDrawStats{};
  const ImGuiIO &io = ImGui::GetIO();
  if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
    draw_canvas_on(ImGui::GetBackgroundDrawList(), spec, 0.0f, 0.0f, io.DisplaySize.x,
                   io.DisplaySize.y, ui_scale());
#else
  (void)spec;
#endif
}

} // namespace gl
} // namespace cvc
