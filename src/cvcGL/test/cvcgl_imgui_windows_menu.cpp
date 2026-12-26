// ImGuiBackend + the built-in Windows menu (docs/ARIADNE.md §5.9) on a bare ImGui context (no GL):
// a window closed with its X is not drawn, and clicking its item in the Windows menu (mouse events
// through ImGui, as a user would) opens it again, in its place among the windows with no pos:, and
// in front. Picking an open window brings it to the front, and so does maximizing one. A document
// with a closable window and no menubar gets a menubar for it. A window raised without the focus
// (raise_next_window) comes in front and leaves the keys where they were.
// ARIADNE_SHELL_SH20.md: a press on the main view (posted as arigl posts it: unmarked unless ImGui
// wanted the pointer) leaves no window focused from the next frame, and a click on a window takes
// the focus again; a right-click on the void is a press on the main view; the focused window
// closing passes the focus to the one before; a click and a press in one frame, the later wins; the
// menu bar takes no focus; the Windows menu's Main view.
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <map>
#include <string>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // ImGuiWindow: is a window drawn this frame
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
// The ImGui backend, noting where it drew each menu title (while its menu is closed: an open menu's
// last item is its popup) and each menu item, so the test can click them. `lift` is a window's id
// to raise once without the focus, as the core does behind a sheet (ARIADNE_SHELL.md 4.12).
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, ImVec2> at;
  std::string lift;
  bool begin_window(const char *title, const char *id, const ari::Size &size, float border,
                    bool *p_open) override {
    if (!lift.empty() && lift == id) {
      raise_next_window();
      lift.clear();
    }
    return ImGuiBackend::begin_window(title, id, size, border, p_open);
  }
  void mark(const char *label) {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    at[label] = ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
  }
  bool begin_menu(const char *label) override {
    const bool open = ImGuiBackend::begin_menu(label);
    if (!open)
      mark(label);
    return open;
  }
  ari::BoolEdit menu_item_toggle(const char *label, bool current) override {
    const ari::BoolEdit e = ImGuiBackend::menu_item_toggle(label, current);
    mark(label);
    return e;
  }
  bool menu_item_action(const char *label) override {
    const bool hit = ImGuiBackend::menu_item_action(label);
    mark(label);
    return hit;
  }
};

ImGuiWindow *window_of(const std::string &id) {
  for (ImGuiWindow *w : GImGui->Windows) {
    const std::string n = w->Name;
    const std::size_t at = n.find("###");
    if (at != std::string::npos && n.substr(at + 3) == id)
      return w;
  }
  return nullptr;
}

bool drawn(const std::string &id) {
  const ImGuiWindow *w = window_of(id);
  return w && w->WasActive && w->Active;
}

bool overlap(const ImGuiWindow *a, const ImGuiWindow *b) {
  return a->Pos.x < b->Pos.x + b->Size.x && b->Pos.x < a->Pos.x + a->Size.x &&
         a->Pos.y < b->Pos.y + b->Size.y && b->Pos.y < a->Pos.y + a->Size.y;
}

