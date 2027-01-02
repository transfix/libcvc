// requires: and has? (roadmap §7.6, §16.3): what a document needs from its host. The free-head scan
// that derives what a program calls, the capability tokens, Runtime::has / has_function, (has? ...)
// inside programs, and AppRuntime::load's preflight (a missing requirement fails the load, an
// optional one warns, an unprovided call warns).

#include "temp_path.h"

#include <algorithm>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/host_info.h>
#include <cvc/ariadne/loader.h> // LoadResult (a load hook's argument)
#include <cvc/ariadne/requires.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/script_engine.h> // a stub Python engine, for the python tokens
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/types.h>
#ifdef CVC_ENABLE_WS
#include <cvc/state/state_transport_ws.h> // relay.wss
#endif
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

#define REQUIRE_YAML()                                                                             \
  do {                                                                                             \
    if (!AppRuntime::have_yaml())                                                                  \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

fs::path write_doc(const std::string &name, const std::string &text) {
  const fs::path dir = cvc_test::process_temp_path("ariadne_requires_test");
  fs::create_directories(dir);
  const fs::path p = dir / (name + ".ari");
  std::ofstream(p) << text;
  return p;
}

bool any_contains(const std::vector<std::string> &v, const std::string &needle) {
  for (const std::string &s : v)
    if (s.find(needle) != std::string::npos)
      return true;
  return false;
}

// A backend that reports chosen capabilities. FtxuiBackend (real or the no-FTXUI stub) supplies the
// rest of the interface; nothing here draws.
class CapsBackend : public FtxuiBackend {
public:
  explicit CapsBackend(Capabilities c) : c_(c) {}
  Capabilities capabilities() const override { return c_; }

private:
  Capabilities c_;
};

} // namespace

// ---- free_heads ---------------------------------------------------------------------------------

TEST(AriadneRequires, FreeHeadsAreTheCallsAProgramMakes) {
  EXPECT_EQ(free_heads("(gl-bind-stream \"cam\" (state-get \"x\"))"),
            (std::vector<std::string>{"gl-bind-stream", "state-get"}));
  EXPECT_EQ(free_heads("(room-join \"a\") (room-join \"b\")"),
            (std::vector<std::string>{"room-join"})); // each name once, every form scanned
}

TEST(AriadneRequires, FreeHeadsSkipSpecialFormsQuotesAndBoundNames) {
  // Special forms are not calls; quoted data is never called.
  EXPECT_EQ(free_heads("(if (> 1 0) (begin (quote (not-a-call 1))) 0)"),
            (std::vector<std::string>{">"}));
  // lambda / let / for bind names; a call through one is not a host function.
  EXPECT_EQ(free_heads("(let ((f (lambda (g) (g 1)))) (f (lambda (x) x)))"),
            (std::vector<std::string>{}));
  EXPECT_EQ(free_heads("(for item (list 1 2) (item))"), (std::vector<std::string>{"list"}));
  // defun / set / defclass define names the program then calls, even before the definition.
  EXPECT_EQ(free_heads("(helper 1) (defun helper (x) (* x 2))"), (std::vector<std::string>{"*"}));
  EXPECT_EQ(free_heads("(set h (lambda () 1)) (h)"), (std::vector<std::string>{}));
  EXPECT_EQ(free_heads("(defclass Box (init (self v) (set-attr self \"v\" v))) (Box 1)"),
            (std::vector<std::string>{"set-attr"}));
  // catch binds its variable; catch / finally are not calls.
  EXPECT_EQ(free_heads("(try (risky) (catch (NameError e) (e)) (finally (cleanup)))"),
            (std::vector<std::string>{"risky", "cleanup"}));
}

TEST(AriadneRequires, FreeHeadsOfANonProgramAreEmpty) {
  EXPECT_TRUE(free_heads("").empty());
  EXPECT_TRUE(free_heads("quit").empty());        // a bare event name, not a program
  EXPECT_TRUE(free_heads("(unbalanced").empty()); // its parse error surfaces when it runs
}

// ---- capability tokens --------------------------------------------------------------------------

