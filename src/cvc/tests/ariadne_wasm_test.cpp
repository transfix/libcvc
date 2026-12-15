// WebAssembly guests in documents (src/ariadne_wasm; docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md
// §8.2-8.7, phase G1), on wasmtime, or on WAMR with binaryen (G3: the guests' text read and the
// guests transformed as they load, CVC_ARIADNE_WASM_WAMR): the CBOR codec; a wasm: block whose WAT
// guest's exports the document's programs call (each call an activation, parked on by the caller),
// each document its own guest's when two share an app; calls back into the lane under the
// document's chroot, and their narrowing; slices of gas charged as steps under the action caps; a
// yield; traps and fail() as WasmError; _initialize; re-entry, direct or through a document
// function, as a RecursionError; one activation per instance, the others waiting as with-lock
// waits; a frame hook; the block's load errors; host objects by handle (§8.4.1): volumes, meshes
// and height fields, read a region at a time, their handles dropped, narrowed by imports:, and a
// guest out of memory as a MemoryError; a guest's own copy of a volume written, and a new volume;
// the state imports (§8.4), the lane's state functions called in the guest's slice; pure exports,
// functions of the read lane (§8.6); and the gas pass (meter.h, G2), whose count is the same
// however a call is sliced. WASI preview 1 (§8.6.1, phase G6) too: the stubs every guest links, and
// the block's wasi: request. Clients' guests (§6.3, §8.6, phase G4): a relay's client's module run
// as its program (ServerDocument::run_client_guest), compiled on the pool, and what it may not do.

#include "guest_runtime.h"
#include "meter.h"
#include "value_cbor.h"
#include "wasm_engine.h"
#ifdef CVC_ARIADNE_WASM_WAMR
#include "wasm_transform.h"
#endif

#include <algorithm>
#include <boost/any.hpp>
#include <chrono>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h> // Runtime: the read lane (pure exports)
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/requires.h>
#include <cvc/ariadne/script_engine.h>
#include <cvc/ariadne/server_document.h> // clients' guests (G4)
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/volume/volume.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <initializer_list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifndef CVC_ARIADNE_WASM_WAMR
#include <wasmtime.h>
#endif

#if defined(_WIN32)
#include <process.h>
#define CVC_GETPID() ::_getpid()
#else
#include <unistd.h>
#define CVC_GETPID() ::getpid()
#endif

using namespace cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;

namespace {

#define REQUIRE_YAML()                                                                             \
  do {                                                                                             \
    if (!AppRuntime::have_yaml())                                                                  \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

// This process's own directory: ctest runs each case as its own process, several at once, and
// every SetUp rewrites guest.wat, so a shared directory let one case load the file while another
// had just truncated it ("expected at least one module field").
fs::path dir() {
  const fs::path d = fs::temp_directory_path() /
                     ("ariadne_wasm_test-" + std::to_string(static_cast<long long>(CVC_GETPID())));
  fs::create_directories(d);
  return d;
}

fs::path write(const std::string &name, const std::string &text) {
  const fs::path p = dir() / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// The test guest. Values cross as CBOR; an export takes (ptr, len) of its argument list and
// returns its result's (ptr << 32 | len).
const char kGuest[] = R"WAT(
(module
  (import "ari" "call" (func $call (param i32 i32 i32 i32) (result i64)))
  (import "ari" "reply" (func $reply (param i32)))
  (import "ari" "yield" (func $yield))
  (import "ari" "fail" (func $fail (param i32 i32)))
  (memory (export "memory") 1)
  (global $heap (mut i32) (i32.const 4096))
  (global $inits (mut i32) (i32.const 0))
  (func (export "_initialize") (global.set $inits (i32.add (global.get $inits) (i32.const 1))))
  (func $alloc (export "ari_alloc") (param $n i32) (result i32) (local $p i32)
    (local.set $p (global.get $heap))
    (global.set $heap (i32.add (global.get $heap) (local.get $n)))
    (local.get $p))
  (func $pack (param $p i32) (param $n i32) (result i64)
    (i64.or (i64.shl (i64.extend_i32_u (local.get $p)) (i64.const 32))
            (i64.extend_i32_u (local.get $n))))
  (func (export "echo") (param $p i32) (param $n i32) (result i64)
    (call $pack (local.get $p) (local.get $n)))
  (func (export "nothing") (param i32 i32) (result i64) (i64.const 0))
  (func (export "spin") (param i32 i32) (result i64) (local $i i32)
    (loop $l
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 3000000))))
    (i64.const 0))
  ;; Call the function named at [np, np+nl) with the arguments at [ap, ap+al); its result's CBOR,
  ;; or fail with its error's text.
  (func $ask (param $np i32) (param $nl i32) (param $ap i32) (param $al i32) (result i64)
    (local $r i64) (local $dst i32)
    (local.set $r (call $call (local.get $np) (local.get $nl) (local.get $ap) (local.get $al)))
    (local.set $dst (global.get $heap))
    (call $reply (local.get $dst))
    (if (i64.lt_s (local.get $r) (i64.const 0))
      (then (call $fail (local.get $dst) (i32.wrap_i64 (i64.sub (i64.const 0) (local.get $r))))
            (unreachable)))
    (global.set $heap (i32.add (global.get $heap) (i32.wrap_i64 (local.get $r))))
    (call $pack (local.get $dst) (i32.wrap_i64 (local.get $r))))
  (data (i32.const 16) "state-get")
  (data (i32.const 32) "\81\61x")
  (data (i32.const 48) "state-set")
  (data (i32.const 64) "\82\61y\62ok")
  (data (i32.const 80) "test-ping")
  (data (i32.const 96) "\80")
  (data (i32.const 112) "\07")
  (data (i32.const 128) "no route")
  (data (i32.const 144) "echo")
  (func (export "get-x") (param i32 i32) (result i64)
    (call $ask (i32.const 16) (i32.const 9) (i32.const 32) (i32.const 3)))
  (func (export "set-y") (param i32 i32) (result i64)
    (call $ask (i32.const 48) (i32.const 9) (i32.const 64) (i32.const 6)))
  (func (export "ping") (param i32 i32) (result i64)
    (call $ask (i32.const 80) (i32.const 9) (i32.const 96) (i32.const 1)))
  (func (export "nap") (param i32 i32) (result i64)
    (call $yield) (call $yield) (call $pack (i32.const 112) (i32.const 1)))
  (func (export "boom") (param i32 i32) (result i64) (unreachable))
  (func (export "refuse") (param i32 i32) (result i64)
    (call $fail (i32.const 128) (i32.const 8)) (i64.const 0))
  (func (export "inits") (param i32 i32) (result i64) (local $p i32)
    (local.set $p (call $alloc (i32.const 1)))
    (i32.store8 (local.get $p) (global.get $inits))
    (call $pack (local.get $p) (i32.const 1)))
  (func (export "self") (param i32 i32) (result i64)
    (call $ask (i32.const 144) (i32.const 4) (i32.const 96) (i32.const 1)))
  ;; At every load: (state-set "booted" "yes") through the host, refused or not (imports:).
  (data (i32.const 176) "\82\66booted\63yes")
  (func (export "ari_init") (param i32 i32) (result i64)
    (drop (call $call (i32.const 48) (i32.const 9) (i32.const 176) (i32.const 12)))
    (i64.const 0))
  ;; (relay): (bounce), the document's function, which may call back into the guest.
  (data (i32.const 192) "bounce")
  (func (export "relay") (param i32 i32) (result i64)
    (call $ask (i32.const 192) (i32.const 6) (i32.const 96) (i32.const 1)))
  ;; (test-keep event): hand a hook's argument list back to the host as it came.
  (data (i32.const 208) "test-keep")
  (func (export "keep") (param $p i32) (param $n i32) (result i64)
    (call $ask (i32.const 208) (i32.const 9) (local.get $p) (local.get $n)))
)
)WAT";

const char kExports[] =
    "[echo, nothing, spin, get-x, set-y, nap, boom, refuse, inits, self, relay]";

std::string doc(const std::string &wasm_extra = std::string()) {
  return "requires: [wasm]\n"
         "wasm:\n"
         "  module: guest.wat\n"
         "  export: " +
         std::string(kExports) + "\n" + wasm_extra +
         "root:\n"
         "  - text: hi\n";
}

// A guest whose (who) answers `n` (1 to 9, a CBOR small integer): which document's guest a call
// reached.
std::string who_guest(int n) {
  return "(module\n"
         "  (memory (export \"memory\") 1)\n"
         "  (func (export \"ari_alloc\") (param i32) (result i32) (i32.const 1024))\n"
         "  (data (i32.const 16) \"\\0" +
         std::to_string(n) +
         "\")\n"
         "  (func (export \"who\") (param i32 i32) (result i64)\n"
         "    (i64.const 68719476737)))\n"; // (16 << 32) | 1: the byte at 16
}

std::string who_doc(const std::string &module) {
  return "requires: [wasm, who]\n"
         "wasm:\n"
         "  module: " +
         module +
         "\n"
         "  export: [who]\n"
         "init: (state-set \"boot\" (who))\n"
         "root:\n"
         "  - text: hi\n";
}

class WasmEngineTest : public ::testing::Test {
protected:
  void SetUp() override {
    std::string error;
    engine = wasm::make_engine(error);
    ASSERT_TRUE(engine) << error; // a runtime's use_script_engine registers it on its app
    write("guest.wat", kGuest);
  }

  // Run `program` as an action of `art`'s document, draining until it ends: "" when it finished,
  // else why not. `drains` says how many drains it took.
  static std::string run(AppRuntime &art, const std::string &program, int *drains = nullptr) {
    bool ended = false;
    std::string how;
    art.run_program(program, [&](const std::string &h) {
      ended = true;
      how = h;
    });
    int n = 0;
    while (!ended && n < 200) {
      art.drain();
      ++n;
    }
    if (drains)
      *drains = n;
    return ended ? how : "never ended";
  }

  std::shared_ptr<ScriptEngine> engine;
};

} // namespace

// ── the codec ──────────────────────────────────────────────────────────────────────────────────

TEST(WasmCbor, ValuesRoundTrip) {
  const se::value_t v =
      se::make_dict({{"n", se::value_t(std::int64_t(-1000000))},
                     {"big", se::value_t(std::int64_t(1) << 40)},
                     {"f", se::value_t(2.5)},
                     {"s", se::value_t(std::string("route"))},
                     {"b", se::make_bytes(std::string("\x00\x01\xff", 3))},
                     {"l", se::make_list({se::value_t(true), se::value_t(false), se::value_t()})}});
  const std::string c = wasm::to_cbor(v);
  const se::value_t back = wasm::from_cbor(c);
  EXPECT_EQ(wasm::to_cbor(back), c);
  const auto *d = std::get_if<se::dict_ptr>(&back.v);
  ASSERT_TRUE(d && *d);
  ASSERT_EQ((*d)->size(), 6u);
  EXPECT_EQ((**d)[0].first, "n") << "a map keeps its order";
  EXPECT_EQ(std::get<std::int64_t>((**d)[0].second.v), -1000000);
  EXPECT_EQ(std::get<double>((**d)[2].second.v), 2.5);
  EXPECT_EQ(std::get<se::bytes_value>((**d)[4].second.v).data, std::string("\x00\x01\xff", 3));

  EXPECT_EQ(wasm::to_cbor(se::value_t(std::int64_t(7))), std::string("\x07"));
  EXPECT_EQ(wasm::to_cbor(se::value_t(std::string("x"))), std::string("\x61x"));
  EXPECT_EQ(std::get<double>(wasm::from_cbor(std::string("\xf9\x3e\x00", 3)).v), 1.5)
      << "a float16";
  EXPECT_EQ(std::get<std::int64_t>(wasm::from_cbor(std::string("\xc1\x18\x2a", 3)).v), 42)
      << "a tag is read through";
}

// A host object crosses as a handle under the handle tag, given a table, and comes back as itself.
TEST(WasmCbor, HostObjectsCrossAsHandles) {
  struct Table : wasm::Handles {
    std::vector<se::data_object_ptr> objs;
    std::uint64_t put(const se::data_object_ptr &o) override {
      objs.push_back(o);
      return objs.size();
    }
    se::data_object_ptr get(std::uint64_t h) const override {
      return h && h <= objs.size() ? objs[h - 1] : nullptr;
    }
  } table;
  auto obj = std::make_shared<se::data_object>();
  obj->type_name = "thing";
  const se::value_t v = se::make_list({se::value_t(obj)});
  EXPECT_THROW(wasm::to_cbor(v), std::invalid_argument) << "without a table it doesn't cross";
  const std::string c = wasm::to_cbor(v, &table);
  EXPECT_EQ(c, std::string("\x81\xda\x61\x72\x69\x68\x01", 7));
  const se::value_t back = wasm::from_cbor(c, &table);
  EXPECT_EQ(std::get<se::data_object_ptr>((*std::get<se::list_ptr>(back.v))[0].v), obj);
  EXPECT_THROW(wasm::from_cbor(c), std::invalid_argument) << "a handle without a table";
  EXPECT_THROW(wasm::from_cbor(std::string("\xda\x61\x72\x69\x68\x02", 6), &table),
               std::invalid_argument)
      << "a handle that names nothing";
}

TEST(WasmCbor, WhatDoesNotCrossIsRefused) {
  EXPECT_THROW(wasm::to_cbor(se::value_t(
                   se::native_fn([](std::span<const se::value_t>) -> se::value_t { return {}; }))),
               std::invalid_argument);
  EXPECT_THROW(wasm::from_cbor(std::string("\x82\x01", 2)), std::invalid_argument) << "truncated";
  EXPECT_THROW(wasm::from_cbor(std::string("\x01\x02", 2)), std::invalid_argument)
      << "trailing bytes";
  EXPECT_THROW(wasm::from_cbor(std::string("\x9f\xff", 2)), std::invalid_argument)
      << "an indefinite length";
  EXPECT_THROW(wasm::from_cbor(std::string("\xa1\x01\x02", 3)), std::invalid_argument)
      << "a map key that isn't text";
  EXPECT_THROW(wasm::from_cbor(std::string("\x1b\xff\xff\xff\xff\xff\xff\xff\xff", 9)),
               std::invalid_argument)
      << "past int64";
}

// ── the engine ─────────────────────────────────────────────────────────────────────────────────

// The block's exports are functions of the document: a call parks the program on the guest's
// activation and returns its result. _initialize ran once; wasm is a token that holds.
TEST_F(WasmEngineTest, ExportsAreFunctionsOfTheDocument) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  std::vector<std::string> warns;
  ASSERT_NO_THROW(warns = art.load(write("calls.ari", doc()).string()));
  EXPECT_EQ(run(art, "(assert (= (echo 1 \"a\") (list 1 \"a\")) \"echo\")\n"
                     "(assert (= (nothing) nil) \"nil\")\n"
                     "(assert (= (inits) 1) \"_initialize ran once\")\n"
                     "(assert (has? \"wasm\") \"the token\")\n"
                     "(let ((f (echo-async 3))) (assert (= (await f) (list 3)) \"a future\"))"),
            "");
}

// Two documents on one app, each with a guest of its own that exports (who), and both loaded
// before either runs: each document's calls reach its own guest (from an action, as a future, and
// from its init: on a reload while the other is loaded), and a third document with no wasm: block
// has no (who).
TEST_F(WasmEngineTest, TwoDocumentsOnOneAppEachCallTheirOwnGuest) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  AppRuntime plain(app, "ui.wb");
  plain.use_script_engine(engine);
  AppRuntime bare(app, "ui.wc");
  write("who1.wat", who_guest(1));
  write("who2.wat", who_guest(2));
  ASSERT_NO_THROW(art.load(write("who1.ari", who_doc("who1.wat")).string()));
  ASSERT_NO_THROW(plain.load(write("who2.ari", who_doc("who2.wat")).string()));
  ASSERT_NO_THROW(bare.load(write("who3.ari", "root:\n  - text: hi\n").string()));
  const char calls[] = "(state-set \"now\" (who))\n"
                       "(state-set \"future\" (await (who-async)))";
  EXPECT_EQ(run(art, calls), "");
  EXPECT_EQ(run(plain, calls), "");
  EXPECT_EQ(val(app, "ui.wa.now"), "1") << "the first document's call reaches its own guest";
  EXPECT_EQ(val(app, "ui.wa.future"), "1");
  EXPECT_EQ(val(app, "ui.wb.now"), "2");
  EXPECT_EQ(val(app, "ui.wb.future"), "2");

  ASSERT_NO_THROW(art.load(write("who1.ari", who_doc("who1.wat")).string()));
  EXPECT_EQ(val(app, "ui.wa.boot"), "1") << "init:, the second document still loaded";
  EXPECT_EQ(run(bare, "(state-set \"has\" (if (has? \"who\") \"yes\" \"no\"))"), "");
  EXPECT_EQ(val(app, "ui.wc.has"), "no") << "a document with no guest sees the others' exports";
}

