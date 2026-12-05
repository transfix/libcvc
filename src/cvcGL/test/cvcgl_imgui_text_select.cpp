/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// Windows move by their title bar, and a drag over an Ariadne text selects a part of it
// (docs/ARIADNE.md §5.9, §5.28).
// - ImGuiOverlay, on an offscreen view (no window, no GL; the test runs ImGui's frames on the
//   overlay's own context): a drag over a window's body leaves the window where it was, with a
//   mouse as with a finger, in touch mode or not; a drag by its title bar moves it. A window with
//   no title bar still moves from anywhere, as ImGui has it, and so does one that asks to
//   (cvc::gl::ui::DragWindowAnywhere).
// - ImGuiBackend on a bare ImGui context, driven by the synthesized mouse and keys: a drag over a
//   text selects from the press to the pointer, highlighted under the text, and leaves its window
//   where it was; Ctrl+C (Cmd+C on a Mac) and the context menu's Copy copy the selection; a click
//   elsewhere clears it; a double click selects a word, Ctrl+A after a click all of it. The same in
//   a rich text and across a text view's lines. A `drag_anywhere: true` window moves when its text
//   is dragged, and selects nothing; a finger's drag selects nothing either. The clipboard is the
//   test's own, in memory.
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ImGuiBinding.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>
#ifdef CVC_ENABLE_IMGUI
#define IMGUI_DEFINE_MATH_OPERATORS // ImVec2 + - *
#include <imgui.h>
#include <imgui_internal.h> // FindWindowByName, TitleBarRect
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
std::string str(ImVec2 v) {
  return "(" + std::to_string(static_cast<int>(v.x)) + ", " +
         std::to_string(static_cast<int>(v.y)) + ")";
}
bool near(ImVec2 a, ImVec2 b) { return ImFabs(a.x - b.x) < 0.5f && ImFabs(a.y - b.y) < 0.5f; }

// A press at FROM, the pointer moved to TO in steps with the button held, and a release, from
// SOURCE; FRAME() runs one frame.
template <class Frame>
void drag_with(Frame &&frame, ImVec2 from, ImVec2 to, ImGuiMouseSource source) {
  ImGuiIO &io = ImGui::GetIO();
  io.AddMouseSourceEvent(source);
  io.AddMousePosEvent(from.x, from.y);
  frame();
  io.AddMouseSourceEvent(source);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  for (int i = 1; i <= 6; ++i) {
    io.AddMouseSourceEvent(source);
    io.AddMousePosEvent(from.x + (to.x - from.x) * i / 6.0f, from.y + (to.y - from.y) * i / 6.0f);
    frame();
  }
  io.AddMouseSourceEvent(source);
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  frame();
  io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
}

// ---- ImGuiOverlay: its windows move by their title bar ----

struct Overlay {
  cvc::app app;
  cvc::gl::SceneGraph sg{app, "text_select"};
  cvc::gl::SceneRenderer view{sg, 640, 480, /*offscreen=*/true, "main"};
  vtkSmartPointer<vtkRenderWindowInteractor> iren;
  std::unique_ptr<cvc::gl::ImGuiOverlay> ui;

