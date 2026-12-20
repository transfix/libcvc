// ImGuiBackend drawing the Processes window (components/dev/processes.ari), a type: table, on a
// bare ImGui context (no GL), in a window with a size of its own:
//  - its headers, a Kill button a row, as many rows as fit the window, and under them the count of
//    the rest, on the window's last line, with no scroll bar;
//  - a click on the pid header sorts the rows by pid; another, descending;
//  - a click on a row selects it by its pid, and a click on a row's Kill kills that row's process.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // ImGuiWindow: its size, position and scroll bar
#endif

namespace ari = cvc::ariadne;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI
// The ImGui backend, noting where the table's headers, its Kill buttons and the text values were
// drawn in the last frame.
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, ImRect> headers; // by label
  std::vector<ImRect> kills;             // in the order drawn: a row each
  std::map<std::string, ImRect> values;  // a bound text's, by its value
  void clear() {
    headers.clear();
    kills.clear();
    values.clear();
  }
  bool table_header(const std::string &label, int dir, bool sortable) override {
    const bool clicked = ImGuiBackend::table_header(label, dir, sortable);
    headers[label] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    return clicked;
  }
  bool button(const char *label) override {
    const bool clicked = ImGuiBackend::button(label);
    if (std::string(label) == "Kill")
      kills.emplace_back(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    return clicked;
  }
  void text_value(const char *label, const std::string &value) override {
    ImGuiBackend::text_value(label, value);
    values[value] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  }
};