// ari_init runs at load, through the host, before the document's init:; and init:, which can't
// wait, calls an export that runs to its end there.
TEST_F(WasmEngineTest, AriInitAndInitCallsRunAtLoad) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  std::vector<std::string> warns;
  ASSERT_NO_THROW(warns =
                      art.load(write("boot.ari", "meta: {min_libcvc: 3.7.13}\n"
                                                 "requires: [wasm]\n"
                                                 "wasm:\n"
                                                 "  module: guest.wat\n"
                                                 "  export: [get-x]\n"
                                                 "init: |\n"
                                                 "  (state-set \"seen\" (state-get \"booted\"))\n"
                                                 "  (state-set \"x\" \"early\")\n"
                                                 "  (state-set \"got\" (get-x))\n"
                                                 "root:\n"
                                                 "  - text: hi\n")
                                   .string()));
  for (const std::string &w : warns)
    ADD_FAILURE() << w;
  EXPECT_EQ(val(app, "ui.wa.booted"), "yes");
  EXPECT_EQ(val(app, "ui.wa.seen"), "yes") << "ari_init ran before init:";
  EXPECT_EQ(val(app, "ui.wa.got"), "early") << "init: called the guest";
}

// A guest's call reaches the lane's functions in the calling program's process: the state
// natives under the document's prefix. A call that waits parks the process, not the thread.
TEST_F(WasmEngineTest, CallsReachTheLaneUnderTheChroot) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("lane.ari", doc()).string()));
  EXPECT_EQ(run(art, "(state-set \"x\" \"hi\")\n"
                     "(assert (= (get-x) \"hi\") \"state-get\")\n"
                     "(set-y)"),
            "");
  EXPECT_EQ(val(app, "ui.wa.y"), "ok") << "written under the document's prefix";
}

// imports: narrows what a guest's calls reach: state.read lets state-get through and refuses
// state-set as a PermissionError, which the guest here fails with.
TEST_F(WasmEngineTest, ImportsNarrowTheCalls) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("narrow.ari", doc("  imports: [state.read]\n")).string()));
  EXPECT_EQ(run(art, "(state-set \"x\" \"read\") (assert (= (get-x) \"read\") \"allowed\")"), "");
  EXPECT_EQ(run(art, "(state-set \"m\" (try (set-y) (catch (WasmError e) (get-attr e "
                     "\"message\"))))"),
            "");
  EXPECT_NE(val(app, "ui.wa.m").find("PermissionError"), std::string::npos) << val(app, "ui.wa.m");
}

// A guest runs in slices of fuel, charged to the calling program as DSL steps: with no step cap a
// long loop finishes, and under the action's 5000 it is stopped there.
TEST_F(WasmEngineTest, FuelIsChargedAsSteps) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("fuel.ari", doc()).string()));
  auto &st = cvc::state::instance(app);
  st("ariadne.limits.action_max_time").value(std::string("10"));
  st("ariadne.limits.action_max_steps").value(std::string("0"));
  EXPECT_EQ(run(art, "(spin)"), "") << "no cap: the loop finishes, a slice at a time";
  st("ariadne.limits.action_max_steps").value(std::string("5000"));
  const std::string capped = run(art, "(spin)");
  EXPECT_NE(capped.find("max_steps_exceeded"), std::string::npos) << capped;
}

// yield() gives the frame back: (nap) yields twice and returns in a later frame.
TEST_F(WasmEngineTest, AYieldGivesTheFrameBack) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("nap.ari", doc()).string()));
  int drains = 0;
  EXPECT_EQ(run(art, "(assert (= (nap) 7) \"nap\")", &drains), "");
  EXPECT_GE(drains, 3);
}

// A trap and fail() are WasmErrors a program can catch; a guest calling back into its own export
// is refused with a RecursionError, rather than waiting on itself, and fails with its text.
TEST_F(WasmEngineTest, TrapsAndFailuresAreWasmErrors) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("errors.ari", doc()).string()));
  EXPECT_EQ(run(art, "(state-set \"t\" (try (boom) (catch (WasmError e) (get-attr e \"trap\"))))\n"
                     "(state-set \"r\" (try (refuse) (catch (WasmError e) (get-attr e "
                     "\"message\"))))\n"
                     "(state-set \"s\" (try (self) (catch (WasmError e) (get-attr e "
                     "\"message\"))))"),
            "");
  EXPECT_NE(val(app, "ui.wa.t").find("unreachable"), std::string::npos) << val(app, "ui.wa.t");
  EXPECT_NE(val(app, "ui.wa.r").find("no route"), std::string::npos) << val(app, "ui.wa.r");
  EXPECT_NE(val(app, "ui.wa.s").find("RecursionError"), std::string::npos) << val(app, "ui.wa.s");
  EXPECT_NE(val(app, "ui.wa.s").find("re-enter"), std::string::npos) << val(app, "ui.wa.s");
  const std::string uncaught = run(art, "(boom)");
  EXPECT_NE(uncaught.find("WasmError"), std::string::npos) << uncaught;
}

// One activation per instance: two programs calling it at once both finish, one after the other.
TEST_F(WasmEngineTest, OneActivationAtATimePerInstance) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("two.ari", doc()).string()));
  int ended = 0;
  std::vector<std::string> how;
  for (int i = 0; i < 2; ++i)
    art.run_program("(assert (= (nap) 7) \"nap\")", [&](const std::string &h) {
      ++ended;
      how.push_back(h);
    });
  for (int n = 0; ended < 2 && n < 100; ++n)
    art.drain();
  ASSERT_EQ(ended, 2);
  EXPECT_EQ(how[0], "");
  EXPECT_EQ(how[1], "");
}

// The instance's lock is a with-lock lock: lock-query shows it held while a call naps, and a
// second call waits for it under the action's lock timeout (ariadne.exec.lock_timeout; 0 never
// waits), so here it times out.
TEST_F(WasmEngineTest, ACallWaitsForTheInstanceAsWithLockWaits) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("wait.ari", doc()).string()));
  cvc::state::instance(app)("ariadne.exec.lock_timeout").value(std::string("0"));
  int ended = 0;
  std::vector<std::string> how;
  const auto done = [&](const std::string &h) {
    ++ended;
    how.push_back(h);
  };
  art.run_program("(assert (= (nap) 7) \"nap\")", done);
  art.run_program("(await #f)\n" // the next frame: the nap holds the instance
                  "(state-set \"k\" (get-attr (car (get-attr (lock-query) \"held\")) \"key\"))\n"
                  "(state-set \"b\" (try (nap) (catch (TimeoutError e) \"timed out\")))",
                  done);
  for (int n = 0; ended < 2 && n < 100; ++n)
    art.drain();
  ASSERT_EQ(ended, 2);
  EXPECT_EQ(how[0], "");
  EXPECT_EQ(how[1], "");
  EXPECT_EQ(val(app, "ui.wa.k"), "wasm:guest");
  EXPECT_EQ(val(app, "ui.wa.b"), "timed out");
}

// A call back into the guest from inside one of its host calls, through a document function, is
// a RecursionError the function can catch, with `running` the export in flight; the guest gets it
// back as that call's value. So it is whether the call is the program's own or an activation of
// its own (-async), and the instance goes on working after.
TEST_F(WasmEngineTest, ACallBackIntoTheGuestIsARecursionError) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("bounce.ari", "requires: [wasm]\n"
                                               "functions: |\n"
                                               "  (defun bounce ()\n"
                                               "    (try (echo 1)\n"
                                               "      (catch (RecursionError e)\n"
                                               "        (list \"refused\" (get-attr e "
                                               "\"running\")))))\n"
                                               "wasm:\n"
                                               "  module: guest.wat\n"
                                               "  export: " +
                                                   std::string(kExports) +
                                                   "\n"
                                                   "root:\n"
                                                   "  - text: hi\n")
                               .string()));
  EXPECT_EQ(run(art, "(assert (= (relay) (list \"refused\" \"relay\")) \"the program's own\")\n"
                     "(assert (= (await (relay-async)) (list \"refused\" \"relay\")) \"-async\")\n"
                     "(assert (= (echo 2) (list 2)) \"it still works\")"),
            "");
}

// hooks: on_tick delivers every frame to the guest's export, which calls the host back.
TEST_F(WasmEngineTest, AFrameHookCallsTheGuestEachFrame) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  int pings = 0;
  art.register_function("test-ping", [&](std::span<const se::value_t>) -> se::value_t {
    ++pings;
    return se::value_t();
  });
  ASSERT_NO_THROW(art.load(write("tick.ari", doc("  hooks: {on_tick: ping}\n")).string()));
  for (int i = 0; i < 6; ++i)
    art.drain();
  EXPECT_GE(pings, 4);
}

// hooks: on_key, on_pointer and on_signal hand the guest the dict the DSL's hooks read, every
// event in order; a guest's on_signal takes the signal over.
TEST_F(WasmEngineTest, KeyPointerAndSignalHooksGetTheirEvents) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  std::vector<std::string> keys, pointers, signals;
  art.register_function("test-keep", [&](std::span<const se::value_t> a) -> se::value_t {
    const se::value_t &e = a[0];
    const auto text = [&](const char *k) {
      const se::value_t *f = se::field(e, k);
      const auto *s = f ? std::get_if<std::string>(&f->v) : nullptr;
      return s ? *s : std::string("?");
    };
    const std::string kind = text("kind");
    if (kind == "signal")
      signals.push_back(text("signal") + " " + text("source"));
    else if (kind.rfind("key", 0) == 0)
      keys.push_back(kind + " " + text("key"));
    else {
      const se::value_t *x = se::field(e, "x");
      const auto *xd = x ? std::get_if<double>(&x->v) : nullptr;
      pointers.push_back(kind + " " + std::to_string(static_cast<int>(xd ? *xd : -1)));
    }
    return se::value_t();
  });
  ASSERT_NO_THROW(
      art.load(write("input.ari", doc("  hooks: {on_key: keep, on_pointer: keep}\n")).string()));
  EXPECT_FALSE(art.post_signal("SIGINT", "terminal")) << "no on_signal: the host's default";
  art.post_key(true, "A");
  art.post_key(false, "A");
  art.post_key(true, "B");
  art.post_pointer(static_cast<int>(InputEvent::Kind::MouseMove), 3, 4, 0, 0, 0, 0);
  art.post_pointer(static_cast<int>(InputEvent::Kind::MouseMove), 7, 8, 0, 0, 0, 0);
  for (int i = 0; i < 3; ++i)
    art.drain();
  EXPECT_EQ(keys, (std::vector<std::string>{"key_down A", "key_up A", "key_down B"}));
  EXPECT_EQ(pointers, (std::vector<std::string>{"mouse_move 3", "mouse_move 7"}));

  ASSERT_NO_THROW(art.load(write("signal.ari", doc("  hooks: {on_signal: keep}\n")).string()));
  EXPECT_TRUE(art.post_signal("SIGINT", "terminal")) << "the guest takes it over";
  art.post_key(true, "C"); // the reload dropped the key hook
  for (int i = 0; i < 3; ++i)
    art.drain();
  EXPECT_EQ(signals, std::vector<std::string>{"SIGINT terminal"});
  EXPECT_EQ(keys.size(), 3u);
}

// hooks: msg_recv: a message on the channel reaches the guest's export with the channel and the
// message, as (msg-recv channel) would take it.
TEST_F(WasmEngineTest, AMessageHookTakesTheChannelsMessages) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  std::vector<std::string> seen;
  art.register_function("test-keep", [&](std::span<const se::value_t> a) -> se::value_t {
    const se::value_t *c = se::field(a[0], "channel");
    const se::value_t *v = se::field(a[0], "value");
    const se::value_t *p = v ? se::field(*v, "payload") : nullptr;
    const auto *cs = c ? std::get_if<std::string>(&c->v) : nullptr;
    const auto *ps = p ? std::get_if<std::string>(&p->v) : nullptr;
    seen.push_back((cs ? *cs : "?") + " " + (ps ? *ps : "?"));
    return se::value_t();
  });
  ASSERT_NO_THROW(art.load(write("msg.ari", doc("  hooks: {msg_recv: {jobs: keep}}\n")).string()));
  EXPECT_EQ(run(art, "(msg-send \"jobs\" \"one\") (msg-send \"jobs\" \"two\")"), "");
  for (int i = 0; i < 3 && seen.size() < 2; ++i)
    art.drain();
  EXPECT_EQ(seen, (std::vector<std::string>{"jobs one", "jobs two"}));
}

// What fails the load: no such module, a module without a named export, text that doesn't
// compile; an unknown key only warns.
TEST_F(WasmEngineTest, TheBlocksMistakesFailTheLoad) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  const auto fails = [&](const std::string &name, const std::string &text) -> std::string {
    try {
      art.load(write(name, text).string());
    } catch (const std::exception &e) {
      return e.what();
    }
    return "loaded";
  };
  EXPECT_NE(fails("missing.ari", "wasm: no-such.wasm\nroot:\n  - text: hi\n").find("can't read"),
            std::string::npos);
  EXPECT_NE(fails("noexport.ari", "wasm:\n  module: guest.wat\n  export: [absent]\n"
                                  "root:\n  - text: hi\n")
                .find("exports no function 'absent'"),
            std::string::npos);
  write("bad.wat", "(module (func (export \"f\") (i32.const)))");
  EXPECT_NE(fails("bad.ari", "wasm: bad.wat\nroot:\n  - text: hi\n").find("bad.wat"),
            std::string::npos);
  std::vector<std::string> warns;
  ASSERT_NO_THROW(warns = art.load(write("unknown.ari", "wasm:\n  module: guest.wat\n"
                                                        "  colour: blue\nroot:\n  - text: hi\n")
                                       .string()));
  bool warned = false;
  for (const std::string &w : warns)
    warned = warned || w.find("unknown key 'colour'") != std::string::npos;
  EXPECT_TRUE(warned);
}

// ── host objects by handle ─────────────────────────────────────────────────────────────────────

