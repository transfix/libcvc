/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Integer polygon geometry for footprints (cvc/world/int_polygon.h).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cvc/world/int_polygon.h>
#include <limits>
#include <numeric>
#include <tuple>
#include <utility>

namespace cvc {
namespace world {
namespace int_polygon {

namespace {

// Twice the area of a, b, c: positive when they turn left. Exact: a difference is within 2 x 10^8,
// so each product is within 4 x 10^16.
std::int64_t cross(const point &a, const point &b, const point &c) {
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}
int side(const point &a, const point &b, const point &c) {
  const std::int64_t v = cross(a, b, c);
  return (v > 0) - (v < 0);
}

// p, collinear with a and b, is on the segment between them.
bool between(const point &a, const point &b, const point &p) {
  return std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= p.y &&
         p.y <= std::max(a.y, b.y);
}

// The closed segments share a point.
bool meet(const point &a, const point &b, const point &c, const point &d) {
  if (std::max(a.x, b.x) < std::min(c.x, d.x) || std::max(c.x, d.x) < std::min(a.x, b.x) ||
      std::max(a.y, b.y) < std::min(c.y, d.y) || std::max(c.y, d.y) < std::min(a.y, b.y))
    return false;
  const int abc = side(a, b, c), abd = side(a, b, d), cda = side(c, d, a), cdb = side(c, d, b);
  if (abc * abd < 0 && cda * cdb < 0)
    return true;
  return (abc == 0 && between(a, b, c)) || (abd == 0 && between(a, b, d)) ||
         (cda == 0 && between(c, d, a)) || (cdb == 0 && between(c, d, b));
}

// Keep the side of one of the box's edges where `in` holds; `cut` is where a segment crosses it.
template <class In, class Cut> ring clip_edge(const ring &r, In in, Cut cut) {
  ring out;
  for (std::size_t i = 0; i < r.size(); ++i) {
    const point &a = r[i], &b = r[(i + 1) % r.size()];
    const bool ia = in(a), ib = in(b);
    if (ia)
      out.push_back(a);
    if (ia != ib)
      out.push_back(cut(a, b));
  }
  return out;
}

ring clip_ring(const ring &r, const box &b) {
  // The other coordinate where the segment reaches `at`.
  const auto reach = [](std::int64_t u0, std::int64_t v0, std::int64_t u1, std::int64_t v1,
                        std::int64_t at) {
    // From the lower end, so a segment is cut at one point whichever way it is walked.
    if (std::tie(u1, v1) < std::tie(u0, v0)) {
      std::swap(u0, u1);
      std::swap(v0, v1);
    }
    return v0 + static_cast<std::int64_t>(
                    std::llround(static_cast<double>(v1 - v0) * static_cast<double>(at - u0) /
                                 static_cast<double>(u1 - u0)));
  };
  const auto at_x = [&](std::int64_t x) {
    return [&reach, x](const point &a, const point &c) {
      return point{x, reach(a.x, a.y, c.x, c.y, x)};
    };
  };
  const auto at_y = [&](std::int64_t y) {
    return [&reach, y](const point &a, const point &c) {
      return point{reach(a.y, a.x, c.y, c.x, y), y};
    };
  };
  ring o = clip_edge(r, [&](const point &p) { return p.x >= b.lo.x; }, at_x(b.lo.x));
  o = clip_edge(o, [&](const point &p) { return p.x <= b.hi.x; }, at_x(b.hi.x));
  o = clip_edge(o, [&](const point &p) { return p.y >= b.lo.y; }, at_y(b.lo.y));
  o = clip_edge(o, [&](const point &p) { return p.y <= b.hi.y; }, at_y(b.hi.y));
  return o;
}

void orient(ring &r, bool ccw) {
  if ((area2(r) > 0) != ccw)
    std::reverse(r.begin(), r.end());
}

// Join the hole (indices into v) to the chain by the shortest segment between a vertex of each that
// meets no edge of either, nor of a hole still to come. False when there is none.
bool join_hole(const std::vector<point> &v, std::vector<int> &chain, const std::vector<int> &hole,
               const std::vector<std::vector<int>> &others, std::size_t next) {
  struct pair {
    std::int64_t d2;
    int c, h; // positions in chain and hole
  };
  std::vector<pair> pairs;
  pairs.reserve(chain.size() * hole.size());
  for (std::size_t c = 0; c < chain.size(); ++c)
    for (std::size_t h = 0; h < hole.size(); ++h) {
      const point &a = v[std::size_t(chain[c])], &b = v[std::size_t(hole[h])];
      const std::int64_t dx = a.x - b.x, dy = a.y - b.y;
      pairs.push_back({dx * dx + dy * dy, int(c), int(h)});
    }
  std::sort(pairs.begin(), pairs.end(), [](const pair &a, const pair &b) {
    return std::tie(a.d2, a.c, a.h) < std::tie(b.d2, b.c, b.h);
  });
  const auto clear = [&](const point &a, const point &b, const std::vector<int> &ch) {
    for (std::size_t i = 0; i < ch.size(); ++i) {
      const point &p = v[std::size_t(ch[i])], &q = v[std::size_t(ch[(i + 1) % ch.size()])];
      if (p == a || p == b || q == a || q == b) {
        // An edge at an end: it may only leave, not run along the segment.
        const point &at = (p == a || q == a) ? a : b, &to = at == a ? b : a;
        const point &tip = p == at ? q : p;
        if (tip != at && side(at, to, tip) == 0 && (between(at, to, tip) || between(at, tip, to)))
          return false;
        continue;
      }
      if (meet(a, b, p, q))
        return false;
    }
    return true;
  };
  for (const pair &p : pairs) {
    const point &a = v[std::size_t(chain[std::size_t(p.c)])],
                &b = v[std::size_t(hole[std::size_t(p.h)])];
    if (a == b || !clear(a, b, chain) || !clear(a, b, hole))
      continue;
    // The segment must leave the chain's vertex into the polygon's inside: a vertex an earlier hole
    // was joined at is in the chain twice, and only one of the two faces this hole.
    const std::size_t n = chain.size(), c = std::size_t(p.c);
    const point &prev = v[std::size_t(chain[(c + n - 1) % n])],
                &after = v[std::size_t(chain[(c + 1) % n])];
    const bool convex = cross(prev, a, after) >= 0;
    const bool in = convex ? cross(a, after, b) > 0 && cross(prev, a, b) > 0
                           : cross(a, after, b) > 0 || cross(prev, a, b) > 0;
    if (!in)
      continue;
    bool free = true;
    for (std::size_t k = next; k < others.size() && free; ++k)
      free = clear(a, b, others[k]);
    if (!free)
      continue;
    std::vector<int> joined(chain.begin(), chain.begin() + p.c + 1);
    for (std::size_t k = 0; k <= hole.size(); ++k)
      joined.push_back(hole[(std::size_t(p.h) + k) % hole.size()]);
    joined.insert(joined.end(), chain.begin() + p.c, chain.end());
    chain = std::move(joined);
    return true;
  }
  return false;
}

// The ring ways make, joined end to end; `dropped` counts the chains that do not close.
std::vector<ring> join_ways(const std::vector<std::vector<point>> &ways, std::size_t &dropped) {
  std::vector<ring> out;
  std::vector<char> used(ways.size(), 0);
  for (std::size_t i = 0; i < ways.size(); ++i) {
    if (used[i] || ways[i].size() < 2)
      continue;
    used[i] = 1;
    ring chain = ways[i];
    while (chain.front() != chain.back()) {
      std::size_t k = 0;
      for (; k < ways.size(); ++k)
        if (!used[k] && ways[k].size() >= 2 &&
            (ways[k].front() == chain.back() || ways[k].back() == chain.back()))
          break;
      if (k == ways.size())
        break;
      used[k] = 1;
      if (ways[k].front() == chain.back())
        chain.insert(chain.end(), ways[k].begin() + 1, ways[k].end());
      else
        chain.insert(chain.end(), ways[k].rbegin() + 1, ways[k].rend());
    }
    if (chain.front() != chain.back()) {
      ++dropped;
      continue;
    }
    ring r = clean(chain);
    if (!r.empty())
      out.push_back(std::move(r));
    else
      ++dropped;
  }
  return out;
}

} // namespace

std::int64_t area2(const ring &r) {
  std::int64_t a = 0;
  for (std::size_t i = 1; i + 1 < r.size(); ++i)
    a += cross(r[0], r[i], r[i + 1]);
  return a;
}

std::int64_t area2(const polygon &p) {
  std::int64_t a = std::abs(area2(p.outer));
  for (const ring &h : p.holes)
    a -= std::abs(area2(h));
  return a;
}

ring clean(const ring &r) {
  ring o;
  for (const point &p : r)
    if (o.empty() || o.back() != p)
      o.push_back(p);
  while (o.size() > 1 && o.front() == o.back())
    o.pop_back();
  for (bool again = true; again && o.size() >= 3;) {
    again = false;
    for (std::size_t i = 0; i < o.size() && o.size() >= 3;) {
      const point &a = o[(i + o.size() - 1) % o.size()], &b = o[i], &c = o[(i + 1) % o.size()];
      if (a == b || b == c || cross(a, b, c) == 0) {
        o.erase(o.begin() + static_cast<std::ptrdiff_t>(i));
        again = true;
      } else {
        ++i;
      }
    }
  }
  if (o.size() < 3)
    o.clear();
  return o;
}

bool is_simple(const ring &r) {
  const std::size_t n = r.size();
  if (n < 3)
    return false;
  for (std::size_t i = 0; i < n; ++i) {
    const point &a = r[i], &b = r[(i + 1) % n];
    if (a == b || cross(a, b, r[(i + 2) % n]) == 0) // an edge turning back along itself, too
      return false;
    for (std::size_t k = i + 2; k < n; ++k)
      if (!(i == 0 && k == n - 1) && meet(a, b, r[k], r[(k + 1) % n]))
        return false;
  }
  return true;
}

bool inside(const ring &r, const point &p) {
  bool in = false;
  for (std::size_t i = 0; i < r.size(); ++i) {
    const point &a = r[i], &b = r[(i + 1) % r.size()];
    if ((a.y > p.y) != (b.y > p.y)) {
      const int s = a.y < b.y ? side(a, b, p) : side(b, a, p);
      if (s > 0)
        in = !in;
    }
  }
  return in;
}

polygon clip(const polygon &p, const box &b) {
  polygon o;
  o.outer = clean(clip_ring(p.outer, b));
  if (o.outer.empty())
    return o;
  orient(o.outer, true);
  for (const ring &h : p.holes) {
    ring c = clean(clip_ring(h, b));
    if (c.empty())
      continue;
    orient(c, false);
    o.holes.push_back(std::move(c));
  }
  return o;
}

triangles triangulate(const polygon &p) {
  triangles t;
  t.vertices = p.outer;
  std::vector<int> chain(p.outer.size());
  std::iota(chain.begin(), chain.end(), 0);
  if (area2(p.outer) < 0)
    std::reverse(chain.begin(), chain.end());
  std::vector<std::vector<int>> holes;
  for (const ring &h : p.holes) {
    if (h.size() < 3)
      continue;
    std::vector<int> ix(h.size());
    std::iota(ix.begin(), ix.end(), int(t.vertices.size()));
    if (area2(h) > 0)
      std::reverse(ix.begin(), ix.end());
    t.vertices.insert(t.vertices.end(), h.begin(), h.end());
    holes.push_back(std::move(ix));
  }
  const std::vector<point> &v = t.vertices;
  const auto at = [&](int i) -> const point & { return v[std::size_t(i)]; };
  // Rightmost first: a hole's way out to the right is then never through one still to come.
  std::stable_sort(holes.begin(), holes.end(),
                   [&](const std::vector<int> &a, const std::vector<int> &b) {
                     const auto right = [&](const std::vector<int> &h) {
                       std::int64_t x = std::numeric_limits<std::int64_t>::min();
                       for (const int i : h)
                         x = std::max(x, at(i).x);
                       return x;
                     };
                     return right(a) > right(b);
                   });
  for (std::size_t k = 0; k < holes.size(); ++k)
    if (!join_hole(v, chain, holes[k], holes, k + 1))
      return {};

  // Cut ears. A vertex in the triangle stops it: on the triangle's edge too, unless the whole ring
  // has no other ear (the doubled edges a cut or a hole's segment leaves).
  const auto blocked = [&](const point &a, const point &b, const point &c, bool on_edge) {
    for (const int i : chain) {
      const point &q = at(i);
      if (q == a || q == b || q == c)
        continue;
      const int s0 = side(a, b, q), s1 = side(b, c, q), s2 = side(c, a, q);
      if (on_edge ? s0 >= 0 && s1 >= 0 && s2 >= 0 : s0 > 0 && s1 > 0 && s2 > 0)
        return true;
    }
    return false;
  };
  while (chain.size() >= 3) {
    const std::size_t n = chain.size();
    bool cut = false;
    for (int pass = 0; pass < 2 && !cut; ++pass)
      for (std::size_t i = 0; i < n && !cut; ++i) {
        const int a = chain[(i + n - 1) % n], b = chain[i], c = chain[(i + 1) % n];
        const std::int64_t turn = cross(at(a), at(b), at(c));
        if (turn == 0) {
          cut = true; // no area: the vertex goes, with no triangle
        } else if (turn > 0 && !blocked(at(a), at(b), at(c), pass == 0)) {
          t.faces.push_back({a, b, c});
          cut = true;
        }
        if (cut)
          chain.erase(chain.begin() + static_cast<std::ptrdiff_t>(i));
      }
    if (!cut)
      return {};
  }
  return t;
}

std::vector<polygon> assemble(const std::vector<std::vector<point>> &outer,
                              const std::vector<std::vector<point>> &inner, std::size_t *dropped) {
  std::size_t lost = 0;
  std::vector<polygon> out;
  for (ring &r : join_ways(outer, lost)) {
    orient(r, true);
    polygon p;
    p.outer = std::move(r);
    out.push_back(std::move(p));
  }
  for (ring &h : join_ways(inner, lost)) {
    orient(h, false);
    polygon *best = nullptr;
    for (polygon &p : out) {
      // Most of its vertices inside: one may lie on the outer ring.
      std::size_t in = 0;
      for (const point &q : h)
        in += inside(p.outer, q);
      if (2 * in > h.size() && (!best || area2(p.outer) < area2(best->outer)))
        best = &p;
    }
    if (best)
      best->holes.push_back(std::move(h));
    else
      ++lost;
  }
  if (dropped)
    *dropped += lost;
  return out;
}

} // namespace int_polygon
} // namespace world
} // namespace cvc
