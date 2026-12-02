// The nicotina golden's fixtures (docs/roadmap/ARIADNE_SHELL.md 4.12, SH15), shared by
// shell_remote_golden (GL-free and on FTXUI) and cvcGL's image golden of the opened document's
// scene window:
//
// - the applications a post links to, packed as signed .aria archives (SH13's pack_aria): each a
//   document with a scene, an import and a dataset. Orrery asks for nothing beyond the sandbox;
//   Keys asks for delegate.keys, which the shell puts to the user on its sheet;
// - the archives the shell must refuse or label: a tampered file under a pin, a `..` path, a
//   duplicate entry, more inflated bytes than the manifest says (built byte by byte, as SH13's
//   tests build them), a python: block, a dataset off the format list, an unsigned one and one
//   signed with a key its publisher retired;
// - the site that serves them over https (a TX.WTF-shaped API beside them: a sign-in that hands
//   out a token, and /user/me, which wants it), and a page that is not a document;
// - the feed, a stand-in for nicotina: posts whose links' on_link: calls nicotina's open-link,
//   which asks its shell to open a link with (app-open ...) when it holds request.open and copies
//   it when the answer is `other`;
// - the shell's catalog, which opens the feed as a local application with a network policy and a
//   credential store of its own, as bin/nicotina runs nicotina.
#ifndef CVC_TESTS_SHELL_REMOTE_FIXTURE_H
#define CVC_TESTS_SHELL_REMOTE_FIXTURE_H

#include "aria_test_zip.h"
#include "local_http_server.h"

