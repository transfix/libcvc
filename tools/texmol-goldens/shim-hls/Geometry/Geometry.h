// Stands in for TexMol's Geometry/Geometry.h, which HLevelSet/HLevelSet.h includes. The real header
// pulls in OpenGL (Utility/glUtility.h) and the rest of TexMol's geometry. HLevelSet_SES.cpp names
// only these members, in its normal and error routines, which hls_driver.cpp never calls.
#ifndef TEXMOL_GOLDENS_GEOMETRY_H
#define TEXMOL_GOLDENS_GEOMETRY_H

class Geometry {
public:
  int m_NumTris = 0;
  int m_NumTriVerts = 0;
  int *m_Tris = nullptr;
  float *m_TriVerts = nullptr;
  float *m_TriVertNormals = nullptr;
  float *m_TriVertColorsTransparent = nullptr;
};

#endif