// `a` is drawn over `b`: later in ImGui's display order.
bool in_front(const ImGuiWindow *a, const ImGuiWindow *b) {
  return GImGui->Windows.index_from_ptr(GImGui->Windows.find(const_cast<ImGuiWindow *>(a))) >
         GImGui->Windows.index_from_ptr(GImGui->Windows.find(const_cast<ImGuiWindow *>(b)));
}

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, "ui"};
  RecordingBackend be;
  explicit Session(ari::Widget root) {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    rt.set_backend(&be);
    rt.set_root(std::move(root));
    for (int f = 0; f < 4; ++f)
      frame(ImVec2(990.0f, 690.0f), false);
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr); // with a shared imgui this clears ours too
    ImGui::DestroyContext(ctx);
  }
  void frame(ImVec2 mouse, bool down) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
  }
  // Move over `label` (where it was last drawn), press, release, and let the UI settle a frame.
  bool click(const std::string &label) {
    const auto it = be.at.find(label);
    if (it == be.at.end())
      return false;
    press_at(it->second);
    return true;
  }
  // SH20: a press at `p` as arigl takes it: ImGui sees it, and the document gets it marked ui when
  // ImGui wanted the pointer there (its last frame's answer, as SDL's poll reads it). `right`: the
  // right button, with no release (a menu may open).
  void press_at(ImVec2 p, bool right = false) {
    frame(p, false);
    post_press(right);
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(p.x, p.y);
    io.AddMouseButtonEvent(right ? ImGuiMouseButton_Right : ImGuiMouseButton_Left, true);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
    io.AddMouseButtonEvent(right ? ImGuiMouseButton_Right : ImGuiMouseButton_Left, false);
    frame(p, false);
    frame(p, false);
  }
  void post_press(bool right = false) {
    ari::InputEvent e;
    e.kind = ari::InputEvent::Kind::MouseButtonDown;
    e.button = right ? 3 : 1;
    e.ui = ImGui::GetIO().WantCaptureMouse;
    rt.post_input(e);
  }
  ImVec2 title_of(const std::string &id) {
    const ImGuiWindow *w = window_of(id);
    return w ? ImVec2(w->Pos.x + 30.0f, w->Pos.y + 8.0f) : ImVec2(-1.0f, -1.0f);
  }
  std::string open_state(const std::string &id) {
    return cvc::state::instance(app)("ui.tree." + id + ".open").value();
  }
};