  Overlay() {
    iren = vtkSmartPointer<vtkRenderWindowInteractor>::New();
    iren->SetRenderWindow(view.renderWindow()); // before the overlay, which looks for it
    ui = std::make_unique<cvc::gl::ImGuiOverlay>(view);
    ui->setVisible(true);
    // This test's imgui and cvcGL's: on Windows each binary links its own, with its own current
    // context.
    ImGui::SetCurrentContext(ui->imguiContext());
    cvc::gl::ImGuiBackend::setImGuiContext(ui->imguiContext());
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(640.0f, 480.0f);
    // As the overlay's renderer does: the fonts are baked as they are drawn. No GL uploads them.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    frame();
    frame();
  }
  ~Overlay() {
    ImGui::SetCurrentContext(nullptr);
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
  }
  void frame() {
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    const auto window = [](const char *name, ImVec2 at, ImGuiWindowFlags flags, bool anywhere) {
      ImGui::SetNextWindowPos(at, ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowSize(ImVec2(200.0f, 120.0f), ImGuiCond_FirstUseEver);
      ImGui::Begin(name, nullptr, flags);
      if (anywhere)
        cvc::gl::ui::DragWindowAnywhere(); // cvcGL's, on cvcGL's context
      ImGui::TextUnformatted("some text in its body");
      ImGui::End();
    };
    window("Titled", ImVec2(20.0f, 20.0f), 0, false);
    window("Anywhere", ImVec2(260.0f, 20.0f), 0, true);
    window("Bare", ImVec2(20.0f, 240.0f), ImGuiWindowFlags_NoTitleBar, false);
    ImGui::Render();
  }
  ImGuiWindow *win(const char *name) { return ImGui::FindWindowByName(name); }
  // Drag window NAME by its title bar (TITLE) or its body by D, from SOURCE: how far it moved.
  ImVec2 moved(const char *name, bool title, ImVec2 d, ImGuiMouseSource source) {
    ImGuiWindow *w = win(name);
    if (!w)
      return ImVec2(-1.0f, -1.0f);
    const ImVec2 before = w->Pos;
    const ImVec2 from = title ? w->TitleBarRect().GetCenter() : w->Pos + w->Size * 0.6f;
    drag_with([&] { frame(); }, from, from + d, source);
    return w->Pos - before;
  }
};

void overlay_moves() {
  Overlay o;
  if (!o.ui->enabled()) {
    chk(false, "the overlay is enabled");
    return;
  }
  chk(ImGui::GetIO().ConfigWindowsMoveFromTitleBarOnly,
      "the overlay moves windows by their title bar only");
  const ImVec2 d(40.0f, 30.0f);
  for (const bool touch : {false, true}) {
    o.ui->setTouchMode(touch);
    o.frame();
    const std::string mode = touch ? " (touch mode)" : " (desktop)";
    for (const ImGuiMouseSource src : {ImGuiMouseSource_Mouse, ImGuiMouseSource_TouchScreen}) {
      const std::string by = src == ImGuiMouseSource_Mouse ? ", a mouse" : ", a finger";
      const ImVec2 body = o.moved("Titled", false, d, src);
      chk(near(body, ImVec2(0.0f, 0.0f)), "a drag over a window's body leaves it where it was" +
                                              mode + by + ": moved " + str(body));
      const ImVec2 title = o.moved("Titled", true, d, src);
      chk(near(title, d), "a drag by its title bar moves it" + mode + by + ": moved " + str(title));
    }
  }
  o.ui->setTouchMode(false);
  o.frame();
  const ImVec2 any = o.moved("Anywhere", false, d, ImGuiMouseSource_Mouse);
  chk(near(any, d), "DragWindowAnywhere: a drag over its body moves it: moved " + str(any));
  const ImVec2 bare = o.moved("Bare", false, d, ImGuiMouseSource_Mouse);
  chk(near(bare, d),
      "a window with no title bar moves from its body, as ImGui has it: moved " + str(bare));
}

// ---- ImGuiBackend: a text selected in place ----

struct Rect {
  ImVec2 lo, hi;
  ImVec2 mid() const { return ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f); }
};

