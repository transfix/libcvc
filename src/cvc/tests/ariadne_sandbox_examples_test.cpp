/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17d-8: SH1's check of the shipped examples
// (ariadne_runtime_test's AriadneMounts.TheShippedExamplesKeepWithinTheLocalBudget) with SH17 on.
// Every example document is mounted in a shell whose slot runs sandboxed documents in their own
// processes (a real ari-sandbox-test each), as a document from a file, so it runs sandboxed there:
// its programs, its data decoded and its pictures. Each runs 60 frames, and none hits a cap of
// 4.6's: its process's replica refused none of its writes, none of its decodes failed, and it was
// never held to its budget (a document from a file's: a fifth of the local steps, a quarter of the
// memory). A document this shell refuses (SH12: it asks for what a document from a file may not
// have) is listed and counts as not held, as SH1's check lists one the host cannot run.

#include "temp_path.h"

#include <algorithm>
#include <cctype>
#include <chrono>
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
#include <cstdio>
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

} // namespace

TEST(SandboxExamples, TheShippedExamplesRunInTheirOwnProcessesWithinTheirCaps) {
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
  std::size_t ran = 0;
  std::cout << "example                          process  steps/frame  ms/frame  memory    "
               "decoded  failed  refused\n";
  // At most 16 processes at once (SH17-Q19): the examples go in batches, each in a shell of its
  // own.
  constexpr std::size_t kBatch = ca::kSandboxMaxDefault;
  for (std::size_t first = 0; first < all.size(); first += kBatch) {
    const std::vector<Example> batch(all.begin() + static_cast<std::ptrdiff_t>(first),
                                     all.begin() + static_cast<std::ptrdiff_t>(
                                                       std::min(all.size(), first + kBatch)));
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
    tree("ui.shell.settings.processes.own").value("1");
    art.load(shell.string());
    for (const Example &e : batch) {
      tree("ui.shell.apps." + e.id + ".budget.time").value("0"); // seconds, as SH1's: not held
      tree("ui.shell.apps." + e.id + ".uri").value(e.file);
    }
    ca::Runtime &rt = art.runtime();
    struct Most {
      std::uint64_t steps = 0;
      double time = 0.0;
      std::uint64_t memory = 0;
      bool held = false;
    };
    std::map<std::string, Most> most;
    // Each process starts and answers before its application opens (4.1): the frames go on until
    // every example of the batch is open, refused or stopped, and then 60 more, each given the
    // time a frame has, so that the processes run.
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
    for (int frame = 0; frame < 60; ++frame) {
      rt.render();
      art.drain();
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      for (const ca::Runtime::MountState &m : rt.mounts()) {
        Most &x = most[m.as];
        x.steps = std::max(x.steps, m.steps);
        x.time = std::max(x.time, m.time);
        x.memory = std::max(x.memory, m.memory);
        x.held = x.held || m.held || m.holds > 0;
      }
    }
    for (const ca::Runtime::MountState &m : rt.mounts()) {
      const auto e = std::find_if(batch.begin(), batch.end(),
                                  [&](const Example &x) { return x.id == m.as; });
      const std::string name = e == batch.end() ? m.as : fs::path(e->file).filename().string();
      if (!m.mounted) {
        std::cout << "  " << name << ": not open, " << status(m.as) << " ("
                  << (m.refused.empty() ? tree("ui.shell.apps." + m.as + ".error").value()
                                        : m.refused)
                         .substr(0, 90)
                  << ")\n";
        continue;
      }
      const Most &x = most[m.as];
      const bool own = rt.sandbox_process(m.scope) != nullptr;
      const ca::SandboxReplica *replica = rt.sandbox_replica(m.scope);
      const ca::SandboxReplicaStats rs = replica ? replica->stats() : ca::SandboxReplicaStats{};
      const std::shared_ptr<ca::SandboxDecodeRoute> route = rt.sandbox_decodes(m.scope);
      const ca::SandboxDecodeStats ds = route ? route->stats() : ca::SandboxDecodeStats{};
      ran += own ? 1 : 0;
      EXPECT_TRUE(own) << name << " runs in its own process";
      EXPECT_EQ(m.principal.rfind("file:", 0), 0u) << name << ": " << m.principal;
      EXPECT_FALSE(x.held) << name << " was held to its budget: " << x.steps << " steps, "
                           << x.memory << " bytes at most";
      EXPECT_LT(x.memory, budget.memory) << name;
      EXPECT_EQ(rs.refused, 0u) << name << ": its process's replica refused writes";
      for (const auto &[why, n] : rs.refused_by)
        ADD_FAILURE() << name << ": refused " << n << " (" << why << ")";
      EXPECT_EQ(ds.failed, 0u) << name << ": decodes failed";
      char line[256];
      std::snprintf(line, sizeof line, "  %-30s %-7s %12llu  %8.3f  %-8llu  %7llu  %6llu  %7llu\n",
                    name.c_str(), own ? "own" : "-", static_cast<unsigned long long>(x.steps),
                    x.time * 1e3, static_cast<unsigned long long>(x.memory),
                    static_cast<unsigned long long>(ds.decoded),
                    static_cast<unsigned long long>(ds.failed),
                    static_cast<unsigned long long>(rs.refused));
      std::cout << line;
    }
  }
  std::cout << ran << " of " << all.size() << " examples ran in their own processes\n";
  EXPECT_GT(ran, all.size() / 2) << "most of the shipped examples are sandboxed documents' too";
}
