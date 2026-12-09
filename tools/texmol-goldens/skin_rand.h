// Forced into AtomPopulator.cpp for skin_legacy (CMakeLists.txt). Its rand() becomes the draw
// cvc::mol::populate_skin shuffles with: std::mt19937, seeded by the case (skin_driver.cpp), each
// draw its top 31 bits, RAND_MAX 2^31 - 1. So TexMol's shuffle visits the boundary cells in the
// port's order, and the two can be compared skin point for skin point. Nothing else in TexMol
// draws from it: the other files keep their own rand().
#ifndef TEXMOL_GOLDENS_SKIN_RAND_H
#define TEXMOL_GOLDENS_SKIN_RAND_H
#include <algorithm>
#include <cstdlib>
#include <random>
#include <stdlib.h>
std::mt19937 &texmol_goldens_skin_generator(); // skin_driver.cpp's
static inline int texmol_goldens_skin_rand(void) {
  return static_cast<int>(texmol_goldens_skin_generator()() >> 1);
}
#define rand texmol_goldens_skin_rand
#undef RAND_MAX
#define RAND_MAX 0x7fffffff
#endif
