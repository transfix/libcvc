#ifndef CVC_ARIADNE_ARENA_INTERNAL_H
#define CVC_ARIADNE_ARENA_INTERNAL_H
// What the arena kernel's three sources share (docs/roadmap/ARIADNE_CANVAS_CV10.md 7.8, BK1), and
// nothing else includes: arena_step.cpp, arena_levels.cpp and arena_codec.cpp, all three on the
// library's exact-math list (no FMA contraction). Inline floating-point helpers are safe here only
// because every includer is on that list; never include this from a test or another source.
//
// - The 2D vector helpers over physics::vec3 with z = 0 (design 7.8), whose operators round each
//   product themselves. One normalisation form for the whole kernel: each component divided by
//   the length (not multiplied by its reciprocal); the two differ in bits.
// - FNV-1a 64, the hash's fold (plant_gate.cpp's basis and prime), little-endian at each width.
// - Seat bits.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <cvc/physics/types.h>

namespace cvc::ariadne::arena::internal {

using physics::vec3;

// ── vectors (z = 0) ─────────────────────────────────────────────────────────────────────────────
inline vec3 v2(double x, double y) { return vec3{x, y, 0.0}; }
inline vec3 neg(const vec3 &a) { return vec3{-a.x, -a.y, 0.0}; }
inline double length(const vec3 &a) { return std::sqrt(physics::dot(a, a)); }
// a / |a|, each component divided by the length; |a| must be > 0.
inline vec3 normalized(const vec3 &a) {
  const double len = length(a);
  return vec3{a.x / len, a.y / len, 0.0};
}
// The counter-clockwise turn by the angle whose cosine and sine are (c, s), and the clockwise one
// (design 3.3's split, 3.11's unstick): (c x - s y, s x + c y) and (c x + s y, -s x + c y).
inline vec3 turn_ccw(const vec3 &d, double c, double s) {
  return v2(physics::detail::rounded(c * d.x) - physics::detail::rounded(s * d.y),
            physics::detail::rounded(s * d.x) + physics::detail::rounded(c * d.y));
}
inline vec3 turn_cw(const vec3 &d, double c, double s) {
  return v2(physics::detail::rounded(c * d.x) + physics::detail::rounded(s * d.y),
            physics::detail::rounded(c * d.y) - physics::detail::rounded(s * d.x));
}

// ── FNV-1a 64 ───────────────────────────────────────────────────────────────────────────────────
inline constexpr std::uint64_t kFnvBasis = 1469598103934665603ull;
inline constexpr std::uint64_t kFnvPrime = 1099511628211ull;
struct fnv1a {
  std::uint64_t h = kFnvBasis;
  void byte(std::uint8_t b) {
    h ^= b;
    h *= kFnvPrime;
  }
  // An unsigned integer of `width` bytes, low byte first.
  void le(std::uint64_t v, int width) {
    for (int i = 0; i < width; ++i)
      byte(static_cast<std::uint8_t>(v >> (8 * i)));
  }
  void f64(double d) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof bits);
    le(bits, 8);
  }
  void bytes(const void *p, std::size_t n) {
    const auto *c = static_cast<const unsigned char *>(p);
    for (std::size_t i = 0; i < n; ++i)
      byte(c[i]);
  }
};

// ── seats ───────────────────────────────────────────────────────────────────────────────────────
// Seat s's bit in a ball's mask and in rules::bots: bit (s - 1), s in 1..4.
constexpr std::uint8_t seat_bit(int s) noexcept {
  return static_cast<std::uint8_t>(s >= 1 && s <= kSeats ? 1u << (s - 1) : 0u);
}

} // namespace cvc::ariadne::arena::internal

#endif // CVC_ARIADNE_ARENA_INTERNAL_H
