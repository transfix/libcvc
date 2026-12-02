// Documents from links into the shell (docs/roadmap/ARIADNE_SHELL.md 4.12, SH13): a link is
// recognised by its media type, then its extension; a #sha256= pin is checked; what it names is
// fetched into a cache per principal and content hash and opened from there; a pinned set
// verifies and a tampered file is refused; a second open comes from the cache. The last tests run
// the shell's mounts: slot end to end against a localhost server, with no GL.

#include "local_http_server.h"

#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/doc_link.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/principal.h>
#include <cvc/core/app.h>
#include <cvc/net/http_client.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h>
#include <cvc/utility/archive.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;
using cvc_test::LocalHttpServer;

namespace {

std::string sha(const std::string &bytes) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}

struct TempDir {
  fs::path path;
  // A fresh directory of its own: other checkouts on the machine run these tests in the same
  // temporary directory.
  explicit TempDir(const std::string &name)
      : path(fs::temp_directory_path() / (name + "-" + std::to_string(std::random_device{}()) +
                                          "-" + std::to_string(std::random_device{}()))) {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write_files(const fs::path &root, const std::vector<std::pair<std::string, std::string>> &f) {
  for (const auto &[path, bytes] : f) {
    fs::create_directories((root / path).parent_path());
    std::ofstream(root / path, std::ios::binary) << bytes;
  }
}

const std::string kMain = "meta: { name: Hello, min_libcvc: \"0.0.0\" }\n"
                          "import: lib/panel.ari\n"
                          "init: (state-set \"inits\" \"1\")\n"
                          "windows:\n  - include: panel\n";
const std::string kPanel = "units:\n  panel:\n    window: Hello\n    children:\n"
                           "      - text: FromTheFetchedSet\n";

// An archive of a small application: what `ari pack` makes of a directory.
std::string orrery_archive(std::string *manifest_sha = nullptr) {
  TempDir dir("doc_link_orrery");
  write_files(dir.path, {{"main.ari", "meta: { name: Orrery, min_libcvc: \"0.0.0\" }\n"
                                      "import: lib/planets.ari\nwindows:\n  - include: planets\n"},
                         {"lib/planets.ari", "units:\n  planets:\n    window: Orrery\n"
                                             "    children:\n      - text: Mercury\n"}});
  const AriaPacked p = pack_aria(dir.path.string(), {});
  EXPECT_TRUE(p.ok) << p.error;
  if (manifest_sha)
    *manifest_sha = p.manifest_sha256;
  return p.archive;
}

// A server for fetch_doc_link: URL -> (media type, body), and every URL asked for.
struct FakeWeb {
  std::map<std::string, std::pair<std::string, std::string>> pages;
  std::vector<std::string> asked;
  DocFetcher fetcher() {
    return [this](const std::string &url) {
      asked.push_back(url);
      DocFetchResponse r;
      r.ok = true;
      const auto it = pages.find(url);
      if (it == pages.end()) {
        r.status = 404;
        return r;
      }
      r.status = 200;
      r.content_type = it->second.first;
      r.body = it->second.second;
      return r;
    };
  }
};

} // namespace

// ── recognising a link ──────────────────────────────────────────────────────────────────────────

TEST(AriadneDocLink, KnownByItsMediaTypeThenItsExtension) {
  struct Case {
    const char *type, *url;
    LinkKind kind;
  };
  const Case cases[] = {
      // The media type decides first, whatever the path says.
      {"application/vnd.cvc.ari+yaml", "https://a.org/x", LinkKind::ari},
      {"application/vnd.cvc.aria+zip; charset=binary", "https://a.org/x.ari", LinkKind::aria},
      {"Application/VND.cvc.ARI+yaml", "https://a.org/page.html", LinkKind::ari},
      // A generic one: the extension decides.
      {"application/octet-stream", "https://a.org/apps/o.aria", LinkKind::aria},
      {"", "https://a.org/apps/o.ari?v=2#sha256=00", LinkKind::ari},
      {"text/plain; charset=utf-8", "https://a.org/apps/main.ARI", LinkKind::ari},
      {"application/yaml", "https://a.org/main.ari", LinkKind::ari},
      {"image/ARI", "https://a.org/main.ari", LinkKind::ari}, // ARRIRAW's, from Windows' registry
      {"image/ARI", "https://a.org/photo.raw", LinkKind::other},
      {"application/zip", "https://a.org/o.aria", LinkKind::aria},
      // Anything else is not an Ariadne document.
      {"application/zip", "https://a.org/o.ari", LinkKind::other},
      {"application/yaml", "https://a.org/o.aria", LinkKind::other},
      {"text/html", "https://a.org/main.ari", LinkKind::other},
      {"application/octet-stream", "https://a.org/main.zip", LinkKind::other},
      {"", "https://a.org/", LinkKind::other},
      {"", "https://a.org/dir.ari/page", LinkKind::other},
  };
  for (const Case &c : cases)
    EXPECT_EQ(link_kind(c.type, c.url), c.kind) << c.type << " " << c.url;
  EXPECT_STREQ(link_kind_name(LinkKind::aria), "aria");
  EXPECT_STREQ(link_kind_name(LinkKind::other), "other");
}

TEST(AriadneDocLink, APinIsTheFragmentsSha256) {
  const std::string pin(64, 'A');
  DocLink l;
  std::string why;
  ASSERT_TRUE(
      parse_doc_link("https://Apps.Example.org:443/orrery/main.ari?v=1#sha256=" + pin, l, &why))
      << why;
  EXPECT_EQ(l.pin, std::string(64, 'a'));
  EXPECT_EQ(l.url, "https://apps.example.org/orrery/main.ari?v=1") << "no fragment, no port";
  EXPECT_EQ(l.principal, "remote:https://apps.example.org");
  ASSERT_TRUE(parse_doc_link("https://apps.example.org/o.ari#section-2", l, &why)) << why;
  EXPECT_EQ(l.pin, "") << "another fragment is no pin";
  EXPECT_FALSE(parse_doc_link("https://a.org/o.ari#sha256=abc", l, &why));
  EXPECT_NE(why.find("64 hex"), std::string::npos) << why;
  EXPECT_FALSE(parse_doc_link("http://apps.example.org/o.ari", l, &why));
  EXPECT_NE(why.find("localhost"), std::string::npos) << why;
  for (const char *local :
       {"http://localhost:8000/o.ari", "http://127.0.0.1:9/o.ari", "http://[::1]:8080/o.ari"})
    EXPECT_TRUE(parse_doc_link(local, l, &why)) << local << ": " << why;
  EXPECT_FALSE(parse_doc_link("file:///etc/o.ari", l));
  EXPECT_FALSE(parse_doc_link("https://user:pw@a.org/o.ari", l));
}

// ── fetching into the cache ─────────────────────────────────────────────────────────────────────

TEST(AriadneDocLink, APinnedSetVerifiesAndATamperedFileIsRefused) {
  TempDir root("doc_link_pinned");
  DocCache cache(root.path.string());
  FakeWeb web;
  web.pages["https://apps.example.org/hello/main.ari"] = {kAriMediaType, kMain};
  web.pages["https://apps.example.org/hello/lib/panel.ari"] = {"text/plain", kPanel};
  const std::string link = "https://apps.example.org/hello/main.ari#sha256=" + sha(kMain);
  FetchedDoc d = fetch_doc_link(link, web.fetcher(), cache);
  ASSERT_TRUE(d.ok) << d.error;
  EXPECT_EQ(d.kind, LinkKind::ari);
  EXPECT_TRUE(d.pinned);
  EXPECT_FALSE(d.from_cache);
  EXPECT_EQ(d.sha256, sha(kMain));
  EXPECT_EQ(d.principal, "remote:https://apps.example.org");
  EXPECT_EQ(d.root, cache.dir_for(d.principal, d.sha256));
  EXPECT_TRUE(fs::exists(fs::u8path(d.entry)));
  EXPECT_TRUE(fs::exists(fs::u8path(d.root) / "hello" / "lib" / "panel.ari")) << "what it imports";
  EXPECT_EQ(web.asked.size(), 2u);

  // The document changed on the server: the pin refuses it.
  web.pages["https://apps.example.org/hello/main.ari"].second = kMain + "# changed\n";
  d = fetch_doc_link("https://apps.example.org/hello/main.ari#sha256=" + std::string(64, '0'),
                     web.fetcher(), cache);
  EXPECT_FALSE(d.ok);
  EXPECT_NE(d.error.find("does not match the link's pin"), std::string::npos) << d.error;

  // An archive: its pin is its manifest's; a file changed inside it is refused.
  std::string manifest_sha;
  const std::string archive = orrery_archive(&manifest_sha);
  web.pages["https://apps.example.org/orrery.aria"] = {kAriaMediaType, archive};
  d = fetch_doc_link("https://apps.example.org/orrery.aria#sha256=" + manifest_sha, web.fetcher(),
                     cache);
  ASSERT_TRUE(d.ok) << d.error;
  EXPECT_EQ(d.kind, LinkKind::aria);
  EXPECT_EQ(d.sha256, manifest_sha);
  EXPECT_EQ(d.name, "Orrery");
  EXPECT_EQ(d.signature.status, AriaSigned::none);
  EXPECT_TRUE(fs::exists(fs::u8path(d.root) / kAriaManifest));
  EXPECT_EQ(fs::u8path(d.entry).filename(), "main.ari");
  // The same manifest, one file changed (its size kept): zipped again, as an attacker would.
  const AriaContents original = open_aria(archive);
  ASSERT_TRUE(original.ok) << original.error;
  std::vector<std::pair<std::string, std::string>> files{{kAriaManifest, original.manifest_text}};
  for (auto [path, bytes] : original.files) {
    if (path == "lib/planets.ari")
      bytes[bytes.find("Mercury")] = 'm';
    files.emplace_back(path, bytes);
  }
  const std::string tampered = cvc::archive::pack_zip(files);
  // From the same origin under the same pin, the cache's checked set runs: the server's new bytes
  // are not even fetched.
  web.pages["https://apps.example.org/tampered.aria"] = {kAriaMediaType, tampered};
  d = fetch_doc_link("https://apps.example.org/tampered.aria#sha256=" + manifest_sha, web.fetcher(),
                     cache);
  EXPECT_TRUE(d.ok && d.from_cache) << d.error;
  // From another origin (another principal, another cache directory) it is fetched, and refused.
  web.pages["https://elsewhere.example.org/tampered.aria"] = {kAriaMediaType, tampered};
  d = fetch_doc_link("https://elsewhere.example.org/tampered.aria#sha256=" + manifest_sha,
                     web.fetcher(), cache);
  EXPECT_FALSE(d.ok);
  EXPECT_NE(d.error.find("SHA-256"), std::string::npos) << d.error;
  EXPECT_FALSE(cache.has("remote:https://elsewhere.example.org", manifest_sha)) << "nothing kept";
}

TEST(AriadneDocLink, ASecondOpenComesFromTheCache) {
  TempDir root("doc_link_second");
  DocCache cache(root.path.string());
  FakeWeb web;
  std::string manifest_sha;
  web.pages["https://apps.example.org/orrery.aria"] = {"application/octet-stream",
                                                       orrery_archive(&manifest_sha)};
  web.pages["https://apps.example.org/hello/main.ari"] = {"", kMain};
  web.pages["https://apps.example.org/hello/lib/panel.ari"] = {"", kPanel};
  // Pinned: the second open asks for nothing.
  const std::string pinned = "https://apps.example.org/orrery.aria#sha256=" + manifest_sha;
  ASSERT_TRUE(fetch_doc_link(pinned, web.fetcher(), cache).ok);
  const std::size_t asked = web.asked.size();
  FetchedDoc again = fetch_doc_link(pinned, web.fetcher(), cache);
  ASSERT_TRUE(again.ok) << again.error;
  EXPECT_TRUE(again.from_cache);
  EXPECT_EQ(web.asked.size(), asked) << "nothing fetched";
  EXPECT_EQ(again.kind, LinkKind::aria);
  const std::string ari_pin = "https://apps.example.org/hello/main.ari#sha256=" + sha(kMain);
  ASSERT_TRUE(fetch_doc_link(ari_pin, web.fetcher(), cache).ok);
  const std::size_t asked2 = web.asked.size();
  again = fetch_doc_link(ari_pin, web.fetcher(), cache);
  ASSERT_TRUE(again.ok) << again.error;
  EXPECT_TRUE(again.from_cache);
  EXPECT_EQ(again.kind, LinkKind::ari);
  EXPECT_EQ(web.asked.size(), asked2);
  // Unpinned: fetched again when opened, kept once.
  const std::string loose = "https://apps.example.org/hello/main.ari";
  FetchedDoc a = fetch_doc_link(loose, web.fetcher(), cache);
  FetchedDoc b = fetch_doc_link(loose, web.fetcher(), cache);
  ASSERT_TRUE(a.ok && b.ok) << a.error << b.error;
  EXPECT_FALSE(b.from_cache);
  EXPECT_EQ(web.asked.size(), asked2 + 4) << "the document and its import, twice";
  EXPECT_EQ(a.root, b.root) << "the same content, one set";
  // A cached set that was damaged is fetched again, not trusted.
  fs::remove(fs::u8path(again.entry));
  const FetchedDoc repaired = fetch_doc_link(ari_pin, web.fetcher(), cache);
  ASSERT_TRUE(repaired.ok) << repaired.error;
  EXPECT_FALSE(repaired.from_cache);
  EXPECT_TRUE(fs::exists(fs::u8path(repaired.entry)));
  // What the cache holds, per principal and hash.
  const std::vector<DocCache::Entry> held = cache.list();
  ASSERT_EQ(held.size(), 2u);
  for (const DocCache::Entry &e : held) {
    EXPECT_EQ(e.principal, "remote:https://apps.example.org");
    EXPECT_TRUE(e.sha256 == manifest_sha || e.sha256 == sha(kMain)) << e.sha256;
    EXPECT_GT(e.bytes, 0u);
  }
}

TEST(AriadneDocLink, APageIsNotADocumentAndAnArchiveIsKnownByItsExtension) {
  TempDir root("doc_link_kinds");
  DocCache cache(root.path.string());
  FakeWeb web;
  web.pages["https://a.org/page.ari"] = {"text/html", "<html>a landing page</html>"};
  web.pages["https://a.org/o.aria"] = {"application/octet-stream", orrery_archive()};
  web.pages["https://a.org/notzip.aria"] = {"", "this is not a zip archive, only text"};
  FetchedDoc d = fetch_doc_link("https://a.org/page.ari", web.fetcher(), cache);
  EXPECT_FALSE(d.ok);
  EXPECT_EQ(d.kind, LinkKind::other);
  EXPECT_NE(d.error.find("not an Ariadne document (text/html"), std::string::npos) << d.error;
  d = fetch_doc_link("https://a.org/o.aria", web.fetcher(), cache);
  EXPECT_TRUE(d.ok) << d.error;
  EXPECT_EQ(d.kind, LinkKind::aria);
  d = fetch_doc_link("https://a.org/notzip.aria", web.fetcher(), cache);
  EXPECT_FALSE(d.ok);
  EXPECT_NE(d.error.find("not a zip"), std::string::npos) << d.error;
  d = fetch_doc_link("https://a.org/missing.ari", web.fetcher(), cache);
  EXPECT_FALSE(d.ok);
  EXPECT_NE(d.error.find("HTTP 404"), std::string::npos) << d.error;
  EXPECT_TRUE(cache.list().size() == 1u) << "only the archive was kept";
}

TEST(AriadneDocLink, TheCacheKeepsItsCapTheOldestGoingFirst) {
  TempDir root("doc_link_trim");
  DocCache cache(root.path.string(), 250);
  const std::string p = "remote:https://a.org";
  const std::string body(100, 'x');
  std::vector<std::string> keys;
  for (char c : {'1', '2', '3'}) {
    keys.push_back(std::string(64, c));
    std::string why;
    ASSERT_FALSE(cache.store(p, keys.back(), {{"main.ari", body}}, &why).empty()) << why;
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // one after another
  }
  cache.touch(p, keys[0]); // used again: kept longest
  EXPECT_EQ(cache.trim(), 1u);
  EXPECT_TRUE(cache.has(p, keys[0]));
  EXPECT_FALSE(cache.has(p, keys[1])) << "the one used longest ago went";
  EXPECT_TRUE(cache.has(p, keys[2]));
  // Another principal's set with the same hash is another directory.
  EXPECT_NE(cache.dir_for(p, keys[0]), cache.dir_for("remote:https://b.org", keys[0]));
  std::string why;
  EXPECT_TRUE(cache.store(p, keys[0], {{"../escape", "x"}}, &why).empty());
  EXPECT_NE(why.find(".."), std::string::npos) << why;
}

// ── the shell's mounts: slot, end to end over a localhost server ────────────────────────────────

namespace {

// A backend that draws nothing and records the windows the walk begins.
struct WindowsBackend : Backend {
  std::vector<std::string> windows;
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    return c;
  }
  void begin_frame() override { windows.clear(); }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *title, const char *, const Size &, float, bool *) override {
    windows.emplace_back(title);
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void separator() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *, bool) override { return {}; }
  IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  DoubleEdit slider_double(const char *, const char *, double, double, double,
                           const char *) override {
    return {};
  }
  IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    StringEdit e;
    e.value = current;
    return e;
  }
  bool drew(const std::string &title) const {
    return std::find(windows.begin(), windows.end(), title) != windows.end();
  }
};