ari::Widget panel(const std::string &title, const std::string &id) {
  ari::Widget w = ari::window(title, {ari::text("body of " + title)});
  w.id = id;
  w.closable = true;
  return w;
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  {
    Session s(ari::group({ari::menubar({ari::menu("File", {ari::menu_action("Quit", "quit")})}),
                          panel("Alpha", "alpha"), panel("Beta", "beta")}));
    chk(drawn("alpha") && drawn("beta"), "both windows open");
    chk(s.be.at.count("File") && s.be.at.count("Windows"),
        "the menubar has the document's File menu and the Windows menu");
    if (s.be.at.count("File") && s.be.at.count("Windows"))
      chk(s.be.at["File"].x < s.be.at["Windows"].x, "Windows comes after the document's menus");

    // Close Alpha, as its X does.
    cvc::state::instance(s.app)("ui.tree.alpha.open").value(std::string("0"));
    s.frame(ImVec2(990.0f, 690.0f), false);
    s.frame(ImVec2(990.0f, 690.0f), false);
    chk(!drawn("alpha") && drawn("beta"), "a closed window is not drawn");

    chk(s.click("Windows"), "click the Windows menu");
    chk(s.be.at.count("Alpha") && s.be.at.count("Beta"), "it lists both windows");
    chk(s.click("Alpha"), "click Alpha's item");
    chk(s.open_state("alpha") == "1",
        "Alpha's open state is back to 1 (" + s.open_state("alpha") + ")");
    s.frame(ImVec2(990.0f, 690.0f), false);
    s.frame(ImVec2(990.0f, 690.0f), false);
    chk(drawn("alpha"), "and Alpha is drawn again");
    // Neither has a pos:, so both stack down the left (ARIADNE.md §5.8): Alpha comes back to its
    // place in that column, and Beta, which moved up while it was closed, moves down again.
    const ImGuiWindow *a = window_of("alpha"), *b = window_of("beta");
    chk(a && b && !overlap(a, b), "Alpha takes its place in the column again, not over Beta");

    chk(a && b && in_front(a, b), "and in front of Beta");
    chk(GImGui->NavWindow == a, "with the keys");

    // Picking an open window brings it to the front, and leaves it open (its X closes it).
    chk(s.click("Windows") && s.click("Beta"), "pick Beta, open, in the Windows menu");
    s.frame(ImVec2(990.0f, 690.0f), false);
    chk(s.open_state("beta") == "1" && drawn("beta"), "Beta stays open");
    chk(a && b && in_front(b, a) && GImGui->NavWindow == b, "and comes in front of Alpha");

    // A window the document maximizes comes to the front too.
    cvc::state::instance(s.app)("ui.tree.alpha.maximized").value(std::string("1"));
    s.frame(ImVec2(990.0f, 690.0f), false);
    s.frame(ImVec2(990.0f, 690.0f), false);
    chk(a && b && in_front(a, b) && GImGui->NavWindow == a, "maximized, Alpha is in front");
  }
  {
    // Raised without the focus: in front of the window that has the keys, which keeps them.
    Session s(ari::group({panel("Alpha", "alpha"), panel("Beta", "beta")}));
    cvc::state::instance(s.app)("ui.tree.alpha.raise").value(std::string("1"));
    s.frame(ImVec2(990.0f, 690.0f), false);
    s.frame(ImVec2(990.0f, 690.0f), false);
    const ImGuiWindow *a = window_of("alpha"), *b = window_of("beta");
    chk(a && b && in_front(a, b) && GImGui->NavWindow == a, "Alpha in front, with the keys");
    s.be.lift = "beta";
    s.frame(ImVec2(990.0f, 690.0f), false);
    s.frame(ImVec2(990.0f, 690.0f), false);
    chk(a && b && in_front(b, a), "Beta, raised without the focus, comes in front of Alpha");
    chk(GImGui->NavWindow == a, "and Alpha keeps the keys");
  }
  {
    // No menubar in the document, but a closable window: the Windows menu brings its own bar.
    Session s(ari::group({panel("Solo", "solo")}));
    chk(s.be.at.count("Windows") == 1, "a menubar with just the Windows menu");
    const ImGuiWindow *bar = ImGui::FindWindowByName("##MainMenuBar");
    chk(bar && bar->Active, "drawn as ImGui's main menu bar");
    const ImGuiWindow *solo = window_of("solo");
    chk(bar && solo && solo->Pos.y >= bar->Pos.y + bar->Size.y,
        "and the window stands below it, not under it");
  }

  {
    // SH20: the main view and the windows take the focus from each other.
    Session s(ari::group(
        {ari::menubar({ari::menu("File", {ari::menu_action("Note", "(state-set \"noted\" \"1\")"),
                                          ari::menu_action("Quit", "quit")})}),
         panel("Alpha", "alpha"), panel("Beta", "beta")}));
    const ImVec2 voidp(900.0f, 650.0f); // over no window
    const ImGuiWindow *a = window_of("alpha"), *b = window_of("beta");
    // Half a second over no window between clicks: two on one title bar within ImGui's
    // double-click time would maximize the window (§5.9).
    const auto apart = [&] {
      for (int i = 0; i < 30; ++i)
        s.frame(voidp, false);
    };
    s.press_at(s.title_of("alpha"));
    chk(a && GImGui->NavWindow == a && !s.rt.focus_on_main(), "a click on Alpha: its focus");
    s.be.focus_main_view();
    s.frame(voidp, false);
    chk(GImGui->NavWindow == nullptr, "after focus_main_view no window has the focus");
    apart();
    s.press_at(s.title_of("alpha"));
    chk(GImGui->NavWindow == a && !s.rt.focus_on_main(), "and a click on Alpha takes it again");

    s.press_at(voidp, /*right=*/true);
    chk(s.rt.focus_on_main(), "a right-click on the void is a press on the main view");
    chk(GImGui->NavWindow == nullptr, "and leaves no window focused");

    apart();
    s.press_at(s.title_of("beta"));
    s.press_at(s.title_of("alpha"));
    chk(GImGui->NavWindow == a, "Alpha focused after Beta");
    cvc::state::instance(s.app)("ui.tree.alpha.open").value(std::string("0"));
    for (int i = 0; i < 4; ++i)
      s.frame(voidp, false);
    chk(b && GImGui->NavWindow == b && !s.rt.focus_on_main(),
        "Alpha closed: the focus goes back to Beta");
    cvc::state::instance(s.app)("ui.tree.alpha.open").value(std::string("1"));
    for (int i = 0; i < 3; ++i)
      s.frame(voidp, false);
    a = window_of("alpha");

    // A click on Beta that ImGui took, and a press on the main view after it in the same frame (the
    // pointer over no window the frame before): the later, the press, wins.
    apart();
    {
      ari::InputEvent took;
      took.kind = ari::InputEvent::Kind::MouseButtonDown;
      took.button = 1;
      took.ui = true;
      s.rt.post_input(took);
      ari::InputEvent main;
      main.kind = ari::InputEvent::Kind::MouseButtonDown;
      main.button = 1;
      s.rt.post_input(main);
      ImGuiIO &io = ImGui::GetIO();
      const ImVec2 bt = s.title_of("beta");
      io.AddMousePosEvent(bt.x, bt.y);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      s.rt.render();
      ImGui::Render();
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    }
    s.frame(voidp, false);
    s.frame(voidp, false);
    chk(s.rt.focus_on_main() && GImGui->NavWindow == nullptr,
        "a click on a window and a press on the main view after it, in one frame: the main view");

    // The other order in one frame: a press on the main view, then a click on Beta that ImGui
    // took: the later, the click, wins.
    apart();
    {
      ari::InputEvent main;
      main.kind = ari::InputEvent::Kind::MouseButtonDown;
      main.button = 1;
      s.rt.post_input(main);
      ari::InputEvent took;
      took.kind = ari::InputEvent::Kind::MouseButtonDown;
      took.button = 1;
      took.ui = true;
      s.rt.post_input(took);
      ImGuiIO &io = ImGui::GetIO();
      const ImVec2 bt = s.title_of("beta");
      io.AddMousePosEvent(bt.x, bt.y);
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      s.rt.render();
      ImGui::Render();
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    }
    s.frame(voidp, false);
    s.frame(voidp, false);
    chk(!s.rt.focus_on_main() && GImGui->NavWindow == b,
        "a press on the main view and a click on a window after it, in one frame: the window");

    // The menu bar takes no focus: Beta keeps it through a menu opened and closed.
    apart();
    s.press_at(s.title_of("beta"));
    chk(GImGui->NavWindow == b, "Beta focused");
    chk(s.click("File") && s.click("File"), "File opened and closed again");
    for (int i = 0; i < 2; ++i)
      s.frame(voidp, false);
    // ImGui keeps its own keyboard focus on its bar once the menu closes: no Ariadne window has it,
    // and the Runtime's stays with Beta (F3: the host's UI took it).
    chk(!s.rt.focus_on_main() &&
            (GImGui->NavWindow == b ||
             (GImGui->NavWindow && std::strcmp(GImGui->NavWindow->Name, "##MainMenuBar") == 0)),
        "the menu bar and the menu closing move no focus");
    // A menu's item clicked (the bell's notice is one, in the same bar): it runs, and moves none.
    apart();
    s.press_at(s.title_of("beta"));
    chk(s.click("File") && s.click("Note"), "File > Note clicked");
    for (int i = 0; i < 3; ++i) {
      s.rt.drain(); // its program runs
      s.frame(voidp, false);
    }
    chk(cvc::state::instance(s.app)("ui.noted").value() == "1", "the item ran");
    chk(!s.rt.focus_on_main() &&
            (GImGui->NavWindow == b ||
             (GImGui->NavWindow && std::strcmp(GImGui->NavWindow->Name, "##MainMenuBar") == 0)),
        "a menu's item clicked moves no focus");

    // Windows > Main view: the main view has the focus.
    chk(s.click("Windows"), "open the Windows menu");
    chk(s.be.at.count("Main view") == 1, "it has Main view");
    chk(s.click("Main view"), "pick Main view");
    s.frame(voidp, false);
    chk(s.rt.focus_on_main() && GImGui->NavWindow == nullptr, "the main view has the focus");
  }

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
