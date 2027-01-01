#include "blended_picture.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCollection.h>
#include <vtkCuller.h>
#include <vtkCullerCollection.h>
#include <vtkInformation.h>
#include <vtkInformationObjectBaseVectorKey.h>
#include <vtkNew.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLRenderPass.h>
#include <vtkOpenGLRenderer.h>
#include <vtkOpenGLState.h>
#include <vtkRenderer.h>
#include <vtk_glad.h>

namespace cvc {
namespace gl {

namespace {

// Whether the draw under way is a shadow map's bake (the actor's passes say).
bool baking_shadow(vtkActor &a) {
  vtkInformation *info = a.GetPropertyKeys();
  if (!info || !info->Has(vtkOpenGLRenderPass::RenderPasses()))
    return false;
  const int n = info->Length(vtkOpenGLRenderPass::RenderPasses());
  for (int i = 0; i < n; ++i)
    if (vtkObjectBase *p = info->Get(vtkOpenGLRenderPass::RenderPasses(), i))
      if (p->IsA("vtkShadowMapBakerPass"))
        return true;
  return false;
}

// Moves a renderer's pictures to the end of the props it is about to draw. A renderer asks its
// cullers in turn, each free to reorder the frame's list; the scene's own list is left alone. The
// other props keep their order.
class PicturesLastCuller : public vtkCuller {
public:
  static PicturesLastCuller *New();
  vtkTypeMacro(PicturesLastCuller, vtkCuller);

  double Cull(vtkRenderer *ren, vtkProp **props, int &count, int &initialized) override {
    std::vector<std::pair<double, vtkProp *>> pictures;
    int kept = 0;
    for (int i = 0; i < count; ++i) {
      auto *p = dynamic_cast<BlendedPicture *>(props[i]);
      if (p && p->isPicture)
        pictures.emplace_back(distance(ren, props[i]), props[i]);
      else
        props[kept++] = props[i];
    }
    std::stable_sort(pictures.begin(), pictures.end(),
                     [](const auto &a, const auto &b) { return a.first > b.first; });
    for (const auto &p : pictures)
      props[kept++] = p.second;
    // The whole list's time, as every culler returns it: the last one's is what counts.
    double total = 0.0;
    for (int i = 0; i < count; ++i)
      total += initialized ? props[i]->GetRenderTimeMultiplier() : 1.0;
    return total;
  }

protected:
  PicturesLastCuller() = default;
  ~PicturesLastCuller() override = default;

private:
  // How far along the view the prop's centre lies.
  static double distance(vtkRenderer *ren, vtkProp *prop) {
    const double *b = prop->GetBounds();
    vtkCamera *cam = ren->GetActiveCamera();
    if (!b || !cam)
      return std::numeric_limits<double>::max();
    double eye[3], dir[3];
    cam->GetPosition(eye);
    cam->GetDirectionOfProjection(dir);
    double d = 0.0;
    for (int k = 0; k < 3; ++k)
      d += (0.5 * (b[2 * k] + b[2 * k + 1]) - eye[k]) * dir[k];
    return d;
  }

  PicturesLastCuller(const PicturesLastCuller &) = delete;
  void operator=(const PicturesLastCuller &) = delete;
};
vtkStandardNewMacro(PicturesLastCuller);

} // namespace

void BlendedPicture::drawPicture(vtkRenderer *ren, vtkActor &self,
                                 const std::function<void()> &draw) {
  if (!pictureReady)
    return;
  auto *gl = vtkOpenGLRenderer::SafeDownCast(ren);
  vtkOpenGLState *state = gl ? gl->GetState() : nullptr;
  pass = kCutOut;
  if (!state || ren->GetSelector() || baking_shadow(self)) {
    draw();
    return;
  }
  {
    const vtkOpenGLState::ScopedglEnableDisable blend(state, GL_BLEND);
    const vtkOpenGLState::ScopedglBlendFuncSeparate func(state);
    state->vtkglEnable(GL_BLEND);
    state->vtkglBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    // vtkOpenGLActor writes no depth for a translucent draw, and decides it by this flag.
    const bool was = self.IsRenderingTranslucentPolygonalGeometry();
    self.SetIsRenderingTranslucentPolygonalGeometry(true);
    pass = kColour;
    draw();
    pass = kCutOut;
    self.SetIsRenderingTranslucentPolygonalGeometry(was);
  }
  const vtkOpenGLState::ScopedglColorMask mask(state);
  state->vtkglColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  draw();
}

void drawPicturesLast(vtkRenderer *ren) {
  if (!ren)
    return;
  vtkCullerCollection *cullers = ren->GetCullers();
  vtkCollectionSimpleIterator it;
  cullers->InitTraversal(it);
  while (vtkCuller *c = cullers->GetNextCuller(it))
    if (PicturesLastCuller::SafeDownCast(c))
      return;
  vtkNew<PicturesLastCuller> last;
  ren->AddCuller(last);
}

} // namespace gl
} // namespace cvc
