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

// Ariadne — documents from links (docs/roadmap/ARIADNE_SHELL.md 4.12, SH13): recognising a link,
// its pin, and fetching what it names into a cache per principal and content hash, from where the
// shell runs it as an installed set.
//
//   https://apps.example.org/orrery/main.ari#sha256=<hex>    an .ari, pinned by its own SHA-256
//   https://apps.example.org/orrery.aria#sha256=<hex>        an .aria, pinned by its manifest's
//
// - **Recognising.** The media type the server sends decides first (kAriMediaType,
//   kAriaMediaType). When it is generic (application/octet-stream, text/plain, none) the path's
//   extension decides: .ari or .aria. A YAML type counts as generic for an .ari (and so does
//   image/ARI, the camera-raw type Windows maps .ari to), a zip type for an .aria. Anything else
//   is `other`: not an Ariadne document, and nothing is opened.
// - **The pin.** A fragment `#sha256=<64 hex>` never reaches the server, so the link works in any
//   client; bytes that do not match it are refused. A pin on an .ari covers that file, not the
//   files it names; an .aria's covers its manifest, which covers every file.
// - **Fetching an .ari** follows doc_fetch.h: the document and every file it names relative to
//   itself, from its own origin only. An .aria is one archive, read strictly (aria.h).
// - **The cache** (DocCache) keeps each set under <root>/<principal>/<sha256>/, the SHA-256 of
//   the .ari or of the .aria's manifest. A pinned link found there is not fetched again; an
//   unpinned one is fetched every time it is opened, and stored once per content. It has a size
//   cap: the sets used longest ago go first.
// - `http://` is accepted for localhost alone (127.0.0.1, ::1), for tests; everything else is
//   https.

#ifndef CVC_ARIADNE_DOC_LINK_H
#define CVC_ARIADNE_DOC_LINK_H

#include <cstdint>
#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/doc_fetch.h>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace net {
class HttpClient;
}
namespace ariadne {

// The media types an Ariadne server sends (ARIADNE_SHELL.md section 6: named here, not registered).
constexpr const char *kAriMediaType = "application/vnd.cvc.ari+yaml";
constexpr const char *kAriaMediaType = "application/vnd.cvc.aria+zip";

enum class LinkKind { ari, aria, other };
const char *link_kind_name(LinkKind k); // "ari", "aria", "other"

// What a reply names, from its Content-Type (parameters and case ignored; "" for none) and then
// the extension of `url`'s path (its query and fragment ignored).
LinkKind link_kind(const std::string &media_type, const std::string &url);

// A link split: where to fetch it, its pin, and the principal what it names runs as.
struct DocLink {
  std::string url; // without its fragment
  DocUrl parsed;
  std::string pin;       // the fragment's sha256, lowercase hex; "" when unpinned
  std::string principal; // remote:<origin>, as the Runtime names a mount fetched from it
};
// False, with `why`, for a link that is not https (or http to localhost), or whose fragment is a
// sha256= that is not 64 hex digits. Another fragment is no pin and is dropped.
bool parse_doc_link(const std::string &text, DocLink &out, std::string *why = nullptr);

// The cache: one directory per principal, one per set in it, named by its SHA-256. Thread-safe:
// sets are written into a fresh directory and renamed into place, so a reader never sees half of
// one, and two writers of the same content agree. Per app (each AppRuntime holds its own handle;
// two may share a root on disk).
class DocCache {
public:
  // `root` "" uses default_root(). `max_bytes`: past it, trim() removes the sets used longest ago.
  explicit DocCache(std::string root = std::string(),
                    std::uint64_t max_bytes = 1024ull * 1024 * 1024);

  // CVC_ARIADNE_DOC_CACHE when set; else %LOCALAPPDATA%\cvc\cache\ariadne-docs on Windows,
  // $XDG_CACHE_HOME/cvc/ariadne-docs or ~/.cache/cvc/ariadne-docs elsewhere; the temporary
  // directory's cvc-ariadne-docs when none of those can be named.
  static std::string default_root();

  const std::string &root() const { return root_; }
  std::uint64_t max_bytes() const { return max_bytes_; }

  // Where the set (principal, sha256) is kept, whether it is there or not.
  std::string dir_for(const std::string &principal, const std::string &sha256) const;
  bool has(const std::string &principal, const std::string &sha256) const;
  // Keep `files` (relative paths, aria_path_ok, and their bytes) as the set (principal, sha256).
  // A set there already with the same files is kept; with other files (an unpinned .ari whose
  // imports changed) it is replaced. Returns its directory, or "" with `why`.
  std::string store(const std::string &principal, const std::string &sha256,
                    const std::vector<std::pair<std::string, std::string>> &files,
                    std::string *why = nullptr);
  // Mark a set used now, so trim() keeps it longest.
  void touch(const std::string &principal, const std::string &sha256);

  struct Entry {
    std::string principal, sha256, dir;
    std::uint64_t bytes = 0;
    std::int64_t used = 0; // when it was last used, in milliseconds since the epoch
  };
  // What the cache holds, the most recently used first.
  std::vector<Entry> list() const;
  // Remove the sets used longest ago until the cache is within max_bytes, never `keep` (a set's
  // directory). Returns how many it removed.
  std::size_t trim(const std::string &keep = std::string());

private:
  std::string root_;
  std::uint64_t max_bytes_;
  mutable std::mutex m_; // one writer at a time in this process
};

// A link fetched: what it is, where it came from, and where it runs from.
struct FetchedDoc {
  bool ok = false;
  std::string error; // why it is not opened
  LinkKind kind = LinkKind::other;
  std::string url;       // without its pin
  std::string principal; // remote:<origin>
  std::string media_type;
  bool pinned = false;
  std::string sha256;           // what it is cached by: the .ari's SHA-256, or the .aria manifest's
  std::string root;             // its cache directory: everything it runs from is under it
  std::string entry;            // the document to run, absolute
  bool from_cache = false;      // a pinned link found in the cache: nothing was fetched
  AriaSignatureCheck signature; // an .aria's; `none` for an .ari
  std::string publisher;        // an .aria's manifest's
  std::string name;             // an .aria's manifest's name
  std::vector<std::string> warnings; // a named file that could not be fetched
};

struct DocLinkOptions {
  AriaLimits limits; // an .aria's, and an .ari set's file count and bytes
  PublisherKeys publisher_keys;
};

// Fetch what `link` names through `fetch` into `cache`: a pinned link found in the cache is taken
// from there, checked against its pin; otherwise the link is fetched, recognised (link_kind), and
// an .ari's set or an .aria's files stored once checked. ok false, with `error`, for a link that
// does not parse, a reply that is not a document (kind `other`), bytes that do not match the pin,
// an archive the strict reader refuses or a wrong signature.
FetchedDoc fetch_doc_link(const std::string &link, const DocFetcher &fetch, DocCache &cache,
                          const DocLinkOptions &options = {});

// A DocFetcher over `client` (cvc::net::http_client): each GET checked against `origin` alone,
// redirects included, its reply capped at `max_bytes` and its Content-Type returned. `cancelled`
// (may be empty) ends a request in flight once it returns true.
DocFetcher http_doc_fetcher(std::shared_ptr<cvc::net::HttpClient> client, const std::string &origin,
                            std::size_t max_bytes, std::function<bool()> cancelled = {});

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_DOC_LINK_H
