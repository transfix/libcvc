// number_compare.h — an int against a float, exactly (private to builtins.cpp and stdlib.cpp:
// the comparison builtins and the sorts).
#ifndef CVC_STATE_EXEC_NUMBER_COMPARE_H
#define CVC_STATE_EXEC_NUMBER_COMPARE_H

#include <cmath>
#include <cstdint>

namespace cvc::state_exec::detail {

/// An int against a float that is not NaN, exactly: -1, 0 or 1 as `i` is below, at or above `d`.
/// Casting `i` to a double rounds it past 2^53, which would make 2^53 and 2^53 + 1 both equal to
/// 2^53.0 and not to each other.
inline int compare_int_float(std::int64_t i, double d) {
  constexpr double two_63 = 9223372036854775808.0; // every int64 is below it
  if (d >= two_63)
    return -1;
  if (d < -two_63)
    return 1;
  const double whole = std::trunc(d); // in [-2^63, 2^63), so exact as an int64
  const auto w = static_cast<std::int64_t>(whole);
  if (i != w)
    return i < w ? -1 : 1;
  return whole < d ? -1 : (whole > d ? 1 : 0); // the same whole part: d's fraction decides
}

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_NUMBER_COMPARE_H