// The ImGui backend, keeping where each thing was drawn last: the texts, the rich text, the text
// view, and this frame's and the last frame's context menu items (by label).
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, Rect> at;
  std::map<std::string, Rect> items, drawn;
  void record(const std::string &k) { at[k] = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}; }
  void begin_frame() override {
    drawn.swap(items);
    items.clear();
    ImGuiBackend::begin_frame();
  }
  void context_item_drawn(const char *label, const float r[4]) override {
    items[label] = {ImVec2(r[0], r[1]), ImVec2(r[2], r[3])};
  }
  void text_line(const char *t) override {
    ImGuiBackend::text_line(t);
    record(std::string("text:") + t);
  }
  ari::RichTextEvent rich_text(const std::vector<ari::TextRun> &runs,
                               const ari::RichTextOptions &o) override {
    const ari::RichTextEvent ev = ImGuiBackend::rich_text(runs, o);
    record("rich");
    return ev;
  }
  ari::TextViewEvent text_view(const char *label, const char *key, const std::string &text,
                               const ari::TextViewOptions &o) override {
    const ari::TextViewEvent e = ImGuiBackend::text_view(label, key, text, o);
    record("view");
    return e;
  }
};

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, ""};
  RecordingBackend be;
  std::string clipboard; // the context's clipboard (Platform_ClipboardUserData)
  explicit Session(ari::Widget root) {
    ImGui::SetCurrentContext(ctx);
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(900.0f, 700.0f);
    io.IniFilename = nullptr;
    io.ConfigWindowsMoveFromTitleBarOnly = true; // as ImGuiOverlay sets it
    ImGuiPlatformIO &pio = ImGui::GetPlatformIO();
    pio.Platform_ClipboardUserData = &clipboard;
    pio.Platform_SetClipboardTextFn = [](ImGuiContext *, const char *t) {
      *static_cast<std::string *>(ImGui::GetPlatformIO().Platform_ClipboardUserData) = t ? t : "";
    };
    pio.Platform_GetClipboardTextFn = [](ImGuiContext *) -> const char * {
      return static_cast<std::string *>(ImGui::GetPlatformIO().Platform_ClipboardUserData)->c_str();
    };
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    rt.set_backend(&be);
    rt.set_root(std::move(root));
    frames(3);
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
    ImGui::DestroyContext(ctx);
  }
  void frame() {
    ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
    rt.drain();
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  void move(ImVec2 p) {
    ImGui::GetIO().AddMousePosEvent(p.x, p.y);
    frame();
  }
  void click(ImVec2 p, int button = 0) {
    ImGuiIO &io = ImGui::GetIO();
    move(p);
    io.AddMouseButtonEvent(button, true);
    frame();
    io.AddMouseButtonEvent(button, false);
    frames(2);
  }
  void drag(ImVec2 from, ImVec2 to, ImGuiMouseSource source = ImGuiMouseSource_Mouse) {
    drag_with([&] { frame(); }, from, to, source);
  }
  bool has_item(const std::string &label) const { return be.drawn.count(label) != 0; }
  void pick(const std::string &label) {
    if (!has_item(label)) {
      chk(false, "the menu has " + label);
      return;
    }
    click(be.drawn[label].mid());
  }
  // The shortcut key (Ctrl, Cmd on a Mac) with K.
  void shortcut(ImGuiKey k) {
    ImGuiIO &io = ImGui::GetIO();
    // With ConfigMacOSXBehaviors, AddKeyEvent swaps Cmd and Ctrl: a Mac's Cmd arrives as Super.
    const ImGuiKey mod = io.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    io.AddKeyEvent(mod, true);
    io.AddKeyEvent(k, true);
    frame();
    io.AddKeyEvent(k, false);
    io.AddKeyEvent(mod, false);
    frame();
  }
  // Copy (the shortcut with C) into a clipboard holding "-": what it put there.
  std::string copy_keys() {
    clipboard = "-";
    shortcut(ImGuiKey_C);
    return clipboard;
  }
  // Copy with the keys: whether it copied WANT, checked as WHAT.
  void copies(const std::string &want, const std::string &what) {
    const std::string got = copy_keys();
    chk(got == want, what + ": '" + got + "'");
  }
  void set(const char *path, const std::string &v) { cvc::state::instance(app)(path).value(v); }
  ImGuiWindow *window(const char *name) { return ImGui::FindWindowByName(name); }
  // How many vertices the last frame drew in the selection's colour.
  int highlighted() const {
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
    int n = 0;
    if (const ImDrawData *dd = ImGui::GetDrawData())
      for (const ImDrawList *dl : dd->CmdLists)
        for (const ImDrawVert &v : dl->VtxBuffer)
          n += v.col == col ? 1 : 0;
    return n;
  }
};

