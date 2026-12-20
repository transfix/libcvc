// Force-included into legacy SuperSecondaryStructures. Its CMakeLists defined HUGE as 1000000 on
// the command line, but the legacy never ran with that value: older glibc's math.h redefined it as
// FLT_MAX, and MSVC's declares HUGE as the C runtime's +infinity (the -D breaks that declaration).
// glibc 2.27 and later define no HUGE at all. Here it is HUGE_VAL, +infinity, after math.h on every
// platform, as MSVC has it. Every use starts a search: for the largest volume or ball radius, or
// for a cell's facet of least squared circumradius. Part of tools/volrover-goldens: never built
// into libcvc.

#include <cmath>
#include <math.h>
#undef HUGE
#define HUGE HUGE_VAL