#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/doc_link.h>
#include <cvc/ariadne/files.h>
#include <cvc/state/state_blob_store.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc_test {
namespace sh15 {

namespace fs = std::filesystem;
using Files = std::vector<std::pair<std::string, std::string>>;

inline std::string sha(const std::string &bytes) {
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
  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;
};

inline fs::path write_file(const fs::path &dir, const std::string &name, const std::string &text) {
  const fs::path p = dir / cvc::ariadne::utf8_path(name); // fs::u8path is deprecated in C++20
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

// An octahedron, the application's dataset: OFF is on the sandbox's list of formats (SH12).
inline const char *kSunOff = "OFF\n6 8 0\n1 0 0\n-1 0 0\n0 1 0\n0 -1 0\n0 0 1\n0 0 -1\n"
                             "3 0 2 4\n3 2 1 4\n3 1 3 4\n3 3 0 4\n3 2 0 5\n3 1 2 5\n3 3 1 5\n"
                             "3 0 3 5\n";

// An application a post links to: main.ari with its scene, lib/panel.ari (its window, imported)
// and data/sun.off (its dataset, which the scene draws). `name` is its meta: name and its window's
// title; `asks` the requires: entries past the two every one has (each a YAML flow item);
// `extra` more top-level YAML. Its scene is optional (gl.scene listed so), so a host that draws no
// scene, ari's terminals, opens it without (4.12: the shell works without GL). It spins in a busy
// loop on its tick while its state's spin is 1, and otherwise does nothing there.
inline Files app_files(const std::string &name, const std::string &asks = "",
                       const std::string &extra = "") {
  const std::string main =
      "meta: { name: " + name + ", description: Planets around a sun, version: 1.0.0, " +
      "min_libcvc: \"0.0.0\" }\n"
      "requires:\n"
      "  - net\n"
      "  - {name: gl.scene, optional: true}\n" +
      asks +
      "import: lib/panel.ari\n"
      "data:\n"
      "  sun: data/sun.off\n"
      "init: (state-set \"inits\" \"1\")\n"
      "on_tick: |\n"
      "  (if (= (state-get \"spin\") \"1\")\n"
      "    (begin (set n 0) (while t (set n (+ n 1)))))\n"
      "scene:\n"
      "  chrome: false\n"
      "  background: { top: [0.12, 0.14, 0.26], bottom: [0.02, 0.02, 0.05] }\n"
      "  cameras:\n"
      "    - { camera: main, position: [4.5, -5.5, 3.5], target: [0.2, -0.1, 0.0], fov: 40 }\n"
      "  nodes:\n"
      "    - { node: sun, source: { data: sun }, material: { color: [1.0, 0.72, 0.18] } }\n"
      "    - { node: earth, type: geometry, source: { sphere: 0.35 },\n"
      "        transform: { position: [1.7, 0.4, -0.3] },\n"
      "        material: { color: [0.20, 0.50, 0.92] } }\n"
      "    - { node: mars, type: geometry, source: { sphere: 0.25 },\n"
      "        transform: { position: [-1.2, -0.8, 0.6] },\n"
      "        material: { color: [0.85, 0.35, 0.18] } }\n"
      "  lights:\n"
      "    - rig: three_point\n" +
      extra + "windows:\n  - include: panel\n";
  const std::string panel = "units:\n  panel:\n    window: " + name +
                            "\n    children:\n      - text: Mercury Venus Earth Mars\n"
                            "      - text: \"Sun\"\n        bind: data.sun.status\n";
  return {{"main.ari", main}, {"lib/panel.ari", panel}, {"data/sun.off", kSunOff}};
}

// What pack_aria made of `files`: the archive, the manifest and its SHA-256 (what a link pins).
struct Pack {
  std::string archive, manifest_text, manifest_sha256;
  Files files;
};

inline Pack pack(const Files &files, const cvc::ariadne::AriaSigningKey *key,
                 const std::string &publisher) {
  TempDir dir("sh15_pack");
  for (const auto &[path, bytes] : files)
    write_file(dir.path, path, bytes);
  cvc::ariadne::AriaPackOptions o;
  o.key = key;
  o.publisher = publisher;
  const cvc::ariadne::AriaPacked p = cvc::ariadne::pack_aria(dir.path.string(), o);
  if (!p.ok)
    throw std::runtime_error("sh15: pack_aria: " + p.error);
  return {p.archive, p.manifest_text, p.manifest_sha256, files};
}

// A pack's manifest and files as zip entries, stored, in the manifest's order, for an archive a
// hostile writer changes.
inline std::vector<Raw> entries_of(const Pack &p) {
  std::vector<Raw> out{stored(cvc::ariadne::kAriaManifest, p.manifest_text)};
  for (const auto &[path, bytes] : p.files)
    out.push_back(stored(path, bytes));
  return out;
}

// Everything the site serves, made once.
struct Archives {
  cvc::ariadne::AriaSigningKey alice, retired; // alice's key now, and one she rotated out
  Pack orrery, keys, python, vtk, unsigned_, retired_;
  std::string tampered, escape, twice, bomb; // hostile archives, byte by byte
  // What alice's account lists: her key, and the one she retired (AppRuntime::set_publisher_keys).
  cvc::ariadne::PublisherKeys publisher_keys() const {
    const std::string now = alice.public_key, old = retired.public_key;
    return [now, old](const std::string &who) {
      return who == "alice" ? std::vector<cvc::ariadne::PublisherKey>{{now, false}, {old, true}}
                            : std::vector<cvc::ariadne::PublisherKey>{};
    };
  }
};

// Makes them: false (and nothing made) where libcvc has no Ed25519 signatures.
inline bool make_archives(Archives &a) {
  using namespace cvc::ariadne;
  if (!aria_signatures_available() || !aria_new_signing_key(a.alice) ||
      !aria_new_signing_key(a.retired))
    return false;
  a.orrery = pack(app_files("Orrery"), &a.alice, "alice");
  a.keys = pack(app_files("Keys", "  - delegate.keys\n"), &a.alice, "alice");
  a.python =
      pack(app_files("Native", "", "python: |\n  print(\"native code\")\n"), &a.alice, "alice");
  // A second dataset, in a format the sandbox does not read (VTK's legacy files).
  Files vtk = app_files("Mesh");
  const std::string sun = "  sun: data/sun.off\n";
  vtk[0].second.replace(vtk[0].second.find(sun), sun.size(), sun + "  shape: data/shape.vtk\n");
  vtk.push_back({"data/shape.vtk", "# vtk DataFile Version 3.0\nshape\nASCII\n"});
  a.vtk = pack(vtk, &a.alice, "alice");
  a.unsigned_ = pack(app_files("Plain"), nullptr, "");
  a.retired_ = pack(app_files("Older"), &a.retired, "alice");
  // A file changed after it was packed: the manifest (so the pin) is the orrery's, the file's
  // bytes are not the ones it lists.
  std::vector<Raw> tampered = entries_of(a.orrery);
  for (Raw &e : tampered)
    if (e.name == "lib/panel.ari") {
      std::string changed = e.data;
      changed[changed.size() / 2] ^= 1;
      e = stored(e.name, changed);
    }
  a.tampered = raw_zip(tampered);
  std::vector<Raw> escape = entries_of(a.orrery);
  escape.push_back(stored("lib/../../escape.ari", "meta: { name: Escape }\n"));
  a.escape = raw_zip(escape);
  std::vector<Raw> twice = entries_of(a.orrery);
  twice.push_back(stored("main.ari", "meta: { name: Evil }\n"));
  a.twice = raw_zip(twice);
  // The directory agrees with the manifest, but the stream inflates to far more.
  std::vector<Raw> bomb = entries_of(a.orrery);
  for (Raw &e : bomb)
    if (e.name == "lib/panel.ari") {
      Raw b = deflated(e.name, std::string(1 << 20, 'A'));
      b.usize = e.data.size();
      e = b;
    }
  a.bomb = raw_zip(bomb);
  return true;
}

// The token the site's sign-in hands out, and the one bearer /user/me takes.
inline const char *kSessionToken = "c2gxNS1yZWFkZXItc2Vzc2lvbi10b2tlbi1mb3ItdGhlLWZlZWQ";

// The site: the archives under /apps/, a page, and the API. Each archive's path is its own name,
// so the shell names its entry after it (orrery.aria opens as `orrery`).
inline LocalHttpServer::Handler site(const Archives &a) {
  std::map<std::string, std::pair<std::string, std::string>> pages = {
      {"/apps/orrery.aria", {cvc::ariadne::kAriaMediaType, a.orrery.archive}},
      {"/apps/keys.aria", {cvc::ariadne::kAriaMediaType, a.keys.archive}},
      // the same archive, sent by a server that knows no better: its extension decides
      {"/apps/octet.aria", {"application/octet-stream", a.orrery.archive}},
      {"/apps/tampered.aria", {cvc::ariadne::kAriaMediaType, a.tampered}},
      {"/apps/escape.aria", {cvc::ariadne::kAriaMediaType, a.escape}},
      {"/apps/twice.aria", {cvc::ariadne::kAriaMediaType, a.twice}},
      {"/apps/bomb.aria", {cvc::ariadne::kAriaMediaType, a.bomb}},
      {"/apps/native.aria", {cvc::ariadne::kAriaMediaType, a.python.archive}},
      {"/apps/mesh.aria", {cvc::ariadne::kAriaMediaType, a.vtk.archive}},
      {"/apps/plain.aria", {cvc::ariadne::kAriaMediaType, a.unsigned_.archive}},
      {"/apps/older.aria", {cvc::ariadne::kAriaMediaType, a.retired_.archive}},
      {"/about.html", {"text/html; charset=utf-8", "<html><body>a page</body></html>"}},
  };
  const std::string token = kSessionToken;
  return [pages = std::move(pages), token](const LocalHttpServer::Request &req) {
    if (req.target == "/user/login" && req.method == "POST")
      return LocalHttpServer::Reply{
          200, {"Content-Type: application/json"}, "{\"token\": \"" + token + "\"}"};
    if (req.target == "/user/me")
      return req.header("Authorization") == "Bearer " + token
                 ? LocalHttpServer::Reply{200,
                                          {"Content-Type: application/json"},
                                          "{\"name\": \"bob\"}"}
                 : LocalHttpServer::Reply{401, {}, "{}"};
    const auto it = pages.find(req.target);
    if (it == pages.end())
      return LocalHttpServer::Reply{404, {}, ""};
    return LocalHttpServer::Reply{200, {"Content-Type: " + it->second.first}, it->second.second};
  };
}

// A post's link: its text in the feed and where it goes.
struct Link {
  std::string text, href;
};

// The feed (a stand-in for nicotina): one post a link, and nicotina's open-link. The links' texts
// are told apart by their first word, so a test finds each where it is drawn.
inline std::string feed_doc(const std::vector<Link> &links) {
  std::string posts;
  for (const Link &l : links)
    posts += "      - text: \"\"\n"
             "        runs: [\"@bob: \", {text: \"" +
             l.text + "\", href: \"" + l.href +
             "\"}]\n"
             "        on_link: (open-link (get-attr event \"href\"))\n";
  return "meta: { name: Feed, description: Posts with links, min_libcvc: \"0.0.0\" }\n"
         "requires:\n"
         "  - net\n"
         "  - net.auth\n"
         "  - {name: request.open, optional: true}\n"
         "  - {name: text.runs, optional: true}\n"
         "init: (state-set \"holds\" (if (has? \"request.open\") \"yes\" \"no\"))\n"
         "functions: |\n"
         "  ;; nicotina's open-link, for a link it does not follow itself: ask the shell to\n"
         "  ;; open it where it can, and copy it when it is not a document, or with no shell.\n"
         "  (defun open-link (href)\n"
         "    (if (has? \"request.open\")\n"
         "      (begin\n"
         "        (set r (app-open href (dict \"from\" \"posted by @bob\")))\n"
         "        (state-set \"last.href\" href)\n"
         "        (state-set \"last.kind\" (get-attr r \"kind\"))\n"
         "        (state-set \"last.error\" (get-attr r \"error\"))\n"
         "        (state-set \"last.opened\" (if (get-attr r \"opened\") \"yes\" \"no\"))\n"
         "        (if (= (get-attr r \"kind\") \"other\") (state-set \"copied\" href)))\n"
         "      (state-set \"copied\" href)))\n"
         "windows:\n"
         "  - window: Feed\n"
         "    size: [520, 560]\n"
         "    children:\n" +
         posts;
}

// The feed's network: the site's origin, and its credential txwtf bound there.
inline std::string feed_policy(const std::string &origin) {
  return "# the feed's own network, as nicotina's fleet.policy\nallow " + origin +
         "\ncredential txwtf " + origin + "\n";
}

// shell.ari's catalog: the feed, opened at start as a local application with its own policy and
// credential store (paths relative to the catalog).
inline const char *kCatalog =
    R"({"demos": [{"slug": "feed", "title": "Feed", "desc": "posts with links", "doc": "feed.ari",
"net_policy": "feed.policy", "credential_store": "store/feed.credentials"}]})";

