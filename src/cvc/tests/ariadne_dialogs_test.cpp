// Tests for the Runtime's dialogs and modal windows (docs/ARIADNE.md §5.32) and for opening a file
// the user picked into a dataset (§5.17's (data-open)): (message-box) and `message_box:`, `modal:`
// windows, (file-dialog) and `file_dialog:` within the document's file access, and (data-open) of
// a picked volume, read natively and from a source that answers later. A port test, so it runs
// natively and as wasm-mt under node (port_tests.cmake), where the file dialog lists node's disk.

#include <algorithm>
#include <boost/any.hpp>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/files.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_io.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing and records what the core drew: each window's title, whether it
// was drawn disabled, whether the menu bar was, and the order of the modal and raise calls; with
// programmable answers (a button clicked, a field's edit, a radio pick, a window's close box).
struct DialogMock : Backend {
  std::vector<std::string> windows, disabled_windows, texts, listed, log;
  bool bar_disabled = false;
  int disabled = 0;
  std::string click, close_title;
  MessageEdit message_ret{};
  StringEdit input_ret{};
  IndexEdit radio_ret{};
  bool own_picker = false; // a picker of its own, which a file dialog never asks
  int picker_asked = 0;

  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.keyboard = true;
    return c;
  }
  void begin_frame() override {
    windows.clear();
    disabled_windows.clear();
    texts.clear();
    log.clear();
    bar_disabled = false;
  }
  bool begin_main_menu_bar() override {
    if (disabled > 0)
      bar_disabled = true;
    return false;
  }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  void begin_disabled() override { ++disabled; }
  void end_disabled() override { --disabled; }
  void next_window_modal() override { log.push_back("modal"); }
  void focus_next_window() override { log.push_back("raise"); }
  bool begin_window(const char *t, const char *, const Size &, float, bool *p_open) override {
    windows.emplace_back(t);
    log.push_back(std::string("window:") + t);
    if (disabled > 0)
      disabled_windows.emplace_back(t);
    if (p_open && close_title == t)
      *p_open = false;
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { texts.emplace_back(t); }
  void text_line_colored(const char *t, const float *) override { texts.emplace_back(t); }
  void text_value(const char *l, const std::string &v) override {
    texts.push_back(std::string(l) + ": " + v);
  }
  void separator() override {}
  bool button(const char *l) override { return click == l; }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *, bool) override { return {}; }
  IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  DoubleEdit slider_double(const char *, const char *, double, double, double,
                           const char *) override {
    return {};
  }
  IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  IndexEdit radio(const char *, int, const std::vector<std::string> &options, bool) override {
    listed = options;
    return std::exchange(radio_ret, IndexEdit{});
  }
  StringEdit input_text(const char *, const char *, const std::string &, bool) override {
    return std::exchange(input_ret, StringEdit{});
  }
  MessageEdit message_input(const char *, const char *, const std::string &,
                            const MessageInputOptions &) override {
    return std::exchange(message_ret, MessageEdit{});
  }
  bool pick_files(const FilePickRequest &, FilePickDone) override {
    ++picker_asked;
    return false;
  }
  bool shows(const std::string &title) const {
    return std::find(windows.begin(), windows.end(), title) != windows.end();
  }
  bool shown_disabled(const std::string &title) const {
    return std::find(disabled_windows.begin(), disabled_windows.end(), title) !=
           disabled_windows.end();
  }
  bool said(const std::string &text) const {
    for (const std::string &t : texts)
      if (t.find(text) != std::string::npos)
        return true;
    return false;
  }
  // Where `entry` is in this frame's log (log.size() when it is not).
  std::size_t at(const std::string &entry) const {
    return static_cast<std::size_t>(std::find(log.begin(), log.end(), entry) - log.begin());
  }
};

// A key's value, read through links (a document's data.<name> is a link to the store's node).
std::string sval(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findThroughLinks(path);
  return n ? n->value() : std::string();
}

// Every value under `n`, and its children's, as text: what a program could read.
std::string all_values(cvc::state &n) {
  std::string all = n.fullName() + "=" + n.value() + "\n";
  for (const std::string &c : n.children())
    all += all_values(n(c));
  return all;
}

void frames(Runtime &rt, int n) {
  for (int i = 0; i < n; ++i) {
    rt.render();
    rt.drain();
  }
}

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 10000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

template <class Pred> bool drain_until(AppRuntime &art, Pred pred, int budget_ms = 30000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
  while (std::chrono::steady_clock::now() < deadline && !pred()) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

// Run `program` as a button's action, beside `others`: one frame with the button clicked.
void run(Runtime &rt, DialogMock &mb, const std::string &program, std::vector<Widget> others = {}) {
  others.push_back(button("Go", program));
  rt.set_root(group(std::move(others)));
  mb.click = "Go";
  rt.render();
  rt.drain();
  mb.click.clear();
}

// A folder of files, removed at the end.
struct TempDir {
  fs::path path;
  explicit TempDir(const std::string &tag) {
    path = fs::temp_directory_path() /
           ("cvc_dialogs_test_" + tag + "_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
    path = fs::weakly_canonical(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  void write(const std::string &name, const std::string &bytes) const {
    fs::create_directories((path / name).parent_path());
    std::ofstream(path / name, std::ios::binary) << bytes;
  }
  std::string str() const { return path_utf8(path); }
};

// A DSL string literal holding `s`.
std::string lit(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"')
      out.push_back('\\');
    out.push_back(c);
  }
  return out + "\"";
}

Widget modal_window(const std::string &title, const std::string &id) {
  Widget w = window(title, {text("Sure?")});
  w.id = id;
  w.modal = true;
  return w;
}

} // namespace

// ---- (message-box) ---------------------------------------------------------------------------

TEST(AriadneMessageBox, AProgramGetsTheLabelOfTheButtonPressed) {
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  run(rt, mb,
      "(state-set \"a\" (message-box \"Ban this user?\" (dict \"kind\" \"question\" \"buttons\" "
      "(list \"Ban\" \"Cancel\"))))");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Question")) << "the kind names it";
  EXPECT_TRUE(mb.said("Ban this user?"));
  EXPECT_EQ(sval(app, "a"), "") << "the program waits for the user";
  mb.click = "Cancel";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "a") == "Cancel"; }));
  mb.click.clear();
  frames(rt, 1);
  EXPECT_FALSE(mb.shows("Question")) << "it closes with the answer";
}

