// ImGuiBackend and pictures by URI (docs/ARIADNE.md §5.11) on a bare ImGui context (no GL): an
// image: widget whose src is a file:// URI is published to the backend once it has loaded, as an
// RGBA raster fitted to its box, under the cache's name, and drawn at the box's width; until then
// (and on failure) a placeholder of the same box is. GL texture upload is draw_image's existing
// path (cvcgl_stream_texture covers it), so this backend records draw_image instead of calling GL.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/image/image.h>
#include <cvc/media/player.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // FindWindowByName: the window's draw list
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
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, cvc::image> published;
  std::map<std::string, float> drawn; // name -> width, this frame
  void set_image(const std::string &name, const cvc::image &img) override {
    published[name] = img;
    ImGuiBackend::set_image(name, img);
  }
  // §5.12: what each backdrop was asked to draw; the base draws it (the picture cleared, since
  // drawing it would need a GL texture), so the draw-list split and the group's area are real.
  std::vector<cvc::ariadne::Backdrop> backdrops;
  std::vector<ImVec2> backdrop_size; // each closed backdrop's area, in order
  void begin_backdrop(const cvc::ariadne::Backdrop &bd) override {
    backdrops.push_back(bd);
    cvc::ariadne::Backdrop blank = bd;
    blank.image.clear();
    ImGuiBackend::begin_backdrop(blank);
  }
  void end_backdrop() override {
    ImGuiBackend::end_backdrop();
    const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
    backdrop_size.push_back(ImVec2(mx.x - mn.x, mx.y - mn.y));
  }
  std::vector<std::string> buttons; // labels drawn this frame
  bool button(const char *label) override {
    buttons.push_back(label);
    return ImGuiBackend::button(label);
  }
  bool draw_image(const char *name, float width) override {
    const auto it = published.find(name);
    if (it == published.end())
      return false;
    drawn[name] = width;
    ImGui::Dummy(ImVec2(width, width * it->second.height() / it->second.width()));
    return true;
  }
};
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
#ifndef _WIN32
  setenv("SDL_AUDIO_DRIVER", "dummy", 0); // the player's sound, with no sound card
