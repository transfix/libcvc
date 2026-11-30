// legacy VolMagick's big_endian(), which legacy PEDetection's main.cpp calls to decide whether to
// swap the rawiv file's big-endian voxels. Part of tools/pedetection-goldens: never built into
// libcvc.
#ifndef PEDETECTION_GOLDENS_SHIM_ENDIANS_H
#define PEDETECTION_GOLDENS_SHIM_ENDIANS_H
static inline int big_endian() {
  const unsigned one = 1;
  return *reinterpret_cast<const unsigned char *>(&one) == 0;
}
#endif
