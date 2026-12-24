/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17d-8: SH1's check of the shipped examples
// (ariadne_runtime_test's AriadneMounts.TheShippedExamplesKeepWithinTheLocalBudget) with SH17 on.
// Every example document is mounted as a document from a file, so it runs sandboxed: once in a
// shell that keeps it in the shell's process, once in one that gives it a process of its own (a
// real ari-sandbox-test each), where its programs run, its data is decoded and its pictures are
// read. Each runs 60 frames, and does the same both ways: it opens both ways or neither (a
// document this shell refuses, SH12, is refused both ways for the same reason, and listed), and
// is held to its budget (a document from a file's) both ways or neither. In its own process its
// replica refused none of its writes, none of its decodes failed, and it kept within its memory.

#include "temp_path.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace fs = std::filesystem;

namespace {

fs::path test_binary() {
  fs::path p = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  std::ofstream(dir / name, std::ios::binary) << text;
  return dir / name;
}

// A backend that shows every window's contents and draws nothing.
struct QuietBackend : ca::Backend {
  ca::Capabilities capabilities() const override {
    ca::Capabilities c;
    c.windows = true;
    c.menubar = true;
    return c;
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const ca::Size &, float, bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const ca::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
  ca::BoolEdit menu_item_toggle(const char *, bool current) override {
    return {false, false, current};
  }
  ca::BoolEdit checkbox(const char *, bool current) override { return {false, false, current}; }
  ca::IntEdit slider_int(const char *, const char *, int current, int, int) override {
    return {false, false, current};
  }
  ca::DoubleEdit slider_double(const char *, const char *, double current, double, double,
                               const char *) override {
    return {false, false, current};
  }
  ca::IndexEdit combo(const char *, int current, const std::vector<std::string> &) override {
    return {false, false, current};
  }
  ca::StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    ca::StringEdit e;
    e.value = current;
    return e;
  }
};

// As SH1's check has it: says it draws mounted scenes, so the documents with a scene mount run.
struct StubScene : ca::SceneAdapter {
  bool draws_mounts() const override { return true; }
  void realize(const ca::Scene &, const std::string &, std::vector<std::string> *) override {}
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

struct Example {
  std::string id, file;
};

// What one example did in a shell, over its 60 frames.
struct ExampleRun {
  bool open = false;  // mounted
  std::string status; // its catalog entry's, when it is not
  std::string why;    // why it is not
  bool own = false;   // in a process of its own
  std::uint64_t steps = 0;
  double time = 0.0;
  std::uint64_t memory = 0;
  bool held = false;
  ca::SandboxReplicaStats replica;
  ca::SandboxDecodeStats decodes;
};

// Mounts `batch` in a shell whose sandboxed documents run in their own processes when `own` (a
// real ari-sandbox-test each), or in the shell's, and runs them: until each is open, refused or
// stopped, then 60 frames, each given the time a frame has, so that the processes run.
std::map<std::string, ExampleRun> run_batch(const fs::path &root, const fs::path &shell,
                                            const fs::path &binary,
                                            const std::vector<Example> &batch, bool own) {
  cvc::app app;
  StubScene scene;
  QuietBackend be;
  ca::AppRuntime art(app, "ui.shell", &scene);
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  art.set_backend(be);
  ca::SandboxOptions o;
  o.binary = binary;
  art.runtime().set_sandbox_options(o);
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.settings.processes.own").value(own ? "1" : "0");
  art.load(shell.string());
  for (const Example &e : batch) {
    tree("ui.shell.apps." + e.id + ".budget.time").value("0"); // seconds, as SH1's: not held
    tree("ui.shell.apps." + e.id + ".uri").value(e.file);
  }
  ca::Runtime &rt = art.runtime();
  const auto status = [&](const std::string &as) {
    return tree("ui.shell.apps." + as + ".status").value();
  };
  const auto settled = [&] {
    const std::vector<ca::Runtime::MountState> now = rt.mounts();
    for (const ca::Runtime::MountState &m : now)
      if (!m.mounted && m.refused.empty() && status(m.as) != "stopped")
        return false;
    return now.size() >= batch.size();
  };
  const auto give_up = std::chrono::steady_clock::now() + std::chrono::minutes(3);
  while (!settled() && std::chrono::steady_clock::now() < give_up) {
    rt.render();
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::map<std::string, ExampleRun> out;
  for (int frame = 0; frame < 60; ++frame) {
    rt.render();
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
    for (const ca::Runtime::MountState &m : rt.mounts()) {
      ExampleRun &r = out[m.as];
      r.steps = std::max(r.steps, m.steps);
      r.time = std::max(r.time, m.time);
      r.memory = std::max(r.memory, m.memory);
      r.held = r.held || m.held || m.holds > 0;
    }
  }
  for (const ca::Runtime::MountState &m : rt.mounts()) {
    ExampleRun &r = out[m.as];
    r.open = m.mounted;
    if (!m.mounted) {
      r.status = status(m.as);
      r.why = m.refused.empty() ? tree("ui.shell.apps." + m.as + ".error").value() : m.refused;
      continue;
    }
    r.own = rt.sandbox_process(m.scope) != nullptr;
    if (const ca::SandboxReplica *replica = rt.sandbox_replica(m.scope))
      r.replica = replica->stats();
    if (const std::shared_ptr<ca::SandboxDecodeRoute> route = rt.sandbox_decodes(m.scope))
      r.decodes = route->stats();
  }
  return out;
}

} // namespace

// Each example runs twice, in a shell that keeps sandboxed documents in its own process and in one
// that gives each a process of its own, and does the same in both: it opens in both or neither (a
// document this shell refuses, SH12, is refused either way, for the same reason), and is held to
// its budget in both or neither. In its own process none of its writes was refused by its
// process's replica, none of its decodes failed, and it stayed within its memory.
TEST(SandboxExamples, TheShippedExamplesRunInTheirOwnProcessesAsInTheShells) {
  const fs::path binary = test_binary();
  if (!fs::exists(binary))
    GTEST_SKIP() << "no " << binary.string();
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path docs = root / "examples" / "ariadne" / "documents";
  if (!fs::exists(docs))
    GTEST_SKIP() << "examples not found at " << docs.string();
  std::vector<fs::path> examples;
  for (const fs::path &dir : {docs, docs / "apps", root / "examples" / "ariadne" / "terminal"})
    for (const auto &e : fs::directory_iterator(dir))
      if (e.path().extension() == ".ari")
        examples.push_back(e.path());
  std::sort(examples.begin(), examples.end());
  ASSERT_GE(examples.size(), 20u);
  std::vector<Example> all;
  std::map<std::string, int> ids;
  for (const fs::path &p : examples) {
    std::string id;
    for (const char c : p.stem().string())
      id.push_back(std::isalnum(static_cast<unsigned char>(c)) ? c : '_');
    if (ids[id]++)
      id += "_" + std::to_string(ids[id]);
    all.push_back({id, p.generic_string()});
  }
  const cvc_test::TempPath dir("ariadne_sandbox_examples");
  const fs::path shell = write_doc(dir, "shell.ari",
                                   "meta: { name: Shell, min_libcvc: \"0.0.0\" }\n"
                                   "root:\n  - mounts: apps\n"
                                   "    processes: { bind: settings.processes }\n");
  const ca::Runtime::MountBudget budget = ca::Runtime::default_mount_budget("file:");
  std::size_t ran = 0, refused = 0;
  std::cout << "example                         steps here/own  held  memory    decoded  failed  "
               "refused\n";
  // At most 16 processes at once (SH17-Q19): the examples go in batches, each in a shell of its
  // own.
  constexpr std::size_t kBatch = ca::kSandboxMaxDefault;
  for (std::size_t first = 0; first < all.size(); first += kBatch) {
    const std::vector<Example> batch(
        all.begin() + static_cast<std::ptrdiff_t>(first),
        all.begin() + static_cast<std::ptrdiff_t>(std::min(all.size(), first + kBatch)));
    std::map<std::string, ExampleRun> here = run_batch(root, shell, binary, batch, false);
    std::map<std::string, ExampleRun> own = run_batch(root, shell, binary, batch, true);
    for (const Example &e : batch) {
      const std::string name = fs::path(e.file).filename().string();
      const ExampleRun &h = here[e.id];
      const ExampleRun &o = own[e.id];
      EXPECT_EQ(o.open, h.open) << name << ": " << (h.open ? "open" : "not open")
                                << " in the shell's process, " << (o.open ? "open" : "not open")
                                << " in its own (" << o.status << ": " << o.why << ")";
      if (!h.open && !o.open) {
        ++refused;
        EXPECT_EQ(o.why, h.why) << name << " is refused for the same reason";
        std::cout << "  " << name << ": not open either way, " << h.status << " ("
                  << h.why.substr(0, 90) << ")\n";
        continue;
      }
      if (!o.open)
        continue;
      ran += o.own ? 1 : 0;
      EXPECT_TRUE(o.own) << name << " runs in its own process";
      EXPECT_EQ(o.held, h.held) << name << " is held to its budget in one process and not the "
                                << "other: " << h.steps << " steps here, " << o.steps << " there";
      EXPECT_LT(o.memory, budget.memory) << name;
      // Until SH17d-8b, a world's inputs are refused while it runs (the gate's world keys): those
      // are counted here, not failed.
      std::uint64_t world = 0;
      for (const auto &[why, n] : o.replica.refused_by)
        if (why.starts_with("a key its world owns"))
          world += n;
        else
          ADD_FAILURE() << name << ": refused " << n << " (" << why << ")";
      EXPECT_EQ(o.replica.refused, world) << name << ": its process's replica refused writes";
      EXPECT_EQ(o.decodes.failed, 0u) << name << ": decodes failed";
      char line[256];
      std::snprintf(line, sizeof line, "  %-30s %7llu/%-7llu %-5s %-8llu  %7llu  %6llu  %7llu\n",
                    name.c_str(), static_cast<unsigned long long>(h.steps),
                    static_cast<unsigned long long>(o.steps),
                    h.held ? (o.held ? "both" : "here") : (o.held ? "own" : "-"),
                    static_cast<unsigned long long>(o.memory),
                    static_cast<unsigned long long>(o.decodes.decoded),
                    static_cast<unsigned long long>(o.decodes.failed),
                    static_cast<unsigned long long>(o.replica.refused));
      std::cout << line;
    }
  }
  std::cout << ran << " of " << all.size() << " examples ran in their own processes; " << refused
            << " not open either way\n";
  EXPECT_GT(ran, all.size() / 2) << "most of the shipped examples are sandboxed documents' too";
}