std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}

void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 10000) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(budget_ms);
  while (steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return pred();
}

const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)";

#define NEEDS_HTTP()                                                                               \
  if (!cvc::net::have_http_backend())                                                              \
  GTEST_SKIP() << "libcvc built without an HTTP backend"

// The site the links point at: path -> (media type, body).
LocalHttpServer::Handler site(std::map<std::string, std::pair<std::string, std::string>> pages) {
  return [pages = std::move(pages)](const LocalHttpServer::Request &req) {
    const auto it = pages.find(req.target);
    if (it == pages.end())
      return LocalHttpServer::Reply{404, {}, ""};
    std::vector<std::string> headers;
    if (!it->second.first.empty())
      headers.push_back("Content-Type: " + it->second.first);
    return LocalHttpServer::Reply{200, headers, it->second.second};
  };
}

// A shell document with one mounts: slot, on a host whose network is on but whose launcher allows
// no origin: a link's own origin is fetched anyway, and only it.
struct Shell {
  TempDir dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  WindowsBackend be;
  explicit Shell(const std::string &name, bool net = true) : dir(name) {
    write_files(dir.path, {{"shell.ari", kShell}});
    if (net) {
      NetHostConfig c;
      c.enabled = true;
      EXPECT_EQ(art.enable_net(c), "");
    }
    art.set_doc_cache((dir.path / "cache").string());
    art.set_backend(be);
    art.load((dir.path / "shell.ari").string());
  }
  Runtime &rt() { return art.runtime(); }
  std::string entry(const std::string &as, const std::string &key) {
    return peek(app, "ui.shell.apps." + as + "." + key);
  }
  bool settled(const std::string &as) {
    const std::string s = entry(as, "status");
    return s == "open" || s == "refused";
  }
};

} // namespace