namespace {

// A guest over host objects (§8.4.1). An export's first argument is a handle (its CBOR: the
// array's head, the tag's five bytes, then 0x1b and the handle's eight, big-endian), and the
// rest are small integers of a byte each.
const char kDataGuest[] = R"WAT(
(module
  (import "ari" "call" (func $call (param i32 i32 i32 i32) (result i64)))
  (import "ari" "reply" (func $reply (param i32)))
  (import "ari" "fail" (func $fail (param i32 i32)))
  (import "ari" "handle_drop" (func $drop (param i64)))
  (import "ari" "data_info" (func $info (param i64) (result i64)))
  (import "ari" "volume_read"
    (func $vread (param i64 i32 i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "ari" "volume_sample" (func $vsample (param i64 i32 i32 i32 i32) (result i64)))
  (import "ari" "mesh_read" (func $mread (param i64 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "ari" "heightfield_read" (func $hread (param i64 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "ari" "volume_write"
    (func $vwrite (param i64 i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "ari" "volume_new" (func $vnew (param i32 i32) (result i64)))
  (import "ari" "state_data_set" (func $dset (param i32 i32 i32 i32) (result i64)))
  (memory (export "memory") 1)
  (global $heap (mut i32) (i32.const 4096))
  (func $alloc (export "ari_alloc") (param $n i32) (result i32) (local $p i32)
    (local.set $p (global.get $heap))
    (global.set $heap (i32.add (global.get $heap) (local.get $n)))
    (local.get $p))
  (func $pack (param $p i32) (param $n i32) (result i64)
    (i64.or (i64.shl (i64.extend_i32_u (local.get $p)) (i64.const 32))
            (i64.extend_i32_u (local.get $n))))
  (func $h (param $p i32) (result i64) (local $i i32) (local $v i64)
    (loop $l
      (local.set $v (i64.or (i64.shl (local.get $v) (i64.const 8))
        (i64.load8_u (i32.add (local.get $p) (i32.add (i32.const 7) (local.get $i))))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 8))))
    (local.get $v))
  (func $arg (param $p i32) (param $k i32) (result i32)
    (i32.load8_u (i32.add (local.get $p) (i32.add (i32.const 15) (local.get $k)))))
  ;; A data call's result; fail with its error's text when it is < 0.
  (func $ok (param $r i64) (result i32) (local $dst i32)
    (if (i64.lt_s (local.get $r) (i64.const 0))
      (then (local.set $dst (global.get $heap))
            (call $reply (local.get $dst))
            (call $fail (local.get $dst) (i32.wrap_i64 (i64.sub (i64.const 0) (local.get $r))))
            (unreachable)))
    (i32.wrap_i64 (local.get $r)))
  ;; CBOR unsigned n (< 65536) at p; the bytes it took.
  (func $uint (param $p i32) (param $n i32) (result i32)
    (if (i32.lt_u (local.get $n) (i32.const 24))
      (then (i32.store8 (local.get $p) (local.get $n)) (return (i32.const 1))))
    (if (i32.lt_u (local.get $n) (i32.const 256))
      (then (i32.store8 (local.get $p) (i32.const 0x18))
            (i32.store8 offset=1 (local.get $p) (local.get $n))
            (return (i32.const 2))))
    (i32.store8 (local.get $p) (i32.const 0x19))
    (i32.store8 offset=1 (local.get $p) (i32.shr_u (local.get $n) (i32.const 8)))
    (i32.store8 offset=2 (local.get $p) (local.get $n))
    (i32.const 3))
  ;; The list (a b).
  (func $two (param $a i32) (param $b i32) (result i64) (local $p i32) (local $n i32)
    (local.set $p (global.get $heap))
    (i32.store8 (local.get $p) (i32.const 0x82))
    (local.set $n (i32.add (i32.const 1)
      (call $uint (i32.add (local.get $p) (i32.const 1)) (local.get $a))))
    (local.set $n (i32.add (local.get $n)
      (call $uint (i32.add (local.get $p) (local.get $n)) (local.get $b))))
    (global.set $heap (i32.add (local.get $p) (local.get $n)))
    (call $pack (local.get $p) (local.get $n)))
  (func (export "echo") (param $p i32) (param $n i32) (result i64)
    (call $pack (local.get $p) (local.get $n)))
  ;; (info h): data_info's map.
  (func (export "info") (param $p i32) (param $n i32) (result i64) (local $r i32) (local $dst i32)
    (local.set $r (call $ok (call $info (call $h (local.get $p)))))
    (local.set $dst (global.get $heap))
    (call $reply (local.get $dst))
    (global.set $heap (i32.add (local.get $dst) (local.get $r)))
    (call $pack (local.get $dst) (local.get $r)))
  ;; (vread h x y z nx ny nz lod): the voxels (unsigned chars), as a list.
  (func (export "vread") (param $p i32) (param $n i32) (result i64)
    (local $dst i32) (local $r i32) (local $i i32) (local $out i32) (local $at i32)
    (local.set $dst (global.get $heap))
    (local.set $r (call $ok (call $vread (call $h (local.get $p))
      (call $arg (local.get $p) (i32.const 0)) (call $arg (local.get $p) (i32.const 1))
      (call $arg (local.get $p) (i32.const 2)) (call $arg (local.get $p) (i32.const 3))
      (call $arg (local.get $p) (i32.const 4)) (call $arg (local.get $p) (i32.const 5))
      (call $arg (local.get $p) (i32.const 6)) (local.get $dst) (i32.const 64))))
    (local.set $out (i32.add (local.get $dst) (local.get $r)))
    (i32.store8 (local.get $out) (i32.or (i32.const 0x80) (local.get $r)))
    (local.set $at (i32.const 1))
    (block $done
      (loop $l
        (br_if $done (i32.ge_u (local.get $i) (local.get $r)))
        (local.set $at (i32.add (local.get $at)
          (call $uint (i32.add (local.get $out) (local.get $at))
                      (i32.load8_u (i32.add (local.get $dst) (local.get $i))))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $l)))
    (global.set $heap (i32.add (local.get $out) (local.get $at)))
    (call $pack (local.get $out) (local.get $at)))
  ;; (mread h attr first count): (bytes, the sum of the u32s) for attr 1, indices; (bytes, 0) for
  ;; attr 0, positions.
  (data (i32.const 16) "positions")
  (data (i32.const 32) "indices")
  (func (export "mread") (param $p i32) (param $n i32) (result i64)
    (local $dst i32) (local $r i32) (local $i i32) (local $sum i32) (local $ap i32) (local $al i32)
    (if (call $arg (local.get $p) (i32.const 0))
      (then (local.set $ap (i32.const 32)) (local.set $al (i32.const 7)))
      (else (local.set $ap (i32.const 16)) (local.set $al (i32.const 9))))
    (local.set $dst (global.get $heap))
    (local.set $r (call $ok (call $mread (call $h (local.get $p)) (local.get $ap) (local.get $al)
      (call $arg (local.get $p) (i32.const 1)) (call $arg (local.get $p) (i32.const 2))
      (local.get $dst) (i32.const 1024))))
    (global.set $heap (i32.add (local.get $dst) (local.get $r)))
    (block $done
      (loop $l
        (br_if $done (i32.ge_u (local.get $i) (local.get $r)))
        (local.set $sum (i32.add (local.get $sum) (i32.load (i32.add (local.get $dst) (local.get $i)))))
        (local.set $i (i32.add (local.get $i) (i32.const 4)))
        (br $l)))
    (call $two (local.get $r)
      (select (local.get $sum) (i32.const 0) (call $arg (local.get $p) (i32.const 0)))))
  ;; (hread h row col rows cols): (bytes, the first height).
  (func (export "hread") (param $p i32) (param $n i32) (result i64) (local $dst i32) (local $r i32)
    (local.set $dst (global.get $heap))
    (local.set $r (call $ok (call $hread (call $h (local.get $p))
      (call $arg (local.get $p) (i32.const 0)) (call $arg (local.get $p) (i32.const 1))
      (call $arg (local.get $p) (i32.const 2)) (call $arg (local.get $p) (i32.const 3))
      (local.get $dst) (i32.const 1024))))
    (global.set $heap (i32.add (local.get $dst) (local.get $r)))
    (call $two (local.get $r) (i32.trunc_f32_u (f32.load (local.get $dst)))))
  ;; (sample h): (bytes, the value at (1, 0, 0), rounded).
  (data (i32.const 48) "\00\00\00\00\00\00\f0\3f\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00\00")
  (func (export "sample") (param $p i32) (param $n i32) (result i64) (local $dst i32) (local $r i32)
    (local.set $dst (global.get $heap))
    (local.set $r (call $ok (call $vsample (call $h (local.get $p)) (i32.const 48) (i32.const 1)
      (local.get $dst) (i32.const 8))))
    (global.set $heap (i32.add (local.get $dst) (local.get $r)))
    (call $two (local.get $r)
      (i32.trunc_f64_u (f64.add (f64.load (local.get $dst)) (f64.const 0.5)))))
  ;; (dropped h): drop the handle, then ask about it.
  (func (export "dropped") (param $p i32) (param $n i32) (result i64)
    (call $drop (call $h (local.get $p)))
    (drop (call $ok (call $info (call $h (local.get $p)))))
    (i64.const 0))
  ;; (fetch): (state-data-get "vol") through the host, its handle back as the result.
  (data (i32.const 96) "state-data-get")
  (data (i32.const 112) "\81\63vol")
  (func (export "fetch") (param i32 i32) (result i64) (local $r i32) (local $dst i32)
    (local.set $r (call $ok (call $call (i32.const 96) (i32.const 14) (i32.const 112) (i32.const 5))))
    (local.set $dst (global.get $heap))
    (call $reply (local.get $dst))
    (global.set $heap (i32.add (local.get $dst) (local.get $r)))
    (call $pack (local.get $dst) (local.get $r)))
  ;; (hog): grow the memory until a grow is refused, then give up.
  (func (export "hog") (param i32 i32) (result i64)
    (loop $l (br_if $l (i32.ne (memory.grow (i32.const 1)) (i32.const -1))))
    (unreachable))
  ;; A handle a call returned (> 0); fail with its error's text when it is < 0.
  (func $okh (param $r i64) (result i64)
    (drop (call $ok (local.get $r)))
    (local.get $r))
  ;; Handle h's CBOR at the heap, as the host writes one: the tag (0xda "arih"), then 0x1b and its
  ;; eight bytes, big-endian.
  (func $handle (param $h i64) (result i64) (local $p i32) (local $i i32)
    (local.set $p (global.get $heap))
    (i32.store (local.get $p) (i32.const 0x697261da))
    (i32.store16 offset=4 (local.get $p) (i32.const 0x1b68))
    (loop $l
      (i64.store8 (i32.add (local.get $p) (i32.add (i32.const 6) (local.get $i)))
        (i64.shr_u (local.get $h)
          (i64.extend_i32_u (i32.mul (i32.sub (i32.const 7) (local.get $i)) (i32.const 8)))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 8))))
    (global.set $heap (i32.add (local.get $p) (i32.const 14)))
    (call $pack (local.get $p) (i32.const 14)))
  ;; volume_new's maps: a 2x2x1 volume of unsigned chars; one of 4096x4096x4; a voxel type there
  ;; is none of.
  (data (i32.const 128) "\a2\64dims\83\02\02\01\65voxel\6dunsigned char")
  (data (i32.const 160) "\a1\64dims\83\19\10\00\19\10\00\04")
  (data (i32.const 176) "\a2\64dims\83\01\01\01\65voxel\64half")
  (data (i32.const 200) "made")
  (data (i32.const 208) "\09\08\07\06")
  ;; (vfill h x y z nx ny nz v): the box written v, in the guest's own copy; its handle back.
  (func (export "vfill") (param $p i32) (param $n i32) (result i64)
    (local $h i64) (local $count i32) (local $src i32)
    (local.set $h (call $h (local.get $p)))
    (local.set $count (i32.mul (i32.mul (call $arg (local.get $p) (i32.const 3))
      (call $arg (local.get $p) (i32.const 4))) (call $arg (local.get $p) (i32.const 5))))
    (local.set $src (global.get $heap))
    (memory.fill (local.get $src) (call $arg (local.get $p) (i32.const 6)) (local.get $count))
    (global.set $heap (i32.add (local.get $src) (local.get $count)))
    (drop (call $ok (call $vwrite (local.get $h)
      (call $arg (local.get $p) (i32.const 0)) (call $arg (local.get $p) (i32.const 1))
      (call $arg (local.get $p) (i32.const 2)) (call $arg (local.get $p) (i32.const 3))
      (call $arg (local.get $p) (i32.const 4)) (call $arg (local.get $p) (i32.const 5))
      (local.get $src) (local.get $count))))
    (call $handle (local.get $h)))
  ;; (vnew): a new 2x2x1 volume, written 9 8 7 6 and stored at "made", then its first voxel
  ;; written 5 after the store; its handle back.
  (func (export "vnew") (param i32 i32) (result i64) (local $h i64) (local $c i64)
    (local.set $h (call $okh (call $vnew (i32.const 128) (i32.const 30))))
    (drop (call $ok (call $vwrite (local.get $h) (i32.const 0) (i32.const 0) (i32.const 0)
      (i32.const 2) (i32.const 2) (i32.const 1) (i32.const 208) (i32.const 4))))
    (local.set $c (call $handle (local.get $h)))
    (drop (call $ok (call $dset (i32.const 200) (i32.const 4)
      (i32.wrap_i64 (i64.shr_u (local.get $c) (i64.const 32))) (i32.const 14))))
    (i32.store8 (i32.const 208) (i32.const 5))
    (drop (call $ok (call $vwrite (local.get $h) (i32.const 0) (i32.const 0) (i32.const 0)
      (i32.const 1) (i32.const 1) (i32.const 1) (i32.const 208) (i32.const 1))))
    (call $handle (local.get $h)))
  (func (export "vbig") (param i32 i32) (result i64)
    (call $handle (call $okh (call $vnew (i32.const 160) (i32.const 14)))))
  (func (export "vhalf") (param i32 i32) (result i64)
    (call $handle (call $okh (call $vnew (i32.const 176) (i32.const 21)))))
)
)WAT";

std::string data_doc(const std::string &extra = std::string()) {
  return "requires: [wasm]\n"
         "wasm:\n"
         "  module: data.wat\n"
         "  export: [echo, info, vread, mread, hread, sample, dropped, fetch, hog, vfill, vnew, "
         "vbig, vhalf]\n" +
         extra + "root:\n  - text: hi\n";
}

// A 3x2x2 volume of unsigned chars 1..12, x fastest, its bounds its voxel indices.
std::shared_ptr<const cvc::volume> small_volume(cvc::app &app) {
  std::vector<unsigned char> v(12);
  for (int i = 0; i < 12; ++i)
    v[i] = static_cast<unsigned char>(i + 1);
  auto vol = std::make_shared<cvc::volume>(app, v.data(), cvc::dimension(3, 2, 2), cvc::UChar);
  vol->boundingBox() = cvc::bounding_box(0, 0, 0, 2, 1, 1);
  return vol;
}

// What a program stored at `path` with state-data-set.
se::value_t data_at(cvc::app &app, const std::string &path) {
  const boost::any d = cvc::state::instance(app)(path).data();
  const auto *v = boost::any_cast<se::value_t>(&d);
  return v ? *v : se::value_t();
}

se::value_t entry(const se::value_t &dict, const std::string &key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&dict.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return v;
  return se::value_t();
}

std::int64_t int_of(const se::value_t &v) {
  const auto *i = std::get_if<std::int64_t>(&v.v);
  return i ? *i : -1;
}

std::string text_of(const se::value_t &v) {
  const auto *s = std::get_if<std::string>(&v.v);
  return s ? *s : std::string();
}

// The volume a stored value's host object holds, if it holds one.
const cvc::volume *volume_in(const se::value_t &v) {
  const auto *o = std::get_if<se::data_object_ptr>(&v.v);
  if (!o || !*o)
    return nullptr;
  const auto *p = boost::any_cast<std::shared_ptr<const cvc::volume>>(&(*o)->payload);
  return p ? p->get() : nullptr;
}

class WasmDataTest : public WasmEngineTest {
protected:
  void SetUp() override {
    WasmEngineTest::SetUp();
    write("data.wat", kDataGuest);
  }
};

} // namespace

// A volume crosses as a handle: data_info describes it, volume_read copies a box (or every other
// voxel), volume_sample a value at a point, and the handle comes back as the same object, from an
// argument or from the guest's own state-data-get.
TEST_F(WasmDataTest, AVolumeCrossesAsAHandle) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("vol.ari", data_doc()).string()));
  const std::shared_ptr<const cvc::volume> vol = small_volume(app);
  cvc::state::instance(app)("ui.wa.vol").data(boost::any(vol));
  EXPECT_EQ(run(art, "(let ((v (state-data-get \"vol\")))\n"
                     "  (state-data-set \"info\" (info v))\n"
                     "  (assert (= (vread v 0 0 0 3 2 2 0) (list 1 2 3 4 5 6 7 8 9 10 11 12)) "
                     "\"all of it\")\n"
                     "  (assert (= (vread v 1 1 0 2 1 1 0) (list 5 6)) \"a box\")\n"
                     "  (assert (= (vread v 0 0 0 3 2 2 1) (list 1 3)) \"every other voxel\")\n"
                     "  (assert (= (sample v) (list 8 2)) \"a value at a point\")\n"
                     "  (state-data-set \"back\" (car (echo v)))\n"
                     "  (state-data-set \"fetched\" (fetch)))"),
            "");
  const se::value_t info = data_at(app, "ui.wa.info");
  EXPECT_EQ(text_of(entry(info, "type")), "volume");
  EXPECT_EQ(text_of(entry(info, "voxel")), "unsigned char");
  EXPECT_EQ(int_of(entry(info, "voxel_bytes")), 1);
  const se::value_t dims = entry(info, "dims");
  ASSERT_TRUE(std::holds_alternative<se::list_ptr>(dims.v));
  const auto &d = *std::get<se::list_ptr>(dims.v);
  ASSERT_EQ(d.size(), 3u);
  EXPECT_EQ(int_of(d[0]) * 100 + int_of(d[1]) * 10 + int_of(d[2]), 322);
  EXPECT_EQ(volume_in(data_at(app, "ui.wa.back")), vol.get()) << "the handle came back as itself";
  EXPECT_EQ(volume_in(data_at(app, "ui.wa.fetched")), vol.get()) << "a handle from a call";
}

// A mesh's indices and positions, and a height field's heights, a range at a time.
TEST_F(WasmDataTest, AMeshAndAHeightField) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("mesh.ari", data_doc()).string()));
  auto mesh = std::make_shared<cvc::geometry>();
  mesh->points().push_back(cvc::geometry::point_t{{0.0, 0.0, 0.0}});
  mesh->points().push_back(cvc::geometry::point_t{{1.0, 0.0, 0.0}});
  mesh->points().push_back(cvc::geometry::point_t{{0.0, 1.0, 0.0}});
  mesh->tris().push_back(cvc::geometry::tri_t{{0, 1, 2}});
  cvc::state::instance(app)("ui.wa.mesh")
      .data(boost::any(std::shared_ptr<const cvc::geometry>(mesh)));
  cvc::state::instance(app)("ui.wa.terrain")
      .data(boost::any(std::make_shared<const cvc::height_field>(
          2, 3, 0.0, 0.0, 1.0, 1.0, std::vector<float>{5, 6, 7, 8, 9, 10})));
  EXPECT_EQ(run(art, "(let ((m (state-data-get \"mesh\")) (h (state-data-get \"terrain\")))\n"
                     "  (assert (= (mread m 1 0 1) (list 12 3)) \"the triangle's indices\")\n"
                     "  (assert (= (car (mread m 0 0 3)) 72) \"three positions\")\n"
                     "  (assert (= (hread h 1 1 1 2) (list 8 9)) \"two heights\")\n"
                     "  (state-data-set \"minfo\" (info m))\n"
                     "  (state-data-set \"hinfo\" (info h)))"),
            "");
  const se::value_t m = data_at(app, "ui.wa.minfo");
  EXPECT_EQ(text_of(entry(m, "type")), "mesh");
  EXPECT_EQ(int_of(entry(m, "points")), 3);
  EXPECT_EQ(int_of(entry(m, "tris")), 1);
  const se::value_t h = data_at(app, "ui.wa.hinfo");
  EXPECT_EQ(text_of(entry(h, "type")), "heightfield");
  EXPECT_EQ(int_of(entry(h, "rows")), 2);
  EXPECT_EQ(int_of(entry(h, "cols")), 3);
}

