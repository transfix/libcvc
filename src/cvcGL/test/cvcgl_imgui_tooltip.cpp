// ImGuiBackend's tooltips (ARIADNE_SPEC.md §10.2 `tooltip:`) on a bare ImGui context (no GL): a
// long tooltip wraps to fit the viewport and its window stays inside it, wherever the pointer
// rests: by each corner and each edge of the screen, and in the middle with a tooltip taller than
// the screen. A short tooltip is as ImGui always drew it: as wide as its text, beside the pointer.
//
// A tooltip with options (`tooltip:` as a map): kept to its max_width:, with its padding and fill,
// and a picture scaled down to fit the width, never enlarged.
//
// The check that failed before the wrap: "all of its text is inside its window", at each of the
// eight places. ImGui drew a long tooltip's text on one line and clipped it at the viewport's edge.
// The tooltip taller than the screen checks the other half of the fix, the move. With the text
// wrapped but not moved, "inside the viewport" fails. With no side of the pointer to go on, ImGui
// put it just below and right of the pointer, past the bottom and right edges. Both were checked
// against the code before the fix on 2026-12-26.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <map>
#include <string>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#define IMGUI_DEFINE_MATH_OPERATORS // ImVec2 + - *
#include <imgui.h>
#include <imgui_internal.h> // ImGuiWindow: the tooltip's window, its size and content size
#endif

namespace ari = cvc::ariadne;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI
const ImVec2 kView(1000.0f, 700.0f);

// The ImGui backend, keeping where each widget with a tooltip is: its rect, by the tooltip's first
// word.
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, ImRect> items;
  void set_tooltip(const char *text) override {
    const std::string t = text ? text : "";
    items[t.substr(0, t.find(' '))] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    ImGuiBackend::set_tooltip(text);
  }
  void set_tooltip_styled(const char *text, const ari::TooltipOptions &o) override {
    const std::string t = text ? text : "";
    items[t.substr(0, t.find(' '))] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    ImGuiBackend::set_tooltip_styled(text, o);
  }
};

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, "ui"};
  RecordingBackend be;
  explicit Session(ari::Widget root) {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = kView;
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    rt.set_backend(&be);
    rt.set_root(std::move(root));
    for (int f = 0; f < 4; ++f)
      frame(ImVec2(-1.0f, -1.0f));
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr); // with a shared imgui this clears ours too
    ImGui::DestroyContext(ctx);
  }
  void frame(ImVec2 mouse) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
    for (int i = 0; i < 20; ++i)
      rt.drain();
  }
  // The pointer resting at `at` long enough for a tooltip to show and settle at its size.
  void rest(ImVec2 at) {
    for (int i = 0; i < 6; ++i)
      frame(at);
  }
  // The tooltip showing now, if any: its window (ImGui names them ##Tooltip_<n>).
  ImGuiWindow *tooltip() {
    for (ImGuiWindow *w : GImGui->Windows)
      if ((w->Flags & ImGuiWindowFlags_Tooltip) && w->Active && !w->Hidden)
        return w;
    return nullptr;
  }
};

std::string str(ImVec2 v) {
  char b[64];
  std::snprintf(b, sizeof b, "%.0f,%.0f", v.x, v.y);
  return b;
}

std::string str(const ImRect &r) { return str(r.Min) + " to " + str(r.Max); }

// A sentence said n times: wider than the screen once n is past about 6.
std::string words(const char *first, int n) {
  std::string s = first;
  for (int i = 0; i < n; ++i)
    s += " the quick brown fox jumps over the lazy dog, and";
  return s + " ends here.";
}