TEST(AriadneRequires, CapabilityTokensReadTheHostFacts) {
  EXPECT_TRUE(is_capability_token("gl.scene"));
  EXPECT_TRUE(is_capability_token("raster.bitmap"));
  EXPECT_FALSE(is_capability_token("state-get"));
  for (const CapabilityToken &t : capability_tokens())
    EXPECT_TRUE(is_capability_token(t.name)) << t.name;

  HostFacts f;
  EXPECT_FALSE(capability_holds("gl.scene", f));
  f.scene = true;
  f.caps.terminal = true;
  f.caps.kitty = true;
  EXPECT_TRUE(capability_holds("gl.scene", f));
  EXPECT_TRUE(capability_holds("term", f));
  EXPECT_TRUE(capability_holds("term.kitty", f));
  EXPECT_FALSE(capability_holds("term.sixel", f));
  EXPECT_FALSE(capability_holds("gl.shaders", f));
  EXPECT_FALSE(capability_holds("no.such.token", f));
}

// relay.wss is a fact of the build (transfix/libcvc#2093): it holds where a relay's WebSocket
// dials wss://, natively through libcurl's TLS.
TEST(AriadneRequires, RelayWssHoldsWhereTheBuildDialsWss) {
  EXPECT_TRUE(is_capability_token("relay.wss"));
  HostFacts f;
#if defined(CVC_REQUIRE_WSS)
  EXPECT_TRUE(capability_holds("relay.wss", f)) << "CVC_REQUIRE_WSS: this build must dial wss://";
#elif defined(CVC_ENABLE_WS)
  EXPECT_EQ(capability_holds("relay.wss", f), cvc::state_transport_ws::dials_wss());
#else
  EXPECT_FALSE(capability_holds("relay.wss", f));
#endif
}

// A Python that has only numpy, as an engine answers the tokens.
class NumpyOnlyEngine : public ScriptEngine {
public:
  std::string language() const override { return "python"; }
  bool has_module(const std::string &module) const override { return module == "numpy"; }
  void load_block(const ScriptBlock &, ScriptLane &, std::vector<std::string> &) override {}
};

// A script language's tokens answer from the engine a scripting host registered (arix and ariglx
// embed Python), not from HostFacts; elsewhere they fail, and the error says which hosts run it.
TEST(AriadneRequires, ScriptLanguageTokensHoldOnlyWithItsEngine) {
  cvc::app app, other_app;
  HostFacts f, other;
  f.app = &app;
  other.app = &other_app;
  EXPECT_TRUE(is_capability_token("python"));
  EXPECT_TRUE(is_capability_token("python.numpy"));
  EXPECT_FALSE(is_capability_token("python."));
  EXPECT_FALSE(capability_holds("python", f));
  EXPECT_FALSE(capability_holds("python.numpy", f));
  EXPECT_EQ(capability_hint(app, "python.numpy"),
            "a document's python runs in the scripting hosts, arix, ariglx or arisrvx");
  EXPECT_EQ(capability_hint(app, "gl.scene"), "");

  register_script_engine(app, std::make_shared<NumpyOnlyEngine>());
  EXPECT_TRUE(capability_holds("python", f));
  EXPECT_TRUE(capability_holds("python.numpy", f));
  EXPECT_FALSE(capability_holds("python.scipy", f));
  EXPECT_EQ(capability_hint(app, "python"), ""); // this host runs it
  EXPECT_FALSE(capability_holds("python", other)) << "another app's documents see the engine";
  EXPECT_FALSE(capability_holds("python", HostFacts{})) << "facts with no app";
  unregister_script_engine(app, "python");
  EXPECT_FALSE(capability_holds("python", f));
}

