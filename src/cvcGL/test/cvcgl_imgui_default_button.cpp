// ImGuiBackend and the form's default button (docs/ARIADNE.md §5.10) on a bare ImGui context (no
// GL), driven by synthesized keys: Enter, and keypad Enter, in a sign-in window's field press its
// `default: true` button as a click would, with the field's text committed first; without a
// default Enter presses nothing; a message field keeps its Enter (it sends) and Shift+Enter (a new
// line), and the default is not pressed. arigl-web draws with the same backend.
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <string>
#include <utility>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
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
struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, ""};
  cvc::gl::ImGuiBackend be;
  explicit Session(ari::Widget root) {
    ImGui::SetCurrentContext(ctx);
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.IniFilename = nullptr;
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
    for (int i = 0; i < 20; ++i) // a program's steps
      rt.drain();
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  void key(ImGuiKey k, bool shift = false) {
    ImGuiIO &io = ImGui::GetIO();
    if (shift)
      io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddKeyEvent(k, true);
    frame();
    io.AddKeyEvent(k, false);
    if (shift)
      io.AddKeyEvent(ImGuiMod_Shift, false);
    frame();
  }
  void type(const char *s) {
    ImGui::GetIO().AddInputCharactersUTF8(s);
    frame();
  }
  std::string val(const char *path) { return cvc::state::instance(app)(path).value(); }
  void set(const char *path, const std::string &v) { cvc::state::instance(app)(path).value(v); }
};

ari::Widget default_button(std::string label, std::string on) {
  ari::Widget b = ari::button(std::move(label), std::move(on));
  b.default_button = true;
  return b;
}

// A sign-in window: User, Password (focused as it appears), and a row of Cancel and Sign in, whose
// program reads both fields.
ari::Widget sign_in(bool with_default) {
  ari::Widget user = ari::input_text("User", "auth.user");
  ari::Widget pw = ari::input_text("Password", "auth.pass");
  pw.password = true;
  pw.autofocus = true;
  const std::string on = "(state-set \"signed\" (str-concat (state-get \"auth.user\") \":\" "
                         "(state-get \"auth.pass\")))";
  ari::Widget ok = with_default ? default_button("Sign in", on) : ari::button("Sign in", on);
  ari::Widget row = ari::group({ari::button("Cancel", "(state-set \"cancelled\" \"1\")"), ok});
  return ari::group({ari::window("Sign in", {user, pw, row})});
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  {
    Session s(sign_in(true));
    s.set("auth.user", "joe");
    s.set("signed", "");
    s.set("cancelled", "");
    s.frame();
    s.type("pw");
    chk(s.val("signed").empty(), "nothing is pressed while the password is typed");
    s.key(ImGuiKey_Enter);
    chk(s.val("auth.pass") == "pw", "Enter commits the field");
    chk(s.val("signed") == "joe:pw",
        "Enter presses the default button, which reads the fields (" + s.val("signed") + ")");
    chk(s.val("cancelled").empty(), "the other button is not pressed");
  }
  {
    // Keypad Enter is Enter (a fresh window, its password field focused as it appears).
    Session s(sign_in(true));
    s.set("auth.user", "ann");
    s.set("signed", "");
    s.frame();
    s.type("kp");
    s.key(ImGuiKey_KeypadEnter);
    chk(s.val("signed") == "ann:kp", "keypad Enter presses it too (" + s.val("signed") + ")");
  }
  {
    Session s(sign_in(false));
    s.set("auth.user", "joe");
    s.set("signed", "");
    s.frame();
    s.type("pw");
    s.key(ImGuiKey_Enter);
    chk(s.val("auth.pass") == "pw", "without a default, Enter still commits the field");
    chk(s.val("signed").empty(), "... and presses nothing");
  }
  {
    // A message field: Shift+Enter adds a line, Enter sends; neither presses the default.
    ari::Widget say =
        ari::message_input("##say", "draft", "(state-set \"sent\" (get-attr event \"text\"))");
    say.autofocus = true;
    Session s(ari::group(
        {ari::window("Chat", {say, default_button("Go", "(state-set \"pressed\" \"1\")")})}));
    s.set("sent", "");
    s.set("pressed", "");
    s.frame();
    s.type("hi");
    s.key(ImGuiKey_Enter, /*shift=*/true);
    s.type("there");
    chk(s.val("sent").empty() && s.val("pressed").empty(), "Shift+Enter adds a line");
    s.key(ImGuiKey_Enter);
    chk(s.val("sent") == "hi\nthere", "Enter sends the message (" + s.val("sent") + ")");
    chk(s.val("pressed").empty(), "a message field's Enter is its own, not the default's");
  }
  std::printf("%s\n", failures ? "FAILED" : "all ok");
  return failures ? 1 : 0;
#endif
}