// A window holding one checkbox with `tip` (and its options), at (x, y).
ari::Widget spot(const char *id, float x, float y, const std::string &label, std::string tip,
                 const ari::TooltipOptions &look = {}) {
  ari::Widget c = ari::checkbox(label, std::string("ui.") + id);
  c.tooltip = std::move(tip);
  c.tooltip_spec.look = look;
  if (!look.image.empty())
    c.tooltip_spec.image_src = look.image;
  ari::Widget w = ari::window(id, {c});
  w.id = id;
  w.has_pos = true;
  w.pos_x = x;
  w.pos_y = y;
  w.size.w = ari::Extent{ari::Unit::Px, 200.0f};
  w.size.h = ari::Extent{ari::Unit::Px, 70.0f};
  return w;
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  // Long tooltips by each corner and edge (a window at each, its checkbox's far side near the
  // screen's edge), a short one and one taller than the screen, in the middle.
  struct Spot {
    const char *id;
    float x, y;
    bool right; // the pointer on the item's right end, else its left
  };
  const std::vector<Spot> spots = {
      {"TL", 4.0f, 4.0f, false},    {"T", 400.0f, 4.0f, false},   {"TR", 796.0f, 4.0f, true},
      {"L", 4.0f, 315.0f, false},   {"R", 796.0f, 315.0f, true},  {"BL", 4.0f, 626.0f, false},
      {"B", 400.0f, 626.0f, false}, {"BR", 796.0f, 626.0f, true},
  };
  std::vector<ari::Widget> wins;
  for (const Spot &s : spots)
    wins.push_back(spot(s.id, s.x, s.y, std::string("long tooltip ") + s.id, words(s.id, 25)));
  wins.push_back(spot("SHORT", 400.0f, 200.0f, "short tooltip", "SHORT tip"));
  wins.push_back(spot("TALL", 400.0f, 430.0f, "tall tooltip", words("TALL", 400)));
  // With options: a long one kept to 300 px, its padding 12 px, its fill red, no border; and two
  // with a picture, one 400 x 200 kept to 240 px, one 32 x 16 that it is not enlarged past.
  ari::TooltipOptions narrow;
  narrow.max_width.value = 300.0f;
  narrow.pad_x = narrow.pad_y = 12.0f;
  narrow.background.set = true;
  narrow.background.rgb[0] = 1.0f;
  narrow.no_border = true;
  wins.push_back(spot("NARROW", 100.0f, 120.0f, "narrow tooltip", words("NARROW", 12), narrow));
  ari::TooltipOptions pic;
  pic.max_width.value = 240.0f;
  pic.image = "wide";
  wins.push_back(spot("PIC", 100.0f, 480.0f, "picture tooltip", "PIC caption", pic));
  ari::TooltipOptions small;
  small.image = "small";
  wins.push_back(spot("SMALL", 700.0f, 200.0f, "small picture", "SMALL", small));
  Session s(ari::group(std::move(wins)));
  {
    const std::vector<unsigned char> px(400 * 200 * 3, 128);
    s.be.set_image("wide", cvc::image(400, 200, cvc::image::pixel_format::RGB,
                                      cvc::image::data_type::u8, px.data()));
    s.be.set_image("small", cvc::image(32, 16, cvc::image::pixel_format::RGB,
                                       cvc::image::data_type::u8, px.data()));
  }

  const ImGuiStyle &st = ImGui::GetStyle();
  const ImVec2 pad = st.WindowPadding;
  // Where ImGui lets a tooltip go: the viewport less its safe-area margin.
  const ImRect allowed(st.DisplaySafeAreaPadding, kView - st.DisplaySafeAreaPadding);
  const float line = ImGui::GetTextLineHeight();

  // The short tooltip: as wide as its text, beside the pointer (ImGui's own place for it: right of
  // the pointer's 24 px, 10 px below it), as before.
  {
    const ImRect item = s.be.items["SHORT"];
    const ImVec2 at(item.Min.x + 3.0f, item.GetCenter().y);
    s.rest(at);
    ImGuiWindow *t = s.tooltip();
    const float want = ImGui::CalcTextSize("SHORT tip").x + 2.0f * pad.x;
    chk(t && std::fabs(t->SizeFull.x - want) < 1.5f &&
            std::fabs(t->SizeFull.y - (line + 2.0f * pad.y)) < 1.5f,
        "a short tooltip is as wide as its text, one line (" + (t ? str(t->SizeFull) : "none") +
            ")");
    chk(t && std::fabs(t->Pos.x - (at.x + 24.0f)) < 1.5f &&
            std::fabs(t->Pos.y - (at.y + 10.0f)) < 1.5f,
        "and beside the pointer, where ImGui puts one (" + (t ? str(t->Pos) : "none") + ")");
  }

  for (const Spot &p : spots) {
    const ImRect item = s.be.items[p.id];
    if (item.GetWidth() <= 0.0f) {
      chk(false, std::string(p.id) + ": the checkbox with the tooltip was drawn");
      continue;
    }
    const ImVec2 at(p.right ? item.Max.x - 3.0f : item.Min.x + 3.0f, item.GetCenter().y);
    s.rest(at);
    ImGuiWindow *t = s.tooltip();
    const std::string where = std::string(p.id) + " (pointer at " + str(at) + "): ";
    if (!t) {
      chk(false, where + "a tooltip shows");
      continue;
    }
    const ImRect r(t->Pos, t->Pos + t->SizeFull);
    chk(allowed.Contains(r), where + "the long tooltip is inside the viewport (" + str(r) + ")");
    chk(t->ContentSize.x <= t->SizeFull.x - 2.0f * pad.x + 1.0f &&
            t->ContentSize.y <= t->SizeFull.y - 2.0f * pad.y + 1.0f,
        where + "all of its text is inside its window (text " + str(t->ContentSize) + ", window " +
            str(t->SizeFull) + ")");
    chk(t->ContentSize.y > 2.5f * line,
        where + "wrapped onto several lines (" + std::to_string(t->ContentSize.y / line) + ")");
    chk(!r.Contains(at), where + "and off the pointer");
  }

  // Taller than the screen: as tall as ImGui lets a tooltip be (its work area, which a main menu
  // bar shortens, less the safe-area margins), inside the viewport, the text past its foot cut.
  {
    const ImRect item = s.be.items["TALL"];
    const ImVec2 at(item.Min.x + 3.0f, item.GetCenter().y);
    s.rest(at);
    ImGuiWindow *t = s.tooltip();
    const ImRect r = t ? ImRect(t->Pos, t->Pos + t->SizeFull) : ImRect();
    const float tallest =
        std::min(allowed.GetHeight(), ImGui::GetMainViewport()->WorkSize.y -
                                          2.0f * ImGui::GetStyle().DisplaySafeAreaPadding.y);
    chk(t && allowed.Contains(r),
        "a tooltip taller than the screen is inside the viewport (" + str(r) + ")");
    chk(t && std::fabs(r.GetHeight() - tallest) < 1.5f && t->ContentSize.y > r.GetHeight() &&
            t->ContentSize.x <= t->SizeFull.x - 2.0f * pad.x + 1.0f,
        "as tall as a tooltip may be (" + std::to_string(tallest) +
            "), cut there, its lines as wide as the window (text " +
            (t ? str(t->ContentSize) : "") + ")");
    chk(t && !t->ScrollbarY, "with no scroll bar");
  }

  // §10.2 with options: no wider than max_width:, its padding and fill, every line inside it.
  {
    const ImRect item = s.be.items["NARROW"];
    const ImVec2 at(item.Min.x + 3.0f, item.GetCenter().y);
    s.rest(at);
    ImGuiWindow *t = s.tooltip();
    const ImRect r = t ? ImRect(t->Pos, t->Pos + t->SizeFull) : ImRect();
    chk(t && r.GetWidth() <= 300.5f && r.GetWidth() > 250.0f,
        "max_width: 300 keeps a long tooltip to 300 px (" + str(r) + ")");
    chk(t && std::fabs(t->WindowPadding.x - 12.0f) < 0.5f &&
            std::fabs(t->WindowPadding.y - 12.0f) < 0.5f,
        "with its padding (" + (t ? str(t->WindowPadding) : "none") + ")");
    chk(t && t->ContentSize.x <= t->SizeFull.x - 24.0f + 1.0f && t->ContentSize.y > 2.5f * line,
        "its text wrapped inside it (text " + (t ? str(t->ContentSize) : "") + ")");
    chk(t && allowed.Contains(r), "inside the viewport");
    chk(t && t->WindowBorderSize == 0.0f, "border: none");
    const ImU32 red = ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 0.0f, 0.0f, 1.0f));
    chk(t && t->DrawList->VtxBuffer.Size > 0 && t->DrawList->VtxBuffer[0].col == red,
        "its fill is the background: colour");
  }
  // The picture: scaled down to the width inside 240 px, its shape kept, above the text.
  {
    const ImRect item = s.be.items["PIC"];
    const ImVec2 at(item.Min.x + 3.0f, item.GetCenter().y);
    s.rest(at);
    ImGuiWindow *t = s.tooltip();
    const float wrap = 240.0f - 2.0f * pad.x;
    const float pic_h = std::floor(200.0f * wrap / 400.0f);
    const float want_h = pic_h + st.ItemSpacing.y + line;
    chk(t && t->SizeFull.x <= 240.5f && std::fabs(t->ContentSize.x - std::floor(wrap)) < 1.5f,
        "a wide picture is scaled to the tooltip's width (" + (t ? str(t->ContentSize) : "") + ")");
    chk(t && std::fabs(t->ContentSize.y - want_h) < 1.5f,
        "its shape kept, the text below it (height " + (t ? str(t->ContentSize) : "") + ", want " +
            std::to_string(want_h) + ")");
  }
  {
    const ImRect item = s.be.items["SMALL"];
    const ImVec2 at(item.Min.x + 3.0f, item.GetCenter().y);
    s.rest(at);
    ImGuiWindow *t = s.tooltip();
    const float want_w = std::max(32.0f, ImGui::CalcTextSize("SMALL").x);
    chk(t && std::fabs(t->ContentSize.x - want_w) < 1.5f &&
            std::fabs(t->ContentSize.y - (16.0f + st.ItemSpacing.y + line)) < 1.5f,
        "a small picture is never enlarged (" + (t ? str(t->ContentSize) : "") + ")");
  }

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