// GLSL runs in the scene's renderer and in the UI, and the two are separate facts. arigl --terminal
// is the case that splits them: an offscreen GL scene behind a text UI.
TEST(AriadneRequires, SceneShadersAndUiShadersAreSeparateTokens) {
  HostFacts terminal; // arigl --terminal: a GL scene adapter, a terminal backend
  terminal.scene = true;
  terminal.scene_shaders = true;
  terminal.caps.terminal = true;
  EXPECT_TRUE(capability_holds("gl.scene", terminal));
  EXPECT_TRUE(capability_holds("gl.scene.shaders", terminal));
  EXPECT_FALSE(capability_holds("gl.ui.shaders", terminal));
  EXPECT_FALSE(capability_holds("gl.shaders", terminal)); // both, and the UI has none

  HostFacts window = terminal; // arigl in a GL window
  window.caps.terminal = false;
  window.caps.glsl = true;
  EXPECT_TRUE(capability_holds("gl.scene.shaders", window));
  EXPECT_TRUE(capability_holds("gl.ui.shaders", window));
  EXPECT_TRUE(capability_holds("gl.shaders", window));

  HostFacts plain; // ari: no scene adapter, a terminal backend
  plain.caps.terminal = true;
  EXPECT_FALSE(capability_holds("gl.scene.shaders", plain));
  EXPECT_FALSE(capability_holds("gl.ui.shaders", plain));
}

// ---- Runtime::has / has_function
// -----------------------------------------------------------------

TEST(AriadneRequires, RuntimeKnowsWhatProgramsCanCall) {
  cvc::app app;
  Runtime rt(app, "ui.req");
  EXPECT_TRUE(rt.has_function("state-get"));    // a state intrinsic
  EXPECT_TRUE(rt.has_function("string.split")); // the stdlib
  EXPECT_TRUE(rt.has_function("if"));           // a special form
  EXPECT_TRUE(rt.has_function("has?"));
  EXPECT_FALSE(rt.has_function("gl-bind-stream-that-does-not-exist"));
  const std::vector<std::string> names = rt.program_names();
  EXPECT_TRUE(std::find(names.begin(), names.end(), "state-set") != names.end());

  // A provider registered later is seen without a refresh: the registry's generation moved.
  register_action_intrinsics(
      app,
      [](std::shared_ptr<cvc::state_exec::environment> env, cvc::state_exec::intrinsics_context &) {
        cvc::state_exec::builtins::register_fn(
            env, "req-test-verb",
            [](std::span<const cvc::state_exec::value_t>) { return cvc::state_exec::value_t(); });
      });
  EXPECT_TRUE(rt.has_function("req-test-verb"));
  clear_action_intrinsics(app);
  EXPECT_FALSE(rt.has_function("req-test-verb"));
}

TEST(AriadneRequires, HasAnswersTokensFunctionsAndWidgetTypes) {
  cvc::app app;
  Runtime rt(app, "ui.req");
  Capabilities c;
  c.terminal = true;
  CapsBackend be(c);
  rt.set_backend(&be);
  EXPECT_TRUE(rt.has("term"));
  EXPECT_FALSE(rt.has("gl.shaders"));
  EXPECT_FALSE(rt.has("gl.scene"));
  rt.set_scene_shaders(true);
  EXPECT_FALSE(rt.has("gl.scene.shaders")); // no scene, so no scene shaders
  rt.set_scene_capable(true);
  EXPECT_TRUE(rt.has("gl.scene"));
  EXPECT_TRUE(rt.has("gl.scene.shaders"));
  EXPECT_FALSE(rt.has("gl.ui.shaders"));
  EXPECT_TRUE(rt.has("state-get"));
  EXPECT_TRUE(rt.has("slider_int")); // a built-in widget type
  EXPECT_FALSE(rt.has("no-such-thing"));
}

TEST(AriadneRequires, TheTerminalBackendIsATerminal) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FtxuiBackend be;
  const Capabilities c = be.capabilities();
  EXPECT_TRUE(c.terminal);
  EXPECT_FALSE(c.glsl);
  EXPECT_FALSE(c.bitmap); // half-blocks until a probe (or the host) says kitty / Sixel
  TermGraphics g;
  g.kitty = true;
  be.set_terminal_graphics(g);
  EXPECT_TRUE(be.capabilities().kitty);
  EXPECT_TRUE(be.capabilities().bitmap); // Auto image mode resolves to kitty pixels
}

