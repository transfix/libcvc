// ImGuiBackend's table whose columns and cells are from state (columns: {bind}, cells: {bind}) on
// a bare ImGui context (no GL), through ImGui's own mouse input:
//   - the headers are the labels at the columns' key, in ImGui's header row, and the cells the
//     text at <cells>.<i>.<j>;
//   - a click on a sortable header writes its sort key;
//   - widths persisted for these columns seed them; another set of columns (a label changed, the
//     same count; then a column more) is a new ImGui table, drawn at its own widths, not at the
//     widths ImGui kept for the columns before.
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h> // AppRuntime::have_yaml
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // the current table's row flags
#endif

namespace ari = cvc::ariadne;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

std::vector<float> widths(const std::string &s) {
  std::vector<float> out;
  std::string t = s;
  for (char &c : t)
    if (c == ',')
      c = ' ';
  std::istringstream is(t);
  float v = 0;
  while (is >> v)
    out.push_back(v);
  return out;
}

bool close_to(const std::vector<float> &got, const std::vector<float> &want) {
  if (got.size() != want.size())
    return false;
  for (std::size_t i = 0; i < got.size(); ++i)
    if (std::fabs(got[i] - want[i]) > 0.5f)
      return false;
  return true;
}

#ifdef CVC_ENABLE_IMGUI
// The ImGui backend, noting each header it drew (its rect, whether its row is a header row) and
// the cells' texts drawn this frame.
struct RecordingBackend : cvc::gl::ImGuiBackend {
  struct Header {
    ImVec2 min, max;
    bool header_row = false;
  };
  std::map<std::string, Header> headers; // by label
  std::map<std::string, int> texts;
  bool table_header(const std::string &label, int dir, bool sortable) override {
    Header h;
    const ImGuiTable *t = ImGui::GetCurrentTable();
    h.header_row = t && (t->RowFlags & ImGuiTableRowFlags_Headers) != 0;
    const bool clicked = ImGuiBackend::table_header(label, dir, sortable);
    h.min = ImGui::GetItemRectMin();
    h.max = ImGui::GetItemRectMax();
    headers[label] = h;
    return clicked;
  }
  void text_value(const char *label, const std::string &value) override {
    ++texts[value];
    ImGuiBackend::text_value(label, value);
  }
};

const char *kDoc = R"(meta: { name: table, min_libcvc: 4.0.0 }
windows:
  - window: Panel
    pos: [10, 10]
    size: [700, 400]
    children:
      - type: table
        id: t
        rows: runs.count
        borders: { show: inner }
        columns: { bind: runs.columns }
        cells: { bind: runs.cells }
)";

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, "ui"};
  RecordingBackend be;
  Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    const ari::LoadResult r = ari::load_string(app, kDoc);
    for (const std::string &warn : r.warnings)
      chk(false, "loads without warnings: " + warn);
    rt.set_backend(&be);
    rt.set_root(r.root);
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
    ImGui::DestroyContext(ctx);
  }
  void frame(ImVec2 mouse, bool down) {
    be.headers.clear();
    be.texts.clear();
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
    rt.drain();
  }
  void frames(int n) {
    for (int f = 0; f < n; ++f)
      frame(ImVec2(990.0f, 690.0f), false);
  }
  void click(ImVec2 p) {
    frame(p, false);
    frame(p, true);
    frame(p, false);
    frame(p, false);
  }
  ImVec2 centre(const std::string &label) {
    const RecordingBackend::Header &h = be.headers[label];
    return ImVec2(0.5f * (h.min.x + h.max.x), 0.5f * (h.min.y + h.max.y));
  }
  void put(const std::string &key, const std::string &v) {
    cvc::state::instance(app)("ui." + key).value(v);
  }
  std::string val(const std::string &key) { return cvc::state::instance(app)("ui." + key).value(); }
};
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  if (!ari::AppRuntime::have_yaml()) {
    std::printf("skip: libcvc built without yaml-cpp\n");
    return 0;
  }
  Session s;
  s.put("runs.count", "2");
  const char *labels[] = {"open", "name", "size"};
  const char *px[] = {"80", "160", "120"};
  for (int j = 0; j < 3; ++j) {
    s.put("runs.columns." + std::to_string(j) + ".label", labels[j]);
    s.put("runs.columns." + std::to_string(j) + ".width", px[j]);
  }
  s.put("runs.columns.1.sort", "name");
  s.put("runs.columns.2.sort", "size");
  for (int i = 0; i < 2; ++i)
    for (int j = 0; j < 3; ++j)
      s.put("runs.cells." + std::to_string(i) + "." + std::to_string(j),
            std::string(1, "ons"[j]) + std::to_string(i));
  // Widths a session before persisted for these very columns.
  s.put("tree.t.columns", "100,200,150");
  s.put("tree.t.column_labels", "open\nname\nsize");
  s.frames(4);

  chk(s.be.headers.size() == 3,
      "a header a column from state (" + std::to_string(s.be.headers.size()) + ")");
  chk(s.be.headers["name"].header_row && s.be.headers["open"].header_row, "in ImGui's header row");
  for (const char *cell : {"o0", "n0", "s0", "o1", "n1", "s1"})
    chk(s.be.texts[cell] == 1, std::string("cell ") + cell + " drawn once, from state");
  chk(close_to(widths(s.val("tree.t.columns")), {100.0f, 200.0f, 150.0f}),
      "the widths persisted for these columns seed them (" + s.val("tree.t.columns") + ")");

  s.click(s.centre("name"));
  chk(s.val("tree.t.sort") == "name",
      "a click on a header from state sorts by its key (" + s.val("tree.t.sort") + ")");

  // Another label, the same count: ImGui kept 100, 200, 150 for the columns before; the new ones
  // are drawn at their own widths.
  s.put("runs.columns.2.label", "bytes");
  s.frames(3);
  chk(s.be.headers.count("bytes") == 1 && s.be.headers.count("size") == 0,
      "the relabelled header is drawn");
  chk(close_to(widths(s.val("tree.t.columns")), {80.0f, 160.0f, 120.0f}),
      "another set of columns starts at its own widths (" + s.val("tree.t.columns") + ")");
  chk(s.val("tree.t.column_labels") == "open\nname\nbytes", "the widths are kept with its labels");

  // A column more.
  s.put("runs.columns.3.label", "when");
  s.put("runs.columns.3.width", "60");
  s.put("runs.cells.0.3", "w0");
  s.frames(3);
  chk(s.be.headers.size() == 4, "four headers (" + std::to_string(s.be.headers.size()) + ")");
  chk(s.be.texts["w0"] == 1, "the new column's cell");
  chk(close_to(widths(s.val("tree.t.columns")), {80.0f, 160.0f, 120.0f, 60.0f}),
      "four columns at their own widths (" + s.val("tree.t.columns") + ")");

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
