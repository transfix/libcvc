// A canvas's coverage rasterizer (docs/roadmap/ARIADNE_CANVAS.md 4.3, CV1): the primitives of
// canvas_prims_in_box drawn into RGBA8 pixels with no GL, for a terminal's picture (CV3) and the
// tests' goldens. Each fill is drawn from its outline under its rule: 16 sub-scanlines a pixel row,
// each span's coverage exact across, so overlapping pieces (a stroke's) and holes come out right.
#include "canvas_internal.h"

#include <algorithm>
#include <cmath>
#include <cvc/ariadne/canvas.h>
#include <string>
#include <variant>

namespace cvc {
namespace ariadne {

using namespace canvas_detail;

namespace {

constexpr int kSub = 16;
constexpr int kMaxSide = canvas_raster_side;
// What one rasterization may spend: edges visited a sub-scanline, pixels composited.
constexpr std::size_t kRasterWork = std::size_t(1) << 27;

struct REdge {
  double x0, y0, x1, y1, dxdy;
  int w;
};

struct Crossing {
  double x;
  int w;
};

CanvasColor unpack(std::uint32_t c) {
  return {static_cast<float>(c & 0xff) / 255.0f, static_cast<float>((c >> 8) & 0xff) / 255.0f,
          static_cast<float>((c >> 16) & 0xff) / 255.0f,
          static_cast<float>((c >> 24) & 0xff) / 255.0f};
}

class Raster {
public:
  Raster(int w, int h, const CanvasColor &bg)
      : w_(w), h_(h), buf_(static_cast<std::size_t>(w) * h * 4) {
    for (std::size_t i = 0; i < buf_.size(); i += 4) {
      buf_[i] = bg.r * bg.a;
      buf_[i + 1] = bg.g * bg.a;
      buf_[i + 2] = bg.b * bg.a;
      buf_[i + 3] = bg.a;
    }
  }

  // Fills the outlines under `rule`, each pixel's colour from `paint(x, y)`. False when the work
  // runs out.
  template <class Paint>
  bool fill(const std::vector<std::vector<float>> &outlines, CanvasRule rule, Paint paint) {
    edges_.clear();
    double xmin = 1e300, xmax = -1e300, ymin = 1e300, ymax = -1e300;
    for (const std::vector<float> &o : outlines) {
      const std::size_t n = o.size() / 2;
      for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = (i + 1) % n;
        const double ax = o[2 * i], ay = o[2 * i + 1], bx = o[2 * j], by = o[2 * j + 1];
        if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(bx) || !std::isfinite(by))
          continue;
        if (ay == by)
          continue;
        REdge e;
        if (ay < by)
          e = {ax, ay, bx, by, 0.0, 1};
        else
          e = {bx, by, ax, ay, 0.0, -1};
        e.dxdy = (e.x1 - e.x0) / (e.y1 - e.y0);
        edges_.push_back(e);
        xmin = std::min({xmin, ax, bx});
        xmax = std::max({xmax, ax, bx});
        ymin = std::min({ymin, ay, by});
        ymax = std::max({ymax, ay, by});
      }
    }
    if (edges_.empty())
      return true;
    const int bx0 = static_cast<int>(std::max(0.0, std::floor(xmin)));
    const int bx1 = static_cast<int>(std::min(static_cast<double>(w_ - 1), std::floor(xmax)));
    const int by0 = static_cast<int>(std::max(0.0, std::floor(ymin)));
    const int by1 = static_cast<int>(std::min(static_cast<double>(h_ - 1), std::ceil(ymax) - 1.0));
    if (bx0 > bx1 || by0 > by1)
      return true;
    std::sort(edges_.begin(), edges_.end(),
              [](const REdge &a, const REdge &b) { return a.y0 < b.y0; });
    const int span = bx1 - bx0 + 1;
    cov_.assign(static_cast<std::size_t>(span), 0.0f);
    delta_.assign(static_cast<std::size_t>(span) + 1, 0.0f);
    active_.clear();
    std::size_t next = 0;
    const double lo = bx0, hi = bx1 + 1.0;
    constexpr float wt = 1.0f / kSub;
    const auto add_span = [&](double xa, double xb) {
      xa = std::max(xa, lo);
      xb = std::min(xb, hi);
      if (!(xb > xa))
        return;
      const int ia = static_cast<int>(std::floor(xa)), ib = static_cast<int>(std::floor(xb));
      if (ia == ib) {
        cov_[static_cast<std::size_t>(ia - bx0)] += static_cast<float>(xb - xa) * wt;
        return;
      }
      cov_[static_cast<std::size_t>(ia - bx0)] += static_cast<float>(ia + 1 - xa) * wt;
      delta_[static_cast<std::size_t>(ia + 1 - bx0)] += wt;
      delta_[static_cast<std::size_t>(ib - bx0)] -= wt;
      if (ib <= bx1)
        cov_[static_cast<std::size_t>(ib - bx0)] += static_cast<float>(xb - ib) * wt;
    };
    for (int row = by0; row <= by1; ++row) {
      active_.erase(std::remove_if(active_.begin(), active_.end(),
                                   [&](const REdge *e) { return e->y1 <= row; }),
                    active_.end());
      while (next < edges_.size() && edges_[next].y0 < row + 1.0)
        active_.push_back(&edges_[next++]);
      if (active_.empty())
        continue;
      std::fill(cov_.begin(), cov_.end(), 0.0f);
      std::fill(delta_.begin(), delta_.end(), 0.0f);
      for (int s = 0; s < kSub; ++s) {
        const double sy = row + (s + 0.5) / kSub;
        if (work_ < active_.size())
          return false;
        work_ -= active_.size();
        xs_.clear();
        for (const REdge *e : active_)
          if (e->y0 <= sy && sy < e->y1)
            xs_.push_back({e->x0 + (sy - e->y0) * e->dxdy, e->w});
        if (xs_.size() < 2)
          continue;
        std::sort(xs_.begin(), xs_.end(),
                  [](const Crossing &a, const Crossing &b) { return a.x < b.x; });
        int winding = 0;
        for (std::size_t k = 0; k + 1 < xs_.size(); ++k) {
          winding += xs_[k].w;
          const bool in = rule == CanvasRule::NonZero ? winding != 0 : (winding & 1) != 0;
          if (in)
            add_span(xs_[k].x, xs_[k + 1].x);
        }
      }
      if (work_ < static_cast<std::size_t>(span))
        return false;
      work_ -= static_cast<std::size_t>(span);
      float run = 0.0f;
      for (int c = 0; c < span; ++c) {
        run += delta_[static_cast<std::size_t>(c)];
        const float cv = std::min(1.0f, cov_[static_cast<std::size_t>(c)] + run);
        if (cv > 1e-6f)
          blend(bx0 + c, row, paint(bx0 + c, row), cv);
      }
    }
    return true;
  }