// A widget the terminal backend draws itself (arigl --terminal's stream_view) is one a document
// can require. register_widget works in the no-FTXUI stub too.
TEST(AriadneRequires, ATerminalBackendWidgetIsAKnownType) {
  cvc::app app;
  Runtime rt(app, "ui.req");
  FtxuiBackend be;
  rt.set_backend(&be);
  EXPECT_FALSE(rt.has("req-test-term-widget"));
  be.register_widget(app, "req-test-term-widget",
                     [](const std::string &, const Widget &) { return CustomEdit{}; });
  EXPECT_TRUE(rt.has("req-test-term-widget"));
}

// ---- AppRuntime::load preflight
// ------------------------------------------------------------------

TEST(AriadneRequires, AMissingRequirementFailsTheLoadNamingEveryOne) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req"); // no SceneAdapter: no gl.scene
  const fs::path doc = write_doc("missing", "requires: [gl.scene, state-get, frobnicate]\n"
                                            "windows:\n"
                                            "  - window: W\n"
                                            "    children:\n"
                                            "      - text: hi\n");
  try {
    art.load(doc.string());
    FAIL() << "the load should have failed";
  } catch (const std::runtime_error &e) {
    const std::string what = e.what();
    EXPECT_NE(what.find("gl.scene"), std::string::npos) << what;
    EXPECT_NE(what.find("frobnicate"), std::string::npos) << what;
    EXPECT_EQ(what.find("state-get"), std::string::npos) << what; // that one is provided
  }
}

// Every host plays an arena:, except in a relay's server document: requiring it there fails the
// load.
TEST(AriadneRequires, AnArenaHoldsExceptInARelaysDocument) {
  EXPECT_TRUE(is_capability_token("arena"));
  HostFacts f;
  f.arena = false;
  EXPECT_FALSE(capability_holds("arena", f));
  f.arena = true;
  EXPECT_TRUE(capability_holds("arena", f));

  REQUIRE_YAML();
  const fs::path doc = write_doc("arena", "meta: { min_libcvc: \"0.0.0\" }\n"
                                          "requires: [arena]\n"
                                          "arena: { kind: bricks@1 }\n"
                                          "root:\n"
                                          "  - text: hi\n");
  {
    cvc::app app;
    AppRuntime art(app, "ui.req");
    EXPECT_NO_THROW(art.load(doc.string()));
    EXPECT_TRUE(art.runtime().has("arena"));
  }
  cvc::app app;
  AppRuntime art(app, "ui.req");
  art.runtime().set_relay_document(true);
  EXPECT_FALSE(art.runtime().has("arena"));
  try {
    art.load(doc.string());
    FAIL() << "the load should have failed";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("arena"), std::string::npos) << e.what();
  }
}

// A host extension's load hook sees the parsed document before its requires: is checked, so a
// function it registers there (a scripting host's python: exports) satisfies requires: and the
// scan of what init: calls; and a stock host names the scripting hosts for a document that needs
// Python.
TEST(AriadneRequires, ALoadHookRunsBeforeRequiresIsChecked) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req");
  const fs::path doc = write_doc("load_hook", "requires: [triple]\n"
                                              "init: (state-set \"x\" (triple 2))\n"
                                              "windows:\n"
                                              "  - window: W\n"
                                              "    children:\n"
                                              "      - text: hi\n");
  std::string hooked;
  art.add_load_hook([&](LoadResult &lr, const std::string &path) {
    hooked = path;
    art.register_function(
        "triple", [](std::span<const cvc::state_exec::value_t> args) -> cvc::state_exec::value_t {
          return cvc::state_exec::value_t(std::get<int64_t>(args[0].v) * 3);
        });
    lr.warnings.push_back("from the hook");
  });
  std::vector<std::string> warns;
  ASSERT_NO_THROW(warns = art.load(doc.string()));
  EXPECT_EQ(hooked, doc.string());
  EXPECT_TRUE(any_contains(warns, "from the hook"));
  EXPECT_FALSE(any_contains(warns, "triple")) << "the scan saw the hook's function";
  EXPECT_EQ(val(app, "ui.req.x"), "6");

  const fs::path py = write_doc("needs_python", "requires: [python]\n"
                                                "python: |\n"
                                                "  x = 1\n"
                                                "windows:\n"
                                                "  - window: W\n"
                                                "    children:\n"
                                                "      - text: hi\n");
  AppRuntime stock(app, "ui.stock");
  try {
    stock.load(py.string());
    FAIL() << "a stock host has no Python";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("scripting hosts, arix, ariglx or arisrvx"),
              std::string::npos)
        << e.what();
  }
}

