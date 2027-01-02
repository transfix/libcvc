// A raycast picture drawn into the opaque layer (VolRenNode's quad): blended over what the layer
// has drawn, with its depth left behind for what comes after. Internal to cvcGL.
//
// Two things make that work:
//  - the picture is drawn after every other prop of the opaque layer, so that what it lets through
//    is already there (drawPicturesLast);
//  - it is drawn twice. First its colour, premultiplied, blended and depth-tested with no depth
//    written; then its depth alone, where it covers at least half of what is behind it, so that
//    the scene's translucent lines drawn later go behind the volume by depth.
//
// The fragment shader tells the two draws apart by the uniform kPassUniform, which whoever sets
// the prop's uniforms sets from `pass`.
#ifndef CVC_GL_SRC_BLENDED_PICTURE_H
#define CVC_GL_SRC_BLENDED_PICTURE_H

#include <functional>

class vtkActor;
class vtkRenderer;

namespace cvc {
namespace gl {

// Mixed into the actor that draws the picture.
class BlendedPicture {
public:
  static constexpr const char *kPassUniform = "cvcPicturePass";
  enum Pass : int {
    kColour = 0, // the picture as it is, premultiplied: blended, no depth written
    kCutOut = 1, // the picture where it covers half or more, opaque, with its depth
  };

  virtual ~BlendedPicture() = default;

  bool isPicture = false;   // off: an actor like any other
  bool pictureReady = true; // off: nothing to show yet, nothing drawn
  int pass = kCutOut;       // the draw under way

  // Draws `self` by calling `draw` once for each pass. Picking and a shadow map's bake, which keep
  // no colour to blend, take the cut-out alone.
  void drawPicture(vtkRenderer *ren, vtkActor &self, const std::function<void()> &draw);
};

// Has `ren` draw its pictures after the other props of each layer, the farthest first. Once per
// renderer; calling it again does nothing.
void drawPicturesLast(vtkRenderer *ren);

} // namespace gl
} // namespace cvc

#endif
