/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

// Ariadne — documents from links. See inc/cvc/ariadne/doc_link.h.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cvc/ariadne/doc_link.h>
#include <cvc/net/credentials.h>
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <thread>

namespace cvc {
namespace ariadne {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim_space(const std::string &s) {
  const std::size_t a = s.find_first_not_of(" \t");
  if (a == std::string::npos)
    return {};
  return s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

bool is_hex64(const std::string &s) {
  return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string sha256_of(const std::string &bytes) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}

bool ends_with(const std::string &s, const std::string &tail) {
  return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

std::string path_string(const fs::path &p) {
  const auto u8 = p.generic_u8string(); // std::u8string in C++20
  return std::string(u8.begin(), u8.end());
}

fs::path from_utf8(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

bool read_bytes(const fs::path &p, std::string &out) {
  std::ifstream in(p, std::ios::binary);
  if (!in)
    return false;
  out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return true;
}

// A name for a principal's directory: readable, and made unique by its hash ("remote:https://x"
// and "remote:https_x" would read the same otherwise).
std::string principal_dir_name(const std::string &principal) {
  std::string out;
  for (const char c : principal)
    out += std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' ? c : '_';
  if (out.size() > 80)
    out.resize(80);
  return out + "-" + sha256_of(principal).substr(0, 12);
}

// A name no other writer picks: the clock and fresh random bits (no counter: libcvc keeps no
// process-wide state).
std::string unique_suffix() {
  std::random_device rd;
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  return std::to_string(now) + "-" + std::to_string(rd()) + std::to_string(rd());
}

// Whether `dir` holds exactly `files`.
bool same_files(const fs::path &dir,
                const std::vector<std::pair<std::string, std::string>> &files) {
  std::set<std::string> want;
  for (const auto &[path, bytes] : files) {
    want.insert(path);
    std::string have;
    if (!read_bytes(dir / from_utf8(path), have) || have != bytes)
      return false;
  }
  std::error_code ec;
  std::size_t n = 0;
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::end(it);
       it.increment(ec))
    if (!it->is_directory() &&
        (!want.count(path_string(it->path().lexically_relative(dir))) || ++n > want.size()))
      return false;
  return !ec && n == want.size();
}

// Rename a directory, again for a moment while Windows refuses it: a file just written in it is
// often still open in a scanner (an antivirus, the indexer), and the move fails until it lets go.
// Not when the target is there: that one another writer put first.
void rename_dir(const fs::path &from, const fs::path &to, std::error_code &ec) {
  for (int attempt = 0;; ++attempt) {
    ec.clear();
    fs::rename(from, to, ec);
    std::error_code exists;
    if (!ec || attempt >= 20 || fs::exists(to, exists))
      return;
    std::this_thread::sleep_for(std::chrono::milliseconds(10 + 10 * attempt));
  }
}

std::int64_t ms_since_epoch(fs::file_time_type t) {
  using namespace std::chrono; // clock_cast is not in every standard library yet (libc++)
  const auto sys = system_clock::now() +
                   duration_cast<system_clock::duration>(t - fs::file_time_type::clock::now());
  return duration_cast<milliseconds>(sys.time_since_epoch()).count();
}

} // namespace

// ── recognising and splitting links ─────────────────────────────────────────────────────────────

const char *link_kind_name(LinkKind k) {
  switch (k) {
  case LinkKind::ari:
    return "ari";
  case LinkKind::aria:
    return "aria";
  case LinkKind::other:
    return "other";
  }
  return "other";
}

LinkKind link_kind(const std::string &media_type, const std::string &url) {
  const std::string type = lower(trim_space(media_type.substr(0, media_type.find(';'))));
  if (type == kAriMediaType)
    return LinkKind::ari;
  if (type == kAriaMediaType)
    return LinkKind::aria;
  std::string path = url.substr(0, url.find_first_of("?#"));
  if (const std::size_t scheme = path.find("://"); scheme != std::string::npos) {
    const std::size_t slash = path.find('/', scheme + 3);
    path = slash == std::string::npos ? std::string() : path.substr(slash);
  }
  path = lower(
      path.substr(path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/') + 1));
  const bool generic = type.empty() || type == "application/octet-stream" ||
                       type == "binary/octet-stream" || type == "text/plain";
  // A YAML type, or the camera-raw type .ari also names (ARRIRAW: Windows' registry, and so
  // Python's http.server there, sends image/ARI for every .ari).
  const bool yaml = type == "application/yaml" || type == "application/x-yaml" ||
                    type == "text/yaml" || type == "text/x-yaml" || type == "image/ari" ||
                    type == "image/x-ari" || type == "image/x-arriraw";
  const bool zip = type == "application/zip" || type == "application/x-zip" ||
                   type == "application/x-zip-compressed";
  if (ends_with(path, ".ari") && (generic || yaml))
    return LinkKind::ari;
  if (ends_with(path, ".aria") && (generic || zip))
    return LinkKind::aria;
  return LinkKind::other;
}

bool parse_doc_link(const std::string &text, DocLink &out, std::string *why) {
  const auto bad = [&](const std::string &what) {
    if (why)
      *why = what;
    return false;
  };
  DocLink l;
  std::string err;
  if (!parse_doc_url(text, l.parsed, &err))
    return bad(err);
  if (l.parsed.scheme == "http") {
    const std::string &a = l.parsed.authority;
    const std::string host =
        a.front() == '[' ? a.substr(0, a.find(']') + 1) : a.substr(0, a.find(':'));
    if (host != "localhost" && host != "127.0.0.1" && host != "[::1]")
      return bad("'" + text +
                 "': http:// is for localhost alone; a document from the network comes over "
                 "https://");
  }
  if (const std::size_t hash = text.find('#'); hash != std::string::npos) {
    const std::string fragment = text.substr(hash + 1);
    if (fragment.rfind("sha256=", 0) == 0) {
      l.pin = lower(fragment.substr(7));
      if (!is_hex64(l.pin))
        return bad("'" + text + "': its pin is not a SHA-256 (64 hex digits after #sha256=)");
    }
  }
  l.url = l.parsed.str();
  l.principal = cvc::net::CredentialStore::canonical_principal("remote:" + l.parsed.origin());
  if (l.principal.empty())
    return bad("'" + text + "' has an origin no principal can be named for");
  out = std::move(l);
  return true;
}

// ── the cache ────────────────────────────────────────────────────────────────────────────────────

DocCache::DocCache(std::string root, std::uint64_t max_bytes)
    : root_(root.empty() ? default_root() : std::move(root)), max_bytes_(max_bytes) {}

std::string DocCache::default_root() {
  if (const char *env = std::getenv("CVC_ARIADNE_DOC_CACHE"); env && *env)
    return env;
#if defined(_WIN32)
  if (const char *local = std::getenv("LOCALAPPDATA"); local && *local)
    return path_string(fs::path(local) / "cvc" / "cache" / "ariadne-docs");
#else
  if (const char *xdg = std::getenv("XDG_CACHE_HOME"); xdg && *xdg)
    return path_string(fs::path(xdg) / "cvc" / "ariadne-docs");
  if (const char *home = std::getenv("HOME"); home && *home)
    return path_string(fs::path(home) / ".cache" / "cvc" / "ariadne-docs");
#endif
  std::error_code ec;
  return path_string(fs::temp_directory_path(ec) / "cvc-ariadne-docs");
}

std::string DocCache::dir_for(const std::string &principal, const std::string &sha256) const {
  return path_string(from_utf8(root_) / principal_dir_name(principal) / lower(sha256));
}

bool DocCache::has(const std::string &principal, const std::string &sha256) const {
  std::error_code ec;
  return is_hex64(lower(sha256)) && fs::is_directory(from_utf8(dir_for(principal, sha256)), ec);
}

std::string DocCache::store(const std::string &principal, const std::string &sha256,
                            const std::vector<std::pair<std::string, std::string>> &files,
                            std::string *why) {
  const auto bad = [&](const std::string &what) {
    if (why)
      *why = what;
    return std::string();
  };
  if (!is_hex64(lower(sha256)))
    return bad("'" + sha256 + "' is not a SHA-256");
  for (const auto &[path, bytes] : files)
    if (std::string err; !aria_path_ok(path, &err))
      return bad(path + ": " + err);
  std::lock_guard<std::mutex> lock(m_);
  std::error_code ec;
  const fs::path final_dir = from_utf8(dir_for(principal, sha256));
  const fs::path parent = final_dir.parent_path();
  fs::create_directories(parent, ec);
  if (ec)
    return bad("cannot make the cache directory " + path_string(parent) + ": " + ec.message());
  if (const fs::path name = parent / "principal"; !fs::exists(name, ec)) {
    std::ofstream o(name, std::ios::binary);
    o << principal << '\n';
  }
  const std::string key = lower(sha256);
  if (fs::is_directory(final_dir, ec) && same_files(final_dir, files)) {
    touch(principal, key);
    return path_string(final_dir);
  }
  const fs::path tmp = parent / (".tmp-" + key.substr(0, 16) + "-" + unique_suffix());
  for (const auto &[path, bytes] : files) {
    const fs::path p = tmp / from_utf8(path);
    fs::create_directories(p.parent_path(), ec);
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    o.close();
    if (!o) {
      fs::remove_all(tmp, ec);
      return bad("cannot write " + path_string(p));
    }
  }
  fs::create_directories(tmp, ec);       // an empty set is still a set
  if (fs::is_directory(final_dir, ec)) { // other files under the same key: replace them
    const fs::path old = parent / (".old-" + key.substr(0, 16) + "-" + unique_suffix());
    rename_dir(final_dir, old, ec);
    if (!ec)
      fs::remove_all(old, ec);
  }
  ec.clear();
  rename_dir(tmp, final_dir, ec);
  if (ec) { // another process put it there first: keep theirs if it holds the same files
    std::error_code ignore;
    fs::remove_all(tmp, ignore);
    if (!fs::is_directory(final_dir, ignore) || !same_files(final_dir, files))
      return bad("cannot put " + path_string(final_dir) + " in place: " + ec.message());
  }
  touch(principal, key);
  return path_string(final_dir);
}

void DocCache::touch(const std::string &principal, const std::string &sha256) {
  const fs::path dir = from_utf8(dir_for(principal, sha256));
  std::ofstream o(dir.parent_path() / (lower(sha256) + ".used"),
                  std::ios::binary | std::ios::trunc);
  o << "used\n"; // its time is what counts
}

std::vector<DocCache::Entry> DocCache::list() const {
  std::vector<Entry> out;
  std::error_code ec;
  const fs::path root = from_utf8(root_);
  for (auto p = fs::directory_iterator(root, ec); !ec && p != fs::end(p); p.increment(ec)) {
    if (!p->is_directory())
      continue;
    std::string principal;
    if (!read_bytes(p->path() / "principal", principal))
      continue;
    principal = trim_space(principal.substr(0, principal.find('\n')));
    std::error_code ec2;
    for (auto s = fs::directory_iterator(p->path(), ec2); !ec2 && s != fs::end(s);
         s.increment(ec2)) {
      const std::string name = path_string(s->path().filename());
      if (!s->is_directory() || !is_hex64(name))
        continue;
      Entry e;
      e.principal = principal;
      e.sha256 = name;
      e.dir = path_string(s->path());
      std::error_code ec3;
      for (auto f = fs::recursive_directory_iterator(s->path(), ec3); !ec3 && f != fs::end(f);
           f.increment(ec3))
        if (f->is_regular_file())
          e.bytes += f->file_size(ec3);
      const fs::path used = p->path() / (name + ".used");
      e.used = ms_since_epoch(fs::exists(used, ec3) ? fs::last_write_time(used, ec3)
                                                    : fs::last_write_time(s->path(), ec3));
      out.push_back(std::move(e));
    }
  }
  std::sort(out.begin(), out.end(), [](const Entry &a, const Entry &b) {
    return a.used != b.used ? a.used > b.used : a.dir < b.dir;
  });
  return out;
}

std::size_t DocCache::trim(const std::string &keep) {
  std::vector<Entry> all = list();
  std::uint64_t total = 0;
  for (const Entry &e : all)
    total += e.bytes;
  std::size_t removed = 0;
  std::lock_guard<std::mutex> lock(m_);
  for (auto e = all.rbegin(); e != all.rend() && total > max_bytes_; ++e) {
    if (e->dir == keep)
      continue;
    std::error_code ec;
    fs::remove_all(from_utf8(e->dir), ec);
    if (ec)
      continue;
    fs::remove(from_utf8(e->dir).parent_path() / (e->sha256 + ".used"), ec);
    total -= e->bytes;
    ++removed;
  }
  return removed;
}

// ── fetching ─────────────────────────────────────────────────────────────────────────────────────

FetchedDoc fetch_doc_link(const std::string &link, const DocFetcher &fetch, DocCache &cache,
                          const DocLinkOptions &o) {
  FetchedDoc d;
  DocLink l;
  if (!parse_doc_link(link, l, &d.error))
    return d;
  d.url = l.url;
  d.principal = l.principal;
  d.pinned = !l.pin.empty();
  std::string doc_path;
  resolve_doc_ref("/", l.parsed.path, doc_path);
  AriaOpenOptions ao;
  ao.pin = l.pin;
  ao.limits = o.limits;
  ao.publisher_keys = o.publisher_keys;
  const auto take_aria = [&](const AriaContents &c, const std::string &dir) {
    d.kind = LinkKind::aria;
    d.sha256 = c.manifest_sha256;
    d.signature = c.signature;
    d.publisher = c.manifest.publisher;
    d.name = c.manifest.name;
    d.root = dir;
    d.entry = path_string(from_utf8(dir) / from_utf8(c.manifest.entry));
  };
  // A pinned link already fetched: taken from the cache, its pin checked again (an .aria's
  // manifest, and each file's size; an .ari's own bytes). A set that fails is fetched again.
  if (d.pinned && cache.has(l.principal, l.pin)) {
    const std::string dir = cache.dir_for(l.principal, l.pin);
    std::error_code ec;
    if (fs::exists(from_utf8(dir) / kAriaManifest, ec)) {
      if (const AriaContents c = check_aria_dir(dir, ao, false); c.ok) {
        take_aria(c, dir);
        d.from_cache = true;
      }
    } else if (doc_path.size() > 1 && doc_path.back() != '/') {
      std::string bytes;
      const fs::path entry = from_utf8(dir) / from_utf8(doc_path.substr(1));
      if (read_bytes(entry, bytes) && sha256_of(bytes) == l.pin) {
        d.kind = LinkKind::ari;
        d.sha256 = l.pin;
        d.root = dir;
        d.entry = path_string(entry);
        d.from_cache = true;
      }
    }
    if (d.from_cache) {
      cache.touch(l.principal, l.pin);
      d.ok = true;
      return d;
    }
  }
  if (!fetch) {
    d.error = "no way to fetch " + l.url;
    return d;
  }
  const DocFetchResponse r = fetch(l.url);
  if (!r.ok) {
    d.error = "could not fetch " + l.url + ": " + (r.error.empty() ? "no reply" : r.error);
    return d;
  }
  if (r.status < 200 || r.status > 299) {
    d.error = "could not fetch " + l.url + ": HTTP " + std::to_string(r.status);
    return d;
  }
  d.media_type = r.content_type;
  d.kind = link_kind(r.content_type, l.url);
  if (d.kind == LinkKind::other) {
    d.error = l.url + " is not an Ariadne document (" +
              (r.content_type.empty() ? std::string("no media type") : r.content_type) +
              ", and its path is not an .ari or .aria)";
    return d;
  }
  std::vector<std::pair<std::string, std::string>> files;
  if (d.kind == LinkKind::aria) {
    AriaContents c = open_aria(r.body, ao);
    d.signature = c.signature;
    if (!c.ok) {
      d.error = l.url + ": " + c.error;
      return d;
    }
    files = std::move(c.files);
    files.emplace_back(kAriaManifest, c.manifest_text);
    if (!c.signature_text.empty())
      files.emplace_back(kAriaSignature, c.signature_text);
    d.sha256 = c.manifest_sha256;
    std::string why;
    const std::string dir = cache.store(l.principal, d.sha256, files, &why);
    if (dir.empty()) {
      d.error = why;
      return d;
    }
    take_aria(c, dir);
  } else {
    d.sha256 = sha256_of(r.body);
    if (d.pinned && d.sha256 != l.pin) {
      d.error = l.url + " does not match the link's pin (its SHA-256 is " + d.sha256 +
                ", the link pins " + l.pin + ")";
      return d;
    }
    // The set as doc_fetch.h fetches it, from this origin only; the first reply is this one.
    bool first = true;
    const DocFetcher once = [&](const std::string &url) {
      if (first && url == l.parsed.str()) {
        first = false;
        return r;
      }
      return fetch(url);
    };
    DocSetOptions so;
    so.page_origin = l.parsed.origin();
    so.max_files = o.limits.max_files;
    so.max_bytes = static_cast<std::size_t>(o.limits.max_bytes);
    DocSet set = fetch_document_set(l.url, once, so);
    if (!set.ok) {
      d.error = set.error;
      return d;
    }
    d.warnings = std::move(set.warnings);
    for (DocSetFile &f : set.files) {
      const std::string path = f.path.size() > 1 ? f.path.substr(1) : std::string();
      if (std::string err; !aria_path_ok(path, &err)) {
        if (f.path == set.doc_path) {
          d.error = l.url + ": its path cannot be kept in the cache (" + err + ")";
          return d;
        }
        d.warnings.push_back(f.url + " was not kept: " + err);
        continue;
      }
      files.emplace_back(path, std::move(f.content));
    }
    std::string why;
    d.root = cache.store(l.principal, d.sha256, files, &why);
    if (d.root.empty()) {
      d.error = why;
      return d;
    }
    d.entry = path_string(from_utf8(d.root) / from_utf8(set.doc_path.substr(1)));
  }
  cache.trim(d.root);
  d.ok = true;
  return d;
}

DocFetcher http_doc_fetcher(std::shared_ptr<cvc::net::HttpClient> client, const std::string &origin,
                            std::size_t max_bytes, std::function<bool()> cancelled) {
  auto policy = std::make_shared<cvc::net::NetPolicy>();
  if (const auto o = cvc::net::parse_origin_spec(origin))
    policy->allow(*o);
  return [client = std::move(client), policy, max_bytes,
          cancelled = std::move(cancelled)](const std::string &url) {
    DocFetchResponse out;
    if (!client) {
      out.error = "this host has no HTTP client";
      return out;
    }
    cvc::net::HttpRequest req;
    req.url = url;
    req.max_bytes = max_bytes;
    req.cancelled = cancelled;
    req.headers.push_back(std::string("Accept: ") + kAriaMediaType + ", " + kAriMediaType +
                          ", */*;q=0.1");
    const cvc::net::HttpResponse r = cvc::net::send(*client, req, *policy);
    out.ok = r.ok;
    out.status = r.status;
    out.body = r.body;
    out.error = r.error;
    out.content_type = cvc::net::response_header(r.headers, "Content-Type");
    return out;
  };
}

} // namespace ariadne
} // namespace cvc