TEST(AriadneDocLinkShell, ALinkOpensFromItsOriginAndReopensFromTheCache) {
  NEEDS_HTTP();
  std::string manifest_sha;
  LocalHttpServer server(site({
      {"/apps/hello/main.ari", {kAriMediaType, kMain}},
      {"/apps/hello/lib/panel.ari", {"text/plain", kPanel}},
      {"/apps/tampered/main.ari", {kAriMediaType, kMain + "# not what was pinned\n"}},
      {"/apps/orrery.aria", {"application/octet-stream", orrery_archive(&manifest_sha)}},
      {"/apps/page.html", {"text/html", "<html>a page</html>"}},
  }));
  Shell shell("doc_link_shell");
  Runtime &rt = shell.rt();
  const std::string link = server.url("/apps/hello/main.ari") + "#sha256=" + sha(kMain);
  {
    // Its origin keeps the reply back until the frames have been seen without it: frames go on
    // while the request is in flight, and the entry shows it fetching.
    LocalHttpServer::Hold held(server, "/apps/hello/main.ari");
    put(shell.app, "ui.shell.apps.hello.uri", link);
    rt.render();
    rt.drain();
    EXPECT_EQ(shell.entry("hello", "status"), "fetching") << "fetched off the frame";
    EXPECT_TRUE(server.wait_for_request("/apps/hello/main.ari")) << "its fetch reached its origin";
    rt.render();
    rt.drain();
    EXPECT_EQ(shell.entry("hello", "status"), "fetching") << "a frame does not wait on the reply";
  }
  ASSERT_TRUE(pump_until(rt, [&] { return shell.settled("hello"); }));
  ASSERT_EQ(shell.entry("hello", "status"), "open") << shell.entry("hello", "error");
  const std::string principal = "remote:" + server.origin();
  EXPECT_EQ(shell.entry("hello", "principal"), principal);
  EXPECT_EQ(shell.entry("hello", "name"), "Hello");
  EXPECT_EQ(shell.entry("hello", "source.kind"), "ari");
  EXPECT_EQ(shell.entry("hello", "source.url"), server.url("/apps/hello/main.ari"));
  EXPECT_EQ(shell.entry("hello", "source.pinned"), "1");
  EXPECT_EQ(shell.entry("hello", "source.sha256"), sha(kMain));
  EXPECT_EQ(shell.entry("hello", "source.signature"), "unsigned");
  EXPECT_EQ(shell.entry("hello", "source.from_cache"), "0");
  EXPECT_EQ(peek(shell.app, "ui.shell.includes.hello.inits"), "1") << "its init: ran";
  rt.render();
  EXPECT_TRUE(shell.be.drew("Hello")) << "its window, from the import beside it in the cache";
  // It runs from its set in the cache, which its principal records for the sandbox (SH12).
  const ScopePrincipal who = scope_principal(shell.app, "ui.shell.includes.hello");
  EXPECT_EQ(who.principal, principal);
  EXPECT_EQ(fs::u8path(who.files_root),
            fs::u8path(shell.art.doc_cache()->dir_for(principal, sha(kMain))));
  EXPECT_TRUE(fs::exists(fs::u8path(who.files_root) / "apps" / "hello" / "lib" / "panel.ari"));
  const std::size_t served = server.requests().size();
  EXPECT_EQ(served, 2u) << "the document and what it imports";

  // Closed and opened again: from the cache, at once, nothing fetched.
  cvc::state::instance(shell.app)("ui.shell.apps").removeChild("hello");
  ASSERT_TRUE(pump_until(rt, [&] { return rt.mounts().empty(); }));
  put(shell.app, "ui.shell.apps.hello.uri", link);
  rt.render();
  rt.drain();
  EXPECT_EQ(shell.entry("hello", "status"), "open") << shell.entry("hello", "error");
  EXPECT_EQ(shell.entry("hello", "source.from_cache"), "1");
  EXPECT_EQ(server.requests().size(), served);

  // A file that does not match its pin is refused.
  put(shell.app, "ui.shell.apps.tampered.uri",
      server.url("/apps/tampered/main.ari") + "#sha256=" + sha(kMain));
  ASSERT_TRUE(pump_until(rt, [&] { return shell.settled("tampered"); }));
  EXPECT_EQ(shell.entry("tampered", "status"), "refused");
  EXPECT_NE(shell.entry("tampered", "error").find("pin"), std::string::npos)
      << shell.entry("tampered", "error");

  // An archive served as octet-stream is known by its extension.
  put(shell.app, "ui.shell.apps.orrery.uri", server.url("/apps/orrery.aria"));
  ASSERT_TRUE(pump_until(rt, [&] { return shell.settled("orrery"); }));
  ASSERT_EQ(shell.entry("orrery", "status"), "open") << shell.entry("orrery", "error");
  EXPECT_EQ(shell.entry("orrery", "source.kind"), "aria");
  EXPECT_EQ(shell.entry("orrery", "source.pinned"), "0");
  EXPECT_EQ(shell.entry("orrery", "source.sha256"), manifest_sha);
  EXPECT_EQ(shell.entry("orrery", "source.signature"), "unsigned");
  rt.render();
  EXPECT_TRUE(shell.be.drew("Orrery"));

  // A page is not a document: refused, and nothing kept.
  put(shell.app, "ui.shell.apps.page.uri", server.url("/apps/page.html"));
  ASSERT_TRUE(pump_until(rt, [&] { return shell.settled("page"); }));
  EXPECT_EQ(shell.entry("page", "status"), "refused");
  EXPECT_NE(shell.entry("page", "error").find("not an Ariadne document"), std::string::npos)
      << shell.entry("page", "error");
  EXPECT_EQ(shell.art.doc_cache()->list().size(), 2u);
}

