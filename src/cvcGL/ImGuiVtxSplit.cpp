// ImGuiVtxSplit (see the header): ImGui's draw data for a renderer with 16-bit indices and no base
// vertex (WebGL2), each list's runs of one vertex offset handed over as lists of their own.
#include <algorithm>
#include <cvc/gl/ImGuiVtxSplit.h>
#include <memory>
#include <vector>

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace cvc {
namespace gl {

#ifdef CVC_ENABLE_IMGUI
namespace {

// A list that borrows another's vertices and indices lets them go (it never frees them) before it
// is used again or destroyed.
void let_go(ImDrawList &l) {
  l.VtxBuffer.Data = nullptr;
  l.VtxBuffer.Size = l.VtxBuffer.Capacity = 0;
  l.IdxBuffer.Data = nullptr;
  l.IdxBuffer.Size = l.IdxBuffer.Capacity = 0;
}

bool uses_offsets(const ImDrawList *l) {
  for (const ImDrawCmd &c : l->CmdBuffer)
    if (c.VtxOffset != 0)
      return true;
  return false;
}

} // namespace

struct ImGuiVtxSplit::Impl {
  std::vector<std::unique_ptr<ImDrawList>> pool; // the lists made, kept from call to call
  std::size_t used = 0, made = 0;
  ImDrawData out;

  ~Impl() {
    for (std::unique_ptr<ImDrawList> &l : pool)
      let_go(*l);
  }
  ImDrawList &next(ImDrawListSharedData *shared) {
    if (used == pool.size())
      pool.push_back(std::make_unique<ImDrawList>(shared));
    ImDrawList &l = *pool[used++];
    let_go(l);
    l.CmdBuffer.resize(0);
    return l;
  }
};
#else
struct ImGuiVtxSplit::Impl {
  std::size_t made = 0;
};
#endif

ImGuiVtxSplit::ImGuiVtxSplit() : impl_(std::make_unique<Impl>()) {}
ImGuiVtxSplit::~ImGuiVtxSplit() = default;

std::size_t ImGuiVtxSplit::lists_made() const { return impl_->made; }

ImDrawData *ImGuiVtxSplit::split(ImDrawData *dd) {
#ifdef CVC_ENABLE_IMGUI
  Impl &m = *impl_;
  m.made = 0;
  if (!dd)
    return dd;
  bool need = false;
  for (const ImDrawList *l : dd->CmdLists)
    need = need || uses_offsets(l);
  if (!need)
    return dd;
  for (std::size_t i = 0; i < m.used; ++i)
    let_go(*m.pool[i]);
  m.used = 0;

  ImDrawData &o = m.out;
  o.Valid = dd->Valid;
  o.FrameCount = dd->FrameCount;
  o.DisplayPos = dd->DisplayPos;
  o.DisplaySize = dd->DisplaySize;
  o.FramebufferScale = dd->FramebufferScale;
  o.OwnerViewport = dd->OwnerViewport;
  o.Textures = dd->Textures;
  o.CmdLists.resize(0);
  o.TotalVtxCount = o.TotalIdxCount = 0;
  const auto add = [&o](ImDrawList *l) {
    o.CmdLists.push_back(l);
    o.TotalVtxCount += l->VtxBuffer.Size;
    o.TotalIdxCount += l->IdxBuffer.Size;
  };
  for (ImDrawList *l : dd->CmdLists) {
    if (!uses_offsets(l)) {
      add(l);
      continue;
    }
    // Each run of commands with one vertex offset (they need not rise: a splitter's channels,
    // merged, keep their own), as a list of the run's indices and the vertices they reach.
    const int n = l->CmdBuffer.Size;
    for (int c0 = 0; c0 < n;) {
      const unsigned int v0 = l->CmdBuffer[c0].VtxOffset;
      unsigned int i0 = l->CmdBuffer[c0].IdxOffset, i1 = i0;
      int c1 = c0;
      for (; c1 < n && l->CmdBuffer[c1].VtxOffset == v0; ++c1) {
        const ImDrawCmd &c = l->CmdBuffer[c1];
        i0 = std::min(i0, c.IdxOffset);
        i1 = std::max(i1, c.IdxOffset + c.ElemCount);
      }
      i1 = std::min(i1, static_cast<unsigned int>(l->IdxBuffer.Size));
      i0 = std::min(i0, i1);
      unsigned int top = 0;
      for (unsigned int k = i0; k < i1; ++k)
        top = std::max(top, static_cast<unsigned int>(l->IdxBuffer.Data[k]));
      const unsigned int room =
          v0 < static_cast<unsigned int>(l->VtxBuffer.Size) ? l->VtxBuffer.Size - v0 : 0u;
      const unsigned int verts = i1 > i0 ? std::min(top + 1, room) : 0u;
      ImDrawList &r = m.next(l->_Data);
      r.Flags = l->Flags;
      r.VtxBuffer.Data =
          l->VtxBuffer.Data + std::min(v0, static_cast<unsigned int>(l->VtxBuffer.Size));
      r.VtxBuffer.Size = r.VtxBuffer.Capacity = static_cast<int>(verts);
      r.IdxBuffer.Data = l->IdxBuffer.Data + i0;
      r.IdxBuffer.Size = r.IdxBuffer.Capacity = static_cast<int>(i1 - i0);
      for (int c = c0; c < c1; ++c) {
        ImDrawCmd cmd = l->CmdBuffer[c];
        cmd.VtxOffset = 0;
        cmd.IdxOffset = std::max(cmd.IdxOffset, i0) - i0;
        r.CmdBuffer.push_back(cmd);
      }
      add(&r);
      ++m.made;
      c0 = c1;
    }
  }
#ifndef IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  o.CmdListsCount = o.CmdLists.Size;
#endif
  return &o;
#else
  return dd;
#endif
}

} // namespace gl
} // namespace cvc
