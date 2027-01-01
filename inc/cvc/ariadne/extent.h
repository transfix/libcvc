#ifndef CVC_ARIADNE_EXTENT_H
#define CVC_ARIADNE_EXTENT_H

// ---------------------------------------------------------------------------
// Sizing & layout (roadmap §3.0.3 / §3.0.3b). A size or track value is one of:
//   auto     — fit content
//   px       — an absolute pixel count
//   percent  — a fraction of the parent's content rect (a "50%" string, or a
//              0..1 fraction the loader multiplies to 0..100)
// ---------------------------------------------------------------------------

namespace cvc {
namespace ariadne {

enum class Unit { Auto, Px, Percent };

// A size value along one axis. `value` is pixels (Px) or 0..100 (Percent);
// unused for Auto.
struct Extent {
  Unit unit = Unit::Auto;
  float value = 0.0f;
  bool is_set() const { return unit != Unit::Auto; }
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_EXTENT_H
