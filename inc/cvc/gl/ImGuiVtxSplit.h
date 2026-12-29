#ifndef CVC_GL_IMGUIVTXSPLIT_H
#define CVC_GL_IMGUIVTXSPLIT_H
// ImGui's draw data as a renderer with 16-bit indices and no base vertex can draw it.
//
// ImGui indexes a draw list's vertices with 16 bits (ImDrawIdx, as the cvcpkg ImGui builds it).
// Past 65,535 vertices in one window, a renderer that says it can (ImGuiBackendFlags_
// RendererHasVtxOffset) gets commands with a vertex offset, which desktop GL draws with
// glDrawElementsBaseVertex. WebGL2 (OpenGL ES 3.0) has no base-vertex draw, so imgui_impl_opengl3
// does not say so there, and a window past 65,535 vertices (a big canvas, docs/roadmap/
// ARIADNE_CANVAS.md section 6) would be drawn with its indices wrapped.
//
// ImGuiOverlay says so on such a renderer too, and hands it the draw data through split(): each
// list whose commands use more than one vertex offset becomes one list per run of commands with the
// same offset, whose vertices and indices are that run's part of the original's (borrowed, not
// copied) and whose commands have no offset. The renderer draws the lists in order, so what it
// draws, and in what order, is what ImGui drew. GL-free: tested without a renderer.
#include <cstddef>
#include <memory>

struct ImDrawData;

namespace cvc {
namespace gl {

class ImGuiVtxSplit {
public:
  ImGuiVtxSplit();
  ~ImGuiVtxSplit();
  ImGuiVtxSplit(const ImGuiVtxSplit &) = delete;
  ImGuiVtxSplit &operator=(const ImGuiVtxSplit &) = delete;

  // `dd` with no command's vertex offset above 0, as above; `dd` itself when none had one. What it
  // returns borrows from `dd`'s lists: it holds until the next call, or until ImGui's next frame
  // changes them.
  ImDrawData *split(ImDrawData *dd);
  // How many lists the last split() made of lists that needed it (0 when it returned `dd`).
  std::size_t lists_made() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace gl
} // namespace cvc

#endif // CVC_GL_IMGUIVTXSPLIT_H