#endif
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "cvcgl_imgui_media_test";
  std::filesystem::create_directories(dir);
  cvc::image src(64, 32, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  for (int i = 0; i < 64 * 32; ++i) {
    unsigned char *p = src.data() + i * 4;
    p[0] = 200, p[1] = 40, p[2] = 90, p[3] = 255;
  }
  {
    cvc::app app; // its image handlers write the picture
    cvc::write_image(app, src, (dir / "pic.png").string());
  }

  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::gl::ImGuiBackend::setImGuiContext(ctx);
  ImGuiIO &io = ImGui::GetIO();
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.IniFilename = nullptr;
  unsigned char *px = nullptr;
  int fw = 0, fh = 0;
  io.Fonts->GetTexDataAsRGBA32(&px, &fw, &fh);
  {
    cvc::app app;
    ari::Runtime rt(app, "ui");
    rt.set_media_base(dir.string());
    RecordingBackend be;
    rt.set_backend(&be);
    ari::LoadResult lr = ari::load_string(app, "windows:\n"
                                               "  - window: Media\n"
                                               "    children:\n"
                                               "      - image: avatar\n"
                                               "        src: file://pic.png\n"
                                               "        size: [48, 48]\n"
                                               "        fit: cover\n"
                                               "        shape: circle\n"
                                               "        status: s.pic\n"
                                               "      - image: gone\n"
                                               "        src: file://gone.png\n"
                                               "        size: [96, 32]\n"
                                               "        status: s.gone\n");
    chk(lr.ok, "the document loads");
    rt.set_root(std::move(lr.root));
    const auto frame = [&] {
      be.drawn.clear();
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      rt.render();
      ImGui::Render();
    };
    const auto val = [&](const std::string &k) {
      try {
        return cvc::state::instance(app)("ui." + k).value();
      } catch (...) {
        return std::string();
      }
    };
    frame();
    bool placeholder = false;
    for (const auto &kv : be.drawn)
      placeholder = placeholder || kv.first.rfind("media:placeholder:loading:48x48:circle", 0) == 0;
    chk(placeholder || val("s.pic") == "ready", "the first frame draws a loading placeholder");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < end &&
           (val("s.pic") != "ready" || val("s.gone") != "failed")) {
      frame();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    frame();
    chk(val("s.pic") == "ready", "the picture loads (" + val("s.pic") + ")");
    chk(val("s.gone") == "failed", "a missing file fails (" + val("s.gone") + ")");
    std::string pic;
    for (const auto &kv : be.drawn)
      if (kv.first.rfind("media:placeholder:", 0) != 0 && kv.first.rfind("media:", 0) == 0)
        pic = kv.first;
    chk(!pic.empty() && be.drawn[pic] == 48.0f, "it is drawn under the cache's name, 48 px wide");
    const cvc::image &img = be.published[pic];
    chk(img.width() == 32 && img.height() == 32,
        "fitted to the square box, as large as the source allows (" + std::to_string(img.width()) +
            "x" + std::to_string(img.height()) + ")");
    chk(img.format() == cvc::image::pixel_format::RGBA && img.data()[3] == 0 &&
            img.data()[(16 * 32 + 16) * 4 + 3] == 255,
        "RGBA, transparent outside the circle, opaque inside");
    bool failed_ph = false;
    for (const auto &kv : be.drawn)
      failed_ph = failed_ph || kv.first == "media:placeholder:failed:96x32";
    chk(failed_ph, "the missing picture draws the failed placeholder of its box");
  }
  { // §5.11 lazy loading: a feed taller than its window asks the cache only for the pictures near
    // its view (a screen of margin); the others keep their room, and load once scrolled to. Rows of
    // two in a grid (an ImGui table, with its own clip rectangle), then pictures one under another,
    // then rows of two again, as nicotina's posts are: grids below the view and above it.
    constexpr int kRows = 8, kPlain = 16, kPictures = 2 * kRows + kPlain + 2 * kRows;
    cvc::app app;
    cvc::state &state = cvc::state::instance(app);
    std::vector<std::string> status; // each picture's status path, top to bottom
    int file = 0;
    const auto picture = [&](const std::string &at) {
      const std::string f = "f" + std::to_string(file++) + ".png";
      cvc::write_image(app, src, (dir / f).string());
      state("ui." + at).value("file://" + f);
      status.push_back(at + "_st");
    };
    for (int i = 0; i < kRows; ++i) {
      picture("feed.a." + std::to_string(i) + ".l");
      picture("feed.a." + std::to_string(i) + ".r");
    }
    for (int i = 0; i < kPlain; ++i)
      picture("feed.p." + std::to_string(i) + ".pic");
    for (int i = 0; i < kRows; ++i) {
      picture("feed.b." + std::to_string(i) + ".l");
      picture("feed.b." + std::to_string(i) + ".r");
    }
    state("ui.feed.a").value(std::to_string(kRows));
    state("ui.feed.p").value(std::to_string(kPlain));
    state("ui.feed.b").value(std::to_string(kRows));
    const auto rows = [](const char *list) {
      const std::string l(list);
      std::string out = "      - type: group\n"
                        "        repeat: (state-get \"feed." +
                        l +
                        "\")\n"
                        "        children:\n"
                        "          - type: group\n"
                        "            layout: {kind: grid, col_widths: [\"50%\", \"50%\"]}\n"
                        "            children:\n";
      for (const char *side : {"l", "r"})
        out += std::string("              - image: \"\"\n") + "                bind: feed." + l +
               ".{i}." + side + "\n" + "                size: [120, 60]\n" +
               "                status: feed." + l + ".{i}." + side + "_st\n";
      return out;
    };
    ari::Runtime rt(app, "ui");
    rt.set_media_base(dir.string());
    RecordingBackend be;
    rt.set_backend(&be);
    ari::LoadResult lr = ari::load_string(app, "windows:\n"
                                               "  - window: Feed\n"
                                               "    size: [300, 200]\n"
                                               "    children:\n" +
                                                   rows("a") +
                                                   "      - type: group\n"
                                                   "        repeat: (state-get \"feed.p\")\n"
                                                   "        children:\n"
                                                   "          - image: \"\"\n"
                                                   "            bind: feed.p.{i}.pic\n"
                                                   "            size: [120, 60]\n"
                                                   "            status: feed.p.{i}.pic_st\n" +
                                                   rows("b"));
    chk(lr.ok, "the feed document loads");
    rt.set_root(std::move(lr.root));
    const auto frame = [&] {
      be.drawn.clear();
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      rt.render();
      ImGui::Render();
    };
    // As a snapshot does: draw until no picture drawn is still loading.
    const auto settle = [&] {
      const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      do {
        frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      } while (rt.media_stale() && std::chrono::steady_clock::now() < end);
      frame();
    };
    const auto st = [&](int i) {
      try {
        return state("ui." + status[static_cast<std::size_t>(i)]).value();
      } catch (...) {
        return std::string();
      }
    };
    const auto feed = [&] {
      for (ImGuiWindow *w : GImGui->Windows)
        if (std::string(w->Name).rfind("Feed", 0) == 0 &&
            !(w->Flags & ImGuiWindowFlags_ChildWindow))
          return w;
      return static_cast<ImGuiWindow *>(nullptr);
    };
    // The pictures loaded ("ready"), top to bottom, as runs of indices; the others were never asked
    // for ("loading"). Empty when a status is neither.
    const auto loaded = [&] {
      std::vector<std::pair<int, int>> runs;
      for (int i = 0; i < kPictures; ++i) {
        const std::string s = st(i);
        if (s == "ready") {
          if (runs.empty() || runs.back().second != i - 1)
            runs.emplace_back(i, i);
          else
            runs.back().second = i;
        } else if (s != "loading") {
          return std::vector<std::pair<int, int>>();
        }
      }
      return runs;
    };
    const auto said = [](const std::vector<std::pair<int, int>> &runs) {
      std::string out;
      for (const auto &r : runs)
        out +=
            (out.empty() ? "" : ", ") + std::to_string(r.first) + ".." + std::to_string(r.second);
      return out;
    };
    settle();
    ImGuiWindow *win = feed();
    const ari::media::ImageCache *cache = rt.media_cache();
    std::vector<std::pair<int, int>> runs = loaded();
    const int top = runs.size() == 1 && runs[0].first == 0 ? runs[0].second : -1;
    chk(top >= 2 * kRows && top < 2 * kRows + kPlain - 1,
        "the pictures near the top load, grids among them; the rest are never asked for (" +
            said(runs) + " of " + std::to_string(kPictures) + ")");
    const long entries = cache ? static_cast<long>(cache->stats().entries) : 0;
    chk(entries == top + 1, "the cache holds just those (" + std::to_string(entries) + ")");
    chk(!rt.media_stale(), "and the snapshot's wait is over");
    const float scroll_max = win ? win->ScrollMax.y : 0.0f;
    chk(win && scroll_max >= (kRows + kPlain + kRows) * 60.0f - 200.0f,
        "the others keep their room: the window scrolls the whole feed (" +
            std::to_string(scroll_max) + ")");
    long before = cache ? cache->stats().requests : 0;
    frame();
    long asked = cache ? cache->stats().requests - before : 0;
    chk(asked == top + 1 && static_cast<long>(be.drawn.size()) == asked,
        "a frame asks for and draws only those (" + std::to_string(asked) + ")");

    if (win)
      ImGui::SetScrollY(win, win->ScrollMax.y); // to the end of the feed
    settle();
    runs = loaded();
    const long entries2 = cache ? static_cast<long>(cache->stats().entries) : 0;
    // The top's, still in the cache, and the end's, the last grid rows' among them.
    chk(runs.size() == 2 && runs[0] == std::make_pair(0, top) && runs[1].second == kPictures - 1 &&
            runs[1].first > top + 1 && runs[1].first < 2 * kRows + kPlain,
        "the pictures scrolled to load; those passed on the way were never asked for (" +
            said(runs) + ")");
    chk(entries2 == top + 1 + (runs.size() == 2 ? runs[1].second - runs[1].first + 1 : 0),
        "the cache holds the top's and the end's (" + std::to_string(entries2) + ")");
    before = cache ? cache->stats().requests : 0;
    frame();
    asked = cache ? cache->stats().requests - before : 0;
    chk(asked > 0 && asked == entries2 - entries && static_cast<long>(be.drawn.size()) == asked,
        "the top's pictures, the grid rows' among them, far now, aren't asked for (" +
            std::to_string(asked) + " asked)");
    chk(win && std::abs(win->ScrollMax.y - scroll_max) < 0.5f,
        "nothing moved as they loaded: the feed is as tall (" +
            std::to_string(win ? win->ScrollMax.y : 0.0f) + ")");
  }
  { // §5.12 a window's and a group's background, around their content
    cvc::app app;
    ari::Runtime rt(app, "ui");
    rt.set_media_base(dir.string());
    RecordingBackend be;
    rt.set_backend(&be);
    ari::LoadResult lr =
        ari::load_string(app, "windows:\n"
                              "  - window: Profile\n"
                              "    background: {src: file://pic.png, opacity: 0.5}\n"
                              "    children:\n"
                              "      - type: group\n"
                              "        size: [auto, 120]\n"
                              "        background: {src: file://pic.png, fit: contain}\n"
                              "        children: [Grace Hopper]\n");
    chk(lr.ok, "the background document loads");
    rt.set_root(std::move(lr.root));
    const auto frame = [&] {
      be.backdrops.clear();
      be.backdrop_size.clear();
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      rt.render();
      ImGui::Render();
    };
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      frame();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < end &&
             (be.backdrops.size() != 2 || be.backdrops[0].image.empty()));
    frame();
    chk(be.backdrops.size() == 2 && be.backdrop_size.size() == 2, "two backdrops, both closed");
    if (be.backdrops.size() == 2 && be.backdrop_size.size() == 2) {
      chk(be.backdrops[0].window && !be.backdrops[1].window,
          "the window's first, then the group's");
      chk(be.backdrops[0].image.rfind("media:", 0) == 0 &&
              be.backdrops[0].image == be.backdrops[1].image,
          "both name the loaded picture (" + be.backdrops[0].image + ")");
      chk(be.backdrops[0].opacity == 0.5f && be.backdrops[1].fit == cvc::ariadne::ImageFit::Contain,
          "with their opacity and fit");
      chk(be.backdrop_size[0].y >= 120.0f, "the group's area takes its authored 120 px height (" +
                                               std::to_string(be.backdrop_size[0].y) + ")");
      // The split was merged back: the window's draw list is whole again (one channel).
      const ImGuiWindow *win = ImGui::FindWindowByName("Profile###Profile");
      if (!win)
        win = ImGui::FindWindowByName("Profile");
      chk(win && win->DrawList->_Splitter._Count <= 1 && win->DrawList->CmdBuffer.Size > 0,
          "the split draw list merged back into one");
    }
  }
  { // the card component (§6.5) in ImGui: its avatar, at its 40 px, beside the title
    const std::filesystem::path src_ariadne =
        std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "cvc" /
        "ariadne";
    cvc::app app;
    ari::register_cvc_uri_handler(app, {src_ariadne.string()});
    ari::Runtime rt(app, "ui");
    rt.set_media_base(dir.string());
    RecordingBackend be;
    rt.set_backend(&be);
    cvc::state::instance(app)("ui.post.name").value(std::string("Grace Hopper"));
    cvc::state::instance(app)("ui.post.avatar").value(std::string("file://pic.png"));
    ari::LoadResult lr = ari::load_string(app, "import: cvc://components/card.ari\n"
                                               "windows:\n"
                                               "  - window: Feed\n"
                                               "    children:\n"
                                               "      - include: card\n"
                                               "        args: {id: post, avatar: post.avatar,"
                                               " title: post.name}\n");
    chk(lr.ok && !lr.root.children.empty(), "a document with a card loads");
    rt.set_root(std::move(lr.root));
    const auto frame = [&] {
      be.drawn.clear();
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      rt.render();
      ImGui::Render();
    };
    bool avatar = false;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!avatar && std::chrono::steady_clock::now() < end) {
      frame();
      for (const auto &kv : be.drawn)
        avatar = avatar || (kv.first.rfind("media:placeholder:", 0) != 0 &&
                            kv.first.rfind("media:", 0) == 0 && kv.second == 40.0f);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    chk(avatar, "the card's avatar is drawn at 40 px");
  }
  cvc::app player_app;
  if (cvc::media::register_ariadne_player(player_app)) { // §5.13 a video: playing, its frames drawn
    const std::filesystem::path clip =
        std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "ari" /
        "tests" / "media" / "clip.webm";
    cvc::app &app = player_app;
    ari::Runtime rt(app, "ui");
    RecordingBackend be;
    rt.set_backend(&be);
    ari::LoadResult lr = ari::load_string(app, "windows:\n"
                                               "  - window: Player\n"
                                               "    children:\n"
                                               "      - video: clip\n"
                                               "        src: file://" +
                                                   clip.string() +
                                                   "\n"
                                                   "        size: [192, 108]\n"
                                                   "        bind: p.clip\n"
                                                   "        autoplay: true\n");
    chk(lr.ok, "a document with a video loads");
    rt.set_root(std::move(lr.root));
    const auto frame = [&] {
      be.drawn.clear();
      be.buttons.clear();
      io.DeltaTime = 1.0f / 60.0f;
      ImGui::NewFrame();
      rt.render();
      ImGui::Render();
    };
    const auto val = [&](const std::string &k) {
      try {
        return cvc::state::instance(app)("ui." + k).value();
      } catch (...) {
        return std::string();
      }
    };
    long frames = 0;
    std::string last;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < end && frames < 5 && val("p.clip.state") != "ended") {
      frame();
      for (const auto &kv : be.drawn)
        if (kv.first.rfind("media:player:", 0) == 0 && be.published[kv.first].width() > 0) {
          const cvc::image &img = be.published[kv.first];
          const std::string sig(reinterpret_cast<const char *>(img.data()), img.size_bytes());
          if (sig != last) {
            ++frames;
            last = sig;
          }
        }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    const std::string st = val("p.clip.state");
    chk(st == "playing", "it autoplays (" + st + ")");
    chk(frames >= 5, "and new frames reach ImGui as it plays (" + std::to_string(frames) + ")");
    chk(st != "playing" ||
            std::find(be.buttons.begin(), be.buttons.end(), "Pause") != be.buttons.end(),
        "with a Pause button");
  } else {
    std::printf("skip: no FFmpeg player in this cvcMedia\n");
  }
  cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
  ImGui::DestroyContext(ctx);
  std::filesystem::remove_all(dir);
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