// The program that signs the feed in at `origin`, keeping the token as its credential txwtf.
inline std::string sign_in(const std::string &origin) {
  return "(begin (set r (http-request \"POST\" \"" + origin +
         "/user/login\" (dict \"form\" (dict \"username\" \"bob\" \"password\" \"pw\")"
         " \"capture_auth\" (dict \"name\" \"txwtf\" \"field\" \"token\"))))"
         " (state-set \"login.captured\" (get-attr r \"captured\"))"
         " (state-set \"login.error\" (get-attr r \"error\")))";
}

// The program that GETs `url` with credential txwtf, keeping the status (-1 when it raised) and
// the error under `key`.
inline std::string get_with_txwtf(const std::string &url, const std::string &key) {
  return "(begin (set r (try (http-get \"" + url +
         "\" (dict \"auth\" \"txwtf\")) (catch (e) (dict \"status\" -1 \"error\" (get-attr e "
         "\"message\")))))"
         " (state-set \"" +
         key + ".status\" (str (get-attr r \"status\"))) (state-set \"" + key +
         ".error\" (get-attr r \"error\")))";
}

// The program that GETs `url` with no credential, kept the same way.
inline std::string get_plain(const std::string &url, const std::string &key) {
  return "(begin (set r (try (http-get \"" + url +
         "\") (catch (e) (dict \"status\" -1 \"error\" (get-attr e \"message\")))))"
         " (state-set \"" +
         key + ".status\" (str (get-attr r \"status\"))) (state-set \"" + key +
         ".error\" (get-attr r \"error\")))";
}

} // namespace sh15
} // namespace cvc_test

#endif // CVC_TESTS_SHELL_REMOTE_FIXTURE_H
