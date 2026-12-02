// Forced into DPG's cuckoo.cc for f2d_legacy on MSVC only (CMakeLists.txt). Its hash functions
// multiply by (rand() << 1) + 1, which with MSVC's 15-bit rand() leaves the top bits empty, so the
// cuckoo tables keep colliding and rehash recursively until the stack overflows. glibc's rand()
// gives 31 bits; this gives 31 bits too. Which multipliers are drawn changes nothing F2DGenerator
// writes: it reads only which points lie near which.
#ifndef TEXMOL_GOLDENS_MSVC_RAND31_H
#define TEXMOL_GOLDENS_MSVC_RAND31_H
#include <stdlib.h>
static inline int texmol_goldens_rand31(void) {
  return ((rand() & 0x7fff) << 16 | (rand() & 0xffff) << 1 | (rand() & 1)) & 0x7fffffff;
}
#define rand texmol_goldens_rand31
#endif