// Where byte K of TEXT starts, drawn from X0 in the current font: just inside the glyph before it
// (BEFORE) or just inside the one after it, so a press there lands on that boundary.
float at_byte(float x0, const std::string &text, std::size_t k, bool before) {
  const float x = x0 + ImGui::CalcTextSize(text.c_str(), text.c_str() + k).x;
  if (before && k > 0)
    return x - 0.25f * ImGui::CalcTextSize(text.c_str() + k - 1, text.c_str() + k).x;
  if (!before && k < text.size())
    return x + 0.25f * ImGui::CalcTextSize(text.c_str() + k, text.c_str() + k + 1).x;
  return x;
}

ari::Widget placed(ari::Widget w, float x, float y, float wd, float h) {
  w.size.w = {ari::Unit::Px, wd};
  w.size.h = {ari::Unit::Px, h};
  w.has_pos = true;
  w.pos_x = x;
  w.pos_y = y;
  return w;
}

void select_in_place() {
  const std::string line = "hello brave new world";
  ari::Widget rich = ari::text("");
  rich.has_runs = true;
  rich.runs = {ari::TextRunSpec{"plain "}, ari::TextRunSpec{"bold", "bold"},
               ari::TextRunSpec{" tail"}};
  ari::Widget notes =
      placed(ari::window("Notes", {ari::text(line), rich, ari::text_view("##log", "log"),
                                   ari::text("the end")}),
             20, 20, 460, 380);
  ari::Widget mover = ari::window("Mover", {ari::text("drag me anywhere")});
  mover.drag_anywhere = true;
  mover = placed(mover, 520, 20, 300, 120);
  Session s(ari::group({notes, mover}));
  s.set("log", "alpha line\nbeta line\ngamma line");
  s.frames(4);

  ImGuiWindow *nw = s.window("Notes###Notes");
  ImGuiWindow *mw = s.window("Mover###Mover");
  chk(nw && mw, "both windows are drawn");
  if (!nw || !mw)
    return;
  chk(s.highlighted() == 0, "nothing is highlighted before a selection");

  // A drag over "brave" selects it, and leaves the window where it was.
  const Rect t = s.be.at["text:" + line];
  const float ty = t.mid().y;
  const ImVec2 npos = nw->Pos;
  s.drag(ImVec2(at_byte(t.lo.x, line, 6, false), ty), ImVec2(at_byte(t.lo.x, line, 11, true), ty));
  chk(near(nw->Pos, npos), "a drag over a text leaves its window where it was: " + str(nw->Pos));
  chk(s.highlighted() > 0, "the selection is highlighted");
  s.copies("brave", "Ctrl+C copies the part selected");

  // The context menu's Copy copies it too, and Select text... is still there.
  s.click(t.mid(), 1);
  chk(s.has_item("Copy") && s.has_item("Select text..."), "a text's menu: Copy, Select text...");
  s.clipboard.clear();
  s.pick("Copy");
  chk(s.clipboard == "brave", "its Copy copies the part selected: '" + s.clipboard + "'");

  // A click elsewhere clears it: nothing highlighted, Ctrl+C copies nothing, Copy copies it all.
  s.drag(ImVec2(at_byte(t.lo.x, line, 0, false), ty), ImVec2(at_byte(t.lo.x, line, 5, true), ty));
  s.copies("hello", "a new drag selects anew");
  const Rect end = s.be.at["text:the end"];
  s.click(ImVec2(end.hi.x + 40.0f, end.mid().y)); // the window's empty body, right of a text
  chk(s.highlighted() == 0, "a click elsewhere clears it");
  s.copies("-", "and Ctrl+C copies nothing then");
  s.click(t.mid(), 1);
  s.clipboard.clear();
  s.pick("Copy");
  chk(s.clipboard == line, "and the menu's Copy copies the whole text: '" + s.clipboard + "'");

  // A double click selects a word; Ctrl+A after a click, all of the text.
  const ImVec2 w_world(at_byte(t.lo.x, line, 18, false), ty);
  s.frames(30); // past the double-click time
  s.click(w_world);
  s.click(w_world);
  s.copies("world", "a double click selects a word");
  s.frames(30);
  s.click(w_world);
  s.shortcut(ImGuiKey_A);
  s.copies(line, "Ctrl+A after a click selects all of it");

  // A rich text: the bytes of its runs, across a bold run.
  const Rect r = s.be.at["rich"];
  const std::string shown = "plain bold tail";
  s.frames(30);
  s.drag(ImVec2(at_byte(r.lo.x, shown, 6, false), r.mid().y),
         ImVec2(at_byte(r.lo.x, shown, 10, true), r.mid().y));
  s.copies("bold", "a drag over a rich text selects its runs' text");

  // A text view: across its lines, from "line" on the first to "beta" on the second.
  const Rect v = s.be.at["view"];
  const ImGuiStyle &st = ImGui::GetStyle();
  const float lh = ImGui::GetTextLineHeightWithSpacing();
  const float vx = v.lo.x + st.WindowPadding.x;
  const float vy = v.lo.y + st.WindowPadding.y + 0.5f * ImGui::GetFontSize();
  s.drag(ImVec2(at_byte(vx, "alpha line", 6, false), vy),
         ImVec2(at_byte(vx, "beta line", 4, true), vy + lh));
  chk(s.highlighted() > 0, "a text view's selection is highlighted");
  s.copies("line\nbeta", "a drag across a text view's lines selects across them");
  s.click(ImVec2(vx + 20.0f, vy + lh), 1);
  chk(s.has_item("Copy") && s.has_item("Copy line") && s.has_item("Copy all"),
      "a text view's menu with a selection: Copy, Copy line, Copy all");
  s.clipboard.clear();
  s.pick("Copy");
  chk(s.clipboard == "line\nbeta", "its Copy copies the part selected: '" + s.clipboard + "'");

  // A finger's drag over a text selects nothing (it scrolls, and a long press opens the menu).
  s.frames(30);
  s.drag(ImVec2(at_byte(t.lo.x, line, 6, false), ty), ImVec2(at_byte(t.lo.x, line, 11, true), ty),
         ImGuiMouseSource_TouchScreen);
  chk(s.highlighted() == 0, "a finger's drag over a text highlights nothing");
  s.copies("-", "and selects nothing");

  // `drag_anywhere: true`: a drag over its text moves the window, and selects nothing.
  const Rect mt = s.be.at["text:drag me anywhere"];
  const ImVec2 mpos = mw->Pos;
  s.drag(mt.mid(), mt.mid() + ImVec2(30.0f, 40.0f));
  chk(near(mw->Pos, mpos + ImVec2(30.0f, 40.0f)),
      "drag_anywhere: a drag over its text moves the window: " + str(mw->Pos - mpos));
  chk(s.highlighted() == 0, "and highlights nothing");
  s.copies("-", "and selects nothing");

  // The title bar still moves a window.
  const ImVec2 before = nw->Pos;
  const ImVec2 grab = nw->TitleBarRect().GetCenter();
  s.drag(grab, grab + ImVec2(25.0f, 15.0f));
  chk(near(nw->Pos, before + ImVec2(25.0f, 15.0f)),
      "a drag by its title bar moves a window: " + str(nw->Pos - before));
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  overlay_moves();
  select_in_place();
  std::printf("%s (%d failures)\n", failures ? "FAILED" : "passed", failures);
  return failures ? 1 : 0;
#endif
}