TEST(AriadneDocLinkShell, AHostWithoutTheNetworkOpensNoLink) {
  Shell shell("doc_link_no_net", false);
  put(shell.app, "ui.shell.apps.x.uri", "https://apps.example.org/x.ari");
  ASSERT_TRUE(pump_until(shell.rt(), [&] { return shell.settled("x"); }));
  EXPECT_EQ(shell.entry("x", "status"), "refused");
  EXPECT_NE(shell.entry("x", "error").find("network is off"), std::string::npos)
      << shell.entry("x", "error");
  put(shell.app, "ui.shell.apps.y.uri", "http://apps.example.org/x.ari");
  ASSERT_TRUE(pump_until(shell.rt(), [&] { return shell.settled("y"); }));
  EXPECT_NE(shell.entry("y", "error").find("localhost alone"), std::string::npos)
      << shell.entry("y", "error");
}

// Two apps, each with its own runtime and cache: one's fetch and cache are not the other's, in
// either order and at once.
TEST(AriadneDocLinkShell, TwoAppsKeepTheirOwnCaches) {
  NEEDS_HTTP();
  LocalHttpServer server(site({{"/apps/hello/main.ari", {kAriMediaType, kMain}},
                               {"/apps/hello/lib/panel.ari", {"", kPanel}}}));
  const std::string link = server.url("/apps/hello/main.ari") + "#sha256=" + sha(kMain);
  Shell a("doc_link_app_a"), b("doc_link_app_b");
  put(a.app, "ui.shell.apps.hello.uri", link);
  put(b.app, "ui.shell.apps.hello.uri", link);
  std::thread tb([&] { EXPECT_TRUE(pump_until(b.rt(), [&] { return b.settled("hello"); })); });
  EXPECT_TRUE(pump_until(a.rt(), [&] { return a.settled("hello"); }));
  tb.join();
  EXPECT_EQ(a.entry("hello", "status"), "open") << a.entry("hello", "error");
  EXPECT_EQ(b.entry("hello", "status"), "open") << b.entry("hello", "error");
  EXPECT_EQ(a.entry("hello", "source.from_cache"), "0");
  EXPECT_EQ(b.entry("hello", "source.from_cache"), "0") << "b's cache is its own";
  EXPECT_EQ(server.requests().size(), 4u);
  EXPECT_NE(a.art.doc_cache()->root(), b.art.doc_cache()->root());
  EXPECT_EQ(a.art.doc_cache()->list().size(), 1u);
  EXPECT_EQ(b.art.doc_cache()->list().size(), 1u);
}