  std::vector<std::uint8_t> pixels() const {
    std::vector<std::uint8_t> out(buf_.size());
    for (std::size_t i = 0; i < buf_.size(); i += 4) {
      const float a = buf_[i + 3];
      const auto ch = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return static_cast<std::uint8_t>(v * 255.0f + 0.5f);
      };
      if (!(a > 0.0f)) {
        out[i] = out[i + 1] = out[i + 2] = out[i + 3] = 0;
        continue;
      }
      out[i] = ch(buf_[i] / a);
      out[i + 1] = ch(buf_[i + 1] / a);
      out[i + 2] = ch(buf_[i + 2] / a);
      out[i + 3] = ch(a);
    }
    return out;
  }

  std::size_t work_ = kRasterWork;

private:
  void blend(int x, int y, const CanvasColor &c, float cover) {
    const float a = std::clamp(c.a, 0.0f, 1.0f) * cover;
    if (!(a > 0.0f))
      return;
    float *p = &buf_[(static_cast<std::size_t>(y) * w_ + x) * 4];
    const float k = 1.0f - a;
    p[0] = c.r * a + p[0] * k;
    p[1] = c.g * a + p[1] * k;
    p[2] = c.b * a + p[2] * k;
    p[3] = a + p[3] * k;
  }

  int w_, h_;
  std::vector<float> buf_; // premultiplied RGBA
  std::vector<REdge> edges_;
  std::vector<const REdge *> active_;
  std::vector<Crossing> xs_;
  std::vector<float> cov_, delta_;
};

} // namespace