TEST(AriadneMessageBox, ItsFieldEditsTheKeyEnterPressesTheFirstButtonAndItsCloseBoxIsNoAnswer) {
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  run(rt, mb,
      "(state-set \"a\" (message-box \"Why?\" (dict \"title\" \"Ban\" \"input\" \"reason\" "
      "\"buttons\" \"Ban, Cancel\")))");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Ban"));
  mb.message_ret.changed = true;
  mb.message_ret.value = "spam";
  frames(rt, 1);
  EXPECT_EQ(sval(app, "reason"), "spam") << "the field writes its key as the user types";
  mb.message_ret.submitted = true;
  mb.message_ret.value = "spam links";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "a") == "Ban"; }));
  EXPECT_EQ(sval(app, "reason"), "spam links");

  // A password field, and the close box: "".
  run(rt, mb,
      "(begin (state-set \"b\" \"waiting\") (state-set \"b\" (message-box \"Sure?\" (dict "
      "\"input\" \"pin\" \"password\" #t))))");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Message"));
  mb.input_ret.changed = true;
  mb.input_ret.value = "1234";
  frames(rt, 1);
  EXPECT_EQ(sval(app, "pin"), "1234");
  mb.close_title = "Message";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "b").empty(); }));
  mb.close_title.clear();

  // Enter in a password field presses the first button too.
  run(rt, mb,
      "(begin (state-set \"c\" \"waiting\") (state-set \"c\" (message-box \"PIN?\" (dict "
      "\"input\" \"pin\" \"password\" #t \"buttons\" \"Unlock, Cancel\"))))");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Message"));
  mb.input_ret.committed = true;
  mb.input_ret.entered = true;
  mb.input_ret.value = "4321";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "c") == "Unlock"; }));
  EXPECT_EQ(sval(app, "pin"), "4321");
}

TEST(AriadneMessageBox, MisusedOptionsAreErrorsAtTheCall) {
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  run(rt, mb,
      "(begin (state-set \"kind\" (try (message-box \"x\" (dict \"kind\" \"loud\")) (catch (e) "
      "(get-attr e \"message\"))))"
      " (state-set \"opt\" (try (message-box \"x\" (dict \"colour\" \"red\")) (catch (e) "
      "(get-attr e \"message\"))))"
      " (state-set \"text\" (try (message-box 3) (catch (e) (get-attr e \"message\")))))");
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "text").empty(); }));
  EXPECT_NE(sval(app, "kind").find("info, warning, error or question"), std::string::npos)
      << sval(app, "kind");
  EXPECT_NE(sval(app, "opt").find("no option 'colour'"), std::string::npos) << sval(app, "opt");
  EXPECT_NE(sval(app, "text").find("is a string"), std::string::npos) << sval(app, "text");
  frames(rt, 1);
  EXPECT_FALSE(mb.shows("Message")) << "no box opened for a misused call";
}

// ---- modal windows -------------------------------------------------------------------------

TEST(AriadneModal, AModalWindowTakesTheInputFromTheOthersAndTheMenuBar) {
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  rt.set_root(
      group({menubar({}), window("Main", {text("x")}), modal_window("Confirm", "confirm")}));
  rt.render();
  // Its first frame: the backend is told it is modal, then it is raised, then begun.
  ASSERT_TRUE(mb.shows("Confirm"));
  EXPECT_LT(mb.at("modal"), mb.at("raise"));
  EXPECT_LT(mb.at("raise"), mb.at("window:Confirm"));
  rt.render();
  EXPECT_TRUE(mb.shown_disabled("Main")) << "a window under the modal one takes no input";
  EXPECT_FALSE(mb.shown_disabled("Confirm"));
  EXPECT_TRUE(mb.bar_disabled) << "nor does the menu bar";
  EXPECT_EQ(mb.at("raise"), mb.log.size()) << "raised only as it opens";

  // Closed (its close box writes tree.confirm.open), the others take input again.
  cvc::state::instance(app)("tree.confirm.open").value(0);
  frames(rt, 2);
  EXPECT_FALSE(mb.shows("Confirm"));
  EXPECT_FALSE(mb.shown_disabled("Main"));
  EXPECT_FALSE(mb.bar_disabled);
}

TEST(AriadneModal, TheModalWindowOpenedLastIsOnTop) {
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  cvc::state::instance(app)("tree.second.open").value(0);
  rt.set_root(group({window("Main", {text("x")}), modal_window("First", "first"),
                     modal_window("Second", "second")}));
  frames(rt, 2);
  EXPECT_FALSE(mb.shown_disabled("First"));
  EXPECT_TRUE(mb.shown_disabled("Main"));
  cvc::state::instance(app)("tree.second.open").value(1); // a modal opened from the first
  frames(rt, 2);
  EXPECT_FALSE(mb.shown_disabled("Second"));
  EXPECT_TRUE(mb.shown_disabled("First")) << "under the one opened after it";
  EXPECT_TRUE(mb.shown_disabled("Main"));
  cvc::state::instance(app)("tree.second.open").value(0);
  frames(rt, 2);
  EXPECT_FALSE(mb.shown_disabled("First")) << "on top again once the second closes";
}

TEST(AriadneModal, ADialogIsOverEveryWindowOfTheDocumentAndTheDialogsUnderIt) {
  TempDir dir("stack");
  dir.write("a.txt", "a");
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  const std::vector<Widget> doc{window("Main", {text("x")}), modal_window("Confirm", "confirm")};
  run(rt, mb, "(state-set \"f\" (length (file-dialog (dict \"dir\" " + lit(dir.str()) + "))))",
      doc);
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Open file"));
  EXPECT_TRUE(mb.shown_disabled("Main"));
  EXPECT_TRUE(mb.shown_disabled("Confirm")) << "a modal window of the document's too";
  EXPECT_FALSE(mb.shown_disabled("Open file"));
  // A message box over the file dialog: the file dialog is under it, disabled.
  run(rt, mb, "(state-set \"m\" (message-box \"Wait\"))", doc);
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Message"));
  EXPECT_TRUE(mb.shown_disabled("Open file"));
  EXPECT_FALSE(mb.shown_disabled("Message"));
  mb.click = "OK";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "m") == "OK"; }));
  mb.click.clear();
  frames(rt, 1);
  EXPECT_FALSE(mb.shown_disabled("Open file")) << "on top again";
  mb.close_title = "Open file";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "f") == "0"; }));
}

// ---- (file-dialog) ---------------------------------------------------------------------------

