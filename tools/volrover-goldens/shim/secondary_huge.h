// Force-included into legacy SecondaryStructures and SuperSecondaryStructures: their CMakeLists
// defined HUGE as 1000000 on the command line, which the platform's math.h then redefines (older
// glibc, to FLT_MAX), chokes on (the UCRT) or does not define at all (glibc 2.27 and later). Here
// it is 1000000 after math.h on every platform. Every use of it is a "larger than any distance"
// start, so the value does not change the output at the inputs' scale. Part of
// tools/volrover-goldens: never built into libcvc.

#include <cmath>
#include <math.h>
#undef HUGE
#define HUGE 1000000