std::vector<std::uint8_t> rasterize_canvas(const std::vector<CanvasPrim> &prims, int w, int h,
                                           const CanvasColor &background,
                                           const CanvasImageLookup &images,
                                           std::vector<std::string> *warns, std::size_t max_work) {
  w = std::clamp(w, 1, kMaxSide);
  h = std::clamp(h, 1, kMaxSide);
  Raster r(w, h, background);
  r.work_ = max_work > 0 ? std::min(max_work, kRasterWork) : kRasterWork;
  // A picture's part (uv, as a CanvasImage's) on a quad, sampled at the nearest texel: the
  // rasterizer's pictures are small, whatever `sampling` says. A texel outside the part is never
  // taken, so cells of a sheet do not bleed into each other.
  const auto picture = [&](const float *quad, const float *uv, float op, int iw, int ih,
                           const std::uint8_t *px) {
    // Box px to the quad's parameters (s along its top edge, t down its left one).
    const CanvasAffine to_px{quad[2] - quad[0], quad[3] - quad[1], quad[6] - quad[0],
                             quad[7] - quad[1], quad[0],           quad[1]};
    CanvasAffine to_st;
    if (!to_px.invert(to_st))
      return true;
    const auto texels = [](double a, double b, int n, int &lo, int &hi) {
      const double x0 = std::min(a, b) * n, x1 = std::max(a, b) * n;
      lo = std::clamp(static_cast<int>(std::floor(x0 + 1e-6)), 0, n - 1);
      hi = std::clamp(static_cast<int>(std::ceil(x1 - 1e-6)) - 1, lo, n - 1);
    };
    int tx0 = 0, tx1 = 0, ty0 = 0, ty1 = 0;
    texels(uv[0], uv[2], iw, tx0, tx1);
    texels(uv[1], uv[7], ih, ty0, ty1);
    const std::vector<std::vector<float>> outline = {std::vector<float>(quad, quad + 8)};
    return r.fill(outline, CanvasRule::NonZero, [&](int x, int y) {
      double s = 0, t = 0;
      to_st.apply(x + 0.5, y + 0.5, s, t);
      const double u = uv[0] + std::clamp(s, 0.0, 1.0) * (uv[2] - uv[0]);
      const double v = uv[1] + std::clamp(t, 0.0, 1.0) * (uv[7] - uv[1]);
      const int tx = std::clamp(static_cast<int>(std::floor(u * iw)), tx0, tx1);
      const int ty = std::clamp(static_cast<int>(std::floor(v * ih)), ty0, ty1);
      const std::uint8_t *t4 = px + (static_cast<std::size_t>(ty) * iw + tx) * 4;
      return CanvasColor{t4[0] / 255.0f, t4[1] / 255.0f, t4[2] / 255.0f, t4[3] / 255.0f * op};
    });
  };
  for (const CanvasPrim &p : prims) {
    bool ok = true;
    if (const auto *f = std::get_if<CanvasFill>(&p.what)) {
      if (f->gradient) {
        ok = r.fill(f->contours, f->rule, [&](int x, int y) {
          const double t = f->gt[0] * (x + 0.5) + f->gt[1] * (y + 0.5) + f->gt[2];
          return canvas_gradient_color(f->grad, static_cast<float>(t));
        });
      } else {
        const CanvasColor c = f->color;
        ok = r.fill(f->contours, f->rule, [&](int, int) { return c; });
      }
    } else if (const auto *s = std::get_if<CanvasStroke>(&p.what)) {
      // A hairline: one px wide, butt ends, bevelled corners.
      std::vector<Contour> line(1);
      line[0].closed = s->closed;
      line[0].pts.assign(s->xy.begin(), s->xy.end());
      Budget budget{4 * kCanvasMaxVertices};
      std::vector<std::vector<double>> polys;
      if (stroke_contours(line, std::max(1.0f, s->width_px), CanvasCap::Butt, CanvasJoin::Bevel,
                          0.25, budget, polys)) {
        std::vector<std::vector<float>> outlines;
        outlines.reserve(polys.size());
        for (const auto &poly : polys) {
          std::vector<float> &o = outlines.emplace_back();
          o.reserve(poly.size());
          for (double v : poly)
            o.push_back(static_cast<float>(v));
        }
        const CanvasColor c = unpack(s->rgba);
        ok = r.fill(outlines, CanvasRule::NonZero, [&](int, int) { return c; });
      }
    } else if (const auto *im = std::get_if<CanvasImage>(&p.what)) {
      int iw = 0, ih = 0;
      const std::uint8_t *px = nullptr;
      if (!images || !images(im->image, iw, ih, px) || !px || iw <= 0 || ih <= 0)
        continue;
      const CanvasImage q = canvas_image_placed(*im, iw, ih);
      ok = picture(q.quad, q.uv, q.opacity, iw, ih, px);
    } else if (const auto *sp = std::get_if<CanvasSprites>(&p.what)) {
      int iw = 0, ih = 0;
      const std::uint8_t *px = nullptr;
      if (!images || !images(sp->image, iw, ih, px) || !px || iw <= 0 || ih <= 0)
        continue;
      const std::size_t n = std::min(sp->quads.size() / 8, sp->frames.size());
      for (std::size_t k = 0; k < n && ok; ++k) {
        float uv[8];
        if (!canvas_sprite_uv(*sp, k, iw, ih, uv))
          continue;
        ok = picture(&sp->quads[8 * k], uv, k < sp->alphas.size() ? sp->alphas[k] : 1.0f, iw, ih,
                     px);
      }
    }
    if (!ok) {
      if (warns)
        warns->push_back("canvas: its picture takes more work than one may spend; the rest of "
                         "its shapes are left out of it");
      break;
    }
  }
  return r.pixels();
}

} // namespace ariadne
} // namespace cvc
