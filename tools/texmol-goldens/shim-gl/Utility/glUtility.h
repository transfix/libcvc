// Stands in for TexMol's Utility/glUtility.h, which Geometry/Geometry.h includes, and through it
// Contouring's ContourGeometry and GeometryFileTypes: the real header opens OpenGL, which this
// build has no use for and the golden runners (CI's ubuntu image with no GL development package)
// need not have. `pocket_legacy` calls nothing that draws: Contour::draw, ContourGeometry::draw and
// Geometry::render are compiled, never run. Every name below is one the Contouring, Geometry or
// GeometryFileTypes sources at the pinned commit mention; each does nothing.
//
// Where OpenGL's own headers ship with the system -- Windows' SDK, macOS' framework -- they are
// used instead: declaring the same functions again beside them is a redefinition (MSVC's C2375,
// since its gl.h gives them __stdcall), and a platform that has the header also has the library to
// link, which tools/texmol-goldens/CMakeLists.txt adds. The stubs are for the machine the goldens
// are checked on: an ubuntu image with no GL development package.
#ifndef TEXMOL_GOLDENS_GL_UTILITY_H
#define TEXMOL_GOLDENS_GL_UTILITY_H

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <GL/gl.h>
#include <windows.h> // gl.h needs its calling conventions
#elif defined(__APPLE__)
#include <OpenGL/gl.h>
#else

typedef unsigned int GLuint;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef double GLdouble;
typedef unsigned char GLboolean;
typedef void GLvoid;

// The constants the sources name. Their values are OpenGL 1.1's, which nothing here reads.
#define GL_TRIANGLES 0x0004
#define GL_LINE_LOOP 0x0002
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_LIGHTING 0x0B50
#define GL_LIGHTING_BIT 0x00000040
#define GL_ENABLE_BIT 0x00002000
#define GL_NORMALIZE 0x0BA1
#define GL_COLOR_MATERIAL 0x0B57
#define GL_FRONT_AND_BACK 0x0408
#define GL_DIFFUSE 0x1201
#define GL_MODELVIEW 0x1700
#define GL_MODELVIEW_MATRIX 0x0BA6
#define GL_MATRIX_MODE 0x0BA0
#define GL_CLIP_PLANE0 0x3000
#define GL_VERTEX_ARRAY 0x8074
#define GL_NORMAL_ARRAY 0x8075
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#define GL_PROJECTION_MATRIX 0x0BA7
// Texture2D.cpp's own, which Geometry carries for the textured surfaces TexMol drew.
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_ENV 0x2300
#define GL_TEXTURE_ENV_MODE 0x2200
#define GL_MODULATE 0x2100
#define GL_REPEAT 0x2901
#define GL_LINEAR 0x2601
#define GL_LUMINANCE 0x1909
#define GL_LUMINANCE_ALPHA 0x190A
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNPACK_ALIGNMENT 0x0CF5

inline void glBegin(GLenum) {}
inline void glEnd() {}
inline void glColor3fv(const GLfloat *) {}
inline void glNormal3fv(const GLfloat *) {}
inline void glVertex3fv(const GLfloat *) {}
inline void glVertex4fv(const GLfloat *) {}
inline void glEnable(GLenum) {}
inline void glDisable(GLenum) {}
inline void glEnableClientState(GLenum) {}
inline void glDisableClientState(GLenum) {}
inline void glVertexPointer(GLint, GLenum, GLsizei, const GLvoid *) {}
inline void glNormalPointer(GLenum, GLsizei, const GLvoid *) {}
inline void glColorPointer(GLint, GLenum, GLsizei, const GLvoid *) {}
inline void glTexCoordPointer(GLint, GLenum, GLsizei, const GLvoid *) {}
inline void glDrawElements(GLenum, GLsizei, GLenum, const GLvoid *) {}
inline void glDrawArrays(GLenum, GLint, GLsizei) {}
inline void glColorMaterial(GLenum, GLenum) {}
inline void glMatrixMode(GLenum) {}
inline void glMultMatrixf(const GLfloat *) {}
inline void glMultMatrixd(const GLdouble *) {}
inline void glPushMatrix() {}
inline void glPopMatrix() {}
inline void glPushAttrib(GLbitfield) {}
inline void glPopAttrib() {}
inline void glScalef(GLfloat, GLfloat, GLfloat) {}
inline void glTranslatef(GLfloat, GLfloat, GLfloat) {}
inline void glRotatef(GLfloat, GLfloat, GLfloat, GLfloat) {}
inline void glGetFloatv(GLenum, GLfloat *) {}
inline void glGetIntegerv(GLenum, GLint *) {}
inline void glGetDoublev(GLenum, GLdouble *) {}
inline void glClipPlane(GLenum, const GLdouble *) {}
inline void glLineWidth(GLfloat) {}
inline void glPointSize(GLfloat) {}
inline void glBindTexture(GLenum, GLuint) {}
inline void glGenTextures(GLsizei, GLuint *) {}
inline void glDeleteTextures(GLsizei, const GLuint *) {}
inline void glTexParameteri(GLenum, GLenum, GLint) {}
inline void glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,
                         const GLvoid *) {}
inline void glTexEnvf(GLenum, GLenum, GLfloat) {}
inline void glPixelStorei(GLenum, GLint) {}
inline void glShadeModel(GLenum) {}
inline void glBlendFunc(GLenum, GLenum) {}
inline void glDepthMask(GLboolean) {}
inline GLenum glGetError() { return 0; }

#endif // no system OpenGL headers

#endif