// (has? ...) in init: answers for what init: can call (ARIADNE_SPEC.md 11.1): the runtime's own
// verbs (app-open, app-close) are not bound there, so it is false for them, where calling one
// would be a NameError; a builtin and a host function are true. A program run later still has the
// runtime's verbs, and has? there says so.
TEST(AriadneRequires, HasInInitAnswersForWhatInitCanCall) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req");
  art.register_function(
      "triple", [](std::span<const cvc::state_exec::value_t> args) -> cvc::state_exec::value_t {
        return cvc::state_exec::value_t(std::get<int64_t>(args[0].v) * 3);
      });
  const fs::path doc = write_doc(
      "init_has", "init: (begin (state-set \"verb\" (if (has? \"app-open\") \"yes\" \"no\"))"
                  " (state-set \"close\" (if (has? \"app-close\") \"yes\" \"no\"))"
                  " (state-set \"builtin\" (if (has? \"state-set\") \"yes\" \"no\"))"
                  " (state-set \"host\" (if (has? \"triple\") \"yes\" \"no\")))\n"
                  "windows:\n"
                  "  - window: W\n"
                  "    children:\n"
                  "      - text: hi\n");
  ASSERT_NO_THROW(art.load(doc.string()));
  EXPECT_EQ(val(app, "ui.req.verb"), "no");
  EXPECT_EQ(val(app, "ui.req.close"), "no");
  EXPECT_EQ(val(app, "ui.req.builtin"), "yes");
  EXPECT_EQ(val(app, "ui.req.host"), "yes");
  EXPECT_TRUE(art.runtime().has("app-open")) << "an action has the runtime's verbs";
  EXPECT_FALSE(art.runtime().has_in_init("app-open"));
  EXPECT_TRUE(art.runtime().has_in_init("if")) << "a special form";
}

// A frame hook runs at the end of every drain(), after the document's programs.
TEST(AriadneRequires, AFrameHookRunsAfterEachDrain) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req");
  const fs::path doc = write_doc("frame_hook", "init: (state-set \"n\" \"seeded\")\n"
                                               "windows:\n"
                                               "  - window: W\n"
                                               "    children:\n"
                                               "      - text: hi\n");
  ASSERT_NO_THROW(art.load(doc.string()));
  int frames = 0;
  std::string seen;
  art.add_frame_hook([&] {
    ++frames;
    seen = val(app, "ui.req.n");
  });
  art.drain();
  art.drain();
  EXPECT_EQ(frames, 2);
  EXPECT_EQ(seen, "seeded");
}

TEST(AriadneRequires, AnOptionalRequirementOnlyWarns) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req");
  const fs::path doc = write_doc("optional", "requires:\n"
                                             "  - state-get\n"
                                             "  - {name: gl.shaders, optional: true}\n"
                                             "windows:\n"
                                             "  - window: W\n"
                                             "    children:\n"
                                             "      - text: hi\n");
  std::vector<std::string> warns;
  ASSERT_NO_THROW(warns = art.load(doc.string()));
  EXPECT_TRUE(any_contains(warns, "optional requirement gl.shaders")) << warns.size();
}