TEST(AriadneFileDialog, ALocalDocumentPicksAFileAsAHandleNeverThroughTheSystemDialog) {
  TempDir dir("local");
  dir.write("head.rawiv", "not really a volume");
  dir.write("notes.txt", "x");
  cvc::app app;
  Runtime rt(app, "");
  DialogMock mb;
  mb.own_picker = true;
  rt.set_backend(&mb);
  run(rt, mb,
      "(begin (set r (file-dialog (dict \"title\" \"Open volume\" \"accept\" (list \".rawiv\") "
      "\"dir\" " +
          lit(dir.str()) +
          "))) (state-set \"n\" (length r)) (state-set \"h\" (get-attr (nth r 0) \"handle\")) "
          "(state-set \"name\" (get-attr (nth r 0) \"name\")))");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Open volume"));
  EXPECT_EQ(mb.picker_asked, 0) << "the file dialog is the Runtime's own, everywhere";
  EXPECT_TRUE(mb.said("Folder: " + dir.str()));
  ASSERT_EQ(mb.listed.size(), 2u); // "..", head.rawiv
  EXPECT_EQ(mb.listed[1], "head.rawiv  (19 B)");
  mb.click = "Open"; // the file chosen in the list
  ASSERT_TRUE(pump_until(rt, [&] { return !sval(app, "h").empty(); }));
  mb.click.clear();
  EXPECT_EQ(sval(app, "n"), "1");
  EXPECT_EQ(sval(app, "name"), "head.rawiv");
  EXPECT_TRUE(picked_files(app).find(sval(app, "h")));
  EXPECT_EQ(all_values(cvc::state::instance(app)).find(dir.str()), std::string::npos)
      << "no host path reaches the program";
}

TEST(AriadneFileDialog, ASandboxedDocumentListsOnlyItsOwnFiles) {
  TempDir dir("sandbox");
  dir.write("doc/data/inner.txt", "inside");
  dir.write("outside.txt", "outside");
  cvc::app app;
  ScopePrincipal p;
  p.principal = "file:" + path_utf8(dir.path / "doc");
  p.host_verbs = {"file-dialog"}; // granted by name (the shell entry's verbs:)
  ASSERT_EQ(set_scope_principal(app, "ui.doc", p), "");
  Runtime rt(app, "ui.doc");
  DialogMock mb;
  rt.set_backend(&mb);
  run(rt, mb,
      "(begin (set r (file-dialog)) (state-set \"n\" (length r)) (if (> (length r) 0) "
      "(state-set \"name\" (get-attr (nth r 0) \"name\"))))");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Open file"));
  EXPECT_TRUE(mb.said("Folder: " + path_utf8(dir.path / "doc")));
  ASSERT_FALSE(mb.listed.empty());
  EXPECT_EQ(mb.listed[0], "data/") << "no .. at the top of its files";
  // Out of its files by "..", or by a path, is refused.
  for (const std::string &out :
       {std::string("../outside.txt"), path_utf8(dir.path / "outside.txt")}) {
    mb.message_ret.submitted = true;
    mb.message_ret.value = out;
    frames(rt, 2);
    EXPECT_TRUE(mb.said("That is outside this document's files")) << out;
    EXPECT_EQ(sval(app, "ui.doc.n"), "");
  }
  mb.message_ret.submitted = true;
  mb.message_ret.value = "data/inner.txt";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.doc.n") == "1"; }));
  EXPECT_EQ(sval(app, "ui.doc.name"), "inner.txt");
}

TEST(AriadneFileDialog, TheFileDialogWidgetWritesTheHandleAndRunsItsAction) {
  TempDir dir("widget");
  dir.write("a.txt", "abc");
  cvc::app app;
  const LoadResult lr = load_string(app, "meta: {min_libcvc: 4.0.0}\n"
                                         "root:\n"
                                         "  - file_dialog: Pick a note\n"
                                         "    accept: .txt\n"
                                         "    dir: " +
                                             dir.str() +
                                             "\n"
                                             "    show: ui.open\n"
                                             "    bind: ui.file\n"
                                             "    on: (state-set \"opened\" (get-attr (file-info "
                                             "(state-get \"ui.file\")) \"name\"))\n");
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  ASSERT_TRUE(lr.ok) << lr.error;
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  rt.set_root(lr.root);
  frames(rt, 2);
  EXPECT_FALSE(mb.shows("Pick a note")) << "closed until its key is true";
  cvc::state::instance(app)("ui.open").value(1);
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Pick a note"));
  mb.message_ret.submitted = true;
  mb.message_ret.value = "a.txt";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "opened") == "a.txt"; }));
  EXPECT_EQ(sval(app, "ui.file").rfind("file:", 0), 0u) << sval(app, "ui.file");
  EXPECT_EQ(sval(app, "ui.open"), "0") << "the answer closes it";
  frames(rt, 1);
  EXPECT_FALSE(mb.shows("Pick a note"));

  // Opened again and cancelled: "" and its action runs again.
  cvc::state::instance(app)("opened").value("");
  cvc::state::instance(app)("ui.open").value(1);
  frames(rt, 2);
  mb.click = "Cancel";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ui.open") == "0"; }));
  mb.click.clear();
  EXPECT_EQ(sval(app, "ui.file"), "");
}

TEST(AriadneMessageBox, TheMessageBoxWidgetOpensWithItsKeyAndClosesWhenTheKeyDoes) {
  cvc::app app;
  const LoadResult lr =
      load_string(app, "meta: {min_libcvc: 4.0.0}\n"
                       "root:\n"
                       "  - window: Main\n"
                       "    children: [ { text: x } ]\n"
                       "  - message_box: Ban this user?\n"
                       "    title: Ban\n"
                       "    kind: warning\n"
                       "    buttons: [Ban, Cancel]\n"
                       "    input: ban.reason\n"
                       "    show: ban.ask\n"
                       "    bind: ban.answer\n"
                       "    on: (state-set \"ban.done\" (state-get \"ban.answer\"))\n"
                       "  - window: Edit\n"
                       "    id: edit\n"
                       "    modal: true\n"
                       "    children: [ { text: y } ]\n");
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  ASSERT_TRUE(lr.ok) << lr.error;
  for (const std::string &w : lr.warnings)
    EXPECT_EQ(w.find("schema"), std::string::npos) << w; // the schema knows the new keys
  cvc::state::instance(app)("tree.edit.open").value(0);
  Runtime rt(app, "");
  DialogMock mb;
  rt.set_backend(&mb);
  rt.set_root(lr.root);
  frames(rt, 2);
  EXPECT_FALSE(mb.shows("Ban"));
  cvc::state::instance(app)("ban.ask").value("true");
  frames(rt, 2);
  ASSERT_TRUE(mb.shows("Ban"));
  EXPECT_TRUE(mb.said("Ban this user?"));
  EXPECT_TRUE(mb.shown_disabled("Main"));
  // Its key turned false first: closed with no answer, no action.
  cvc::state::instance(app)("ban.ask").value("false");
  frames(rt, 2);
  EXPECT_FALSE(mb.shows("Ban"));
  EXPECT_FALSE(mb.shown_disabled("Main"));
  EXPECT_EQ(sval(app, "ban.done"), "");
  // Again, typed into and answered.
  cvc::state::instance(app)("ban.ask").value("true");
  frames(rt, 2);
  mb.message_ret.changed = true;
  mb.message_ret.value = "spam";
  frames(rt, 1);
  mb.click = "Ban";
  ASSERT_TRUE(pump_until(rt, [&] { return sval(app, "ban.done") == "Ban"; }));
  mb.click.clear();
  EXPECT_EQ(sval(app, "ban.reason"), "spam");
  EXPECT_EQ(sval(app, "ban.ask"), "0");
  // The window loaded with modal: true is modal.
  cvc::state::instance(app)("tree.edit.open").value(1);
  frames(rt, 2);
  EXPECT_TRUE(mb.shown_disabled("Main"));
  EXPECT_FALSE(mb.shown_disabled("Edit"));
}

