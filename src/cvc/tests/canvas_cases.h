#ifndef CVC_TESTS_CANVAS_CASES_H
#define CVC_TESTS_CANVAS_CASES_H
// The canvas raster goldens' lists (docs/roadmap/ARIADNE_CANVAS.md, CV1): each a display list, as
// lines `<shape>.<leaf>=<value>`, with the box it is drawn in and its view. ariadne_canvas_geometry
// _test draws each and compares it with src/cvc/tests/data/canvas-goldens/<name>.png; the canvas
// fuzz harness (fuzz/fuzz_canvas_list.cpp) takes them as its seeds.
//
// Every list draws over #11151c. The picture `checker` is the 8 x 8 checkerboard canvas_checker()
// gives (red and white squares of 2 x 2 texels); `sheet` is canvas_sheet()'s 16 x 8 sprite sheet
// (CV1b): 4 x 2 cells of 4 x 4 texels, each its own colour with a white top-left texel.
#include <cstdint>
#include <cvc/ariadne/canvas.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace canvas_cases {

struct Case {
  const char *name;
  int w, h;         // the box, px
  const char *view; // x,y,w,h in canvas units
  bool y_up;
  const char *list;
};

inline constexpr Case kCases[] = {
    {"kind_rect", 64, 64, "0,0,64,64", false, R"(a.kind=rect
a.x=4
a.y=6
a.w=24
a.h=20
a.fill=#e34948
b.kind=rect
b.x=34
b.y=8
b.w=26
b.h=48
b.r=8
b.fill=#2a78d6
b.stroke=#ffffff
b.width=2
c.kind=rect
c.x=6.5
c.y=34.5
c.w=20
c.h=20
c.stroke=#eda100
)"},
    {"kind_circle", 64, 64, "0,0,64,64", false, R"(a.kind=circle
a.cx=20
a.cy=22
a.r=14
a.fill=#1baf7a
b.kind=circle
b.cx=42
b.cy=42
b.r=16
b.fill=none
b.stroke=#e87ba4
b.width=3
)"},
    {"kind_ellipse", 64, 64, "0,0,64,64", false, R"(a.kind=ellipse
a.cx=32
a.cy=20
a.rx=26
a.ry=10
a.fill=#6250d6
b.kind=ellipse
b.cx=32
b.cy=46
b.rx=12
b.ry=14
b.fill=#eda100
b.stroke=#ffffff
b.width=1.5
)"},
    {"kind_line", 64, 64, "0,0,64,64", false, R"(a.kind=line
a.x1=4
a.y1=6
a.x2=60
a.y2=20
b.kind=line
b.x1=4
b.y1=30
b.x2=60
b.y2=40
b.stroke=#e34948
b.width=3
c.kind=line
c.x1=10
c.y1=58
c.x2=56
c.y2=46
c.stroke=#2a78d6
c.width=6
)"},
    {"kind_polyline", 64, 64, "0,0,64,64", false, R"(a.kind=polyline
a.points=4,50 14,14 24,50 34,14 44,50 54,14
a.stroke=#1baf7a
a.width=3
a.join=round
b.kind=polyline
b.points=4,60 60,58 60,4
)"},
    {"kind_polygon", 64, 64, "0,0,64,64", false, R"(a.kind=polygon
a.points=6,58 30,8 54,58
a.fill=#eda100
b.kind=polygon
b.points=42,8 54,14 54,28 42,34 30,28 30,14
b.fill=#2a78d6
b.stroke=#ffffff
b.width=1
)"},
    {"kind_path", 64, 64, "0,0,64,64", false, R"(a.kind=path
a.d=M 6 30 C 6 6 30 6 30 30 S 54 54 54 30 Q 42 58 30 46 T 6 30 Z
a.fill=#e87ba4
a.stroke=#ffffff
a.width=1.5
b.kind=path
b.d=m 8 54 a 10 6 20 1 1 20 0 l 4 -6 h 10 v 8 z
b.fill=#1baf7a
c.kind=path
c.d=M 40 6 q 10 12 20 0
c.stroke=#eda100
c.width=2
)"},
    {"kind_image", 64, 64, "0,0,64,64", false, R"(a.kind=image
a.x=4
a.y=4
a.w=24
a.h=24
a.src=checker
a.fit=fill
b.kind=image
b.x=-12
b.y=-8
b.w=24
b.h=16
b.src=checker
b.fit=contain
b.rotate=30
b.translate=44,44
c.kind=image
c.x=36
c.y=4
c.w=24
c.h=12
c.src=checker
c.fit=cover
c.opacity=0.6
)"},
    {"group_transformed", 64, 64, "0,0,64,64", false, R"(g.kind=group
g.translate=32,32
g.rotate=30
g.scale=1.5
g.origin=0,0
r.kind=rect
r.parent=g
r.x=-12
r.y=-6
r.w=24
r.h=12
r.fill=#2a78d6
c.kind=circle
c.parent=g
c.cx=10
c.cy=0
c.r=4
c.fill=#eda100
h.kind=group
h.parent=g
h.translate=-10,0
h.scale=0.5
d.kind=polygon
d.parent=h
d.points=0,-8 8,8 -8,8
d.fill=#e34948
)"},
    {"rule_nonzero", 64, 64, "0,0,64,64", false, R"(s.kind=polygon
s.points=32,4 48.5,55 5,23.5 59,23.5 15.5,55
s.fill=#eda100
s.rule=nonzero
)"},
    {"rule_evenodd", 64, 64, "0,0,64,64", false, R"(s.kind=polygon
s.points=32,4 48.5,55 5,23.5 59,23.5 15.5,55
s.fill=#eda100
s.rule=evenodd
h.kind=path
h.d=M 2 2 H 18 V 18 H 2 Z M 6 6 H 14 V 14 H 6 Z
h.fill=#2a78d6
h.rule=evenodd
)"},
    {"gradient_0", 64, 64, "0,0,64,64", false, R"(a.kind=rect
a.x=4
a.y=4
a.w=56
a.h=56
a.fill=linear-gradient(0deg, #e34948, #eda100 40%, #2a78d6)
)"},
    {"gradient_45", 64, 64, "0,0,64,64", false, R"(a.kind=rect
a.x=4
a.y=4
a.w=56
a.h=56
a.fill=linear-gradient(45deg, #e34948, #eda100 40%, #2a78d6)
)"},
    {"gradient_90", 64, 64, "0,0,64,64", false, R"(a.kind=rect
a.x=4
a.y=4
a.w=56
a.h=56
a.fill=linear-gradient(90deg, #e34948, #eda100 40%, #2a78d6)
)"},
    {"gradient_135", 64, 64, "0,0,64,64", false, R"(a.kind=circle
a.cx=32
a.cy=32
a.r=28
a.fill=linear-gradient(135deg, #e34948, #eda100 40%, #2a78d6)
)"},
    {"dashes", 64, 64, "0,0,64,64", false, R"(a.kind=line
a.x1=4
a.y1=8
a.x2=60
a.y2=8
a.dash=4,2
b.kind=line
b.x1=4
b.y1=20
b.x2=60
b.y2=20
b.stroke=#e34948
b.width=4
b.dash=8,4,2,4
c.kind=circle
c.cx=32
c.cy=44
c.r=16
c.fill=none
c.stroke=#1baf7a
c.width=3
c.dash=6
c.cap=round
)"},
    {"caps", 64, 64, "0,0,64,64", false, R"(a.kind=line
a.x1=14
a.y1=12
a.x2=50
a.y2=12
a.stroke=#e34948
a.width=8
a.cap=butt
b.kind=line
b.x1=14
b.y1=30
b.x2=50
b.y2=30
b.stroke=#eda100
b.width=8
b.cap=round
c.kind=line
c.x1=14
c.y1=48
c.x2=50
c.y2=48
c.stroke=#2a78d6
c.width=8
c.cap=square
d.kind=path
d.d=M 58 58 Z
d.stroke=#ffffff
d.width=6
d.cap=round
)"},
    {"joins", 64, 64, "0,0,64,64", false, R"(a.kind=polyline
a.points=4,24 14,6 24,24
a.stroke=#e34948
a.width=5
a.join=miter
b.kind=polyline
b.points=24,24 34,6 44,24
b.stroke=#eda100
b.width=5
b.join=round
c.kind=polyline
c.points=44,24 54,6 64,24
c.stroke=#2a78d6
c.width=5
c.join=bevel
d.kind=polyline
d.points=6,60 32,36 58,60
d.stroke=#1baf7a
d.width=6
e.kind=polyline
e.points=10,44 50,48 10,52
e.stroke=#e87ba4
e.width=3
)"},
    {"opacity", 64, 64, "0,0,64,64", false, R"(a.kind=rect
a.x=6
a.y=6
a.w=32
a.h=32
a.fill=#e34948
b.kind=rect
b.x=24
b.y=20
b.w=32
b.h=32
b.fill=#2a78d6
b.opacity=0.5
c.kind=circle
c.cx=20
c.cy=48
c.r=12
c.fill=1,1,1,0.4
g.kind=group
g.opacity=0.5
g.z=1
m.kind=circle
m.parent=g
m.cx=48
m.cy=48
m.r=12
m.fill=#eda100
m.stroke=#ffffff
m.width=4
)"},
    {"view_y_up", 96, 48, "0,0,10,5", true, R"(axis.kind=polyline
axis.points=0,5 0,0 10,0
axis.stroke=#556677
curve.kind=polyline
curve.points=0,0 1,1.8 2,3 3,3.6 4,3.9 5,4 6,3.9 7,3.6 8,3 9,1.8 10,0
curve.stroke=#eda100
curve.width=0.12
curve.join=round
dot.kind=circle
dot.cx=5
dot.cy=4
dot.r=0.3
dot.fill=#e34948
up.kind=polygon
up.points=8,1 9,1 8.5,2
up.fill=linear-gradient(0deg, #2a78d6, #ffffff)
)"},
    // CV1b (section 13.5): a sheet's parts on images, by clip, by frame (one past the cells
    // wraps, so does one below 0), and the two together; nearest sampling throughout.
    {"image_sheet", 64, 64, "0,0,64,64", false, R"(a.kind=image
a.x=2
a.y=2
a.w=28
a.h=28
a.src=sheet
a.clip=4,0,8,8
a.fit=fill
a.sampling=nearest
b.kind=image
b.x=34
b.y=2
b.w=28
b.h=28
b.src=sheet
b.sheet=4,2
b.frame=6
b.sampling=nearest
c.kind=image
c.x=2
c.y=34
c.w=28
c.h=14
c.src=sheet
c.clip=0,4,16,4
c.sheet=2,1
c.frame=3
c.fit=contain
c.sampling=nearest
d.kind=image
d.x=36
d.y=36
d.w=24
d.h=24
d.src=sheet
d.sheet=4,2
d.frame=-1
d.rotate=20
d.origin=48,48
d.sampling=nearest
)"},
    // A sprites batch: every frame of the sheet in a row, then three instances with a frame for
    // all (a list of one), turned, scaled and faded by lists shorter than the batch.
    {"sprites_batch", 64, 64, "0,0,64,64", false, R"(s.kind=sprites
s.src=sheet
s.sheet=4,2
s.w=10
s.h=10
s.at=8,8 24,8 40,8 56,8 8,24 24,24 40,24 56,24
s.frames=0 1 2 3 4 5 6 7
s.sampling=nearest
t.kind=sprites
t.src=sheet
t.sheet=4,2
t.w=8
t.h=8
t.at=12,46 30,46 50,46
t.frames=2
t.angles=0 30 45
t.scales=1 1.5 2
t.alphas=1 0.5
t.sampling=nearest
)"},
};

// The list's lines as each shape's leaves, shapes in the order first named. A line with no '.'
// before its '=' (or no '=') is skipped.
inline std::vector<std::pair<std::string, cvc::ariadne::CanvasLeaves>>
leaves_of(std::string_view list) {
  std::vector<std::pair<std::string, cvc::ariadne::CanvasLeaves>> out;
  while (!list.empty()) {
    const std::size_t nl = list.find('\n');
    std::string_view line = list.substr(0, nl);
    list = nl == std::string_view::npos ? std::string_view() : list.substr(nl + 1);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    const std::size_t eq = line.find('=');
    const std::size_t dot = line.find('.');
    if (eq == std::string_view::npos || dot == std::string_view::npos || dot == 0 || dot + 1 >= eq)
      continue;
    const std::string shape(line.substr(0, dot));
    std::pair<std::string, cvc::ariadne::CanvasLeaves> *entry = nullptr;
    for (auto &e : out)
      if (e.first == shape)
        entry = &e;
    if (!entry) {
      out.emplace_back(shape, cvc::ariadne::CanvasLeaves());
      entry = &out.back();
    }
    entry->second.emplace_back(std::string(line.substr(dot + 1, eq - dot - 1)),
                               std::string(line.substr(eq + 1)));
  }
  return out;
}

// The 8 x 8 picture `checker`, RGBA8: red and white squares of 2 x 2 texels.
inline std::vector<std::uint8_t> canvas_checker() {
  std::vector<std::uint8_t> px(8 * 8 * 4);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      std::uint8_t *p = &px[(static_cast<std::size_t>(y) * 8 + x) * 4];
      const bool red = ((x / 2) + (y / 2)) % 2 == 0;
      p[0] = red ? 0xe3 : 0xff;
      p[1] = red ? 0x49 : 0xff;
      p[2] = red ? 0x48 : 0xff;
      p[3] = 0xff;
    }
  return px;
}

// The 16 x 8 picture `sheet`, RGBA8: 4 x 2 cells of 4 x 4 texels, cell n (along the rows) in
// colour n of a palette of 8, its top-left texel white, so a cell's part and its turn show.
inline std::vector<std::uint8_t> canvas_sheet() {
  static constexpr std::uint8_t kPalette[8][3] = {
      {0xe3, 0x49, 0x48}, {0xed, 0xa1, 0x00}, {0x4c, 0xaf, 0x50}, {0x21, 0x96, 0xf3},
      {0x9c, 0x27, 0xb0}, {0x00, 0xbc, 0xd4}, {0xff, 0xeb, 0x3b}, {0x79, 0x55, 0x48}};
  std::vector<std::uint8_t> px(16 * 8 * 4);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 16; ++x) {
      std::uint8_t *p = &px[(static_cast<std::size_t>(y) * 16 + x) * 4];
      const int cell = (y / 4) * 4 + x / 4;
      const bool corner = x % 4 == 0 && y % 4 == 0;
      for (int c = 0; c < 3; ++c)
        p[c] = corner ? 0xff : kPalette[cell][c];
      p[3] = 0xff;
    }
  return px;
}

// The goldens' pictures, `checker` and `sheet`, as a CanvasImageLookup takes them, by name.
struct Pictures {
  std::vector<std::uint8_t> checker = canvas_checker(), sheet = canvas_sheet();
  bool operator()(const std::string &name, int &w, int &h, const std::uint8_t *&px) const {
    if (name == "checker") {
      w = h = 8;
      px = checker.data();
      return true;
    }
    if (name == "sheet") {
      w = 16;
      h = 8;
      px = sheet.data();
      return true;
    }
    return false;
  }
};

// The background every list draws over: #11151c.
inline cvc::ariadne::CanvasColor background() {
  return {0x11 / 255.0f, 0x15 / 255.0f, 0x1c / 255.0f, 1.0f};
}

} // namespace canvas_cases

#endif // CVC_TESTS_CANVAS_CASES_H