// A dropped handle names nothing, and a region outside the object is refused; the guest fails
// with the error's text.
TEST_F(WasmDataTest, ADroppedHandleNamesNothing) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("drop.ari", data_doc()).string()));
  cvc::state::instance(app)("ui.wa.vol").data(boost::any(small_volume(app)));
  EXPECT_EQ(run(art, "(let ((v (state-data-get \"vol\")))\n"
                     "  (state-set \"gone\" (try (dropped v) (catch (WasmError e) "
                     "(get-attr e \"message\"))))\n"
                     "  (state-set \"out\" (try (vread v 2 0 0 2 1 1 0) (catch (WasmError e) "
                     "(get-attr e \"message\")))))"),
            "");
  EXPECT_NE(val(app, "ui.wa.gone").find("names nothing"), std::string::npos)
      << val(app, "ui.wa.gone");
  EXPECT_NE(val(app, "ui.wa.out").find("isn't inside"), std::string::npos) << val(app, "ui.wa.out");
}

// imports: without data.read refuses the data calls as a PermissionError; with it they go.
TEST_F(WasmDataTest, ImportsNarrowTheDataCalls) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime narrow(app, "ui.wa");
  narrow.use_script_engine(engine);
  ASSERT_NO_THROW(narrow.load(write("narrow.ari", data_doc("  imports: [state.read]\n")).string()));
  cvc::state::instance(app)("ui.wa.vol").data(boost::any(small_volume(app)));
  EXPECT_EQ(run(narrow, "(state-set \"m\" (try (info (state-data-get \"vol\")) "
                        "(catch (WasmError e) (get-attr e \"message\"))))"),
            "");
  EXPECT_NE(val(app, "ui.wa.m").find("PermissionError"), std::string::npos) << val(app, "ui.wa.m");

  AppRuntime wide(app, "ui.wb");
  wide.use_script_engine(engine);
  ASSERT_NO_THROW(
      wide.load(write("wide.ari", data_doc("  imports: [state.read, data.read]\n")).string()));
  cvc::state::instance(app)("ui.wb.vol").data(boost::any(small_volume(app)));
  EXPECT_EQ(run(wide, "(assert (= (vread (state-data-get \"vol\") 1 1 0 2 1 1 0) (list 5 6)) "
                      "\"data.read\")"),
            "");
}

// A guest whose memory.grow is refused at its limit, and which then traps, is out of memory: a
// MemoryError, not a WasmError.
TEST_F(WasmDataTest, AGuestOutOfMemoryIsAMemoryError) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("hog.ari", data_doc("  limits: {memory_mb: 1}\n")).string()));
  EXPECT_EQ(run(art, "(state-set \"r\" (try (hog) (catch (MemoryError e) (get-attr e "
                     "\"message\")) (catch (WasmError e) \"a WasmError\")))"),
            "");
  EXPECT_NE(val(app, "ui.wa.r").find("out of memory"), std::string::npos) << val(app, "ui.wa.r");
}

// A guest writes its own copy of a volume. The node's volume doesn't change; the copy the guest
// hands back has the write. A new volume is made, written and stored, and written again after it
// was stored, which the stored one doesn't see.
TEST_F(WasmDataTest, AGuestWritesItsOwnCopyOfAVolume) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("write.ari", data_doc()).string()));
  const std::shared_ptr<const cvc::volume> vol = small_volume(app);
  cvc::state::instance(app)("ui.wa.vol").data(boost::any(vol));
  EXPECT_EQ(run(art, "(let ((v (state-data-get \"vol\")))\n"
                     "  (let ((w (vfill v 0 0 0 2 1 1 9)))\n"
                     "    (assert (= (vread w 0 0 0 3 1 1 0) (list 9 9 3)) \"the copy has it\")\n"
                     "    (assert (= (vread v 0 0 0 3 1 1 0) (list 1 2 3)) \"the volume hasn't\")\n"
                     "    (state-data-set \"w\" w)\n"
                     "    (state-data-set \"n\" (vnew))))"),
            "");
  const boost::any held = cvc::state::instance(app)("ui.wa.vol").data();
  const auto *node = boost::any_cast<std::shared_ptr<const cvc::volume>>(&held);
  ASSERT_TRUE(node);
  EXPECT_EQ(node->get(), vol.get()) << "the node holds the volume it held";
  EXPECT_EQ(vol->data_ptr()[0], 1);
  const cvc::volume *w = volume_in(data_at(app, "ui.wa.w"));
  ASSERT_TRUE(w);
  EXPECT_NE(w, vol.get());
  EXPECT_EQ(w->data_ptr()[0], 9);
  EXPECT_EQ(w->data_ptr()[1], 9);
  EXPECT_EQ(w->data_ptr()[2], 3);
  EXPECT_EQ(w->XDim() * 100 + w->YDim() * 10 + w->ZDim(), 322u);
  const cvc::volume *made = volume_in(data_at(app, "ui.wa.made"));
  const cvc::volume *n = volume_in(data_at(app, "ui.wa.n"));
  ASSERT_TRUE(made);
  ASSERT_TRUE(n);
  EXPECT_NE(made, n) << "the write after the store went to a copy";
  const auto bytes = [](const cvc::volume *v) {
    return std::vector<int>(v->data_ptr(), v->data_ptr() + 4);
  };
  EXPECT_EQ(bytes(made), (std::vector<int>{9, 8, 7, 6}));
  EXPECT_EQ(bytes(n), (std::vector<int>{5, 8, 7, 6}));
  EXPECT_EQ(made->XDim() * 100 + made->YDim() * 10 + made->ZDim(), 221u);
  EXPECT_STREQ(made->voxelTypeStr(), "unsigned char");
}

// The writers refuse what they can't do: without data.write, a PermissionError; a volume past the
// call's allocation limit, a MemoryError; a voxel type there is none of, a ValueError.
TEST_F(WasmDataTest, TheWritersRefuseWhatTheyCantDo) {
  REQUIRE_YAML();
  cvc::app app;
  const std::string caught = " (catch (WasmError e) (get-attr e \"message\"))))\n";
  AppRuntime narrow(app, "ui.wa");
  narrow.use_script_engine(engine);
  ASSERT_NO_THROW(
      narrow.load(write("narrow.ari", data_doc("  imports: [state.read, data.read]\n")).string()));
  cvc::state::instance(app)("ui.wa.vol").data(boost::any(small_volume(app)));
  EXPECT_EQ(run(narrow, "(state-set \"fill\" (try (vfill (state-data-get \"vol\") 0 0 0 1 1 1 9)" +
                            caught + "(state-set \"new\" (try (vnew)" + caught),
            "");
  for (const char *k : {"ui.wa.fill", "ui.wa.new"})
    EXPECT_NE(val(app, k).find("PermissionError"), std::string::npos) << k << ": " << val(app, k);
  EXPECT_NE(val(app, "ui.wa.fill").find("data.write"), std::string::npos);

  AppRuntime wide(app, "ui.wb");
  wide.use_script_engine(engine);
  ASSERT_NO_THROW(wide.load(write("wide.ari", data_doc()).string()));
  EXPECT_EQ(run(wide, "(state-set \"big\" (try (vbig)" + caught +
                          "(state-set \"half\" (try (vhalf)" + caught),
            "");
  EXPECT_NE(val(app, "ui.wb.big").find("MemoryError"), std::string::npos) << val(app, "ui.wb.big");
  EXPECT_NE(val(app, "ui.wb.half").find("ValueError"), std::string::npos) << val(app, "ui.wb.half");
}

// ── WASI preview 1 ─────────────────────────────────────────────────────────────────────────────