TEST(AriadneDialogs, TwoAppsDoNotShareTheirDialogs) {
  cvc::app a, b;
  Runtime ra(a, ""), rb(b, "");
  DialogMock ma, mbk;
  ra.set_backend(&ma);
  rb.set_backend(&mbk);
  run(ra, ma, "(state-set \"x\" (message-box \"In a\"))");
  frames(ra, 2);
  frames(rb, 2);
  EXPECT_TRUE(ma.shows("Message"));
  EXPECT_FALSE(mbk.shows("Message"));
  EXPECT_TRUE(mbk.disabled_windows.empty());
}

// ---- (data-open) -----------------------------------------------------------------------------

namespace {

// A document with no widgets of note, run by an AppRuntime under ui.doc, for the data verbs.
struct DataDoc {
  TempDir dir;
  cvc::app app;
  DialogMock mb;
  std::unique_ptr<AppRuntime> art;
  explicit DataDoc(const std::string &tag) : dir(tag) {}
  bool start() {
    if (!AppRuntime::have_yaml())
      return false;
    dir.write("doc.ari", "meta: {min_libcvc: 4.0.0}\nroot: [ { text: x } ]\n");
    art = std::make_unique<AppRuntime>(app, "ui.doc");
    art->set_backend(mb);
    art->load(path_utf8(dir.path / "doc.ari"));
    return true;
  }
  // Run `program`; "" when it ended well, else how it failed.
  std::string run(const std::string &program) {
    std::string how = "running";
    art->run_program(program, [&](const std::string &h) { how = h; });
    drain_until(*art, [&] { return how != "running"; });
    return how;
  }
  std::string volume_file(const std::string &name, int x, int y, int z) {
    cvc::volume v(app, cvc::dimension(x, y, z), cvc::Float);
    v.fill(2.0);
    const std::string p = path_utf8(dir.path / name);
    std::error_code ec;
    fs::remove(dir.path / name, ec); // a new file: the writer writes into one already there
    cvc::writeVolumeFile(app, v, p);
    return p;
  }
};

std::shared_ptr<const cvc::volume> volume_at(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findThroughLinks(path);
  if (!n)
    return nullptr;
  const boost::any d = n->data();
  const auto *v = boost::any_cast<std::shared_ptr<const cvc::volume>>(&d);
  return v ? *v : nullptr;
}

// A file whose reads answer later, each from a thread of its own, and in pieces of at most
// `piece` bytes: as a page's File read for a worker does, slower.
class LaterFile : public FileSource {
public:
  LaterFile(std::string name, std::string bytes, std::size_t piece)
      : name_(std::move(name)), bytes_(std::move(bytes)), piece_(piece) {}
  ~LaterFile() override {
    std::lock_guard<std::mutex> lock(m_);
    for (std::thread &t : threads_)
      t.join();
  }
  std::string name() const override { return name_; }
  std::uint64_t size() const override { return bytes_.size(); }
  std::string type() const override { return "application/octet-stream"; }
  bool reads_async() const override { return true; }
  void read(std::uint64_t offset, std::size_t length, ReadDone done) override {
    std::lock_guard<std::mutex> lock(m_);
    ++reads;
    threads_.emplace_back([this, offset, length, done = std::move(done)] {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      const std::size_t at =
          static_cast<std::size_t>(std::min<std::uint64_t>(offset, bytes_.size()));
      done(bytes_.substr(at, std::min(length, piece_)), std::string());
    });
  }
  int reads = 0;

private:
  std::string name_, bytes_;
  std::size_t piece_;
  std::mutex m_;
  std::vector<std::thread> threads_;
};

std::string read_all(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

} // namespace

TEST(AriadneDataOpen, APickedVolumeBecomesADatasetOnTheStateTree) {
  DataDoc d("open");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::string path = d.volume_file("head.rawiv", 4, 3, 2);
  const std::string h = picked_files(d.app).add(local_file_source(path));
  ASSERT_EQ(h, "file:1");
  EXPECT_EQ(d.run("(state-set \"store\" (data-open \"vol\" " + lit(h) + "))"), "");
  const std::shared_ptr<DataStore> store = DataStore::of(d.app);
  ASSERT_TRUE(store->wait("ui.doc.data.vol", 30.0))
      << data_status(d.app, "ui.doc.data.vol") << sval(d.app, "ui.doc.data.vol.error");
  EXPECT_EQ(sval(d.app, "ui.doc.data.vol.uri"), "picked:1/head.rawiv");
  EXPECT_EQ(sval(d.app, "ui.doc.data.vol.as"), "volume") << "by its name";
  EXPECT_EQ(sval(d.app, "ui.doc.data.vol.rev"), "1");
  EXPECT_FALSE(sval(d.app, "ui.doc.store").empty());
  const std::shared_ptr<const cvc::volume> v = volume_at(d.app, "ui.doc.data.vol.volume");
  ASSERT_TRUE(v);
  EXPECT_EQ(v->XDim(), 4u);
  EXPECT_EQ(v->YDim(), 3u);
  EXPECT_EQ(v->ZDim(), 2u);
  EXPECT_EQ(all_values(cvc::state::instance(d.app)).find(d.dir.str()), std::string::npos)
      << "no host path on the state tree";

  // The dict file-dialog returns names it too, and the same file is one dataset.
  EXPECT_EQ(d.run("(data-open \"again\" (file-info " + lit(h) + "))"), "");
  EXPECT_EQ(store->resolve("ui.doc.data.again"), store->resolve("ui.doc.data.vol"));
}

TEST(AriadneDataOpen, AFileWhoseReadsAnswerLaterIsReadASliceAtATime) {
  DataDoc d("later");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::string bytes = read_all(d.volume_file("ct.rawiv", 8, 8, 8));
  ASSERT_GT(bytes.size(), 2048u);
  auto later = std::make_shared<LaterFile>("ct.rawiv", bytes, 1000);
  const std::string h = picked_files(d.app).add(later);
  EXPECT_EQ(d.run("(data-open \"ct\" " + lit(h) + " \"volume\")"), "");
  ASSERT_TRUE(DataStore::of(d.app)->wait("ui.doc.data.ct", 30.0))
      << sval(d.app, "ui.doc.data.ct.error");
  EXPECT_GE(later->reads, 3) << "a piece at a time";
  const std::shared_ptr<const cvc::volume> v = volume_at(d.app, "ui.doc.data.ct.volume");
  ASSERT_TRUE(v);
  EXPECT_EQ(v->ZDim(), 8u);
}

TEST(AriadneDataOpen, AReloadReadsTheFileAgainAndOneThatChangedSizeFails) {
  DataDoc d("reload");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::string path = d.volume_file("v.rawiv", 3, 3, 3);
  const std::string h = picked_files(d.app).add(local_file_source(path));
  EXPECT_EQ(d.run("(data-open \"v\" " + lit(h) + ")"), "");
  const std::shared_ptr<DataStore> store = DataStore::of(d.app);
  ASSERT_TRUE(store->wait("ui.doc.data.v", 30.0));
  EXPECT_EQ(d.run("(data-reload \"v\")"), "");
  ASSERT_TRUE(drain_until(*d.art, [&] { return sval(d.app, "ui.doc.data.v.rev") == "2"; }));
  d.volume_file("v.rawiv", 5, 5, 5); // another size since it was picked
  EXPECT_EQ(d.run("(data-reload \"v\")"), "");
  EXPECT_FALSE(store->wait("ui.doc.data.v", 30.0));
  EXPECT_EQ(sval(d.app, "ui.doc.data.v.status"), "error");
  EXPECT_NE(sval(d.app, "ui.doc.data.v.error").find("changed"), std::string::npos)
      << sval(d.app, "ui.doc.data.v.error");
}

// (data-close NAME), arirov's File > Close: data.NAME goes. A picked file's dataset goes from the
// store, its volume with it, once no other name links it (two names on one handle: the first
// close keeps it for the second); one (data-new) made goes at once; one loaded from a URI stays in
// the store, for whoever else shares it by its path.
TEST(AriadneDataOpen, ClosingADatasetFreesWhatTheProgramOwns) {
  DataDoc d("close");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::shared_ptr<DataStore> store = DataStore::of(d.app);
  cvc::state &root = cvc::state::instance(d.app);
  const auto closes = [&](const std::string &name) {
    EXPECT_EQ(d.run("(state-set \"closed\" (if (data-close " + lit(name) + ") \"yes\" \"no\"))"),
              "");
    return sval(d.app, "ui.doc.closed");
  };
  const std::string path = d.volume_file("head.rawiv", 4, 3, 2);
  const std::string h = picked_files(d.app).add(local_file_source(path));
  EXPECT_EQ(d.run("(data-open \"vol\" " + lit(h) + ")"), "");
  EXPECT_EQ(d.run("(data-open \"again\" " + lit(h) + ")"), "");
  ASSERT_TRUE(store->wait("ui.doc.data.vol", 30.0));
  const std::string picked = store->resolve("ui.doc.data.vol");
  ASSERT_FALSE(picked.empty());
  EXPECT_EQ(closes("vol"), "yes");
  EXPECT_EQ(store->resolve("ui.doc.data.vol"), "");
  EXPECT_TRUE(root.findDescendantShared(picked)) << "\"again\" still names it";
  EXPECT_TRUE(volume_at(d.app, "ui.doc.data.again.volume"));
  EXPECT_EQ(closes("again"), "yes");
  EXPECT_FALSE(root.findDescendantShared(picked)) << "nothing names it: its volume goes";
  EXPECT_EQ(closes("again"), "no");

  EXPECT_EQ(d.run("(state-set \"made\" (data-new \"made\"))"), "");
  const std::string made = sval(d.app, "ui.doc.made");
  ASSERT_TRUE(root.findDescendantShared(made));
  EXPECT_EQ(closes("made"), "yes");
  EXPECT_FALSE(root.findDescendantShared(made));
  EXPECT_NE(d.run("(data-put \"made\" \"volume\" (state-data-get \"x\"))"), "");

  EXPECT_EQ(d.run("(data-load \"loaded\" " + lit(path) + ")"), "");
  ASSERT_TRUE(store->wait("ui.doc.data.loaded", 30.0));
  const std::string loaded = store->resolve("ui.doc.data.loaded");
  EXPECT_EQ(closes("loaded"), "yes");
  EXPECT_EQ(store->resolve("ui.doc.data.loaded"), "");
  EXPECT_TRUE(root.findDescendantShared(loaded)) << "a URI's dataset stays in the store";
  EXPECT_EQ(sval(d.app, loaded + ".status"), "ready");

  EXPECT_NE(d.run("(data-close \"a.b\")"), "");
  EXPECT_NE(d.run("(data-close)"), "");
}

TEST(AriadneDataOpen, MisuseIsAnErrorAndASandboxedCallerOpensOnlyListedFormats) {
  DataDoc d("misuse");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::string unknown = d.run("(data-open \"v\" \"file:99\")");
  EXPECT_NE(unknown.find("no file this app holds"), std::string::npos) << unknown;
  const std::string number = d.run("(data-open \"v\" 3)");
  EXPECT_NE(number.find("FILE is a handle"), std::string::npos) << number;
  const std::string name = d.run("(data-open \"a.b\" \"file:1\")");
  EXPECT_NE(name.find("not a dataset name"), std::string::npos) << name;

  // A sandboxed mount granted the verb: only the sandbox's formats.
  d.dir.write("mod/mod.ari", "meta: {min_libcvc: 4.0.0}\nroot: [ { text: m } ]\n");
  ScopePrincipal p;
  p.principal = "file:" + path_utf8(d.dir.path / "mod");
  p.host_verbs = {"data-open"};
  ASSERT_EQ(set_scope_principal(d.app, "ui.doc", p), "");
  // An .obj is not one (it can name other files: ARIADNE_SHELL.md 4.12); .ply and .stl are.
  const std::string obj = picked_files(d.app).add(memory_file_source("shape.obj", "v 0 0 0\n"));
  const std::string refused = d.run("(data-open \"s\" " + lit(obj) + ")");
  EXPECT_NE(refused.find("data-open:"), std::string::npos) << refused;
  EXPECT_TRUE(DataStore::of(d.app)->resolve("ui.doc.data.s").empty());
  const std::string ok =
      picked_files(d.app).add(local_file_source(d.volume_file("ok.rawiv", 2, 2, 2)));
  EXPECT_EQ(d.run("(data-open \"ok\" " + lit(ok) + ")"), "");
  ASSERT_TRUE(DataStore::of(d.app)->wait("ui.doc.data.ok", 30.0))
      << sval(d.app, "ui.doc.data.ok.error");
}

// File > Open as a document writes it (examples/ariadne/documents/open_volume.ari, without its
// scene): a menu sets the file dialog's key, the pick's handle goes to its bind:, and its on: opens
// the file into data.vol.
TEST(AriadneDataOpen, ADocumentsFileDialogOpensTheVolumeThePersonPicks) {
  DataDoc d("document");
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.volume_file("ct.rawiv", 6, 5, 4);
  d.dir.write("doc.ari", "meta: {min_libcvc: 4.0.0}\n"
                         "windows:\n"
                         "  - file_dialog: Open a volume\n"
                         "    accept: [.rawiv, .mrc]\n"
                         "    dir: " +
                             d.dir.str() +
                             "\n"
                             "    show: ui.open\n"
                             "    bind: ui.file\n"
                             "    on: (if (!= (state-get \"ui.file\") \"\") (data-open \"vol\" "
                             "(state-get \"ui.file\")))\n"
                             "  - window: Volume\n"
                             "    children:\n"
                             "      - text: status\n"
                             "        bind: data.vol.status\n");
  d.art = std::make_unique<AppRuntime>(d.app, "ui.doc");
  d.art->set_backend(d.mb);
  d.art->load(path_utf8(d.dir.path / "doc.ari"));
  EXPECT_EQ(d.run("(state-set \"ui.open\" #t)"), ""); // File > Open...
  for (int i = 0; i < 3; ++i) {
    d.art->runtime().render();
    d.art->drain();
  }
  ASSERT_TRUE(d.mb.shows("Open a volume"));
  EXPECT_TRUE(d.mb.shown_disabled("Volume")) << "the dialog is modal";
  d.mb.click = "Open"; // ct.rawiv, the file chosen in the list
  ASSERT_TRUE(drain_until(*d.art, [&] {
    d.art->runtime().render();
    return !sval(d.app, "ui.doc.ui.file").empty();
  }));
  d.mb.click.clear();
  ASSERT_TRUE(
      drain_until(*d.art, [&] { return DataStore::of(d.app)->wait("ui.doc.data.vol", 0.01); }))
      << sval(d.app, "ui.doc.data.vol.status") << " " << sval(d.app, "ui.doc.data.vol.error");
  const std::shared_ptr<const cvc::volume> v = volume_at(d.app, "ui.doc.data.vol.volume");
  ASSERT_TRUE(v);
  EXPECT_EQ(v->XDim(), 6u);
  EXPECT_EQ(sval(d.app, "ui.doc.data.vol.uri"), "picked:1/ct.rawiv");
}

// ---- (file-dialog (dict "save" #t ...)) and (data-save PATH HANDLE)
// ------------------------------

namespace {

// A DataDoc whose programs run while its frames are drawn, as a dialog needs.
struct SaveDoc : DataDoc {
  using DataDoc::DataDoc;
  std::string how;
  void text_at(const std::string &path, const std::string &bytes) {
    cvc::state::instance(app)(path).data(boost::any(bytes));
  }
  void begin(const std::string &program) {
    how = "running";
    art->run_program(program, [this](const std::string &h) { how = h; });
    draw(3);
  }
  void draw(int n) {
    for (int i = 0; i < n; ++i) {
      art->runtime().render();
      art->drain();
    }
  }
  void type(const std::string &name) { // in the name field, then Enter
    mb.message_ret.submitted = true;
    mb.message_ret.value = name;
    draw(2);
  }
  void press(const std::string &button) {
    mb.click = button;
    art->runtime().render();
    mb.click.clear();
    draw(2);
  }
  // Until the program has ended: "" when it ended well, else how it failed.
  std::string end() {
    drain_until(*art, [&] {
      art->runtime().render();
      return how != "running";
    });
    return how;
  }
  std::string read(const std::string &name) const { return read_all(path_utf8(dir.path / name)); }
  std::string val(const std::string &key) { return sval(app, "ui.doc." + key); }
};

// Save work.note where the user says, and note what the program saw.
std::string save_note(const std::string &dir, const std::string &options = std::string()) {
  return "(begin (set r (file-dialog (dict \"save\" #t \"name\" \"note.txt\" \"accept\" \".txt\" "
         "\"dir\" " +
         lit(dir) + " " + options +
         "))) (state-set \"n\" (length r)) (if (> (length r) 0) (begin "
         "(state-set \"h\" (get-attr (nth r 0) \"handle\")) "
         "(state-set \"name\" (get-attr (nth r 0) \"name\")) "
         "(state-set \"saved\" (if (data-save \"work.note\" (nth r 0)) \"yes\" \"no\")))))";
}

// A place whose writes answer later, from a thread: as a browser page's private files do.
class LaterTarget : public FileTarget {
public:
  explicit LaterTarget(std::string error) : error_(std::move(error)) {}
  ~LaterTarget() override {
    for (std::thread &t : threads_)
      t.join();
  }
  std::string name() const override { return "later.txt"; }
  std::string type() const override { return "text/plain"; }
  bool writes_async() const override { return true; }
  void write(std::string bytes, WriteDone done) override {
    threads_.emplace_back([this, bytes = std::move(bytes), done = std::move(done)] {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      written = bytes;
      done(error_);
    });
  }
  std::string written;

private:
  std::string error_;
  std::vector<std::thread> threads_;
};

} // namespace

TEST(AriadneSaveDialog, APlaceToSaveIsAHandleAndDataSaveWritesThere) {
  SaveDoc d("save");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.text_at("ui.doc.work.note", "hello");
  d.dir.write("out/old.txt", "old");
  d.begin(save_note(d.dir.str()));
  ASSERT_TRUE(d.mb.shows("Save as"));
  EXPECT_EQ(d.mb.picker_asked, 0);
  EXPECT_TRUE(d.mb.said("Folder: " + d.dir.str()));
  // Into a folder, and the name stays: Save takes it there.
  d.type("out");
  EXPECT_TRUE(d.mb.said("out"));
  d.press("Save");
  EXPECT_EQ(d.end(), "");
  EXPECT_FALSE(d.mb.shows("Save as"));
  EXPECT_EQ(d.val("n"), "1");
  EXPECT_EQ(d.val("name"), "note.txt");
  EXPECT_EQ(d.val("saved"), "yes");
  EXPECT_EQ(d.read("out/note.txt"), "hello");
  EXPECT_EQ(all_values(cvc::state::instance(d.app)).find(d.dir.str()), std::string::npos)
      << "no host path reaches the program";
  // The handle saves there again without asking, says what it is, and reads nothing.
  d.text_at("ui.doc.work.note", "again");
  const std::string h = d.val("h");
  EXPECT_EQ(h.rfind("file:", 0), 0u) << h;
  EXPECT_EQ(d.run("(data-save \"work.note\" " + lit(h) + ")"), "");
  EXPECT_EQ(d.read("out/note.txt"), "again");
  EXPECT_EQ(d.run("(state-set \"info\" (get-attr (file-info " + lit(h) + ") \"name\"))"), "");
  EXPECT_EQ(d.val("info"), "note.txt");
  EXPECT_FALSE(picked_files(d.app).find(h));
  EXPECT_NE(d.run("(data-open \"v\" " + lit(h) + ")").find("no file this app holds"),
            std::string::npos);
  EXPECT_NE(d.run("(data-save-files \"v\" " + lit(h) + ")").find("not a handle"),
            std::string::npos);
  // Forgotten, it is no place any more, and makes no file of its own name.
  EXPECT_EQ(d.run("(file-forget " + lit(h) + ")"), "");
  EXPECT_NE(d.run("(data-save \"work.note\" " + lit(h) + ")").find("no place to save"),
            std::string::npos);
  // Cancelled: nothing picked, nothing written.
  d.begin(save_note(d.dir.str()));
  d.press("Cancel");
  EXPECT_EQ(d.end(), "");
  EXPECT_EQ(d.val("n"), "0");
  EXPECT_FALSE(fs::exists(d.dir.path / "note.txt"));
}

TEST(AriadneSaveDialog, AFileThereIsReplacedOnlyOnceTheUserSaysSo) {
  SaveDoc d("replace");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.text_at("ui.doc.work.note", "new");
  d.dir.write("note.txt", "old");
  d.dir.write("sub.txt/inner.txt", "x");
  d.begin(save_note(d.dir.str()));
  d.press("Replace"); // no such button before the question
  ASSERT_TRUE(d.mb.shows("Save as"));
  d.press("Save");
  ASSERT_TRUE(d.mb.shows("Save as")) << "it asks first";
  EXPECT_TRUE(d.mb.said("note.txt is there already. Replace it?"));
  d.press("Keep it");
  EXPECT_FALSE(d.mb.said("is there already"));
  EXPECT_EQ(d.how, "running");
  // Names it does not take, and one it completes.
  d.type("note.pdf");
  EXPECT_TRUE(d.mb.said("note.pdf is not one of: .txt"));
  d.type("none/x.txt");
  EXPECT_TRUE(d.mb.said("No such folder: none/x.txt"));
  d.type("note");
  EXPECT_TRUE(d.mb.said("note.txt is there already")) << ".txt was added";
  EXPECT_EQ(d.read("note.txt"), "old");
  // Another name typed ends the question.
  d.mb.message_ret.changed = true;
  d.mb.message_ret.value = "other.txt";
  d.draw(2);
  EXPECT_FALSE(d.mb.said("is there already"));
  // A file picked from the list is asked about too.
  ASSERT_EQ(d.mb.listed.size(), 3u); // "..", sub.txt/, note.txt
  d.mb.radio_ret = {true, true, 2};
  d.draw(2);
  d.press("Save");
  EXPECT_TRUE(d.mb.said("note.txt is there already"));
  d.press("Replace");
  EXPECT_EQ(d.end(), "");
  EXPECT_EQ(d.val("saved"), "yes");
  EXPECT_EQ(d.read("note.txt"), "new");
}

TEST(AriadneSaveDialog, ASandboxedDocumentSavesOnlyAmongItsFilesAndWhereItWasLet) {
  SaveDoc d("sandbox");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.dir.write("mod/mine.txt", "mine");
  const fs::path outside = d.dir.path / "outside.txt";
  const std::string local =
      picked_files(d.app).add_target(local_file_target(path_utf8(outside)), "local");
  ScopePrincipal p;
  p.principal = "file:" + path_utf8(d.dir.path / "mod");
  p.host_verbs = {"file-dialog", "data-save", "file-forget"};
  ASSERT_EQ(set_scope_principal(d.app, "ui.doc", p), "");
  d.text_at("ui.doc.work.note", "note");
  // A place the user picked for another document is none of this one's.
  EXPECT_NE(d.run("(data-save \"work.note\" " + lit(local) + ")").find("no place to save"),
            std::string::npos);
  // Nor is one outside its files, had it been given one.
  const std::string out =
      picked_files(d.app).add_target(local_file_target(path_utf8(outside)), p.principal);
  const std::string why = d.run("(data-save \"work.note\" " + lit(out) + ")");
  EXPECT_NE(why.find("'outside.txt' is outside the files"), std::string::npos) << why;
  EXPECT_EQ(why.find(path_utf8(outside.parent_path())), why.find(p.principal.substr(5)))
      << "it names no folder but its own principal's: " << why;
  EXPECT_FALSE(fs::exists(outside));
  // Nor does it let go of the other document's place.
  EXPECT_EQ(d.run("(state-set \"gone\" (if (file-forget " + lit(local) + ") \"yes\" \"no\"))"), "");
  EXPECT_EQ(d.val("gone"), "no");
  EXPECT_NE(picked_files(d.app).find_target(local, "local"), nullptr);
  d.begin("(begin (set r (file-dialog (dict \"save\" #t \"name\" \"a.txt\"))) "
          "(state-set \"saved\" (if (data-save \"work.note\" (nth r 0)) \"yes\" \"no\")))");
  ASSERT_TRUE(d.mb.shows("Save as"));
  for (const std::string &bad : {std::string("../outside.txt"), path_utf8(outside)}) {
    d.type(bad);
    EXPECT_TRUE(d.mb.said("That is outside this document's files")) << bad;
  }
  d.type("b.txt");
  EXPECT_EQ(d.end(), "");
  EXPECT_EQ(d.val("saved"), "yes");
  EXPECT_EQ(d.read("mod/b.txt"), "note");
  EXPECT_FALSE(fs::exists(outside));
}

// A document whose files were fetched has no folder of its own to write in: it is told so as the
// dialog would open, and no place is asked for.
TEST(AriadneSaveDialog, ARemoteDocumentIsNotAskedForAPlaceItMayNotWrite) {
  SaveDoc d("remote");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.dir.write("cache/main.txt", "fetched");
  ScopePrincipal p;
  p.principal = "remote:https://apps.example.org";
  p.files_root = path_utf8(d.dir.path / "cache");
  p.host_verbs = {"file-dialog", "data-save"};
  ASSERT_EQ(set_scope_principal(d.app, "ui.doc", p), "");
  d.text_at("ui.doc.work.note", "note");
  d.begin("(file-dialog (dict \"save\" #t \"name\" \"a.txt\"))");
  EXPECT_FALSE(d.mb.shows("Save as"));
  const std::string why = d.end();
  EXPECT_NE(why.find("no directory of its own to save in"), std::string::npos) << why;
  EXPECT_EQ(why.find("cache"), std::string::npos) << why;
}

// A save goes into a new file that takes the old one's place once it is whole, so one that fails
// part way leaves the old file: another name for the old file still reads what it held.
TEST(AriadneSaveDialog, ASaveReplacesTheFileOnceItIsWhole) {
  const TempDir dir("whole");
  dir.write("a.txt", "old");
  std::error_code ec;
  fs::create_hard_link(dir.path / "a.txt", dir.path / "was.txt", ec);
  const bool linked = !ec;
  const auto save = [&](const fs::path &at, const std::string &bytes) {
    std::string why = "not answered";
    local_file_target(path_utf8(at))->write(bytes, [&](std::string e) { why = std::move(e); });
    return why;
  };
  EXPECT_EQ(save(dir.path / "a.txt", "new"), "");
  EXPECT_EQ(read_all(path_utf8(dir.path / "a.txt")), "new");
  if (linked) {
    EXPECT_EQ(read_all(path_utf8(dir.path / "was.txt")), "old");
  }
  EXPECT_EQ(save(dir.path / "b.txt", "first"), "");
  EXPECT_EQ(read_all(path_utf8(dir.path / "b.txt")), "first");
  EXPECT_NE(save(dir.path / "none" / "c.txt", "x"), "") << "a folder that is not there";
  // A file that may not be written stays as it is.
  fs::permissions(dir.path / "b.txt",
                  fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                  fs::perm_options::remove, ec);
  if (!std::ofstream(dir.path / "b.txt", std::ios::app)) { // root writes it all the same
    EXPECT_NE(save(dir.path / "b.txt", "second"), "");
    EXPECT_EQ(read_all(path_utf8(dir.path / "b.txt")), "first");
  }
  fs::permissions(dir.path / "b.txt", fs::perms::owner_write, fs::perm_options::add, ec);
  int files = 0;
  for (const auto &e : fs::directory_iterator(dir.path)) {
    EXPECT_EQ(path_utf8(e.path().filename()).find(".saving-"), std::string::npos);
    ++files;
  }
  EXPECT_EQ(files, linked ? 3 : 2);
}

TEST(AriadneSaveDialog, AProgramWaitsForAPlaceThatAnswersLater) {
  SaveDoc d("later");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.text_at("ui.doc.work.note", "later");
  const auto good = std::make_shared<LaterTarget>("");
  const auto bad = std::make_shared<LaterTarget>("later.txt: the disk is full");
  const std::string g = picked_files(d.app).add_target(good, "local");
  const std::string b = picked_files(d.app).add_target(bad, "local");
  EXPECT_EQ(
      d.run("(state-set \"ok\" (if (data-save \"work.note\" " + lit(g) + ") \"yes\" \"no\"))"), "");
  EXPECT_EQ(d.val("ok"), "yes");
  EXPECT_EQ(good->written, "later") << "written by the time the verb returned";
  const std::string why = d.run("(data-save \"work.note\" " + lit(b) + ")");
  EXPECT_NE(why.find("the disk is full"), std::string::npos) << why;
}

// An app's settings as a file, the way VolumeRover's property map goes: a subtree as JSON text
// through data-save, and back through data-open, each key with its type.
TEST(AriadneSaveDialog, ASettingsSubtreeGoesToAFileAndBack) {
  SaveDoc d("settings");
  if (!d.start())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = d.dir.path / "map.json";
  const std::string to =
      picked_files(d.app).add_target(local_file_target(path_utf8(file)), "local");
  EXPECT_EQ(d.run("(begin (state-put \"settings.iso\" 0.25) (state-put \"settings.steps\" 12) "
                  "(state-put \"settings.view.grid\" #t) "
                  "(state-put \"settings.name\" \"caf\xc3\xa9 \\\"1\\\"\") "
                  "(state-data-set \"work.map\" (state-json \"settings\")) "
                  "(data-save \"work.map\" " +
                  lit(to) + "))"),
            "");
  ASSERT_NE(d.read("map.json").find("\"iso\""), std::string::npos) << d.read("map.json");
  // Changed since, and one key is gone.
  EXPECT_EQ(d.run("(begin (state-put \"settings.iso\" 0.75) (state-delete \"settings.view\") "
                  "(state-set \"settings.name\" \"x\"))"),
            "");
  const std::string from = picked_files(d.app).add(local_file_source(path_utf8(file)));
  EXPECT_EQ(d.run("(data-open \"map\" " + lit(from) + " \"text\")"), "");
  ASSERT_TRUE(DataStore::of(d.app)->wait("ui.doc.data.map", 30.0))
      << sval(d.app, "ui.doc.data.map.error");
  EXPECT_EQ(d.run("(state-from-json \"settings\" (state-get \"data.map.text\"))"), "");
  EXPECT_EQ(d.run("(state-set \"same\" (if (and (= (state-ref \"settings.iso\") 0.25) "
                  "(= (state-ref \"settings.steps\") 12) (state-ref \"settings.view.grid\") "
                  "(= (state-ref \"settings.name\") \"caf\xc3\xa9 \\\"1\\\"\")) \"yes\" \"no\"))"),
            "");
  EXPECT_EQ(d.val("same"), "yes") << d.val("settings.iso") << " " << d.val("settings.steps") << " "
                                  << d.val("settings.view.grid") << " " << d.val("settings.name");
}

TEST(AriadneSaveDialog, TheWidgetAsksForAPlaceWithTheNameItsExpressionGives) {
  SaveDoc d("widget");
  if (!AppRuntime::have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  d.dir.write("doc.ari", "meta: {min_libcvc: 4.0.0}\n"
                         "windows:\n"
                         "  - file_dialog: Save the note\n"
                         "    save: true\n"
                         "    name: '(string.join (list (state-get \"ui.what\") \".txt\") \"\")'\n"
                         "    accept: [.txt]\n"
                         "    dir: " +
                             d.dir.str() +
                             "\n"
                             "    show: ui.open\n"
                             "    bind: ui.place\n"
                             "    on: (if (!= (state-get \"ui.place\") \"\") (data-save "
                             "\"work.note\" (state-get \"ui.place\")))\n"
                             "  - window: Note\n"
                             "    children: [ { text: x } ]\n");
  d.art = std::make_unique<AppRuntime>(d.app, "ui.doc");
  d.art->set_backend(d.mb);
  for (const std::string &w : d.art->load(path_utf8(d.dir.path / "doc.ari")))
    ADD_FAILURE() << w; // the schema knows save: and name:
  d.text_at("ui.doc.work.note", "widget");
  EXPECT_EQ(d.run("(begin (state-set \"ui.what\" \"draft\") (state-set \"ui.open\" #t))"), "");
  d.draw(3);
  ASSERT_TRUE(d.mb.shows("Save the note"));
  d.press("Save");
  ASSERT_TRUE(drain_until(*d.art, [&] { return fs::exists(d.dir.path / "draft.txt"); }))
      << "ui.place " << d.val("ui.place") << ", ui.open " << d.val("ui.open") << ": "
      << ::testing::PrintToString(d.mb.texts);
  d.draw(2);
  EXPECT_EQ(d.read("draft.txt"), "widget");
  EXPECT_EQ(d.val("ui.open"), "0");
  // Closed without one: "" at its bind:, and nothing is written.
  EXPECT_EQ(d.run("(begin (state-set \"ui.what\" \"second\") (state-set \"ui.open\" #t))"), "");
  d.draw(3);
  d.press("Cancel");
  EXPECT_EQ(d.val("ui.place"), "");
  EXPECT_FALSE(fs::exists(d.dir.path / "second.txt"));
}