ImGuiWindow *find(const char *id) {
  return ImGui::FindWindowByName((std::string("###") + id).c_str());
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  const fs::path file = fs::path(__FILE__).parent_path().parent_path().parent_path() / "cvc" /
                        "ariadne" / "components" / "dev" / "processes.ari";
  if (!fs::exists(file)) {
    std::printf("skip: the component is not at %s\n", file.string().c_str());
    return 0;
  }
  ImGuiContext *ctx = ImGui::CreateContext();
  // libcvcGL may carry its own copy of imgui (a static imgui, as on Windows): hand it this context.
  cvc::gl::ImGuiBackend::setImGuiContext(ctx);
  ImGuiIO &io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1200.0f, 900.0f);
  io.IniFilename = nullptr;
  unsigned char *px = nullptr;
  int w = 0, h = 0;
  io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
  {
    cvc::app app;
    ari::Runtime rt(app, "ui");
    RecordingBackend be;
    rt.set_backend(&be);
    ari::LoadResult r =
        ari::load_string(app, "meta: { name: Procs, min_libcvc: \"0.0.0\" }\n"
                              "import: " +
                                  file.string() + "\nwindows:\n  - include: processes\n");
    if (!r.ok) { // a libcvc without yaml-cpp loads no document
      std::printf("skip: %s\n", r.error.c_str());
      cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
      ImGui::DestroyContext(ctx);
      return 0;
    }
    std::function<void(ari::Widget &)> place = [&](ari::Widget &x) {
      if (x.kind == ari::Kind::Window && x.id == "processes") {
        x.size.w = {ari::Unit::Px, 900.0f};
        x.size.h = {ari::Unit::Px, 320.0f};
        x.has_pos = true;
        x.pos_x = 20.0f;
        x.pos_y = 20.0f;
      }
      for (ari::Widget &c : x.children)
        place(c);
    };
    place(r.root);
    auto &&state = cvc::state::instance(app);
    state("ui.processes.every").value("0"); // a poll every tick
    rt.set_tick_program("(processes-step \"processes\")");
    rt.set_root(std::move(r.root));
    const auto text = [&](const std::string &path) { return state(path).value(); };
    const auto num = [&](const std::string &path) {
      const std::string v = text(path);
      return v.empty() ? 0 : std::stoi(v);
    };
    const auto frames = [&](int n, const std::function<void(int)> &input = {}) {
      for (int f = 0; f < n; ++f) {
        io.DeltaTime = 1.0f / 60.0f;
        if (input)
          input(f);
        be.clear();
        ImGui::NewFrame();
        rt.render();
        ImGui::Render();
        rt.drain();
      }
    };
    const auto until = [&](const std::function<bool()> &pred) {
      for (int f = 0; f < 1000; ++f) {
        frames(1);
        if (pred())
          return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      return false;
    };
    const auto pids = [&] {
      std::vector<int> v;
      for (int i = 0; i < num("ui.processes.count"); ++i)
        v.push_back(num("ui.processes." + std::to_string(i) + ".pid"));
      return v;
    };
    // A click at the middle of `at`: the pointer there, pressed, released.
    const auto click = [&](const ImRect &at) {
      const ImVec2 c = at.GetCenter();
      frames(3, [&](int f) {
        io.AddMousePosEvent(c.x, c.y);
        if (f == 1)
          io.AddMouseButtonEvent(0, true);
        if (f == 2)
          io.AddMouseButtonEvent(0, false);
      });
      frames(30); // half a second: the next click is no double click with this one
    };
    const auto fit = [&] { return num("ui.tree.processes_table.fit"); };
    const auto more = [&]() -> const ImRect * {
      for (const auto &[value, at] : be.values)
        if (value.rfind("and ", 0) == 0 && value.size() > 5 &&
            value.compare(value.size() - 5, 5, " more") == 0)
          return &at;
      return nullptr;
    };

    chk(until([&] { return num("ui.processes.count") >= 1; }), "the tick's step wrote its rows");
    for (int i = 0; i < 20; ++i) // twenty sleeping actions, after the tick: the newest processes
      rt.run_program("(sleep 60)", [](const std::string &) {});
    const bool listed =
        until([&] { return num("ui.processes.count") >= 21 && fit() > 0 && more(); });
    chk(listed, "rows for every process, and some past the rows that fit: count " +
                    text("ui.processes.count") + ", fit " + text("ui.tree.processes_table.fit"));
    frames(5); // the line under the table drawn, the rows that fit measured again
    ImGuiWindow *win = find("processes");
    chk(win != nullptr, "the window was drawn");
    if (!win)
      return 1;
    for (const char *label :
         {"application", "pid", "name", "status", "cpu", "steps", "waits on", "memory"})
      chk(be.headers.count(label) == 1, std::string("its header ") + label);
    const int shown = std::min(fit(), num("ui.processes.count"));
    chk(shown >= 4 && shown < 21, "fewer rows fit than there are: " + std::to_string(shown));
    chk(static_cast<int>(be.kills.size()) == shown,
        "a Kill a row that fits: " + std::to_string(be.kills.size()) + " for " +
            std::to_string(shown));
    const std::string count_line =
        "and " + std::to_string(num("ui.processes.total") - shown) + " more";
    chk(be.values.count(count_line) == 1, "the rest counted under the table: " + count_line);
    const float bottom = win->Pos.y + win->Size.y - ImGui::GetStyle().WindowPadding.y;
    const ImRect *line = more();
    chk(line && std::fabs(line->Max.y - bottom) < 8.0f,
        "on the window's last line: " + std::to_string(line ? int(line->Max.y) : -1) + " for " +
            std::to_string(int(bottom)));
    chk(line && !be.kills.empty() && be.kills.back().Max.y <= line->Min.y + 1.0f,
        "the last row is above it");
    chk(!win->ScrollbarY, "the rows that fit fill the window, with no scroll bar");
    const float app_w = be.headers["pid"].Min.x - be.headers["application"].Min.x;
    chk(app_w > 115.0f, "its columns share the window's width: application " +
                            std::to_string(int(app_w)) + " px of its 110");

    // The pid header: by pid; again, descending.
    click(be.headers["pid"]);
    chk(text("ui.processes.sort") == "pid",
        "a click on pid sorts by it: " + text("ui.processes.sort"));
    chk(until([&] {
          const std::vector<int> v = pids();
          return v.size() >= 21 && std::is_sorted(v.begin(), v.end());
        }),
        "the rows by pid");
    frames(2);
    click(be.headers["pid"]);
    chk(text("ui.processes.sort") == "-pid", "another, descending: " + text("ui.processes.sort"));
    chk(until([&] {
          const std::vector<int> v = pids();
          return v.size() >= 21 && std::is_sorted(v.rbegin(), v.rend()) &&
                 text("ui.processes.0.name").rfind("action (sleep", 0) == 0;
        }),
        "the newest first: a sleeping action");
    frames(2);

    // A click on the second row (left of its Kill) selects it, by its pid.
    if (be.kills.size() >= 2) {
      const std::string second = text("ui.processes.1.pid");
      const ImRect &k = be.kills[1];
      click(ImRect(ImVec2(be.headers["status"].Min.x, k.Min.y),
                   ImVec2(be.headers["status"].Max.x, k.Max.y)));
      chk(text("ui.processes.selected") == second,
          "a click on the second row selects its pid: " + text("ui.processes.selected") + " for " +
              second);
    }

    // The first row's Kill: that process is killed, the next one sleeps on.
    frames(2);
    const int newest = num("ui.processes.0.pid");
    const int next = num("ui.processes.1.pid");
    if (!be.kills.empty())
      click(be.kills[0]);
    cvc::state_exec::async_scheduler &sched = app.exec_scheduler();
    chk(until([&] {
          const std::optional<cvc::state_exec::process_info> info = sched.get_process_info(newest);
          return !info || info->status == cvc::state_exec::process_status::killed;
        }),
        "the first row's Kill killed pid " + std::to_string(newest));
    const std::optional<cvc::state_exec::process_info> other = sched.get_process_info(next);
    chk(other && !cvc::state_exec::is_finished(other->status), "the next row's process sleeps on");
  }
  cvc::gl::ImGuiBackend::setImGuiContext(nullptr); // with a shared imgui this clears ours too
  ImGui::DestroyContext(ctx);
  std::printf("cvcgl_imgui_processes: %s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