namespace {

// A module built for WASI imports wasi_snapshot_preview1's functions whether or not it uses them.
// This one imports all 46, each with its signature from the witx, so instantiating it checks
// every name and type. Its _initialize scans the preopened directories as wasi-libc's start does,
// from fd 3 until EBADF, and traps on any other errno, as wasi-libc exits on one.
const char kWasiAll[] = R"WAT(
(module
  (import "wasi_snapshot_preview1" "args_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "args_sizes_get" (func $argc (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "environ_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "environ_sizes_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "clock_res_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "clock_time_get" (func $now (param i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_advise" (func (param i32 i64 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_allocate" (func (param i32 i64 i64) (result i32)))
  (import "wasi_snapshot_preview1" "fd_close" (func (param i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_datasync" (func (param i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_fdstat_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_fdstat_set_flags" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_fdstat_set_rights" (func (param i32 i64 i64) (result i32)))
  (import "wasi_snapshot_preview1" "fd_filestat_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_filestat_set_size" (func (param i32 i64) (result i32)))
  (import "wasi_snapshot_preview1" "fd_filestat_set_times"
    (func (param i32 i64 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_pread" (func (param i32 i32 i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_prestat_get" (func $prestat (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_prestat_dir_name" (func (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_pwrite" (func (param i32 i32 i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_read" (func (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_readdir" (func (param i32 i32 i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_renumber" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_seek" (func (param i32 i64 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_sync" (func (param i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_tell" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_write" (func (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_create_directory" (func (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_filestat_get"
    (func (param i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_filestat_set_times"
    (func (param i32 i32 i32 i32 i64 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_link"
    (func (param i32 i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_open"
    (func (param i32 i32 i32 i32 i32 i64 i64 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_readlink"
    (func (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_remove_directory" (func (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_rename" (func (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_symlink" (func (param i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_unlink_file" (func (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "poll_oneoff" (func (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "proc_exit" (func (param i32)))
  (import "wasi_snapshot_preview1" "proc_raise" (func (param i32) (result i32)))
  (import "wasi_snapshot_preview1" "sched_yield" (func (result i32)))
  (import "wasi_snapshot_preview1" "random_get" (func (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_accept" (func (param i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_recv" (func (param i32 i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_send" (func (param i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_shutdown" (func (param i32 i32) (result i32)))
  (memory (export "memory") 1)
  (func (export "_initialize")
    (if (i32.ne (call $prestat (i32.const 3) (i32.const 1024)) (i32.const 8))
      (then (unreachable)))
    (if (i32.ne (call $argc (i32.const 1024) (i32.const 1028)) (i32.const 0))
      (then (unreachable)))
    (if (i32.ne (call $now (i32.const 0) (i64.const 0) (i32.const 1032)) (i32.const 0))
      (then (unreachable))))
)
)WAT";

// A guest over the stubs, the same module as src/ariadne_wasm/tests/wasi_guest.wat (ctest
// arix_wasi_stubs): each export makes WASI calls and returns what they gave as a CBOR list.
const char kWasiGuest[] = R"WAT(
(module
  (import "wasi_snapshot_preview1" "args_sizes_get" (func $args_sizes_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "args_get" (func $args_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "environ_sizes_get"
    (func $environ_sizes_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "clock_res_get" (func $clock_res_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "clock_time_get"
    (func $clock_time_get (param i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "random_get" (func $random_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_write" (func $fd_write (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_read" (func $fd_read (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_fdstat_get" (func $fd_fdstat_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_filestat_get"
    (func $fd_filestat_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_readdir"
    (func $fd_readdir (param i32 i32 i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_prestat_get" (func $fd_prestat_get (param i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "path_open"
    (func $path_open (param i32 i32 i32 i32 i32 i64 i64 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "sock_send"
    (func $sock_send (param i32 i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "poll_oneoff"
    (func $poll_oneoff (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "proc_exit" (func $proc_exit (param i32)))
  (memory (export "memory") 1)
  (global $heap (mut i32) (i32.const 4096))
  (global $start (mut i32) (i32.const 0))
  (global $out (mut i32) (i32.const 0))
  (func $alloc (export "ari_alloc") (param $n i32) (result i32) (local $p i32)
    (local.set $p (global.get $heap))
    (global.set $heap (i32.add (global.get $heap) (local.get $n)))
    (local.get $p))
  ;; A CBOR list of n items at the heap: $put and $put_bytes append them, and $end returns it as an
  ;; export's result, (ptr << 32 | len). [1024, 4096) is the WASI calls' scratch.
  (func $begin (param $n i32)
    (global.set $start (global.get $heap))
    (i32.store8 (global.get $heap) (i32.or (i32.const 0x80) (local.get $n)))
    (global.set $out (i32.add (global.get $heap) (i32.const 1))))
  ;; An unsigned integer: 0x1b, then its eight bytes, big-endian.
  (func $put (param $v i64) (local $i i32)
    (i32.store8 (global.get $out) (i32.const 0x1b))
    (loop $l
      (i64.store8 (i32.sub (i32.add (global.get $out) (i32.const 8)) (local.get $i))
        (i64.shr_u (local.get $v) (i64.extend_i32_u (i32.mul (local.get $i) (i32.const 8)))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 8))))
    (global.set $out (i32.add (global.get $out) (i32.const 9))))
  (func $put_e (param $errno i32) (call $put (i64.extend_i32_u (local.get $errno))))
  ;; A byte string: 0x5a, its length's four bytes, big-endian, then the bytes.
  (func $put_bytes (param $src i32) (param $n i32)
    (i32.store8 (global.get $out) (i32.const 0x5a))
    (i32.store8 offset=1 (global.get $out) (i32.shr_u (local.get $n) (i32.const 24)))
    (i32.store8 offset=2 (global.get $out) (i32.shr_u (local.get $n) (i32.const 16)))
    (i32.store8 offset=3 (global.get $out) (i32.shr_u (local.get $n) (i32.const 8)))
    (i32.store8 offset=4 (global.get $out) (local.get $n))
    (memory.copy (i32.add (global.get $out) (i32.const 5)) (local.get $src) (local.get $n))
    (global.set $out (i32.add (global.get $out) (i32.add (i32.const 5) (local.get $n)))))
  (func $end (result i64)
    (global.set $heap (global.get $out))
    (i64.or (i64.shl (i64.extend_i32_u (global.get $start)) (i64.const 32))
            (i64.extend_i32_u (i32.sub (global.get $out) (global.get $start)))))
  ;; The first argument, a small unsigned integer: the byte after the list's head.
  (func $arg (param $p i32) (result i32) (i32.load8_u offset=1 (local.get $p)))

  ;; (clock id): [clock_time_get's errno, the time, clock_res_get's errno, the resolution].
  (func (export "clock") (param $p i32) (param $n i32) (result i64) (local $e i32) (local $r i32)
    (i64.store (i32.const 1024) (i64.const 0))
    (i64.store (i32.const 1032) (i64.const 0))
    (local.set $e (call $clock_time_get (call $arg (local.get $p)) (i64.const 1) (i32.const 1024)))
    (local.set $r (call $clock_res_get (call $arg (local.get $p)) (i32.const 1032)))
    (call $begin (i32.const 4))
    (call $put_e (local.get $e))
    (call $put (i64.load (i32.const 1024)))
    (call $put_e (local.get $r))
    (call $put (i64.load (i32.const 1032)))
    (call $end))
  ;; (random): [random_get's errno, 32 random bytes, its errno for a buffer past the memory's end].
  (func (export "random") (param i32 i32) (result i64) (local $e i32)
    (memory.fill (i32.const 1024) (i32.const 0) (i32.const 32))
    (local.set $e (call $random_get (i32.const 1024) (i32.const 32)))
    (call $begin (i32.const 3))
    (call $put_e (local.get $e))
    (call $put_bytes (i32.const 1024) (i32.const 32))
    (call $put_e (call $random_get (i32.const -16) (i32.const 32)))
    (call $end))
  ;; (args): [args_sizes_get's errno, argc, the strings' bytes, args_get's errno, argv[1]'s offset
  ;; into the strings, the strings, environ_sizes_get's errno, the variables, their bytes].
  (func (export "args") (param i32 i32) (result i64) (local $e1 i32) (local $e2 i32) (local $e3 i32)
    (i32.store (i32.const 1032) (i32.const -1))
    (i32.store (i32.const 1036) (i32.const -1))
    (local.set $e1 (call $args_sizes_get (i32.const 1024) (i32.const 1028)))
    (local.set $e2 (call $args_get (i32.const 1040) (i32.const 1088)))
    (local.set $e3 (call $environ_sizes_get (i32.const 1032) (i32.const 1036)))
    (call $begin (i32.const 9))
    (call $put_e (local.get $e1))
    (call $put (i64.load32_u (i32.const 1024)))
    (call $put (i64.load32_u (i32.const 1028)))
    (call $put_e (local.get $e2))
    (call $put (i64.extend_i32_u (i32.sub (i32.load (i32.const 1044)) (i32.const 1088))))
    (call $put_bytes (i32.const 1088) (i32.load (i32.const 1028)))
    (call $put_e (local.get $e3))
    (call $put (i64.load32_u (i32.const 1032)))
    (call $put (i64.load32_u (i32.const 1036)))
    (call $end))
  ;; (files): the errnos of path_open, fd_read(3), fd_readdir, sock_send, poll_oneoff on an fd's
  ;; reading, and fd_prestat_get(3).
  (data (i32.const 16) "data.txt")
  (func (export "files") (param i32 i32) (result i64)
    (call $begin (i32.const 6))
    (call $put_e (call $path_open (i32.const 3) (i32.const 0) (i32.const 16) (i32.const 8)
      (i32.const 0) (i64.const 0) (i64.const 0) (i32.const 0) (i32.const 1024)))
    (call $put_e (call $fd_read (i32.const 3) (i32.const 64) (i32.const 1) (i32.const 1024)))
    (call $put_e (call $fd_readdir (i32.const 3) (i32.const 1200) (i32.const 64) (i64.const 0)
      (i32.const 1024)))
    (call $put_e (call $sock_send (i32.const 3) (i32.const 64) (i32.const 1) (i32.const 0)
      (i32.const 1024)))
    (i32.store8 (i32.const 1208) (i32.const 1)) ;; the subscription at 1200 is an fd_read's
    (call $put_e (call $poll_oneoff (i32.const 1200) (i32.const 1300) (i32.const 1)
      (i32.const 1024)))
    (call $put_e (call $fd_prestat_get (i32.const 3) (i32.const 1024)))
    (call $end))
  ;; (stdio): [fd_write(1)'s errno, the bytes it took, fd_write(2)'s, its bytes, fd_read(0)'s, the
  ;; bytes it read, fd_write(1)'s for iovecs past the memory's end, fd_fdstat_get(1)'s, stdout's
  ;; filetype and its rights, fd_filestat_get(1)'s, its filetype and its size, fd_write(1)'s for
  ;; 1024 empty iovecs, and for 1025 iovecs].
  (data (i32.const 64) "\68\00\00\00\06\00\00\00\70\00\00\00\06\00\00\00")
  (data (i32.const 104) "hello ")
  (data (i32.const 112) "world\n")
  (func (export "stdio") (param i32 i32) (result i64)
    (i32.store (i32.const 1032) (i32.const -1))
    (memory.fill (i32.const 1072) (i32.const 0xff) (i32.const 64))
    (call $begin (i32.const 15))
    (call $put_e (call $fd_write (i32.const 1) (i32.const 64) (i32.const 2) (i32.const 1024)))
    (call $put (i64.load32_u (i32.const 1024)))
    (call $put_e (call $fd_write (i32.const 2) (i32.const 64) (i32.const 1) (i32.const 1028)))
    (call $put (i64.load32_u (i32.const 1028)))
    (call $put_e (call $fd_read (i32.const 0) (i32.const 64) (i32.const 1) (i32.const 1032)))
    (call $put (i64.load32_u (i32.const 1032)))
    (call $put_e (call $fd_write (i32.const 1) (i32.const -16) (i32.const 1) (i32.const 1024)))
    (call $put_e (call $fd_fdstat_get (i32.const 1) (i32.const 1040)))
    (call $put (i64.load8_u (i32.const 1040)))
    (call $put (i64.load (i32.const 1048)))
    (call $put_e (call $fd_filestat_get (i32.const 1) (i32.const 1072)))
    (call $put (i64.load8_u (i32.const 1088)))
    (call $put (i64.load (i32.const 1104)))
    (call $put_e (call $fd_write (i32.const 1) (i32.const 57344) (i32.const 1024) (i32.const 1024)))
    (call $put_e (call $fd_write (i32.const 1) (i32.const 64) (i32.const 1025) (i32.const 1024)))
    (call $end))
  ;; (sleep): [poll_oneoff's errno for a 1 ms sleep on the monotonic clock, the events it gave,
  ;; the event's userdata, its errno and its type, and poll_oneoff's errno for no subscription].
  (func (export "sleep") (param i32 i32) (result i64)
    (memory.fill (i32.const 1200) (i32.const 0) (i32.const 48))
    (memory.fill (i32.const 1300) (i32.const 0xff) (i32.const 32))
    (i32.store (i32.const 1024) (i32.const -1))
    (i64.store (i32.const 1200) (i64.const 0x12345678))
    (i32.store (i32.const 1216) (i32.const 1))
    (i64.store (i32.const 1224) (i64.const 1000000))
    (call $begin (i32.const 6))
    (call $put_e (call $poll_oneoff (i32.const 1200) (i32.const 1300) (i32.const 1)
      (i32.const 1024)))
    (call $put (i64.load32_u (i32.const 1024)))
    (call $put (i64.load (i32.const 1300)))
    (call $put (i64.load16_u (i32.const 1308)))
    (call $put (i64.load8_u (i32.const 1310)))
    (call $put_e (call $poll_oneoff (i32.const 1200) (i32.const 1300) (i32.const 0)
      (i32.const 1024)))
    (call $end))
  ;; (exit code): proc_exit(code).
  (func (export "exit") (param $p i32) (param $n i32) (result i64)
    (call $proc_exit (call $arg (local.get $p)))
    (unreachable))
  ;; (writes n): n hundred fd_write(1) calls, each of 1024 empty iovecs.
  (func (export "writes") (param $p i32) (param $n i32) (result i64) (local $i i32) (local $k i32)
    (local.set $k (i32.mul (call $arg (local.get $p)) (i32.const 100)))
    (loop $l
      (drop (call $fd_write (i32.const 1) (i32.const 57344) (i32.const 1024) (i32.const 1024)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (local.get $k))))
    (i64.const 0))
  ;; (tick-tock n): n thousand clock_time_get calls.
  (func (export "tick-tock") (param $p i32) (param $n i32) (result i64) (local $i i32) (local $k i32)
    (local.set $k (i32.mul (call $arg (local.get $p)) (i32.const 1000)))
    (loop $l
      (drop (call $clock_time_get (i32.const 1) (i64.const 0) (i32.const 1024)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (local.get $k))))
    (i64.const 0))
)
)WAT";

std::string wasi_doc(const std::string &extra = std::string()) {
  return "requires: [wasm]\n"
         "wasm:\n"
         "  module: wasi.wat\n"
         "  export: [clock, random, args, files, stdio, sleep, exit, tick-tock, writes]\n" +
         extra + "root:\n  - text: hi\n";
}

// The items of a list the guest returned, which a program stored with state-data-set.
std::vector<se::value_t> items_at(cvc::app &app, const std::string &path) {
  const se::value_t v = data_at(app, path);
  const auto *l = std::get_if<se::list_ptr>(&v.v);
  return l && *l ? **l : std::vector<se::value_t>();
}

std::string bytes_of(const se::value_t &v) {
  const auto *b = std::get_if<se::bytes_value>(&v.v);
  return b ? b->data : std::string();
}

class WasmWasiTest : public WasmEngineTest {
protected:
  void SetUp() override {
    WasmEngineTest::SetUp();
    write("wasi.wat", kWasiGuest);
    write("all.wat", kWasiAll);
  }

  // The load's error, or "" when `text` loads (its warnings in `warns`).
  static std::string load_error(AppRuntime &art, const std::string &name, const std::string &text,
                                std::vector<std::string> *warns = nullptr) {
    try {
      std::vector<std::string> w = art.load(write(name, text).string());
      if (warns)
        *warns = std::move(w);
    } catch (const std::exception &e) {
      return e.what();
    }
    return "";
  }
};

} // namespace

// A module built for WASI loads where nothing is granted: each of the 46 imports is there with its
// type, and a start that scans the preopens, reads argc and the clock gets what it needs.
TEST_F(WasmWasiTest, AGuestBuiltForWasiLoadsWhereNothingIsGranted) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  std::vector<std::string> warns;
  EXPECT_EQ(load_error(art, "all.ari",
                       "meta: {min_libcvc: 3.7.13}\nrequires: [wasm]\nwasm: all.wat\n"
                       "root:\n  - text: hi\n",
                       &warns),
            "");
  for (const std::string &w : warns)
    ADD_FAILURE() << w;
}

// The clocks and random numbers work: realtime is the system clock's, monotonic doesn't go back,
// each has a microsecond's resolution, and an unknown clock is EINVAL; random_get fills its buffer,
// and one past the memory's end is EFAULT, not a trap.
TEST_F(WasmWasiTest, ClocksAndRandomNumbersWork) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "clock.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(state-data-set \"real\" (clock 0))\n"
                     "(state-data-set \"mono1\" (clock 1))\n"
                     "(state-data-set \"mono2\" (clock 1))\n"
                     "(state-data-set \"bad\" (clock 9))\n"
                     "(state-data-set \"r1\" (random))\n"
                     "(state-data-set \"r2\" (random))"),
            "");
  const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
  const std::vector<se::value_t> real = items_at(app, "ui.wa.real");
  ASSERT_EQ(real.size(), 4u);
  EXPECT_EQ(int_of(real[0]), 0);
  EXPECT_LT(std::abs(now - int_of(real[1])), std::int64_t(60'000'000'000)) << "the system clock";
  EXPECT_EQ(int_of(real[2]), 0);
  EXPECT_EQ(int_of(real[3]), 1000) << "a microsecond";
  const std::vector<se::value_t> m1 = items_at(app, "ui.wa.mono1");
  const std::vector<se::value_t> m2 = items_at(app, "ui.wa.mono2");
  ASSERT_EQ(m1.size(), 4u);
  ASSERT_EQ(m2.size(), 4u);
  EXPECT_EQ(int_of(m1[0]), 0);
  EXPECT_GT(int_of(m1[1]), 0);
  EXPECT_LE(int_of(m1[1]), int_of(m2[1])) << "monotonic";
  const std::vector<se::value_t> bad = items_at(app, "ui.wa.bad");
  ASSERT_EQ(bad.size(), 4u);
  EXPECT_EQ(int_of(bad[0]), 28) << "clock_time_get of no clock: EINVAL";
  EXPECT_EQ(int_of(bad[2]), 28) << "clock_res_get of no clock: EINVAL";

  const std::vector<se::value_t> r1 = items_at(app, "ui.wa.r1");
  const std::vector<se::value_t> r2 = items_at(app, "ui.wa.r2");
  ASSERT_EQ(r1.size(), 3u);
  ASSERT_EQ(r2.size(), 3u);
  EXPECT_EQ(int_of(r1[0]), 0);
  EXPECT_EQ(bytes_of(r1[1]).size(), 32u);
  EXPECT_NE(bytes_of(r1[1]), std::string(32, '\0')) << "random_get filled the buffer";
  EXPECT_NE(bytes_of(r1[1]), bytes_of(r2[1]));
  EXPECT_EQ(int_of(r1[2]), 21) << "a buffer past the memory's end: EFAULT";
}

// argv is the module's file name, then the block's wasi: args; the environment is empty.
TEST_F(WasmWasiTest, ArgsAreTheBlocksAndTheEnvironmentIsEmpty) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "args.ari", wasi_doc("  wasi: {args: [--quiet]}\n")), "");
  EXPECT_EQ(run(art, "(state-data-set \"a\" (args))"), "");
  const std::vector<se::value_t> a = items_at(app, "ui.wa.a");
  ASSERT_EQ(a.size(), 9u);
  EXPECT_EQ(int_of(a[0]), 0);
  EXPECT_EQ(int_of(a[1]), 2) << "argc";
  EXPECT_EQ(int_of(a[2]), 17) << "the strings, each NUL-terminated";
  EXPECT_EQ(int_of(a[3]), 0);
  EXPECT_EQ(int_of(a[4]), 9) << "argv[1] follows argv[0]";
  EXPECT_EQ(bytes_of(a[5]), std::string("wasi.wat\0--quiet\0", 17));
  EXPECT_EQ(int_of(a[6]), 0);
  EXPECT_EQ(int_of(a[7]), 0) << "no variables";
  EXPECT_EQ(int_of(a[8]), 0);

  AppRuntime plain(app, "ui.wb");
  plain.use_script_engine(engine);
  ASSERT_EQ(load_error(plain, "plain.ari", wasi_doc()), "");
  EXPECT_EQ(run(plain, "(state-data-set \"a\" (args))"), "");
  const std::vector<se::value_t> b = items_at(app, "ui.wb.a");
  ASSERT_EQ(b.size(), 9u);
  EXPECT_EQ(int_of(b[1]), 1) << "without wasi:, the module's name alone";
  EXPECT_EQ(bytes_of(b[5]), std::string("wasi.wat\0", 9));
}

// Nothing is granted, so every file, directory and socket call, and a poll on an fd, is
// ENOTCAPABLE, and no fd is a preopened directory: fd_prestat_get is EBADF, where wasi-libc's scan
// of them stops.
TEST_F(WasmWasiTest, FileCallsAreNotCapable) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "files.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(state-data-set \"f\" (files))"), "");
  const std::vector<se::value_t> f = items_at(app, "ui.wa.f");
  ASSERT_EQ(f.size(), 6u);
  const char *const calls[] = {"path_open", "fd_read(3)", "fd_readdir", "sock_send",
                               "poll_oneoff(fd_read)"};
  for (int i = 0; i < 5; ++i)
    EXPECT_EQ(int_of(f[i]), 76) << calls[i] << ": ENOTCAPABLE";
  EXPECT_EQ(int_of(f[5]), 8) << "fd_prestat_get(3): EBADF";
}

// stdout and stderr take every byte they're given (and drop it); stdin is at its end; stdout is a
// writable character device, to fd_fdstat_get and fd_filestat_get; iovecs past the memory's end
// are EFAULT, and a call takes at most 1024 (IOV_MAX): more is EINVAL.
TEST_F(WasmWasiTest, StdoutIsASinkAndStdinIsEmpty) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "stdio.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(state-data-set \"s\" (stdio))"), "");
  const std::vector<se::value_t> s = items_at(app, "ui.wa.s");
  ASSERT_EQ(s.size(), 15u);
  EXPECT_EQ(int_of(s[0]), 0);
  EXPECT_EQ(int_of(s[1]), 12) << "stdout: both iovecs";
  EXPECT_EQ(int_of(s[2]), 0);
  EXPECT_EQ(int_of(s[3]), 6) << "stderr";
  EXPECT_EQ(int_of(s[4]), 0);
  EXPECT_EQ(int_of(s[5]), 0) << "stdin reads nothing";
  EXPECT_EQ(int_of(s[6]), 21) << "EFAULT";
  EXPECT_EQ(int_of(s[7]), 0);
  EXPECT_EQ(int_of(s[8]), 2) << "a character device";
  EXPECT_EQ(int_of(s[9]), 64) << "fd_write's right";
  EXPECT_EQ(int_of(s[10]), 0) << "fd_filestat_get(1)";
  EXPECT_EQ(int_of(s[11]), 2) << "a character device, the filetype at offset 16";
  EXPECT_EQ(int_of(s[12]), 0) << "its size, zeroed";
  EXPECT_EQ(int_of(s[13]), 0) << "1024 iovecs";
  EXPECT_EQ(int_of(s[14]), 28) << "1025 iovecs: EINVAL";
}

// A sleep is a poll of a clock, which fires at once: one event, the subscription's userdata, no
// error, the clock's type. A poll of nothing is EINVAL.
TEST_F(WasmWasiTest, ASleepReturnsAtOnce) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "sleep.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(state-data-set \"s\" (sleep))"), "");
  const std::vector<se::value_t> s = items_at(app, "ui.wa.s");
  ASSERT_EQ(s.size(), 6u);
  EXPECT_EQ(int_of(s[0]), 0) << "poll_oneoff of a clock";
  EXPECT_EQ(int_of(s[1]), 1) << "one event";
  EXPECT_EQ(int_of(s[2]), 0x12345678) << "the subscription's userdata";
  EXPECT_EQ(int_of(s[3]), 0) << "no error";
  EXPECT_EQ(int_of(s[4]), 0) << "a clock's event";
  EXPECT_EQ(int_of(s[5]), 28) << "no subscription: EINVAL";
}

// proc_exit ends the guest, not the host: status 0 returns nil, any other is a WasmError with
// `exit`. Its instance goes (wasi-libc's exit has run its teardown), so every later call is a
// WasmError with `exited` until the document reloads.
TEST_F(WasmWasiTest, ProcExitEndsTheGuestNotTheHost) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "exit.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(assert (= (exit 0) nil) \"status 0\")\n"
                     "(state-set \"x\" (try (clock 1) (catch (WasmError e) (get-attr e "
                     "\"exited\"))))\n"
                     "(state-set \"m\" (try (exit 0) (catch (WasmError e) (get-attr e "
                     "\"message\"))))"),
            "");
  EXPECT_EQ(val(app, "ui.wa.x"), "0") << "the guest has ended";
  EXPECT_NE(val(app, "ui.wa.m").find("the guest has exited (status 0)"), std::string::npos)
      << val(app, "ui.wa.m");

  // The document's reload starts a new instance; an exit in an activation of its own ends it too.
  ASSERT_EQ(load_error(art, "exit.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(assert (= (car (clock 1)) 0) \"a new instance\")\n"
                     "(assert (= (await (exit-async 0)) nil) \"an activation of its own\")\n"
                     "(state-set \"y\" (try (clock 1) (catch (WasmError e) (get-attr e "
                     "\"exited\"))))"),
            "");
  EXPECT_EQ(val(app, "ui.wa.y"), "0");

  ASSERT_EQ(load_error(art, "exit.ari", wasi_doc()), "");
  EXPECT_EQ(run(art, "(state-set \"e\" (try (exit 3) (catch (WasmError e) (begin (state-set "
                     "\"m3\" (get-attr e \"message\")) (get-attr e \"exit\")))))\n"
                     "(state-set \"m\" (try (exit 3) (catch (WasmError e) (get-attr e "
                     "\"message\"))))\n"
                     "(state-set \"x\" (try (await (clock-async 1)) (catch (WasmError e) "
                     "(get-attr e \"exited\"))))"),
            "");
  EXPECT_EQ(val(app, "ui.wa.e"), "3");
  EXPECT_NE(val(app, "ui.wa.m3").find("exited with status 3"), std::string::npos)
      << val(app, "ui.wa.m3");
  EXPECT_NE(val(app, "ui.wa.m").find("the guest has exited (status 3)"), std::string::npos)
      << val(app, "ui.wa.m");
  EXPECT_EQ(val(app, "ui.wa.x"), "3") << "an activation of its own is refused too";

  // A setup that exits, _initialize or ari_init, whatever its status, ends the guest before its
  // first call: the load fails.
  const auto setup = [](int status) {
    return "(module (import \"wasi_snapshot_preview1\" \"proc_exit\" (func $exit (param i32)))\n"
           "  (memory (export \"memory\") 1)\n"
           "  (func (export \"_initialize\") (call $exit (i32.const " +
           std::to_string(status) + "))))\n";
  };
  write("setup0.wat", setup(0));
  write("setup4.wat", setup(4));
  write("init0.wat",
        "(module (import \"wasi_snapshot_preview1\" \"proc_exit\" (func $exit (param i32)))\n"
        "  (memory (export \"memory\") 1)\n"
        "  (func (export \"ari_alloc\") (param i32) (result i32) (i32.const 1024))\n"
        "  (func (export \"ari_init\") (param i32 i32) (result i64)\n"
        "    (call $exit (i32.const 0)) (unreachable)))\n");
  AppRuntime third(app, "ui.wc");
  third.use_script_engine(engine);
  const std::string setup0 =
      load_error(third, "setup0.ari", "requires: [wasm]\nwasm: setup0.wat\nroot:\n  - text: hi\n");
  EXPECT_NE(setup0.find("_initialize: exited with status 0, so the guest ended in its setup"),
            std::string::npos)
      << setup0;
  EXPECT_NE(
      load_error(third, "setup4.ari", "requires: [wasm]\nwasm: setup4.wat\nroot:\n  - text: hi\n")
          .find("_initialize: exited with status 4"),
      std::string::npos);
  const std::string init0 =
      load_error(third, "init0.ari", "requires: [wasm]\nwasm: init0.wat\nroot:\n  - text: hi\n");
  EXPECT_NE(init0.find("ari_init exited with status 0"), std::string::npos) << init0;
}

// A WASI call is a host call, charged a step: a loop of clock_time_get calls that its fuel alone
// would let through is stopped by the action's step cap.
TEST_F(WasmWasiTest, AWasiCallIsChargedAStep) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "tick.ari", wasi_doc()), "");
  auto &st = cvc::state::instance(app);
  st("ariadne.limits.action_max_time").value(std::string("10"));
  st("ariadne.limits.action_max_steps").value(std::string("0"));
  EXPECT_EQ(run(art, "(tick-tock 20)"), "") << "no cap: 20000 calls finish";
  st("ariadne.limits.action_max_steps").value(std::string("5000"));
  EXPECT_EQ(run(art, "(tick-tock 1)"), "") << "1000 calls fit under 5000 steps";
  const std::string capped = run(art, "(tick-tock 20)");
  EXPECT_NE(capped.find("max_steps_exceeded"), std::string::npos) << capped;
}

// The iovecs a call walks are bytes it moves, charged with the rest: 1024 empty ones, which cost
// the guest next to nothing, are 8 KiB, 32 steps, so a loop of such writes meets the step cap.
TEST_F(WasmWasiTest, TheIovecsACallWalksAreCharged) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_EQ(load_error(art, "writes.ari", wasi_doc()), "");
  auto &st = cvc::state::instance(app);
  st("ariadne.limits.action_max_time").value(std::string("10"));
  st("ariadne.limits.action_max_steps").value(std::string("0"));
  EXPECT_EQ(run(art, "(writes 2)"), "") << "no cap: 200 writes finish";
  st("ariadne.limits.action_max_steps").value(std::string("5000"));
  EXPECT_EQ(run(art, "(writes 1)"), "") << "100 writes are some 3300 steps";
  const std::string capped = run(art, "(writes 2)");
  EXPECT_NE(capped.find("max_steps_exceeded"), std::string::npos) << capped;
}

// The block's wasi: request: a directory or a variable no grant covers fails the load, naming the
// request (no host grants either yet), so a guest never runs without what it asked for. A
// malformed request fails too; an unknown key only warns.
TEST_F(WasmWasiTest, ARequestOutsideTheGrantFailsTheLoad) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  const std::string dirs = load_error(
      art, "dirs.ari",
      wasi_doc("  wasi:\n    dirs: [{host: /srv/app/data/maps, guest: /maps, mode: ro}]\n"));
  EXPECT_NE(dirs.find("wasi.wat: wasi: dirs: /maps (ro) = /srv/app/data/maps"), std::string::npos)
      << dirs;
  EXPECT_NE(dirs.find("no --wasi-dir grants it"), std::string::npos) << dirs;
  const std::string env = load_error(art, "env.ari", wasi_doc("  wasi: {env: [DATABASE_URL]}\n"));
  EXPECT_NE(env.find("wasi.wat: wasi: env: DATABASE_URL"), std::string::npos) << env;
  EXPECT_NE(env.find("no --wasi-env grants it"), std::string::npos) << env;

  EXPECT_NE(load_error(art, "args.ari", wasi_doc("  wasi: {args: [{a: 1}]}\n"))
                .find("args is a list of strings"),
            std::string::npos);
  EXPECT_NE(load_error(art, "mode.ari",
                       wasi_doc("  wasi: {dirs: [{host: /srv/x, guest: /x, mode: rwx}]}\n"))
                .find("mode is ro or rw"),
            std::string::npos);
  EXPECT_NE(load_error(art, "list.ari", wasi_doc("  wasi: [--quiet]\n")).find("wasi: is a map"),
            std::string::npos);

  std::vector<std::string> warns;
  EXPECT_EQ(load_error(art, "extra.ari", wasi_doc("  wasi: {args: [-v], colour: blue}\n"), &warns),
            "");
  bool warned = false;
  for (const std::string &w : warns)
    warned = warned || w.find("wasi: unknown key 'colour'") != std::string::npos;
  EXPECT_TRUE(warned);
}

// A guest that imports a WASI function with the wrong type, or one preview 1 doesn't have, fails
// the load with the runtime's message naming it: wasmtime's linker's, or WAMR's backend's, which
// gives both types.
TEST_F(WasmWasiTest, AMistypedWasiImportFailsTheLoad) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  write("typo.wat", "(module (import \"wasi_snapshot_preview1\" \"fd_write\" "
                    "(func (param i32 i32 i32) (result i32))))");
  const std::string typo =
      load_error(art, "typo.ari", "requires: [wasm]\nwasm: typo.wat\nroot:\n  - text: hi\n");
#ifdef CVC_ARIADNE_WASM_WAMR
  const char *const kMistyped = "and the host's wasi_snapshot_preview1.fd_write is (func";
#else
  const char *const kMistyped = "incompatible import type";
#endif
  EXPECT_NE(typo.find(kMistyped), std::string::npos) << typo;
  EXPECT_NE(typo.find("fd_write"), std::string::npos) << typo;
  write("wide.wat", "(module (import \"wasi_snapshot_preview1\" \"fd_write\" "
                    "(func (param i32 i32 i32 i32) (result i64))))");
  const std::string wide =
      load_error(art, "wide.ari", "requires: [wasm]\nwasm: wide.wat\nroot:\n  - text: hi\n");
  EXPECT_NE(wide.find(kMistyped), std::string::npos) << wide;
  write("none.wat", "(module (import \"wasi_snapshot_preview1\" \"fd_wrote\" (func)))");
  const std::string none =
      load_error(art, "none.ari", "requires: [wasm]\nwasm: none.wat\nroot:\n  - text: hi\n");
  EXPECT_NE(none.find("fd_wrote"), std::string::npos) << none;
}

namespace {

// A guest over the state imports (§8.4): each export makes one of them, with its path and values
// in the guest's data, and returns its result, or fails with its error's text.
const char kStateGuest[] = R"WAT(
(module
  (import "ari" "call" (func $call (param i32 i32 i32 i32) (result i64)))
  (import "ari" "reply" (func $reply (param i32)))
  (import "ari" "fail" (func $fail (param i32 i32)))
  (import "ari" "state_get" (func $get (param i32 i32) (result i64)))
  (import "ari" "state_exists" (func $exists (param i32 i32) (result i64)))
  (import "ari" "state_children" (func $children (param i32 i32) (result i64)))
  (import "ari" "state_set" (func $set (param i32 i32 i32 i32) (result i64)))
  (import "ari" "state_delete" (func $delete (param i32 i32) (result i64)))
  (import "ari" "state_swap" (func $swap (param i32 i32 i32 i32) (result i64)))
  (import "ari" "state_incr" (func $incr (param i32 i32 i32 i32) (result i64)))
  (import "ari" "state_cas" (func $cas (param i32 i32 i32 i32 i32 i32) (result i64)))
  (memory (export "memory") 1)
  (global $heap (mut i32) (i32.const 4096))
  (func $alloc (export "ari_alloc") (param $n i32) (result i32) (local $p i32)
    (local.set $p (global.get $heap))
    (global.set $heap (i32.add (global.get $heap) (local.get $n)))
    (local.get $p))
  (func $pack (param $p i32) (param $n i32) (result i64)
    (i64.or (i64.shl (i64.extend_i32_u (local.get $p)) (i64.const 32))
            (i64.extend_i32_u (local.get $n))))
  ;; An import's result: its CBOR, or fail with its error's text when it is < 0.
  (func $ok (param $r i64) (result i64) (local $dst i32)
    (local.set $dst (global.get $heap))
    (call $reply (local.get $dst))
    (if (i64.lt_s (local.get $r) (i64.const 0))
      (then (call $fail (local.get $dst) (i32.wrap_i64 (i64.sub (i64.const 0) (local.get $r))))
            (unreachable)))
    (global.set $heap (i32.add (local.get $dst) (i32.wrap_i64 (local.get $r))))
    (call $pack (local.get $dst) (i32.wrap_i64 (local.get $r))))
  (data (i32.const 16) "n")
  (data (i32.const 24) "\18\29")
  (data (i32.const 32) "flag")
  (data (i32.const 40) "\62on")
  (data (i32.const 48) "\63off")
  (data (i32.const 56) "gone")
  (data (i32.const 64) "box")
  (data (i32.const 72) "count")
  (data (i32.const 80) "state-incr")
  (data (i32.const 96) "\81\65count")
  (data (i32.const 112) "state-set-typed")
  (data (i32.const 128) "\82\61n\6299")
  ;; (bump): (state-set "n" 41), then (state-incr "n").
  (func (export "bump") (param i32 i32) (result i64)
    (drop (call $ok (call $set (i32.const 16) (i32.const 1) (i32.const 24) (i32.const 2))))
    (call $ok (call $incr (i32.const 16) (i32.const 1) (i32.const 0) (i32.const 0))))
  (func (export "get-n") (param i32 i32) (result i64)
    (call $ok (call $get (i32.const 16) (i32.const 1))))
  ;; (cas-flag): (state-cas "flag" nil "on").
  (func (export "cas-flag") (param i32 i32) (result i64)
    (call $ok (call $cas (i32.const 32) (i32.const 4) (i32.const 0) (i32.const 0)
                         (i32.const 40) (i32.const 3))))
  ;; (swap-flag): (state-swap "flag" "off").
  (func (export "swap-flag") (param i32 i32) (result i64)
    (call $ok (call $swap (i32.const 32) (i32.const 4) (i32.const 48) (i32.const 4))))
  (func (export "kids") (param i32 i32) (result i64)
    (call $ok (call $children (i32.const 64) (i32.const 3))))
  (func (export "is-gone") (param i32 i32) (result i64)
    (call $ok (call $exists (i32.const 56) (i32.const 4))))
  (func (export "del") (param i32 i32) (result i64)
    (call $ok (call $delete (i32.const 56) (i32.const 4))))
  ;; (count-fast): 500 of (state-incr "count") through the state import.
  (func (export "count-fast") (param i32 i32) (result i64) (local $i i32)
    (loop $l
      (drop (call $ok (call $incr (i32.const 72) (i32.const 5) (i32.const 0) (i32.const 0))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 500))))
    (i64.const 0))
  ;; (count-slow): the same, each through call.
  (func (export "count-slow") (param i32 i32) (result i64) (local $i i32)
    (loop $l
      (drop (call $ok (call $call (i32.const 80) (i32.const 10) (i32.const 96) (i32.const 7))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 500))))
    (i64.const 0))
  ;; (set-typed): (state-set-typed "n" "99") through call.
  (func (export "set-typed") (param i32 i32) (result i64)
    (call $ok (call $call (i32.const 112) (i32.const 15) (i32.const 128) (i32.const 6))))
)
)WAT";

std::string state_doc(const std::string &extra = std::string()) {
  return "requires: [wasm]\n"
         "wasm:\n"
         "  module: state.wat\n"
         "  export: [bump, get-n, cas-flag, swap-flag, kids, is-gone, del, count-fast, "
         "count-slow, set-typed]\n" +
         extra + "root:\n  - text: hi\n";
}

class WasmStateTest : public WasmEngineTest {
protected:
  void SetUp() override {
    WasmEngineTest::SetUp();
    write("state.wat", kStateGuest);
  }
};

} // namespace

// The state imports are the lane's own state functions, under the document's prefix: a set and an
// increment, a get, a compare-and-set and a swap, the children, and a delete.
TEST_F(WasmStateTest, TheStateImportsAreTheLanesStateFunctions) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("state.ari", state_doc()).string()));
  auto &st = cvc::state::instance(app);
  st("ui.wa.box.a").value(std::string("1"));
  st("ui.wa.box.b").value(std::string("2"));
  st("ui.wa.gone").value(std::string("x"));
  EXPECT_EQ(run(art, "(assert (= (bump) 42) \"a set, then an increment\")\n"
                     "(assert (= (get-n) \"42\") \"a get\")\n"
                     "(assert (= (cas-flag) #t) \"a compare-and-set from nil\")\n"
                     "(assert (not (cas-flag)) \"no longer nil\")\n"
                     "(assert (= (swap-flag) \"on\") \"a swap\")\n"
                     "(assert (= (kids) (state-children \"box\")) \"as the DSL lists them\")\n"
                     "(assert (= (length (kids)) 2) \"the children\")\n"
                     "(assert (= (is-gone) #t) \"there\")\n"
                     "(del)\n"
                     "(assert (not (is-gone)) \"deleted\")"),
            "");
  EXPECT_EQ(val(app, "ui.wa.n"), "42") << "under the document's prefix";
  EXPECT_EQ(val(app, "ui.wa.flag"), "off");
  EXPECT_FALSE(st.findDescendant("n")) << "nothing written outside it";
}

// imports: [state.read] lets the readers through and refuses every writer, the atomics too, as a
// PermissionError, through a state import or through call.
TEST_F(WasmStateTest, ImportsNarrowTheStateImports) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("narrow.ari", state_doc("  imports: [state.read]\n")).string()));
  cvc::state::instance(app)("ui.wa.n").value(std::string("7"));
  const std::string caught = " (catch (WasmError e) (get-attr e \"message\"))))\n";
  EXPECT_EQ(run(art, "(assert (= (get-n) \"7\") \"a reader\")\n"
                     "(state-set \"set\" (try (bump)" +
                         caught + "(state-set \"cas\" (try (cas-flag)" + caught +
                         "(state-set \"call\" (try (count-slow)" + caught),
            "");
  for (const char *k : {"ui.wa.set", "ui.wa.cas", "ui.wa.call"})
    EXPECT_NE(val(app, k).find("PermissionError"), std::string::npos) << k << ": " << val(app, k);
  EXPECT_EQ(val(app, "ui.wa.n"), "7");
  EXPECT_EQ(val(app, "ui.wa.flag"), "");
}

// state-set-typed writes a node's value, so it is state.write's: under imports: [state.read] a
// guest's call to it is a PermissionError and the node keeps its value; with state.write it
// writes.
TEST_F(WasmStateTest, StateSetTypedIsAStateWriter) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime narrow(app, "ui.wa");
  narrow.use_script_engine(engine);
  ASSERT_NO_THROW(
      narrow.load(write("narrow.ari", state_doc("  imports: [state.read]\n")).string()));
  cvc::state::instance(app)("ui.wa.n").value(std::string("7"));
  EXPECT_EQ(run(narrow, "(state-set \"m\" (try (set-typed) "
                        "(catch (WasmError e) (get-attr e \"message\"))))"),
            "");
  EXPECT_NE(val(app, "ui.wa.m").find("PermissionError"), std::string::npos) << val(app, "ui.wa.m");
  EXPECT_EQ(val(app, "ui.wa.n"), "7") << "refused before it wrote";

  AppRuntime wide(app, "ui.wb");
  wide.use_script_engine(engine);
  ASSERT_NO_THROW(
      wide.load(write("wide.ari", state_doc("  imports: [state.read, state.write]\n")).string()));
  cvc::state::instance(app)("ui.wb.n").value(7);
  EXPECT_EQ(run(wide, "(assert (= (set-typed) \"99\") \"the text stored\")"), "");
  EXPECT_EQ(val(app, "ui.wb.n"), "99");
  EXPECT_EQ(cvc::state::instance(app)("ui.wb.n").valueTypeName(), "int") << "its type kept";
}

// A state import is a step, made in the guest's slice; a call ends the slice for the activation's
// loop to make it, and costs that program's steps. 500 increments fit under a cap of 3000 steps
// one way, and not the other.
TEST_F(WasmStateTest, AStateImportCostsAStepWhereACallEndsTheSlice) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("count.ari", state_doc()).string()));
  auto &st = cvc::state::instance(app);
  st("ariadne.limits.action_max_time").value(std::string("10"));
  st("ariadne.limits.action_max_steps").value(std::string("3000"));
  EXPECT_EQ(run(art, "(count-fast)"), "");
  EXPECT_EQ(val(app, "ui.wa.count"), "500");
  const std::string slow = run(art, "(count-slow)");
  EXPECT_NE(slow.find("max_steps_exceeded"), std::string::npos) << slow;
}

namespace {

// A backend that keeps the text lines a frame draws, for the read lane's tests.
struct TextBackend : Backend {
  std::vector<std::string> texts; // this frame's
  bool saw(const std::string &t) const {
    return std::find(texts.begin(), texts.end(), t) != texts.end();
  }
  Capabilities capabilities() const override { return Capabilities{}; }
  void begin_frame() override { texts.clear(); }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const Size &, float, bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { texts.push_back(t); }
  void text_value(const char *l, const std::string &v) override {
    texts.push_back(std::string(l) + "=" + v);
  }
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool c) override { return {false, false, c}; }
  BoolEdit checkbox(const char *, bool c) override { return {false, false, c}; }
  IntEdit slider_int(const char *, const char *, int c, int, int) override {
    return {false, false, c};
  }
  DoubleEdit slider_double(const char *, const char *, double c, double, double,
                           const char *) override {
    return {false, false, c};
  }
  IndexEdit combo(const char *, int i, const std::vector<std::string> &) override {
    return {false, false, i};
  }
  StringEdit input_text(const char *, const char *, const std::string &c, bool) override {
    return {false, false, c};
  }
};

// The test guest's exports as functions of the read lane too (pure: true), each one a widget's
// visible_when.
std::string pure_doc() {
  return "requires: [wasm]\n"
         "wasm:\n"
         "  module: guest.wat\n"
         "  export: [{name: get-x, pure: true}, {name: set-y, pure: true}, "
         "{name: nap, pure: true}, {name: echo, pure: true}]\n"
         "root:\n"
         "  - text: x is read\n"
         "    visible_when: (= (get-x) \"read\")\n"
         "  - text: y was written\n"
         "    visible_when: (= (set-y) \"ok\")\n"
         "  - text: napped\n"
         "    visible_when: (= (nap) 7)\n"
         "  - text: echoed\n"
         "    visible_when: (= (echo 1 \"a\") (list 1 \"a\"))\n";
}

} // namespace

// A pure export is a function of the read lane (§8.6): a widget's visible_when calls the guest.
// Its call into the lane reaches the state readers, which note what it read, so its result is kept
// until that is written. A writer is refused there, a yield goes straight on, and the export is
// still a function of the document's programs.
TEST_F(WasmEngineTest, APureExportIsAFunctionOfTheReadLane) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.wa");
  art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write("pure.ari", pure_doc()).string()));
  TextBackend backend;
  art.set_backend(backend);
  auto &st = cvc::state::instance(app);
  st("ui.wa.x").value(std::string("read"));
  st("ui.wa.y").value(std::string("untouched"));
  Runtime &rt = art.runtime();
  rt.render();
  EXPECT_TRUE(backend.saw("x is read"));
  EXPECT_FALSE(backend.saw("y was written")) << "a writer isn't the read lane's";
  EXPECT_EQ(val(app, "ui.wa.y"), "untouched");
  EXPECT_TRUE(backend.saw("napped")) << "a yield goes straight on";
  EXPECT_TRUE(backend.saw("echoed"));
  bool refused = false;
  for (const std::string &w : rt.take_reactive_warnings())
    refused = refused || w.find("PermissionError") != std::string::npos;
  EXPECT_TRUE(refused) << "the refused write is reported";

  const std::uint64_t evaluated = rt.reactive_eval_count();
  rt.render();
  EXPECT_TRUE(backend.saw("x is read"));
  EXPECT_LT(rt.reactive_eval_count() - evaluated, 4u) << "get-x's kept result was reused";
  st("ui.wa.x").value(std::string("changed"));
  rt.render();
  EXPECT_FALSE(backend.saw("x is read")) << "what it read was written: it ran again";

  EXPECT_EQ(run(art, "(state-set \"from_program\" (get-x))"), "");
  EXPECT_EQ(val(app, "ui.wa.from_program"), "changed") << "still a function of the programs";
}

// The gas pass (meter.h; G2's second part): every module a runtime compiles is metered, so a
// guest's work counts the same however it is sliced, and in every runtime.
namespace {

namespace gw = cvc::ariadne::wasm;

#ifdef CVC_ARIADNE_WASM_WAMR
// The runtime's own reader of the text format: binaryen's (wasm_transform.h).
std::string wat2wasm(std::string_view text) {
  std::string out, why;
  if (!gw::wat_to_wasm(text, out, why))
    throw std::runtime_error("wat2wasm: " + why);
  return out;
}
#else
std::string wat2wasm(std::string_view text) {
  wasm_byte_vec_t out{};
  if (wasmtime_error_t *e = wasmtime_wat2wasm(text.data(), text.size(), &out)) {
    wasm_name_t msg;
    wasmtime_error_message(e, &msg);
    const std::string why(msg.data, msg.size);
    wasm_byte_vec_delete(&msg);
    wasmtime_error_delete(e);
    throw std::runtime_error("wat2wasm: " + why);
  }
  std::string s(out.data, out.size);
  wasm_byte_vec_delete(&out);
  return s;
}
#endif

// Functions named everywhere an index can name one: calls, a table's elements, a ref.func in a
// global and in a declared segment, exports, the start function, and the name section (boom's
// name, in a trap's backtrace). The import ahead of them all is what the gas import comes after.
const char *kNamed = R"((module
  (import "ari" "yield" (func $yield))
  (type $ii (func (param i32) (result i32)))
  (table $t 4 funcref)
  (elem (i32.const 0) $double $square)
  (elem declare func $triple)
  (global $started (mut i32) (i32.const 0))
  (global $fn funcref (ref.func $triple))
  (start $start)
  (func $start (global.set $started (i32.const 41)))
  (func $double (type $ii) (i32.mul (local.get 0) (i32.const 2)))
  (func $square (type $ii) (i32.mul (local.get 0) (local.get 0)))
  (func $triple (type $ii) (i32.mul (local.get 0) (i32.const 3)))
  (func (export "started") (result i32) (global.get $started))
  (func $fib (export "fib") (param $n i32) (result i32)
    (if (result i32) (i32.lt_u (local.get $n) (i32.const 2))
      (then (local.get $n))
      (else (i32.add (call $fib (i32.sub (local.get $n) (i32.const 1)))
                     (call $fib (i32.sub (local.get $n) (i32.const 2)))))))
  (func (export "via_table") (param $i i32) (param $x i32) (result i32)
    (call_indirect $t (type $ii) (local.get $x) (local.get $i)))
  (func (export "via_ref") (param $x i32) (result i32)
    (table.set $t (i32.const 2) (global.get $fn))
    (call_indirect $t (type $ii) (local.get $x) (i32.const 2)))
  (func (export "pick") (param $k i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get $k)))
        (return (i32.const 10)))
      (return (i32.const 20)))
    (i32.const 30))
  (func (export "sum") (param $n i32) (result i64) (local $i i32) (local $s i64)
    (block $done (loop $l
      (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
      (local.set $s (i64.add (local.get $s) (i64.extend_i32_u (local.get $i))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $l)))
    (local.get $s))
  (func $boom (export "boom") (unreachable)))
)";

// Eight a turn of the loop, and one after it: count(n) costs 8n + 1. With the guest ABI's memory
// and ari_alloc (§8.4), from which a runtime that pauses a guest by Asyncify (WAMR) takes the room
// a paused call's stack unwinds into.
const char *kLoop = R"((module
  (memory (export "memory") 1)
  (func (export "ari_alloc") (param i32) (result i32) (i32.const 1024))
  (func (export "count") (param $n i32) (result i32) (local $i i32)
    (loop $l
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (local.get $n))))
    (local.get $i)))
)";

class WasmGasTest : public ::testing::Test {
protected:
  void SetUp() override {
    rt = gw::make_runtime(error);
    ASSERT_TRUE(rt) << error;
  }

  std::unique_ptr<gw::Instance> instance(std::string_view module, bool text = true) {
    std::shared_ptr<gw::Module> m = rt->compile(module, text, error);
    if (!m)
      return nullptr;
    std::vector<gw::Import> imports(1);
    imports[0].name = "yield";
    imports[0].sync = [](gw::GuestMemory &, std::span<const std::int64_t>, std::string &) {
      return std::int64_t(0);
    };
    return rt->instantiate(m, std::move(imports), {}, error);
  }

  std::int64_t call(gw::Instance &in, const std::string &name, std::vector<std::int64_t> args) {
    std::int64_t r = 0;
    std::uint64_t used = 0;
    if (!in.run(name, std::move(args), 1'000'000'000, r, used, error))
      throw std::runtime_error(name + ": " + error);
    return r;
  }

  // count(1000) in slices of `slice` gas: the gas it took, and in how many polls.
  std::uint64_t count(gw::Instance &in, std::uint64_t slice, std::uint64_t &polls) {
    std::unique_ptr<gw::Call> c = in.start("count", {1000}, error);
    std::uint64_t used = 0;
    if (!c) {
      ADD_FAILURE() << "count: " << error;
      return used;
    }
    for (polls = 1;; ++polls) {
      const gw::Call::State s = c->poll(slice);
      used += c->gas_used();
      if (s == gw::Call::State::done) {
        EXPECT_EQ(c->result(), 1000);
        return used;
      }
      if (s != gw::Call::State::sliced) {
        ADD_FAILURE() << "slices of " << slice << ": " << c->trap();
        return used;
      }
    }
  }

  std::string error;
  std::unique_ptr<gw::Runtime> rt;
};

} // namespace

TEST_F(WasmGasTest, AMeteredModuleDoesWhatItDid) {
  std::unique_ptr<gw::Instance> in = instance(kNamed);
  ASSERT_TRUE(in) << error;
  EXPECT_EQ(call(*in, "started", {}), 41) << "the start function ran, metered";
  EXPECT_EQ(call(*in, "fib", {20}), 6765);
  EXPECT_EQ(call(*in, "via_table", {0, 7}), 14);
  EXPECT_EQ(call(*in, "via_table", {1, 7}), 49);
  EXPECT_EQ(call(*in, "via_ref", {5}), 15);
  EXPECT_EQ(call(*in, "pick", {0}), 10);
  EXPECT_EQ(call(*in, "pick", {1}), 20);
  EXPECT_EQ(call(*in, "pick", {2}), 30);
  EXPECT_EQ(call(*in, "pick", {7}), 30);
  EXPECT_EQ(call(*in, "sum", {100}), 4950);
  std::int64_t r = 0;
  std::uint64_t used = 0;
  EXPECT_FALSE(in->run("boom", {}, 1000, r, used, error));
  EXPECT_NE(error.find("unreachable"), std::string::npos) << error;
  if (error.find("backtrace") != std::string::npos) {
    EXPECT_NE(error.find("boom"), std::string::npos)
        << "the name section moved with the indices: " << error;
  }
}

TEST_F(WasmGasTest, TheCountIsTheSameInAnySlices) {
  std::unique_ptr<gw::Instance> in = instance(kLoop);
  ASSERT_TRUE(in) << error;
  std::uint64_t polls = 0;
  const std::uint64_t whole = count(*in, 1'000'000, polls);
  EXPECT_EQ(whole, 8u * 1000 + 1);
  EXPECT_EQ(polls, 1u);
  for (std::uint64_t slice : {1, 7, 8, 100, 4096}) {
    EXPECT_EQ(count(*in, slice, polls), whole) << "slices of " << slice;
    EXPECT_GT(polls, 1u) << "slices of " << slice;
  }
  // A slice too small for a block ends at it, and the next poll pays for it: the first poll
  // can't pay for a turn of the loop, the next thousand pay for one each, and the last for what
  // follows the loop.
  count(*in, 1, polls);
  EXPECT_EQ(polls, 1002u);
}

TEST_F(WasmGasTest, AModuleIsMeteredOnce) {
  const std::string bin = wat2wasm(kLoop);
  gw::Metered once, twice;
  ASSERT_TRUE(gw::meter(bin, once, error)) << error;
  EXPECT_FALSE(once.already);
  EXPECT_EQ(once.charges, 3u) << "ari_alloc's body, the loop's, and what follows the loop";
  ASSERT_TRUE(gw::meter(once.bytes, twice, error)) << error;
  EXPECT_TRUE(twice.already);
  EXPECT_EQ(twice.bytes, once.bytes);
  // A runtime takes a metered module as it is, and it counts as the one it metered itself.
  std::unique_ptr<gw::Instance> in = instance(once.bytes, false);
  ASSERT_TRUE(in) << error;
  std::uint64_t polls = 0;
  EXPECT_EQ(count(*in, 100, polls), 8u * 1000 + 1);
}

TEST_F(WasmGasTest, WhatThePassCantReadIsRefused) {
  gw::Metered out;
  EXPECT_FALSE(gw::meter("hello, world", out, error));
  EXPECT_NE(error.find("not a WebAssembly module"), std::string::npos) << error;
  EXPECT_FALSE(gw::meter(std::string("\0asm\x0d\0\x01\0", 8), out, error));
  EXPECT_NE(error.find("component"), std::string::npos) << error;

  // A GC type, and a GC instruction. The type is bytes (a type section of one struct of an i32):
  // binaryen, which reads WAT for WAMR, writes no type that nothing uses.
  EXPECT_FALSE(
      gw::meter(std::string("\0asm\x01\0\0\0\x01\x05\x01\x5f\x01\x7f\x00", 15), out, error));
  EXPECT_NE(error.find("GC type"), std::string::npos) << error;
  EXPECT_FALSE(gw::meter(wat2wasm("(module (func (drop (ref.i31 (i32.const 1)))))"), out, error));
  EXPECT_NE(error.find("GC instruction"), std::string::npos) << error;

  // global.get 0, in a module with no globals: the gas global would be global 0, so the module
  // would read it. A runtime refuses the module before the pass sees it (it isn't valid); the
  // pass refuses it too.
  const std::string reach("\0asm\x01\0\0\0"
                          "\x01\x04\x01\x60\x00\x00"
                          "\x03\x02\x01\x00"
                          "\x0a\x07\x01\x05\x00\x23\x00\x1a\x0b",
                          27);
  EXPECT_FALSE(gw::meter(reach, out, error));
  EXPECT_NE(error.find("global index"), std::string::npos) << error;
  EXPECT_EQ(rt->compile(reach, false, error), nullptr);

  // Every prefix of a module is refused or read, never read past.
  const std::string bin = wat2wasm(kNamed);
  for (std::size_t n = 0; n < bin.size(); ++n)
    gw::meter(std::string_view(bin).substr(0, n), out, error);
}

TEST_F(WasmGasTest, AStartFunctionThatNeverEndsIsRefused) {
  EXPECT_EQ(instance("(module (start $s) (func $s (loop $l (br $l))))"), nullptr);
  EXPECT_NE(error.find("start function ran out of gas"), std::string::npos) << error;
}

// ── clients' guests (G4, §6.3 and §8.6) ─────────────────────────────────────────────────────────

namespace {

// A relay's client's guest: client_guest.wat's exports (src/arisrv/tests) and a few more.
const char kClientGuest[] = R"WAT(
(module
  (import "ari" "call" (func $call (param i32 i32 i32 i32) (result i64)))
  (import "ari" "reply" (func $reply (param i32)))
  (import "ari" "fail" (func $fail (param i32 i32)))
  (import "ari" "state_set" (func $state_set (param i32 i32 i32 i32) (result i64)))
  (import "ari" "state_get" (func $state_get (param i32 i32) (result i64)))
  (import "ari" "volume_new" (func $volume_new (param i32 i32) (result i64)))
  (memory (export "memory") 1)
  (global $heap (mut i32) (i32.const 1024))
  (global $inits (mut i32) (i32.const 0))
  (func (export "_initialize") (global.set $inits (i32.add (global.get $inits) (i32.const 1))))
  (func (export "ari_alloc") (param $n i32) (result i32) (local $p i32)
    (local.set $p (global.get $heap))
    (global.set $heap (i32.add (global.get $heap) (local.get $n)))
    (local.get $p))
  (func $pack (param $p i32) (param $n i32) (result i64)
    (i64.or (i64.shl (i64.extend_i32_u (local.get $p)) (i64.const 32))
            (i64.extend_i32_u (local.get $n))))
  (func $answer (param $r i64) (result i64) (local $dst i32)
    (local.set $dst (global.get $heap))
    (call $reply (local.get $dst))
    (if (i64.lt_s (local.get $r) (i64.const 0))
      (then (call $fail (local.get $dst) (i32.wrap_i64 (i64.sub (i64.const 0) (local.get $r))))
            (unreachable)))
    (global.set $heap (i32.add (global.get $heap) (i32.wrap_i64 (local.get $r))))
    (call $pack (local.get $dst) (i32.wrap_i64 (local.get $r))))
  (data (i32.const 16) "score")
  (data (i32.const 32) "\18\2a")
  (data (i32.const 48) "pose")
  (data (i32.const 64) "spawn")
  (data (i32.const 80) "\80")
  (data (i32.const 96) "\a1\64dims\83\01\01\01")
  (func (export "run") (param $p i32) (param $n i32) (result i64)
    (call $pack (local.get $p) (local.get $n)))
  (func (export "inits") (param i32 i32) (result i64)
    (i32.store8 (i32.const 200) (global.get $inits))
    (call $pack (i32.const 200) (i32.const 1)))
  (func (export "write") (param i32 i32) (result i64)
    (drop (call $answer (call $state_set (i32.const 16) (i32.const 5) (i32.const 32) (i32.const 2))))
    (call $answer (call $state_get (i32.const 16) (i32.const 5))))
  (func (export "pose") (param i32 i32) (result i64)
    (call $answer (call $state_set (i32.const 48) (i32.const 4) (i32.const 32) (i32.const 2))))
  (func (export "spawn") (param i32 i32) (result i64)
    (call $answer (call $call (i32.const 64) (i32.const 5) (i32.const 80) (i32.const 1))))
  (func (export "make") (param i32 i32) (result i64)
    (call $answer (call $volume_new (i32.const 96) (i32.const 10))))
  (func (export "grow") (param i32 i32) (result i64)
    (loop $l (br_if $l (i32.ge_s (memory.grow (i32.const 1)) (i32.const 0))))
    (unreachable))
  (func (export "spin") (param i32 i32) (result i64)
    (loop $l (br $l))
    (i64.const 0)))
)WAT";

// A relay's document that runs its clients' guests, under caps of its own.
const char kClientGuestsDoc[] = R"(meta: { name: client guests, min_libcvc: 3.7.5 }
server:
  client_guests: { steps: 3000, memory_mb: 4 }
init: (state-set "status" "up")
)";

struct GuestRun {
  bool done = false;
  ServerDocument::ClientOutcome outcome;
};

std::shared_ptr<GuestRun> run_guest(ServerDocument &doc, const std::string &pid,
                                    const std::string &module, const std::string &entry,
                                    se::value_t args = se::value_t()) {
  auto run = std::make_shared<GuestRun>();
  doc.run_client_guest(pid, module, entry, std::move(args),
                       [run](const ServerDocument::ClientOutcome &o) {
                         run->done = true;
                         run->outcome = o;
                       });
  return run;
}

// Step the document until every run has its outcome, for at most 20 s: a module compiles on the
// app's pool meanwhile.
void settle(ServerDocument &doc, std::initializer_list<std::shared_ptr<GuestRun>> runs) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  for (std::uint64_t tick = 1; std::chrono::steady_clock::now() < until; ++tick) {
    bool all = true;
    for (const auto &r : runs)
      all = all && r->done;
    if (all)
      return;
    doc.step(tick, tick / 120.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

class WasmClientGuestTest : public WasmEngineTest {
protected:
  void SetUp() override {
    WasmEngineTest::SetUp();
    if (!AppRuntime::have_yaml())
      GTEST_SKIP() << "libcvc built without yaml-cpp";
    path = write("client_guests.ari", kClientGuestsDoc).string();
    // No frame budget for the guests' slices (ariadne.limits.wasm_frame_budget, 8 ms): these cases
    // are about what a guest may do. A ServerDocument's step doesn't advance the app's pump frame,
    // so a budget spent stays spent, and on WAMR's interpreter spin's first slice takes ~4 ms:
    // with the budget, the guests started after it never got a slice.
    cvc::state::instance(app)("ariadne.limits.wasm_frame_budget").value(std::string("0"));
    doc = std::make_unique<ServerDocument>(app, "standup");
    ASSERT_EQ(doc->read(path), "");
    doc->use_client_guests(engine);
    doc->load(path);
    module = wat2wasm(kClientGuest);
  }
  void TearDown() override { doc.reset(); }

  cvc::app app;
  std::string path, module;
  std::unique_ptr<ServerDocument> doc;
};

std::string printed(const se::value_t &v) { return se::to_string(v); }

} // namespace

// A client's guest runs as its client's program: its arguments in, its value out, its writes in its
// own participant, its _initialize once per instance, and the same module sent again run again
// (compiled once, and kept).
TEST_F(WasmClientGuestTest, AGuestRunsAsItsClientsProgram) {
  const auto echo =
      run_guest(*doc, "p1", module, "run",
                se::make_list({se::value_t(std::int64_t(41)), se::value_t(std::string("hi"))}));
  const auto write = run_guest(*doc, "p2", module, "write");
  settle(*doc, {echo, write});
  ASSERT_TRUE(echo->done && write->done) << "never ended";
  ASSERT_TRUE(echo->outcome.ok) << echo->outcome.code << ": " << echo->outcome.message;
  EXPECT_EQ(printed(echo->outcome.value), printed(se::make_list({se::value_t(std::int64_t(41)),
                                                                 se::value_t(std::string("hi"))})));
  ASSERT_TRUE(write->outcome.ok) << write->outcome.code << ": " << write->outcome.message;
  EXPECT_EQ(printed(write->outcome.value), printed(se::value_t(std::string("42"))));
  EXPECT_EQ(val(app, "conf.rooms.standup.participants.p2.score"), "42");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("score"), nullptr);

  for (int i = 0; i < 2; ++i) {
    const auto inits = run_guest(*doc, "p1", module, "inits");
    settle(*doc, {inits});
    ASSERT_TRUE(inits->done && inits->outcome.ok) << inits->outcome.message;
    EXPECT_EQ(printed(inits->outcome.value), "1") << "an instance of its own, set up once";
  }
}

// What a client's guest may not do, each a failure of its call: a key the relay owns, a function
// its client's program doesn't have, a host object of its own, memory past its cap, work past its
// step cap.
TEST_F(WasmClientGuestTest, AGuestMayDoOnlyWhatItsClientsProgramMay) {
  cvc::state::instance(app)("conf.rooms.standup.participants.p1.pose").value(std::string("relay"));
  const auto pose = run_guest(*doc, "p1", module, "pose");
  const auto spawn = run_guest(*doc, "p2", module, "spawn");
  const auto make = run_guest(*doc, "p3", module, "make");
  const auto grow = run_guest(*doc, "p4", module, "grow");
  const auto spin = run_guest(*doc, "p5", module, "spin");
  settle(*doc, {pose, spawn, make, grow, spin});
  const struct {
    const char *what;
    std::shared_ptr<GuestRun> run;
    const char *code, *says;
  } cases[] = {{"pose", pose, "failed", "PermissionError"},
               {"spawn", spawn, "failed", "NameError"},
               {"make", make, "failed", "PermissionError"},
               {"grow", grow, "failed", "MemoryError"},
               {"spin", spin, "resource_exhausted", ""}};
  for (const auto &c : cases) {
    ASSERT_TRUE(c.run->done) << c.what << " never ended";
    EXPECT_FALSE(c.run->outcome.ok) << c.what << " ran";
    EXPECT_EQ(c.run->outcome.code, c.code) << c.what << ": " << c.run->outcome.message;
    EXPECT_NE(c.run->outcome.message.find(c.says), std::string::npos)
        << c.what << ": " << c.run->outcome.message;
  }
  EXPECT_EQ(val(app, "conf.rooms.standup.participants.p1.pose"), "relay");
  EXPECT_FALSE(doc->should_close());
}

// The engine's refusals: before a step, bytes that are no module and a module with a start
// function (invalid); in its first steps, a module that doesn't compile, and an export it doesn't
// have (failed).
TEST_F(WasmClientGuestTest, TheEngineRefusesWhatItCantRun) {
  const auto prose = run_guest(*doc, "p1", std::string("not a module"), "run");
  ASSERT_TRUE(prose->done) << "refused at once";
  EXPECT_EQ(prose->outcome.code, "invalid");
  const auto started = run_guest(
      *doc, "p1", wat2wasm("(module (memory (export \"memory\") 1) (start $s) (func $s))"), "run");
  ASSERT_TRUE(started->done) << "refused at once";
  EXPECT_EQ(started->outcome.code, "invalid");
  EXPECT_NE(started->outcome.message.find("start function"), std::string::npos)
      << started->outcome.message;

  // A header, then a section that runs past the end: a module only in name.
  const auto broken = run_guest(*doc, "p1", std::string("\0asm\x01\0\0\0\x01\x7f", 10), "run");
  const auto missing = run_guest(*doc, "p2", module, "no_such_export");
  settle(*doc, {broken, missing});
  ASSERT_TRUE(broken->done && missing->done) << "never ended";
  EXPECT_FALSE(broken->outcome.ok);
  EXPECT_EQ(broken->outcome.code, "invalid") << broken->outcome.message;
  EXPECT_EQ(missing->outcome.code, "failed") << missing->outcome.message;
  EXPECT_NE(missing->outcome.message.find("no_such_export"), std::string::npos)
      << missing->outcome.message;

  // A module that reads as one, but doesn't validate: compiled, and refused there.
  const std::string invalid("\0asm\x01\0\0\0"
                            "\x01\x04\x01\x60\x00\x00"
                            "\x03\x02\x01\x00"
                            "\x0a\x07\x01\x05\x00\x23\x00\x1a\x0b",
                            27);
  const auto bad = run_guest(*doc, "p3", invalid, "run");
  settle(*doc, {bad});
  ASSERT_TRUE(bad->done) << "never ended";
  EXPECT_EQ(bad->outcome.code, "failed") << bad->outcome.message;
  EXPECT_NE(bad->outcome.message.find("doesn't compile"), std::string::npos)
      << bad->outcome.message;
}
