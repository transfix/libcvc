// Stands in for TexMol's Geometry/MyExtensions.h, which Geometry/Geometry.cpp includes for the
// vertex-buffer entry points it draws through. The real header reaches for GL/glext.h, GL/wglext.h
// and GL/glx.h, none of which is in a Windows SDK or on a bare ubuntu image, and `pocket_legacy`
// draws nothing: Geometry::AllocateTris and the vertex arrays are all the distance transform and
// Pocket ask of Geometry.
//
// Every member below is one Geometry.cpp calls; each does nothing, and initExtensions says the
// extensions are not there, which is the branch that keeps the buffers unused.
#ifndef TEXMOL_GOLDENS_MY_EXTENSIONS_H
#define TEXMOL_GOLDENS_MY_EXTENSIONS_H

#include <Utility/glUtility.h> // the GL types, real or this shim's

#ifndef GL_ARRAY_BUFFER_ARB
#define GL_ARRAY_BUFFER_ARB 0x8892
#endif
#ifndef GL_STATIC_DRAW_ARB
#define GL_STATIC_DRAW_ARB 0x88E4
#endif
#ifndef GL_DYNAMIC_DRAW_ARB
#define GL_DYNAMIC_DRAW_ARB 0x88E8
#endif

#include <cstddef>

class MyExtensions {
public:
  // The real one asks the driver for each named extension. With no GL context there is none, and
  // Geometry.cpp's callers check: false leaves it on the vertex-array path and out of the buffers.
  bool initExtensions(const char * = 0) { return false; }
  void glGenBuffersARB(GLsizei, GLuint *) {}
  void glDeleteBuffersARB(GLsizei, const GLuint *) {}
  void glBindBufferARB(GLenum, GLuint) {}
  void glBufferDataARB(GLenum, std::ptrdiff_t, const void *, GLenum) {}
};

#endif
