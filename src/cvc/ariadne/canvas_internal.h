#ifndef CVC_ARIADNE_CANVAS_INTERNAL_H
#define CVC_ARIADNE_CANVAS_INTERNAL_H
// What canvas.cpp, canvas_path.cpp and canvas_raster.cpp share (docs/roadmap/ARIADNE_CANVAS.md,
// CV1): numbers read the same way everywhere, and the geometry pieces (flattening, dashes, the
// stroker, the fill sweep), each bounded by a budget its caller gives it.
#include <cstddef>
#include <cvc/ariadne/canvas.h>
#include <string_view>
#include <vector>

namespace cvc {
namespace ariadne {
namespace canvas_detail {

// A number at the front of `s` (spaces and commas before it skipped), SVG's grammar: a sign,
// digits, a point and digits, an exponent. Consumes it and returns true; false, `s` untouched, when
// there is none. The value is the same on every platform (exact powers of ten, no locale).
bool take_number(std::string_view &s, double &out);
// A flag at the front of `s` ('0' or '1', separators before it skipped), as an arc's.
bool take_flag(std::string_view &s, bool &out);
// Separators (spaces and commas) at the front of `s`.
void skip_separators(std::string_view &s);
// The whole of `s` as one number (spaces around it allowed). False for anything else.
bool whole_number(std::string_view s, double &out);
// The whole of `s` as numbers separated by commas or spaces (and in brackets, maybe): at most
// `max` of them (false past it, with `*over` set).
bool number_list(std::string_view s, std::vector<double> &out, std::size_t max,
                 bool *over = nullptr);

// A flattened outline: x y x y ..., closed or open.
struct Contour {
  std::vector<double> pts;
  bool closed = false;
};

// How many vertices the flattening of a canvas may still make; each piece takes from it, and
// stops (returning false) when it is spent.
struct Budget {
  std::size_t left = 0;
  bool take(std::size_t n) {
    if (n > left) {
      left = 0;
      return false;
    }
    left -= n;
    return true;
  }
};

// The commands as contours, curves and arcs to within `tol` (the shape's own units).
bool flatten_path(const std::vector<CanvasPathSeg> &segs, double tol, Budget &budget,
                  std::vector<Contour> &out);
// An ellipse about (cx, cy) with radii rx, ry, as a closed contour of segments within `tol`.
bool flatten_ellipse(double cx, double cy, double rx, double ry, double tol, Budget &budget,
                     Contour &out);
// A rectangle with corners rounded by r (clamped to half its smaller side).
bool flatten_rect(double x, double y, double w, double h, double r, double tol, Budget &budget,
                  Contour &out);

// The contours cut by a dash pattern (in the same units): the dashes, each an open contour.
bool dash_contours(const std::vector<Contour> &in, const std::vector<double> &dash, Budget &budget,
                   std::vector<Contour> &out);

// The outline of a stroke `width` wide along each contour, as polygons whose union under the
// nonzero rule is the stroke (each oriented the same way): a quad a segment, a join at each corner,
// a cap at each open end.
bool stroke_contours(const std::vector<Contour> &in, double width, CanvasCap cap, CanvasJoin join,
                     double tol, Budget &budget, std::vector<std::vector<double>> &out);

// The area inside the closed outlines under `rule`, as trapezoids between horizontal lines (two
// triangles each): `emit` gets each as its four corners (x y: top left, top right, bottom right,
// bottom left). `work` is spent per edge a slab; false when it runs out (the rest not emitted).
struct Trapezoid {
  double x0l, x0r, y0, x1l, x1r, y1;
};
bool sweep_fill(const std::vector<std::vector<double>> &outlines, CanvasRule rule,
                std::size_t &work, std::vector<Trapezoid> &out);

} // namespace canvas_detail
} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CANVAS_INTERNAL_H
