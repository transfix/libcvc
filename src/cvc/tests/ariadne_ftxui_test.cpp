// Ariadne FTXUI terminal backend — headless tests. Each test mounts a widget tree on a Runtime over
// a real FtxuiBackend, renders it to text (render_to_string), and drives it with TermEvents (feed),
// the same path the interactive loop takes — no TTY. They check what reaches cvc::state through the
// core's commit protocol: focus and activation, slider / combo / text edits and their commit edges,
// menus, window placement / drag / close and its §11.4 persistence, disabled scopes, images.
// Skipped when libcvc is built without FTXUI.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cstdlib> // getenv, setenv: TERM for the conformance golden
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/appearance.h> // TH4 the built-in themes alone (UiThemeFolders)
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/grants.h>        // ARIADNE_SHELL.md 4.5 a mount's grants (MountGrants)
#include <cvc/ariadne/loader.h>        // ARIADNE_SHELL.md 4.9 a menu with icons, loaded
#include <cvc/ariadne/term_graphics.h> // §5.28 osc52_copy, the context menu's Copy
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h> // §5.28 a notification's entry
#include <cvc/core/text.h>   // CV9 a golden's cells, by grapheme cluster
#include <cvc/image/image.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h> // the Processes window's Kill: get_process_info
#include <cvc/tf/model.h>                         // §10 the tf_editor's model
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempPath;

namespace {

#define REQUIRE_FTXUI()                                                                            \
  do {                                                                                             \
    if (!FtxuiBackend::available())                                                                \
      GTEST_SKIP() << "libcvc built without FTXUI";                                                \
  } while (0)

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// The cell (column, row) where `needle` first appears on the rendered screen. Columns count UTF-8
// code points (every glyph these tests look for is one cell wide).
bool find_cell(const std::string &screen, const std::string &needle, int &x, int &y) {
  int row = 0;
  std::size_t start = 0;
  while (start < screen.size()) {
    const std::size_t nl = screen.find('\n', start);
    const std::string line =
        screen.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    const std::size_t at = line.find(needle);
    if (at != std::string::npos) {
      int col = 0;
      for (std::size_t i = 0; i < at; ++i)
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80)
          ++col;
      x = col;
      y = row;
      return true;
    }
    if (nl == std::string::npos)
      break;
    start = nl + 1;
    ++row;
  }
  return false;
}

// A Runtime over a real FtxuiBackend. Member order matters: the backend outlives the Runtime.
struct Term {
  cvc::app app;
  FtxuiBackend be;
  Runtime rt{app, ""};
  std::string screen;
  int width = 80, height = 24;

  explicit Term(Widget root, FtxuiBackend::Options opts = {}) : be(opts) {
    rt.set_backend(&be);
    rt.set_root(std::move(root));
    draw();
  }
  const std::string &draw() {
    screen = be.render_to_string(rt, width, height);
    return screen;
  }
  bool key(const char *k, bool shift = false) {
    return be.feed(rt, TermEvent::key_event(k, shift));
  }
  bool type(const std::string &s) {
    bool used = true;
    for (char c : s)
      used = be.feed(rt, TermEvent::text_event(std::string(1, c))) && used;
    return used;
  }
  bool mouse(TermEvent::Mouse m, int x, int y) {
    return be.feed(rt, TermEvent::mouse_event(m, x, y));
  }
  // Left-click the first cell of `needle` (+dx) on the current screen, then redraw.
  bool click(const std::string &needle, int dx = 0) {
    int x = 0, y = 0;
    if (!find_cell(screen, needle, x, y))
      return false;
    mouse(TermEvent::Mouse::Press, x + dx, y);
    mouse(TermEvent::Mouse::Release, x + dx, y);
    draw();
    return true;
  }
  bool shows(const std::string &s) const { return screen.find(s) != std::string::npos; }
  // §5.28 right-click the first cell of `needle`, then redraw: its context menu.
  bool rclick(const std::string &needle) {
    int x = 0, y = 0;
    if (!find_cell(screen, needle, x, y))
      return false;
    be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y, 3));
    be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y, 3));
    draw();
    return true;
  }
};

} // namespace

TEST(AriadneFtxui, RendersMenubarWindowAndWidgets) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {menu_action("Quit", "quit")})}),
                window("Controls", {text("hello"), checkbox("Wire", "wire"),
                                    slider_int("Agents", "agents", 0, 10, 3),
                                    combo("Mode", "mode", {"a", "b"}), button("Go", "go")})}));
  EXPECT_TRUE(t.shows("File")) << t.screen;
  EXPECT_TRUE(t.shows("Controls")) << t.screen;
  EXPECT_TRUE(t.shows("hello")) << t.screen;
  EXPECT_TRUE(t.shows("[ ] Wire")) << t.screen;
  EXPECT_TRUE(t.shows(" 3")) << t.screen;
  EXPECT_TRUE(t.shows("Mode: < a >")) << t.screen;
  EXPECT_TRUE(t.shows("[ Go ]")) << t.screen;
  EXPECT_FALSE(t.shows("Quit")) << "a closed menu shows only its title\n" << t.screen;
  EXPECT_TRUE(t.be.capabilities().owns_loop);
  EXPECT_TRUE(t.be.capabilities().windows);
}

TEST(AriadneFtxui, TabFocusesAndSpaceOrEnterToggles) {
  REQUIRE_FTXUI();
  Term t(group({checkbox("A", "a"), checkbox("B", "b")}));
  EXPECT_TRUE(t.key("Tab")); // focus A
  EXPECT_TRUE(t.type(" "));  // toggle it
  EXPECT_EQ(val(t.app, "a"), "1");
  EXPECT_EQ(val(t.app, "b"), "0");
  EXPECT_TRUE(t.key("Tab"));    // focus B
  EXPECT_TRUE(t.key("Return")); // toggle it
  EXPECT_EQ(val(t.app, "b"), "1");
  EXPECT_TRUE(t.key("Tab", /*shift=*/true)); // back to A
  EXPECT_TRUE(t.type(" "));
  EXPECT_EQ(val(t.app, "a"), "0");
}

TEST(AriadneFtxui, UpDownMoveFocusWhenNoWidgetTakesThem) {
  REQUIRE_FTXUI();
  Term t(group({checkbox("A", "a"), checkbox("B", "b")}));
  EXPECT_TRUE(t.key("Down")); // A
  EXPECT_TRUE(t.key("Down")); // B
  t.type(" ");
  EXPECT_EQ(val(t.app, "a"), "0");
  EXPECT_EQ(val(t.app, "b"), "1");
}

TEST(AriadneFtxui, ClickTogglesCheckbox) {
  REQUIRE_FTXUI();
  Term t(group({checkbox("A", "a"), checkbox("B", "b")}));
  ASSERT_TRUE(t.click("[ ] B")) << t.screen;
  EXPECT_EQ(val(t.app, "b"), "1");
  EXPECT_TRUE(t.shows("[x] B")) << t.screen;
  EXPECT_EQ(val(t.app, "a"), "0");
}

TEST(AriadneFtxui, UnusedKeysAreReportedForTheDocument) {
  REQUIRE_FTXUI();
  Term t(group({button("Go", "go")}));
  t.key("Tab");
  EXPECT_FALSE(t.type("q"));     // a button has no use for 'q': the host forwards it to on_key
  EXPECT_FALSE(t.key("Escape")); // nothing open, nothing to revert
  EXPECT_TRUE(t.key("Return"));  // ... but the focused button takes Enter
}

// While the Keys window waits for a key, the terminal hands every key to the document -- the
// capture -- rather than to the UI, where Tab would move the focus; a click still goes to the UI.
TEST(AriadneFtxui, KeysGoToTheDocumentWhileTheKeysWindowWaits) {
  REQUIRE_FTXUI();
  Term t(group({button("One", "one"), button("Two", "two")}));
  std::vector<std::string> doc;
  const auto to_doc = [&](const TermEvent &e) { doc.push_back(e.key); };
  t.be.route(t.rt, TermEvent::key_event("Tab"), {}, to_doc);
  EXPECT_TRUE(doc.empty()) << "Tab moves the UI's focus";

  auto &st = cvc::state::instance(t.app);
  st("tree.ariadne_keys.open").value(1);
  st("tree.ariadne_keys.capture").value(std::string("next"));
  ASSERT_TRUE(t.rt.key_capture_pending());
  t.be.route(t.rt, TermEvent::key_event("Tab"), {}, to_doc);
  t.be.route(t.rt, TermEvent::key_event("Return"), {}, to_doc);
  EXPECT_EQ(doc, (std::vector<std::string>{"Tab", "Return"}));
  t.be.route(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, 0, 0), {}, to_doc);
  EXPECT_EQ(doc.size(), 2u) << "not a click";
}

TEST(AriadneFtxui, ButtonActionRunsOnDrain) {
  REQUIRE_FTXUI();
  Term t(group({button("Go", "go")}));
  int fired = 0;
  t.rt.on("go", [&] { ++fired; });
  t.key("Tab");
  t.key("Return");
  EXPECT_EQ(fired, 0) << "actions are queued by the walk, never run inside it";
  t.rt.drain();
  EXPECT_EQ(fired, 1);
  ASSERT_TRUE(t.click("[ Go ]"));
  t.rt.drain();
  EXPECT_EQ(fired, 2);
}

// §5.27 the chosen button of a row is [>label<] in bold, as wide as [ label ]; choosing another
// moves the mark and nothing else, and a click on it still runs its on:. Its icon: isn't drawn.
TEST(AriadneFtxui, SelectedButtonIsMarked) {
  REQUIRE_FTXUI();
  Widget a = button("Following", "pick_following");
  a.selected = "(= (state-get \"mode\") \"following\")";
  a.button_icon = "https://media.example/e/people.png";
  Widget b = button("Everyone", "pick_everyone");
  b.selected = "(= (state-get \"mode\") \"everyone\")";
  Term t(group({a, b}));
  cvc::state::instance(t.app)("mode").value("following");
  t.draw();
  EXPECT_TRUE(t.shows("[>Following<]")) << t.screen;
  EXPECT_TRUE(t.shows("[ Everyone ]")) << t.screen;
  const std::size_t at = t.screen.find("Everyone");
  cvc::state::instance(t.app)("mode").value("everyone");
  t.draw();
  EXPECT_TRUE(t.shows("[ Following ]")) << t.screen;
  EXPECT_TRUE(t.shows("[>Everyone<]")) << t.screen;
  EXPECT_EQ(t.screen.find("Everyone"), at) << "the row keeps its place";
  int fired = 0;
  t.rt.on("pick_following", [&] { ++fired; });
  ASSERT_TRUE(t.click("[ Following ]"));
  t.rt.drain();
  EXPECT_EQ(fired, 1);
  EXPECT_TRUE(t.be.capabilities().button_selected);
  EXPECT_FALSE(t.be.capabilities().button_icon);
}

// §3 repeat: `{i}` reaches a row's pointer handlers and a message field's hint, so a click or a
// hover acts on the row it lands on.
TEST(AriadneFtxui, RepeatedRowsHandlersSeeTheirOwnIndex) {
  REQUIRE_FTXUI();
  Widget row = text("row {i}");
  row.on_click = "(state-set \"hit.{i}\" \"1\")";
  row.on_hover = "(state-set \"over\" \"{i}\")";
  Widget reply = message_input("Reply", "draft.{i}");
  reply.hint = "reply to {i}";
  reply.send = "Send {i}";
  Widget rows = group({row, reply});
  rows.repeat = "(state-get \"n\")";
  cvc::app app;
  FtxuiBackend be;
  Runtime rt{app, ""};
  cvc::state::instance(app)("n").value(std::string("3"));
  rt.set_backend(&be);
  rt.set_root(group({rows}));
  std::string screen = be.render_to_string(rt, 80, 24);
  const auto settle = [&] {
    for (int i = 0; i < 50; ++i)
      rt.drain();
  };
  EXPECT_NE(screen.find("reply to 2"), std::string::npos) << screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(screen, "row 1", x, y)) << screen;
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y));
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y));
  settle();
  EXPECT_EQ(val(app, "hit.1"), "1");
  EXPECT_EQ(val(app, "hit.0"), "");
  EXPECT_EQ(val(app, "hit.2"), "");
  screen = be.render_to_string(rt, 80, 24);
  ASSERT_TRUE(find_cell(screen, "row 2", x, y)) << screen;
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Move, x, y, 0));
  settle();
  EXPECT_EQ(val(app, "over"), "2");
}

TEST(AriadneFtxui, SliderKeysCommitEachStep) {
  REQUIRE_FTXUI();
  Term t(group({slider_int("N", "n", 0, 10, 3)}));
  t.key("Tab");
  t.key("Right");
  EXPECT_EQ(val(t.app, "n"), "4");
  t.key("End");
  EXPECT_EQ(val(t.app, "n"), "10");
  t.key("Right"); // clamped: no change, no write
  EXPECT_EQ(val(t.app, "n"), "10");
  t.key("Home");
  EXPECT_EQ(val(t.app, "n"), "0");
  t.key("PageUp");
  EXPECT_EQ(val(t.app, "n"), "1");
}

TEST(AriadneFtxui, SliderMouseDragWritesAsItMoves) {
  REQUIRE_FTXUI();
  Term t(group({slider_int("N", "n", 0, 10, 3)}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "N ", x, y)) << t.screen;
  const int gauge = x + 2; // the 20-cell gauge follows "N "
  t.mouse(TermEvent::Mouse::Press, gauge + 10, y);
  t.draw();
  EXPECT_EQ(val(t.app, "n"), "5") << "a held slider writes as it goes";
  t.mouse(TermEvent::Mouse::Move, gauge + 19, y);
  t.draw();
  EXPECT_EQ(val(t.app, "n"), "10");
  t.mouse(TermEvent::Mouse::Release, gauge + 19, y);
  EXPECT_EQ(val(t.app, "n"), "10");
}

TEST(AriadneFtxui, SliderCommitOnReleaseWaitsForTheRelease) {
  REQUIRE_FTXUI();
  Widget s = slider_int("N", "n", 0, 10, 3);
  s.commit_on_release = true;
  Term t(group({s}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "N ", x, y)) << t.screen;
  const int gauge = x + 2;
  t.mouse(TermEvent::Mouse::Press, gauge + 10, y);
  t.draw();
  EXPECT_EQ(val(t.app, "n"), "3") << "a held slider has not committed yet";
  EXPECT_TRUE(t.shows(" 5")) << "but it shows the in-progress value\n" << t.screen;
  t.mouse(TermEvent::Mouse::Move, gauge + 19, y);
  t.mouse(TermEvent::Mouse::Release, gauge + 19, y);
  EXPECT_EQ(val(t.app, "n"), "10");
}

TEST(AriadneFtxui, SliderFloatStepsAndFormats) {
  REQUIRE_FTXUI();
  Term t(group({slider_float("Speed", "speed", 0.0, 2.0, 1.0, "%.2f")}));
  EXPECT_TRUE(t.shows("1.00")) << t.screen;
  t.key("Tab");
  t.key("Right"); // a hundredth of the range
  EXPECT_NEAR(std::stod(val(t.app, "speed")), 1.02, 1e-9);
  t.draw();
  EXPECT_TRUE(t.shows("1.02")) << t.screen;
}

TEST(AriadneFtxui, ComboPopupPicksAnOption) {
  REQUIRE_FTXUI();
  Term t(group({combo("Mode", "mode", {"alpha", "beta", "gamma"})}));
  t.key("Tab");
  t.key("Return"); // open the list
  t.draw();
  EXPECT_TRUE(t.shows(" gamma ")) << t.screen;
  t.key("Down");
  t.key("Down");
  t.key("Return");
  EXPECT_EQ(val(t.app, "mode"), "gamma");
  t.draw();
  EXPECT_FALSE(t.shows(" beta ")) << "the list closed\n" << t.screen;
  t.key("Right"); // Left / Right cycle without opening it
  EXPECT_EQ(val(t.app, "mode"), "alpha");
  t.key("Left");
  EXPECT_EQ(val(t.app, "mode"), "gamma");
}

// The cypkg tmux finding: a combo's on: never ran. Right picks the next option; the on: program
// runs on drain, after the write.
TEST(AriadneFtxui, ComboPickRunsItsOn) {
  REQUIRE_FTXUI();
  Widget c = combo("Mode", "mode", {"alpha", "beta", "gamma"});
  c.on = "(state-set \"x\" \"1\")";
  Term t(group({c}));
  t.key("Tab");
  t.key("Right");
  EXPECT_EQ(val(t.app, "mode"), "beta");
  t.rt.drain();
  EXPECT_EQ(val(t.app, "x"), "1");
}

// A radio shows every option. Left / Right (and Space / Enter) pick, a click on an option picks
// it, and each pick runs the on:.
TEST(AriadneFtxui, RadioPicksByKeyAndByClick) {
  REQUIRE_FTXUI();
  Widget r = radio("Mode", "mode", {"alpha", "beta", "gamma"});
  r.on = "(state-set \"x\" (state-get \"mode\"))";
  Term t(group({r}));
  EXPECT_TRUE(t.shows("Mode:")) << t.screen;
  EXPECT_TRUE(t.shows("(*) alpha")) << t.screen;
  EXPECT_TRUE(t.shows("( ) beta")) << t.screen;
  int ax = 0, ay = 0, bx = 0, by = 0;
  ASSERT_TRUE(find_cell(t.screen, "alpha", ax, ay));
  ASSERT_TRUE(find_cell(t.screen, "beta", bx, by));
  EXPECT_EQ(by, ay + 1) << "stacked\n" << t.screen;

  t.key("Tab");
  t.key("Right");
  EXPECT_EQ(val(t.app, "mode"), "beta");
  t.rt.drain();
  EXPECT_EQ(val(t.app, "x"), "beta");
  t.key("Left");
  t.key("Left"); // wraps
  EXPECT_EQ(val(t.app, "mode"), "gamma");
  t.key("Space");
  EXPECT_EQ(val(t.app, "mode"), "alpha");

  t.draw();
  ASSERT_TRUE(t.click("( ) gamma"));
  EXPECT_EQ(val(t.app, "mode"), "gamma");
  t.rt.drain();
  EXPECT_EQ(val(t.app, "x"), "gamma");
  ASSERT_TRUE(t.click("Mode:")); // the caption focuses, picks nothing
  EXPECT_EQ(val(t.app, "mode"), "gamma");
}

TEST(AriadneFtxui, RadioRowPutsTheOptionsOnOneLine) {
  REQUIRE_FTXUI();
  Term t(group({radio("Mode", "mode", {"alpha", "beta"}, "beta", /*row*/ true)}));
  EXPECT_TRUE(t.shows("Mode: ( ) alpha  (*) beta")) << t.screen;
  ASSERT_TRUE(t.click("( ) alpha", 4));
  EXPECT_EQ(val(t.app, "mode"), "alpha");
}

TEST(AriadneFtxui, ComboPopupByMouse) {
  REQUIRE_FTXUI();
  Term t(group({combo("Mode", "mode", {"alpha", "beta", "gamma"})}));
  ASSERT_TRUE(t.click("< alpha >"));
  ASSERT_TRUE(t.shows(" beta ")) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, " beta ", x, y));
  t.mouse(TermEvent::Mouse::Press, x + 1, y);
  EXPECT_EQ(val(t.app, "mode"), "beta");
}

TEST(AriadneFtxui, TextFieldCommitsOnEnterAndOnBlur) {
  REQUIRE_FTXUI();
  Term t(group({input_text("Name", "name", "sent"), checkbox("X", "x")}));
  int sent = 0;
  t.rt.on("sent", [&] { ++sent; });
  t.key("Tab");
  EXPECT_TRUE(t.type("hi"));
  EXPECT_EQ(val(t.app, "name"), "") << "typing edits locally";
  t.draw();
  EXPECT_TRUE(t.shows("Name: [hi")) << t.screen;
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "hi");
  t.rt.drain();
  EXPECT_EQ(sent, 1);

  t.type("!");
  t.key("Tab"); // focus leaves: the pending edit commits
  EXPECT_EQ(val(t.app, "name"), "hi!");
  t.rt.drain();
  EXPECT_EQ(sent, 2);

  t.key("Tab", /*shift=*/true);
  t.type("zz");
  t.key("Escape"); // revert
  t.key("Tab");
  EXPECT_EQ(val(t.app, "name"), "hi!");
}

// autofocus: a person can type into the field as soon as it is drawn, no Tab first; moving focus
// away keeps it away (focus is taken when the field appears, not every frame).
TEST(AriadneFtxui, AutofocusFieldTakesTheFirstKeys) {
  REQUIRE_FTXUI();
  Widget name = input_text("Name", "name");
  name.autofocus = true;
  Term t(group({checkbox("X", "x"), name}));
  EXPECT_TRUE(t.type("hi"));
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "hi");
  t.key("Tab"); // to the checkbox (the walk's first focusable)
  t.draw();
  t.type("z");
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "hi") << "the field did not take focus back";
}

// password: the field draws a mark per character, never the text; the text still commits.
TEST(AriadneFtxui, PasswordFieldShowsAMask) {
  REQUIRE_FTXUI();
  Widget pw = input_text("Password", "pw");
  pw.password = true;
  Term t(group({pw}));
  t.key("Tab");
  t.type("s3cret");
  t.draw();
  EXPECT_FALSE(t.shows("s3cret")) << t.screen;
  // Six U+2022 as UTF-8 bytes: MSVC encodes a "\u2022" literal in the code page (this target has no
  // /utf-8), so the screen's UTF-8 would never match it.
  EXPECT_TRUE(t.shows("\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"))
      << t.screen;
  t.key("Return");
  t.draw();
  EXPECT_EQ(val(t.app, "pw"), "s3cret");
  EXPECT_FALSE(t.shows("s3cret")) << "masked when not focused too:\n" << t.screen;
}

// §5.10 Enter in a sign-in form's field presses its `default: true` button, as a click would: the
// field's text is committed first, so the button's program reads it. Without a default, Enter only
// commits the field.
TEST(AriadneFtxui, EnterInAFieldPressesTheDefaultButton) {
  REQUIRE_FTXUI();
  Widget pw = input_text("Password", "auth.pass");
  pw.password = true;
  Widget signin = button("Sign in", "(state-set \"signed\" (state-get \"auth.pass\"))");
  signin.default_button = true;
  Term t(group(
      {window("Sign in", {input_text("User", "auth.user"), pw,
                          group({button("Cancel", "(state-set \"cancelled\" 1)"), signin})})}));
  t.key("Tab");
  t.type("joe");
  t.key("Tab"); // to Password: User's text is committed as focus leaves
  t.type("pw");
  t.key("Return");
  t.rt.drain();
  EXPECT_EQ(val(t.app, "auth.user"), "joe");
  EXPECT_EQ(val(t.app, "signed"), "pw");
  EXPECT_EQ(val(t.app, "cancelled"), "") << "only the default";

  Term u(group({window("Sign in", {input_text("User", "auth.user"),
                                   button("Sign in", "(state-set \"signed\" 1)")})}));
  u.key("Tab");
  u.type("joe");
  u.key("Return");
  u.rt.drain();
  EXPECT_EQ(val(u.app, "auth.user"), "joe");
  EXPECT_EQ(val(u.app, "signed"), "") << "no default button: Enter presses nothing";
}

// A message field keeps its Enter: Alt+Enter adds a line and Enter sends the message, never
// pressing the form's default button.
TEST(AriadneFtxui, EnterInAMessageFieldIsNotTakenByTheDefault) {
  REQUIRE_FTXUI();
  Widget msg = message_input("Say", "draft", "(state-set \"sent\" (get-attr event \"text\"))");
  Widget go = button("Go", "(state-set \"pressed\" 1)");
  go.default_button = true;
  Term t(group({window("Chat", {msg, go})}));
  t.key("Tab");
  t.type("hi");
  EXPECT_TRUE(t.be.feed(t.rt, TermEvent::key_event("Return", false, false, /*alt=*/true)));
  t.type("there");
  t.key("Return");
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "sent"), "hi\nthere");
  EXPECT_EQ(val(t.app, "pressed"), "");
}

// A spinner in a terminal: braille dots turned by the frame clock, the label after them; ASCII
// with glyphs: ascii. (The tvision host draws the same widgets; tests/spinner_test.sh runs both
// under tmux.)
TEST(AriadneFtxui, SpinnerTurnsByTheFrameClock) {
  REQUIRE_FTXUI();
  Term t(group({spinner("Loading"), spinner("Plain", "", /*ascii*/ true)}));
  t.rt.set_frame_clock(0.0);
  t.draw();
  // U+280B, U+2819 as UTF-8 bytes (this target has no /utf-8 on MSVC).
  EXPECT_TRUE(t.shows("\xE2\xA0\x8B Loading")) << t.screen;
  EXPECT_TRUE(t.shows("| Plain")) << t.screen;
  t.rt.set_frame_clock(0.1);
  t.draw();
  EXPECT_TRUE(t.shows("\xE2\xA0\x99 Loading")) << t.screen;
  EXPECT_TRUE(t.shows("/ Plain")) << t.screen;
}

// (time-now) is the wall clock in a computed value (a post's "2h ago") and in a program.
TEST(AriadneFtxui, TimeNowIsTheWallClockInTextAndPrograms) {
  REQUIRE_FTXUI();
  Term t(group(
      {text_bound("posted", "(let ((s (- (time-now) (float (state-get \"post.at\"))))) "
                            "(if (< s 3600) \"just now\" (string.join (list (str (int (/ s 3600))) "
                            "\"h ago\") \"\")))"),
       button("Stamp", "(state-set \"stamp\" (str (int (time-now))))")}));
  const long long now = static_cast<long long>(
      std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
  cvc::state::instance(t.app)("post.at").value(std::to_string(now - 2 * 3600 - 60));
  t.draw();
  EXPECT_TRUE(t.shows("posted: 2h ago")) << t.screen;
  cvc::state::instance(t.app)("post.at").value(std::to_string(now));
  t.draw();
  EXPECT_TRUE(t.shows("posted: just now")) << t.screen;
  ASSERT_TRUE(t.click("[ Stamp ]"));
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  const long long stamp = std::stoll(val(t.app, "stamp"));
  EXPECT_GE(stamp, now);
  EXPECT_LE(stamp, now + 60);
}

TEST(AriadneFtxui, TextFieldEditsAtTheCursor) {
  REQUIRE_FTXUI();
  Term t(group({input_text("Name", "name")}));
  t.key("Tab");
  t.type("ac");
  t.key("Left");
  t.type("b"); // "abc"
  t.key("Home");
  t.key("Delete"); // "bc"
  t.key("End");
  t.key("Backspace"); // "b"
  t.type(
      "\xc3\xa9"); // a two-byte UTF-8 character arrives as one event in the loop; here, two bytes
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "b\xc3\xa9");
}

// A message field: Enter sends it (its on: program reads event.text), the field left empty and
// focused; Alt+Enter and Ctrl+J add a line; the hint shows while it is empty and unfocused; losing
// focus keeps the draft, which Enter then sends. A blank message is not sent.
TEST(AriadneFtxui, MessageFieldSendsOnEnterAndTakesNewLines) {
  REQUIRE_FTXUI();
  Widget msg = message_input("Say", "draft",
                             "(state-set \"sent\" (str-concat (state-get \"sent\") \"|\" "
                             "(get-attr event \"text\")))");
  msg.hint = "type here";
  Term t(group({msg, checkbox("X", "x")}));
  cvc::state::instance(t.app)("sent").value(std::string());
  const auto sent = [&] {
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
    return val(t.app, "sent");
  };
  EXPECT_TRUE(t.shows("Say: [type here")) << t.screen;
  t.key("Tab");
  t.type("hi");
  EXPECT_TRUE(t.be.feed(t.rt, TermEvent::key_event("Return", false, false, /*alt=*/true)));
  t.type("there");
  t.draw();
  EXPECT_TRUE(t.shows("Say: [hi")) << t.screen;
  EXPECT_TRUE(t.shows("      there")) << "the second line under the first:\n" << t.screen;
  t.key("Return");
  EXPECT_EQ(val(t.app, "draft"), "");
  EXPECT_EQ(sent(), "|hi\nthere");

  t.type("ok"); // still focused
  EXPECT_TRUE(t.be.feed(t.rt, TermEvent::key_event("J", false, /*ctrl=*/true)));
  t.type("go");
  t.key("Tab"); // focus leaves: the draft is kept
  EXPECT_EQ(val(t.app, "draft"), "ok\ngo");
  t.key("Tab", /*shift=*/true);
  t.key("Return");
  EXPECT_EQ(sent(), "|hi\nthere|ok\ngo");
  t.type("   ");
  t.key("Return");
  EXPECT_EQ(sent(), "|hi\nthere|ok\ngo") << "blanks are not a message";

  Widget one = message_input("One", "one", "(state-set \"x\" 1)");
  one.multiline = false;
  Term u(group({one, checkbox("Y", "y")})); // somewhere for the focus to go
  u.key("Tab");
  u.type("a");
  u.be.feed(u.rt, TermEvent::key_event("Return", false, false, true));
  u.type("b");
  u.type("c\nd\r\n"); // a paste, or tvision's read of a burst of keys (its Enter is a "\n")
  u.key("Tab");
  EXPECT_EQ(val(u.app, "one"), "abcd") << "multiline: false takes no new line";
}

// A one-line text field takes a pasted line's text without its line breaks.
TEST(AriadneFtxui, TextFieldDropsPastedLineBreaks) {
  REQUIRE_FTXUI();
  Term t(group({input_text("Name", "name")}));
  t.key("Tab");
  t.type("photo.bin\n");
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "photo.bin");
}

// §5.15 on_change: the draft reaches bind: as it is typed, and on_change runs with event.text each
// time; a draft the document writes there (a completed #tag) is taken by the field being edited,
// the cursor at its end.
TEST(AriadneFtxui, MessageFieldLiveDraftAndACompletion) {
  REQUIRE_FTXUI();
  Widget msg = message_input("Say", "draft", "(state-set \"sent\" (get-attr event \"text\"))");
  msg.on_change = "(state-set \"count\" (str (string.length (get-attr event \"text\"))))";
  Term t(group({msg, checkbox("X", "x")}));
  const auto settle = [&] {
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
  };
  t.key("Tab");
  t.type("#cv");
  settle();
  EXPECT_EQ(val(t.app, "draft"), "#cv") << "written as it is typed, the focus still there";
  EXPECT_EQ(val(t.app, "count"), "3");
  cvc::state::instance(t.app)("draft").value(std::string("#cvc ")); // the document completes it
  t.draw();
  EXPECT_TRUE(t.shows("Say: [#cvc ")) << t.screen;
  t.type("ok");
  settle();
  EXPECT_EQ(val(t.app, "draft"), "#cvc ok");
  EXPECT_EQ(val(t.app, "count"), "7");
  t.key("Return");
  settle();
  EXPECT_EQ(val(t.app, "sent"), "#cvc ok");
  EXPECT_EQ(val(t.app, "draft"), "");
  EXPECT_EQ(val(t.app, "count"), "0") << "a sent draft is an empty one";
}

// A text view shows the last rows of its text, scrolls with the keys and the wheel, keeps what is
// in view when lines are added above it, and reports the top (on_top) once the user gets there. A
// long line wraps at the view's width; the gutter shows which way there is more.
TEST(AriadneFtxui, TextViewScrollsKeepsItsPlaceAndReportsTheTop) {
  REQUIRE_FTXUI();
  std::string text;
  for (int i = 0; i < 20; ++i)
    text += (i ? "\n" : "") + std::string("line ") + std::to_string(i);
  Widget tv =
      text_view("##log", "log", "(state-set \"tops\" (str (+ (int (state-get \"tops\")) 1)))");
  tv.view_height = 5 * 16; // five rows
  Term t(group({tv}));
  cvc::state::instance(t.app)("log").value(text);
  cvc::state::instance(t.app)("tops").value(std::string("0"));
  const auto tops = [&] {
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
    return val(t.app, "tops");
  };
  t.draw();
  EXPECT_TRUE(t.shows("line 19")) << t.screen;
  EXPECT_TRUE(t.shows("line 15")) << t.screen;
  EXPECT_FALSE(t.shows("line 14")) << t.screen;
  EXPECT_TRUE(t.shows("\xe2\x96\xb2")) << "more above:\n" << t.screen;

  t.key("Tab");
  t.key("Up");
  t.draw();
  EXPECT_TRUE(t.shows("line 14")) << t.screen;
  EXPECT_FALSE(t.shows("line 19")) << t.screen;
  EXPECT_EQ(tops(), "0");
  for (int i = 0; i < 4; ++i)
    t.key("PageUp"); // four rows a page: 14, 10, 6, 2, then 0
  t.draw();
  EXPECT_TRUE(t.shows("line 0")) << t.screen;
  EXPECT_EQ(tops(), "1") << "reached the top";
  t.key("Up");
  t.draw();
  EXPECT_EQ(tops(), "2") << "pushed against it again";

  // Older lines arrive above: what is in view stays in view.
  cvc::state::instance(t.app)("log").value("older 1\nolder 0\n" + text);
  t.draw();
  EXPECT_TRUE(t.shows("line 0")) << t.screen;
  EXPECT_FALSE(t.shows("older 0")) << t.screen;

  t.key("End");
  t.draw();
  EXPECT_TRUE(t.shows("line 19")) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "line 19", x, y));
  t.mouse(TermEvent::Mouse::WheelUp, x, y);
  t.draw();
  EXPECT_TRUE(t.shows("line 13")) << "three rows up:\n" << t.screen;
  EXPECT_FALSE(t.shows("line 19")) << t.screen;

  // A new line arrives while it is not at the bottom: it stays where it is.
  cvc::state::instance(t.app)("log").value("older 1\nolder 0\n" + text + "\nline 20");
  t.draw();
  EXPECT_FALSE(t.shows("line 20")) << t.screen;
  t.key("End");
  cvc::state::instance(t.app)("log").value("older 1\nolder 0\n" + text + "\nline 20\nline 21");
  t.draw();
  EXPECT_TRUE(t.shows("line 21")) << "at the bottom it follows:\n" << t.screen;

  // A long line wraps; a text that fits reports the room above it at once.
  std::string longline;
  for (int i = 0; i < 30; ++i)
    longline += "word" + std::to_string(i) + " ";
  Widget wrap = text_view("##wrap", "wrap", "(state-set \"fits\" 1)");
  wrap.view_height = 6 * 16;
  Term w(group({wrap}));
  cvc::state::instance(w.app)("wrap").value(longline);
  w.draw();
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  ASSERT_TRUE(find_cell(w.screen, "word0 ", x0, y0)) << w.screen;
  ASSERT_TRUE(find_cell(w.screen, "word29", x1, y1)) << w.screen;
  EXPECT_GT(y1, y0) << "wrapped onto more rows:\n" << w.screen;
  for (int i = 0; i < 50; ++i)
    w.rt.drain();
  EXPECT_EQ(val(w.app, "fits"), "1");
}

TEST(AriadneFtxui, MenuByKeyboard) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {menu_toggle("Wire", "wire"), menu_action("Quit", "quit")})}),
                checkbox("A", "a")}));
  int quit = 0;
  t.rt.on("quit", [&] { ++quit; });
  EXPECT_TRUE(t.key("F10"));
  t.draw();
  EXPECT_TRUE(t.shows("[ ] Wire")) << t.screen;
  EXPECT_TRUE(t.shows("Quit")) << t.screen;
  t.key("Return"); // the first item is focused
  EXPECT_EQ(val(t.app, "wire"), "1");
  t.draw();
  EXPECT_FALSE(t.shows("Quit")) << "activating an item closes the menu\n" << t.screen;

  t.key("F10");
  t.draw();
  t.key("Down");
  t.key("Return");
  t.rt.drain();
  EXPECT_EQ(quit, 1);

  t.key("F10");
  t.draw();
  t.key("Escape");
  t.draw();
  EXPECT_FALSE(t.shows("Quit")) << t.screen;
}

TEST(AriadneFtxui, MenuByMouse) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {menu_action("Quit", "quit")})})}));
  int quit = 0;
  t.rt.on("quit", [&] { ++quit; });
  ASSERT_TRUE(t.click("File"));
  ASSERT_TRUE(t.shows("Quit")) << t.screen;
  ASSERT_TRUE(t.click("Quit"));
  t.rt.drain();
  EXPECT_EQ(quit, 1);
  EXPECT_FALSE(t.shows("Quit")) << t.screen;
}

// ARIADNE_SHELL.md 4.9 a terminal draws no pictures in a menu: a menu of applications with their
// icons (a set, a picture, none at all: a letter on a backend that draws them) shows each name
// alone, cell for cell what the same menu with no icon: shows, and an item still runs.
TEST(AriadneFtxui, AMenusIconsAreLeftOutAndItsNamesShowAlone) {
  REQUIRE_FTXUI();
  const auto doc = [](bool icons) {
    const std::string set = icons ? "        icon: [{ src: icons/c-16.png, size: 16 }, { src: "
                                    "icons/c-32.png, size: 32 }]\n"
                                  : "";
    const std::string none = icons ? "        icon: []\n" : "";
    const std::string bound = icons ? "        icon:\n          bind: apps.notes.icons\n" : "";
    const std::string pic = icons ? "        icon: https://example.invalid/feed.png\n" : "";
    return "meta: { name: Apps, min_libcvc: \"0.0.0\" }\nmenubar:\n  - menu: Apps\n    items:\n"
           "      - menu_item: Counter\n" +
           set + "        on: (state-set \"picked\" \"counter\")\n      - menu_item: Tray demo\n" +
           none + "        on: (state-set \"picked\" \"tray\")\n      - menu_item: Notes\n" +
           bound + "        on: (state-set \"picked\" \"notes\")\n      - menu_item: JSON feed\n" +
           pic + "        on: (state-set \"picked\" \"feed\")\n";
  };
  cvc::app loader_app;
  const LoadResult with = load_string(loader_app, doc(true));
  const LoadResult without = load_string(loader_app, doc(false));
  ASSERT_TRUE(with.ok) << with.error;
  ASSERT_TRUE(without.ok) << without.error;
  Term t(with.root);
  Term plain(without.root);
  EXPECT_FALSE(t.be.capabilities().menu_icon) << "FTXUI draws no pictures in a menu";
  ASSERT_TRUE(t.click("Apps"));
  ASSERT_TRUE(plain.click("Apps"));
  for (const char *name : {"Counter", "Tray demo", "Notes", "JSON feed"})
    EXPECT_TRUE(t.shows(name)) << name << "\n" << t.screen;
  EXPECT_FALSE(t.shows("T Tray demo")) << "no letter tile\n" << t.screen;
  EXPECT_EQ(t.screen, plain.screen) << "the names alone, where they would be with no icon:";
  ASSERT_TRUE(t.click("Notes"));
  t.rt.drain();
  EXPECT_EQ(val(t.app, "picked"), "notes");
}

// §5.22 the tray sits at the bar's right end: its last icon ends in the last column.
TEST(AriadneFtxui, TheTraySitsAtTheBarsRightEnd) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {}), tray_icon("M", "", "mail"), tray_icon("W", "3")})}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "W3", x, y)) << t.screen;
  EXPECT_EQ(y, 0);
  EXPECT_EQ(x + 3, t.width) << "\" W3 \" ends the row\n" << t.screen;
  int mx = 0, my = 0;
  ASSERT_TRUE(find_cell(t.screen, "M", mx, my)) << t.screen;
  EXPECT_EQ(my, 0);
  EXPECT_EQ(mx + 3, x) << "the icons sit side by side\n" << t.screen;
  // A click on a button runs its on:.
  int mail = 0;
  t.rt.on("mail", [&] { ++mail; });
  t.mouse(TermEvent::Mouse::Press, mx, 0);
  t.mouse(TermEvent::Mouse::Release, mx, 0);
  t.draw();
  t.rt.drain();
  EXPECT_EQ(mail, 1);
}

TEST(AriadneFtxui, ATrayMenuHangsLeftFromItsIcon) {
  REQUIRE_FTXUI();
  Term t(group({menubar(
      {menu("File", {}), tray_icon("J", "2", "", {menu_action("Show all the jobs", "jobs")})})}));
  int jobs = 0;
  t.rt.on("jobs", [&] { ++jobs; });
  ASSERT_TRUE(t.click("J2")) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "Show all the jobs", x, y)) << t.screen;
  EXPECT_LE(x + static_cast<int>(std::string("Show all the jobs").size()), t.width)
      << "the dropdown stays on the screen\n"
      << t.screen;
  ASSERT_TRUE(t.click("Show all the jobs"));
  t.rt.drain();
  EXPECT_EQ(jobs, 1);
}

TEST(AriadneFtxui, TrayIconsWithNoRoomGoInAnOverflowMenu) {
  REQUIRE_FTXUI();
  Widget bar = menubar({menu("File", {}), menu("Edit", {}), tray_icon("A", "1"),
                        tray_icon("B", "2"), tray_icon("C")});
  bar.collapse = "never"; // §5.23: else the menus would fold to make room
  Term t(group({bar}));
  t.width = 22; // " File  Edit " takes 12 columns: room for " C " and the overflow icon
  t.draw();
  EXPECT_TRUE(t.shows("\xC2\xBB"
                      "3"))
      << "the overflow icon sums the hidden badges\n"
      << t.screen;
  EXPECT_TRUE(t.shows("\xC2\xBB"
                      "3  C"))
      << "then the last icon, which fits\n"
      << t.screen;
  EXPECT_FALSE(t.shows("A1")) << t.screen;
  EXPECT_TRUE(t.shows("File")) << "the menus never yield\n" << t.screen;
  EXPECT_TRUE(t.shows("Edit")) << t.screen;
}

// §5.23 a bar too narrow for its menus and its tray folds the menus into one, " ≡ ", whose
// dropdown lists each menu under its title; the tray keeps the bar's right end.
TEST(AriadneFtxui, ANarrowBarFoldsItsMenusIntoOne) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {menu_action("Quit", "quit")}), menu("Edit", {}),
                         menu("View", {}), tray_icon("M"), tray_icon("W", "3")})}));
  EXPECT_TRUE(t.shows("File")) << "80 columns: room for all of it\n" << t.screen;
  t.width = 20; // " File  Edit  View " is 18 columns, the tray 7 more
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "\xE2\x89\xA1", x, y)) << t.screen;
  EXPECT_EQ(y, 0);
  EXPECT_EQ(x, 1) << "at the bar's left end\n" << t.screen;
  EXPECT_FALSE(t.shows("File")) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "W3", x, y)) << t.screen;
  EXPECT_EQ(x + 3, t.width) << "the whole tray, at the right end\n" << t.screen;
  ASSERT_TRUE(t.click("\xE2\x89\xA1")) << t.screen;
  EXPECT_TRUE(t.shows("File")) << "the dropdown lists the menus\n" << t.screen;
  EXPECT_TRUE(t.shows("View")) << t.screen;
  int quit = 0;
  t.rt.on("quit", [&] { ++quit; });
  ASSERT_FALSE(t.shows("Quit")) << "a menu in it is a submenu, closed\n" << t.screen;
  ASSERT_TRUE(t.click("File")) << t.screen;
  ASSERT_TRUE(t.click("Quit")) << "beside it (ARIADNE_SHELL.md 4.9, SH19)\n" << t.screen;
  t.rt.drain();
  EXPECT_EQ(quit, 1);
}

// ARIADNE_SHELL.md 4.9 (SH19) a submenu of a dropdown is a row of its own; it opens beside the row
// (Right, Return or a click), its items then the keys' list, and Left or Escape closes it.
TEST(AriadneFtxui, SH19_ASubmenuCascadesBesideItsRow) {
  REQUIRE_FTXUI();
  Term t(group(
      {menubar({menu("Apps", {menu_action("Launcher", "launch"),
                              menu("Lab", {menu_action("Remesh", "remesh"),
                                           menu("Deep", {menu_action("Inner", "inner")})})})})}));
  int inner = 0;
  t.rt.on("inner", [&] { ++inner; });
  t.key("F10");
  t.draw();
  ASSERT_TRUE(t.shows("Lab \xE2\x96\xB8")) << t.screen;
  EXPECT_FALSE(t.shows("Remesh")) << "closed until opened\n" << t.screen;
  t.key("Down"); // Launcher -> Lab
  t.draw();
  t.key("Right");
  t.draw();
  int lx = 0, ly = 0, rx = 0, ry = 0;
  ASSERT_TRUE(find_cell(t.screen, "Lab", lx, ly)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "Remesh", rx, ry)) << t.screen;
  EXPECT_GT(rx, lx + 3) << "beside its row\n" << t.screen;
  EXPECT_LE(std::abs(ry - ly), 1) << t.screen;
  t.key("Down"); // Remesh -> Deep
  t.draw();
  t.key("Right");
  t.draw();
  ASSERT_TRUE(t.shows("Inner")) << t.screen;
  t.key("Left");
  t.draw();
  EXPECT_FALSE(t.shows("Inner")) << "Left closed it\n" << t.screen;
  EXPECT_TRUE(t.shows("Remesh")) << t.screen;
  t.key("Return"); // on Deep: opens it again
  t.draw();
  ASSERT_TRUE(t.shows("Inner")) << t.screen;
  t.key("Return"); // Inner runs, and the menu closes
  t.draw();
  t.rt.drain();
  EXPECT_EQ(inner, 1);
  EXPECT_FALSE(t.shows("Remesh")) << t.screen;
  // Escape closes the innermost first, then the menu.
  t.key("F10");
  t.draw();
  ASSERT_TRUE(t.click("Lab")) << t.screen;
  ASSERT_TRUE(t.shows("Remesh")) << t.screen;
  t.key("Escape");
  t.draw();
  EXPECT_FALSE(t.shows("Remesh")) << t.screen;
  EXPECT_TRUE(t.shows("Launcher")) << t.screen;
  t.key("Escape");
  t.draw();
  EXPECT_FALSE(t.shows("Launcher")) << t.screen;
}

// ARIADNE_SHELL.md 4.9 (SH19c) a submenu row is its menu's and its title: drawn under another
// path a frame later (the shell lists an application by - app_menus, then by its app_menu: row),
// it is the same row, so a click across the switch still opens it.
TEST(AriadneFtxui, SH19_ASubmenuRowKeepsItsIdentityAcrossPaths) {
  REQUIRE_FTXUI();
  Widget direct = menu("Orrery", {menu_action("Close Orrery", "close")});
  direct.visible_when = "(= (state-get \"via\") \"direct\")";
  Widget repeated = menu("Orrery", {menu_action("Close Orrery", "close")});
  repeated.repeat = "(int 1)";
  repeated.visible_when = "(= (state-get \"via\") \"row\")";
  Term t(group({menubar({menu("Apps", {menu_action("Launcher", "l"), direct, repeated})})}));
  cvc::state::instance(t.app)("via").value(std::string("direct"));
  int closed = 0;
  t.rt.on("close", [&] { ++closed; });
  ASSERT_TRUE(t.click("Apps")) << t.screen;
  ASSERT_TRUE(t.shows("Orrery \xE2\x96\xB8")) << t.screen;
  // The click lands on the row as drawn; the walk that takes it draws it under the repeat.
  cvc::state::instance(t.app)("via").value(std::string("row"));
  ASSERT_TRUE(t.click("Orrery \xE2\x96\xB8")) << t.screen;
  ASSERT_TRUE(t.shows("Close Orrery")) << "the submenu opened\n" << t.screen;
  ASSERT_TRUE(t.click("Close Orrery")) << t.screen;
  t.rt.drain();
  EXPECT_EQ(closed, 1);
}

// ARIADNE_SHELL.md 4.7 (SH19c) a menu item's key: shows its binding's key after its label, and
// picking an item with no on: of its own runs the binding's.
TEST(AriadneFtxui, SH19_AMenuItemShowsItsKey) {
  REQUIRE_FTXUI();
  Widget go = menu_action("Go", "");
  go.key_action = "go";
  Term t(group({menubar({menu("Run", {go})})}));
  KeyBinding b;
  b.id = "go";
  b.keys = {"Ctrl+G"};
  b.on = "went";
  t.rt.set_key_bindings({b});
  int went = 0;
  t.rt.on("went", [&] { ++went; });
  ASSERT_TRUE(t.click("Run")) << t.screen;
  int gx = 0, gy = 0, kx = 0, ky = 0;
  ASSERT_TRUE(find_cell(t.screen, "Go", gx, gy)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "Ctrl+G", kx, ky)) << t.screen;
  EXPECT_EQ(ky, gy) << "on its line\n" << t.screen;
  EXPECT_GT(kx, gx) << t.screen;
  ASSERT_TRUE(t.click("Go")) << t.screen;
  t.rt.drain();
  EXPECT_EQ(went, 1);
}

// A document's second bar continues the first on the one row: its menus after the first one's,
// its tray left of the first one's tray (it used to replace the first bar).
TEST(AriadneFtxui, ASecondBarContinuesTheFirst) {
  REQUIRE_FTXUI();
  Term t(group(
      {menubar({menu("File", {}), tray_icon("A")}), menubar({menu("Edit", {}), tray_icon("B")})}));
  int fx_ = 0, ex = 0, ax = 0, bx = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "File", fx_, y)) << t.screen;
  EXPECT_EQ(y, 0);
  ASSERT_TRUE(find_cell(t.screen, "Edit", ex, y)) << t.screen;
  EXPECT_EQ(y, 0);
  ASSERT_TRUE(find_cell(t.screen, "A", ax, y)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "B", bx, y)) << t.screen;
  EXPECT_LT(fx_, ex);
  EXPECT_LT(ex, bx);
  EXPECT_LT(bx, ax);
  EXPECT_EQ(ax + 2, t.width) << "the first bar's tray keeps the right end\n" << t.screen;
}

TEST(AriadneFtxui, WindowsCascadeAndUseTheAuthoredPos) {
  REQUIRE_FTXUI();
  Widget a = window("Alpha", {text("a")});
  Widget b = window("Beta", {text("b")});
  b.has_pos = true;
  b.pos_x = 400; // 50 columns
  b.pos_y = 160; // 10 rows
  Term t(group({a, b}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "\xe2\x95\xad Beta", x, y)) << t.screen; // "╭ Beta"
  EXPECT_EQ(x, 50);
  EXPECT_EQ(y, 10);
  ASSERT_TRUE(find_cell(t.screen, "\xe2\x95\xad Alpha", x, y)) << t.screen;
  EXPECT_EQ(x, 2);
  EXPECT_EQ(y, 2) << "a row below the Windows menu bar its close buttons bring\n" << t.screen;
}

TEST(AriadneFtxui, WindowDragPersistsGeometry) {
  REQUIRE_FTXUI();
  Widget w = window("Win", {text("body")});
  w.id = "win";
  Term t(group({w}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, " Win ", x, y)) << t.screen;
  t.mouse(TermEvent::Mouse::Press, x + 1, y);
  t.mouse(TermEvent::Mouse::Move, x + 11, y + 3);
  t.mouse(TermEvent::Mouse::Release, x + 11, y + 3);
  t.draw();
  int nx = 0, ny = 0;
  ASSERT_TRUE(find_cell(t.screen, " Win ", nx, ny)) << t.screen;
  EXPECT_EQ(nx, x + 10);
  EXPECT_EQ(ny, y + 3);
  // §11.4: the core persisted the moved position, in px (8 x 16 per cell).
  const std::string geo = val(t.app, "tree.win.geometry");
  EXPECT_EQ(geo.substr(0, geo.find(',', geo.find(',') + 1)),
            std::to_string((nx - 1) * 8) + "," + std::to_string(ny * 16))
      << geo;
}

// Another document's window of the same id is placed as a new one: the last document's drag
// does not carry over.
TEST(AriadneFtxui, ANewDocumentPlacesItsWindowsAfresh) {
  REQUIRE_FTXUI();
  Widget w = window("Win", {text("body")});
  w.id = "win";
  Term t(group({w}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, " Win ", x, y)) << t.screen;
  t.mouse(TermEvent::Mouse::Press, x + 1, y);
  t.mouse(TermEvent::Mouse::Move, x + 11, y + 3);
  t.mouse(TermEvent::Mouse::Release, x + 11, y + 3);
  t.draw();
  int nx = 0, ny = 0;
  ASSERT_TRUE(find_cell(t.screen, " Win ", nx, ny)) << t.screen;
  ASSERT_EQ(nx, x + 10);

  t.rt.forget_layout();
  t.rt.set_root(group({w}));
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, " Win ", nx, ny)) << t.screen;
  EXPECT_EQ(nx, x);
  EXPECT_EQ(ny, y);
}

TEST(AriadneFtxui, PersistedGeometrySeedsTheWindow) {
  REQUIRE_FTXUI();
  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  cvc::state::instance(app)("tree.win.geometry").value("160,80,240,160"); // 20,5 cols/rows, 30x10
  Widget w = window("Win", {text("body")});
  w.id = "win";
  rt.set_root(group({w}));
  const std::string s = be.render_to_string(rt, 80, 24);
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(s, "\xe2\x95\xad Win", x, y)) << s;
  EXPECT_EQ(x, 20);
  EXPECT_EQ(y, 5);
  int bx = 0, by = 0;
  ASSERT_TRUE(find_cell(s, "\xe2\x95\xb0", bx, by)) << s; // "╰", the bottom-left corner
  EXPECT_EQ(by, y + 10 - 1) << "the persisted size (10 rows) was applied\n" << s;
}

TEST(AriadneFtxui, ATinyFrameDoesNotMoveWindowsForGood) {
  REQUIRE_FTXUI();
  Widget w = window("Beta", {text("b")});
  w.has_pos = true;
  w.pos_x = 400; // 50 columns
  w.pos_y = 160; // 10 rows
  Term t(group({w}));
  t.screen = t.be.render_to_string(t.rt, 12, 4); // e.g. a page before its first resize
  t.draw();                                      // back at 80 x 24
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "\xe2\x95\xad Beta", x, y)) << t.screen;
  EXPECT_EQ(x, 50);
  EXPECT_EQ(y, 10);
}

// §3.0.3b: a window with no size: is as big as its content, but stops at the screen's edge; past
// that its body scrolls, with a scroll bar, and keeps the focused widget in view.
TEST(AriadneFtxui, AWindowTallerThanTheScreenStopsAtItsEdgeAndScrolls) {
  REQUIRE_FTXUI();
  std::vector<Widget> items;
  for (int i = 0; i < 30; ++i)
    items.push_back(checkbox("Item " + std::to_string(100 + i), "item" + std::to_string(i)));
  Term t(group({window("Long", items)}));
  EXPECT_TRUE(t.shows("\xe2\x95\xb0")) << "its bottom edge (\"╰\") is on screen\n" << t.screen;
  EXPECT_TRUE(t.shows("Item 100")) << t.screen;
  EXPECT_FALSE(t.shows("Item 129")) << t.screen;
  // An unfocused window has a light frame, so a heavy bar is the scroll bar.
  EXPECT_TRUE(t.shows("\xe2\x94\x83") || t.shows("\xe2\x95\xbb")) << "a scroll bar\n" << t.screen;
  for (int i = 0; i < 30; ++i)
    t.key("Tab");
  t.draw();
  EXPECT_TRUE(t.shows("Item 129")) << "the focused widget scrolled into view\n" << t.screen;
  EXPECT_FALSE(t.shows("Item 100")) << t.screen;
}

TEST(AriadneFtxui, AWindowNearTheBottomStopsAtTheEdgeToo) {
  REQUIRE_FTXUI();
  std::vector<Widget> items;
  for (int i = 0; i < 10; ++i)
    items.push_back(text("line " + std::to_string(i)));
  Widget w = window("Low", items);
  w.has_pos = true;
  w.pos_x = 80;  // 10 columns
  w.pos_y = 288; // 18 rows: 6 left on a 24-row screen
  Term t(group({w}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "\xe2\x95\xb0", x, y)) << t.screen; // "╰"
  EXPECT_EQ(y, 23) << "the window ends on the screen's last row\n" << t.screen;
  EXPECT_TRUE(t.shows("line 0")) << t.screen;
  EXPECT_FALSE(t.shows("line 9")) << t.screen;
}

TEST(AriadneFtxui, ContentWiderThanTheScreenScrollsSideways) {
  REQUIRE_FTXUI();
  const std::string wide(120, 'w');
  Term t(group({window("Wide", {text("start " + wide + " end")})}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "\xe2\x95\xae", x, y)) << t.screen; // "╮", the top-right corner
  EXPECT_LT(x, 80) << "the window's right edge is on screen\n" << t.screen;
  EXPECT_TRUE(t.shows("start")) << t.screen;
  EXPECT_FALSE(t.shows("end")) << t.screen;
  // The bar is a light line along the body's last row, starting at the window's left edge ("│─").
  EXPECT_TRUE(t.shows("\xe2\x94\x82\xe2\x94\x80")) << "a horizontal scroll bar\n" << t.screen;
}

TEST(AriadneFtxui, ASizedWindowScrollsOnlyWhenItsContentOverflows) {
  REQUIRE_FTXUI();
  Widget fits = window("Fits", {text("one"), text("two")});
  fits.size.w = Extent{Unit::Px, 160}; // 20 columns
  fits.size.h = Extent{Unit::Px, 96};  // 6 rows
  Term a(group({fits}));
  EXPECT_FALSE(a.shows("\xe2\x94\x83") || a.shows("\xe2\x95\xb9") || a.shows("\xe2\x95\xbb"))
      << "no scroll bar when the content fits\n"
      << a.screen;
  Widget over = window(
      "Over", {text("one"), text("two"), text("three"), text("four"), text("five"), text("six")});
  over.size = fits.size;
  Term b(group({over}));
  EXPECT_TRUE(b.shows("\xe2\x94\x83") || b.shows("\xe2\x95\xb9") || b.shows("\xe2\x95\xbb"))
      << "a scroll bar when it overflows\n"
      << b.screen;
  EXPECT_FALSE(b.shows("six")) << b.screen;
}

// §5.8 the wheel scrolls a window whose content overflows, 3 rows a notch, from under the pointer
// (a feed in `ari`); Tab puts it back to following the focus. A window that fits leaves the wheel
// to the host and the document.
TEST(AriadneFtxui, TheWheelScrollsAWindowThatOverflows) {
  REQUIRE_FTXUI();
  std::vector<Widget> rows;
  for (int i = 0; i < 20; ++i)
    rows.push_back(text(std::string("r") + (i < 10 ? "0" : "") + std::to_string(i)));
  rows.push_back(checkbox("Last", "last"));
  Widget feed = window("Feed", rows);
  feed.size.w = Extent{Unit::Px, 160}; // 20 columns
  feed.size.h = Extent{Unit::Px, 128}; // 8 rows: 6 of content
  Widget aside = window("Aside", {text("fits")});
  aside.has_pos = true;
  aside.pos_x = 400;
  aside.pos_y = 32;
  Term t(group({feed, aside}));
  ASSERT_TRUE(t.shows("r00") && !t.shows("r06")) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "r02", x, y));
  const auto wheel = [&](TermEvent::Mouse m, int n) {
    bool used = true;
    for (int i = 0; i < n; ++i)
      used = t.mouse(m, x, y) && used;
    t.draw();
    return used;
  };
  EXPECT_TRUE(wheel(TermEvent::Mouse::WheelDown, 1)) << "the window took the wheel";
  EXPECT_FALSE(t.shows("r02")) << t.screen;
  EXPECT_TRUE(t.shows("r03") && t.shows("r08")) << "three rows on\n" << t.screen;
  wheel(TermEvent::Mouse::WheelDown, 10);
  EXPECT_TRUE(t.shows("r19") && t.shows("[ ] Last")) << "stopped at the end\n" << t.screen;
  EXPECT_FALSE(t.shows("r14")) << t.screen;
  wheel(TermEvent::Mouse::WheelUp, 2);
  EXPECT_TRUE(t.shows("r09") && !t.shows("r19")) << t.screen;
  wheel(TermEvent::Mouse::WheelUp, 10);
  EXPECT_TRUE(t.shows("r00")) << "back at the top\n" << t.screen;

  t.key("Tab"); // the focus moves to Last: the window follows it again
  t.draw();
  EXPECT_TRUE(t.shows("[ ] Last") && !t.shows("r00")) << t.screen;

  ASSERT_TRUE(find_cell(t.screen, "fits", x, y));
  EXPECT_FALSE(t.mouse(TermEvent::Mouse::WheelDown, x, y))
      << "a window that fits has nothing to scroll: the wheel is the host's";
}

// §5.8 the wheel scrolls from where the window shows: after the body followed the focus to its
// end, a notch up shows the 3 rows above, not the top. (The body's place in its frame is read from
// its layout, which the frame moves; FTXUI's reflect keeps only the part that shows.)
TEST(AriadneFtxui, TheWheelGoesOnFromWhereTheFocusLeftTheWindow) {
  REQUIRE_FTXUI();
  std::vector<Widget> rows;
  for (int i = 0; i < 20; ++i)
    rows.push_back(text(std::string("r") + (i < 10 ? "0" : "") + std::to_string(i)));
  rows.push_back(checkbox("Last", "last"));
  Widget feed = window("Feed", rows);
  feed.size.w = Extent{Unit::Px, 160}; // 20 columns
  feed.size.h = Extent{Unit::Px, 128}; // 8 rows: 6 of content
  Term t(group({feed}));
  t.key("Tab"); // the focus on Last: the body shows its end
  t.draw();
  ASSERT_TRUE(t.shows("r19") && t.shows("[ ] Last") && !t.shows("r14")) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "r17", x, y));
  EXPECT_TRUE(t.mouse(TermEvent::Mouse::WheelUp, x, y));
  t.draw();
  EXPECT_TRUE(t.shows("r12") && t.shows("r17")) << "3 rows up from the end\n" << t.screen;
  EXPECT_FALSE(t.shows("r11") || t.shows("r18")) << t.screen;
}

TEST(AriadneFtxui, CloseButtonClosesTheWindow) {
  REQUIRE_FTXUI();
  Widget w = window("Win", {text("body")});
  w.id = "win";
  w.closable = true;
  Term t(group({w}));
  ASSERT_TRUE(t.shows("[x]")) << t.screen;
  ASSERT_TRUE(t.click("[x]"));
  EXPECT_EQ(val(t.app, "tree.win.open"), "0");
  t.draw();
  EXPECT_FALSE(t.shows("body")) << t.screen;
}

// §5.9: a window's maximize marker fills it to the screen under the menu bar, and back to where it
// was. Its state is tree.<id>.maximized, which a document may write; while it is maximized its
// geometry stays where it goes back to. `maximizable: false` has no marker.
TEST(AriadneFtxui, AWindowMaximizesToTheScreenAndBack) {
  REQUIRE_FTXUI();
  Widget post = window("Post", {text("body")});
  post.id = "post";
  post.has_pos = true;
  post.pos_x = 80.0f; // px: a few cells in
  post.pos_y = 64.0f;
  post.closable = false; // no Windows menu bar: the screen's top row is the window's
  Widget pinned = window("Pinned", {text("fixed")});
  pinned.id = "pinned";
  pinned.maximizable = false;
  pinned.closable = false;
  pinned.has_pos = true;
  pinned.pos_x = 400.0f;
  pinned.pos_y = 192.0f;
  Term t(group({post, pinned}));
  EXPECT_TRUE(t.be.capabilities().maximize);
  EXPECT_FALSE(t.shows("[x]")) << "closable: false has no [x]\n" << t.screen;
  const bool uni = t.be.unicode_glyphs();
  const std::string up = uni ? "[\xE2\x86\x91]" : "[^]";
  const std::string down = uni ? "[\xE2\x86\x95]" : "[=]";
  int x0 = 0, y0 = 0;
  ASSERT_TRUE(find_cell(t.screen, " Post ", x0, y0)) << t.screen;
  EXPECT_GT(x0, 1);
  EXPECT_GT(y0, 0);
  std::size_t marks = 0;
  for (std::size_t at = t.screen.find(up); at != std::string::npos; at = t.screen.find(up, at + 1))
    ++marks;
  EXPECT_EQ(marks, 1u) << "Pinned has none\n" << t.screen;
  const std::string geometry = val(t.app, "tree.post.geometry");
  ASSERT_FALSE(geometry.empty());

  ASSERT_TRUE(t.click(up));
  t.draw();
  EXPECT_EQ(val(t.app, "tree.post.maximized"), "1");
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, " Post ", x, y)) << t.screen;
  EXPECT_EQ(x, 1) << "from the left edge\n" << t.screen;
  EXPECT_EQ(y, 0) << "at the top\n" << t.screen;
  EXPECT_TRUE(t.shows(down)) << t.screen;
  const std::string corner = uni ? "\xE2\x95\xAF" : "+"; // its bottom-right corner
  ASSERT_TRUE(find_cell(t.screen, corner, x, y)) << t.screen;
  EXPECT_EQ(x, t.width - 1) << "as wide as the screen\n" << t.screen;
  EXPECT_EQ(y, t.height - 1) << "and as tall\n" << t.screen;
  EXPECT_FALSE(t.shows("fixed")) << "it covers the rest\n" << t.screen;
  EXPECT_EQ(val(t.app, "tree.post.geometry"), geometry) << "where it goes back to";

  ASSERT_TRUE(t.click(down));
  t.draw();
  EXPECT_EQ(val(t.app, "tree.post.maximized"), "0");
  ASSERT_TRUE(find_cell(t.screen, " Post ", x, y)) << t.screen;
  EXPECT_EQ(x, x0);
  EXPECT_EQ(y, y0);
  EXPECT_TRUE(t.shows("fixed")) << t.screen;

  cvc::state::instance(t.app)("tree.post.maximized").value(std::string("1")); // the document's
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, " Post ", x, y)) << t.screen;
  EXPECT_EQ(y, 0) << t.screen;
}

// §5.9: a window with nothing said has both title bar buttons, [x] at the end. Maximized and then
// dragged by its title bar, it is no longer maximized: it comes back at its own size under the
// pointer, and its marker is the maximize one again. A press alone leaves it maximized.
TEST(AriadneFtxui, AMaximizedWindowDraggedByItsTitleIsRestored) {
  REQUIRE_FTXUI();
  Widget post = window("Post", {text("body")});
  post.id = "post";
  post.has_pos = true;
  post.pos_x = 80.0f;
  post.pos_y = 64.0f;
  post.size.w = Extent{Unit::Px, 240.0f};
  post.size.h = Extent{Unit::Px, 96.0f};
  Term t(group({post}));
  const bool uni = t.be.unicode_glyphs();
  const std::string up = uni ? "[\xE2\x86\x91]" : "[^]";
  const std::string down = uni ? "[\xE2\x86\x95]" : "[=]";
  ASSERT_TRUE(t.shows(up + "[x]")) << "both buttons by default, [x] last\n" << t.screen;
  int x0 = 0, y0 = 0, w0 = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, " Post ", x0, y0)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "[x]", w0, y)) << t.screen;
  w0 -= x0; // the title to the [x]: the window's width, give or take its frame

  ASSERT_TRUE(t.click(up));
  t.draw();
  ASSERT_EQ(val(t.app, "tree.post.maximized"), "1");
  int x = 0, top = 0;
  ASSERT_TRUE(find_cell(t.screen, " Post ", x, top)) << t.screen;
  t.mouse(TermEvent::Mouse::Press, 20, top);
  t.mouse(TermEvent::Mouse::Release, 20, top);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.post.maximized"), "1") << "a press on the title alone";

  t.mouse(TermEvent::Mouse::Press, 20, top);
  t.mouse(TermEvent::Mouse::Move, 30, top + 6);
  t.mouse(TermEvent::Mouse::Release, 30, top + 6);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.post.maximized"), "0") << t.screen;
  EXPECT_TRUE(t.shows(up) && !t.shows(down)) << "the maximize marker again\n" << t.screen;
  int xs = 0, ys = 0, wx = 0;
  ASSERT_TRUE(find_cell(t.screen, " Post ", xs, ys)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "[x]", wx, y)) << t.screen;
  EXPECT_EQ(ys, top + 6) << "under the pointer\n" << t.screen;
  EXPECT_EQ(wx - xs, w0) << "at its own width\n" << t.screen;
  EXPECT_LE(xs, 30) << t.screen;
  EXPECT_GT(wx, 30) << "the pointer still on its title bar\n" << t.screen;
}

// Drags with the left button from (x0, y0) to (x1, y1), then redraws.
static void drag(Term &t, int x0, int y0, int x1, int y1) {
  t.mouse(TermEvent::Mouse::Press, x0, y0);
  t.mouse(TermEvent::Mouse::Move, x1, y1);
  t.mouse(TermEvent::Mouse::Release, x1, y1);
  t.draw();
}

// §5.9: the user resizes a window by its right, left or bottom edge, or a bottom corner (its title
// bar moves it). The other edges stay put, and the size it is left at is its own: persisted in
// tree.<id>.geometry. A press on an edge alone changes nothing.
TEST(AriadneFtxui, AWindowResizesByAnEdgeOrACorner) {
  REQUIRE_FTXUI();
  Widget post = window("Post", {text("body")});
  post.id = "post";
  post.has_pos = true;
  post.pos_x = 80.0f;                     // 10 columns
  post.pos_y = 64.0f;                     // 4 rows
  post.size.w = Extent{Unit::Px, 240.0f}; // 30 columns
  post.size.h = Extent{Unit::Px, 96.0f};  // 6 rows
  Term t(group({post}));
  if (!t.be.unicode_glyphs())
    GTEST_SKIP() << "the corners are found by their box-drawing glyphs";
  const std::string tl = "\xE2\x95\xAD", bl = "\xE2\x95\xB0", br = "\xE2\x95\xAF"; // ╭ ╰ ╯
  int x0 = 0, y0 = 0, lx = 0, by = 0, rx = 0, ry = 0;
  ASSERT_TRUE(find_cell(t.screen, tl, x0, y0)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, br, rx, by)) << t.screen;
  ASSERT_EQ(rx - x0 + 1, 30) << t.screen;
  ASSERT_EQ(by - y0 + 1, 6) << t.screen;
  const std::string geometry = val(t.app, "tree.post.geometry");

  t.mouse(TermEvent::Mouse::Press, rx, by);
  t.mouse(TermEvent::Mouse::Release, rx, by);
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, br, rx, ry)) << t.screen;
  EXPECT_EQ(ry, by) << "a press alone\n" << t.screen;
  EXPECT_EQ(val(t.app, "tree.post.geometry"), geometry);

  drag(t, rx, by, rx + 10, by + 3); // the bottom-right corner: wider and taller
  int nx = 0, ny = 0;
  ASSERT_TRUE(find_cell(t.screen, br, nx, ny)) << t.screen;
  EXPECT_EQ(nx, rx + 10) << t.screen;
  EXPECT_EQ(ny, by + 3) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, tl, lx, ry)) << t.screen;
  EXPECT_EQ(lx, x0) << "its top-left stays\n" << t.screen;
  EXPECT_EQ(ry, y0) << t.screen;
  EXPECT_EQ(val(t.app, "tree.post.geometry"),
            std::to_string(x0 * 8) + "," + std::to_string(y0 * 16) + "," + std::to_string(40 * 8) +
                "," + std::to_string(9 * 16))
      << "the user's size, persisted (8 x 16 px a cell)";

  drag(t, x0, y0 + 2, x0 - 4, y0 + 2); // the left edge, out: the right edge stays
  ASSERT_TRUE(find_cell(t.screen, tl, lx, ry)) << t.screen;
  EXPECT_EQ(lx, x0 - 4) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, br, rx, ry)) << t.screen;
  EXPECT_EQ(rx, nx) << t.screen;

  drag(t, x0 + 5, ny, x0 + 5, ny - 2); // the bottom edge, up
  ASSERT_TRUE(find_cell(t.screen, bl, lx, ry)) << t.screen;
  EXPECT_EQ(ry, ny - 2) << t.screen;
  EXPECT_TRUE(t.shows("body")) << t.screen;
}

// §5.9: `resizable: false` keeps a window at its size: a drag on its edge does nothing.
TEST(AriadneFtxui, AWindowThatIsNotResizableKeepsItsSize) {
  REQUIRE_FTXUI();
  Widget post = window("Post", {text("body")});
  post.id = "post";
  post.resizable = false;
  post.has_pos = true;
  post.pos_x = 80.0f;
  post.pos_y = 64.0f;
  post.size.w = Extent{Unit::Px, 240.0f};
  post.size.h = Extent{Unit::Px, 96.0f};
  Term t(group({post}));
  if (!t.be.unicode_glyphs())
    GTEST_SKIP() << "the corners are found by their box-drawing glyphs";
  const std::string br = "\xE2\x95\xAF";
  int rx = 0, ry = 0, nx = 0, ny = 0;
  ASSERT_TRUE(find_cell(t.screen, br, rx, ry)) << t.screen;
  drag(t, rx, ry, rx + 10, ry + 3);
  ASSERT_TRUE(find_cell(t.screen, br, nx, ny)) << t.screen;
  EXPECT_EQ(nx, rx) << t.screen;
  EXPECT_EQ(ny, ry) << t.screen;
}

// ARIADNE_SHELL.md 4.12: a window raised without the focus (raise_next_window, as the core raises
// an application behind a sheet or prompt) comes to the top of the stack, and the window that had
// the focus keeps it.
namespace {
struct LiftingBackend : FtxuiBackend {
  std::string lift;    // a window's id to raise once, without the focus
  std::string focused; // the window the last walk found with the focus
  bool begin_window(const char *title, const char *id, const Size &size, float border,
                    bool *p_open) override {
    if (!lift.empty() && lift == id) {
      raise_next_window();
      lift.clear();
    }
    const bool shown = FtxuiBackend::begin_window(title, id, size, border, p_open);
    if (window_focused())
      focused = id;
    return shown;
  }
};
} // namespace

TEST(AriadneFtxui, AWindowRaisedWithoutTheFocusLeavesItWhereItWas) {
  REQUIRE_FTXUI();
  Widget a = window("Alpha", {text("under it")});
  a.id = "alpha";
  Widget b = window("Beta", {text("over it")});
  b.id = "beta";
  for (Widget *w : {&a, &b}) { // in the same place, at the same size
    w->has_pos = true;
    w->pos_x = 80.0f;
    w->pos_y = 64.0f;
    w->size.w = Extent{Unit::Px, 240.0f};
    w->size.h = Extent{Unit::Px, 96.0f};
  }
  cvc::app app;
  LiftingBackend be;
  Runtime rt{app, ""};
  rt.set_backend(&be);
  rt.set_root(group({a, b}));
  be.render_to_string(rt, 80, 24);
  cvc::state::instance(app)("tree.alpha.raise").value(std::string("1")); // with the focus
  std::string screen = be.render_to_string(rt, 80, 24);
  ASSERT_NE(screen.find("under it"), std::string::npos) << screen;
  ASSERT_EQ(screen.find("over it"), std::string::npos) << "Alpha covers Beta\n" << screen;
  ASSERT_EQ(be.focused, "alpha");
  be.lift = "beta";
  be.render_to_string(rt, 80, 24);
  screen = be.render_to_string(rt, 80, 24);
  EXPECT_NE(screen.find("over it"), std::string::npos) << "Beta comes over Alpha\n" << screen;
  EXPECT_EQ(screen.find("under it"), std::string::npos) << screen;
  EXPECT_EQ(be.focused, "alpha") << "and Alpha keeps the focus";
}

// §5.9: resized by an edge or a corner, a maximized window is no longer maximized: it keeps the
// size it was given, where it was drawn.
TEST(AriadneFtxui, AMaximizedWindowResizedByItsCornerKeepsThatSize) {
  REQUIRE_FTXUI();
  Widget post = window("Post", {text("body")});
  post.id = "post";
  post.has_pos = true;
  post.pos_x = 80.0f;
  post.pos_y = 64.0f;
  post.size.w = Extent{Unit::Px, 240.0f};
  post.size.h = Extent{Unit::Px, 96.0f};
  Term t(group({post}));
  if (!t.be.unicode_glyphs())
    GTEST_SKIP() << "the corners are found by their box-drawing glyphs";
  ASSERT_TRUE(t.click("[\xE2\x86\x91]")); // [↑]
  t.draw();
  ASSERT_EQ(val(t.app, "tree.post.maximized"), "1");
  const std::string tl = "\xE2\x95\xAD", br = "\xE2\x95\xAF";
  int x0 = 0, y0 = 0, rx = 0, ry = 0;
  ASSERT_TRUE(find_cell(t.screen, tl, x0, y0)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, br, rx, ry)) << t.screen;
  ASSERT_EQ(rx, t.width - 1) << t.screen;

  drag(t, rx, ry, rx - 20, ry - 6);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.post.maximized"), "0") << t.screen;
  int nx = 0, ny = 0, lx = 0, ly = 0;
  ASSERT_TRUE(find_cell(t.screen, br, nx, ny)) << t.screen;
  EXPECT_EQ(nx, rx - 20) << t.screen;
  EXPECT_EQ(ny, ry - 6) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, tl, lx, ly)) << t.screen;
  EXPECT_EQ(lx, x0) << "where it was drawn, not where it was before the maximize\n" << t.screen;
  EXPECT_EQ(ly, y0) << t.screen;
}

// §5.8: a window with no size is as wide as its content. A clickable group (a feed's card) and a
// message field stretch to the window's width, but don't widen the window to the screen's edge.
// Resized by the user, it keeps the user's width, and its content stretches to that.
TEST(AriadneFtxui, AWindowWithNoSizeIsAsWideAsItsContent) {
  REQUIRE_FTXUI();
  Widget card = group({text("A card of thirty-two characters.")});
  card.on_click = "(state-set \"opened\" \"1\")";
  Widget feed = window("Feed", {card, message_input("Say", "draft")});
  feed.id = "feed";
  Term t(group({feed}));
  if (!t.be.unicode_glyphs())
    GTEST_SKIP() << "the corners are found by their box-drawing glyphs";
  const std::string tl = "\xE2\x95\xAD", br = "\xE2\x95\xAF";
  int x0 = 0, y0 = 0, rx = 0, ry = 0;
  ASSERT_TRUE(find_cell(t.screen, tl, x0, y0)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, br, rx, ry)) << t.screen;
  EXPECT_LT(rx, t.width - 1) << "not to the screen's edge\n" << t.screen;
  EXPECT_LE(rx - x0 + 1, 32 + 6) << "the card's width, its gutter and the frame\n" << t.screen;
  EXPECT_TRUE(t.shows("A card of thirty-two characters.")) << t.screen;

  drag(t, rx, ry - 1, rx + 12, ry - 1); // the right edge
  int nx = 0, ny = 0;
  ASSERT_TRUE(find_cell(t.screen, br, nx, ny)) << t.screen;
  EXPECT_EQ(nx, rx + 12) << t.screen;
  t.type("hi");
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, br, nx, ny)) << t.screen;
  EXPECT_EQ(nx, rx + 12) << "the user's width holds\n" << t.screen;
}

// §5.9: a window closed with its [x] comes back from the built-in Windows menu.
TEST(AriadneFtxui, AClosedWindowReopensFromTheWindowsMenu) {
  REQUIRE_FTXUI();
  Widget w = window("Panel", {text("body")});
  w.id = "panel";
  w.closable = true;
  Term t(group({menubar({menu("File", {menu_action("Quit", "quit")})}), w}));
  ASSERT_TRUE(t.shows("Windows")) << t.screen;
  ASSERT_TRUE(t.click("[x]"));
  EXPECT_EQ(val(t.app, "tree.panel.open"), "0");
  t.draw();
  EXPECT_FALSE(t.shows("body")) << t.screen;
  ASSERT_TRUE(t.click("Windows"));
  ASSERT_TRUE(t.shows("[ ] Panel")) << "unticked while closed\n" << t.screen;
  ASSERT_TRUE(t.click("[ ] Panel"));
  EXPECT_EQ(val(t.app, "tree.panel.open"), "1");
  t.draw();
  EXPECT_TRUE(t.shows("body")) << t.screen;
}

// §5.9: picking a window in the Windows menu brings it to the front and leaves it open, and so
// does maximizing it: here by the document writing tree.<id>.maximized.
TEST(AriadneFtxui, TheWindowsMenuAndMaximizeBringAWindowToTheFront) {
  REQUIRE_FTXUI();
  // Two windows in the same place: Beta, drawn last, covers Alpha.
  Widget a = window("Alpha", {text("underneath")});
  Widget b = window("Beta", {text("covering")});
  a.id = "alpha";
  b.id = "beta";
  a.has_pos = b.has_pos = true;
  a.pos_x = b.pos_x = 16;
  a.pos_y = b.pos_y = 32;
  Term t(group({a, b}));
  ASSERT_TRUE(t.shows("covering") && !t.shows("underneath")) << t.screen;
  ASSERT_TRUE(t.click("Windows"));
  ASSERT_TRUE(t.click("[x] Alpha")) << "ticked: it is open\n" << t.screen;
  t.draw();
  EXPECT_EQ(val(t.app, "tree.alpha.open"), "1") << "still open";
  EXPECT_TRUE(t.shows("underneath") && !t.shows("covering")) << "Alpha on top\n" << t.screen;

  cvc::state::instance(t.app)("tree.beta.maximized").value(std::string("1"));
  t.draw();
  EXPECT_TRUE(t.shows("covering") && !t.shows("underneath")) << "Beta on top\n" << t.screen;
}

TEST(AriadneFtxui, FocusRaisesItsWindow) {
  REQUIRE_FTXUI();
  // Two overlapping windows: Beta is on top. Focusing Alpha's checkbox brings Alpha up.
  Widget a = window("Alpha", {checkbox("Hidden", "h")});
  Widget b = window("Beta", {text("covering")});
  a.has_pos = b.has_pos = true;
  a.pos_x = b.pos_x = 16;
  a.pos_y = b.pos_y = 32;
  Term t(group({a, b}));
  EXPECT_FALSE(t.shows("Hidden")) << t.screen;
  t.key("Tab");
  t.draw();
  EXPECT_TRUE(t.shows("Hidden")) << t.screen;
}

TEST(AriadneFtxui, DisabledWidgetsAreSkipped) {
  REQUIRE_FTXUI();
  Widget a = checkbox("A", "a");
  a.enabled_when = "(= 1 2)";
  Term t(group({a, checkbox("B", "b")}));
  t.key("Tab"); // A is disabled: focus lands on B
  t.type(" ");
  EXPECT_EQ(val(t.app, "a"), "0");
  EXPECT_EQ(val(t.app, "b"), "1");
  ASSERT_TRUE(t.click("[ ] A"));
  EXPECT_EQ(val(t.app, "a"), "0") << "a click on a disabled widget does nothing";
}

TEST(AriadneFtxui, TooltipShowsForTheFocusedWidget) {
  REQUIRE_FTXUI();
  Widget c = checkbox("A", "a");
  c.tooltip = "toggles the thing";
  Term t(group({c}));
  EXPECT_FALSE(t.shows("toggles the thing"));
  t.key("Tab");
  t.draw();
  EXPECT_TRUE(t.shows("toggles the thing")) << t.screen;
}

// §10.2 a tooltip on a terminal: word-wrapped to the columns (the space a row breaks at dropped, a
// word longer than a row cut, wide glyphs two cells), its own line breaks kept, at most the rows it
// is given, the last of them then ending with the ellipsis. One that fits is one row, as written.
TEST(AriadneFtxui, TooltipRowsWrapToTheColumns) {
  using Rows = std::vector<std::string>;
  EXPECT_EQ(FtxuiBackend::tooltip_rows("toggles the thing", 78, 12, "..."),
            Rows{"toggles the thing"});
  EXPECT_EQ(FtxuiBackend::tooltip_rows("the quick brown fox", 10, 12, "..."),
            (Rows{"the quick", "brown fox"}));
  EXPECT_EQ(FtxuiBackend::tooltip_rows("one\ntwo three\r\n", 20, 12, "..."),
            (Rows{"one", "two three"}));
  EXPECT_EQ(FtxuiBackend::tooltip_rows("abcdefghij", 4, 12, "..."), (Rows{"abcd", "efgh", "ij"}));
  EXPECT_EQ(FtxuiBackend::tooltip_rows("aa bb cc dd ee ff", 5, 2, "..."), (Rows{"aa bb", "cc..."}));
  // 日本語の文: two cells a glyph.
  EXPECT_EQ(FtxuiBackend::tooltip_rows(
                "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x81\xAE\xE6\x96\x87", 4, 12, "..."),
            (Rows{"\xE6\x97\xA5\xE6\x9C\xAC", "\xE8\xAA\x9E\xE3\x81\xAE", "\xE6\x96\x87"}));
}

// §10.2 a long tooltip wraps to the terminal's columns on the rows that end at its last: all of it
// shows and no row is wider than the screen, wherever the focused widget is, by each edge. Past
// half the screen's rows its last row shown ends with the ellipsis. A short one is one row, as it
// was. The check that failed before the wrap: "its last words show" (it was one row, cut at the
// screen's right edge).
TEST(AriadneFtxui, LongTooltipWrapsToTheTerminal) {
  REQUIRE_FTXUI();
  std::string tip = "Starts here.";
  for (int i = 0; i < 10; ++i)
    tip += " The quick brown fox jumps over the lazy dog.";
  tip += " Ends here.";
  struct Place {
    const char *name;
    int cols, rows;
    float x, y; // the window's pos:, px (8 by 16 a cell)
  };
  const Place places[] = {{"top left", 80, 24, 0.0f, 16.0f},
                          {"top right", 80, 24, 56.0f * 8.0f, 16.0f},
                          {"bottom left", 80, 24, 0.0f, 19.0f * 16.0f},
                          {"bottom right", 80, 24, 56.0f * 8.0f, 19.0f * 16.0f},
                          {"wide", 132, 40, 100.0f * 8.0f, 30.0f * 16.0f}};
  const auto lines = [](const std::string &screen) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= screen.size()) {
      std::size_t nl = screen.find('\n', start);
      if (nl == std::string::npos)
        nl = screen.size();
      std::string l = screen.substr(start, nl - start);
      if (!l.empty() && l.back() == '\r')
        l.pop_back();
      out.push_back(l);
      start = nl + 1;
    }
    return out;
  };
  for (const Place &p : places) {
    SCOPED_TRACE(p.name);
    Widget c = checkbox("Long", "long");
    c.tooltip = tip;
    Widget w = window("Edge", {c});
    w.has_pos = true;
    w.pos_x = p.x;
    w.pos_y = p.y;
    Term t(group({w}));
    t.width = p.cols;
    t.height = p.rows;
    t.key("Tab");
    t.draw();
    EXPECT_TRUE(t.shows("Starts here.")) << t.screen;
    EXPECT_TRUE(t.shows("Ends here.")) << "its last words show\n" << t.screen;
    const std::vector<std::string> rows = lines(t.screen);
    for (const std::string &r : rows)
      EXPECT_LE(cvc::text::display_width(r), static_cast<std::size_t>(p.cols)) << r;
    int x = 0, y = 0;
    ASSERT_TRUE(find_cell(t.screen, "Ends here.", x, y));
    EXPECT_EQ(y, p.rows - 1) << "its last row is the screen's\n" << t.screen;
    ASSERT_TRUE(find_cell(t.screen, "Starts here.", x, y));
    EXPECT_EQ(x, 1) << "a cell of margin";
    EXPECT_GT(p.rows - y, 2) << "on several rows\n" << t.screen;
  }

  // Narrow and short: half the screen's rows, the last ending with the ellipsis.
  {
    Widget c = checkbox("Long", "long");
    c.tooltip = tip;
    Term t(group({c}));
    t.width = 40;
    t.height = 12;
    t.key("Tab");
    t.draw();
    int x = 0, y = 0;
    ASSERT_TRUE(find_cell(t.screen, "Starts here.", x, y)) << t.screen;
    EXPECT_EQ(y, 12 - 6) << "half the screen's rows\n" << t.screen;
    const std::vector<std::string> rows = lines(t.screen);
    ASSERT_GE(rows.size(), 12u);
    const std::string &last = rows[11];
    const std::string trimmed = last.substr(0, last.find_last_not_of(' ') + 1);
    EXPECT_TRUE(trimmed.size() >= 3 &&
                (trimmed.compare(trimmed.size() - 3, 3, "\xE2\x80\xA6") == 0 ||
                 trimmed.compare(trimmed.size() - 3, 3, "...") == 0))
        << "the last row shown ends with the ellipsis\n"
        << t.screen;
    for (const std::string &r : rows)
      EXPECT_LE(cvc::text::display_width(r), 40u) << r;
  }

  // A short tooltip: one row, at the screen's last row, a cell in.
  {
    Widget c = checkbox("A", "a");
    c.tooltip = "toggles the thing";
    Term t(group({c}));
    t.key("Tab");
    t.draw();
    int x = 0, y = 0;
    ASSERT_TRUE(find_cell(t.screen, "toggles the thing", x, y)) << t.screen;
    EXPECT_EQ(x, 1);
    EXPECT_EQ(y, t.height - 1);
    EXPECT_FALSE(
        find_cell(lines(t.screen)[static_cast<std::size_t>(t.height - 2)], "toggles", x, y))
        << "one row\n"
        << t.screen;
  }
}
// §10.2 a tooltip with options, in a terminal: its size in cells (8 x 16 px a cell), its colours
// in place of the inverse video, a frame in its border colour, padding in whole cells; and with no
// options, as before (inverse, a cell of margin).
namespace {
std::string row_text(const TermRows &rows, std::size_t y); // below
} // namespace

TEST(AriadneFtxui, AStyledTooltipKeepsToItsSizeAndColours) {
  REQUIRE_FTXUI();
  std::string tip = "Starts here.";
  for (int i = 0; i < 2; ++i) // about 8 rows at 18 columns: within half the screen's 24
    tip += " The quick brown fox jumps over the lazy dog.";
  tip += " Finished.";
  Widget c = checkbox("Long", "long");
  c.tooltip = tip;
  TooltipOptions &o = c.tooltip_spec.look;
  o.max_width.value = 24.0f * 8.0f; // 24 cells
  // Yellow on blue, in a red frame.
  o.background = ItemColor{true, {0.0f, 0.0f, 1.0f}};
  o.color = ItemColor{true, {1.0f, 1.0f, 0.0f}};
  o.border = ItemColor{true, {1.0f, 0.0f, 0.0f}};
  o.pad_x = 16.0f; // 2 cells
  o.pad_y = 0.0f;
  FtxuiBackend::Options opts;
  opts.palette = FtxuiBackend::Options::Palette::Rgb24;
  Term t(group({window("Edge", {c})}), opts);
  t.key("Tab");
  t.draw();
  ASSERT_TRUE(t.be.tooltip_styled());
  EXPECT_TRUE(t.shows("Starts here.")) << t.screen;
  EXPECT_TRUE(t.shows("Finished.")) << "all of it shows\n" << t.screen;
  const TermRows rows = t.be.render_tooltip(80, 12);
  ASSERT_GE(rows.size(), 3u);
  for (const std::vector<TermCell> &r : rows)
    EXPECT_EQ(r.size(), rows[0].size());
  EXPECT_LE(rows[0].size(), 24u) << "max_width: 24 cells";
  EXPECT_EQ(rows[0][0].ch, "\xe2\x94\x8c") << "a frame: border: is a colour"; // ┌
  EXPECT_NE(rows[0][0].fg.find("38;2;255;0;0"), std::string::npos) << rows[0][0].fg;
  // The first row of text: the frame, two cells of padding, then the text.
  const std::string first = row_text(rows, 1);
  EXPECT_EQ(rows[1][3].ch, "S") << first;
  EXPECT_EQ(rows[1][2].ch, " ") << first;
  EXPECT_FALSE(rows[1][3].inverted) << "its colours, not the inverse";
  EXPECT_NE(rows[1][3].fg.find("38;2;255;255;0"), std::string::npos) << rows[1][3].fg;
  EXPECT_NE(rows[1][3].bg.find("48;2;0;0;255"), std::string::npos) << rows[1][3].bg;
  bool ends = false;
  for (std::size_t y = 0; y < rows.size(); ++y)
    ends = ends || row_text(rows, y).find("Finished.") != std::string::npos;
  EXPECT_TRUE(ends) << "wrapped inside the frame";

  // No options: as before.
  Widget plain = checkbox("Plain", "plain");
  plain.tooltip = "short words";
  Term p(group({window("Edge", {plain})}), opts);
  p.key("Tab");
  p.draw();
  EXPECT_FALSE(p.be.tooltip_styled());
  const TermRows one = p.be.render_tooltip(80, 12);
  ASSERT_EQ(one.size(), 1u);
  EXPECT_EQ(row_text(one, 0), " short words ");
  EXPECT_TRUE(one[0][1].inverted);
}

// §10.2 a tooltip's picture, in a terminal: half blocks above the text, no larger than its own
// pixels (8 x 16 px a cell), on at most half the tooltip's rows; with no text, the picture alone.
TEST(AriadneFtxui, AStyledTooltipsPictureIsHalfBlocksAboveTheText) {
  REQUIRE_FTXUI();
  // 32 x 32 px, red over blue: 4 cells wide at most, 2 rows at the 8 x 16 cell.
  std::vector<unsigned char> px(32 * 32 * 3, 0);
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 32; ++x)
      px[static_cast<std::size_t>((y * 32 + x) * 3 + (y < 16 ? 0 : 2))] = 255;
  cvc::image img(32, 32, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px.data());
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Color;
  opts.palette = FtxuiBackend::Options::Palette::Rgb24;
  Widget c = checkbox("Pic", "pic");
  c.tooltip = "A caption.";
  c.tooltip_spec.image_src = "photo";
  Term t(group({window("Edge", {c})}), opts);
  t.be.set_image("photo", img);
  t.key("Tab");
  t.draw();
  ASSERT_TRUE(t.be.tooltip_styled());
  const TermRows rows = t.be.render_tooltip(80, 12);
  ASSERT_GE(rows.size(), 2u);
  const std::string top = row_text(rows, 0);
  EXPECT_NE(top.find("\xe2\x96\x80"), std::string::npos) << "half blocks first: " << top; // ▀
  EXPECT_EQ(row_text(rows, rows.size() - 1).find("A caption."), 1u)
      << "the text below it, a cell of padding";
  int blocks = 0;
  for (const TermCell &cell : rows[0])
    blocks += cell.ch == "\xe2\x96\x80" ? 1 : 0;
  EXPECT_LE(blocks, 4) << "never larger than its own pixels";
  EXPECT_GE(blocks, 1);
  EXPECT_LE(static_cast<int>(rows.size()), 3) << "two rows of picture at most, then the text";

  // With no text: the picture alone.
  Widget bare = checkbox("Bare", "bare");
  bare.tooltip_spec.image_src = "photo";
  Term b(group({window("Edge", {bare})}), opts);
  b.be.set_image("photo", img);
  b.key("Tab");
  b.draw();
  ASSERT_TRUE(b.be.tooltip_styled());
  const TermRows alone = b.be.render_tooltip(80, 12);
  ASSERT_FALSE(alone.empty());
  EXPECT_NE(row_text(alone, 0).find("\xe2\x96\x80"), std::string::npos) << row_text(alone, 0);
}

// §5.19 a group with on_click is one item: a click on its text is the group's, a click on its
// button the button's; Tab reaches the group before its button, Enter fires it, and focus marks it
// in a gutter column.
TEST(AriadneFtxui, GroupClickCoversTheCardButNotItsButton) {
  REQUIRE_FTXUI();
  Widget card = group(
      {text("Post {i}"), text("body of {i}"), button("Like", "(state-set \"liked\" \"{i}\")")});
  card.on_click = "(state-set \"opened\" \"{i}\")";
  card.tooltip = "Open the post";
  card.repeat = "(state-get \"n\")";
  Term t(group({card}));
  cvc::state::instance(t.app)("n").value(std::string("2"));
  const auto settle = [&] {
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
    t.draw();
  };
  t.draw();
  ASSERT_TRUE(t.shows(" Post 1")) << "a gutter column before the card\n" << t.screen;
  EXPECT_TRUE(t.be.capabilities().item_groups);

  ASSERT_TRUE(t.click("body of 1"));
  settle();
  EXPECT_EQ(val(t.app, "opened"), "1");
  EXPECT_EQ(val(t.app, "liked"), "");
  const std::string mark = t.be.unicode_glyphs() ? "\xE2\x96\x8C" : ">";
  EXPECT_TRUE(t.shows(mark + "body of 1")) << "the click focused the card\n" << t.screen;
  EXPECT_TRUE(t.shows("Open the post")) << t.screen;

  cvc::state::instance(t.app)("opened").value(std::string());
  ASSERT_TRUE(t.click("[ Like ]"));
  settle();
  EXPECT_EQ(val(t.app, "liked"), "0");
  EXPECT_EQ(val(t.app, "opened"), "") << "the button's click is not the card's";

  t.key("Tab"); // from the first card's button to the second card
  t.draw();
  EXPECT_TRUE(t.shows(mark + "Post 1")) << t.screen;
  t.key("Return");
  settle();
  EXPECT_EQ(val(t.app, "opened"), "1");
  t.key("Tab"); // and on to its button
  t.key("Return");
  settle();
  EXPECT_EQ(val(t.app, "liked"), "1");
  EXPECT_EQ(val(t.app, "opened"), "1");
}

// §5.19 the innermost taker keeps a click: a picture or a line with its own on_click inside a
// clickable group, or a clickable group inside another.
TEST(AriadneFtxui, GroupClickGoesToTheInnermostHandler) {
  REQUIRE_FTXUI();
  Widget avatar = text("avatar");
  avatar.on_click = "(state-set \"hit\" \"avatar\")";
  Widget inner = group({text("quoted post")});
  inner.on_click = "(state-set \"hit\" \"quote\")";
  Widget card = group({avatar, text("card text"), inner});
  card.on_click = "(state-set \"hit\" \"card\")";
  Term t(group({card}));
  const auto clicked = [&](const char *where) {
    cvc::state::instance(t.app)("hit").value(std::string());
    EXPECT_TRUE(t.click(where)) << where << "\n" << t.screen;
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
    return val(t.app, "hit");
  };
  EXPECT_EQ(clicked("card text"), "card");
  EXPECT_EQ(clicked("avatar"), "avatar");
  EXPECT_EQ(clicked("quoted post"), "quote");
}

// §5.19 hover: highlight lights a group while the pointer is over any of it; on_hover_end runs
// once when it leaves.
TEST(AriadneFtxui, GroupHoverHighlightsAndReportsTheEnd) {
  REQUIRE_FTXUI();
  Widget card = group({text("hover me"), button("Inside", "x")});
  card.hover_highlight = true;
  card.on_hover = "(state-set \"over\" \"1\")";
  card.on_hover_end = "(state-set \"left\" (str (+ 1 (int (state-get \"left\")))))";
  Term t(group({card, text("elsewhere")}));
  cvc::state::instance(t.app)("left").value(std::string("0"));
  const std::string bar = t.be.unicode_glyphs() ? "\xE2\x94\x82" : "|";
  ASSERT_TRUE(t.shows(" hover me")) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "[ Inside ]", x, y));
  t.mouse(TermEvent::Mouse::Move, x + 2, y); // over the button inside it: the group's too
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  t.draw();
  EXPECT_TRUE(t.shows(bar + "hover me")) << t.screen;
  EXPECT_EQ(val(t.app, "over"), "1");
  EXPECT_EQ(val(t.app, "left"), "0");
  ASSERT_TRUE(find_cell(t.screen, "elsewhere", x, y));
  t.mouse(TermEvent::Mouse::Move, x, y);
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  t.draw();
  t.draw();
  EXPECT_TRUE(t.shows(" hover me")) << t.screen;
  EXPECT_EQ(val(t.app, "left"), "1") << "once, not every frame it is away";
}

TEST(AriadneFtxui, GridLaysCellsIntoColumns) {
  REQUIRE_FTXUI();
  Widget g = group({text("a1"), text("b1"), text("a2"), text("b2")});
  g.layout.kind = LayoutKind::Grid;
  g.layout.col_widths = {Track{Unit::Px, 80.0f}, Track{}};
  g.layout.borders = BorderShow::Inner;
  Term t(group({g}));
  int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  ASSERT_TRUE(find_cell(t.screen, "a1", x1, y1)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "b1", x2, y2)) << t.screen;
  EXPECT_EQ(y1, y2);
  EXPECT_EQ(x2, x1 + 10 + 1) << "an 80px (10-cell) column, then the seam\n" << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "a2", x2, y2));
  EXPECT_EQ(x2, x1);
  EXPECT_EQ(y2, y1 + 2) << "the next row, under a seam\n" << t.screen;
}

TEST(AriadneFtxui, RowSplitSeamDragResizesPanesAndPersists) {
  REQUIRE_FTXUI();
  Widget g = group({text("top"), text("bottom")});
  g.id = "split";
  g.layout.kind = LayoutKind::Grid;
  g.layout.row_heights = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 80.0f}}; // 5 rows each
  g.layout.resizable = true;
  Term t(group({g}));
  int x = 0, top = 0, bx = 0, bottom = 0;
  ASSERT_TRUE(find_cell(t.screen, "top", x, top)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "bottom", bx, bottom)) << t.screen;
  EXPECT_EQ(bottom, top + 6) << "5 rows, then the seam\n" << t.screen;
  EXPECT_EQ(val(t.app, "tree.split.tracks"), "80,80");
  const int seam = top + 5;
  t.mouse(TermEvent::Mouse::Press, x, seam);
  t.mouse(TermEvent::Mouse::Move, x, seam + 2);
  t.mouse(TermEvent::Mouse::Release, x, seam + 2);
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, "bottom", bx, bottom)) << t.screen;
  EXPECT_EQ(bottom, top + 8) << t.screen;
  EXPECT_EQ(val(t.app, "tree.split.tracks"), "112,48") << "7 and 3 rows, persisted in px";
}

TEST(AriadneFtxui, PersistedTracksSeedTheSplit) {
  REQUIRE_FTXUI();
  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  cvc::state::instance(app)("tree.split.tracks").value("32,128"); // 2 rows, 8 rows
  Widget g = group({text("top"), text("bottom")});
  g.id = "split";
  g.layout.kind = LayoutKind::Grid;
  g.layout.row_heights = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 80.0f}};
  g.layout.resizable = true;
  rt.set_root(group({g}));
  const std::string s = be.render_to_string(rt, 40, 20);
  int x = 0, top = 0, bottom = 0;
  ASSERT_TRUE(find_cell(s, "top", x, top)) << s;
  ASSERT_TRUE(find_cell(s, "bottom", x, bottom)) << s;
  EXPECT_EQ(bottom, top + 3) << s;
}

TEST(AriadneFtxui, ANaturalPaneIsNotPinnedByTheFirstWalk) {
  REQUIRE_FTXUI();
  // A row split whose second pane has no authored height lays out naturally. The first walk runs
  // before FTXUI has laid anything out, so measuring that pane then read a box never laid out (one
  // cell, 16 px) and persisted it, and the next load pinned the pane at one row.
  auto make = [] {
    Widget g = group({text("top"), text("one\ntwo\nthree")});
    g.id = "split";
    g.layout.kind = LayoutKind::Grid;
    g.layout.row_heights = {Track{Unit::Px, 80.0f}, Track{}};
    g.layout.resizable = true;
    return g;
  };
  Term t(group({make()}));
  EXPECT_EQ(val(t.app, "tree.split.tracks"), "80,0") << "the natural pane is not set";
  t.draw();
  EXPECT_EQ(val(t.app, "tree.split.tracks"), "80,0") << "nor once it has been laid out";

  // A reload from what was persisted keeps the pane natural: all three lines show.
  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  cvc::state::instance(app)("tree.split.tracks").value(val(t.app, "tree.split.tracks"));
  rt.set_root(group({make()}));
  const std::string s = be.render_to_string(rt, 40, 20);
  EXPECT_NE(s.find("three"), std::string::npos) << s;

  // Dragging the seam fixes both panes, and both persist.
  int x = 0, top = 0;
  ASSERT_TRUE(find_cell(t.screen, "top", x, top)) << t.screen;
  t.mouse(TermEvent::Mouse::Press, x, top + 5);
  t.mouse(TermEvent::Mouse::Move, x, top + 4);
  t.mouse(TermEvent::Mouse::Release, x, top + 4);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.split.tracks"), "64,64") << "4 rows and the 3-row pane plus 1";
}

TEST(AriadneFtxui, ResizableTableColumnSeamDrags) {
  REQUIRE_FTXUI();
  Widget g = group({text("a1"), text("b1"), text("a2"), text("b2")});
  g.layout.kind = LayoutKind::Grid;
  g.layout.col_widths = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 80.0f}};
  g.layout.borders = BorderShow::Inner;
  g.layout.resizable = true;
  Term t(group({g}));
  int ax = 0, ay = 0, bx = 0, by = 0;
  ASSERT_TRUE(find_cell(t.screen, "a1", ax, ay)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "b1", bx, by)) << t.screen;
  ASSERT_EQ(bx, ax + 11) << t.screen;
  t.mouse(TermEvent::Mouse::Press, bx - 1, by); // the seam left of column 2
  t.mouse(TermEvent::Mouse::Move, bx + 3, by);
  t.mouse(TermEvent::Mouse::Release, bx + 3, by);
  t.draw();
  int nbx = 0, nby = 0;
  ASSERT_TRUE(find_cell(t.screen, "b1", nbx, nby)) << t.screen;
  EXPECT_EQ(nbx, bx + 4) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "b2", nbx, nby));
  EXPECT_EQ(nbx, bx + 4) << "every row follows the column\n" << t.screen;
}

TEST(AriadneFtxui, DraggedTableColumnsPersistAndSeedTheNextLoad) {
  REQUIRE_FTXUI();
  auto make = [] {
    Widget g = group({text("a1"), text("b1"), text("c1"), text("a2"), text("b2"), text("c2")});
    g.id = "tbl";
    g.layout.kind = LayoutKind::Grid;
    g.layout.col_widths = {Track{Unit::Px, 80.0f}, Track{Unit::Px, 80.0f},
                           Track{Unit::Percent, 50.0f}};
    g.layout.borders = BorderShow::Inner;
    g.layout.resizable = true;
    return g;
  };
  Term t(group({make()}));
  EXPECT_EQ(val(t.app, "tree.tbl.columns"), "80,80,0")
      << "authored px as written; the stretch column is not set";
  int ax = 0, ay = 0, bx = 0, by = 0;
  ASSERT_TRUE(find_cell(t.screen, "a1", ax, ay)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "b1", bx, by)) << t.screen;
  ASSERT_EQ(bx, ax + 11) << t.screen;
  t.mouse(TermEvent::Mouse::Press, bx - 1, by); // the seam: 4 cells from column 2 to column 1
  t.mouse(TermEvent::Mouse::Move, bx + 3, by);
  t.mouse(TermEvent::Mouse::Release, bx + 3, by);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.tbl.columns"), "112,48,0") << "14 and 6 cells, in px";

  // A new load seeds the widths from state: column 2 starts 14 cells (and the seam) in, column 3
  // 6 cells after that.
  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  cvc::state::instance(app)("tree.tbl.columns").value("112,48,0");
  rt.set_root(group({make()}));
  const std::string s = be.render_to_string(rt, 80, 10);
  int cx = 0, cy = 0;
  ASSERT_TRUE(find_cell(s, "a1", ax, ay)) << s;
  ASSERT_TRUE(find_cell(s, "b1", bx, by)) << s;
  ASSERT_TRUE(find_cell(s, "c1", cx, cy)) << s;
  EXPECT_EQ(bx, ax + 15) << s;
  EXPECT_EQ(cx, bx + 7) << s;
  EXPECT_EQ(val(app, "tree.tbl.columns"), "112,48,0") << "and reports them back unchanged";
}

namespace {
// type: table "t": two 80 px (10-cell) sortable columns over two rows, inner borders.
Widget sort_table() {
  Widget t = table("t",
                   {TableColumn{"name", Track{Unit::Px, 80.0f}, "name"},
                    TableColumn{"size", Track{Unit::Px, 80.0f}, "size"}},
                   "2", {text("n{i}"), text("s{i}")});
  t.layout.borders = BorderShow::Inner;
  return t;
}
} // namespace

// The header shows the sort: the sorted column's label with ▲ (ascending) or ▼ (descending).
TEST(AriadneFtxui, ATableHeaderShowsTheSort) {
  REQUIRE_FTXUI();
  Term t(group({sort_table()}));
  EXPECT_TRUE(t.shows("name")) << t.screen;
  EXPECT_FALSE(t.shows("\xE2\x96\xB2")) << "no sort yet\n" << t.screen;
  cvc::state::instance(t.app)("tree.t.sort").value(std::string("name"));
  t.draw();
  EXPECT_TRUE(t.shows("name \xE2\x96\xB2")) << t.screen;
  cvc::state::instance(t.app)("tree.t.sort").value(std::string("-name"));
  t.draw();
  EXPECT_TRUE(t.shows("name \xE2\x96\xBC")) << t.screen;
  EXPECT_FALSE(t.shows("size \xE2\x96")) << t.screen;
  // Every row is a row of the one grid: the cells are under their headers.
  int hx = 0, hy = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  ASSERT_TRUE(find_cell(t.screen, "size", hx, hy)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "s0", x0, y0)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "s1", x1, y1)) << t.screen;
  EXPECT_EQ(x0, hx) << t.screen;
  EXPECT_EQ(x1, hx) << t.screen;
  EXPECT_EQ(y0, hy + 2) << "under the header, past the rule\n" << t.screen;
  EXPECT_EQ(y1, y0 + 2) << t.screen;
}

// A click on a header sorts by it, and toggles the way; so does Enter on a header with focus.
TEST(AriadneFtxui, AClickOnATableHeaderTogglesTheSort) {
  REQUIRE_FTXUI();
  Term t(group({sort_table()}));
  // The keyboard: the headers are stops in Tab order, and Enter sorts by the one with focus.
  t.key("Tab");
  t.draw();
  t.key("Return");
  t.draw();
  EXPECT_EQ(val(t.app, "tree.t.sort"), "name") << "Enter on the first header\n" << t.screen;
  ASSERT_TRUE(t.click("name")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.t.sort"), "-name");
  EXPECT_TRUE(t.shows("name \xE2\x96\xBC")) << t.screen;
  ASSERT_TRUE(t.click("name"));
  EXPECT_EQ(val(t.app, "tree.t.sort"), "name");
  ASSERT_TRUE(t.click("size"));
  EXPECT_EQ(val(t.app, "tree.t.sort"), "size") << "another column: it, ascending";
  t.key("Return"); // the click left the focus on it
  t.draw();
  EXPECT_EQ(val(t.app, "tree.t.sort"), "-size") << t.screen;
}

// A seam drag on a body row moves that column in every row, the header's too, and the widths
// persist to tree.<id>.columns and seed the next load.
TEST(AriadneFtxui, ATableColumnDraggedOnAnyRowMovesInEveryRowAndPersists) {
  REQUIRE_FTXUI();
  Term t(group({sort_table()}));
  EXPECT_EQ(val(t.app, "tree.t.columns"), "80,80") << "authored px as written";
  int ax = 0, ay = 0, bx = 0, by = 0;
  ASSERT_TRUE(find_cell(t.screen, "n1", ax, ay)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "s1", bx, by)) << t.screen;
  ASSERT_EQ(bx, ax + 11) << t.screen;
  t.mouse(TermEvent::Mouse::Press, bx - 1, by); // the seam on the last row
  t.mouse(TermEvent::Mouse::Move, bx + 3, by);
  t.mouse(TermEvent::Mouse::Release, bx + 3, by);
  t.draw();
  for (const char *cell : {"size", "s0", "s1"}) {
    int x = 0, y = 0;
    ASSERT_TRUE(find_cell(t.screen, cell, x, y)) << cell << "\n" << t.screen;
    EXPECT_EQ(x, bx + 4) << cell << "\n" << t.screen;
  }
  EXPECT_EQ(val(t.app, "tree.t.columns"), "112,48") << "14 and 6 cells, in px";

  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  cvc::state::instance(app)("tree.t.columns").value("112,48");
  rt.set_root(group({sort_table()}));
  const std::string s = be.render_to_string(rt, 80, 12);
  int nx = 0, ny = 0, sx = 0, sy = 0;
  ASSERT_TRUE(find_cell(s, "name", nx, ny)) << s;
  ASSERT_TRUE(find_cell(s, "size", sx, sy)) << s;
  EXPECT_EQ(sx, nx + 15) << "seeded: 14 cells and the seam\n" << s;
  EXPECT_EQ(val(app, "tree.t.columns"), "112,48");
}

// A table that takes its columns and cells from state (columns: {bind}, cells: {bind}), loaded
// from a document: nothing while there are no columns; then the headers are the labels at the
// columns' key, each row's cells the text under them (empty where there is none), and a click on a
// sortable header sorts. A third column written between frames is drawn on the next frame.
TEST(AriadneFtxui, ATableTakesItsColumnsAndCellsFromState) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app loader_app;
  const LoadResult r = load_string(loader_app, R"(
meta: { name: Runs, min_libcvc: "0.0.0" }
windows:
  - window: Runs
    children:
      - type: table
        id: runs
        rows: runs.count
        borders: { show: inner }
        columns: { bind: runs.columns }
        cells: { bind: runs.cells }
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << ::testing::PrintToString(r.warnings);
  Term t(r.root);
  EXPECT_FALSE(t.shows("world")) << t.screen;
  cvc::state &st = cvc::state::instance(t.app);
  st("runs.count").value(std::string("2"));
  st("runs.columns.0.label").value(std::string("world"));
  st("runs.columns.0.width").value(std::string("80"));
  st("runs.columns.1.label").value(std::string("success"));
  st("runs.columns.1.width").value(std::string("80"));
  st("runs.columns.1.sort").value(std::string("success"));
  st("runs.cells.0.0").value(std::string("w0"));
  st("runs.cells.0.1").value(std::string("0.82"));
  st("runs.cells.1.0").value(std::string("w1"));
  t.draw();
  int hx = 0, hy = 0, sx = 0, sy = 0, x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "world", hx, hy)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "success", sx, sy)) << t.screen;
  EXPECT_EQ(sy, hy) << "one header row\n" << t.screen;
  EXPECT_EQ(sx, hx + 11) << "80 px columns: 10 cells and the seam\n" << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "w0", x, y)) << t.screen;
  EXPECT_EQ(x, hx) << t.screen;
  EXPECT_EQ(y, hy + 2) << "under the header, past the rule\n" << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "0.82", x, y)) << t.screen;
  EXPECT_EQ(x, sx) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "w1", x, y)) << t.screen;
  EXPECT_EQ(y, hy + 4) << t.screen;

  ASSERT_TRUE(t.click("success")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.runs.sort"), "success");
  EXPECT_TRUE(t.shows("success \xE2\x96\xB2")) << t.screen;

  st("runs.columns.2.label").value(std::string("steps"));
  st("runs.cells.0.2").value(std::string("120"));
  t.draw();
  int tx = 0, ty = 0;
  ASSERT_TRUE(find_cell(t.screen, "steps", tx, ty)) << t.screen;
  EXPECT_EQ(ty, hy) << t.screen;
  EXPECT_GT(tx, sx) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "120", x, y)) << t.screen;
  EXPECT_EQ(x, tx) << t.screen;
  EXPECT_EQ(val(t.app, "tree.runs.column_labels"), "world\nsuccess\nsteps");
}

// A seam dragged in a table whose columns are from state moves its columns only: relabelled (the
// same count), the table draws its new columns at their own widths, and the persisted widths are
// theirs. Back to the old labels, the old columns have the widths they were dragged to.
TEST(AriadneFtxui, ATableFromStateKeepsDraggedWidthsWithTheirColumns) {
  REQUIRE_FTXUI();
  Widget tbl = table("t", {}, "2", {});
  auto spec = std::make_shared<TableSpec>(*tbl.table);
  spec->columns_bind = "cols";
  spec->cells_bind = "cells";
  tbl.table = std::move(spec);
  tbl.layout.borders = BorderShow::Inner;
  Term t(group({tbl}));
  cvc::state &st = cvc::state::instance(t.app);
  for (const char *c : {"0", "1"})
    st(std::string("cols.") + c + ".width").value(std::string("80"));
  st("cols.0.label").value(std::string("name"));
  st("cols.1.label").value(std::string("size"));
  for (const char *r : {"0", "1"}) {
    st(std::string("cells.") + r + ".0").value(std::string("n") + r);
    st(std::string("cells.") + r + ".1").value(std::string("s") + r);
  }
  t.draw();
  EXPECT_EQ(val(t.app, "tree.t.columns"), "80,80") << t.screen;
  int ax = 0, ay = 0, bx = 0, by = 0;
  ASSERT_TRUE(find_cell(t.screen, "n1", ax, ay)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "s1", bx, by)) << t.screen;
  ASSERT_EQ(bx, ax + 11) << t.screen;
  t.mouse(TermEvent::Mouse::Press, bx - 1, by); // the seam on the last row
  t.mouse(TermEvent::Mouse::Move, bx + 3, by);
  t.mouse(TermEvent::Mouse::Release, bx + 3, by);
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "size", x, y)) << t.screen;
  EXPECT_EQ(x, bx + 4) << t.screen;
  EXPECT_EQ(val(t.app, "tree.t.columns"), "112,48") << "14 and 6 cells, in px";

  st("cols.1.label").value(std::string("bytes"));
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, "bytes", x, y)) << t.screen;
  EXPECT_EQ(x, bx) << "its own 80 px, not the dragged size's\n" << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "s1", x, y)) << t.screen;
  EXPECT_EQ(x, bx) << t.screen;
  EXPECT_EQ(val(t.app, "tree.t.columns"), "80,80");
  EXPECT_EQ(val(t.app, "tree.t.column_labels"), "name\nbytes");

  st("cols.1.label").value(std::string("size"));
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, "size", x, y)) << t.screen;
  EXPECT_EQ(x, bx + 4) << "name and size, as they were dragged\n" << t.screen;
}

// fill: true in a window with a size (Layout::fill): its px columns share the window's width in
// proportion to their widths, its rows' area runs down to what the window draws after it (a line
// that stays at the window's bottom), and the rows that fit are written to tree.<id>.fit. Measured
// on the frame before: the first frame lays it out as without fill:. A seam's drag follows the
// pointer, and the widths that persist are the columns' least ones. In a window that fits its
// content the table is as it is without fill:, and no rows fit past it (0).
TEST(AriadneFtxui, ATableFillsItsWindow) {
  REQUIRE_FTXUI();
  Widget tbl = sort_table(); // two 80 px (10-cell) columns, inner borders, two rows
  tbl.layout.fill = true;
  Widget w = window("Sized", {tbl, text("after")});
  w.id = "sized";
  w.size.w = {Unit::Px, 480.0f}; // 60 cells: 58 inside the frame
  w.size.h = {Unit::Px, 320.0f}; // 20 rows: 18 inside it
  Term t(group({w}));
  t.draw();
  int nx = 0, ny = 0, sx = 0, sy = 0, ax = 0, ay = 0, wx = 0, wy = 0;
  ASSERT_TRUE(find_cell(t.screen, "Sized", wx, wy)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "name", nx, ny)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "size", sx, sy)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "after", ax, ay)) << t.screen;
  // 58 cells: the seam's 1 and 37 past the columns' 20, shared 18 and 19.
  EXPECT_EQ(sx, nx + 29) << t.screen;
  EXPECT_EQ(ay, wy + 18) << "the line after the table, on the window's last row\n" << t.screen;
  // 17 rows for the table under its 1-row header, a row and its rule 2 each.
  EXPECT_EQ(val(t.app, "tree.t.fit"), "8") << t.screen;
  EXPECT_EQ(val(t.app, "tree.t.columns"), "80,80") << "their least widths, not as drawn";

  // A drag of the seam by 4 cells moves it about 4 cells (a cell of least width draws 2.85 here):
  // the columns' least widths by 1 each.
  t.mouse(TermEvent::Mouse::Press, sx - 1, sy + 2);
  t.mouse(TermEvent::Mouse::Move, sx + 3, sy + 2);
  t.mouse(TermEvent::Mouse::Release, sx + 3, sy + 2);
  t.draw();
  int s2x = 0, s2y = 0;
  ASSERT_TRUE(find_cell(t.screen, "size", s2x, s2y)) << t.screen;
  EXPECT_NEAR(s2x, sx + 4, 1) << t.screen;
  EXPECT_EQ(val(t.app, "tree.t.columns"), "88,72") << "11 and 9 cells at the least";

  // The same table in a window that fits its content: as without fill:.
  Widget tbl2 = sort_table();
  tbl2.layout.fill = true;
  Widget w2 = window("Fits", {tbl2, text("after")});
  w2.id = "fits";
  Term f(group({w2}));
  f.draw();
  ASSERT_TRUE(find_cell(f.screen, "name", nx, ny)) << f.screen;
  ASSERT_TRUE(find_cell(f.screen, "size", sx, sy)) << f.screen;
  ASSERT_TRUE(find_cell(f.screen, "after", ax, ay)) << f.screen;
  EXPECT_EQ(sx, nx + 11) << f.screen;
  EXPECT_EQ(ay, ny + 5) << "under the header, two rows and their rules\n" << f.screen;
  EXPECT_EQ(val(f.app, "tree.t.fit"), "0");
}

TEST(AriadneFtxui, ResizableTableWithoutBordersStillHasAGrabbableSeam) {
  REQUIRE_FTXUI();
  Widget g = group({text("a1"), text("b1")});
  g.layout.kind = LayoutKind::Grid;
  g.layout.col_widths = {Track{Unit::Px, 80.0f}, Track{}};
  g.layout.resizable = true;
  Term t(group({g}));
  int ax = 0, ay = 0, bx = 0, by = 0;
  ASSERT_TRUE(find_cell(t.screen, "a1", ax, ay)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "b1", bx, by)) << t.screen;
  ASSERT_EQ(bx, ax + 11) << "a blank one-cell seam\n" << t.screen;
  t.mouse(TermEvent::Mouse::Press, bx - 1, by);
  t.mouse(TermEvent::Mouse::Move, bx - 4, by);
  t.mouse(TermEvent::Mouse::Release, bx - 4, by);
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, "b1", bx, by)) << t.screen;
  EXPECT_EQ(bx, ax + 8) << t.screen;
}

// ---- hosted chrome (the mode the tvision backend drives) ----

namespace {

std::string row_text(const TermRows &rows, std::size_t y) {
  std::string out;
  if (y < rows.size())
    for (const TermCell &c : rows[y])
      out += c.ch.empty() ? std::string(" ") : c.ch;
  return out;
}

bool rows_show(const TermRows &rows, const std::string &s) {
  for (std::size_t y = 0; y < rows.size(); ++y)
    if (row_text(rows, y).find(s) != std::string::npos)
      return true;
  return false;
}

FtxuiBackend::Options hosted_opts() {
  FtxuiBackend::Options o;
  o.hosted = true;
  return o;
}

} // namespace

// A table that fills its window, in a window a host draws (tvision): the host's cells are the
// window's room, measured from the render before, and the rows that fit go to tree.<id>.fit.
TEST(AriadneFtxuiHosted, ATableFillsTheHostsWindow) {
  REQUIRE_FTXUI();
  Widget tbl = sort_table();
  tbl.layout.fill = true;
  Widget w = window("Sized", {tbl, text("after")});
  w.id = "sized";
  w.size.w = {Unit::Px, 320.0f};
  w.size.h = {Unit::Px, 192.0f};
  Term t(group({w}), hosted_opts());
  t.be.render_window("sized", 40, 12);
  t.draw();
  const TermRows rows = t.be.render_window("sized", 40, 12);
  ASSERT_EQ(rows.size(), 12u);
  EXPECT_NE(row_text(rows, 11).find("after"), std::string::npos)
      << "the line after the table on the last row:\n"
      << row_text(rows, 10) << "\n"
      << row_text(rows, 11);
  // 40 cells: the seam's 1 and 19 and 20 for the columns ("│" is 3 bytes of the row's text).
  std::string all;
  for (std::size_t y = 0; y < rows.size(); ++y)
    all += row_text(rows, y) + "|\n";
  const std::string head = row_text(rows, 0);
  EXPECT_EQ(head.find("\xE2\x94\x82"), 19u) << all;
  EXPECT_EQ(head.find("size"), 19u + 3u) << all;
  EXPECT_EQ(val(t.app, "tree.t.fit"), "5"); // 11 rows under the line: a 1-row header, 2 a row
}

TEST(AriadneFtxuiHosted, KeepsWindowBodiesAndAMenuModel) {
  REQUIRE_FTXUI();
  Widget w = window("Win", {checkbox("A", "a"), checkbox("B", "b")});
  w.id = "w";
  w.closable = true;
  Term t(group({menubar({menu("File", {menu_toggle("Wire", "wire"), separator(),
                                       menu_action("Quit", "quit")})}),
                text("background"), w}),
         hosted_opts());
  EXPECT_FALSE(t.shows("File")) << "no menu bar is drawn\n" << t.screen;
  EXPECT_FALSE(t.shows("Win")) << "no window frame is drawn\n" << t.screen;
  EXPECT_TRUE(t.shows("background")) << "the root body still renders\n" << t.screen;
  EXPECT_TRUE(t.be.hosted_root());
  EXPECT_TRUE(t.be.hosted_menus().empty()) << "menus join the walk from the second frame";
  t.draw();

  const auto wins = t.be.hosted_windows();
  ASSERT_EQ(wins.size(), 1u);
  EXPECT_EQ(wins[0].id, "w");
  EXPECT_EQ(wins[0].title, "Win");
  EXPECT_TRUE(wins[0].closable);
  EXPECT_GE(wins[0].content_w, 5); // "[ ] A"
  EXPECT_EQ(wins[0].content_h, 2);

  const auto menus = t.be.hosted_menus();
  ASSERT_EQ(menus.size(), 2u);
  EXPECT_EQ(menus[0].label, "File");
  ASSERT_EQ(menus[0].items.size(), 3u);
  EXPECT_TRUE(menus[0].items[0].toggle);
  EXPECT_FALSE(menus[0].items[0].checked);
  EXPECT_TRUE(menus[0].items[1].separator);
  EXPECT_EQ(menus[0].items[2].label, "Quit");
  // §5.9: the built-in Windows menu reaches the host's menu bar too, ticked while "Win" is open,
  // after SH20's Main view.
  EXPECT_EQ(menus[1].label, "Windows");
  ASSERT_EQ(menus[1].items.size(), 3u);
  EXPECT_EQ(menus[1].items[0].label, "Main view");
  EXPECT_TRUE(menus[1].items[1].separator);
  EXPECT_EQ(menus[1].items[2].label, "Win");
  EXPECT_TRUE(menus[1].items[2].toggle);
  EXPECT_TRUE(menus[1].items[2].checked);

  const TermRows rows = t.be.render_window("w", 20, 4);
  ASSERT_EQ(rows.size(), 4u);
  EXPECT_EQ(row_text(rows, 0).substr(0, 5), "[ ] A");
  EXPECT_EQ(row_text(rows, 1).substr(0, 5), "[ ] B");
}

// §5.22 the tray: a hosted backend draws none of it, and gives the host its icons, their tooltips
// and their menus' items, which the host activates.
TEST(AriadneFtxuiHosted, TheTrayIsAModelTheHostActivates) {
  REQUIRE_FTXUI();
  Widget jobs = tray_icon("J", "2", "", {menu_action("Show jobs", "jobs")});
  jobs.tooltip = "Jobs";
  Term t(group({menubar({menu("File", {}), tray_icon("M", "", "mail"), jobs})}), hosted_opts());
  t.draw(); // hosted menus (and so the tray) join the walk from the second frame
  int mail = 0, shown = 0;
  t.rt.on("mail", [&] { ++mail; });
  t.rt.on("jobs", [&] { ++shown; });
  const auto tray = t.be.hosted_tray();
  ASSERT_EQ(tray.size(), 2u);
  EXPECT_EQ(tray[0].glyph, "M");
  EXPECT_FALSE(tray[0].menu);
  EXPECT_EQ(tray[1].glyph, "J");
  EXPECT_EQ(tray[1].badge, "2");
  EXPECT_EQ(tray[1].tooltip, "Jobs");
  ASSERT_TRUE(tray[1].menu);
  ASSERT_EQ(tray[1].items.size(), 1u);
  EXPECT_EQ(tray[1].items[0].label, "Show jobs");
  ASSERT_EQ(t.be.hosted_menus().size(), 1u) << "the tray menu is not one of the bar's menus";
  t.be.activate_menu_item(t.rt, tray[0].id);
  t.be.activate_menu_item(t.rt, tray[1].items[0].id);
  t.rt.drain();
  EXPECT_EQ(mail, 1);
  EXPECT_EQ(shown, 1);
}

// §5.23 hosted, a folded bar is one menu whose items hold each menu as a submenu: its title, then
// its items one deeper, for the host to nest.
TEST(AriadneFtxuiHosted, AFoldedBarIsOneMenuOfSubmenus) {
  REQUIRE_FTXUI();
  Widget bar = menubar(
      {menu("File", {menu_action("Quit", "quit")}), menu("Edit", {menu_action("Undo", "undo")})});
  bar.collapse = "always";
  Term t(group({bar}), hosted_opts());
  t.draw();
  const auto menus = t.be.hosted_menus();
  ASSERT_EQ(menus.size(), 1u);
  EXPECT_EQ(menus[0].label, "\xE2\x89\xA1");
  ASSERT_EQ(menus[0].items.size(), 4u);
  EXPECT_TRUE(menus[0].items[0].submenu);
  EXPECT_EQ(menus[0].items[0].label, "File");
  EXPECT_EQ(menus[0].items[0].depth, 0);
  EXPECT_EQ(menus[0].items[1].label, "Quit");
  EXPECT_EQ(menus[0].items[1].depth, 1);
  EXPECT_TRUE(menus[0].items[2].submenu);
  EXPECT_EQ(menus[0].items[3].label, "Undo");
  EXPECT_EQ(menus[0].items[3].depth, 1);
  int undo = 0;
  t.rt.on("undo", [&] { ++undo; });
  t.be.activate_menu_item(t.rt, menus[0].items[3].id);
  t.rt.drain();
  EXPECT_EQ(undo, 1);
}

TEST(AriadneFtxuiHosted, AMenuToggleDoesNotSeedAWindowClosed) {
  REQUIRE_FTXUI();
  // A "Status window" toggle bound to the window's own open key, as terminal_tour.ari has: the
  // window must still start open.
  Widget w = window("Status", {text("body")});
  w.id = "status";
  w.closable = true;
  Term t(group({menubar({menu("File", {menu_toggle("Status window", "tree.status.open")})}), w}),
         hosted_opts());
  t.draw();
  t.draw();
  EXPECT_EQ(val(t.app, "tree.status.open"), "1");
  ASSERT_EQ(t.be.hosted_windows().size(), 1u);
  ASSERT_EQ(t.be.hosted_menus().size(), 1u);
  EXPECT_TRUE(t.be.hosted_menus()[0].items[0].checked);
}

TEST(AriadneFtxuiHosted, InputGoesToTheWindowItIsFedFor) {
  REQUIRE_FTXUI();
  Widget a = window("A", {checkbox("One", "one")});
  Widget b = window("B", {checkbox("Two", "two")});
  Term t(group({a, b}), hosted_opts());
  t.be.render_window("A", 20, 3);
  t.be.render_window("B", 20, 3);
  EXPECT_TRUE(t.be.feed_window(t.rt, "B", TermEvent::key_event("Tab")));
  EXPECT_TRUE(t.be.feed_window(t.rt, "B", TermEvent::text_event(" ")));
  EXPECT_EQ(val(t.app, "two"), "1") << "Tab stayed inside window B";
  EXPECT_EQ(val(t.app, "one"), "0");
  // A click in window A's own cells.
  t.draw();
  t.be.render_window("A", 20, 3);
  t.be.feed_window(t.rt, "A", TermEvent::mouse_event(TermEvent::Mouse::Press, 1, 0));
  t.be.feed_window(t.rt, "A", TermEvent::mouse_event(TermEvent::Mouse::Release, 1, 0));
  EXPECT_EQ(val(t.app, "one"), "1");
}

// SH20 F0 hosted: the main view given the focus leaves no field focused: keys fed for the window
// the host still has current type into no field of it.
TEST(AriadneFtxuiHosted, TheMainViewsFocusLeavesNoFieldFocused) {
  REQUIRE_FTXUI();
  Term t(group({window("A", {input_text("User", "user")})}), hosted_opts());
  t.be.render_window("A", 30, 4);
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Tab"));
  for (const char c : std::string("ab"))
    t.be.feed_window(t.rt, "A", TermEvent::text_event(std::string(1, c)));
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Return"));
  t.draw();
  ASSERT_EQ(val(t.app, "user"), "ab");
  t.be.focus_main_view(); // as the Runtime does
  t.draw();
  t.be.render_window("A", 30, 4);
  t.be.feed_window(t.rt, "A", TermEvent::text_event("c"));
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Return"));
  t.draw();
  EXPECT_EQ(val(t.app, "user"), "ab") << "no field has the keys";
}

// SH20 F3 hosted (tvision): a press on a field of the main view's own (on the host's desktop) gives
// the main view the focus, and the field keeps the keyboard: the main view's taking the focus
// blurs only a window's field.
TEST(AriadneFtxuiHosted, APressOnTheMainViewsFieldKeepsItFocused) {
  REQUIRE_FTXUI();
  Term t(group({input_text("Note", "note"), window("A", {input_text("User", "user")})}),
         hosted_opts());
  ASSERT_TRUE(t.be.hosted_root());
  t.be.render_window("A", 30, 4);
  t.be.set_window_focus("A", ""); // the user is in A
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Tab"));
  for (const char c : std::string("ab"))
    t.be.feed_window(t.rt, "A", TermEvent::text_event(std::string(1, c)));
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Return"));
  t.draw();
  ASSERT_EQ(val(t.app, "user"), "ab");
  ASSERT_FALSE(t.rt.focus_on_main());
  // As tvision feeds a press on its desktop's view: App::getEvent says so, tell_focus reports no
  // window, and the press reaches the field.
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "Note: [", x, y)) << t.screen;
  t.be.main_view_pressed();
  t.be.set_window_focus("", "");
  const int fx = x + 7; // in the field, past its label
  t.be.feed_window(t.rt, "", TermEvent::mouse_event(TermEvent::Mouse::Press, fx, y));
  t.be.feed_window(t.rt, "", TermEvent::mouse_event(TermEvent::Mouse::Release, fx, y));
  t.draw();
  t.draw();
  EXPECT_TRUE(t.rt.focus_on_main());
  t.be.feed_window(t.rt, "", TermEvent::text_event("x"));
  t.be.feed_window(t.rt, "", TermEvent::key_event("Return"));
  t.draw();
  EXPECT_EQ(val(t.app, "note"), "x") << "the field clicked has the keys\n" << t.screen;
  EXPECT_EQ(val(t.app, "user"), "ab");
}

// §5.10 on the tvision desktop: Enter in a window's field presses that window's default button.
TEST(AriadneFtxuiHosted, EnterInAFieldPressesItsWindowsDefault) {
  REQUIRE_FTXUI();
  Widget ok = button("Sign in", "(state-set \"signed\" (state-get \"user\"))");
  ok.default_button = true;
  Widget other = button("Other", "(state-set \"other\" 1)");
  other.default_button = true;
  Term t(group({window("A", {input_text("User", "user"), ok}), window("B", {other})}),
         hosted_opts());
  t.be.render_window("A", 30, 4);
  t.be.render_window("B", 30, 4);
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Tab"));
  for (const char c : std::string("joe"))
    t.be.feed_window(t.rt, "A", TermEvent::text_event(std::string(1, c)));
  t.be.feed_window(t.rt, "A", TermEvent::key_event("Return"));
  t.rt.drain();
  EXPECT_EQ(val(t.app, "signed"), "joe");
  EXPECT_EQ(val(t.app, "other"), "") << "another window's default";
}

// §5.8 on the tvision desktop too, the wheel scrolls a window body taller than the window.
TEST(AriadneFtxuiHosted, TheWheelScrollsAWindowBody) {
  REQUIRE_FTXUI();
  std::vector<Widget> rows;
  for (int i = 0; i < 12; ++i)
    rows.push_back(text(std::string("r") + (i < 10 ? "0" : "") + std::to_string(i)));
  Term t(group({window("Feed", rows)}), hosted_opts());
  const auto first_row = [&] {
    const TermRows r = t.be.render_window("Feed", 20, 4);
    std::string s;
    for (const TermCell &c : r.at(0))
      s += c.ch;
    return s;
  };
  ASSERT_EQ(first_row().substr(0, 3), "r00");
  EXPECT_TRUE(
      t.be.feed_window(t.rt, "Feed", TermEvent::mouse_event(TermEvent::Mouse::WheelDown, 1, 1, 0)));
  t.draw();
  EXPECT_EQ(first_row().substr(0, 3), "r03");
  t.be.feed_window(t.rt, "Feed", TermEvent::mouse_event(TermEvent::Mouse::WheelDown, 1, 1, 0));
  t.be.feed_window(t.rt, "Feed", TermEvent::mouse_event(TermEvent::Mouse::WheelDown, 1, 1, 0));
  t.draw();
  EXPECT_EQ(first_row().substr(0, 3), "r08") << "stopped with the last row at the bottom";
}

// A host's scroll bars (tvision's, on the window frame) read the body's scroll from the last
// layout and move it, on both axes; Tab puts the body back to following the focus.
TEST(AriadneFtxuiHosted, AHostScrollBarReadsAndMovesTheBody) {
  REQUIRE_FTXUI();
  std::vector<Widget> rows;
  for (int i = 0; i < 12; ++i)
    rows.push_back(text(std::string("r") + (i < 10 ? "0" : "") + std::to_string(i) + "-abcdefgh"));
  rows.push_back(checkbox("Last", "last"));
  Term t(group({window("Feed", rows)}), hosted_opts());
  const auto row = [&](int y) {
    const TermRows r = t.be.render_window("Feed", 8, 4);
    std::string s;
    for (const TermCell &c : r.at(static_cast<std::size_t>(y)))
      s += c.ch;
    return s;
  };
  ASSERT_EQ(row(0), "r00-abcd");
  FtxuiBackend::HostedScroll s = t.be.window_scroll("Feed");
  EXPECT_EQ(s.content_h, 13);
  EXPECT_EQ(s.view_h, 4);
  EXPECT_EQ(s.content_w, 12) << "r00-abcdefgh";
  EXPECT_EQ(s.view_w, 8);
  EXPECT_EQ(s.top, 0);
  EXPECT_EQ(s.left, 0);

  t.be.scroll_window_to("Feed", 0, 5); // the vertical bar dragged
  EXPECT_EQ(row(0), "r05-abcd");
  EXPECT_EQ(t.be.window_scroll("Feed").top, 5);
  t.be.scroll_window_to("Feed", 4, 5); // and the horizontal one
  EXPECT_EQ(row(0), "abcdefgh");
  s = t.be.window_scroll("Feed");
  EXPECT_EQ(s.left, 4);
  EXPECT_EQ(s.top, 5);
  t.be.scroll_window_to("Feed", 99, 99); // past the end: held at the last row and column
  EXPECT_EQ(row(3).substr(0, 4), "Last");
  s = t.be.window_scroll("Feed");
  EXPECT_EQ(s.top, 13 - 4);
  EXPECT_EQ(s.left, 12 - 8);

  // The wheel after a bar moved goes on from there; the sideways place stays.
  t.be.scroll_window_to("Feed", 4, 0);
  row(0);
  t.be.feed_window(t.rt, "Feed", TermEvent::mouse_event(TermEvent::Mouse::WheelDown, 1, 1, 0));
  t.draw();
  EXPECT_EQ(row(0), "abcdefgh");
  s = t.be.window_scroll("Feed");
  EXPECT_EQ(s.top, 3);
  EXPECT_EQ(s.left, 4);

  // Tab focuses Last, the last row: the body follows the focus again, from the left edge.
  t.be.feed_window(t.rt, "Feed", TermEvent::key_event("Tab"));
  t.draw();
  EXPECT_EQ(row(3).substr(0, 8), "[ ] Last");
  s = t.be.window_scroll("Feed");
  EXPECT_EQ(s.top, 13 - 4);
  EXPECT_EQ(s.left, 0);
}

TEST(AriadneFtxuiHosted, MenuItemsActivateThroughTheModel) {
  REQUIRE_FTXUI();
  Term t(
      group({menubar({menu("File", {menu_toggle("Wire", "wire"), menu_action("Quit", "quit")})})}),
      hosted_opts());
  int quit = 0;
  t.rt.on("quit", [&] { ++quit; });
  t.draw();
  auto menus = t.be.hosted_menus();
  ASSERT_EQ(menus.size(), 1u);
  ASSERT_EQ(menus[0].items.size(), 2u);
  t.be.activate_menu_item(t.rt, menus[0].items[0].id);
  EXPECT_EQ(val(t.app, "wire"), "1");
  t.draw();
  menus = t.be.hosted_menus();
  EXPECT_TRUE(menus[0].items[0].checked) << "the model follows the state";
  t.be.activate_menu_item(t.rt, menus[0].items[1].id);
  t.rt.drain();
  EXPECT_EQ(quit, 1);
}

TEST(AriadneFtxuiHosted, TheHostClosesAndPlacesWindows) {
  REQUIRE_FTXUI();
  Widget w = window("Win", {text("body")});
  w.id = "w";
  w.closable = true;
  Term t(group({w}), hosted_opts());
  t.be.set_window_geometry("w", 10, 3, 30, 8, /*user_sized=*/true);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.w.geometry"), "80,48,240,128") << "host bounds persist in px";
  t.be.close_window(t.rt, "w");
  EXPECT_EQ(val(t.app, "tree.w.open"), "0");
  t.draw();
  EXPECT_TRUE(t.be.hosted_windows().empty());
}

// §5.9 `resizable:` reaches the host, whose frame resizes its windows (tvision: the corner and
// Ctrl-F5's grow): true unless the document says false.
TEST(AriadneFtxuiHosted, TheHostKnowsWhichWindowsResize) {
  REQUIRE_FTXUI();
  Widget free = window("Free", {text("body")});
  free.id = "free";
  Widget fixed = window("Fixed", {text("body")});
  fixed.id = "fixed";
  fixed.resizable = false;
  Term t(group({free, fixed}), hosted_opts());
  std::map<std::string, bool> resizable;
  for (const auto &hw : t.be.hosted_windows())
    resizable[hw.id] = hw.resizable;
  ASSERT_EQ(resizable.size(), 2u);
  EXPECT_TRUE(resizable["free"]);
  EXPECT_FALSE(resizable["fixed"]);
}

// §5.9: a window the core brings to the front (picked in the Windows menu, or tree.<id>.raise)
// is reported raised to the host for the walk that raised it, and only that one.
TEST(AriadneFtxuiHosted, TheHostRaisesAWindowOnce) {
  REQUIRE_FTXUI();
  Widget a = window("Alpha", {text("a")});
  a.id = "alpha";
  Widget b = window("Beta", {text("b")});
  b.id = "beta";
  Term t(group({a, b}), hosted_opts());
  const auto raised = [&] {
    std::string out;
    for (const auto &hw : t.be.hosted_windows())
      if (hw.raise)
        out += hw.id + " ";
    return out;
  };
  EXPECT_EQ(raised(), "");
  cvc::state::instance(t.app)("tree.alpha.raise").value(std::string("1"));
  t.draw();
  EXPECT_EQ(raised(), "alpha ");
  t.draw();
  EXPECT_EQ(raised(), "") << "once";
}

// The host reports every window's bounds on each walk. The size it gave a window to fit its
// content is not the window's: one that closes, gains a row and opens again must be reported as
// fitting (0) with its new content size, not at its old size. Only a size the user gave it holds.
namespace {
void set(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}
} // namespace

TEST(AriadneFtxuiHosted, AReopenedWindowFitsWhatItShowsThen) {
  REQUIRE_FTXUI();
  Widget msg = text(""); // the controller's message, a row only while there is one
  msg.literal_text = false;
  msg.bind = "ui.msg";
  msg.visible_when = "(!= (state-get \"ui.msg\") \"\")";
  Widget fits = window("Notes", {text("Welcome."), msg});
  fits.id = "notes";
  fits.visible_when = "(= (state-get \"ui.screen\") \"in\")";
  Widget wide = window("Sign in", {text("Username: grace"), msg}); // width authored, height fits
  wide.id = "signin";
  wide.size.w = Extent{Unit::Px, 240};
  wide.visible_when = fits.visible_when;
  Term t(group({fits, wide}), hosted_opts());
  set(t.app, "ui.screen", "in");
  set(t.app, "ui.msg", "");
  t.draw();
  auto find = [&](const std::string &id) {
    for (const auto &hw : t.be.hosted_windows())
      if (hw.id == id)
        return hw;
    ADD_FAILURE() << "no hosted window " << id;
    return FtxuiBackend::HostedWindow{};
  };
  const auto notes = find("notes"), signin = find("signin");
  EXPECT_EQ(notes.w, 0);
  EXPECT_EQ(notes.h, 0);
  EXPECT_EQ(signin.w, 30) << "240 px is 30 cells";
  EXPECT_EQ(signin.h, 0);
  EXPECT_EQ(notes.content_h, 1);
  // The host fitted them and reports that back, as tvision's does on every walk.
  t.be.set_window_geometry("notes", 2, 14, notes.content_w + 2, notes.content_h + 2, false);
  t.be.set_window_geometry("signin", 2, 2, 30, signin.content_h + 2, false);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.notes.geometry"), "16,224,0,0") << "the place persists, not the fit";

  // Sign out: both close, and a row appears while they are closed.
  set(t.app, "ui.screen", "out");
  set(t.app, "ui.msg", "Signed out, see you soon.");
  t.draw();
  EXPECT_TRUE(t.be.hosted_windows().empty());
  set(t.app, "ui.screen", "in");
  t.draw();
  const auto notes2 = find("notes"), signin2 = find("signin");
  EXPECT_FALSE(notes2.user_sized);
  EXPECT_EQ(notes2.w, 0) << "it fits again, as on its first opening";
  EXPECT_EQ(notes2.h, 0);
  EXPECT_EQ(notes2.content_h, 2) << "the row that appeared while it was closed";
  EXPECT_GT(notes2.content_w, notes.content_w);
  EXPECT_EQ(notes2.x, 2) << "it opens where it was";
  EXPECT_EQ(notes2.y, 14);
  EXPECT_EQ(signin2.w, 30) << "the authored width";
  EXPECT_EQ(signin2.h, 0) << "the height still fits";
  EXPECT_EQ(signin2.content_h, 2);
}

TEST(AriadneFtxuiHosted, AWindowTheUserResizedKeepsItsSizeWhenItOpensAgain) {
  REQUIRE_FTXUI();
  Widget msg = text("");
  msg.literal_text = false;
  msg.bind = "ui.msg";
  msg.visible_when = "(!= (state-get \"ui.msg\") \"\")";
  Widget w = window("Notes", {text("Welcome."), msg});
  w.id = "notes";
  w.visible_when = "(= (state-get \"ui.screen\") \"in\")";
  Term t(group({w}), hosted_opts());
  set(t.app, "ui.screen", "in");
  set(t.app, "ui.msg", "");
  t.draw();
  t.be.set_window_geometry("notes", 4, 5, 40, 9, /*user_sized=*/true); // the user's corner drag
  t.draw();
  EXPECT_EQ(val(t.app, "tree.notes.geometry"), "32,80,320,144") << "the user's size persists";
  set(t.app, "ui.screen", "out");
  set(t.app, "ui.msg", "Signed out.");
  t.draw();
  set(t.app, "ui.screen", "in");
  t.draw();
  ASSERT_EQ(t.be.hosted_windows().size(), 1u);
  const auto hw = t.be.hosted_windows()[0];
  EXPECT_TRUE(hw.user_sized);
  EXPECT_EQ(hw.w, 40);
  EXPECT_EQ(hw.h, 9);
  EXPECT_EQ(hw.x, 4);
  EXPECT_EQ(hw.y, 5);
}

TEST(AriadneFtxuiHosted, ComboListOpensInsideItsWindow) {
  REQUIRE_FTXUI();
  Widget w = window("Win", {combo("Mode", "mode", {"alpha", "beta"})});
  Term t(group({w}), hosted_opts());
  t.be.render_window("Win", 24, 6);
  t.be.feed_window(t.rt, "Win", TermEvent::key_event("Tab"));
  t.be.feed_window(t.rt, "Win", TermEvent::key_event("Return"));
  t.draw();
  const TermRows rows = t.be.render_window("Win", 24, 6);
  EXPECT_TRUE(rows_show(rows, " beta ")) << row_text(rows, 1) << "\n" << row_text(rows, 2);
  t.be.feed_window(t.rt, "Win", TermEvent::key_event("Down"));
  t.be.feed_window(t.rt, "Win", TermEvent::key_event("Return"));
  EXPECT_EQ(val(t.app, "mode"), "beta");
}

// The tvision backend is an FtxuiBackend in hosted mode: it draws no frames of its own, it
// reports native windows / menus when it was built with tvision, and its window bodies come from
// the shared layout. (Its desktop needs a real terminal; tmux covers that by hand.)
TEST(AriadneTvision, IsTheHostedFtxuiBackend) {
  cvc::app app;
  TvisionBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  EXPECT_EQ(be.capabilities().windows, TvisionBackend::available());
  // Without FTXUI (a libcvc built without the ftxui dep) the backend is an inert stub whose
  // capabilities are all false, so the rest only holds where FTXUI is built in.
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  EXPECT_TRUE(be.capabilities().owns_loop);
  Widget w = window("Win", {checkbox("A", "a")});
  rt.set_root(group({w}));
  const std::string s = be.render_to_string(rt, 40, 10);
  EXPECT_EQ(s.find("Win"), std::string::npos) << "hosted: tvision draws the frame\n" << s;
  ASSERT_EQ(be.hosted_windows().size(), 1u);
  const TermRows rows = be.render_window("Win", 20, 3);
  EXPECT_EQ(row_text(rows, 0).substr(0, 5), "[ ] A");
}

// docs/roadmap/ARIADNE_THEMES.md 5.5: tvision's application palette under `terminal: theme`, its
// 135 entries (cpAppColor's layout) from the roles, in tvision's groups' order.
TEST(AriadneTvision, TheApplicationPaletteFromTheRoles) {
  using R = UiRole;
  const TvisionBackend::PaletteRoles p = TvisionBackend::app_palette_roles();
  const auto at = [&p](int i) { return p[static_cast<std::size_t>(i - 1)]; };
  const auto pair = [](R fg, R bg) { return std::make_pair(fg, bg); };
  EXPECT_EQ(at(1), pair(R::text, R::background));  // the desktop
  EXPECT_EQ(at(2), pair(R::text, R::raised));      // a menu item, the status line
  EXPECT_EQ(at(3), pair(R::muted, R::raised));     // disabled
  EXPECT_EQ(at(5), pair(R::on_accent, R::accent)); // the selected item
  for (const int w : {8, 16, 24, 128}) {           // the window kinds and the help window
    EXPECT_EQ(at(w), pair(R::muted, R::title)) << w;
    EXPECT_EQ(at(w + 1), pair(R::text, R::title_active)) << w;
    EXPECT_EQ(at(w + 5), pair(R::text, R::surface)) << w; // a window's text
  }
  for (const int d : {32, 64, 96}) {                          // the dialog kinds
    EXPECT_EQ(at(d + 5), pair(R::text, R::surface)) << d;     // static text
    EXPECT_EQ(at(d + 9), pair(R::on_accent, R::accent)) << d; // a button
    EXPECT_EQ(at(d + 11), pair(R::on_accent, R::focus)) << d; // the focused button
    EXPECT_EQ(at(d + 18), pair(R::text, R::control)) << d;    // an input line
    EXPECT_EQ(at(d + 26), pair(R::on_accent, R::focus)) << d; // the focused list item
    EXPECT_EQ(at(d + 27), pair(R::text, R::selection)) << d;  // a selected one
  }
  EXPECT_EQ(at(134), pair(R::link, R::surface)); // a help keyword
  for (std::size_t i = 0; i < p.size(); ++i)     // every entry set: no colour on itself
    EXPECT_NE(p[i].first, p[i].second) << "entry " << i + 1;
}

namespace {

// §5.26 the escape sequences right before `needle` in an ANSI screen: the colours its first cell
// is drawn in ("" when it is not there, or nothing set them).
std::string sgr_before(const std::string &ansi, const std::string &needle) {
  std::size_t p = ansi.find(needle);
  if (p == std::string::npos)
    return std::string();
  std::string out;
  while (p > 0 && ansi[p - 1] == 'm') {
    const std::size_t q = ansi.rfind("\x1b[", p - 1);
    if (q == std::string::npos)
      break;
    out = ansi.substr(q, p - q) + out;
    p = q;
  }
  return out;
}

// The cell where `needle` starts in a hosted window's rows; null when it is not there.
const TermCell *cell_at(const TermRows &rows, const std::string &needle) {
  for (std::size_t y = 0; y < rows.size(); ++y) {
    const std::string line = row_text(rows, y);
    const std::size_t at = line.find(needle);
    if (at == std::string::npos)
      continue;
    std::size_t col = 0;
    for (std::size_t i = 0; i < at; ++i)
      if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80)
        ++col;
    return col < rows[y].size() ? &rows[y][col] : nullptr;
  }
  return nullptr;
}

// A document that colours a text past a threshold, a button from a key, a radio per option and two
// grid cells' backgrounds, one dark and one light.
Widget colored_widgets() {
  Widget temp = text_bound("Temp", "temp");
  temp.color_src = "(if (> (float (state-get \"temp\")) 80) \"1,0,0\" \"\")";
  Widget go = button("Go", "go");
  go.color_src = "go.color";
  Widget follow = radio("Follow", "follow", {"red", "plain", "blue"}, "", /*row*/ true);
  follow.color_src = "follow.colors";
  Widget dark = group({text("dark")});
  dark.background.color.set = true;
  dark.background.color.rgb[0] = dark.background.color.rgb[1] = 0.0f;
  dark.background.color.rgb[2] = 1.0f;
  Widget light = group({text("light")});
  light.background.color_src = "light.fill";
  Widget own = group({with_text_color(text("own"), 1.0f, 0.0f, 0.0f)}); // keeps its red
  own.background.color = dark.background.color;
  Widget cells = group({dark, light, own});
  cells.layout.kind = LayoutKind::Grid;
  cells.layout.col_widths = {Track{Unit::Px, 96.0f}, Track{Unit::Px, 96.0f},
                             Track{Unit::Px, 96.0f}};
  return group({temp, go, follow, cells});
}

void seed_colors(cvc::app &app) {
  cvc::state &st = cvc::state::instance(app);
  st("temp").value("50");
  st("go.color").value("0,1,0");
  st("follow.colors").value("#ff0000;;#0000ff");
  st("light.fill").value("1,1,0");
}

} // namespace

// §5.26 the terminal snapshot: each colour as the cells' colour, at full colour as written and at
// 256 or 16 colours as the nearest the terminal has; a cell's fill as its background, its text
// white on the dark one and black on the light one. Under the threshold the text has no colour.
TEST(AriadneFtxui, ComputedColorsReachTheCells) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
  Term t(group({}), o);
  seed_colors(t.app);
  t.rt.set_root(colored_widgets());
  t.width = 40;
  t.height = 10;
  t.draw();
  EXPECT_TRUE(t.shows("Temp: 50")) << t.screen;
  EXPECT_TRUE(t.shows("[ Go ]")) << t.screen;
  std::string ansi = t.be.render_to_string(t.rt, 40, 10, /*ansi=*/true);
  EXPECT_EQ(sgr_before(ansi, "Temp: 50").find("38;2;"), std::string::npos)
      << "under the threshold: the terminal's own colour";
  cvc::state::instance(t.app)("temp").value("95");
  ansi = t.be.render_to_string(t.rt, 40, 10, /*ansi=*/true);
  EXPECT_NE(sgr_before(ansi, "Temp: 95").find("38;2;255;0;0"), std::string::npos)
      << sgr_before(ansi, "Temp: 95");
  EXPECT_NE(sgr_before(ansi, "[ Go ]").find("38;2;0;255;0"), std::string::npos);
  EXPECT_NE(sgr_before(ansi, "(*) red").find("38;2;255;0;0"), std::string::npos);
  EXPECT_EQ(sgr_before(ansi, "( ) plain").find("38;2;"), std::string::npos);
  EXPECT_NE(sgr_before(ansi, "( ) blue").find("38;2;0;0;255"), std::string::npos);
  const std::string dark = sgr_before(ansi, "dark"), light = sgr_before(ansi, "light");
  EXPECT_NE(dark.find("48;2;0;0;255"), std::string::npos) << dark;
  EXPECT_NE(light.find("48;2;255;255;0"), std::string::npos) << light;
  EXPECT_NE(dark.find("97"), std::string::npos) << "white text on the dark fill: " << dark;
  EXPECT_NE(light.find("30"), std::string::npos) << "black text on the light fill: " << light;
  const std::string own = sgr_before(ansi, "own");
  EXPECT_NE(own.find("48;2;0;0;255"), std::string::npos) << own;
  EXPECT_NE(own.find("38;2;255;0;0"), std::string::npos) << "a text's own colour wins: " << own;

  // 256 colours: the nearest of xterm's palette (pure red is its 196, pure green its 46).
  FtxuiBackend::Options o256;
  o256.palette = FtxuiBackend::Options::Palette::Colors256;
  Term t256(group({}), o256);
  seed_colors(t256.app);
  cvc::state::instance(t256.app)("temp").value("95");
  t256.rt.set_root(colored_widgets());
  ansi = t256.be.render_to_string(t256.rt, 40, 10, /*ansi=*/true);
  EXPECT_NE(sgr_before(ansi, "Temp: 95").find("38;5;196"), std::string::npos)
      << sgr_before(ansi, "Temp: 95");
  EXPECT_NE(sgr_before(ansi, "[ Go ]").find("38;5;46"), std::string::npos)
      << sgr_before(ansi, "[ Go ]");
  // 16 colours: the nearest of the terminal's sixteen (bright red, 91).
  FtxuiBackend::Options o16;
  o16.palette = FtxuiBackend::Options::Palette::Colors16;
  Term t16(group({}), o16);
  seed_colors(t16.app);
  cvc::state::instance(t16.app)("temp").value("95");
  t16.rt.set_root(colored_widgets());
  ansi = t16.be.render_to_string(t16.rt, 40, 10, /*ansi=*/true);
  const std::string red16 = sgr_before(ansi, "Temp: 95");
  EXPECT_EQ(red16.find("38;"), std::string::npos) << red16;
  EXPECT_NE(red16.find("91"), std::string::npos) << red16;
}

// §5.26 tvision's window bodies: the cells carry each colour at full colour (tvision draws it as
// the nearest the terminal has).
TEST(AriadneTvision, ComputedColorsReachTheWindowCells) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  cvc::app app;
  TvisionBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  seed_colors(app);
  cvc::state::instance(app)("temp").value("95");
  rt.set_root(group({window("Win", {colored_widgets()})}));
  be.render_to_string(rt, 60, 16);
  const TermRows rows = be.render_window("Win", 40, 10);
  const TermCell *temp = cell_at(rows, "Temp: 95");
  ASSERT_NE(temp, nullptr) << row_text(rows, 0);
  EXPECT_EQ(temp->fg, "38;2;255;0;0");
  const TermCell *go = cell_at(rows, "Go");
  ASSERT_NE(go, nullptr);
  EXPECT_EQ(go->fg, "38;2;0;255;0");
  const TermCell *dark = cell_at(rows, "dark");
  ASSERT_NE(dark, nullptr);
  EXPECT_EQ(dark->bg, "48;2;0;0;255");
  const TermCell *light = cell_at(rows, "light");
  ASSERT_NE(light, nullptr);
  EXPECT_EQ(light->bg, "48;2;255;255;0");
}

TEST(AriadneFtxui, ColorEditsAChannel) {
  REQUIRE_FTXUI();
  Term t(group({color_widget("Tint", "tint", "0.5,0.5,0.5")}));
  EXPECT_TRUE(t.shows("R 0.50 G 0.50 B 0.50")) << t.screen;
  t.key("Tab");
  t.type(" "); // pick G
  t.key("Right");
  const std::string v = val(t.app, "tint");
  EXPECT_EQ(v.substr(0, v.find(',')), "0.5") << v;
  EXPECT_NE(v, "0.5,0.5,0.5");
}

TEST(AriadneFtxui, ImageDrawsHalfBlocks) {
  REQUIRE_FTXUI();
  // 2x2: a red top row over a blue bottom row -> at 16px (2 columns) one row of two upper halves.
  const unsigned char px[] = {255, 0, 0, 255, 0, 0, 0, 0, 255, 0, 0, 255};
  cvc::image img(2, 2, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px);
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({image_widget("pic", "map", 16.0)}), o);
  EXPECT_TRUE(t.shows("pic: map")) << "unpublished: the core shows the name\n" << t.screen;
  t.be.set_image("map", img);
  t.draw();
  EXPECT_TRUE(t.shows("\xe2\x96\x80\xe2\x96\x80")) << t.screen; // "▀▀"
  EXPECT_FALSE(t.shows("pic: map")) << t.screen;
}

TEST(AriadneFtxui, ImageRampOnAMonochromeTerminal) {
  REQUIRE_FTXUI();
  const unsigned char px[] = {255, 255, 255, 0, 0, 0};
  cvc::image img(2, 1, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px);
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Mono;
  Term t(group({text("["), image_widget("pic", "map", 16.0), text("]")}), o);
  t.be.set_image("map", img);
  t.draw();
  EXPECT_TRUE(t.shows("@")) << "white maps to the dense end of the ramp\n" << t.screen;
}

// §5.13 fullscreen: true on an image: Tab reaches the picture, Enter (or a click) shows it alone,
// filling the terminal, and Esc (or a click on it) comes back.
TEST(AriadneFtxui, AFullscreenPictureFillsTheTerminalUntilEsc) {
  REQUIRE_FTXUI();
  const std::vector<unsigned char> white(4 * 4 * 3, 255);
  cvc::image img(4, 4, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, white.data());
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Mono;
  Widget pic = image_widget("pic", "photo", 32.0);
  pic.fullscreen_control = true;
  Term t(group({pic, text("elsewhere")}), o);
  t.be.set_image("photo", img);
  t.draw();
  EXPECT_TRUE(t.be.capabilities().fullscreen_view);
  EXPECT_FALSE(t.be.capabilities().fullscreen) << "a terminal is not a window";
  const std::string row(40, '@');
  ASSERT_TRUE(t.shows("elsewhere")) << t.screen;
  ASSERT_FALSE(t.shows(row)) << t.screen;

  t.key("Tab");
  t.key("Return");
  t.draw();
  EXPECT_TRUE(t.shows(row)) << "the picture fills the terminal\n" << t.screen;
  EXPECT_FALSE(t.shows("elsewhere")) << "alone\n" << t.screen;
  t.key("Escape");
  t.draw();
  EXPECT_TRUE(t.shows("elsewhere")) << t.screen;
  EXPECT_FALSE(t.shows(row)) << t.screen;

  ASSERT_TRUE(t.click("@@"));
  EXPECT_TRUE(t.shows(row)) << "a click opens it too\n" << t.screen;
  ASSERT_TRUE(t.click(row));
  EXPECT_TRUE(t.shows("elsewhere")) << "and a click on it comes back\n" << t.screen;
}

// §5.11 badge: on a picture, in a terminal: bold on the line under it, centred to the picture's
// width, the picture still the item (its click); an empty one adds no line.
TEST(AriadneFtxui, APicturesBadgeIsTheLineUnderIt) {
  REQUIRE_FTXUI();
  const std::vector<unsigned char> white(4 * 4 * 3, 255);
  cvc::image img(4, 4, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, white.data());
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Mono;
  Widget tile = image_widget("tile", "photo", 96.0);
  tile.repeat = "(state-get \"n\")";
  tile.badge = "(if (= \"{i}\" \"1\") (state-get \"more\") \"\")";
  tile.on_click = "(state-set \"opened\" \"{i}\")";
  Term t(group({tile, text("after")}), o);
  cvc::state::instance(t.app)("n").value(std::string("2"));
  cvc::state::instance(t.app)("more").value(std::string("+3"));
  t.be.set_image("photo", img);
  t.draw();
  EXPECT_TRUE(t.be.capabilities().badge);
  EXPECT_TRUE(t.rt.has("image.badge"));

  std::vector<std::string> rows;
  for (std::size_t at = 0; at < t.screen.size();) {
    const std::size_t nl = std::min(t.screen.find('\n', at), t.screen.size());
    rows.push_back(t.screen.substr(at, nl - at));
    at = nl + 1;
  }
  int label = -1, after = -1, last_pic = -1;
  for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
    if (rows[r].find("+3") != std::string::npos)
      label = r;
    if (rows[r].find("after") != std::string::npos && after < 0)
      after = r;
    if (rows[r].find("@@") != std::string::npos)
      last_pic = r;
  }
  ASSERT_GE(label, 0) << t.screen;
  ASSERT_GE(last_pic, 0) << t.screen;
  EXPECT_EQ(label, last_pic + 1) << "the line under the second tile\n" << t.screen;
  EXPECT_EQ(after, label + 1) << t.screen;
  const std::size_t x0 = rows[last_pic].find('@');
  const std::size_t cols = rows[last_pic].find_last_of('@') - x0 + 1;
  const std::size_t lx = rows[label].find("+3");
  EXPECT_LE(std::max(lx - x0, (x0 + cols) - (lx + 2)) - std::min(lx - x0, (x0 + cols) - (lx + 2)),
            1u)
      << "centred under the " << cols << " columns of the picture\n"
      << t.screen;

  t.mouse(TermEvent::Mouse::Press, static_cast<int>(x0), last_pic); // the second tile
  t.mouse(TermEvent::Mouse::Release, static_cast<int>(x0), last_pic);
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "opened"), "1") << "the picture keeps its click";

  cvc::state::instance(t.app)("more").value(std::string());
  t.draw();
  EXPECT_FALSE(t.shows("+3")) << t.screen;

  // In a clickable card, a click on the label is the card's.
  Widget pic = image_widget("tile", "photo", 96.0);
  pic.badge = "+3";
  Widget card = group({pic, text("the post")});
  card.on_click = "(state-set \"card\" \"1\")";
  Term c(group({card}), o);
  c.be.set_image("photo", img);
  c.draw();
  ASSERT_TRUE(c.click("+3")) << c.screen;
  for (int i = 0; i < 50; ++i)
    c.rt.drain();
  EXPECT_EQ(val(c.app, "card"), "1") << c.screen;
}

// (clipboard-set TEXT) in a terminal is an OSC 52 escape, written after the drain that ran it;
// (fullscreen ON) answers #f, a terminal having no window to make cover the screen.
TEST(AriadneFtxui, ClipboardSetIsAnOsc52Escape) {
  REQUIRE_FTXUI();
  Widget copy = button("Copy link", "(state-set \"ok\" (if (clipboard-set \"https://tx.wtf/p/1\") "
                                    "\"yes\" \"no\"))");
  copy.visible_when = "(has? \"clipboard-set\")";
  Widget fs = button("Full", "(state-set \"fs\" (if (fullscreen #t) \"yes\" \"no\"))");
  Term t(group({copy, fs}));
  ASSERT_TRUE(t.shows("[ Copy link ]")) << "(has? \"clipboard-set\") holds\n" << t.screen;
  EXPECT_FALSE(t.rt.has("ui.fullscreen"));
  EXPECT_TRUE(t.rt.has("fullscreen")) << "the verb is there, answering #f";
  ASSERT_TRUE(t.click("[ Copy link ]"));
  ASSERT_TRUE(t.click("[ Full ]"));
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "ok"), "yes");
  EXPECT_EQ(val(t.app, "fs"), "no");
  EXPECT_EQ(t.be.take_clipboard(), "\x1b]52;c;aHR0cHM6Ly90eC53dGYvcC8x\x07");
  EXPECT_EQ(t.be.take_clipboard(), "") << "taken once";
}

// §5.28 a right-click on a text opens its context menu, Copy: an OSC 52 escape of the text (a
// value's: the value). Escape or a click elsewhere closes it.
TEST(AriadneFtxui, ARightClickOnATextOffersCopy) {
  REQUIRE_FTXUI();
  Term t(group({text("a caption"), text_bound("Room", "room")}));
  cvc::state::instance(t.app)("room").value("standup");
  t.draw();
  ASSERT_TRUE(t.rclick("a caption")) << t.screen;
  ASSERT_TRUE(t.shows(" Copy ")) << "its menu\n" << t.screen;
  ASSERT_TRUE(t.click(" Copy "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("a caption"));
  EXPECT_FALSE(t.shows(" Copy ")) << "picked: closed\n" << t.screen;
  ASSERT_TRUE(t.rclick("Room: standup"));
  ASSERT_TRUE(t.click(" Copy "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("standup")) << "a value's Copy: the value";
  ASSERT_TRUE(t.rclick("a caption"));
  t.key("Escape");
  t.draw();
  EXPECT_FALSE(t.shows(" Copy ")) << "Escape closes it\n" << t.screen;
  EXPECT_EQ(t.be.take_clipboard(), "");
}

// §5.28 a field's menu: Cut, Copy, Paste and Select all, on the selection (Shift with the arrows,
// or Select all) or, with none, the whole text. Paste asks the terminal (an OSC 52 read), whose
// answer comes as typed text into the field. Shift+F10 opens the focused field's menu, which the
// arrows and Enter drive.
TEST(AriadneFtxui, AFieldsMenuCutsCopiesAndPastes) {
  REQUIRE_FTXUI();
  Widget name = input_text("Name", "name");
  Widget pw = input_text("Secret", "secret");
  pw.password = true;
  Term t(group({name, pw}));
  cvc::state::instance(t.app)("name").value("hello world");
  cvc::state::instance(t.app)("secret").value("hunter2");
  t.draw();
  ASSERT_TRUE(t.rclick("Name: [")) << t.screen;
  for (const char *e : {" Cut ", " Copy ", " Paste ", " Select all "})
    EXPECT_TRUE(t.shows(e)) << e << "\n" << t.screen;
  ASSERT_TRUE(t.click(" Copy "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("hello world")) << "nothing selected: all";

  // Select "world" with Shift+Left, and copy it.
  t.key("End");
  for (int i = 0; i < 5; ++i)
    t.key("Left", /*shift=*/true);
  t.draw();
  ASSERT_TRUE(t.rclick("Name: ["));
  ASSERT_TRUE(t.click(" Copy "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("world"));
  // Typing replaces the selection.
  t.type("there");
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "hello there");

  // Select all, then Cut: all of it to the clipboard, out of the field.
  ASSERT_TRUE(t.rclick("Name: ["));
  ASSERT_TRUE(t.click(" Select all "));
  ASSERT_TRUE(t.rclick("Name: ["));
  ASSERT_TRUE(t.click(" Cut "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("hello there"));
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "");

  // Paste: the OSC 52 read goes out; the answer, typed, lands in the field.
  ASSERT_TRUE(t.rclick("Name: ["));
  ASSERT_TRUE(t.click(" Paste "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_query());
  t.be.feed(t.rt, TermEvent::text_event("pasted\ntext"));
  t.key("Return");
  EXPECT_EQ(val(t.app, "name"), "pastedtext") << "a line field takes it without its line break";

  // Shift+F10: the focused field's menu, from the keys.
  t.key("F10", /*shift=*/true);
  t.draw();
  ASSERT_TRUE(t.shows(" Select all ")) << t.screen;
  t.key("Down"); // Copy
  t.key("Return");
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("pastedtext"));

  // A password: no Cut or Copy.
  t.draw(); // the menu Return closed is gone from the screen
  ASSERT_TRUE(t.rclick("Secret: [")) << t.screen;
  ASSERT_TRUE(t.click(" Copy "));
  EXPECT_EQ(t.be.take_clipboard(), "") << "a password's Copy does nothing";
}

// §5.28 a text view's menu: Copy line (the line under the pointer, a chat message) and Copy all.
TEST(AriadneFtxui, ATextViewsMenuCopiesALineOrAll) {
  REQUIRE_FTXUI();
  Term t(group({text_view("##log", "log")}));
  const std::string log = "[10:01] ana: alpha\n[10:02] bo: beta\n[10:03] cy: gamma";
  cvc::state::instance(t.app)("log").value(log);
  t.draw();
  ASSERT_TRUE(t.rclick("bo: beta")) << t.screen;
  ASSERT_TRUE(t.click(" Copy line ")) << t.screen;
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy("[10:02] bo: beta"));
  ASSERT_TRUE(t.rclick("cy: gamma"));
  ASSERT_TRUE(t.click(" Copy all "));
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy(log));
}

// §5.28 the bell's entry copies the whole message, not the one line it shows.
TEST(AriadneFtxui, ANotificationsEntryCopiesItsWholeMessage) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {}), tray_bell()})}));
  cvc::notification n;
  n.text = "build failed\nstep 3: link error";
  cvc::notify(t.app, n);
  t.draw();
  ASSERT_TRUE(t.click("\xF0\x9F\x94\x94")) << "the bell\n" << t.screen;
  ASSERT_TRUE(t.shows("build failed")) << t.screen;
  ASSERT_TRUE(t.rclick("build failed")) << t.screen;
  ASSERT_TRUE(t.click(" Copy ")) << t.screen;
  EXPECT_EQ(t.be.take_clipboard(), gfx::osc52_copy(n.text));
}

// §5.29 a picture by URL or file has Save image... in its context menu. A terminal has no Save
// dialog, so the picture goes into the save folder (the Downloads folder unless the host says
// otherwise) as a new file, never over one there, and a notification says where. A video: has
// Save video...; a picture with save: false, and a decorative video (a video URL in an image:),
// have none. Shift+F10 on a picture that takes the focus (fullscreen: true) opens its menu too.
TEST(AriadneFtxui, APicturesMenuSavesItIntoTheDownloadsFolder) {
  REQUIRE_FTXUI();
  namespace fs = std::filesystem;
  // This process's own: a copy of the test in the same folder would save beside this one's file.
  const TempPath dir("cvc_ftxui_save");
  fs::create_directories(dir / "dl");
  const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + "the picture's own bytes";
  std::ofstream(dir / "cat.png", std::ios::binary) << png;
  std::ofstream(dir / "dl" / "cat.png", std::ios::binary) << "already there";
  std::ofstream(dir / "clip.webm", std::ios::binary)
      << std::string("\x1a\x45\xdf\xa3\x9f\x42\x86\x81\x01\x42\x82\x84webm", 16);

  Widget pic = image_widget("pic", "file://cat.png", 64);
  Widget kept = image_widget("kept", "file://cat.png", 64);
  kept.save_menu = false;
  Widget avatar = image_widget("avatar", "file://clip.webm", 64); // a decorative video
  Widget clip;
  clip.kind = Kind::Video;
  clip.label = "clip";
  clip.src = "file://clip.webm";
  clip.img_size = 64;
  clip.img_h = 36;
  Widget open = image_widget("open", "file://cat.png", 64);
  open.fullscreen_control = true;
  Term t(group({text("first"), pic, text("second"), kept, text("third"), avatar, text("fourth"),
                clip, text("fifth"), open}));
  t.rt.set_media_base(dir.string());
  t.rt.set_save_dir((dir / "dl").string());
  t.draw();
  // The cell under a caption: its picture's first row.
  const auto under = [&](const char *caption) {
    int x = 0, y = 0;
    if (!find_cell(t.screen, caption, x, y))
      return false;
    t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y + 1, 3));
    t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y + 1, 3));
    t.draw();
    return true;
  };
  // A save is over when the notification naming its file is there: a worker writes the file, then
  // hands the outcome to a later drain, which posts it. Before that the file may be there with only
  // some of its bytes. The deadline is for a machine that is busy; a save takes milliseconds.
  const auto saved = [&](const fs::path &p) {
    const std::string want = "Saved " + p.filename().string() + " to " + p.string();
    const auto told = [&] {
      const std::vector<cvc::notification_entry> all = cvc::notifications(t.app);
      return std::any_of(all.begin(), all.end(),
                         [&](const cvc::notification_entry &n) { return n.text == want; });
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!told() && std::chrono::steady_clock::now() < deadline) {
      t.rt.drain();
      t.draw();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return told() && fs::exists(p);
  };

  // What the user was told so far, for a save that did not come.
  const auto told_so_far = [&] {
    std::string out;
    for (const cvc::notification_entry &n : cvc::notifications(t.app))
      out += "\n  " + n.text;
    return out.empty() ? std::string("\n  no notification") : out;
  };

  ASSERT_TRUE(under("first")) << t.screen;
  ASSERT_TRUE(t.shows(" Save image... ")) << "its menu\n" << t.screen;
  ASSERT_TRUE(t.click(" Save image... "));
  EXPECT_FALSE(t.shows(" Save image... ")) << "picked: closed\n" << t.screen;
  ASSERT_TRUE(saved(dir / "dl" / "cat (1).png"))
      << "a new file beside the one there" << told_so_far();
  {
    std::ifstream in(dir / "dl" / "cat (1).png", std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(in), {}), png);
  }
  const std::vector<cvc::notification_entry> notes = cvc::notifications(t.app);
  ASSERT_FALSE(notes.empty());
  EXPECT_EQ(notes.back().text, "Saved cat (1).png to " + (dir / "dl" / "cat (1).png").string());

  ASSERT_TRUE(under("second"));
  EXPECT_FALSE(t.shows(" Save image... ")) << "save: false: none\n" << t.screen;
  ASSERT_TRUE(under("third"));
  EXPECT_FALSE(t.shows(" Save ")) << "a decorative video: none\n" << t.screen;
  ASSERT_TRUE(under("fourth"));
  ASSERT_TRUE(t.shows(" Save video... ")) << "a video's\n" << t.screen;
  ASSERT_TRUE(t.click(" Save video... "));
  ASSERT_TRUE(saved(dir / "dl" / "clip.webm")) << told_so_far();

  // The keyboard: Tab to the picture that opens full screen, then Shift+F10.
  for (int i = 0; i < 12 && !t.shows(" Save image... "); ++i) {
    t.key("Tab");
    t.key("F10", /*shift=*/true);
    t.draw();
    if (!t.shows(" Save image... ")) {
      t.key("Escape");
      t.draw();
    }
  }
  EXPECT_TRUE(t.shows(" Save image... ")) << "Shift+F10 on the focused picture\n" << t.screen;
  t.key("Escape");
  t.draw();
}

// §5.28 hosted, there is no terminal to ask for the clipboard: Paste says to paste with the
// terminal's own paste (the tooltip line, which the host shows).
TEST(AriadneFtxuiHosted, APasteWithNoTerminalToAskSaysHowToPaste) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.hosted = true;
  Term t(group({input_text("Name", "name")}), o);
  t.key("Tab");
  t.key("F10", /*shift=*/true);
  t.key("Down");
  t.key("Down"); // Paste
  t.key("Return");
  t.draw();
  EXPECT_NE(t.be.tooltip().find("terminal's own paste"), std::string::npos) << t.be.tooltip();
  EXPECT_EQ(t.be.take_clipboard(), "");
}

TEST(AriadneFtxui, BackgroundImageFillsTheScreenUnderTheWidgets) {
  REQUIRE_FTXUI();
  const unsigned char px[] = {200, 20, 20, 20, 20, 200, 20, 200, 20, 200, 200, 20};
  cvc::image img(2, 2, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px);
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({text("hello")}), o);
  t.be.set_image("scene", img);
  t.be.set_background("scene");
  t.width = 20;
  t.height = 4;
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "hello", x, y)) << t.screen;
  EXPECT_EQ(y, 0);
  ASSERT_TRUE(find_cell(t.screen, "\xe2\x96\x80", x, y)) << t.screen; // "▀"
  int n = 0; // every cell but the five "hello" ones is the backdrop
  for (std::size_t i = 0; (i = t.screen.find("\xe2\x96\x80", i)) != std::string::npos; i += 3)
    ++n;
  EXPECT_EQ(n, 20 * 4 - 5) << t.screen;
  EXPECT_EQ(t.be.screen_width(), 20);
  EXPECT_EQ(t.be.screen_height(), 4);
  // A new frame published under the same name shows on the next draw (the backdrop resamples).
  const std::string before = t.be.render_to_string(t.rt, 20, 4, /*ansi=*/true);
  const unsigned char px2[] = {0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 255, 255};
  t.be.set_image("scene",
                 cvc::image(2, 2, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px2));
  EXPECT_NE(t.be.render_to_string(t.rt, 20, 4, /*ansi=*/true), before);
}

// A menu bar over a picture behind the widgets is its own: no picture cells are left under it, so
// its inverted titles don't take the picture's colours (often the same on both sides of a cell).
TEST(AriadneFtxui, AMenuBarOverABackgroundImageIsItsOwn) {
  REQUIRE_FTXUI();
  const unsigned char px[] = {200, 20, 20, 20, 20, 200, 20, 200, 20, 200, 200, 20};
  cvc::image img(2, 2, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px);
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({menubar({menu("File", {menu_action("Quit", "quit")})}), text("hello")}), o);
  t.be.set_image("scene", img);
  t.be.set_background("scene");
  t.width = 20;
  t.height = 4;
  t.draw();
  const std::string bar = t.screen.substr(0, t.screen.find('\n'));
  EXPECT_NE(bar.find("File"), std::string::npos) << t.screen;
  EXPECT_EQ(bar.find("\xe2\x96\x80"), std::string::npos) << "no picture under the bar\n"
                                                         << t.screen;
  EXPECT_NE(t.screen.find("\xe2\x96\x80"), std::string::npos) << "but below it\n" << t.screen;
}

// ---- pixel graphics (Kitty / Sixel) ----------------------------------------------------------

namespace {

using ImageColor = FtxuiBackend::Options::ImageColor;

const std::string kPlaceholder = "\xf4\x8e\xbb\xae"; // U+10EEEE
const std::string kEsc = "\x1b";
const std::string kSaveCursor = kEsc + "7", kRestoreCursor = kEsc + "8"; // DECSC / DECRC

int count(const std::string &s, const std::string &needle) {
  int n = 0;
  for (std::size_t i = 0; (i = s.find(needle, i)) != std::string::npos; i += needle.size())
    ++n;
  return n;
}

cvc::image solid(int w, int h, unsigned char r, unsigned char g, unsigned char b) {
  std::vector<unsigned char> px(static_cast<std::size_t>(w) * h * 3);
  for (std::size_t i = 0; i < px.size(); i += 3) {
    px[i] = r;
    px[i + 1] = g;
    px[i + 2] = b;
  }
  return cvc::image(w, h, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px.data());
}

// A window at (x, y) px of w x h px.
Widget placed_window(const std::string &title, std::vector<Widget> kids, float x, float y, float w,
                     float h) {
  Widget win = window(title, std::move(kids));
  win.closable = false; // no Windows menu bar over the image's top row
  win.has_pos = true;
  win.pos_x = x;
  win.pos_y = y;
  win.size.w = Extent{Unit::Px, w};
  win.size.h = Extent{Unit::Px, h};
  return win;
}

TermGraphics kitty_term() {
  TermGraphics g;
  g.kitty = true;
  g.cell_w = 10;
  g.cell_h = 20;
  g.answered = true;
  return g;
}

TermGraphics iterm_term() {
  TermGraphics g;
  g.iterm = true; // what $TERM_PROGRAM says; no cell size (Windows reports none)
  return g;
}

TermGraphics sixel_term(int cell_h = 12) {
  TermGraphics g;
  g.sixel = true;
  g.cell_w = 8;
  g.cell_h = cell_h;
  g.sixel_colors = 256;
  g.answered = true;
  return g;
}

} // namespace

TEST(AriadneFtxuiGraphics, AutoPicksKittyThenSixelThenHalfBlocks) {
  REQUIRE_FTXUI();
  FtxuiBackend be;
  EXPECT_NE(be.image_mode(), ImageColor::Kitty) << "nothing detected: half-blocks";
  EXPECT_NE(be.image_mode(), ImageColor::Sixel);
  be.set_terminal_graphics(sixel_term());
  EXPECT_EQ(be.image_mode(), ImageColor::Sixel);
  TermGraphics both = sixel_term();
  both.kitty = true;
  be.set_terminal_graphics(both);
  EXPECT_EQ(be.image_mode(), ImageColor::Kitty) << "Kitty is preferred";
  TermGraphics no_size = sixel_term();
  no_size.cell_w = no_size.cell_h = 0;
  be.set_terminal_graphics(no_size);
  EXPECT_NE(be.image_mode(), ImageColor::Sixel) << "a bitmap needs the real cell size";

  FtxuiBackend::Options forced;
  forced.image_color = ImageColor::Color;
  FtxuiBackend color(forced);
  color.set_terminal_graphics(both);
  EXPECT_EQ(color.image_mode(), ImageColor::Color) << "an explicit mode wins";

  TvisionBackend tv; // hosted: tvision owns the output, so always half-blocks
  tv.set_terminal_graphics(both);
  EXPECT_NE(tv.image_mode(), ImageColor::Kitty);
  EXPECT_NE(tv.image_mode(), ImageColor::Sixel);
}

TEST(AriadneFtxuiGraphics, AutoPicksItermAfterKittyAndSixel) {
  REQUIRE_FTXUI();
  FtxuiBackend be;
  be.set_terminal_graphics(iterm_term());
  EXPECT_EQ(be.image_mode(), ImageColor::Iterm) << "needs no cell size: the terminal scales it";
  TermGraphics also = sixel_term();
  also.iterm = true;
  be.set_terminal_graphics(also);
  EXPECT_EQ(be.image_mode(), ImageColor::Sixel);
  also.kitty = true;
  be.set_terminal_graphics(also);
  EXPECT_EQ(be.image_mode(), ImageColor::Kitty);
  TvisionBackend tv;
  tv.set_terminal_graphics(iterm_term());
  EXPECT_NE(tv.image_mode(), ImageColor::Iterm);
}

TEST(AriadneFtxuiGraphics, ItermIsSentAfterEveryDrawScaledToTheUncoveredCells) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Iterm;
  Term t(group({text("hello")}), o);
  t.be.set_terminal_graphics(iterm_term());
  t.be.set_image("scene", solid(4, 4, 255, 0, 0));
  t.be.set_background("scene");
  t.width = 20;
  t.height = 5;
  t.draw();
  EXPECT_EQ(count(t.screen, "\xe2\x96\x80"), 20 * 5 - 5) << "the half-block underlay";
  const std::string g = t.be.take_graphics();
  // As for Sixel: row 1 (1-based) from column 6, and rows 2..4 whole; but each image names its
  // cells, so no band rounding.
  const std::string inline_image = "\x1b]1337;File=inline=1;";
  EXPECT_EQ(count(g, inline_image), 2) << g.substr(0, 120);
  const std::size_t a = g.find(kSaveCursor + "\x1b[2;1H" + inline_image);
  const std::size_t b = g.find(kSaveCursor + "\x1b[1;6H" + inline_image);
  ASSERT_NE(a, std::string::npos);
  ASSERT_NE(b, std::string::npos);
  EXPECT_NE(g.find(";width=20;height=3;", a), std::string::npos);
  EXPECT_NE(g.find(";width=15;height=1;", b), std::string::npos);
  EXPECT_EQ(count(g, kRestoreCursor), 2);
  t.draw();
  EXPECT_EQ(t.be.take_graphics(), g) << "a repaint covers the image, so it is sent again";
}

// A picture's box keeps the picture's shape on the terminal's own cell, which a browser page
// measures and passes as --cell-size: a square 48 px wide (6 columns) on a 7 x 17 cell. Six
// columns would want 2.47 rows; 2 or 3 is a fifth off. Five columns want 2.06, so the box is 5 x 2
// (35 x 34 px). Without a cell size it stays 6 x 3 on the nominal 8 x 16 cell.
TEST(AriadneFtxuiGraphics, APictureKeepsItsShapeOnTheTerminalsCell) {
  REQUIRE_FTXUI();
  TermGraphics cell = iterm_term();
  cell.cell_w = 7;
  cell.cell_h = 17;
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Iterm;
  {
    Term t(group({image_widget("pic", "square", 48.0)}), o);
    t.be.set_terminal_graphics(cell);
    t.be.set_image("square", solid(4, 4, 255, 0, 0));
    t.width = 40;
    t.height = 12;
    t.draw();
    const std::string g = t.be.take_graphics();
    EXPECT_NE(g.find(";width=5;height=2;"), std::string::npos) << g.substr(0, 160);
  }
  {
    Term t(group({image_widget("pic", "square", 48.0)}), o);
    t.be.set_terminal_graphics(iterm_term()); // no cell size: 8 x 16
    t.be.set_image("square", solid(4, 4, 255, 0, 0));
    t.width = 40;
    t.height = 12;
    t.draw();
    const std::string g = t.be.take_graphics();
    EXPECT_NE(g.find(";width=6;height=3;"), std::string::npos) << g.substr(0, 160);
  }
  // Half-blocks follow the same cell: 5 x 2 cells of upper halves.
  FtxuiBackend::Options blocks;
  blocks.image_color = ImageColor::Color;
  TermGraphics size_only;
  size_only.cell_w = 7;
  size_only.cell_h = 17;
  Term t(group({image_widget("pic", "square", 48.0)}), blocks);
  t.be.set_terminal_graphics(size_only);
  t.be.set_image("square", solid(4, 4, 255, 0, 0));
  t.width = 40;
  t.height = 12;
  t.draw();
  EXPECT_EQ(count(t.screen, "\xe2\x96\x80"), 5 * 2) << t.screen;
}

// The same picture over the same cells, laid over a terminal of another size, is another share
// of it: the cached bytes for that rectangle are not reused.
TEST(AriadneFtxuiGraphics, ItermImageIsRemadeWhenTheTerminalResizes) {
  REQUIRE_FTXUI();
  const auto stripes = [] { // a row of each colour, top to bottom
    const unsigned char rgb[4][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};
    std::vector<unsigned char> px(4 * 4 * 3);
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        for (int c = 0; c < 3; ++c)
          px[(y * 4 + x) * 3 + c] = rgb[y][c];
    return cvc::image(4, 4, cvc::image::pixel_format::RGB, cvc::image::data_type::u8, px.data());
  };
  const auto first_row_image = [](const std::string &g) { // row 1, beside "hello"
    const std::size_t at = g.find("\x1b[1;6H\x1b]1337;");
    return at == std::string::npos ? std::string() : g.substr(at, g.find('\x07', at) - at);
  };
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Iterm;
  const auto term = [&](int height) {
    auto t = std::make_unique<Term>(group({text("hello")}), o);
    t->be.set_terminal_graphics(iterm_term());
    t->be.set_image("scene", stripes());
    t->be.set_background("scene");
    t->width = 20;
    t->height = height;
    t->draw();
    return t;
  };
  auto t = term(5);
  const std::string tall = first_row_image(t->be.take_graphics());
  ASSERT_FALSE(tall.empty());
  t->height = 2; // the first row is the same cells, but now half the picture's height
  t->draw();
  const std::string resized = first_row_image(t->be.take_graphics());
  const std::string fresh = first_row_image(term(2)->be.take_graphics());
  ASSERT_FALSE(fresh.empty());
  EXPECT_NE(fresh, tall) << "the test needs the two shares to differ";
  EXPECT_EQ(resized, fresh);
}

TEST(AriadneFtxuiGraphics, ImageRasterIsTheCellsRealPixels) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.max_image_pixels = 100000;
  FtxuiBackend be(o);
  int w = 0, h = 0;
  be.image_raster(30, 10, w, h);
  EXPECT_EQ(w, 30) << "half-blocks: a pixel per column";
  EXPECT_EQ(h, 20) << "and two per row";
  be.set_terminal_graphics(kitty_term());
  EXPECT_EQ(be.cell_pixel_width(), 10);
  EXPECT_EQ(be.cell_pixel_height(), 20);
  be.image_raster(30, 10, w, h);
  EXPECT_EQ(w, 300);
  EXPECT_EQ(h, 200);
  be.image_raster(100, 50, w, h); // 1000 x 1000 px: scaled to fit max_image_pixels, same shape
  EXPECT_LE(w * h, 100000);
  EXPECT_NEAR(double(w) / h, 1.0, 0.01);
  be.set_terminal_graphics(sixel_term());
  be.image_raster(100, 50, w, h);
  EXPECT_EQ(w, 800) << "Sixel is never scaled: the terminal draws it pixel for pixel";
  EXPECT_EQ(h, 600);
}

TEST(AriadneFtxuiGraphics, KittyImageIsPlaceholdersAndIsSentOnlyWhenItChanges) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Kitty;
  Term t(group({text("above"), image_widget("pic", "map", 40.0)}), o);
  t.be.set_terminal_graphics(kitty_term());
  t.be.set_image("map", solid(10, 8, 200, 30, 30));
  t.draw();
  // 40 px = 5 columns; a 10 x 8 picture in 10 x 20 px cells is 2 rows.
  EXPECT_EQ(count(t.screen, kPlaceholder), 10) << t.screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, kPlaceholder, x, y));
  EXPECT_EQ(x, 0);
  EXPECT_EQ(y, 1);

  const std::string first = t.be.take_graphics();
  EXPECT_EQ(count(first, "a=T"), 1) << "sent once";
  EXPECT_NE(first.find("s=50,v=40,c=5,r=2"), std::string::npos) << "the cells' real pixels";
  const std::size_t at = first.find(",i=");
  ASSERT_NE(at, std::string::npos);
  const std::string id = first.substr(at + 3, first.find(',', at + 3) - at - 3);

  t.draw();
  EXPECT_EQ(t.be.take_graphics(), "") << "unchanged: nothing to send";
  t.be.set_image("map", solid(10, 8, 200, 30, 30));
  t.draw();
  EXPECT_EQ(t.be.take_graphics(), "") << "the same pixels published again are not re-sent";
  t.be.set_image("map", solid(10, 8, 30, 30, 200));
  t.draw();
  const std::string changed = t.be.take_graphics();
  EXPECT_EQ(count(changed, "a=T"), 1) << "new pixels are sent";
  // ... under the image's second id, which nothing names yet: re-sent under the shown id, the
  // terminal would drop the shown image for the whole transfer (an animated scene never shows).
  const std::size_t at2 = changed.find(",i=");
  ASSERT_NE(at2, std::string::npos);
  const std::string id2 = changed.substr(at2 + 3, changed.find(',', at2 + 3) - at2 - 3);
  EXPECT_NE(id2, id) << "the other id";
  // The next layout switches the placeholders to it (their colour names the image).
  const auto names = [&](const std::string &image_id) {
    const unsigned long v = std::stoul(image_id);
    const std::string colour = "38;2;" + std::to_string((v >> 16) & 0xFF) + ";" +
                               std::to_string((v >> 8) & 0xFF) + ";" + std::to_string(v & 0xFF);
    return t.be.render_to_string(t.rt, t.width, t.height, /*ansi=*/true).find(colour) !=
           std::string::npos;
  };
  EXPECT_TRUE(names(id2));
  EXPECT_FALSE(names(id));
  // The picture no longer changes, so the first id's older picture is freed ...
  EXPECT_EQ(t.be.take_graphics(), "\x1b_Ga=d,d=I,i=" + id + ",q=2\x1b\\");
  // ... and the next new picture goes to it again, while the cells still name the second.
  t.be.set_image("map", solid(10, 8, 30, 200, 30));
  t.draw();
  const std::string again = t.be.take_graphics();
  EXPECT_EQ(count(again, "a=T"), 1);
  EXPECT_NE(again.find(",i=" + id + ","), std::string::npos) << "back to the first id";

  t.rt.set_root(group({text("gone")}));
  t.draw();
  EXPECT_EQ(count(t.screen, kPlaceholder), 0);
  const std::string gone = t.be.take_graphics();
  EXPECT_NE(gone.find("\x1b_Ga=d,d=I,i=" + id + ",q=2\x1b\\"), std::string::npos) << gone;
  EXPECT_NE(gone.find("\x1b_Ga=d,d=I,i=" + id2 + ",q=2\x1b\\"), std::string::npos)
      << "an image no longer drawn is deleted, both its ids";
  EXPECT_EQ(t.be.release_graphics(), "");
}

TEST(AriadneFtxuiGraphics, KittyBackgroundShowsWhereNothingCoversIt) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Kitty;
  Term t(group({text("hello"), placed_window("W", {text("in a window")}, 80, 32, 120, 48)}), o);
  t.be.set_terminal_graphics(kitty_term());
  t.be.set_image("scene", solid(4, 4, 20, 120, 20));
  t.be.set_background("scene");
  t.width = 40;
  t.height = 6;
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "in a window", x, y)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "hello", x, y)) << t.screen;
  // Every cell shows the scene but the five of "hello" and the 15 x 3 window.
  EXPECT_EQ(count(t.screen, kPlaceholder), 40 * 6 - 5 - 15 * 3) << t.screen;
  const std::string g = t.be.take_graphics();
  EXPECT_EQ(count(g, "a=T"), 1);
  EXPECT_NE(g.find("c=40,r=6"), std::string::npos) << "one placement over the whole screen";
  // The text over the scene does not keep the colour that names the image.
  const std::size_t at = g.find(",i=");
  const unsigned id = static_cast<unsigned>(std::stoul(g.substr(at + 3)));
  const std::string ansi = t.be.render_to_string(t.rt, 40, 6, /*ansi=*/true);
  const std::string id_fg = "38;2;" + std::to_string((id >> 16) & 255) + ";" +
                            std::to_string((id >> 8) & 255) + ";" + std::to_string(id & 255);
  const std::size_t hello = ansi.find("hello");
  ASSERT_NE(hello, std::string::npos);
  const std::size_t sgr = ansi.rfind("\x1b[", hello);
  EXPECT_EQ(ansi.substr(sgr, hello - sgr).find(id_fg), std::string::npos)
      << "the text's own colour, not the id's";
}

TEST(AriadneFtxuiGraphics, KittyTilesAnImageWiderThanAPlacement) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Kitty;
  o.max_image_pixels = 0; // unbounded, so the tiles' pixels are exact
  Term t(group({}), o);
  t.be.set_terminal_graphics(kitty_term());
  t.be.set_image("scene", solid(8, 8, 90, 90, 90));
  t.be.set_background("scene");
  t.width = 300;
  t.height = 3;
  t.draw();
  const std::string g = t.be.take_graphics();
  EXPECT_EQ(count(g, "a=T"), 2) << "297 columns, then 3";
  EXPECT_NE(g.find("s=2970,v=60,c=297,r=3"), std::string::npos);
  EXPECT_NE(g.find("s=30,v=60,c=3,r=3"), std::string::npos);
  EXPECT_EQ(count(t.screen, kPlaceholder), 300 * 3);
}

TEST(AriadneFtxuiGraphics, SixelIsSentAfterEveryDrawClippedToTheUncoveredCells) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Sixel;
  Term t(group({text("hello")}), o);
  t.be.set_terminal_graphics(sixel_term(16));
  t.be.set_image("scene", solid(4, 4, 255, 0, 0));
  t.be.set_background("scene");
  t.width = 20;
  t.height = 5;
  t.draw();
  // The underlay is half-blocks, for a terminal that drops the bitmap.
  EXPECT_EQ(count(t.screen, "\xe2\x96\x80"), 20 * 5 - 5) << t.screen;
  const std::string g = t.be.take_graphics();
  // "hello" covers row 0's first five cells and the last row stays half-blocks, so two bitmaps:
  // row 1 (1-based) from column 6, and rows 2..4 whole. Rows 2..4 are 48 px, whole bands; row 1's
  // 16 px end in a partial band, which may reach into row 2 (the image shows there), so it is 18.
  EXPECT_EQ(count(g, "\x1bP"), 2) << g.substr(0, 200);
  const std::size_t a = g.find(kSaveCursor + "\x1b[2;1H\x1bP0;1;0q\"1;1;160;48");
  const std::size_t b = g.find(kSaveCursor + "\x1b[1;6H\x1bP0;1;0q\"1;1;120;18");
  EXPECT_NE(a, std::string::npos);
  EXPECT_NE(b, std::string::npos);
  EXPECT_LT(b, a) << "top first: the one reaching into row 2 goes before the one it reaches";
  EXPECT_EQ(count(g, kRestoreCursor), 2) << "the cursor goes back each time";
  t.draw();
  EXPECT_EQ(t.be.take_graphics(), g) << "a repaint covers the bitmap, so it is sent again";
}

TEST(AriadneFtxuiGraphics, SixelSendsWholeBandsAndSkipsAWindowOverTheImage) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Sixel;
  // An image of 6 x 3 cells at 8 x 16 px, with a window over its right half.
  Term t(group({image_widget("pic", "map", 48.0), placed_window("W", {text("x")}, 24, 0, 48, 48)}),
         o);
  t.be.set_terminal_graphics(sixel_term(16));
  t.be.set_image("map", solid(12, 12, 0, 0, 255));
  t.width = 30;
  t.height = 10;
  t.draw();
  const std::string g = t.be.take_graphics();
  // 48 px = 6 columns; 12 x 12 px at 8 x 16 px cells is round(6 * 8 / 16) = 3 rows. The window's
  // 6 x 3 cells cover columns 3..8, so the bitmap is the left 3 x 3 cells: 24 x 48 px, and 48 is
  // whole bands.
  EXPECT_EQ(count(g, "\x1bP"), 1) << g.substr(0, 200);
  EXPECT_NE(g.find(kSaveCursor + "\x1b[1;1H\x1bP0;1;0q\"1;1;24;48"), std::string::npos)
      << g.substr(0, 80);
}

TEST(AriadneFtxui, AClickOnTheBackgroundIsLeftForTheHost) {
  REQUIRE_FTXUI();
  Term t(group({checkbox("A", "a")}));
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "[ ] A", x, y));
  EXPECT_FALSE(t.mouse(TermEvent::Mouse::Press, 40, 10)) << "empty background: not the UI's";
  EXPECT_FALSE(t.mouse(TermEvent::Mouse::Release, 40, 10));
  EXPECT_TRUE(t.mouse(TermEvent::Mouse::Press, x, y)) << "a widget's";
}

TEST(AriadneFtxui, EmptyRuntimeRendersSafely) {
  REQUIRE_FTXUI();
  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "");
  rt.set_backend(&be);
  EXPECT_NO_THROW(be.render_to_string(rt, 40, 0));
  EXPECT_NO_THROW(be.feed(rt, TermEvent::key_event("Tab")));
  EXPECT_NO_THROW(be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, 3, 3)));
}

TEST(AriadneFtxuiGraphics, TerminalImagesDocumentShowsItsPicture) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  // A missing document fails: if the examples move again, this test must follow them.
  const fs::path doc = fs::path(CVC_EXAMPLES_DIR) / "ariadne" / "terminal" / "terminal_images.ari";
  ASSERT_TRUE(fs::exists(doc)) << "example not found at " << doc.string();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Kitty;
  cvc::app app;
  FtxuiBackend be(o);
  be.set_terminal_graphics(kitty_term());
  be.set_image("photo", solid(40, 26, 40, 90, 200)); // what `ari --image photo=FILE` publishes
  AppRuntime art(app, "ui.docs.images");
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  art.drain();
  const std::string s = be.render_to_string(art.runtime(), 100, 30);
  EXPECT_NE(s.find("drag me over the picture"), std::string::npos) << s;
  EXPECT_GT(count(s, kPlaceholder), 0) << s;
  EXPECT_EQ(count(be.take_graphics(), "a=T"), 1);
}

TEST(AriadneFtxui, TerminalTourDocumentRuns) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const fs::path doc = fs::path(CVC_EXAMPLES_DIR) / "ariadne" / "terminal" / "terminal_tour.ari";
  ASSERT_TRUE(fs::exists(doc)) << "example not found at " << doc.string();
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.tour");
  art.set_backend(be);
  bool quit = false, verb_quit = false;
  art.on("quit", [&] { quit = true; });
  art.register_verb("quit", [&] { verb_quit = true; }); // the (quit) the ari runner provides
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  art.drain();
  std::string s = be.render_to_string(art.runtime(), 100, 30);
  EXPECT_NE(s.find("Controls"), std::string::npos) << s;
  EXPECT_NE(s.find("agents: 64"), std::string::npos) << s;
  // Type a name and press Enter: the field's on: program updates the log the Status window shows.
  be.feed(art.runtime(), TermEvent::key_event("Tab")); // Agents
  for (int i = 0; i < 4; ++i)
    be.feed(art.runtime(), TermEvent::key_event("Tab")); // Speed, Wireframe, Belief, Name
  for (char c : std::string("ada"))
    be.feed(art.runtime(), TermEvent::text_event(std::string(1, c)));
  be.feed(art.runtime(), TermEvent::key_event("Return"));
  for (int i = 0; i < 20; ++i)
    art.drain();
  s = be.render_to_string(art.runtime(), 100, 30);
  EXPECT_NE(s.find("log: hello, ada"), std::string::npos) << s;
  // Ctrl-C is SIGINT to the document's on_signal: the first press asks, the second quits.
  EXPECT_TRUE(art.post_signal("SIGINT", "terminal"));
  art.drain();
  s = be.render_to_string(art.runtime(), 100, 30);
  EXPECT_NE(s.find("Ctrl-C again to quit"), std::string::npos) << s;
  EXPECT_FALSE(verb_quit);
  art.post_signal("SIGINT", "terminal");
  art.drain();
  EXPECT_TRUE(verb_quit);
  // File > Quit raises the host's quit handler.
  be.feed(art.runtime(), TermEvent::key_event("F10"));
  be.render_to_string(art.runtime(), 100, 30);
  be.feed(art.runtime(), TermEvent::key_event("Down")); // from "Status window" to "Quit"
  be.feed(art.runtime(), TermEvent::key_event("Return"));
  art.drain();
  EXPECT_TRUE(quit);
}

// ---- JSON replies on a terminal: json_feed.ari in both terminal backends ---------------------

namespace {

// The columns a terminal gives `s`: two for the wide code points these tests use (CJK, kana,
// the emoji block), none for a combining mark, one for anything else.
int columns(const std::string &s) {
  int cols = 0;
  for (std::size_t i = 0; i < s.size();) {
    const auto b = static_cast<unsigned char>(s[i]);
    const int len = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
    char32_t cp = len == 1 ? b : b & (0x3F >> (len - 1));
    for (int k = 1; k < len && i + k < s.size(); ++k)
      cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    i += static_cast<std::size_t>(len);
    if (cp >= 0x300 && cp <= 0x36F)
      continue;
    const bool wide = (cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x4E00 && cp <= 0x9FFF) ||
                      (cp >= 0x1F300 && cp <= 0x1FAFF);
    cols += wide ? 2 : 1;
  }
  return cols;
}

// The lines of `screen` from the one holding `top` through the next one holding `bottom`.
std::vector<std::string> box_lines(const std::string &screen, const std::string &top,
                                   const std::string &bottom) {
  std::vector<std::string> lines, box;
  std::size_t start = 0;
  for (std::size_t nl; (nl = screen.find('\n', start)) != std::string::npos; start = nl + 1)
    lines.push_back(screen.substr(start, nl - start));
  bool in = false;
  for (const std::string &l : lines) {
    in = in || l.find(top) != std::string::npos;
    if (!in)
      continue;
    box.push_back(l);
    if (box.size() > 1 && l.find(bottom) != std::string::npos)
      break;
  }
  return box;
}

// A hosted window's row as the tvision backend draws it: a cell per column, and the empty cell a
// wide glyph spills into left out, since the glyph covers it.
std::string drawn_row(const TermRows &rows, std::size_t y) {
  std::string out;
  bool wide = false;
  for (const TermCell &c : rows.at(y)) {
    if (wide && c.ch.empty()) {
      wide = false;
      continue;
    }
    out += c.ch.empty() ? std::string(" ") : c.ch;
    wide = columns(c.ch) == 2;
  }
  return out;
}

const char *const kFeedRows[] = {
    "feed: tx.wtf/public", "posts: 4", "ada: hello from the fediverse", "grace: coffee at 9?",
    "linus: JSON in, widgets out", "likes: 12",
    // \u escapes in the JSON: accented letters, CJK and an emoji
    "zo\xC3\xAB: caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\x89",
    "body: {\"post\":101,\"like\":true}"};

std::filesystem::path json_feed_doc() {
  return std::filesystem::path(CVC_EXAMPLES_DIR) / "ariadne" / "documents" / "json_feed.ari";
}

} // namespace

TEST(AriadneFtxui, WideGlyphsTakeTwoColumnsInTheTextSnapshot) {
  REQUIRE_FTXUI();
  // A full-width glyph's second cell isn't written: as a space it pushed the line right.
  Widget w = window("W", {text("\xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\x89 ok"),
                          text("e\xCC\x81t\xC3\xA9 plain")});
  w.closable = false; // no Windows menu bar, whose "Windows" the box would be found by
  Term t(group({w}));
  EXPECT_TRUE(t.shows("\xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\x89 ok")) << t.screen;
  EXPECT_TRUE(t.shows("e\xCC\x81t\xC3\xA9 plain")) << t.screen; // combining and composed
  const std::vector<std::string> box = box_lines(t.screen, "W", "\xE2\x95\xB0");
  ASSERT_EQ(box.size(), 4u) << t.screen;
  for (const std::string &l : box)
    EXPECT_EQ(columns(l), columns(box.front())) << "a ragged right edge\n" << t.screen;
}

TEST(AriadneFtxui, JsonFeedDocumentRepeatsOverAParsedArray) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  ASSERT_TRUE(std::filesystem::exists(json_feed_doc())) << json_feed_doc().string();
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.feed");
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(json_feed_doc().string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  art.drain();
  // What `ari snapshot` prints. init: parsed the JSON and wrote it with state-set-tree;
  // repeat: made a row per element.
  const std::string s = be.render_to_string(art.runtime(), 100, 30);
  for (const char *want : kFeedRows)
    EXPECT_NE(s.find(want), std::string::npos) << want << "\n" << s;
  EXPECT_EQ(val(app, "ui.docs.feed.feed.items"), "4");
  EXPECT_EQ(val(app, "ui.docs.feed.feed.items.2.author"), "linus");
  // Every row of the window ends in the same column, the wide glyphs' rows too.
  const std::vector<std::string> box = box_lines(s, "Feed", "\xE2\x95\xB0");
  ASSERT_GE(box.size(), 15u) << s;
  for (const std::string &l : box)
    EXPECT_EQ(columns(l), columns(box.front())) << l << "\n" << s;
}

// §3 a load: repeated over a key's children, as `ari snapshot` draws it: a module per site, in
// its name order, filled by its own child. A site added before the others, and one taken out,
// leave the rest as they were: each keeps its own state (its note, which its init: wrote once) at
// includes.<site>.
TEST(AriadneFtxui, AMountRepeatedOverAKeysChildrenDrawsARowPerChild) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  namespace fs = std::filesystem;
  const TempPath dir("ariadne_ftxui_keyed_mount");
  fs::create_directories(dir);
  std::ofstream(dir / "site.ari") << R"(meta: { name: Site, min_libcvc: "4.0.10" }
needs: session
init: (state-set "note" (str-concat "opened as " (state-get "session.host")))
root:
  - text: "site"
    bind: session.host
  - text: "note"
    bind: note
  - text: "visits"
    bind: session.visits
)";
  std::ofstream(dir / "sites.ari") << R"(meta: { name: Sites, min_libcvc: "4.0.10" }
init: |
  (begin
    (state-set "sites.tx_wtf.on" "1")
    (state-set "sessions.tx_wtf.host" "tx.wtf")
    (state-set "sessions.tx_wtf.visits" "3")
    (state-set "sites.ncviz.on" "1")
    (state-set "sessions.ncviz.host" "ncviz.com")
    (state-set "sessions.ncviz.visits" "5"))
windows_menu: false
windows:
  - window: Sites
    id: sites
    closable: false
    children:
      - load: site.ari
        as: "{key}"
        repeat: {children: sites}
        link:
          session: {to: "sessions.{key}", mode: rw}
)";
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.docs.sites");
  art.set_backend(be);
  const std::vector<std::string> warns = art.load((dir / "sites.ari").string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  art.drain();
  be.render_to_string(art.runtime(), 60, 20); // the frame that runs each site's init:
  std::string s = be.render_to_string(art.runtime(), 60, 20);
  // A site's rows in its child's name order: ncviz, then tx_wtf.
  const std::size_t ncviz = s.find("site: ncviz.com");
  std::size_t tx = s.find("site: tx.wtf");
  ASSERT_NE(ncviz, std::string::npos) << s;
  ASSERT_NE(tx, std::string::npos) << s;
  EXPECT_LT(ncviz, tx) << s;
  EXPECT_LT(s.find("note: opened as ncviz.com"), tx) << s;
  EXPECT_GT(s.find("note: opened as tx.wtf"), tx) << s;
  EXPECT_NE(s.find("visits: 3"), std::string::npos) << s;

  // A site added (named so it sorts first), and ncviz taken out: tx_wtf is the same instance,
  // its note the one its init: wrote, its visits read through its own hole.
  cvc::state &st = cvc::state::instance(app);
  st("ui.docs.sites.sessions.a_site.host").value(std::string("a.example"));
  st("ui.docs.sites.sessions.a_site.visits").value(std::string("1"));
  st("ui.docs.sites.sites.a_site.on").value(std::string("1"));
  st("ui.docs.sites.sites").removeChild("ncviz");
  st("ui.docs.sites.sessions.tx_wtf.visits").value(std::string("4"));
  art.drain();
  be.render_to_string(art.runtime(), 60, 20); // the frame that opens a_site
  s = be.render_to_string(art.runtime(), 60, 20);
  const std::size_t a = s.find("site: a.example");
  ASSERT_NE(a, std::string::npos) << s;
  tx = s.find("site: tx.wtf");
  ASSERT_NE(tx, std::string::npos) << s;
  EXPECT_LT(a, tx) << s;
  EXPECT_LT(s.find("note: opened as a.example"), tx) << s;
  EXPECT_GT(s.find("note: opened as tx.wtf"), tx) << s;
  EXPECT_GT(s.find("visits: 4"), tx) << s;
  EXPECT_EQ(s.find("ncviz"), std::string::npos) << s;
  EXPECT_EQ(val(app, "ui.docs.sites.includes.ncviz.note"), "opened as ncviz.com")
      << "a site taken out keeps its state";
}

TEST(AriadneTvision, JsonFeedDocumentFillsItsHostedWindow) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  // The tvision desktop draws the frame and has the shared layout draw the body (render_window),
  // the cells it blits. That layout needs no terminal, so it is checked here with or without
  // tvision in the build. The desktop itself needs a terminal: ari_run_json_feed_tvision runs it
  // in tmux (src/ari/tests/run_in_tmux_test.sh).
  cvc::app app;
  TvisionBackend be;
  AppRuntime art(app, "ui.docs.feed");
  art.set_backend(be);
  const std::vector<std::string> warns = art.load(json_feed_doc().string());
  EXPECT_TRUE(warns.empty()) << warns.front();
  art.drain();
  be.render_to_string(art.runtime(), 100, 30); // the walk that collects the windows
  const auto wins = be.hosted_windows();
  ASSERT_EQ(wins.size(), 1u);
  EXPECT_EQ(wins[0].id, "feed");
  EXPECT_EQ(wins[0].title, "Feed");
  const int w = wins[0].content_w, h = wins[0].content_h;
  const TermRows rows = be.render_window("feed", w, h);
  ASSERT_EQ(rows.size(), static_cast<std::size_t>(h));
  std::string body;
  for (std::size_t y = 0; y < rows.size(); ++y) {
    ASSERT_EQ(rows[y].size(), static_cast<std::size_t>(w));
    const std::string line = drawn_row(rows, y);
    EXPECT_EQ(columns(line), w) << "row " << y << ": " << line;
    body += line + "\n";
  }
  for (const char *want : kFeedRows)
    EXPECT_NE(body.find(want), std::string::npos) << want << "\n" << body;
  // A wide glyph's cell is followed by the empty cell it covers, and the text after it goes on in
  // the column after that.
  bool checked = false;
  for (const auto &row : rows)
    for (std::size_t x = 0; x + 3 < row.size(); ++x)
      if (row[x].ch == "\xE6\x97\xA5") { // the first CJK character
        EXPECT_EQ(row[x + 1].ch, "");
        EXPECT_EQ(row[x + 2].ch, "\xE6\x9C\xAC");
        EXPECT_EQ(row[x + 3].ch, "");
        checked = true;
      }
  EXPECT_TRUE(checked) << body;
}

// ---- the Processes window (components/dev/processes.ari) -------------------------------------

namespace {

std::filesystem::path processes_ari() {
  return std::filesystem::path(__FILE__).parent_path().parent_path() / "ariadne" / "components" /
         "dev" / "processes.ari";
}

// A document of the Processes window alone, in a window `w` x `h` px, polling its rows every tick:
// its root, loaded on `app` (whose Runtime's prefix is "ui").
Widget processes_doc(cvc::app &app, float w, float h) {
  LoadResult r = load_string(
      app, "meta: { name: Procs, min_libcvc: \"0.0.0\" }\nimport: " + processes_ari().string() +
               "\nwindows:\n  - include: processes\n");
  EXPECT_TRUE(r.ok) << r.error;
  std::function<void(Widget &)> size = [&](Widget &x) {
    if (x.kind == Kind::Window && x.id == "processes") {
      x.size.w = {Unit::Px, w};
      x.size.h = {Unit::Px, h};
    }
    for (Widget &c : x.children)
      size(c);
  };
  size(r.root);
  cvc::state::instance(app)("ui.processes.every").value("0");
  return std::move(r.root);
}

int int_at(cvc::app &app, const std::string &path) {
  const std::string v = val(app, path);
  return v.empty() ? 0 : std::stoi(v);
}

// How many times `needle` appears on `screen`.
int occurrences(const std::string &screen, const std::string &needle) {
  int n = 0;
  for (std::size_t at = screen.find(needle); at != std::string::npos;
       at = screen.find(needle, at + needle.size()))
    ++n;
  return n;
}

// The row of the screen where `needle` appears for the n-th time (from 0), and its column, as
// find_cell gives them.
bool find_nth(const std::string &screen, const std::string &needle, int n, int &x, int &y) {
  int row = 0;
  std::size_t start = 0;
  while (start <= screen.size()) {
    const std::size_t nl = screen.find('\n', start);
    const std::string line =
        screen.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    if (line.find(needle) != std::string::npos && n-- == 0)
      return find_cell(line, needle, x, y) && ((y = row), true);
    if (nl == std::string::npos)
      break;
    start = nl + 1;
    ++row;
  }
  return false;
}

// The rows' pids under prefix ui.processes, in their order.
std::vector<int> processes_pids(cvc::app &app) {
  std::vector<int> v;
  for (int i = 0; i < int_at(app, "ui.processes.count"); ++i)
    v.push_back(int_at(app, "ui.processes." + std::to_string(i) + ".pid"));
  return v;
}

} // namespace

// The Processes window is a type: table on a terminal: its headers, a Kill button a row, as many
// rows as fit a window with a size of its own and the rest counted under them. A click on a header
// sorts the rows by it, a click on a row selects it by its pid, and a row's Kill kills its process.
TEST(AriadneFtxui, TheProcessesWindowIsATableThatFillsItAndSortsByItsHeaders) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!std::filesystem::exists(processes_ari()))
    GTEST_SKIP() << "component sources not found at " << processes_ari().string();
  cvc::app app;
  FtxuiBackend be;
  Runtime rt(app, "ui");
  rt.set_backend(&be);
  rt.set_tick_program("(processes-step \"processes\")");
  rt.set_root(processes_doc(app, 800.0f, 224.0f)); // 100 x 14 cells
  std::string screen;
  const auto settle = [&](const std::function<bool()> &pred) {
    for (int f = 0; f < 1000; ++f) {
      screen = be.render_to_string(rt, 120, 30);
      rt.drain();
      if (pred())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  };
  ASSERT_TRUE(settle([&] { return int_at(app, "ui.processes.count") >= 1; })) << screen;
  // Twelve sleeping actions, started after the tick: the newest processes.
  for (int i = 0; i < 12; ++i)
    rt.run_program("(sleep 60)", [](const std::string &) {});
  const auto fit = [&] { return int_at(app, "ui.tree.processes_table.fit"); };
  ASSERT_TRUE(settle([&] {
    return int_at(app, "ui.processes.count") >= 13 && fit() > 0 &&
           screen.find(" more") != std::string::npos;
  })) << "count "
      << val(app, "ui.processes.count") << ", fit " << fit() << "\n"
      << screen;
  for (int f = 0; f < 5; ++f) // the line under the table drawn, the rows that fit measured again
    settle([] { return true; });
  // A click at (x, y), and the frame after it.
  const auto click_at = [&](int cx, int cy) {
    be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, cx, cy));
    be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, cx, cy));
    settle([] { return true; });
  };
  for (const char *h :
       {"application", "pid", "name", "status", "cpu", "steps", "waits on", "memory"})
    EXPECT_NE(screen.find(h), std::string::npos) << h << "\n" << screen;
  const int shown = std::min(fit(), int_at(app, "ui.processes.count"));
  EXPECT_GE(shown, 5) << screen;
  EXPECT_LT(shown, 13) << "fewer rows fit than there are\n" << screen;
  EXPECT_EQ(occurrences(screen, "[ Kill ]"), shown) << "a Kill a row that fits\n" << screen;
  const int total = int_at(app, "ui.processes.total");
  EXPECT_NE(screen.find("and " + std::to_string(total - shown) + " more"), std::string::npos)
      << "the rest counted under the table, " << total << " in all\n"
      << screen;

  // A click on the pid header sorts by it; another, descending.
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(screen, "pid", x, y)) << screen;
  click_at(x, y);
  EXPECT_EQ(val(app, "ui.processes.sort"), "pid");
  EXPECT_TRUE(settle([&] {
    const std::vector<int> v = processes_pids(app);
    return v.size() >= 13 && std::is_sorted(v.begin(), v.end());
  })) << screen;
  ASSERT_TRUE(find_cell(screen, "pid", x, y)) << screen;
  click_at(x, y);
  EXPECT_EQ(val(app, "ui.processes.sort"), "-pid");
  ASSERT_TRUE(settle([&] {
    const std::vector<int> v = processes_pids(app);
    return v.size() >= 13 && std::is_sorted(v.rbegin(), v.rend()) &&
           val(app, "ui.processes.0.name").rfind("action (sleep", 0) == 0 &&
           screen.find("pid \xE2\x96\xBC") != std::string::npos;
  })) << screen;

  // A click on the second row's application selects that row, by its pid.
  ASSERT_TRUE(find_nth(screen, "Procs", 1, x, y)) << screen; // each row's application
  const std::string second = val(app, "ui.processes.1.pid");
  click_at(x, y);
  EXPECT_EQ(val(app, "ui.processes.selected"), second) << screen;

  // The first row's Kill: the newest sleeping action is killed, the rest go on.
  const int newest = int_at(app, "ui.processes.0.pid");
  const int next = int_at(app, "ui.processes.1.pid");
  ASSERT_TRUE(find_cell(screen, "[ Kill ]", x, y)) << screen;
  click_at(x + 2, y);
  cvc::state_exec::async_scheduler &sched = app.exec_scheduler();
  EXPECT_TRUE(settle([&] {
    const std::optional<cvc::state_exec::process_info> info = sched.get_process_info(newest);
    return !info || info->status == cvc::state_exec::process_status::killed;
  })) << "pid "
      << newest << "\n"
      << screen;
  const std::optional<cvc::state_exec::process_info> other = sched.get_process_info(next);
  ASSERT_TRUE(other.has_value());
  EXPECT_FALSE(cvc::state_exec::is_finished(other->status)) << "the next row's process sleeps on";
}

// The same window drawn by tvision, whose desktop has the shared layout draw a window's body
// (render_window) in the cells it gives it: the headers, a Kill a row that fits, the rest counted.
TEST(AriadneTvision, TheProcessesWindowIsATableThatFillsItsHostedWindow) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!std::filesystem::exists(processes_ari()))
    GTEST_SKIP() << "component sources not found at " << processes_ari().string();
  cvc::app app;
  TvisionBackend be;
  Runtime rt(app, "ui");
  rt.set_backend(&be);
  rt.set_tick_program("(processes-step \"processes\")");
  rt.set_root(processes_doc(app, 800.0f, 192.0f));
  for (int i = 0; i < 12; ++i)
    rt.run_program("(sleep 60)", [](const std::string &) {});
  std::string body;
  const auto frame = [&] {
    be.render_to_string(rt, 120, 30); // the walk that collects the windows
    const TermRows rows = be.render_window("processes", 100, 12);
    body.clear();
    for (std::size_t y = 0; y < rows.size(); ++y)
      body += row_text(rows, y) + "\n";
    rt.drain();
  };
  const auto fit = [&] { return int_at(app, "ui.tree.processes_table.fit"); };
  bool ready = false;
  for (int f = 0; f < 1000 && !ready; ++f) {
    frame();
    ready = int_at(app, "ui.processes.count") >= 13 && fit() > 0 &&
            body.find(" more") != std::string::npos;
    if (!ready)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_TRUE(ready) << "count " << val(app, "ui.processes.count") << ", fit " << fit() << "\n"
                     << body;
  for (int f = 0; f < 3; ++f)
    frame();
  for (const char *h :
       {"application", "pid", "name", "status", "cpu", "steps", "waits on", "memory"})
    EXPECT_NE(body.find(h), std::string::npos) << h << "\n" << body;
  const int shown = std::min(fit(), int_at(app, "ui.processes.count"));
  EXPECT_GE(shown, 4) << body;
  EXPECT_LT(shown, 13) << body;
  EXPECT_EQ(occurrences(body, "[ Kill ]"), shown) << body;
  EXPECT_NE(body.find("and " + std::to_string(int_at(app, "ui.processes.total") - shown) + " more"),
            std::string::npos)
      << body;
  const std::size_t last = body.rfind(" more");
  EXPECT_EQ(std::count(body.begin() + static_cast<std::ptrdiff_t>(last), body.end(), '\n'), 1)
      << "the count on the window's last row\n"
      << body;
}

// ---- §10 tf_editor: the editor the core composes on a terminal --------------------------------

namespace {

// A small model with known nodes: colour at 0 / 0.5 / 1, opacity at 0 / 0.25 / 1, isocontour bone.
std::string tf_sample_model() {
  cvc::tf::model m;
  m.color = {{0.0, 0.f, 0.f, 0.f}, {0.5, 1.f, 0.f, 0.f}, {1.0, 1.f, 1.f, 1.f}};
  m.alpha = {{0.0, 0.f}, {0.25, 0.5f}, {1.0, 1.f}};
  cvc::tf::isocontour bone;
  bone.id = "bone";
  bone.at = 0.6;
  m.isocontours = {bone};
  m.normalize();
  return cvc::tf::to_string(m);
}

cvc::tf::model tf_model(cvc::app &app, const std::string &path) {
  cvc::tf::model m;
  EXPECT_TRUE(cvc::tf::from_string(val(app, path), m)) << val(app, path);
  return m;
}

} // namespace

TEST(AriadneFtxui, TfEditorComposesFromTerminalWidgets) {
  REQUIRE_FTXUI();
  Term t(group({tf_editor("Transfer", "tf")}));
  EXPECT_EQ(val(t.app, "tf"), cvc::tf::to_string(cvc::tf::model::default_model()))
      << "an empty key is seeded on the first walk";
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60; // a row or two per node: taller than the default screen
  t.draw();
  EXPECT_TRUE(t.shows("Transfer")) << t.screen;
  EXPECT_TRUE(t.shows("domain: 0 .. 1")) << t.screen;
  EXPECT_TRUE(t.shows("colour 1: at 0")) << t.screen;
  EXPECT_TRUE(t.shows("colour 2 ")) << t.screen;
  EXPECT_TRUE(t.shows("alpha 2 ")) << t.screen;
  EXPECT_TRUE(t.shows("iso bone ")) << t.screen;
  EXPECT_TRUE(t.shows("rgb: ")) << t.screen; // the terminal's own colour picker
  EXPECT_TRUE(t.shows("[ x ]")) << t.screen;
  EXPECT_TRUE(t.shows("[ + isocontour ]")) << t.screen;
  EXPECT_TRUE(t.shows("[ reset ]")) << t.screen;
  EXPECT_TRUE(t.shows("[x] histogram")) << t.screen; // the default layers
  EXPECT_TRUE(t.shows("[ ] contour tree")) << t.screen;
  EXPECT_EQ(val(t.app, "tf"), tf_sample_model()) << "drawing alone writes nothing";
}

TEST(AriadneFtxui, TfEditorMouseAndKeyEditsCommit) {
  REQUIRE_FTXUI();
  Term t(group({tf_editor("Transfer", "tf")}));
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60;
  t.draw();
  // Press and release at the far end of the isocontour's gauge: bone moves to the top of the
  // domain (no data range is published, so the domain is [0, 1]).
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "iso bone ", x, y)) << t.screen;
  const int gauge = x + 9; // the 20-cell gauge follows "iso bone "
  t.mouse(TermEvent::Mouse::Press, gauge + 19, y);
  t.draw();
  EXPECT_NEAR(tf_model(t.app, "tf").isocontours.at(0).at, 0.6, 1e-6)
      << "a held slider has not committed yet";
  t.mouse(TermEvent::Mouse::Release, gauge + 19, y);
  t.draw();
  cvc::tf::model m = tf_model(t.app, "tf");
  ASSERT_EQ(m.isocontours.size(), 1u);
  EXPECT_EQ(m.isocontours[0].id, "bone");
  const double dragged = m.isocontours[0].at;
  EXPECT_GT(dragged, 0.9) << t.screen;
  // The press focused the slider: Left steps it back by a hundredth of the domain, at once.
  t.key("Left");
  m = tf_model(t.app, "tf");
  ASSERT_EQ(m.isocontours.size(), 1u);
  EXPECT_NEAR(m.isocontours[0].at, dragged - 0.01, 1e-6);
  // A button edits the model too: one more isocontour.
  t.draw();
  ASSERT_TRUE(t.click("[ + isocontour ]")) << t.screen;
  EXPECT_EQ(tf_model(t.app, "tf").isocontours.size(), 2u);
}

// CV8c: with colour the editor is the core's picture (the zoom strip, the canvas, the axis) in
// half-blocks, and under it the rows the keyboard edits it with; the label printed once.
TEST(AriadneFtxui, TfEditorIsAPictureWithItsRowsUnder) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({tf_editor("Transfer", "tf")}), o);
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60;
  t.draw();
  int lx = 0, ly = 0, dx = 0, dy = 0;
  ASSERT_TRUE(find_cell(t.screen, "Transfer", lx, ly)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "domain: 0 .. 1", dx, dy)) << t.screen;
  EXPECT_EQ(t.screen.find("Transfer"), t.screen.rfind("Transfer")) << "the label once\n"
                                                                   << t.screen;
  // Between the label and the rows: the strip, ten rows of canvas (160 px) and the axis.
  EXPECT_GE(dy - ly, 12) << t.screen;
  int blocks = 0;
  for (std::size_t at = t.screen.find("\xe2\x96\x80"); at != std::string::npos;
       at = t.screen.find("\xe2\x96\x80", at + 1))
    ++blocks;
  EXPECT_GT(blocks, 100) << "the picture in half-blocks\n" << t.screen;
  for (const char *row : {"colour 2 ", "alpha 2 ", "iso bone ", "[ + isocontour ]", "[ reset ]"})
    EXPECT_TRUE(t.shows(row)) << row << "\n" << t.screen;
  EXPECT_EQ(val(t.app, "tf"), tf_sample_model()) << "drawing alone writes nothing";
}

// CV8c: a double press on the picture's canvas adds an opacity node there (two quick presses on
// different cells do not); Delete with the pointer over the canvas removes the node it selected,
// and with nothing selected the key is not the canvas's.
TEST(AriadneFtxui, TfEditorPictureTakesADoublePressAndDelete) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({tf_editor("Transfer", "tf")}), o);
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60;
  t.draw();
  int lx = 0, ly = 0;
  ASSERT_TRUE(find_cell(t.screen, "Transfer", lx, ly)) << t.screen;
  // A cell in the canvas's left third, half way down: empty canvas (the nodes are at 0, 0.25
  // and 1; the colour bars at 0, 0.5 and 1; bone at 0.6).
  const int x = lx + 4, y = ly + 6;
  const std::size_t before = tf_model(t.app, "tf").alpha.size();
  for (const int px : {x + 6, x}) {
    t.mouse(TermEvent::Mouse::Press, px, y);
    t.mouse(TermEvent::Mouse::Release, px, y);
    t.draw();
  }
  ASSERT_EQ(tf_model(t.app, "tf").alpha.size(), before) << "two cells: no double press";
  for (int k = 0; k < 2; ++k) {
    t.mouse(TermEvent::Mouse::Press, x, y);
    t.mouse(TermEvent::Mouse::Release, x, y);
    t.draw();
  }
  cvc::tf::model m = tf_model(t.app, "tf");
  ASSERT_EQ(m.alpha.size(), before + 1) << t.screen;
  // The added node is selected: Delete over the canvas removes it.
  t.mouse(TermEvent::Mouse::Move, x, y);
  t.draw();
  EXPECT_TRUE(t.key("Delete"));
  t.draw();
  EXPECT_EQ(tf_model(t.app, "tf").alpha.size(), before) << t.screen;
  EXPECT_FALSE(t.key("Delete")) << "nothing selected: the key goes on to the document";
}

// CV8c: with the focus on the main view (SH20: the application in front has the keys), Delete with
// the pointer resting on an editor in a window is not the editor's: it goes on, and the selected
// node stays. The window pressed again, it is the editor's.
TEST(AriadneFtxui, TfEditorPictureLeavesDeleteToTheFocusElsewhere) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({window("Colours", {tf_editor("Transfer", "tf")})}), o);
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60;
  t.draw();
  int lx = 0, ly = 0, wx = 0, wy = 0;
  ASSERT_TRUE(find_cell(t.screen, "Transfer", lx, ly)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "Colours", wx, wy)) << t.screen;
  const int x = lx + 4, y = ly + 6; // empty canvas, as above
  const std::size_t before = tf_model(t.app, "tf").alpha.size();
  for (int k = 0; k < 2; ++k) {
    t.mouse(TermEvent::Mouse::Press, x, y);
    t.mouse(TermEvent::Mouse::Release, x, y);
    t.draw();
  }
  ASSERT_EQ(tf_model(t.app, "tf").alpha.size(), before + 1) << t.screen;

  t.be.focus_main_view(); // as the Runtime does
  t.mouse(TermEvent::Mouse::Move, x, y);
  t.draw();
  for (const char *k : {"Delete", "Backspace"}) {
    EXPECT_FALSE(t.key(k)) << k;
    t.draw();
  }
  EXPECT_EQ(tf_model(t.app, "tf").alpha.size(), before + 1) << t.screen;

  t.mouse(TermEvent::Mouse::Press, wx, wy);
  t.mouse(TermEvent::Mouse::Release, wx, wy);
  t.mouse(TermEvent::Mouse::Move, x, y);
  t.draw();
  EXPECT_TRUE(t.key("Delete"));
  t.draw();
  EXPECT_EQ(tf_model(t.app, "tf").alpha.size(), before) << t.screen;
}

// CV8c: a document's tooltip on the editor, with options or without, is its picture's: it shows
// with the pointer on the canvas, not on the rows drawn under it.
TEST(AriadneFtxui, TfEditorTooltipIsItsPictures) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  for (const bool styled : {false, true}) {
    Widget w = tf_editor("Transfer", "tf");
    w.tooltip = "About this curve";
    if (styled)
      w.tooltip_spec.look.background = ItemColor{true, {0.0f, 0.0f, 1.0f}};
    Term t(group({w}), o);
    cvc::state::instance(t.app)("tf").value(tf_sample_model());
    t.height = 60;
    t.draw();
    EXPECT_EQ(t.be.tooltip(), "") << "nothing pointed at";
    int lx = 0, ly = 0, rx = 0, ry = 0;
    ASSERT_TRUE(find_cell(t.screen, "Transfer", lx, ly)) << t.screen;
    t.mouse(TermEvent::Mouse::Move, lx + 4, ly + 6); // empty canvas
    t.draw();
    EXPECT_EQ(t.be.tooltip(), "About this curve") << styled << "\n" << t.screen;
    EXPECT_EQ(t.be.tooltip_styled(), styled);
    // The last row's last item, a layer's checkbox.
    ASSERT_TRUE(find_cell(t.screen, "[ ] contour tree", rx, ry)) << t.screen;
    t.mouse(TermEvent::Mouse::Move, rx + 1, ry);
    t.draw();
    EXPECT_EQ(t.be.tooltip(), "") << styled << "\n" << t.screen;
    EXPECT_FALSE(t.be.tooltip_styled());
  }
}

// CV8c: without colour (NO_COLOR, a monochrome terminal) the editor stays the composed one: its
// rows and the preview's luminance ramp, no picture.
TEST(AriadneFtxui, TfEditorOnAMonochromeTerminalIsComposed) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Mono;
  Term t(group({tf_editor("Transfer", "tf")}), o);
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60;
  t.draw();
  EXPECT_TRUE(t.shows("Transfer")) << t.screen;
  EXPECT_TRUE(t.shows("domain: 0 .. 1")) << t.screen;
  EXPECT_TRUE(t.shows("iso bone ")) << t.screen;
  EXPECT_EQ(t.screen.find("\xe2\x96\x80"), std::string::npos) << "no half-blocks\n" << t.screen;
}

// A terminal without colour for pictures: a chart's text form (with colour it is a picture, CV8a;
// ariadne_canvas_test's AriadneCanvasTerminal cases).
FtxuiBackend::Options text_charts() {
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Mono;
  return o;
}

// chart: on a terminal without colour is the text chart: a heading with the axis, one sparkline
// per series binned on the shared x (a space where a column has no finite value), the newest value
// and the range, then the markers and the cursor. The golden is the window's whole body.
TEST(AriadneFtxui, ChartDrawsSparklinesMarkersAndTheCursor) {
  REQUIRE_FTXUI();
  Widget c = chart("Loss", "learn", {{"lr", "lr", ""}});
  c.log_y = "1";
  c.x_label = "step";
  c.cursor = "play.t";
  Term t(group({window("Learning", {c})}), text_charts());
  cvc::state &s = cvc::state::instance(t.app);
  s("learn.s.0.label").value("train");
  s("learn.s.0.x").value("0,1000,2000,3000,4000");
  s("learn.s.0.y").value("2.0,0.5,0.2,0.1,0.08");
  s("learn.s.1.label").value("held-out");
  s("learn.s.1.x").value("0,2000,4000");
  s("learn.s.1.y").value("2.1,,0.15");
  s("learn.m.0.x").value("3000");
  s("learn.m.0.kind").value("best");
  s("learn.m.0.label").value("held-out min");
  s("learn.m.1.x").value("1000");
  s("learn.m.1.kind").value("elbow");
  s("lr.x").value("0,2000,4000");
  s("lr.y").value("0.01,0.01,0.001");
  s("play.t").value("2500");
  t.width = 72;
  t.height = 12;
  t.draw();
  // The rows between the window's side borders, trailing spaces trimmed.
  const std::string bar = "\xE2\x94\x82"; // U+2502, the box's side
  std::vector<std::string> body;
  std::size_t start = 0;
  while (start < t.screen.size()) {
    const std::size_t nl = std::min(t.screen.find('\n', start), t.screen.size());
    const std::string line = t.screen.substr(start, nl - start);
    const std::size_t a = line.find(bar), z = line.rfind(bar);
    if (a != std::string::npos && z > a) {
      std::string row = line.substr(a + bar.size(), z - a - bar.size());
      row.erase(row.find_last_not_of(' ') + 1);
      body.push_back(row);
    }
    start = nl + 1;
  }
  // Each sparkline's 32 columns span step 0..4000 on a log axis from 0.001 to 2.1: train's five
  // points at columns 0, 8, 16, 24 and 31; held-out's gap at 2000 a blank column 16.
  const std::vector<std::string> golden = {
      "Loss (log y; step 0..4000)",
      "train:    [#       *       +       =      =] 0.08 (0.08..2)",
      "held-out: [#                              +] 0.15 (0.15..2.1)",
      "lr:       [-               -              _] 0.001 (0.001..0.01)",
      "best: x=3000 held-out min",
      "elbow: x=1000",
      "cursor: x=2500",
  };
  EXPECT_EQ(body, golden) << t.screen;
}

// chart: with x_time: on a terminal without colour: the heading is the time range rather than
// numbers, and the cursor a time. FTXUI's window body, then tvision's (the same text chart, in a
// hosted window).
namespace {
Widget time_chart() {
  Widget c = chart("Requests a second", "", {{"rps", "all", ""}});
  c.x_time = "utc";
  c.cursor = "play.t";
  return c;
}
void seed_time_chart(cvc::app &app) {
  cvc::state &s = cvc::state::instance(app);
  // 2026-12-08 14:00, 14:30 and 15:00 UTC.
  s("rps.x").value("1796738400,1796740200,1796742000");
  s("rps.y").value("1,2,3");
  s("play.t").value("1796741100");
}
const std::vector<std::string> kTimeChartBody = {
    "Requests a second (14:00..15:00 UTC)",
    "all: [_               =              #] 3 (1..3)",
    "cursor: Dec 08 14:45 UTC",
};
} // namespace

TEST(AriadneFtxui, ChartOnATimeAxisPrintsTimes) {
  REQUIRE_FTXUI();
  Term t(group({window("Traffic", {time_chart()})}), text_charts());
  seed_time_chart(t.app);
  t.width = 60;
  t.height = 8;
  t.draw();
  const std::string bar = "\xE2\x94\x82";
  std::vector<std::string> body;
  std::size_t start = 0;
  while (start < t.screen.size()) {
    const std::size_t nl = std::min(t.screen.find('\n', start), t.screen.size());
    const std::string line = t.screen.substr(start, nl - start);
    const std::size_t a = line.find(bar), z = line.rfind(bar);
    if (a != std::string::npos && z > a) {
      std::string row = line.substr(a + bar.size(), z - a - bar.size());
      row.erase(row.find_last_not_of(' ') + 1);
      if (!row.empty())
        body.push_back(row);
    }
    start = nl + 1;
  }
  EXPECT_EQ(body, kTimeChartBody) << t.screen;
}

TEST(AriadneTvision, ChartOnATimeAxisPrintsTimes) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  cvc::app app;
  TvisionBackend be(text_charts());
  Runtime rt(app, "");
  rt.set_backend(&be);
  seed_time_chart(app);
  rt.set_root(group({window("Traffic", {time_chart()})}));
  be.render_to_string(rt, 60, 10);
  const TermRows rows = be.render_window("Traffic", 58, 6);
  std::vector<std::string> body;
  for (std::size_t y = 0; y < rows.size(); ++y) {
    std::string row = row_text(rows, y);
    row.erase(row.find_last_not_of(' ') + 1);
    if (!row.empty())
      body.push_back(row);
  }
  EXPECT_EQ(body, kTimeChartBody);
}

// A chart and a plot per host under repeat:, each titled with an expression ({i} filled in first)
// worked out each frame (docs/ARIADNE.md §4), on a terminal without colour: each chart's heading
// is its host's name, each plot's label its name and "tx". FTXUI's window body, then tvision's.
namespace {
Widget host_charts() {
  Widget c = chart(R"((state-get "hosts.{i}.name"))", "", {{"hosts.{i}.rx", "rx", ""}});
  c.repeat = "2";
  Widget p = plot(R"((string.join (list (state-get "hosts.{i}.name") "tx") " "))", "hosts.{i}.tx");
  p.repeat = "2";
  return group({std::move(c), std::move(p)});
}
void seed_host_charts(cvc::app &app) {
  cvc::state &s = cvc::state::instance(app);
  s("hosts.0.name").value("web01");
  s("hosts.0.rx").value("1,2,3");
  s("hosts.0.tx").value("1,3");
  s("hosts.1.name").value("web02");
  s("hosts.1.rx").value("4,5");
  s("hosts.1.tx").value("2,4");
}
const std::vector<std::string> kHostChartsBody = {
    "web01 (x 0..2)",          "rx: [_               =              #] 3 (1..3)",
    "web02 (x 0..1)",          "rx: [_                              #] 5 (4..5)",
    "web01 tx: [ #] 3 (1..3)", "web02 tx: [ #] 4 (2..4)",
};
} // namespace

TEST(AriadneFtxui, ChartAndPlotTitlesAreComputed) {
  REQUIRE_FTXUI();
  Term t(group({window("Hosts", {host_charts()})}), text_charts());
  seed_host_charts(t.app);
  t.width = 60;
  t.height = 10;
  t.draw();
  const std::string bar = "\xE2\x94\x82";
  std::vector<std::string> body;
  std::size_t start = 0;
  while (start < t.screen.size()) {
    const std::size_t nl = std::min(t.screen.find('\n', start), t.screen.size());
    const std::string line = t.screen.substr(start, nl - start);
    const std::size_t a = line.find(bar), z = line.rfind(bar);
    if (a != std::string::npos && z > a) {
      std::string row = line.substr(a + bar.size(), z - a - bar.size());
      row.erase(row.find_last_not_of(' ') + 1);
      if (!row.empty())
        body.push_back(row);
    }
    start = nl + 1;
  }
  EXPECT_EQ(body, kHostChartsBody) << t.screen;
  // A new name is the next frame's title.
  cvc::state::instance(t.app)("hosts.1.name").value("web03");
  t.draw();
  EXPECT_NE(t.screen.find("web03 (x 0..1)"), std::string::npos) << t.screen;
  EXPECT_NE(t.screen.find("web03 tx:"), std::string::npos) << t.screen;
  EXPECT_EQ(t.screen.find("web02"), std::string::npos) << t.screen;
}

TEST(AriadneTvision, ChartAndPlotTitlesAreComputed) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  cvc::app app;
  TvisionBackend be(text_charts());
  Runtime rt(app, "");
  rt.set_backend(&be);
  seed_host_charts(app);
  rt.set_root(group({window("Hosts", {host_charts()})}));
  be.render_to_string(rt, 60, 12);
  const TermRows rows = be.render_window("Hosts", 58, 8);
  std::vector<std::string> body;
  for (std::size_t y = 0; y < rows.size(); ++y) {
    std::string row = row_text(rows, y);
    row.erase(row.find_last_not_of(' ') + 1);
    if (!row.empty())
      body.push_back(row);
  }
  EXPECT_EQ(body, kHostChartsBody);
}

// chart: with an x window (x_span:) on a terminal without colour: the heading is the window's
// range, and the sparkline holds only the samples in it, at the window's scale. Samples every 5
// minutes from 14:00 to 15:00 UTC, the last half hour shown. FTXUI's window body, then tvision's.
namespace {
Widget window_chart() {
  Widget c = chart("Requests", "", {{"rps", "all", ""}});
  c.x_time = "utc";
  c.x_span = "1800";
  return c;
}
void seed_window_chart(cvc::app &app) {
  std::string xs, ys;
  for (int k = 0; k <= 12; ++k) {
    xs += (k ? "," : "") + std::to_string(1796738400 + 300 * k);
    ys += (k ? "," : "") + std::to_string(k);
  }
  cvc::state &s = cvc::state::instance(app);
  s("rps.x").value(xs);
  s("rps.y").value(ys);
}
const std::vector<std::string> kWindowChartBody = {
    "Requests (14:30..15:00 UTC)",
    "all: [_    .    -     =    +    *    #] 12 (6..12)",
};
} // namespace

TEST(AriadneFtxui, ChartWithAnXWindowPrintsItsRange) {
  REQUIRE_FTXUI();
  Term t(group({window("Traffic", {window_chart()})}), text_charts());
  seed_window_chart(t.app);
  t.width = 60;
  t.height = 6;
  t.draw();
  const std::string bar = "\xE2\x94\x82";
  std::vector<std::string> body;
  std::size_t start = 0;
  while (start < t.screen.size()) {
    const std::size_t nl = std::min(t.screen.find('\n', start), t.screen.size());
    const std::string line = t.screen.substr(start, nl - start);
    const std::size_t a = line.find(bar), z = line.rfind(bar);
    if (a != std::string::npos && z > a) {
      std::string row = line.substr(a + bar.size(), z - a - bar.size());
      row.erase(row.find_last_not_of(' ') + 1);
      if (!row.empty())
        body.push_back(row);
    }
    start = nl + 1;
  }
  EXPECT_EQ(body, kWindowChartBody) << t.screen;
}

TEST(AriadneTvision, ChartWithAnXWindowPrintsItsRange) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  cvc::app app;
  TvisionBackend be(text_charts());
  Runtime rt(app, "");
  rt.set_backend(&be);
  seed_window_chart(app);
  rt.set_root(group({window("Traffic", {window_chart()})}));
  be.render_to_string(rt, 60, 8);
  const TermRows rows = be.render_window("Traffic", 58, 4);
  std::vector<std::string> body;
  for (std::size_t y = 0; y < rows.size(); ++y) {
    std::string row = row_text(rows, y);
    row.erase(row.find_last_not_of(' ') + 1);
    if (!row.empty())
      body.push_back(row);
  }
  EXPECT_EQ(body, kWindowChartBody);
}

// x_zoom in a terminal with colour: the wheel over the chart's picture zooms its window, and the
// window it is in does not scroll (TOP stays in view); without x_zoom the same wheel scrolls the
// window. A drag pans the window (its view's hi set); a double-click follows again (hi empty).
namespace {
Widget zoom_window(bool zoom) {
  Widget c = chart("C", "p");
  c.x_span = "40";
  c.x_view = "view";
  c.x_zoom = zoom;
  c.plot_height = 96.0; // 6 rows
  std::vector<Widget> rows{text("TOP"), c};
  for (int i = 0; i < 10; ++i)
    rows.push_back(text("r" + std::to_string(i)));
  Widget w = window("Feed", rows);
  w.size.w = Extent{Unit::Px, 480}; // 60 columns
  w.size.h = Extent{Unit::Px, 192}; // 12 rows: 10 of content
  return w;
}
FtxuiBackend::Options picture_charts() {
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
  return o;
}
void seed_zoom(cvc::app &app) {
  cvc::state &s = cvc::state::instance(app);
  s("p.s.0.x").value("0,10,20,30,40,50,60,70,80,90,100");
  s("p.s.0.y").value("0,1,2,3,4,5,6,7,8,9,10");
}
} // namespace

TEST(AriadneFtxui, TheWheelZoomsAnXZoomChartNotItsWindow) {
  REQUIRE_FTXUI();
  Term t(group({zoom_window(true)}), picture_charts());
  seed_zoom(t.app);
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "TOP", x, y)) << t.screen;
  const int px = x + 30, py = y + 4; // within the plot
  t.mouse(TermEvent::Mouse::WheelUp, px, py);
  t.draw();
  EXPECT_EQ(cvc::state::instance(t.app)("view.span").value(), "32") << t.screen;
  EXPECT_TRUE(t.shows("TOP")) << "the window did not scroll\n" << t.screen;

  // A drag to the right: older x, held.
  t.mouse(TermEvent::Mouse::Press, px, py);
  t.mouse(TermEvent::Mouse::Move, px + 8, py);
  t.mouse(TermEvent::Mouse::Release, px + 8, py);
  t.draw();
  const std::string hi = cvc::state::instance(t.app)("view.hi").value();
  ASSERT_FALSE(hi.empty()) << t.screen;
  EXPECT_LT(std::stod(hi), 100.0);
  // A double-click: following again.
  for (int k = 0; k < 2; ++k) {
    t.mouse(TermEvent::Mouse::Press, px, py);
    t.mouse(TermEvent::Mouse::Release, px, py);
  }
  t.draw();
  EXPECT_EQ(cvc::state::instance(t.app)("view.hi").value(), "") << t.screen;

  Term n(group({zoom_window(false)}), picture_charts());
  seed_zoom(n.app);
  n.draw();
  ASSERT_TRUE(find_cell(n.screen, "TOP", x, y)) << n.screen;
  n.mouse(TermEvent::Mouse::WheelDown, x + 30, y + 4);
  n.draw();
  EXPECT_EQ(cvc::state::instance(n.app)("view.span").value(), "");
  EXPECT_FALSE(n.shows("TOP")) << "without x_zoom the wheel scrolls the window\n" << n.screen;
}

// An overview (a range selector) on a terminal without colour: one line, its brush's range of the
// data's, above the chart sharing its x_view. FTXUI's window body, then tvision's. In colour, a
// drag on the brush moves it: the view's hi set, the window held.
namespace {
std::vector<Widget> overview_and_chart() {
  Widget o = chart("Overview", "", {{"rps", "all", ""}});
  o.x_time = "utc";
  o.x_span = "1800";
  o.x_view = "view";
  o.overview = true;
  o.plot_height = 48.0;
  Widget c = window_chart();
  c.x_view = "view";
  return {o, c};
}
const std::vector<std::string> kOverviewBody = {
    "Overview: 14:30..15:00 UTC of 14:00..15:00 UTC",
    "Requests (14:30..15:00 UTC)",
    "all: [_    .    -     =    +    *    #] 12 (6..12)",
};
} // namespace

TEST(AriadneFtxui, AnOverviewIsALineAboveItsChart) {
  REQUIRE_FTXUI();
  Term t(group({window("Traffic", overview_and_chart())}), text_charts());
  seed_window_chart(t.app);
  t.width = 60;
  t.height = 7;
  t.draw();
  const std::string bar = "\xE2\x94\x82";
  std::vector<std::string> body;
  std::size_t start = 0;
  while (start < t.screen.size()) {
    const std::size_t nl = std::min(t.screen.find('\n', start), t.screen.size());
    const std::string line = t.screen.substr(start, nl - start);
    const std::size_t a = line.find(bar), z = line.rfind(bar);
    if (a != std::string::npos && z > a) {
      std::string row = line.substr(a + bar.size(), z - a - bar.size());
      row.erase(row.find_last_not_of(' ') + 1);
      if (!row.empty())
        body.push_back(row);
    }
    start = nl + 1;
  }
  EXPECT_EQ(body, kOverviewBody) << t.screen;
}

TEST(AriadneTvision, AnOverviewIsALineAboveItsChart) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  cvc::app app;
  TvisionBackend be(text_charts());
  Runtime rt(app, "");
  rt.set_backend(&be);
  seed_window_chart(app);
  rt.set_root(group({window("Traffic", overview_and_chart())}));
  be.render_to_string(rt, 60, 9);
  const TermRows rows = be.render_window("Traffic", 58, 5);
  std::vector<std::string> body;
  for (std::size_t y = 0; y < rows.size(); ++y) {
    std::string row = row_text(rows, y);
    row.erase(row.find_last_not_of(' ') + 1);
    if (!row.empty())
      body.push_back(row);
  }
  EXPECT_EQ(body, kOverviewBody);
}

TEST(AriadneFtxui, AnOverviewsBrushTakesADrag) {
  REQUIRE_FTXUI();
  Widget w = window("Traffic", overview_and_chart());
  w.size.w = Extent{Unit::Px, 480}; // 60 columns
  Term t(group({w}), picture_charts());
  seed_window_chart(t.app);
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "Overview", x, y)) << t.screen;
  // The brush covers the right half of the strip (14:30..15:00 of 14:00..15:00): press in it, two
  // rows down, and drag it left.
  const int bx = x + 44, by = y + 1;
  t.mouse(TermEvent::Mouse::Press, bx, by);
  t.mouse(TermEvent::Mouse::Move, bx - 12, by);
  t.mouse(TermEvent::Mouse::Release, bx - 12, by);
  t.draw();
  cvc::state &s = cvc::state::instance(t.app);
  const std::string hi = s("view.hi").value();
  ASSERT_FALSE(hi.empty()) << t.screen;
  EXPECT_LT(std::stod(hi), 1796742000.0) << "held before 15:00";
  EXPECT_EQ(s("view.span").value(), "1800");
}

// settings: on a terminal is the default editor, a flat list of the backend's own widgets: each
// group a "[title]" line (a "reset all" while a key under it can be reset), each key its editor
// labelled with its path under the root, a reset beside a changed one. The golden is the
// window's whole body.
TEST(AriadneFtxui, SettingsDrawsAFlatList) {
  REQUIRE_FTXUI();
  Widget ed = settings("", "cfg");
  ed.settings_groups = {{"nav", "Navigation", "", false}};
  Term t(group({window("Tuning", {ed})}));
  cvc::state &s = cvc::state::instance(t.app);
  s("cfg.nav.vmax").value("10");
  s("cfg.nav.vmax").property("unit", "m/s").property("min", "0").property("max", "40");
  s("cfg.nav.on").value("1");
  s("cfg.nav.on").property("min", "0").property("max", "1");
  s("cfg.nav.mode").value("b");
  s("cfg.nav.mode").property("choices", "a,b,c");
  s("cfg.world.seed").value("7");
  s("cfg.world.seed").property("min", "0").property("max", "99");
  s("cfg.name").value("alpha");
  s("cfg.speed").value("3");
  s("cfg.speed").property("access", "telemetry").property("unit", "m/s");
  t.width = 60;
  t.height = 16;
  t.draw();
  s("cfg.nav.vmax").value("12.5");
  t.draw();
  // The rows between the window's side borders, trailing spaces trimmed.
  const std::string bar = "\xE2\x94\x82"; // U+2502, the box's side
  std::vector<std::string> body;
  std::size_t start = 0;
  while (start < t.screen.size()) {
    const std::size_t nl = std::min(t.screen.find('\n', start), t.screen.size());
    const std::string line = t.screen.substr(start, nl - start);
    const std::size_t a = line.find(bar), z = line.rfind(bar);
    if (a != std::string::npos && z > a) {
      std::string row = line.substr(a + bar.size(), z - a - bar.size());
      // A slider's last, partly filled cell (U+2589..U+258F) is a space where the terminal font
      // has no partial blocks (Windows): read it as one everywhere.
      for (std::size_t at = row.find("\xE2\x96"); at != std::string::npos;
           at = row.find("\xE2\x96", at + 1))
        if (at + 2 < row.size() && static_cast<unsigned char>(row[at + 2]) >= 0x89 &&
            static_cast<unsigned char>(row[at + 2]) <= 0x8F)
          row.replace(at, 3, " ");
      row.erase(row.find_last_not_of(' ') + 1);
      body.push_back(row);
    }
    start = nl + 1;
  }
  // Keys first, then the groups (Navigation by its title, then world by its path); the slider's
  // bar is its value over its range, 12.5 of 0..40 in 6 full cells.
  const std::string full = "\xE2\x96\x88"; // U+2588, a slider's filled cell
  const std::vector<std::string> golden = {
      "name: [alpha]",
      "speed: 3 m/s",
      "[Navigation]",
      "[ reset all ]",
      "nav.mode: < b >",
      "[x] nav.on",
      "nav.vmax " + full + full + full + full + full + full + "               12.5 m/s",
      "[ reset ]",
      "[world]",
      "world.seed " + full + "                    7",
  };
  EXPECT_EQ(body, golden) << t.screen;

  // Its widgets edit the keys: a key's reset puts back the value first shown, a checkbox flips.
  ASSERT_TRUE(t.click("[ reset ]")) << t.screen;
  EXPECT_EQ(s("cfg.nav.vmax").value(), "10");
  EXPECT_FALSE(t.shows("reset")) << "nothing left to reset\n" << t.screen;
  ASSERT_TRUE(t.click("[x] nav.on")) << t.screen;
  EXPECT_EQ(s("cfg.nav.on").value(), "0");
}

// ---- §5.20 rich text in a terminal ---------------------------------------------------------

namespace {

Widget rich(std::vector<TextRunSpec> runs) {
  Widget p = text("");
  p.has_runs = true;
  p.runs = std::move(runs);
  return p;
}
// A window `cols` cells wide (the backend's 8 px a cell).
Widget window_cols(const char *title, int cols, std::vector<Widget> kids) {
  Widget w = window(title, std::move(kids));
  w.id = title;
  w.size.w = Extent{Unit::Px, 8.0f * static_cast<float>(cols)};
  return w;
}

} // namespace

TEST(AriadneFtxui, RichTextWrapsInItsWindowAndStylesItsCells) {
  REQUIRE_FTXUI();
  Widget p = rich({TextRunSpec{"Plain words then "}, TextRunSpec{"bold", "bold"},
                   TextRunSpec{" and "}, TextRunSpec{"slanted", "italic"}, TextRunSpec{" with "},
                   TextRunSpec{"a link here", "", "/post/1"}, TextRunSpec{" end."}});
  Term t(group({window_cols("Post", 30, {p})})); // 28 cells inside its frame
  EXPECT_TRUE(t.be.capabilities().rich_text);
  EXPECT_TRUE(t.shows("Plain words then bold and")) << t.screen;
  EXPECT_TRUE(t.shows("slanted with a link here")) << t.screen;
  EXPECT_TRUE(t.shows("end.")) << t.screen;
  EXPECT_FALSE(t.shows("and slanted")) << "it wrapped at the window's inside\n" << t.screen;
  const std::string ansi = t.be.render_to_string(t.rt, t.width, t.height, true);
  EXPECT_NE(ansi.find("\x1b[1m"), std::string::npos) << "bold";
  EXPECT_NE(ansi.find("\x1b[3m"), std::string::npos) << "italic";
  EXPECT_NE(ansi.find("\x1b[4m"), std::string::npos) << "the link, underlined";
}

TEST(AriadneFtxui, RichTextLinksAreTabStopsAndEnterActivatesThem) {
  REQUIRE_FTXUI();
  Widget p = rich({TextRunSpec{"by "}, TextRunSpec{"@bob", "", "/user/bob"}, TextRunSpec{" in "},
                   TextRunSpec{"#cats", "", "/tag/cats", "", "Posts tagged cats"}});
  p.on_link = "(state-set \"opened\" (get-attr event \"href\"))";
  Term t(group({window_cols("W", 40, {p, button("After", "(state-set \"after\" \"1\")")})}));
  const auto settle = [&] {
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
    t.draw();
  };
  t.key("Tab");
  t.draw();
  EXPECT_TRUE(t.shows("/user/bob")) << "the focused link's href, on the tooltip line\n" << t.screen;
  EXPECT_NE(t.be.render_to_string(t.rt, t.width, t.height, true).find("\x1b[7m"), std::string::npos)
      << "the focused link is inverted";
  t.key("Return");
  settle();
  EXPECT_EQ(val(t.app, "opened"), "/user/bob");
  t.key("Tab");
  t.draw();
  EXPECT_TRUE(t.shows("Posts tagged cats")) << "a link's tooltip: before its href\n" << t.screen;
  t.key("Return");
  settle();
  EXPECT_EQ(val(t.app, "opened"), "/tag/cats");
  t.key("Tab"); // past the links, to the button
  t.key("Return");
  settle();
  EXPECT_EQ(val(t.app, "after"), "1");
  EXPECT_EQ(val(t.app, "opened"), "/tag/cats");
}

TEST(AriadneFtxui, RichTextALinkThatWrapsIsTheLinksOnEachLineAndTheRestIsTheCards) {
  REQUIRE_FTXUI();
  Widget p = rich({TextRunSpec{"Some text before "},
                   TextRunSpec{"a link that wraps", "", "/post/9"}, TextRunSpec{" and after."}});
  p.on_link = "(state-set \"hit\" (get-attr event \"href\"))";
  Widget card = group({p});
  card.on_click = "(state-set \"hit\" \"card\")";
  // 28 cells inside the frame, 27 beside the card's gutter.
  Term t(group({window_cols("Feed", 30, {card})}));
  ASSERT_TRUE(t.shows("Some text before a link")) << t.screen;
  ASSERT_TRUE(t.shows("that wraps and after.")) << t.screen;
  const auto clicked = [&](const char *where) {
    cvc::state::instance(t.app)("hit").value(std::string());
    EXPECT_TRUE(t.click(where)) << where << "\n" << t.screen;
    for (int i = 0; i < 50; ++i)
      t.rt.drain();
    t.draw();
    return val(t.app, "hit");
  };
  EXPECT_EQ(clicked("link"), "/post/9");
  EXPECT_EQ(clicked("wraps"), "/post/9") << "the link's second line is the link too";
  EXPECT_EQ(clicked("before"), "card");
  EXPECT_EQ(clicked("after."), "card");
}

TEST(AriadneFtxui, RichTextMaxLinesEndsInAnEllipsis) {
  REQUIRE_FTXUI();
  Widget p = rich({TextRunSpec{"one two three four five six seven eight nine ten eleven"}});
  p.text_max_lines = 2;
  Term t(group({window_cols("W", 20, {p, text("below")})}));
  const std::string dots = t.be.unicode_glyphs() ? "\xE2\x80\xA6" : "...";
  EXPECT_TRUE(t.shows("one two three four")) << t.screen;
  EXPECT_TRUE(t.shows(dots)) << t.screen;
  EXPECT_FALSE(t.shows("eleven")) << t.screen;
  EXPECT_TRUE(t.shows("below")) << t.screen;
}

TEST(AriadneFtxuiHosted, RichTextStylesItsCellsAndItsLinksTakeTheKeys) {
  REQUIRE_FTXUI();
  Widget p = rich({TextRunSpec{"so "}, TextRunSpec{"bold", "bold"}, TextRunSpec{" see "},
                   TextRunSpec{"this", "", "/post/3"}});
  p.on_link = "(state-set \"opened\" (get-attr event \"href\"))";
  Widget w = window("W", {p});
  w.id = "w";
  Term t(group({w}), hosted_opts());
  TermRows rows = t.be.render_window("w", 30, 3);
  ASSERT_FALSE(rows.empty());
  const std::string line = row_text(rows, 0);
  ASSERT_EQ(line.substr(0, 16), "so bold see this") << line;
  EXPECT_TRUE(rows[0][3].bold);        // "bold"
  EXPECT_FALSE(rows[0][0].bold);       // "so"
  EXPECT_TRUE(rows[0][12].underlined); // "this"
  EXPECT_FALSE(rows[0][8].underlined);
  EXPECT_TRUE(t.be.feed_window(t.rt, "w", TermEvent::key_event("Tab")));
  EXPECT_TRUE(t.be.feed_window(t.rt, "w", TermEvent::key_event("Return")));
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "opened"), "/post/3");
  // A click on its cells, in the window's own coordinates.
  cvc::state::instance(t.app)("opened").value(std::string());
  t.draw();
  rows = t.be.render_window("w", 30, 3);
  t.be.feed_window(t.rt, "w", TermEvent::mouse_event(TermEvent::Mouse::Press, 13, 0));
  t.be.feed_window(t.rt, "w", TermEvent::mouse_event(TermEvent::Mouse::Release, 13, 0));
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "opened"), "/post/3");
}

// CV9 (docs/roadmap/ARIADNE_CANVAS.md 13.3): a cell a grapheme cluster. An accented e is one
// cell with its accent; a family joined by ZWJ is one emoji two cells wide, the next character
// after both; a bidi override draws nothing; a malformed byte is U+FFFD. The tvision desktop
// draws these cells (it is the hosted backend), so this holds for it too.
TEST(AriadneFtxuiHosted, RichTextCellsAreGraphemeClusters) {
  REQUIRE_FTXUI();
  const std::string acute = "e\xCC\x81";
  const std::string family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D"
                             "\xF0\x9F\x91\xA7";
  const std::string rlo = "\xE2\x80\xAE", bad = "\xFF"; // a bidi override, a malformed byte
  for (const bool tv : {false, true}) {
    cvc::app app;
    std::unique_ptr<FtxuiBackend> be;
    if (tv)
      be = std::make_unique<TvisionBackend>();
    else
      be = std::make_unique<FtxuiBackend>(hosted_opts());
    Runtime rt(app, "");
    rt.set_backend(be.get());
    Widget p = rich({TextRunSpec{"a" + acute + "b" + family + "c" + rlo + "d" + bad + "f"}});
    Widget w = window("W", {p});
    w.id = "w";
    rt.set_root(group({w}));
    be->render_to_string(rt, 40, 6);
    const TermRows rows = be->render_window("w", 20, 2);
    ASSERT_FALSE(rows.empty()) << tv;
    const std::vector<TermCell> &r = rows[0];
    ASSERT_GE(r.size(), 9u);
    EXPECT_EQ(r[0].ch, "a") << tv;
    EXPECT_EQ(r[1].ch, acute) << tv;
    EXPECT_EQ(r[2].ch, "b") << tv;
    EXPECT_EQ(r[3].ch, family) << tv;
    EXPECT_EQ(r[4].ch, "") << "the cell the emoji spills into, " << tv;
    EXPECT_EQ(r[5].ch, "c") << tv;
    EXPECT_EQ(r[6].ch, "d") << "no override between c and d, " << tv;
    EXPECT_EQ(r[7].ch, "\xEF\xBF\xBD") << tv;
    EXPECT_EQ(r[8].ch, "f") << tv;
  }
}

namespace {

// TERM set to `value` while it lives (unicode_glyphs reads it: "dumb" draws "..." for "…").
class ScopedTerm {
public:
  explicit ScopedTerm(const char *value) {
    if (const char *t = std::getenv("TERM")) {
      had_ = true;
      old_ = t;
    }
    set(value);
  }
  ~ScopedTerm() { had_ ? set(old_.c_str()) : set(nullptr); }

private:
  static void set(const char *v) {
#ifdef _WIN32
    _putenv_s("TERM", v ? v : "");
#else
    if (v)
      setenv("TERM", v, 1);
    else
      unsetenv("TERM");
#endif
  }
  bool had_ = false;
  std::string old_;
};

// A window body's cells as a golden holds them: each row's text, '|' where the body ends, and
// under it the row's styles, a hex digit a cell (bold 1, italic 2, underlined 4, a background 8;
// '.' none), the cells a wide glyph spills into included. An empty cell is a space in the text,
// unless a wide glyph before it spills into it.
std::string golden_rows(const TermRows &rows) {
  std::string out;
  for (const std::vector<TermCell> &row : rows) {
    std::string text, style;
    int spill = 0; // cells still owed to the glyph before
    for (const TermCell &c : row) {
      if (!c.ch.empty()) {
        text += c.ch;
        spill = std::max(0, cvc::text::grapheme_width(c.ch) - 1);
      } else if (spill > 0) {
        --spill;
      } else {
        text += ' ';
      }
      const int bits =
          (c.bold ? 1 : 0) | (c.italic ? 2 : 0) | (c.underlined ? 4 : 0) | (c.bg.empty() ? 0 : 8);
      style += bits == 0 ? '.' : "0123456789abcdef"[bits];
    }
    out += text + "|\n" + style + "\n";
  }
  return out;
}

std::filesystem::path conformance_dir() {
  return std::filesystem::path(CVC_EXAMPLES_DIR) / ".." / "src" / "ari" / "tests";
}

} // namespace

// A chart's cursor and markers on a terminal of ASCII (ariadne_canvas_test has the others'): '|'
// the cursor's and the best marker's, 'v' the cursor's handle, ':' an elbow's, '.' a plateau's.
TEST(AriadneTvision, AChartsRulesInAscii) {
  REQUIRE_FTXUI();
  const ScopedTerm term("dumb");
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  cvc::app app;
  TvisionBackend be(o);
  Runtime rt(app, "");
  rt.set_backend(&be);
  cvc::state &s = cvc::state::instance(app);
  s("learn.s.0.label").value("train");
  s("learn.s.0.x").value("0,1000,2000,3000,4000");
  s("learn.s.0.y").value("2,0.5,0.2,0.1,0.08");
  const char *const kind[] = {"best", "elbow", "plateau"}, *const x[] = {"3000", "800", "3500"};
  for (int i = 0; i < 3; ++i) {
    s("learn.m." + std::to_string(i) + ".x").value(x[i]);
    s("learn.m." + std::to_string(i) + ".kind").value(kind[i]);
  }
  s("play").value("2500");
  Widget c = chart("Loss", "learn");
  c.cursor = "play";
  rt.set_root(group({window("W", {c})}));
  be.render_to_string(rt, 80, 20);
  be.render_window("W", 72, 16);
  be.render_to_string(rt, 80, 20);
  const TermRows rows = be.render_window("W", 72, 16);
  // Each glyph's cells in the terminal's own colours, and the column its last one is in.
  std::map<std::string, int> cells;
  std::map<std::string, std::size_t> column;
  std::string screen;
  for (std::size_t y = 0; y < rows.size(); ++y) {
    screen += row_text(rows, y) + "\n";
    for (std::size_t k = 0; k < rows[y].size(); ++k)
      if ((rows[y][k].fg + rows[y][k].bg).empty()) {
        ++cells[rows[y][k].ch];
        column[rows[y][k].ch] = k;
      }
  }
  EXPECT_EQ(cells["v"], 1) << screen;
  EXPECT_GE(cells["|"], 12) << screen;
  EXPECT_GE(cells[":"], 6) << screen;
  EXPECT_GE(cells["."], 6) << screen;
  EXPECT_LT(column[":"], column["v"]) << screen;
  EXPECT_LT(column["v"], column["|"]) << screen;
  EXPECT_LT(column["|"], column["."]) << screen;
  for (const char *uni : {"\xE2\x94\x82", "\xE2\x95\x8E", "\xE2\x94\x8A", "\xE2\x96\xBC"})
    EXPECT_EQ(cells[uni], 0) << screen;
}

// CV9 (docs/roadmap/ARIADNE_CANVAS.md 13.3): the rich text conformance document on the tvision
// desktop. Its window's body is the cells tvision's window draws (render_window, which its
// ContentView blits), compared whole, styles and all, with rich_text_conformance.tvision.txt
// (CVC_UPDATE_GOLDEN=1 writes it); then its links, reached by Tab and taken by Enter.
TEST(AriadneTvision, RichTextConformance) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const ScopedTerm term("xterm-256color");
  const std::filesystem::path doc = conformance_dir() / "rich_text_conformance.ari";
  const std::filesystem::path golden = conformance_dir() / "rich_text_conformance.tvision.txt";
  cvc::app app;
  TvisionBackend be;
  AppRuntime art(app, "ui.docs.conf");
  art.set_backend(be);
  EXPECT_TRUE(art.load(doc.string()).empty());
  art.drain();
  be.render_to_string(art.runtime(), 100, 50);
  art.drain();
  // The paragraph a byte over 256 KiB warns that its last run is left out; the one at it doesn't.
  bool over = false;
  for (const std::string &w : art.take_warnings()) {
    over = over || w.find("text 'over': its runs are over 256 KiB") != std::string::npos;
    EXPECT_EQ(w.find("text 'fits'"), std::string::npos) << w;
  }
  EXPECT_TRUE(over);
  const std::vector<FtxuiBackend::HostedWindow> wins = be.hosted_windows();
  ASSERT_EQ(wins.size(), 1u);
  const FtxuiBackend::HostedWindow &w = wins[0];
  ASSERT_GT(w.w, 2);
  ASSERT_GT(w.h, 2);
  const int cols = w.w - 2, lines = w.h - 2; // inside tvision's frame
  const std::string got = "window " + w.title + ", " + std::to_string(cols) + " x " +
                          std::to_string(lines) + " cells\n" +
                          golden_rows(be.render_window(w.id, cols, lines));
  const char *update = std::getenv("CVC_UPDATE_GOLDEN");
  if (update && std::string(update) == "1") {
    std::ofstream(golden, std::ios::binary) << got;
  } else {
    std::ifstream in(golden, std::ios::binary);
    ASSERT_TRUE(in) << golden.string();
    std::string want((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    want.erase(std::remove(want.begin(), want.end(), '\r'), want.end());
    EXPECT_EQ(got, want) << "the tvision body differs from " << golden.string() << ":\n" << got;
  }
  // Links by key: Tab reaches each in turn (the two from state, then the run's own), Enter
  // takes it, as a person on the desktop does.
  const auto take = [&](int tabs) {
    for (int i = 0; i < tabs; ++i)
      be.feed_window(art.runtime(), w.id, TermEvent::key_event("Tab"));
    be.feed_window(art.runtime(), w.id, TermEvent::key_event("Return"));
    for (int i = 0; i < 50; ++i)
      art.drain();
    be.render_window(w.id, cols, lines);
    return val(app, "ui.docs.conf.opened");
  };
  EXPECT_EQ(take(1), "/user/ada");
  EXPECT_EQ(take(1), "/tag/mill");
  EXPECT_EQ(take(1), "retry");
}

// docs/roadmap/ARIADNE_THEMES.md 5.4: a tooltip under `terminal: theme` is `text` on `raised`, and
// one whose options (§10.2) set one colour keeps the theme's other, so its text is never on a
// background the terminal picks. Under `own` it is as before: inverse, or its colours alone.
TEST(AriadneFtxui, ATooltipTakesTheThemesColours) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options opts;
  opts.palette = FtxuiBackend::Options::Palette::Rgb24;
  UiLook look = resolve_ui_look(default_ui_theme(), UiMode::dark, {}, {});
  const auto rgb = [&](UiRole r) {
    const UiColor c = look.role(r);
    return "2;" + std::to_string(c.r) + ";" + std::to_string(c.g) + ";" + std::to_string(c.b);
  };
  // The cell of the tooltip's first letter: a cell of padding before it.
  const auto letter = [&](bool theme, const TooltipOptions *o) {
    Widget c = checkbox("Tip", "tip");
    c.tooltip = "Words";
    if (o)
      c.tooltip_spec.look = *o;
    Term t(group({window("Edge", {c})}), opts);
    look.terminal_theme = theme;
    t.be.apply_ui_look(look);
    t.key("Tab");
    t.draw();
    const TermRows rows = t.be.render_tooltip(80, 12);
    if (rows.empty() || rows[0].size() < 2)
      return TermCell{};
    return rows[0][1];
  };
  TooltipOptions yellow, blue;
  yellow.color = ItemColor{true, {1.0f, 1.0f, 0.0f}};
  blue.background = ItemColor{true, {0.0f, 0.0f, 1.0f}};

  TermCell c = letter(true, nullptr);
  EXPECT_EQ(c.ch, "W");
  EXPECT_FALSE(c.inverted);
  EXPECT_NE(c.fg.find("38;" + rgb(UiRole::text)), std::string::npos) << c.fg;
  EXPECT_NE(c.bg.find("48;" + rgb(UiRole::raised)), std::string::npos) << c.bg;
  c = letter(true, &yellow);
  EXPECT_FALSE(c.inverted);
  EXPECT_NE(c.fg.find("38;2;255;255;0"), std::string::npos) << c.fg;
  EXPECT_NE(c.bg.find("48;" + rgb(UiRole::raised)), std::string::npos) << c.bg;
  c = letter(true, &blue);
  EXPECT_FALSE(c.inverted);
  EXPECT_NE(c.fg.find("38;" + rgb(UiRole::text)), std::string::npos) << c.fg;
  EXPECT_NE(c.bg.find("48;2;0;0;255"), std::string::npos) << c.bg;

  c = letter(false, nullptr);
  EXPECT_EQ(c.ch, "W");
  EXPECT_TRUE(c.inverted);
  c = letter(false, &yellow);
  EXPECT_FALSE(c.inverted);
  EXPECT_NE(c.fg.find("38;2;255;255;0"), std::string::npos) << c.fg;
  EXPECT_EQ(c.bg.find("48;2;"), std::string::npos) << "the terminal's own: " << c.bg;
}

// docs/roadmap/ARIADNE_THEMES.md TH4 (5.4): the appearance gallery as a terminal draws it, colours
// and all (src/ari/tests/appearance_terminal.ari), with a control focused by Tab and the File menu
// open, at truecolour, 256, 16 and mono: `default` under `terminal: own`, which is today's look
// (its goldens were written before TH4, which leaves them as they are, byte for byte), and
// `high_contrast` and `slate` under `terminal: theme`. Each frame is compared whole with its
// golden in src/ari/tests/appearance_terminal/ (ESC written as \e; CVC_UPDATE_GOLDEN=1 writes
// them).
TEST(AriadneFtxui, AppearanceInATerminal) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const ScopedTerm term("xterm-256color");
  using P = FtxuiBackend::Options::Palette;
  const std::filesystem::path doc = conformance_dir() / "appearance_terminal.ari";
  const std::filesystem::path dir = conformance_dir() / "appearance_terminal";
  const char *update = std::getenv("CVC_UPDATE_GOLDEN");
  const bool write = update && std::string(update) == "1";
  struct Look {
    const char *theme, *terminal;
  };
  struct Depth {
    P palette;
    const char *name;
  };
  for (const Look &l :
       {Look{"default", "own"}, Look{"high_contrast", "theme"}, Look{"slate", "theme"}})
    for (const Depth &d : {Depth{P::Rgb24, "truecolour"}, Depth{P::Colors256, "256"},
                           Depth{P::Colors16, "16"}, Depth{P::Mono, "mono"}}) {
      const std::string name = std::string(l.theme) + "." + l.terminal + "." + d.name;
      SCOPED_TRACE(name);
      cvc::app app;
      // the document's `appearance: { bind: look }`, under its runtime's prefix
      cvc::state::instance(app)("ui.docs.tterm.look.theme").value(l.theme);
      cvc::state::instance(app)("ui.docs.tterm.look.terminal").value(l.terminal);
      FtxuiBackend::Options o;
      o.palette = d.palette;
      FtxuiBackend be(o);
      AppRuntime art(app, "ui.docs.tterm");
      art.add_component_path((conformance_dir() / ".." / ".." / "cvc" / "ariadne").string());
      art.runtime().set_ui_theme_folders(UiThemeFolders{}); // the built-ins alone
      art.set_backend(be);
      const auto warns = art.load(doc.string());
      EXPECT_TRUE(warns.empty()) << ::testing::PrintToString(warns);
      art.drain();
      be.render_to_string(art.runtime(), 120, 72, /*ansi=*/true); // the look's first frame
      art.drain();
      be.feed(art.runtime(), TermEvent::key_event("Tab")); // a control focused
      art.drain();
      const std::string plain = be.render_to_string(art.runtime(), 120, 72);
      int fx = 0, fy = 0;
      ASSERT_TRUE(find_cell(plain, "File", fx, fy)) << plain;
      be.feed(art.runtime(), TermEvent::mouse_event(TermEvent::Mouse::Press, fx, fy));
      be.feed(art.runtime(), TermEvent::mouse_event(TermEvent::Mouse::Release, fx, fy));
      art.drain();
      std::string got;
      for (const char c : be.render_to_string(art.runtime(), 120, 72, /*ansi=*/true)) {
        if (c == '\x1b')
          got += "\\e";
        else if (c != '\r')
          got += c;
      }
      const std::filesystem::path golden = dir / (name + ".txt");
      if (write) {
        std::filesystem::create_directories(dir);
        std::ofstream(golden, std::ios::binary) << got;
        continue;
      }
      std::ifstream in(golden, std::ios::binary);
      ASSERT_TRUE(in) << golden.string();
      std::string want((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      want.erase(std::remove(want.begin(), want.end(), '\r'), want.end());
      EXPECT_EQ(got, want) << "the frame differs from " << golden.string() << ":\n" << got;
    }
}

TEST(AriadneFtxui, RichTextALinkInTheLinesCutAwayIsNoStop) {
  REQUIRE_FTXUI();
  Widget p = rich({TextRunSpec{"shown", "", "/a"},
                   TextRunSpec{" then a long paragraph that runs on past two lines here "},
                   TextRunSpec{"hidden", "", "/b"}});
  p.text_max_lines = 2;
  p.on_link = "(state-set \"opened\" (get-attr event \"href\"))";
  Term t(group({window_cols("W", 20, {p, button("After", "(state-set \"after\" \"1\")")})}));
  ASSERT_FALSE(t.shows("hidden")) << t.screen;
  t.key("Tab"); // the shown link
  t.key("Tab"); // past the hidden one, to the button
  t.key("Return");
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "after"), "1");
  EXPECT_EQ(val(t.app, "opened"), "");
}

// ---- §5.30 right-click menus -------------------------------------------------------------------

namespace {
// Drain until `key` holds `want` (a menu item's program runs on the action lane).
bool drain_until(Term &t, const std::string &key, const std::string &want) {
  for (int i = 0; i < 200 && val(t.app, key) != want; ++i)
    t.rt.drain();
  return val(t.app, key) == want;
}
// An item that notes the menu's event: what it was opened over, that widget's id, and how.
Widget noting_item(const std::string &label, const std::string &tag) {
  return menu_action(label, "(begin (state-set \"" + tag +
                                ".on\" (get-attr event \"on\"))"
                                " (state-set \"" +
                                tag +
                                ".id\" (get-attr event \"id\"))"
                                " (state-set \"" +
                                tag + ".via\" (get-attr event \"via\")))");
}
} // namespace

// Shift+F10 opens the menu of the area around the focused widget, hanging under it; Enter runs its
// first item with the menu's event and closes it, and the focus goes back where it was. A widget in
// no area, in a window without a menu, opens nothing.
TEST(AriadneFtxui, ShiftF10OpensTheMenuAroundTheFocus) {
  REQUIRE_FTXUI();
  Widget card = group({checkbox("A", "a")});
  card.id = "card";
  card = with_context_menu(card, {noting_item("Open card", "got"),
                                  menu_action("Close card", "(state-set \"closed\" \"1\")")});
  Term t(group({window("W", {card, checkbox("B", "b")})}));
  EXPECT_TRUE(t.be.capabilities().context_menu);
  EXPECT_FALSE(t.shows("Open card")) << t.screen;
  ASSERT_TRUE(t.key("Tab")); // A
  ASSERT_TRUE(t.key("F10", true));
  t.draw();
  ASSERT_TRUE(t.shows("Open card")) << t.screen;
  EXPECT_TRUE(t.shows("Close card")) << t.screen;
  int ax = 0, ay = 0, mx = 0, my = 0;
  ASSERT_TRUE(find_cell(t.screen, "[ ] A", ax, ay)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "Open card", mx, my)) << t.screen;
  EXPECT_GT(my, ay) << "it hangs under the focused widget\n" << t.screen;
  ASSERT_TRUE(t.key("Return")); // its first item has the focus
  ASSERT_TRUE(drain_until(t, "got.on", "group"));
  EXPECT_EQ(val(t.app, "got.id"), "card");
  EXPECT_EQ(val(t.app, "got.via"), "key");
  t.draw();
  EXPECT_FALSE(t.shows("Open card")) << "the item that ran closed it\n" << t.screen;
  EXPECT_EQ(val(t.app, "a"), "0") << "Enter went to the menu, not the checkbox";
  t.type(" "); // the focus is back on A
  EXPECT_EQ(val(t.app, "a"), "1");

  ASSERT_TRUE(t.key("Tab")); // B: in the window, outside the card
  t.key("F10", true);
  t.draw();
  EXPECT_FALSE(t.shows("Open card")) << "B's window has no menu\n" << t.screen;
}

// The Menu key opens a window's menu from anywhere in it; Down and Enter run the second item, and
// Esc closes it with nothing run.
TEST(AriadneFtxui, TheMenuKeyOpensTheWindowsMenu) {
  REQUIRE_FTXUI();
  Widget w = window("Tools", {checkbox("A", "a")});
  w = with_context_menu(
      w, {menu_action("First", "(state-set \"pick\" \"first\")"), noting_item("Second", "got")});
  Term t(group({w}));
  ASSERT_TRUE(t.key("Tab"));
  ASSERT_TRUE(t.key("Menu"));
  t.draw();
  ASSERT_TRUE(t.shows("First")) << t.screen;
  t.key("Down");
  t.key("Return");
  ASSERT_TRUE(drain_until(t, "got.on", "window"));
  EXPECT_EQ(val(t.app, "got.id"), "Tools") << "a window without an id: its title";
  EXPECT_EQ(val(t.app, "pick"), "");

  t.key("Menu");
  t.draw();
  ASSERT_TRUE(t.shows("First")) << t.screen;
  t.key("Escape");
  t.draw();
  EXPECT_FALSE(t.shows("First")) << t.screen;
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "pick"), "");
}

// A right-click opens the menu under the pointer (the item there's area, else its window's, else
// the document's over no window); a left click on an item runs it.
TEST(AriadneFtxui, ARightClickOpensTheMenuUnderThePointer) {
  REQUIRE_FTXUI();
  Widget card = group({text("card text")});
  card.id = "card";
  card = with_context_menu(card, {noting_item("Open card", "card")});
  Widget w = window("W", {card});
  w.has_pos = true;
  w.pos_x = 8.0f;  // a column in
  w.pos_y = 16.0f; // a row down
  Widget root = group({w});
  root = with_context_menu(root, {noting_item("Spawn here", "main")}, "scene");
  Term t(root);
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "card text", x, y)) << t.screen;
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x + 2, y, 3));
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x + 2, y, 3));
  t.draw();
  ASSERT_TRUE(t.shows("Open card")) << t.screen;
  EXPECT_FALSE(t.shows("Spawn here")) << t.screen;
  ASSERT_TRUE(t.click("Open card"));
  ASSERT_TRUE(drain_until(t, "card.on", "group"));
  EXPECT_EQ(val(t.app, "card.via"), "pointer");
  EXPECT_FALSE(t.shows("Open card")) << t.screen;

  // Over no window: the document's own menu, over the main view.
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, 70, 20, 3));
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Release, 70, 20, 3));
  t.draw();
  ASSERT_TRUE(t.shows("Spawn here")) << t.screen;
  ASSERT_TRUE(t.click("Spawn here"));
  ASSERT_TRUE(drain_until(t, "main.on", "main"));
  EXPECT_EQ(val(t.app, "main.id"), "");
}

// With nothing focused, Shift+F10 opens the document's menu, at the top left.
TEST(AriadneFtxui, ShiftF10WithNothingFocusedOpensTheDocumentsMenu) {
  REQUIRE_FTXUI();
  Widget root = group({text("just text")});
  root = with_context_menu(root, {noting_item("New scene", "got")}, "scene");
  Term t(root);
  ASSERT_TRUE(t.key("F10", true));
  t.draw();
  ASSERT_TRUE(t.shows("New scene")) << t.screen;
  ASSERT_TRUE(t.key("Return"));
  ASSERT_TRUE(drain_until(t, "got.on", "main"));
  EXPECT_EQ(val(t.app, "got.via"), "key");
}

// §5.30 one menu: Shift+F10 on a field in a card shows the field's own Cut, Copy, Paste and Select
// all (§5.28), then under a rule the card's items; Down past them reaches the card's, whose program
// gets the card's event. A right-click on the card's text shows the text's Copy, then the card's.
TEST(AriadneFtxui, AFieldInACardOffersItsOwnEntriesThenTheCards) {
  REQUIRE_FTXUI();
  Widget card = group({text("card text"), input_text("Name", "name")});
  card.id = "card";
  card = with_context_menu(card, {noting_item("Open card", "got")});
  Term t(group({window("W", {card})}));
  ASSERT_TRUE(t.key("Tab")); // the field
  ASSERT_TRUE(t.key("F10", true));
  t.draw();
  int cx = 0, cy = 0, ox = 0, oy = 0;
  ASSERT_TRUE(find_cell(t.screen, " Cut ", cx, cy)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, " Select all ", ox, oy)) << t.screen;
  int gx = 0, gy = 0;
  ASSERT_TRUE(find_cell(t.screen, " Open card ", gx, gy)) << t.screen;
  EXPECT_GT(gy, oy) << "the card's items come after the field's own\n" << t.screen;
  // An empty field: Cut, Copy and Select all are dimmed, so Paste is lit first; Down skips the
  // dimmed Select all to the card's item.
  t.key("Down");
  t.key("Return");
  for (int i = 0; i < 200 && val(t.app, "got.on") != "group"; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "got.on"), "group");
  EXPECT_EQ(val(t.app, "got.id"), "card");
  EXPECT_EQ(val(t.app, "got.via"), "key");
  t.draw();
  EXPECT_FALSE(t.shows(" Open card ")) << t.screen;

  ASSERT_TRUE(t.rclick("card text")) << t.screen;
  EXPECT_TRUE(t.shows(" Copy ")) << t.screen;
  EXPECT_TRUE(t.shows(" Open card ")) << t.screen;
  t.key("Escape");
  t.draw();
  EXPECT_FALSE(t.shows(" Open card ")) << t.screen;
}

// §5.30 hosted with Options::host_draws_context_menu (tvision's), the menu is not drawn in the
// window's body, which a short window cuts off: hosted_context_menu() hands the host its entries,
// a new serial each time it opens, and pick_context_entry() runs the one the host's popup chose.
TEST(AriadneFtxuiHosted, AHostedContextMenuIsAModelForTheHost) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.hosted = true;
  o.host_draws_context_menu = true;
  Widget card = group({checkbox("Pinned", "pinned"), input_text("Name", "name")});
  card.id = "card";
  card = with_context_menu(card, {noting_item("Open card", "got"),
                                  menu_action("Close card", "(state-set \"c\" \"1\")")});
  Widget w = window("Cards", {card});
  w.id = "cards";
  Term t(group({w}), o);
  EXPECT_FALSE(t.be.hosted_context_menu().open);
  ASSERT_TRUE(t.be.feed_window(t.rt, "cards", TermEvent::key_event("Tab")));
  ASSERT_TRUE(t.be.feed_window(t.rt, "cards", TermEvent::key_event("F10", true)));
  t.draw();
  FtxuiBackend::HostedContextMenu m = t.be.hosted_context_menu();
  ASSERT_TRUE(m.open);
  EXPECT_TRUE(m.by_key) << "Shift+F10 opened it: the host lights its first entry";
  EXPECT_EQ(m.win, "cards");
  ASSERT_EQ(m.items.size(), 2u) << "the checkbox has no entries of its own: the card's two";
  EXPECT_EQ(m.items[0].label, "Open card");
  EXPECT_EQ(m.items[1].label, "Close card");
  EXPECT_FALSE(t.shows("Open card")) << "not drawn in the body\n" << t.screen;
  const long first = m.serial;
  t.be.pick_context_entry(t.rt, m.items[0].id);
  for (int i = 0; i < 200 && val(t.app, "got.on") != "group"; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "got.on"), "group");
  EXPECT_EQ(val(t.app, "got.via"), "key");
  EXPECT_FALSE(t.be.hosted_context_menu().open) << "the item that ran closed it";

  // On the field: its own entries first, a rule, then the card's; cancelled, nothing runs.
  ASSERT_TRUE(t.be.feed_window(t.rt, "cards", TermEvent::key_event("Tab")));
  ASSERT_TRUE(t.be.feed_window(t.rt, "cards", TermEvent::key_event("F10", true)));
  m = t.be.hosted_context_menu();
  ASSERT_TRUE(m.open);
  EXPECT_GT(m.serial, first) << "a new menu: the host shows it again";
  ASSERT_EQ(m.items.size(), 7u);
  EXPECT_EQ(m.items[0].label, "Cut");
  EXPECT_TRUE(m.items[0].disabled) << "an empty field has nothing to cut";
  EXPECT_TRUE(m.items[4].separator);
  EXPECT_EQ(m.items[5].label, "Open card");
  t.be.pick_context_entry(t.rt, "");
  EXPECT_FALSE(t.be.hosted_context_menu().open);
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "c"), "");
}

// docs/roadmap/ARIADNE_SHELL.md 4.6 on the terminal as in ImGui: the backend reports which window
// has the focus and which the pointer is over, so a mounted application holding delegate.keys takes
// the keys while its window has the focus (the window clicked, or holding the focused widget), a
// key its own field takes reaches it too (marked ui: never the shell's), and none reaches it while
// the shell's own window, with its field, has the focus. A click goes to the application whose
// window it lands on. Hosted (tvision), the host says which window has the focus and the pointer.
namespace {
// An application that asks for keys and the pointer, keeping what reaches it at typed and clicks;
// NAME and POS are its own.
const char *const kTypist = R"(meta: { name: NAME, min_libcvc: "0.0.0" }
requires: [delegate.keys, delegate.pointer]
on_key: |
  (if (= (get-attr event "kind") "key_down")
      (state-set "typed" (str-concat (if (is-null (state-get "typed")) "" (state-get "typed"))
                                    (get-attr event "key")))
      #f)
on_pointer: |
  (if (= (get-attr event "kind") "mouse_button_down")
      (state-set "clicks" (str-concat (if (is-null (state-get "clicks")) "" (state-get "clicks"))
                                     "c"))
      #f)
windows:
  - window: NAME
    pos: POS
    children:
      - input_text: NAME note
        bind: note
)";

std::string typist_doc(const std::string &name, const std::string &pos) {
  std::string doc = kTypist;
  for (const auto &[from, to] : {std::pair<std::string, std::string>{"NAME", name}, {"POS", pos}})
    for (std::size_t at = doc.find(from); at != std::string::npos;
         at = doc.find(from, at + to.size()))
      doc.replace(at, from.size(), to);
  return doc;
}

const char *const kTypistShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
windows:
  - window: Shell
    id: shellwin
    pos: [16, 320]
    children:
      - input_text: Search
        bind: search
root:
  - mounts: apps
    grants: [delegate.keys, delegate.pointer]
)";

struct TypistShell {
  std::filesystem::path dir;
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art{app, "ui.shell"};
  std::string screen;
  TypistShell(const std::string &name, FtxuiBackend::Options opts,
              const char *shell_doc = kTypistShell)
      : be(opts) {
    dir = cvc_test::own_temp_path(name);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto write = [&](const char *file, const std::string &text) {
      std::ofstream(dir / file, std::ios::binary) << text;
      return (dir / file).generic_string();
    };
    const std::string shell = write("shell.ari", shell_doc);
    const std::string alpha = write("alpha.ari", typist_doc("Alpha", "[16, 64]"));
    const std::string beta = write("beta.ari", typist_doc("Beta", "[400, 64]"));
    art.set_backend(be);
    art.load(shell);
    auto &st = cvc::state::instance(app);
    st("ui.shell.apps.a.uri").value(alpha);
    st("ui.shell.apps.b.uri").value(beta);
  }
  ~TypistShell() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
  std::string get(const std::string &path) { return val(app, "ui.shell." + path); }
  void frame() {
    art.drain();
    screen = be.render_to_string(art.runtime(), 100, 40);
  }
  bool until(const std::function<bool()> &done) {
    for (int i = 0; i < 400; ++i) {
      frame();
      if (done())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  // What ari's loop does with an event: the UI first, what it leaves to the document.
  void route(const TermEvent &e) {
    be.route(art.runtime(), e, {}, [&](const TermEvent &d) {
      if (d.kind != TermEvent::Kind::Mouse && !d.key.empty()) {
        art.post_key(true, d.key);
        art.post_key(false, d.key);
      }
    });
  }
  // Left-click the first cell of `needle` under the menu bar (where each application's menu has
  // its name), then redraw.
  bool click(const std::string &needle) {
    int x = 0, y = 0;
    const std::size_t bar = screen.find('\n');
    if (bar == std::string::npos || !find_cell(screen.substr(bar + 1), needle, x, y))
      return false;
    ++y;
    route(TermEvent::mouse_event(TermEvent::Mouse::Press, x, y));
    route(TermEvent::mouse_event(TermEvent::Mouse::Release, x, y));
    frame();
    return true;
  }
};
} // namespace

TEST(AriadneFtxuiShell, KeysAndClicksGoToTheApplicationWhoseWindowHasThem) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_typists", FtxuiBackend::Options{});
  ASSERT_TRUE(s.until([&] {
    return s.get("apps.a.status") == "open" && s.get("apps.b.status") == "open" &&
           s.screen.find("Beta note") != std::string::npos;
  })) << s.get("apps.a.error")
      << s.screen;
  EXPECT_EQ(s.get("ariadne.focus"), "") << "no window has been clicked";

  // A click on Alpha's window: its focus, and the click is Alpha's.
  ASSERT_TRUE(s.click("Alpha")) << s.screen;
  EXPECT_EQ(s.get("ariadne.focus"), "includes.a") << s.screen;
  s.route(TermEvent::text_event("k"));
  ASSERT_TRUE(s.until([&] { return s.get("includes.a.typed") == "K"; }))
      << s.get("includes.a.typed");
  EXPECT_EQ(s.get("includes.a.clicks"), "c");
  EXPECT_EQ(s.get("includes.b.typed") + s.get("includes.b.clicks"), "");

  // Beta's: the next key is Beta's alone.
  ASSERT_TRUE(s.click("Beta")) << s.screen;
  EXPECT_EQ(s.get("ariadne.focus"), "includes.b");
  s.route(TermEvent::text_event("j"));
  ASSERT_TRUE(s.until([&] { return s.get("includes.b.typed") == "J"; }));
  EXPECT_EQ(s.get("includes.a.typed"), "K");

  // Its own field takes the keys typed into it; Beta has them too, as the UI's.
  ASSERT_TRUE(s.click("Beta note")) << s.screen;
  s.route(TermEvent::text_event("x"));
  ASSERT_TRUE(s.until([&] { return s.get("includes.b.typed") == "JX"; }))
      << s.get("includes.b.typed");

  // The shell's window, with its field: no key reaches an application, and no click.
  ASSERT_TRUE(s.click("Search")) << s.screen;
  EXPECT_EQ(s.get("ariadne.focus"), "");
  s.route(TermEvent::text_event("y"));
  for (int i = 0; i < 10; ++i)
    s.frame();
  EXPECT_EQ(s.get("includes.b.typed"), "JX");
  EXPECT_EQ(s.get("includes.a.typed"), "K");
  EXPECT_EQ(s.get("includes.a.clicks") + s.get("includes.b.clicks"), "ccc")
      << "Alpha's title, Beta's title and its field; none on the shell's";
}

TEST(AriadneFtxuiShell, HostedTheHostSaysWhichWindowHasTheFocusAndThePointer) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_hosted_typists", hosted_opts());
  std::string alpha, beta;
  ASSERT_TRUE(s.until([&] {
    for (const FtxuiBackend::HostedWindow &w : s.be.hosted_windows()) {
      if (w.title == "Alpha")
        alpha = w.id;
      if (w.title == "Beta")
        beta = w.id;
    }
    return !alpha.empty() && !beta.empty();
  })) << s.get("apps.a.error");

  s.be.set_window_focus(beta, alpha);
  s.frame();
  EXPECT_EQ(s.get("ariadne.focus"), "includes.b");
  s.art.post_key(true, "K");
  s.art.post_key(false, "K");
  ASSERT_TRUE(s.until([&] { return s.get("includes.b.typed") == "K"; }));
  s.art.post_pointer(static_cast<int>(InputEvent::Kind::MouseButtonDown), 8, 8, 0, 0, 1, 1);
  s.art.post_pointer(static_cast<int>(InputEvent::Kind::MouseButtonUp), 8, 8, 0, 0, 1, 1);
  ASSERT_TRUE(s.until([&] { return s.get("includes.a.clicks") == "c"; }))
      << "the pointer is over Alpha's window";
  EXPECT_EQ(s.get("includes.a.typed") + s.get("includes.b.clicks"), "");

  s.be.set_window_focus("", "");
  s.frame();
  EXPECT_EQ(s.get("ariadne.focus"), "") << "the desktop has the focus";
}

// ARIADNE_SHELL_SH20.md F4a: the focused window closed passes the focus to the window that had it
// before, as a window manager does.
TEST(AriadneFtxuiShell, TheFocusedWindowClosedPassesTheFocusOn) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_sh20_close", FtxuiBackend::Options{});
  ASSERT_TRUE(s.until([&] {
    return s.get("apps.a.status") == "open" && s.get("apps.b.status") == "open" &&
           s.screen.find("Beta note") != std::string::npos;
  })) << s.screen;
  ASSERT_TRUE(s.click("Beta")) << s.screen;
  ASSERT_TRUE(s.click("Alpha")) << s.screen;
  ASSERT_EQ(s.get("ariadne.focus"), "includes.a");
  cvc::state::instance(s.app)("ui.shell.includes.a.tree.Alpha.open").value(0); // its program's
  ASSERT_TRUE(s.until([&] { return s.screen.find("Alpha note") == std::string::npos; }))
      << s.screen;
  ASSERT_TRUE(s.until([&] { return s.get("ariadne.focus") == "includes.b"; }))
      << s.get("ariadne.focus") << "\n"
      << s.screen;
  EXPECT_EQ(s.get("ariadne.focus_on"), "window");
}

// SH20 F3 hosted (tvision): a press over no window asks the host to select none
// (take_main_view_focus, once), and the host's move to no window keeps the main view's focus.
TEST(AriadneFtxuiShell, HostedAMainViewPressAsksTheHostToSelectNoWindow) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_sh20_hosted_main", hosted_opts());
  std::string beta;
  ASSERT_TRUE(s.until([&] {
    for (const FtxuiBackend::HostedWindow &w : s.be.hosted_windows())
      if (w.title == "Beta")
        beta = w.id;
    return !beta.empty();
  })) << s.get("apps.b.error");
  s.be.set_window_focus(beta, "");
  s.frame();
  ASSERT_EQ(s.get("ariadne.focus"), "includes.b");
  s.art.post_pointer(static_cast<int>(InputEvent::Kind::MouseButtonDown), 90, 30, 0, 0, 1, 1);
  s.art.post_pointer(static_cast<int>(InputEvent::Kind::MouseButtonUp), 90, 30, 0, 0, 1, 1);
  bool asked = false;
  for (int i = 0; i < 20 && !asked; ++i) {
    s.frame();
    asked = s.be.take_main_view_focus();
  }
  EXPECT_TRUE(asked) << "the host is asked to select no window";
  EXPECT_FALSE(s.be.take_main_view_focus()) << "once";
  EXPECT_EQ(s.get("ariadne.focus"), "");
  EXPECT_EQ(s.get("ariadne.focus_on"), "main");
  s.be.set_window_focus("", "");
  s.frame();
  s.frame();
  EXPECT_EQ(s.get("ariadne.focus_on"), "main") << "the host's answer keeps it";
  EXPECT_EQ(s.get("includes.a.clicks") + s.get("includes.b.clicks"), "") << "over no window";
}

// SH20 F1 hosted (tvision): the host's answer to the Runtime's own ask for the main view is no
// press on it. An application given the focus with no window of its own open keeps it.
namespace {
// Hosted (tvision), Beta focused, Alpha closed, then (app-focus "a"): a has the focus on no window
// of its own, and the host has taken the Runtime's ask for the main view and answered it (its
// focus on no window).
void focus_a_on_no_window(TypistShell &s) {
  const auto id_of = [&](const std::string &title) {
    for (const FtxuiBackend::HostedWindow &w : s.be.hosted_windows())
      if (w.title == title)
        return w.id;
    return std::string();
  };
  ASSERT_TRUE(s.until([&] { return !id_of("Alpha").empty() && !id_of("Beta").empty(); }));
  s.be.set_window_focus(id_of("Beta"), "");
  s.frame();
  ASSERT_EQ(s.get("ariadne.focus"), "includes.b");
  cvc::state::instance(s.app)("ui.shell.includes.a.tree.Alpha.open").value(0);
  ASSERT_TRUE(s.until([&] { return id_of("Alpha").empty(); }));
  bool ended = false;
  s.art.run_program("(app-focus \"a\")", [&](const std::string &) { ended = true; });
  ASSERT_TRUE(s.until([&] { return ended && s.get("ariadne.focus") == "includes.a"; }));
  EXPECT_EQ(s.get("ariadne.focus_on"), "none");
  bool asked = false; // the host takes the ask, then says its focus is on no window
  for (int i = 0; i < 20 && !asked; ++i) {
    s.frame();
    asked = s.be.take_main_view_focus();
  }
  ASSERT_TRUE(asked);
  s.be.set_window_focus("", "");
  for (int i = 0; i < 3; ++i)
    s.frame();
}
} // namespace

TEST(AriadneFtxuiShell, HostedTheHostsAnswerToTheRuntimesAskIsNoPress) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_sh20_hosted_answer", hosted_opts());
  ASSERT_NO_FATAL_FAILURE(focus_a_on_no_window(s));
  EXPECT_EQ(s.get("ariadne.focus"), "includes.a") << "the answer is no press on the main view";
  EXPECT_EQ(s.get("ariadne.focus_on"), "none");
}

// SH20 F1 an application given the focus on no window of its own takes the keys: the main view's
// own field (the shell's Search, outside every window) that had them is blurred, not kept as when
// the main view takes the focus.
TEST(AriadneFtxuiShell, AnApplicationOnNoWindowTakesTheKeysFromTheMainViewsField) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_sh20_no_window_keys", FtxuiBackend::Options{},
                R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - input_text: Search
    bind: search
  - mounts: apps
    grants: [delegate.keys, delegate.pointer]
)");
  ASSERT_TRUE(s.until([&] {
    return s.get("apps.a.status") == "open" && s.screen.find("Alpha note") != std::string::npos;
  })) << s.get("apps.a.error")
      << s.screen;
  int x = 0, y = 0;
  const std::size_t bar = s.screen.find('\n');
  ASSERT_TRUE(find_cell(s.screen.substr(bar + 1), "Search: [", x, y)) << s.screen;
  s.route(TermEvent::mouse_event(TermEvent::Mouse::Press, x + 9, y + 1));
  s.route(TermEvent::mouse_event(TermEvent::Mouse::Release, x + 9, y + 1));
  s.frame();
  for (const char c : std::string("ab"))
    s.route(TermEvent::text_event(std::string(1, c)));
  s.route(TermEvent::key_event("Return"));
  ASSERT_TRUE(s.until([&] { return s.get("search") == "ab"; })) << s.screen;
  cvc::state::instance(s.app)("ui.shell.includes.a.tree.Alpha.open").value(0);
  ASSERT_TRUE(s.until([&] { return s.screen.find("Alpha note") == std::string::npos; }));
  bool ended = false;
  s.art.run_program("(app-focus \"a\")", [&](const std::string &) { ended = true; });
  ASSERT_TRUE(s.until([&] { return ended && s.get("ariadne.focus") == "includes.a"; }));
  ASSERT_EQ(s.get("ariadne.focus_on"), "none");
  s.route(TermEvent::text_event("x"));
  EXPECT_TRUE(s.until([&] { return s.get("includes.a.typed") == "X"; }))
      << "typed: " << s.get("includes.a.typed") << "\n"
      << s.screen;
  EXPECT_EQ(s.get("search"), "ab");
}

// SH20 F3 hosted (tvision): after that answer the host reports no window already, and a press on
// its bare desktop reaches the Runtime all the same (tvision says so, main_view_pressed): the main
// view takes the focus.
TEST(AriadneFtxuiShell, HostedADesktopPressAfterTheAnswerTakesTheMainView) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_sh20_hosted_press_after", hosted_opts());
  ASSERT_NO_FATAL_FAILURE(focus_a_on_no_window(s));
  ASSERT_EQ(s.get("ariadne.focus_on"), "none");
  s.be.main_view_pressed();      // App::getEvent's press on the bare desktop
  s.be.set_window_focus("", ""); // and tell_focus's report, no window as before
  ASSERT_TRUE(s.until([&] { return s.get("ariadne.focus_on") == "main"; }))
      << s.get("ariadne.focus") << " " << s.get("ariadne.focus_on");
}

// SH20 F2 an application asking for attention has the mark beside its name in the bar, outside
// the title: its menu opens by the same title.
TEST(AriadneFtxuiShell, TheAttentionMarkIsDrawnBesideTheName) {
  REQUIRE_FTXUI();
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  TypistShell s("ariadne_ftxui_sh20_attention", FtxuiBackend::Options{});
  ASSERT_TRUE(s.until([&] {
    return s.get("apps.a.status") == "open" && s.get("apps.b.status") == "open" &&
           s.screen.find("Beta note") != std::string::npos;
  })) << s.screen;
  ASSERT_TRUE(s.click("Beta")) << s.screen; // input since Alpha opened, none of Alpha's
  cvc::state::instance(s.app)("ui.shell.includes.a.tree.Alpha.raise").value(1); // its own raise
  ASSERT_TRUE(s.until([&] { return s.get("ariadne.apps.a.attention") == "1"; })) << s.screen;
  EXPECT_EQ(s.get("ariadne.focus"), "includes.b") << "lifted without the focus";
  const std::string bar = s.screen.substr(0, s.screen.find('\n'));
  const bool marked =
      bar.find("Alpha\xE2\x80\xA2") != std::string::npos || bar.find("Alpha*") != std::string::npos;
  EXPECT_TRUE(marked) << bar;
  EXPECT_EQ(bar.find("Beta\xE2\x80\xA2"), std::string::npos) << bar;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(bar, "Alpha", x, y)) << bar;
  s.route(TermEvent::mouse_event(TermEvent::Mouse::Press, x, 0));
  s.route(TermEvent::mouse_event(TermEvent::Mouse::Release, x, 0));
  s.frame();
  EXPECT_NE(s.screen.find("Quit Alpha"), std::string::npos) << "its menu opened\n" << s.screen;
}

// ---- ARIADNE_SHELL.md 4.7, 4.5 what a mounted document adds, and Permissions... ---------------

namespace {
// A mount as the loader builds a load:'s, in its own scope: FE Lab, holding `held`, adding an item
// to File and one to the `tools` right-click menu, with a menu bar of its own (an application).
Widget lab_mount(std::set<std::string> held) {
  Widget m =
      group({menubar({menu("Lab", {menu_action("About lab", "(state-set \"about\" \"1\")")})}),
             text("lab")});
  m.scope = "includes.lab";
  m.app_name = "FE Lab";
  auto g = std::make_shared<MountGrants>();
  g->held = std::move(held);
  m.grants = g;
  auto c = std::make_shared<Contributions>();
  c->menus.push_back({"File", {menu_action("Export STL...", "(state-set \"exported\" \"yes\")")}});
  c->context_menus.push_back(
      {"tools", {menu_action("Smooth", "(state-set \"smoothed\" (get-attr event \"id\"))")}});
  m.contributes = c;
  return m;
}
// Line `y` of a screen.
std::string screen_line(const std::string &screen, int y) {
  std::size_t at = 0;
  for (int i = 0; i < y && at != std::string::npos; ++i)
    at = screen.find('\n', at) == std::string::npos ? std::string::npos : screen.find('\n', at) + 1;
  if (at == std::string::npos)
    return {};
  return screen.substr(at, screen.find('\n', at) - at);
}
} // namespace

// An item a mount adds to File is drawn after the shell's own, under a rule and the application's
// name (dimmed: it never runs), and runs in the application's scope; withdrawn in its
// Permissions... window, it leaves File at the next frame.
TEST(AriadneFtxui, AContributedItemJoinsTheMenuUnderItsNameAndLeavesWhenWithdrawn) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {menu_action("Open", "(state-set \"opened\" \"1\")")})}),
                lab_mount({"extend.menubar", "extend.context_menu"})}));
  t.draw();
  ASSERT_TRUE(t.click("File"));
  int ex = 0, ey = 0, ox = 0, oy = 0;
  ASSERT_TRUE(find_cell(t.screen, "Export STL...", ex, ey)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, " Open ", ox, oy)) << t.screen;
  EXPECT_GT(ey, oy) << "after the shell's own\n" << t.screen;
  EXPECT_NE(screen_line(t.screen, ey - 1).find("FE Lab"), std::string::npos)
      << "under the application's name\n"
      << t.screen;
  ASSERT_TRUE(t.click("Export STL..."));
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "includes.lab.exported"), "yes") << "the application's scope";
  EXPECT_EQ(val(t.app, "exported"), "");

  // Its Permissions..., in its own menu: untick extend.menubar.
  ASSERT_TRUE(t.click("FE Lab"));
  ASSERT_TRUE(t.click("Permissions..."));
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  t.draw();
  ASSERT_TRUE(t.shows("FE Lab: Permissions")) << t.screen;
  ASSERT_TRUE(t.shows("[x] add items to the shell's menus (extend.menubar)")) << t.screen;
  ASSERT_TRUE(t.click("[x] add items to the shell's menus"));
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  t.draw();
  EXPECT_TRUE(t.shows("[ ] add items to the shell's menus (extend.menubar)")) << t.screen;
  EXPECT_EQ(val(t.app, "ariadne.grants.lab.denied"), "extend.menubar");
  ASSERT_TRUE(t.click("File"));
  EXPECT_TRUE(t.shows(" Open ")) << t.screen;
  EXPECT_FALSE(t.shows("Export STL...")) << "withdrawn: not in the shell's File\n" << t.screen;
}

// A right-click menu with an id takes what a granted mount adds to it, under its name.
TEST(AriadneFtxui, AContributedRightClickItemRunsWithTheMenusEvent) {
  REQUIRE_FTXUI();
  Widget card = group({text("card text")});
  card.id = "card";
  card =
      with_context_menu(card, {menu_action("Inspect", "(state-set \"inspected\" \"1\")")}, "tools");
  Term t(group({window("W", {card}), lab_mount({"extend.context_menu"})}));
  ASSERT_TRUE(t.rclick("card text")) << t.screen;
  ASSERT_TRUE(t.shows("Inspect")) << t.screen;
  ASSERT_TRUE(t.shows("FE Lab")) << t.screen;
  ASSERT_TRUE(t.click("Smooth")) << t.screen;
  for (int i = 0; i < 200 && val(t.app, "includes.lab.smoothed") != "card"; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "includes.lab.smoothed"), "card");
}

// tvision's host: the contributed item is in the menu model, the name a disabled entry; the
// application's Permissions... is in its menu, and its window is one the host frames.
TEST(AriadneFtxuiHosted, AContributedItemAndPermissionsAreInTheHostsModel) {
  REQUIRE_FTXUI();
  Term t(group({menubar({menu("File", {menu_action("Open", "(state-set \"opened\" \"1\")")})}),
                lab_mount({"extend.menubar"})}),
         hosted_opts());
  t.draw();
  const auto find_menu = [&](const std::string &label) {
    for (const FtxuiBackend::HostedMenu &m : t.be.hosted_menus())
      if (m.label == label)
        return m;
    return FtxuiBackend::HostedMenu{};
  };
  const FtxuiBackend::HostedMenu file = find_menu("File");
  ASSERT_EQ(file.items.size(), 4u);
  EXPECT_EQ(file.items[0].label, "Open");
  EXPECT_TRUE(file.items[1].separator);
  EXPECT_EQ(file.items[2].label, "FE Lab");
  EXPECT_TRUE(file.items[2].disabled) << "the name: shown, never run";
  EXPECT_EQ(file.items[3].label, "Export STL...");
  EXPECT_FALSE(file.items[3].disabled);
  t.be.activate_menu_item(t.rt, file.items[3].id);
  for (int i = 0; i < 50; ++i)
    t.rt.drain();
  EXPECT_EQ(val(t.app, "includes.lab.exported"), "yes");

  const FtxuiBackend::HostedMenu lab = find_menu("FE Lab");
  std::string permissions;
  for (const FtxuiBackend::HostedMenuItem &it : lab.items)
    if (it.label == "Permissions...")
      permissions = it.id;
  ASSERT_FALSE(permissions.empty());
  t.be.activate_menu_item(t.rt, permissions);
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  t.draw();
  t.draw();
  bool framed = false;
  for (const FtxuiBackend::HostedWindow &w : t.be.hosted_windows())
    framed = framed || (w.id == "_permissions" && w.title == "FE Lab: Permissions");
  ASSERT_TRUE(framed);
  const TermRows rows = t.be.render_window("_permissions", 70, 8);
  std::string body;
  for (std::size_t y = 0; y < rows.size(); ++y)
    body += row_text(rows, y) + "\n";
  EXPECT_NE(body.find("[x] add items to the shell's menus (extend.menubar)"), std::string::npos)
      << body;
}

// ---- Kind::Table's selection, Kind::Tree (SDK-7) ------------------------------------------------

namespace {
// type: table "files": two columns over three rows ("file<i>", "<i>0 kB"), its rows selected as
// `mode`; on_select: notes that it ran, on_activate: the row's key at `opened`.
Widget file_table(SelectMode mode) {
  Widget t = table("files",
                   {TableColumn{"name", Track{Unit::Px, 80.0f}, ""},
                    TableColumn{"size", Track{Unit::Px, 64.0f}, ""}},
                   "3", {text("file{i}"), text("{i}0 kB")});
  auto spec = std::make_shared<TableSpec>(*t.table);
  spec->select.mode = mode;
  spec->select.on_select = "(state-set \"sel_ran\" \"1\")";
  spec->select.on_activate = "(state-set \"opened\" (get-attr event \"key\"))";
  t.table = std::move(spec);
  return t;
}
// The line of `screen` holding `needle` ("" none).
std::string line_with(const std::string &screen, const std::string &needle) {
  std::size_t start = 0;
  while (start < screen.size()) {
    const std::size_t nl = screen.find('\n', start);
    const std::string line =
        screen.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    if (line.find(needle) != std::string::npos)
      return line;
    if (nl == std::string::npos)
      break;
    start = nl + 1;
  }
  return std::string();
}
// Whether `needle`'s line, as a terminal would show it (escape-coded), is drawn inverted before it.
bool inverted_at(Term &t, const std::string &needle) {
  const std::string ansi = t.be.render_to_string(t.rt, t.width, t.height, true);
  const std::string line = line_with(ansi, needle);
  const std::size_t at = line.find(needle);
  return at != std::string::npos && line.rfind("\x1b[7m", at) != std::string::npos;
}
// A left press and release at the first cell of `needle` (+dx) with Ctrl / Shift held.
bool click_with(Term &t, const std::string &needle, bool ctrl, bool shift, int dx = 0) {
  int x = 0, y = 0;
  if (!find_cell(t.screen, needle, x, y))
    return false;
  for (TermEvent::Mouse m : {TermEvent::Mouse::Press, TermEvent::Mouse::Release}) {
    TermEvent e = TermEvent::mouse_event(m, x + dx, y);
    e.ctrl = ctrl;
    e.shift = shift;
    t.be.feed(t.rt, e);
  }
  t.draw();
  return true;
}
// Whether the screen shows `text` after a tree mark, the block glyph's or the ASCII one.
bool shows_marked(const Term &t, const char *mark_unicode, const char *mark_ascii,
                  const std::string &text) {
  return t.shows(std::string(mark_unicode) + " " + text) ||
         t.shows(std::string(mark_ascii) + " " + text);
}
void seed_tree(cvc::app &app) {
  auto &st = cvc::state::instance(app);
  st("data.meshes.skull.verts").value(std::string("100"));
  st("data.notes").value(std::string("hi"));
  st("data.volumes.bunny.dims").value(std::string("64"));
  st("data.volumes.head.dims").value(std::string("128"));
}
Widget files_tree() {
  Widget tr = tree("browser", "data");
  auto spec = std::make_shared<TreeSpec>(*tr.tree);
  spec->select.on_activate = "(state-set \"opened\" (get-attr event \"path\"))";
  tr.tree = std::move(spec);
  return tr;
}
} // namespace

// A click on a row's text selects it (tree.<id>.selected, then on_select:), and a selected row is
// drawn inverted.
TEST(AriadneFtxui, ARowClickSelectsItAndDrawsItInverted) {
  REQUIRE_FTXUI();
  Term t(group({window("W", {file_table(SelectMode::Single)})}));
  EXPECT_FALSE(inverted_at(t, "file1")) << t.screen;
  ASSERT_TRUE(t.click("file1")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.files.selected"), "1");
  ASSERT_TRUE(drain_until(t, "sel_ran", "1"));
  EXPECT_TRUE(inverted_at(t, "file1")) << t.screen;
  EXPECT_FALSE(inverted_at(t, "file0")) << t.screen;
  ASSERT_TRUE(t.click("20 kB")) << "any cell's text is the row's\n" << t.screen;
  EXPECT_EQ(val(t.app, "tree.files.selected"), "2");
}

// Each row is a stop in Tab order, marked in its gutter while it has the focus: Space selects it,
// Down / Up move the focus and the selection a row (Shift extends it in a multi table), Enter
// activates the row with the focus.
TEST(AriadneFtxui, RowsAreTabStopsTheArrowsMoveAndEnterActivates) {
  REQUIRE_FTXUI();
  Term t(group({window("W", {file_table(SelectMode::Multi)})}));
  ASSERT_TRUE(t.key("Tab"));
  t.draw();
  int gx = 0, gy = 0;
  const std::string marked = std::string("\xE2\x96\x8C") + "file0"; // U+258C, then the row
  EXPECT_TRUE(find_cell(t.screen, marked, gx, gy) || find_cell(t.screen, ">file0", gx, gy))
      << "the focused row's gutter mark\n"
      << t.screen;
  ASSERT_TRUE(t.type(" "));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "0");
  ASSERT_TRUE(t.key("Down"));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "1");
  ASSERT_TRUE(t.key("Down", /*shift=*/true));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "1\n2") << "Shift extends it";
  ASSERT_TRUE(t.key("Up"));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "1");
  ASSERT_TRUE(t.key("Return"));
  ASSERT_TRUE(drain_until(t, "opened", "1"));
  t.draw();
  EXPECT_TRUE(inverted_at(t, "file1")) << t.screen;
}

// In a multi table Ctrl+click toggles a row and Shift+click takes the rows between.
TEST(AriadneFtxui, CtrlClickTogglesAndShiftClickTakesTheRowsBetween) {
  REQUIRE_FTXUI();
  Term t(group({window("W", {file_table(SelectMode::Multi)})}));
  ASSERT_TRUE(t.click("file0"));
  ASSERT_TRUE(click_with(t, "file2", true, false));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "0\n2");
  ASSERT_TRUE(click_with(t, "file0", true, false));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "2");
  ASSERT_TRUE(click_with(t, "file1", false, true)); // another row: no double-click
  EXPECT_EQ(val(t.app, "tree.files.selected"), "0\n1") << "from the row Ctrl last clicked";
}

// A double-click on a row activates it; a click on a button in a row is the button's.
TEST(AriadneFtxui, ADoubleClickActivatesARowAndAButtonInItKeepsItsClick) {
  REQUIRE_FTXUI();
  Widget tb = file_table(SelectMode::Single);
  tb.children[1] = button("Open", "(state-set \"button\" \"{i}\")");
  Term t(group({window("W", {tb})}));
  ASSERT_TRUE(t.click("file2"));
  ASSERT_TRUE(t.click("file2"));
  ASSERT_TRUE(drain_until(t, "opened", "2")) << "the second click, soon after: a double-click";
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "file0", x, y)) << t.screen;
  t.mouse(TermEvent::Mouse::Press, x + 11, y); // its button, in the next column
  t.mouse(TermEvent::Mouse::Release, x + 11, y);
  ASSERT_TRUE(drain_until(t, "button", "0")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.files.selected"), "2") << "the button's click selects nothing";
}

// A right-click on a row opens the table's menu for it, selecting it first; Shift+F10 on the row
// with the focus does too.
TEST(AriadneFtxui, TheTablesMenuOpensOnTheRowItWasAskedFor) {
  REQUIRE_FTXUI();
  Widget tb = with_context_menu(file_table(SelectMode::Single),
                                {menu_action("Remove", "(begin (state-set \"rm.on\" (get-attr "
                                                       "event \"on\")) (state-set \"rm.row\" "
                                                       "(get-attr event \"row\")) (state-set "
                                                       "\"rm.via\" (get-attr event \"via\")))")});
  Term t(group({window("W", {tb})}));
  ASSERT_TRUE(t.rclick("file2")) << t.screen;
  ASSERT_TRUE(t.shows("Remove")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.files.selected"), "2");
  ASSERT_TRUE(t.click("Remove"));
  ASSERT_TRUE(drain_until(t, "rm.on", "table"));
  EXPECT_EQ(val(t.app, "rm.row"), "2");
  EXPECT_EQ(val(t.app, "rm.via"), "pointer");
  ASSERT_TRUE(t.key("Tab"));
  t.draw();
  ASSERT_TRUE(t.key("Down")); // row 1, selected
  ASSERT_TRUE(t.key("F10", true));
  t.draw();
  ASSERT_TRUE(t.shows("Remove")) << t.screen;
  ASSERT_TRUE(t.key("Return"));
  ASSERT_TRUE(drain_until(t, "rm.via", "key"));
  EXPECT_EQ(val(t.app, "rm.row"), "1");
}

// A tree: a line a node, a branch marked; Right opens the focused node (its children listed under
// it, indented), the arrows move the focus and the selection, Left goes to the parent and closes
// it, Enter activates; a click on a mark opens a branch, on the text selects, twice activates.
TEST(AriadneFtxui, ATreeOpensMovesSelectsAndActivates) {
  REQUIRE_FTXUI();
  cvc::app *appp = nullptr;
  Term t(group({window("W", {files_tree()})}));
  appp = &t.app;
  seed_tree(*appp);
  t.draw();
  ASSERT_TRUE(shows_marked(t, "\xE2\x96\xB8", "+", "meshes")) << t.screen;
  EXPECT_TRUE(shows_marked(t, "\xE2\x96\xB8", "+", "volumes")) << t.screen;
  EXPECT_TRUE(t.shows("  notes")) << t.screen;
  ASSERT_TRUE(t.key("Tab")); // meshes
  ASSERT_TRUE(t.key("Right"));
  t.draw();
  EXPECT_EQ(val(t.app, "tree.browser.expanded"), "meshes");
  ASSERT_TRUE(shows_marked(t, "\xE2\x96\xBE", "-", "meshes")) << t.screen;
  int mx = 0, my = 0, sx = 0, sy = 0;
  ASSERT_TRUE(find_cell(t.screen, "meshes", mx, my)) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "skull", sx, sy)) << t.screen;
  EXPECT_EQ(sy, my + 1) << "its child under it\n" << t.screen;
  EXPECT_EQ(sx, mx + 2) << "a level in\n" << t.screen;
  ASSERT_TRUE(t.key("Down"));
  EXPECT_EQ(val(t.app, "tree.browser.selected"), "meshes.skull");
  ASSERT_TRUE(t.key("Left"));
  EXPECT_EQ(val(t.app, "tree.browser.selected"), "meshes") << "Left: the parent";
  ASSERT_TRUE(t.key("Left"));
  EXPECT_EQ(val(t.app, "tree.browser.expanded"), "") << "Left on an open node closes it";
  ASSERT_TRUE(t.key("Down"));
  EXPECT_EQ(val(t.app, "tree.browser.selected"), "notes");
  ASSERT_TRUE(t.key("Return"));
  ASSERT_TRUE(drain_until(t, "opened", "data.notes"));
  // The pointer: the mark opens volumes, a click on a child's text selects it, two activate it.
  t.draw();
  ASSERT_TRUE(find_cell(t.screen, "volumes", mx, my)) << t.screen;
  t.mouse(TermEvent::Mouse::Press, mx - 2, my);
  t.mouse(TermEvent::Mouse::Release, mx - 2, my);
  t.draw();
  EXPECT_EQ(val(t.app, "tree.browser.expanded"), "volumes") << t.screen;
  ASSERT_TRUE(t.click("bunny")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.browser.selected"), "volumes.bunny");
  ASSERT_TRUE(t.click("head"));
  ASSERT_TRUE(t.click("head"));
  ASSERT_TRUE(drain_until(t, "opened", "data.volumes.head"));
  EXPECT_TRUE(inverted_at(t, "head")) << t.screen;
}

// A right-click on a node opens the tree's menu for it, selecting it first.
TEST(AriadneFtxui, TheTreesMenuOpensOnTheNodeItWasAskedFor) {
  REQUIRE_FTXUI();
  Widget tr = with_context_menu(
      files_tree(), {menu_action("Show", "(begin (state-set \"m.on\" (get-attr event \"on\")) "
                                         "(state-set \"m.path\" (get-attr event \"path\")))")});
  Term t(group({window("W", {tr})}));
  seed_tree(t.app);
  t.draw();
  ASSERT_TRUE(t.rclick("notes")) << t.screen;
  ASSERT_TRUE(t.shows("Show")) << t.screen;
  EXPECT_EQ(val(t.app, "tree.browser.selected"), "notes");
  ASSERT_TRUE(t.click("Show"));
  ASSERT_TRUE(drain_until(t, "m.on", "tree"));
  EXPECT_EQ(val(t.app, "m.path"), "data.notes");
}

// A context menu's rows are no items of the walk: their tooltips, with options or not, have none to
// attach to, and never show as the tooltip of the widget the menu was opened over.
TEST(AriadneFtxui, AContextMenusRowsShowNoTooltip) {
  REQUIRE_FTXUI();
  for (const bool styled : {false, true}) {
    Widget item = noting_item("Open card", "got");
    item.tooltip = "the row's";
    if (styled)
      item.tooltip_spec.look.background = ItemColor{true, {0.0f, 0.0f, 1.0f}};
    // On a tree's last node, the item right before the menu's rows, with the pointer on it.
    Term t(group({window("W", {with_context_menu(files_tree(), {item})})}));
    seed_tree(t.app);
    t.draw();
    int x = 0, y = 0;
    ASSERT_TRUE(find_cell(t.screen, "volumes", x, y)) << t.screen;
    t.mouse(TermEvent::Mouse::Move, x, y);
    ASSERT_TRUE(t.rclick("volumes")) << t.screen;
    ASSERT_TRUE(t.shows("Open card")) << t.screen;
    EXPECT_EQ(t.be.tooltip(), "") << styled << "\n" << t.screen;
    EXPECT_FALSE(t.be.tooltip_styled()) << styled;
    EXPECT_FALSE(t.shows("the row's")) << t.screen;
  }
}

// ... and a tf_editor's own menu, over its picture: its Display rows' tooltips are ImGui's.
TEST(AriadneFtxui, TfEditorMenusRowsShowNoTooltip) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = FtxuiBackend::Options::ImageColor::Color;
  Term t(group({tf_editor("Transfer", "tf")}), o);
  cvc::state::instance(t.app)("tf").value(tf_sample_model());
  t.height = 60;
  t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(t.screen, "Transfer", x, y)) << t.screen;
  t.mouse(TermEvent::Mouse::Move, x + 4, y + 6); // empty canvas
  for (const auto m : {TermEvent::Mouse::Press, TermEvent::Mouse::Release})
    t.be.feed(t.rt, TermEvent::mouse_event(m, x + 4, y + 6, 3));
  t.draw();
  ASSERT_TRUE(t.shows("Contour information")) << t.screen;
  EXPECT_EQ(t.be.tooltip(), "") << t.screen;
}

// Hosted (tvision's body): the rows and the nodes take the window's keys as they do unhosted.
TEST(AriadneFtxuiHosted, RowsAndNodesTakeTheWindowsKeys) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.hosted = true;
  Widget w = window("Data", {file_table(SelectMode::Single), files_tree()});
  w.id = "data";
  Term t(group({w}), o);
  seed_tree(t.app);
  t.draw();
  ASSERT_TRUE(t.be.feed_window(t.rt, "data", TermEvent::key_event("Tab")));
  ASSERT_TRUE(t.be.feed_window(t.rt, "data", TermEvent::key_event("Down")));
  EXPECT_EQ(val(t.app, "tree.files.selected"), "1");
  for (int i = 0; i < 2; ++i) // rows 1 and 2: Down at the last row leaves the table
    t.be.feed_window(t.rt, "data", TermEvent::key_event("Down"));
  t.be.feed_window(t.rt, "data", TermEvent::key_event("Right"));
  EXPECT_EQ(val(t.app, "tree.browser.expanded"), "meshes")
      << "the focus went on to the tree's first node, and Right opened it";
}

// §13 scripted input's lookups. With widget ids on (Runtime::set_widget_ids), a widget's id: names
// where it was last laid out: a button's own cells, a group's box, a window's title bar; with them
// off nothing is tracked. Text is found where the screen shows it, as the frame's plain text has
// it (shown_text).
TEST(AriadneFtxui, ScriptedInputFindsWidgetsAndText) {
  REQUIRE_FTXUI();
  Widget go = button("Go", "go");
  go.id = "go_btn";
  Widget card = group({text("in the card")});
  card.id = "card";
  Widget win = window("Tools", {go, card});
  win.id = "tools";
  Term t(group({text("above"), win}));
  int x = 0, y = 0;
  EXPECT_FALSE(t.be.find_widget("go_btn", x, y)) << "ids are not tracked until asked for";
  t.rt.set_widget_ids(true);
  t.draw();
  EXPECT_EQ(t.be.shown_text(), t.screen);

  int gx = 0, gy = 0;
  ASSERT_TRUE(find_cell(t.screen, "[ Go ]", gx, gy)) << t.screen;
  ASSERT_TRUE(t.be.find_widget("go_btn", x, y)) << t.screen;
  EXPECT_EQ(y, gy) << t.screen; // on the button's row, in its box (wider than its label)
  EXPECT_GE(x, gx);
  ASSERT_TRUE(find_cell(t.screen, "in the card", gx, gy));
  ASSERT_TRUE(t.be.find_widget("card", x, y)) << t.screen;
  EXPECT_EQ(y, gy) << t.screen;
  ASSERT_TRUE(find_cell(t.screen, "Tools", gx, gy));
  ASSERT_TRUE(t.be.find_widget("tools", x, y)) << t.screen;
  EXPECT_EQ(y, gy) << "a window is reached by its title bar\n" << t.screen;
  EXPECT_FALSE(t.be.find_widget("nope", x, y));

  ASSERT_TRUE(t.be.find_text("in the card", x, y));
  int cx = 0, cy = 0;
  ASSERT_TRUE(find_cell(t.screen, "in the card", cx, cy));
  EXPECT_EQ(x, cx);
  EXPECT_EQ(y, cy);
  EXPECT_FALSE(t.be.find_text("not shown anywhere", x, y));

  // The button's place, clicked, presses it, as a click there from a terminal would.
  int fired = 0;
  t.rt.on("go", [&] { ++fired; });
  ASSERT_TRUE(t.be.find_widget("go_btn", x, y));
  t.mouse(TermEvent::Mouse::Press, x, y);
  t.mouse(TermEvent::Mouse::Release, x, y);
  t.rt.drain();
  EXPECT_EQ(fired, 1) << t.screen;

  t.rt.set_widget_ids(false);
  t.draw();
  EXPECT_FALSE(t.be.find_widget("go_btn", x, y)) << "off again: the last frame tracked none";
}