// A scene adapter that realizes nothing and says its renderer runs shaders, as cvcGL's do (or,
// with shaders = false, that it does not, as an adapter that leaves runs_shaders alone).
struct ShaderSceneAdapter : SceneAdapter {
  bool shaders = true;
  bool runs_shaders() const override { return shaders; }
  void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

// arigl --terminal: the scene's shaders run, the UI's cannot. A document names which it needs.
TEST(AriadneRequires, ATerminalHostWithAGlSceneRunsSceneShadersOnly) {
  REQUIRE_YAML();
  cvc::app app;
  ShaderSceneAdapter scene;
  AppRuntime art(app, "ui.req", &scene);
  Capabilities c;
  c.terminal = true;
  CapsBackend be(c);
  art.set_backend(be);
  EXPECT_TRUE(art.runtime().has("gl.scene.shaders"));
  EXPECT_FALSE(art.runtime().has("gl.ui.shaders"));

  const std::string body = "windows:\n"
                           "  - window: W\n"
                           "    children:\n"
                           "      - text: hi\n";
  EXPECT_NO_THROW(
      art.load(write_doc("scene_shaders", "requires: [gl.scene.shaders]\n" + body).string()));
  for (const char *token : {"gl.ui.shaders", "gl.shaders"}) {
    try {
      art.load(write_doc("ui_shaders", std::string("requires: [") + token + "]\n" + body).string());
      ADD_FAILURE() << token << ": the load should have failed";
    } catch (const std::runtime_error &e) {
      EXPECT_NE(std::string(e.what()).find(token), std::string::npos) << e.what();
    }
  }
}

// A shader: block is an implicit gl.scene.shaders: a scene that does not run the document's GLSL
// warns at load, naming the nodes, unless the document listed the token itself.
TEST(AriadneRequires, AShaderBlockOnASceneWithoutShadersWarns) {
  REQUIRE_YAML();
  const std::string scene = "scene:\n"
                            "  nodes:\n"
                            "    - node: ground\n"
                            "      type: geometry\n"
                            "      source: { plane: { size: 10 } }\n"
                            "      shader: terrain_bump\n"
                            "      children:\n"
                            "        - node: bark\n"
                            "          type: geometry\n"
                            "          source: { plane: { size: 3 } }\n"
                            "          shader: { preset: bark }\n"
                            "    - node: plain\n"
                            "      type: geometry\n"
                            "      source: { plane: { size: 3 } }\n";
  const char *warning = "does not run the document's GLSL";
  cvc::app app;
  ShaderSceneAdapter plain;
  plain.shaders = false;
  AppRuntime art(app, "ui.req", &plain);
  std::vector<std::string> warns = art.load(write_doc("shaded", scene).string());
  EXPECT_TRUE(any_contains(warns, "scene nodes 'ground', 'bark' have shader: blocks"))
      << (warns.empty() ? "" : warns[0]);
  EXPECT_FALSE(any_contains(warns, "'plain'"));

  // Listed as optional, the requires: warning says it once; listed as required, the load fails.
  warns = art.load(
      write_doc("shaded_opt", "requires: [{name: gl.scene.shaders, optional: true}]\n" + scene)
          .string());
  EXPECT_FALSE(any_contains(warns, warning));
  EXPECT_TRUE(any_contains(warns, "optional requirement gl.scene.shaders"));
  EXPECT_THROW(art.load(write_doc("shaded_req", "requires: [gl.scene.shaders]\n" + scene).string()),
               std::runtime_error);

  // A scene that runs shaders, and a host with no scene at all (load says the scene is ignored),
  // have nothing to add.
  ShaderSceneAdapter gl;
  AppRuntime art_gl(app, "ui.req2", &gl);
  EXPECT_FALSE(any_contains(art_gl.load(write_doc("shaded_gl", scene).string()), warning));
  AppRuntime art_none(app, "ui.req3");
  EXPECT_FALSE(any_contains(art_none.load(write_doc("shaded_none", scene).string()), warning));
}

TEST(AriadneRequires, ACallTheHostLacksWarnsAtLoad) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req");
  art.register_verb("quit", [] {});
  const fs::path doc = write_doc("calls", "init: (state-set \"n\" \"1\")\n"
                                          "windows:\n"
                                          "  - window: W\n"
                                          "    children:\n"
                                          "      - button: Join\n"
                                          "        on: (room-join \"lobby\")\n"
                                          "      - button: Quit\n"
                                          "        on: (quit)\n");
  const std::vector<std::string> warns = art.load(doc.string());
  EXPECT_TRUE(any_contains(warns, "calls (room-join ...)")) << (warns.empty() ? "" : warns[0]);
  EXPECT_FALSE(any_contains(warns, "(quit ...)"));      // a registered verb
  EXPECT_FALSE(any_contains(warns, "(state-set ...)")); // an intrinsic
}

