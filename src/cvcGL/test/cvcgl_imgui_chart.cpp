// ImGuiBackend's chart (Kind::Chart) on a bare ImGui context (no GL): the canvas is the last item
// and as tall as `height`, it draws its series, a click on a legend entry hides that series (and
// another shows it again), hovering adds a crosshair, and with `pick:` a click at the plot's right
// edge writes the last x, on a numeric axis and on a time axis (x_time:). A title that is an
// expression is drawn as the text it computes, and a press keeps its chart while it changes. A
// look's c0 to c7 are its series' colours, but for a series with a colour of its own. A labelled
// plot is one item with its label: the pointer on either shows the plot's tooltip.
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/gl/ariadne/ui_theme_imgui.h>
#include <cvc/state/state.h>
#include <map>
#include <string>
#include <utility>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // the tooltip's window; how far down its line a label is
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
// The ImGui backend, keeping where each chart started, its canvas (the last item) and how many
// vertices it drew.
struct RecordingBackend : cvc::gl::ImGuiBackend {
  ImVec2 start, canvas_min, canvas_max;
  int vertices = 0;
  std::map<ImU32, int> colors; // the vertices the chart drew, by colour
  ari::ChartEvent event;
  std::vector<std::string> titles, plot_titles; // the labels handed over, chart's and plot's
  ari::ChartEvent chart(const char *label, const ari::ChartSpec &spec) override {
    titles.emplace_back(label ? label : "");
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const int v0 = dl->VtxBuffer.Size;
    start = ImGui::GetCursorScreenPos();
    event = ImGuiBackend::chart(label, spec);
    canvas_min = ImGui::GetItemRectMin();
    canvas_max = ImGui::GetItemRectMax();
    vertices = dl->VtxBuffer.Size - v0;
    count(dl, v0, colors);
    return event;
  }
  ImVec2 plot_at, plot_min, plot_max; // where the last plot began, and its item: box and label
  float plot_label_y = 0.0f;          // its label, below the top of its line
  std::map<ImU32, int> plot_colors;
  void plot_lines(const char *label, const std::vector<float> &values, double lo, double hi,
                  const std::string &overlay, double height, const char *id) override {
    plot_titles.emplace_back(label ? label : "");
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const int v0 = dl->VtxBuffer.Size;
    plot_at = ImGui::GetCursorScreenPos();
    ImGuiBackend::plot_lines(label, values, lo, hi, overlay, height, id);
    plot_min = ImGui::GetItemRectMin();
    plot_max = ImGui::GetItemRectMax();
    plot_label_y = ImGui::GetCurrentWindow()->DC.PrevLineTextBaseOffset;
    count(dl, v0, plot_colors);
  }
  static void count(const ImDrawList *dl, int v0, std::map<ImU32, int> &by_color) {
    by_color.clear();
    for (int i = v0; i < dl->VtxBuffer.Size; ++i)
      ++by_color[dl->VtxBuffer[i].col];
  }
};

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, "ui"};
  RecordingBackend be;
  explicit Session(ari::Widget root) {
    // CreateContext keeps an earlier context current: this session's must be, for its frames (the
    // time-axis check below opens a second session while the first is alive). On Windows the test
    // and cvcGL.dll each have their own current context, so both are set.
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
  }
  void move(ImVec2 p) {
    ImGui::GetIO().AddMousePosEvent(p.x, p.y);
    frame();
  }
  // A click at p: hover, press, release, a frame each.
  void click(ImVec2 p) {
    move(p);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    frame();
  }
};
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  ari::Widget c = ari::chart("Loss", "learn");
  c.log_y = "1";
  c.pick = "seek";
  c.x_label = "step";
  ari::Widget win = ari::window("Charts", {c});
  win.has_pos = true;
  win.size.w = {ari::Unit::Px, 600.0f};
  win.size.h = {ari::Unit::Px, 400.0f};
  Session s(win);
  cvc::state &st = cvc::state::instance(s.app);
  st("ui.learn.s.0.label").value("train");
  st("ui.learn.s.0.x").value("0,10,20,30,40,50,60,70,80,90,100");
  st("ui.learn.s.0.y").value("2,1.2,0.8,0.5,0.4,0.3,0.25,0.2,0.18,0.17,0.16");
  st("ui.learn.s.1.label").value("held-out");
  st("ui.learn.s.1.x").value("0,50,100");
  st("ui.learn.s.1.y").value("2.1,,0.3");
  st("ui.learn.s.1.lo").value("1.9,,0.25");
  st("ui.learn.s.1.hi").value("2.3,,0.35");
  st("ui.learn.m.0.x").value("90");
  st("ui.learn.m.0.kind").value("best");
  for (int f = 0; f < 3; ++f)
    s.frame();

  const float line = ImGui::GetTextLineHeight();
  const ImGuiStyle &style = ImGui::GetStyle();
  const float canvas_h = s.be.canvas_max.y - s.be.canvas_min.y;
  chk(std::fabs(canvas_h - 160.0f) < 0.5f,
      "the canvas is the last item, `height` tall (" + std::to_string(canvas_h) + ")");
  chk(s.be.canvas_min.y >= s.be.start.y + 2.0f * line,
      "the label and the legend come above the canvas");
  const int drawn = s.be.vertices;
  chk(drawn > 200, "it draws its axes, band, lines and marker (" + std::to_string(drawn) + ")");

  // The legend's entries: a swatch (18 px) and the label, two item spacings apart, on the line
  // under the chart's label. A click on held-out's hides it, so less is drawn; a second shows it.
  const float row = s.be.start.y + line + style.ItemSpacing.y + 0.5f * line;
  const float first_w = 18.0f + style.ItemInnerSpacing.x + ImGui::CalcTextSize("train").x;
  const ImVec2 second(s.be.start.x + first_w + 2.0f * style.ItemSpacing.x + 6.0f, row);
  s.move(ImVec2(5.0f, 590.0f)); // off the chart: no crosshair
  const int shown = s.be.vertices;
  s.click(second);
  s.move(ImVec2(5.0f, 590.0f));
  chk(s.be.vertices < shown, "a click on a legend entry hides its series (" +
                                 std::to_string(shown) + " -> " + std::to_string(s.be.vertices) +
                                 " vertices)");
  s.click(second);
  s.move(ImVec2(5.0f, 590.0f));
  chk(s.be.vertices == shown, "a second click shows it again");

  // Hovering the canvas adds a crosshair and a dot on each shown series.
  const ImVec2 mid(0.5f * (s.be.canvas_min.x + s.be.canvas_max.x),
                   0.5f * (s.be.canvas_min.y + s.be.canvas_max.y));
  s.move(mid);
  chk(s.be.vertices > shown, "hovering draws a crosshair and the nearest points");

  // A click just inside the plot's right edge (14 px in from the canvas') picks the last x.
  chk(st("ui.seek").value().empty(), "nothing picked yet");
  s.click(ImVec2(s.be.canvas_max.x - 15.0f, mid.y));
  chk(st("ui.seek").value() == "100",
      "a click picks the nearest x (" + st("ui.seek").value() + ")");

  // A time axis (x_time: utc): an hour of Unix seconds draws its curve, ticks and hover as times,
  // and a pick still writes the x (seconds).
  {
    ari::Widget tc = ari::chart("Requests", "", {{"rps", "all", ""}});
    tc.x_time = "utc";
    tc.pick = "seek";
    ari::Widget tw = ari::window("Traffic", {tc});
    tw.has_pos = true;
    tw.size.w = {ari::Unit::Px, 600.0f};
    tw.size.h = {ari::Unit::Px, 400.0f};
    Session ts(tw);
    cvc::state &tst = cvc::state::instance(ts.app);
    tst("ui.rps.x").value("1796738400,1796740200,1796742000"); // 2026-12-08 14:00..15:00 UTC
    tst("ui.rps.y").value("1,2,3");
    for (int f = 0; f < 3; ++f)
      ts.frame();
    chk(ts.be.vertices > 100,
        "a time axis draws its ticks and curve (" + std::to_string(ts.be.vertices) + " vertices)");
    const ImVec2 tmid(0.5f * (ts.be.canvas_min.x + ts.be.canvas_max.x),
                      0.5f * (ts.be.canvas_min.y + ts.be.canvas_max.y));
    ts.click(ImVec2(ts.be.canvas_max.x - 15.0f, tmid.y));
    chk(tst("ui.seek").value() == "1796742000",
        "a click on a time axis picks the nearest x in seconds (" + tst("ui.seek").value() + ")");
  }
  // A title that is an expression (docs/ARIADNE.md §4): worked out each frame, a row's own under
  // repeat: ({i} filled in first). ImGui draws the text it computed, and a press keeps its chart
  // while the title changes before the release (the canvas keeps its id, CanvasSpec::id).
  {
    ari::Widget hc =
        ari::chart(R"((state-get "hosts.{i}.name"))", "", {{"hosts.{i}.rx", "rx", ""}}, 60.0);
    hc.pick = "hosts.{i}.seek";
    hc.repeat = "2";
    ari::Widget hp = ari::plot(R"((string.join (list (state-get "hosts.{i}.name") "tx") " "))",
                               "hosts.{i}.tx", 0.0, 5.0, "", 40.0);
    hp.repeat = "2";
    ari::Widget hw = ari::window("Hosts", {hc, hp});
    hw.has_pos = true;
    hw.size.w = {ari::Unit::Px, 600.0f};
    hw.size.h = {ari::Unit::Px, 560.0f};
    Session hs(hw);
    cvc::state &hst = cvc::state::instance(hs.app);
    hst("ui.hosts.0.name").value("web01");
    hst("ui.hosts.0.rx").value("1,2,3");
    hst("ui.hosts.0.tx").value("1,3");
    hst("ui.hosts.1.name").value("web02");
    hst("ui.hosts.1.rx").value("4,5,6");
    hst("ui.hosts.1.tx").value("2,4");
    for (int f = 0; f < 3; ++f) {
      hs.be.titles.clear();
      hs.be.plot_titles.clear();
      hs.frame();
    }
    chk(hs.be.titles == std::vector<std::string>{"web01", "web02"},
        "each row's chart is titled with its host's name");
    chk(hs.be.plot_titles == std::vector<std::string>{"web01 tx", "web02 tx"},
        "each row's plot is titled with its host's name and tx");
    // A press at the second chart's right edge, then a new name before the release.
    const ImVec2 at(hs.be.canvas_max.x - 15.0f, 0.5f * (hs.be.canvas_min.y + hs.be.canvas_max.y));
    hs.move(at);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    hs.frame();
    hst("ui.hosts.1.name").value("web03");
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    hs.frame();
    chk(hs.be.titles.back() == "web03", "the new name is the next frame's title");
    chk(hst("ui.hosts.1.seek").value() == "2",
        "a press keeps its chart while its title changes (" + hst("ui.hosts.1.seek").value() + ")");
  }
  // An x window (x_span:): the plot spans the last 40 of x 0..100, so a click in its middle picks a
  // sample near 80, not 50; held at a view's hi of 50, near 30.
  {
    ari::Widget wc = ari::chart("Window", "", {{"ramp", "ramp", ""}});
    wc.x_span = "40";
    wc.x_view = "view";
    wc.pick = "seek";
    ari::Widget ww = ari::window("Windowed", {wc});
    ww.has_pos = true;
    ww.size.w = {ari::Unit::Px, 600.0f};
    ww.size.h = {ari::Unit::Px, 400.0f};
    Session ws(ww);
    cvc::state &wst = cvc::state::instance(ws.app);
    wst("ui.ramp.x").value("0,10,20,30,40,50,60,70,80,90,100");
    wst("ui.ramp.y").value("0,1,2,3,4,5,6,7,8,9,10");
    for (int f = 0; f < 3; ++f)
      ws.frame();
    const ImVec2 wmid(0.5f * (ws.be.canvas_min.x + ws.be.canvas_max.x),
                      0.5f * (ws.be.canvas_min.y + ws.be.canvas_max.y));
    ws.click(wmid);
    chk(wst("ui.seek").value() == "80",
        "a click mid-window picks the window's middle sample (" + wst("ui.seek").value() + ")");
    wst("ui.view.hi").value("50");
    ws.frame();
    ws.click(wmid);
    chk(wst("ui.seek").value() == "30",
        "held at the view's hi, the window's middle is 30 (" + wst("ui.seek").value() + ")");
  }
  // x_zoom: the wheel over the plot zooms its window, and the window it is in keeps its scroll
  // (the chart stays put); without x_zoom the same wheel scrolls that window. A drag pans the
  // window (its view's hi set); a double-click follows the newest x again.
  for (const bool zoom : {true, false}) {
    ari::Widget zc = ari::chart("Zoom", "", {{"ramp", "ramp", ""}}, 120.0);
    zc.x_span = "40";
    zc.x_view = "view";
    zc.x_zoom = zoom;
    std::vector<ari::Widget> kids{zc};
    for (int i = 0; i < 40; ++i)
      kids.push_back(ari::text("row " + std::to_string(i)));
    ari::Widget zw = ari::window("Zooming", kids);
    zw.has_pos = true;
    zw.size.w = {ari::Unit::Px, 600.0f};
    zw.size.h = {ari::Unit::Px, 300.0f};
    Session zs(zw);
    cvc::state &zst = cvc::state::instance(zs.app);
    zst("ui.ramp.x").value("0,10,20,30,40,50,60,70,80,90,100");
    zst("ui.ramp.y").value("0,1,2,3,4,5,6,7,8,9,10");
    for (int f = 0; f < 3; ++f)
      zs.frame();
    const ImVec2 zmid(0.5f * (zs.be.canvas_min.x + zs.be.canvas_max.x),
                      0.5f * (zs.be.canvas_min.y + zs.be.canvas_max.y));
    const float top = zs.be.canvas_min.y;
    zs.move(zmid);
    ImGui::GetIO().AddMouseWheelEvent(0.0f, -1.0f); // a notch towards the user: out
    zs.frame();
    zs.frame();
    if (zoom) {
      chk(zst("ui.view.span").value() == "50",
          "x_zoom: a notch out widens the window by 1.25 (" + zst("ui.view.span").value() + ")");
      chk(std::fabs(zs.be.canvas_min.y - top) < 0.5f, "... and its window does not scroll");
      zs.move(zmid);
      ImGui::GetIO().AddMouseButtonEvent(0, true);
      zs.frame();
      zs.move(ImVec2(zmid.x + 60.0f, zmid.y));
      zs.frame();
      ImGui::GetIO().AddMouseButtonEvent(0, false);
      zs.frame();
      const std::string hi = zst("ui.view.hi").value();
      chk(!hi.empty() && std::stod(hi) < 100.0,
          "a drag right pans to older x and holds it (" + hi + ")");
      zs.click(zmid);
      zs.click(zmid);
      chk(zst("ui.view.hi").value().empty(), "a double-click follows the newest x again");
    } else {
      chk(zst("ui.view.span").value().empty(), "without x_zoom the wheel zooms nothing");
      chk(zs.be.canvas_min.y < top - 0.5f,
          "... and scrolls the window (" + std::to_string(top - zs.be.canvas_min.y) + " px)");
    }
  }
  // An overview: a drag on its brush moves it (the view's hi set, held); a double-click follows.
  {
    ari::Widget oc = ari::chart("Overview", "", {{"ramp", "ramp", ""}}, 48.0);
    oc.x_span = "40";
    oc.x_view = "view";
    oc.overview = true;
    ari::Widget ow = ari::window("Overviewing", {oc});
    ow.has_pos = true;
    ow.size.w = {ari::Unit::Px, 600.0f};
    ow.size.h = {ari::Unit::Px, 200.0f};
    Session os(ow);
    cvc::state &ost = cvc::state::instance(os.app);
    ost("ui.ramp.x").value("0,10,20,30,40,50,60,70,80,90,100");
    ost("ui.ramp.y").value("0,1,2,3,4,5,6,7,8,9,10");
    for (int f = 0; f < 3; ++f)
      os.frame();
    const float w = os.be.canvas_max.x - os.be.canvas_min.x;
    const ImVec2 in(os.be.canvas_min.x + 0.8f * w,
                    0.5f * (os.be.canvas_min.y + os.be.canvas_max.y));
    os.move(in);
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    os.frame();
    os.move(ImVec2(in.x - 0.2f * w, in.y));
    os.frame();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    os.frame();
    const std::string hi = ost("ui.view.hi").value();
    chk(!hi.empty() && std::stod(hi) < 90.0,
        "a drag on the overview's brush moves it back and holds it (" + hi + ")");
    chk(ost("ui.view.span").value() == "40", "... as wide as it was");
    os.click(in);
    os.click(in);
    chk(ost("ui.view.hi").value().empty(), "a double-click on the overview follows again");
  }
  // A labelled plot's tooltip: its own `tooltip:`, and the value under the pointer where the plot
  // is too low to draw it. Over the graph and over the label, as on one item.
  for (const bool own : {true, false}) {
    ari::Widget p = ari::plot("Load", "load", 0.0, 5.0, "", own ? 40.0 : 16.0);
    if (own)
      p.tooltip = "one minute's average";
    ari::Widget pw = ari::window("Plots", {p});
    pw.has_pos = true;
    pw.size.w = {ari::Unit::Px, 600.0f};
    pw.size.h = {ari::Unit::Px, 400.0f};
    Session ps(pw);
    cvc::state::instance(ps.app)("ui.load").value("1,2,4,3");
    for (int f = 0; f < 3; ++f)
      ps.frame();
    const float mid_y = 0.5f * (ps.be.plot_min.y + ps.be.plot_max.y);
    const auto tip_at = [&](float x) {
      ps.move(ImVec2(x, mid_y));
      ps.frame(); // a tooltip appears the frame after it is asked for
      const ImGuiWindow *t = ImGui::FindWindowByName("##Tooltip_00");
      return t && t->Active;
    };
    const std::string which = own ? "its own tooltip" : "a low plot's value";
    chk(ps.be.plot_max.x - ps.be.plot_min.x > 400.0f, "a plot's item is its box and its label");
    chk(tip_at(ps.be.plot_min.x + 60.0f), which + " shows over the graph");
    chk(tip_at(ps.be.plot_max.x - 3.0f) == own,
        which + (own ? ", and" : ", not") + " over the label");
    chk(!tip_at(ps.be.plot_max.x + 30.0f), "... and none beside it");
  }
  // A theme's look (docs/roadmap/ARIADNE_THEMES.md 5.2): its slots are the series' and a plot's.
  {
    ari::Widget lc = ari::chart("Rates", "", {{"a", "A", "#ff8000"}, {"b", "B", ""}});
    ari::Widget lw = ari::window("Themed", {lc, ari::plot("Signal", "sig", 0.0, 5.0, "", 40.0)});
    lw.has_pos = true;
    lw.size.w = {ari::Unit::Px, 600.0f};
    lw.size.h = {ari::Unit::Px, 400.0f};
    Session ls(lw);
    cvc::state &lst = cvc::state::instance(ls.app);
    lst("ui.a").value("1,2,4,3");
    lst("ui.b").value("4,3,1,2");
    lst("ui.sig").value("1,2,4,3");
    for (int f = 0; f < 3; ++f)
      ls.frame();
    const ImU32 own = IM_COL32(0xff, 0x80, 0, 0xff);
    const auto drew = [&](ImU32 c) { return ls.be.colors.count(c) != 0; };
    const auto plotted = [&](ImU32 c) { return ls.be.plot_colors.count(c) != 0; };
    const ImGuiStyle &ms = ImGui::GetStyle();
    chk(std::fabs(ls.be.plot_label_y - ms.FramePadding.y) < 0.5f,
        "a plot's label is on the line a slider's is on (" + std::to_string(ls.be.plot_label_y) +
            " below its box's top)");
    chk(!plotted(ImGui::GetColorU32(ImGuiCol_Border)), "no frame in ImGui's own style");
    chk(plotted(ImGui::GetColorU32(ImGuiCol_PlotLines)), "... whose own colour its line has");
    chk(ls.be.ui_look() != nullptr, "the document's look reaches the backend");
    if (ls.be.ui_look()) {
      ari::UiLook look = *ls.be.ui_look();
      const auto role = [&](ari::UiRole r) -> ari::UiColor & {
        return look.roles[static_cast<std::size_t>(r)];
      };
      const ImU32 before = cvc::gl::ui_color_u32(role(ari::UiRole::c1));
      chk(drew(own) && drew(before), "a series' own colour, and the look's slot for the next one");
      role(ari::UiRole::c0) = {0x12, 0xd0, 0x6e, 0xff};
      role(ari::UiRole::c1) = {0xc0, 0x4b, 0xff, 0xff};
      look.overridden.set(static_cast<std::size_t>(ari::UiRole::c0)); // as one a theme gives
      look.metrics.control_border = 2.0f;
      ls.be.apply_ui_look(look);
      ls.frame();
      chk(drew(IM_COL32(0xc0, 0x4b, 0xff, 0xff)) && !drew(before),
          "another look's c1 is the second series' colour");
      chk(drew(own) && !drew(IM_COL32(0x12, 0xd0, 0x6e, 0xff)),
          "a series' own colour wins over the look's c0");
      chk(plotted(IM_COL32(0x12, 0xd0, 0x6e, 0xff)), "the look's c0 is a plot's line");
      chk(plotted(ImGui::GetColorU32(ImGuiCol_Border)),
          "a look's control_border frames a plot, as every other control");
      look.imgui["PlotLines"] = {0xab, 0xcd, 0xef, 0x80};
      ls.be.apply_ui_look(look);
      ls.frame();
      chk(plotted(IM_COL32(0xab, 0xcd, 0xef, 0x80)) && !plotted(IM_COL32(0x12, 0xd0, 0x6e, 0xff)),
          "a theme's own entry for ImGui's PlotLines wins over c0");
      const ImU32 lit = IM_COL32(0xff, 0x70, 0x43, 0xff);
      look.imgui["PlotLinesHovered"] = {0xff, 0x70, 0x43, 0xff};
      ls.be.apply_ui_look(look);
      ls.frame();
      chk(!plotted(lit), "no point while the pointer is elsewhere");
      ls.move(ImVec2(ls.be.plot_at.x + 60.0f, ls.be.plot_at.y + 20.0f));
      chk(plotted(lit), "the point under the pointer is in its PlotLinesHovered");
    }
  }
  ImGui::SetCurrentContext(s.ctx); // the sessions' destructors left none current
  cvc::gl::ImGuiBackend::setImGuiContext(s.ctx);

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