TEST(AriadneRequires, AProgramCanAskWithHas) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.req");
  const fs::path doc =
      write_doc("has", "init: |\n"
                       "  (begin\n"
                       "    (state-set \"scene\" (if (has? \"gl.scene\") \"yes\" \"no\"))\n"
                       "    (state-set \"fn\" (if (has? \"state-get\") \"yes\" \"no\"))\n"
                       "    (state-set \"none\" (if (has? 'no-such-fn) \"yes\" \"no\")))\n"
                       "windows:\n"
                       "  - window: W\n"
                       "    children:\n"
                       "      - text: hi\n");
  ASSERT_NO_THROW(art.load(doc.string()));
  EXPECT_EQ(val(app, "ui.req.scene"), "no"); // no SceneAdapter here
  EXPECT_EQ(val(app, "ui.req.fn"), "yes");
  EXPECT_EQ(val(app, "ui.req.none"), "no");
}

TEST(AriadneRequires, AReactiveExpressionCanAskWithHas) {
  REQUIRE_YAML();
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art(app, "ui.req"); // no SceneAdapter: (has? "gl.scene") is false
  art.set_backend(be);
  const fs::path doc = write_doc("reactive", "windows:\n"
                                             "  - window: W\n"
                                             "    children:\n"
                                             "      - text: scene-panel\n"
                                             "        visible_when: (has? \"gl.scene\")\n"
                                             "      - text: terminal-note\n"
                                             "        visible_when: (has? \"term\")\n");
  ASSERT_NO_THROW(art.load(doc.string()));
  art.drain();
  const std::string screen = be.render_to_string(art.runtime(), 60, 10);
  EXPECT_EQ(screen.find("scene-panel"), std::string::npos) << screen;
  EXPECT_NE(screen.find("terminal-note"), std::string::npos) << screen;
  EXPECT_TRUE(art.take_warnings().empty());
}

// ---- the host report (ari info / arigl info) ----------------------------------------------------

TEST(AriadneRequires, TheHostReportListsCapabilitiesAndFunctions) {
  cvc::app app;
  Runtime rt(app, "ui.req");
  Capabilities c;
  c.terminal = true;
  c.kitty = true;
  CapsBackend be(c);
  rt.set_backend(&be);
  HostInfo info = gather_host_info(rt, "ari");
  info.backend = "ftxui";
  EXPECT_EQ(info.runtime, "ari");
  EXPECT_FALSE(info.libcvc_version.empty());
  EXPECT_TRUE(info.graphics.kitty);
  EXPECT_EQ(info.capabilities.size(), capability_tokens().size());
  EXPECT_TRUE(std::find(info.functions.begin(), info.functions.end(), "state-get") !=
              info.functions.end());

  const std::string text = format_host_info(info, /*json=*/false, /*functions=*/false);
  EXPECT_NE(text.find("ari (libcvc "), std::string::npos) << text;
  EXPECT_NE(text.find("term.kitty        yes"), std::string::npos) << text;
  EXPECT_NE(text.find("gl.scene          no"), std::string::npos) << text;
  EXPECT_NE(text.find("gl.scene.shaders  no"), std::string::npos) << text;
  EXPECT_NE(text.find("functions programs can call: "), std::string::npos) << text;
  EXPECT_EQ(text.find("  state-get\n"), std::string::npos); // listed only with functions=true
  EXPECT_NE(format_host_info(info, false, true).find("  state-get\n"), std::string::npos);

  const std::string json = format_host_info(info, /*json=*/true, /*functions=*/false);
  EXPECT_NE(json.find("\"runtime\": \"ari\""), std::string::npos) << json;
  EXPECT_NE(json.find("\"term.kitty\": true"), std::string::npos) << json;
  EXPECT_NE(json.find("\"gl.scene\": false"), std::string::npos) << json;
  EXPECT_NE(json.find("\"state-get\""), std::string::npos) << json;
}
