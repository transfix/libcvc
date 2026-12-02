// Ariadne — the shared URI resolver (roadmap §13). See uri.h. Backend-free; each app has its own
// handlers and caps, the built-in `file` scheme included. No yaml dependency — this resolves
// bytes; the loader parses them.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <cerrno>   // EINTR
#include <cstdlib>  // mkstemps
#include <unistd.h> // write, close, ssize_t
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // GetModuleHandleExW, GetModuleFileNameW: the component library beside cvc.dll
#elif !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#include <dlfcn.h> // dladdr: the component library beside libcvc
#endif

namespace cvc {
namespace ariadne {

namespace {

// The default file read/store byte cap: an .ari fragment or a saved blob larger than this is
// almost certainly a mistake (or an attack), so the reader/writer refuses rather than OOM /
// write-something-unreadable. Configurable per app via set_resolve_file_byte_cap /
// set_store_file_byte_cap (0 = unlimited); a host drives them from the state tree
// (sync_resolver_caps_from_state).
constexpr std::size_t kDefaultFileByteCap = 16u * 1024u * 1024u; // 16 MiB

// An app's URI handlers and file byte caps.
struct uri_table {
  static constexpr const char *app_slot = "cvc.ariadne.uri";
  std::mutex m;
  std::map<std::string, UriHandler> handlers;
  std::map<std::string, UriStoreHandler> store_handlers; // §13.10 write handlers
  std::map<std::string, UriAsyncHandler> async_handlers; // non-blocking forms (L4)
  std::atomic<std::size_t> resolve_cap{kDefaultFileByteCap};
  std::atomic<std::size_t> store_cap{kDefaultFileByteCap};
};
uri_table &uris(cvc::app &app) { return app.slot<uri_table>(); }

std::string to_lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// An unpredictable token for a temp-file name (the Windows and WASI fallback path; POSIX uses
// mkstemps for exclusive creation instead): about 64 bits from random_device, drawn per name.
[[maybe_unused]] std::string temp_token() {
  std::random_device rd;
  std::ostringstream os;
  os << std::hex << rd() << rd() << rd() << rd();
  return os.str();
}

// Whether `app`'s host has REGISTERED a "file" handler (overriding the built-in). resolve()
// honors such an override; resolve_to_file must too, rather than short-circuiting to the raw
// on-disk path.
bool file_scheme_overridden(cvc::app &app) {
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  return t.handlers.find("file") != t.handlers.end();
}

// Create a FRESH file in `dir` named "<prefix>XXXXXX<suffix>", write `content`, return its path
// (empty + `err` set on failure). Created EXCLUSIVELY (mkstemps: O_CREAT|O_EXCL, fresh random name,
// no symlink-follow, mode 0600) so a predicted-name symlink cannot hijack the write (CWE-377). The
// shared write primitive for the temp bridge (into the temp dir) and the atomic file store (into
// the target's dir). POSIX; a Windows fallback uses an unpredictable random name.
std::string write_new_file(const std::filesystem::path &dir, const std::string &prefix,
                           const std::string &suffix, const std::string &content,
                           std::string &err) {
  namespace fs = std::filesystem;
#if !defined(_WIN32) && !defined(__wasi__) // wasi-libc has no mkstemps: the random-name path
  std::string tmpl = (dir / (prefix + "XXXXXX" + suffix)).string();
  const int fd = ::mkstemps(&tmpl[0], static_cast<int>(suffix.size()));
  if (fd < 0) {
    err = "cannot create a file in '" + dir.string() + "'";
    return std::string();
  }
  const char *p = content.data();
  std::size_t left = content.size();
  bool ok = true;
  while (left > 0) {
    const ssize_t w = ::write(fd, p, left);
    if (w < 0) {
      if (errno == EINTR)
        continue; // an interrupted write is retryable, not a failure
      ok = false;
      break;
    }
    if (w == 0) { // a regular file should not return 0, but guard against a spin
      ok = false;
      break;
    }
    p += w;
    left -= static_cast<std::size_t>(w);
  }
  ::close(fd);
  if (!ok) {
    std::error_code rmec;
    fs::remove(tmpl, rmec);
    err = "cannot write a file in '" + dir.string() + "'";
    return std::string();
  }
  return tmpl; // mkstemps rewrote the XXXXXX in place
#else
  const fs::path path = dir / (prefix + temp_token() + suffix);
  std::ofstream out(path, std::ios::binary);
  if (!out) {
    err = "cannot create a file in '" + dir.string() + "'";
    return std::string();
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
  if (!out) {
    std::error_code rmec;
    fs::remove(path, rmec);
    err = "cannot write a file in '" + dir.string() + "'";
    return std::string();
  }
  return path.string();
#endif
}

// The built-in `file` handler: read the resolved path's bytes, at most `cap` (0: no cap). Rejects
// anything that is not an ordinary, bounded file BEFORE opening — a directory or a special file
// (fifo, /dev/zero) would otherwise throw on read or block/OOM (istreambuf never reaches EOF).
UriResult resolve_file(const Uri &u, const std::string &base, std::size_t cap) {
  namespace fs = std::filesystem;
  const std::string full = resolve_file_path(u.path, base);
  std::error_code ec;
  const fs::file_status st = fs::status(full, ec);
  if (ec || !fs::exists(st))
    return {false, std::string(), full, "ari: cannot open file '" + full + "'"};
  if (fs::is_directory(st))
    return {false, std::string(), full, "ari: '" + full + "' is a directory, not a file"};
  if (!fs::is_regular_file(st))
    return {false, std::string(), full, "ari: '" + full + "' is not a regular file"};
  std::ifstream in(full, std::ios::binary);
  if (!in)
    return {false, std::string(), full, "ari: cannot open file '" + full + "'"};
  // Bound the READ, not a pre-read stat: the byte count is enforced here, so a file that
  // under-reports its size (procfs), grows under a TOCTOU, or streams past its stat size cannot
  // exceed the cap. Read up to the (configurable) cap; one more available byte means it is too big.
  // A cap of 0 means unlimited.
  std::string content;
  char buf[64 * 1024];
  while (in) {
    in.read(buf, sizeof(buf));
    const std::streamsize got = in.gcount();
    if (got <= 0)
      break;
    if (cap != 0 && content.size() + static_cast<std::size_t>(got) > cap)
      return {false, std::string(), full,
              "ari: file '" + full + "' exceeds the " + std::to_string(cap) + "-byte read cap"};
    content.append(buf, static_cast<std::size_t>(got));
  }
  if (in.bad())
    return {false, std::string(), full, "ari: read error on file '" + full + "'"};
  return {true, std::move(content), full, std::string()};
}

// §13.10 the built-in `file` WRITER: store `content` at the resolved path ATOMICALLY — write a
// fresh temp IN THE SAME DIRECTORY (so the rename stays on one filesystem and is atomic) then
// rename over the target, so a reader or a crash never observes a half-written file. At most `cap`
// bytes (0: no cap).
StoreResult store_file(const Uri &u, const std::string &content, const std::string &base,
                       std::size_t cap) {
  namespace fs = std::filesystem;
  const std::string full = resolve_file_path(u.path, base);
  const fs::path target(full);
  // Reject oversize UP FRONT so a save fails loudly, rather than writing a file the read cap could
  // never load back. The store cap is separately configurable (0 = unlimited); default 16 MiB.
  if (cap != 0 && content.size() > cap)
    return {false, full,
            "ari: cannot store to '" + full + "': content exceeds the " + std::to_string(cap) +
                "-byte store cap"};
  std::error_code ec;
  if (fs::is_directory(target, ec))
    return {false, full, "ari: cannot store to '" + full + "': it is a directory"};
  const fs::path dir = target.has_parent_path() ? target.parent_path() : fs::path(".");
  std::string werr;
  const std::string tmp = write_new_file(dir, ".ari-store-", ".tmp", content, werr);
  if (tmp.empty())
    return {false, full, "ari: cannot store to '" + full + "': " + werr};
  fs::rename(tmp, target, ec); // atomic replace on the same filesystem
  if (ec) {
    std::error_code rmec;
    fs::remove(tmp, rmec);
    return {false, full, "ari: cannot store to '" + full + "': " + ec.message()};
  }
  return {true, full, std::string()};
}

} // namespace

Uri parse_uri(const std::string &s) {
  Uri u;
  u.raw = s;
  std::string rest = s;
  const std::size_t sep = s.find("://");
  if (sep != std::string::npos) {
    u.scheme = to_lower(s.substr(0, sep));
    rest = s.substr(sep + 3);
  } else {
    u.scheme = "file"; // a bare / relative path is a file reference (§13.1)
  }
  // A '?' begins a query only for schemes that use one (state/http/custom). For `file`
  // (including the bare-path fallback), '?' is a legal filename byte on POSIX — splitting it
  // off would silently truncate the path to a different (or missing) file — so never split it.
  if (u.scheme != "file") {
    const std::size_t q = rest.find('?');
    if (q != std::string::npos) {
      u.query = rest.substr(q + 1);
      u.path = rest.substr(0, q);
      return u;
    }
  }
  u.path = rest;
  return u;
}

std::string resolve_file_path(const std::string &path, const std::string &base) {
  namespace fs = std::filesystem;
  fs::path p(path);
  // An absolute path stands alone. A relative path resolves against `base` — the enclosing
  // fragment's DIRECTORY — when we know it; when we do NOT (base is empty because the document
  // was loaded from a string, not a file, so there is no source location), a relative path
  // anchors to the process's current working directory instead of being left dangling.
  fs::path full;
  if (p.is_absolute()) {
    full = p;
  } else if (!base.empty()) {
    full = fs::path(base) / p;
  } else {
    std::error_code cwd_ec;
    const fs::path cwd = fs::current_path(cwd_ec);
    full = cwd_ec ? p : (cwd / p); // CWD unavailable (rare) → best-effort lexical below
  }
  std::error_code ec;
  const fs::path canon = fs::weakly_canonical(full, ec); // normalizes `..`, resolves symlinks
  return ec ? full.lexically_normal().string() : canon.string();
}

void register_uri_handler(cvc::app &app, const std::string &scheme, UriHandler handler) {
  if (scheme.empty() || !handler)
    return;
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  t.handlers[to_lower(scheme)] = std::move(handler);
  t.async_handlers.erase(to_lower(scheme)); // the old handler's non-blocking form
}

void register_uri_handler(cvc::app &app, const std::string &scheme, UriLocalHandler handler) {
  if (!handler)
    return;
  register_uri_handler(
      app, scheme,
      UriHandler([h = std::move(handler)](const Uri &u, const std::string &base,
                                          const UriCancelled &) { return h(u, base); }));
}

void unregister_uri_handler(cvc::app &app, const std::string &scheme) {
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  t.handlers.erase(to_lower(scheme));
  t.async_handlers.erase(to_lower(scheme));
}

void register_uri_async_handler(cvc::app &app, const std::string &scheme, UriAsyncHandler handler) {
  if (scheme.empty() || !handler)
    return;
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  t.async_handlers[to_lower(scheme)] = std::move(handler);
}

bool has_uri_async_handler(cvc::app &app, const std::string &scheme) {
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  return t.async_handlers.count(to_lower(scheme)) != 0;
}

bool has_uri_handler(cvc::app &app, const std::string &scheme) {
  const std::string s = to_lower(scheme);
  if (s == "file")
    return true; // built-in
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  return t.handlers.find(s) != t.handlers.end();
}

// --- cvc:// component-library scheme (a location-independent import path) ------------------------

namespace {
// Split a PATH-style env value on the platform list separator, dropping empty entries.
std::vector<std::string> split_env_list(const char *v) {
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  std::vector<std::string> out;
  if (!v)
    return out;
  std::string cur;
  for (const char *p = v; *p; ++p) {
    if (*p == sep) {
      if (!cur.empty())
        out.push_back(cur);
      cur.clear();
    } else {
      cur += *p;
    }
  }
  if (!cur.empty())
    out.push_back(cur);
  return out;
}

// <the file holding libcvc>/../share/libcvc/ariadne: where a relocated install keeps the component
// library. The compiled-in CVC_ARIADNE_DATA_DIR names the prefix libcvc was built into, which a
// cvcpkg bundle unpacked anywhere else does not have. The file is libcvc's shared library (lib/ on
// POSIX, bin/ on Windows), or the program that links it statically. Empty where it can't be found.
std::string installed_data_dir() {
  namespace fs = std::filesystem;
  fs::path module;
#if defined(_WIN32)
  HMODULE h = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&installed_data_dir), &h)) {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(h, buf.data(), static_cast<DWORD>(buf.size()));
    if (n > 0 && n < buf.size())
      module = fs::path(buf.substr(0, n));
  }
#elif !defined(__EMSCRIPTEN__) && !defined(__wasi__) // a wasm module has no file of its own
  Dl_info info;
  if (dladdr(reinterpret_cast<const void *>(&installed_data_dir), &info) && info.dli_fname)
    module = fs::path(info.dli_fname);
#endif
  if (module.empty())
    return std::string();
  std::error_code ec;
  const fs::path dir =
      fs::weakly_canonical(module.parent_path() / ".." / "share" / "libcvc" / "ariadne", ec);
  return !ec && fs::is_directory(dir, ec) ? dir.string() : std::string();
}

// Why `rel`, the path after cvc://, could name a file outside the search directory it is joined
// to, or "" when it can't. A cvc:// path is relative and stays below the directory: no leading
// separator, no drive or stream (':'), and no `..` segment, with '/' or '\' as the separator on
// every platform so a document is refused the same way everywhere. Collections make documents
// that import across directories common (docs/ARIADNE.md §6.5); this keeps
// cvc://components/../../x from reaching past the component library.
std::string cvc_path_escapes(const std::string &rel) {
  if (rel.front() == '/' || rel.front() == '\\')
    return "it is absolute";
  if (rel.find(':') != std::string::npos)
    return "it names a drive or a stream (':')";
  for (std::size_t at = 0; at <= rel.size();) {
    const std::size_t end = rel.find_first_of("/\\", at);
    const std::size_t stop = end == std::string::npos ? rel.size() : end;
    if (rel.compare(at, stop - at, "..") == 0)
      return "it has a '..' segment";
    at = stop + 1;
  }
  return std::string();
}
} // namespace

std::vector<std::string> cvc_uri_search_dirs(const std::vector<std::string> &extra_search_dirs) {
  std::vector<std::string> dirs = split_env_list(std::getenv("CVC_ARIADNE_PATH"));
  for (const std::string &d : extra_search_dirs)
    dirs.push_back(d);
  if (const std::string installed = installed_data_dir(); !installed.empty())
    dirs.push_back(installed); // beside libcvc, wherever the install was unpacked
#ifdef CVC_ARIADNE_DATA_DIR
  dirs.push_back(
      CVC_ARIADNE_DATA_DIR); // the compiled-in install datadir (<prefix>/share/libcvc/ariadne)
#endif
  dirs.push_back("."); // the process CWD (last)
  return dirs;
}

void register_cvc_uri_handler(cvc::app &app, const std::vector<std::string> &extra_search_dirs) {
  // Snapshot the search list at registration (env read once, at host setup).
  const std::vector<std::string> dirs = cvc_uri_search_dirs(extra_search_dirs);
  // The handler is held in `app`'s own table, so `app` outlives it.
  register_uri_handler(
      app, "cvc", [dirs, &app](const Uri &u, const std::string & /*base*/) -> UriResult {
        namespace fs = std::filesystem;
        const std::string &rel = u.path; // the part after cvc://
        if (rel.empty())
          return {false, std::string(), std::string(),
                  "ari: cvc:// requires a path (e.g. cvc://components/stage_lighting.ari)"};
        if (const std::string why = cvc_path_escapes(rel); !why.empty())
          return {false, std::string(), std::string(),
                  "ari: cvc://" + rel + " is refused: " + why +
                      " (a cvc:// path is relative to the component search path and stays "
                      "inside it)"};
        std::string tried;
        for (const std::string &d : dirs) {
          std::error_code ec;
          const fs::path cand = fs::path(d) / rel;
          if (fs::is_regular_file(cand, ec)) {
            // Resolve through the built-in file reader so the canonical id is the found file's
            // absolute path — a component's OWN relative imports then resolve against its
            // directory.
            Uri f;
            f.scheme = "file";
            f.path = cand.string();
            f.raw = cand.string();
            return resolve_file(f, std::string(), resolve_file_byte_cap(app));
          }
          tried += (tried.empty() ? "" : ", ") + d;
        }
        return {false, std::string(), std::string(),
                "ari: cvc://" + rel + " not found on the component search path [" + tried +
                    "] (set CVC_ARIADNE_PATH or install the component library)"};
      });
}

UriResult resolve(cvc::app &app, const std::string &uri, const std::string &base,
                  const UriCancelled &cancelled) {
  // A handler is host/registered code (state, http, …) that may throw; the built-in file
  // handler must not, but a filesystem edge case could. Contain every failure here so this
  // function honours its contract — always return a UriResult, never propagate an exception.
  try {
    const Uri u = parse_uri(uri);
    // A registered handler wins (so a host may override "file" too); else the built-in file
    // scheme; else the scheme is unresolvable here (e.g. state/http with no handler installed).
    UriHandler h;
    {
      uri_table &t = uris(app);
      std::lock_guard<std::mutex> lock(t.m);
      const auto it = t.handlers.find(u.scheme);
      if (it != t.handlers.end())
        h = it->second;
    }
    UriResult r;
    if (h)
      r = h(u, base, cancelled);
    else if (u.scheme == "file")
      r = resolve_file(u, base, resolve_file_byte_cap(app));
    else
      return {false, std::string(), std::string(),
              "ari: no handler for URI scheme '" + u.scheme +
                  "' (register one via register_uri_handler)"};
    // Guarantee the caller's invariant: a successful result has a non-empty canonical identity
    // (its dedup / cycle-guard key). A handler that neglects to set one falls back to the raw
    // URI — stable enough to dedup exact repeats and distinguish distinct references.
    if (r.ok && r.canonical.empty())
      r.canonical = uri;
    return r;
  } catch (const std::exception &e) {
    return {false, std::string(), std::string(),
            "ari: URI resolution failed for '" + uri + "': " + e.what()};
  } catch (...) {
    return {false, std::string(), std::string(),
            "ari: URI resolution failed for '" + uri + "' (unknown error)"};
  }
}

std::function<void()> resolve_async(cvc::app &app, const std::string &uri, const std::string &base,
                                    UriDone done) {
  // resolve()'s contract on the result: an error for a throwing handler, a non-empty canonical.
  const auto finish = [uri](UriDone &done, UriResult r) {
    if (r.ok && r.canonical.empty())
      r.canonical = uri;
    if (done)
      done(std::move(r));
  };
  UriAsyncHandler h;
  Uri u;
  try {
    u = parse_uri(uri);
    uri_table &t = uris(app);
    std::lock_guard<std::mutex> lock(t.m);
    const auto it = t.async_handlers.find(u.scheme);
    if (it != t.async_handlers.end())
      h = it->second;
  } catch (...) {
  }
  if (!h) {
    finish(done, resolve(app, uri, base));
    return {};
  }
  // Only the first answer counts: a handler that answers and then throws, or throws after
  // starting, still answers once.
  auto pending = std::make_shared<UriDone>(std::move(done));
  try {
    return h(u, base, [pending, finish](UriResult r) {
      if (UriDone d = std::exchange(*pending, nullptr))
        finish(d, std::move(r));
    });
  } catch (const std::exception &e) {
    if (UriDone d = std::exchange(*pending, nullptr))
      finish(d, {false, std::string(), std::string(),
                 "ari: URI resolution failed for '" + uri + "': " + e.what()});
  } catch (...) {
    if (UriDone d = std::exchange(*pending, nullptr))
      finish(d, {false, std::string(), std::string(),
                 "ari: URI resolution failed for '" + uri + "' (unknown error)"});
  }
  return {};
}

// --- §13.10 the write side ---------------------------------------------------------------------

void register_uri_store_handler(cvc::app &app, const std::string &scheme, UriStoreHandler handler) {
  if (scheme.empty() || !handler)
    return;
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  t.store_handlers[to_lower(scheme)] = std::move(handler);
}

void unregister_uri_store_handler(cvc::app &app, const std::string &scheme) {
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  t.store_handlers.erase(to_lower(scheme));
}

bool has_uri_store_handler(cvc::app &app, const std::string &scheme) {
  const std::string s = to_lower(scheme);
  if (s == "file")
    return true; // built-in
  uri_table &t = uris(app);
  std::lock_guard<std::mutex> lock(t.m);
  return t.store_handlers.find(s) != t.store_handlers.end();
}

StoreResult store(cvc::app &app, const std::string &uri, const std::string &content,
                  const std::string &base) {
  // Contain every failure here — like resolve(), store() always returns a StoreResult, never throws
  // (a registered writer is host code that may).
  try {
    const Uri u = parse_uri(uri);
    UriStoreHandler h;
    {
      uri_table &t = uris(app);
      std::lock_guard<std::mutex> lock(t.m);
      const auto it = t.store_handlers.find(u.scheme);
      if (it != t.store_handlers.end())
        h = it->second;
    }
    StoreResult r;
    if (h)
      r = h(u, content, base);
    else if (u.scheme == "file")
      r = store_file(u, content, base, store_file_byte_cap(app));
    else
      return {false, std::string(),
              "ari: no store handler for URI scheme '" + u.scheme +
                  "' (register one via register_uri_store_handler)"};
    if (r.ok && r.canonical.empty())
      r.canonical = uri;
    return r;
  } catch (const std::exception &e) {
    return {false, std::string(), std::string("ari: store failed for '") + uri + "': " + e.what()};
  } catch (...) {
    return {false, std::string(), "ari: store failed for '" + uri + "' (unknown error)"};
  }
}

// --- §13.10 configurable file byte caps (read + store) ------------------------------------------

std::size_t resolve_file_byte_cap(cvc::app &app) {
  return uris(app).resolve_cap.load(std::memory_order_relaxed);
}
void set_resolve_file_byte_cap(cvc::app &app, std::size_t bytes) {
  uris(app).resolve_cap.store(bytes, std::memory_order_relaxed);
}
std::size_t store_file_byte_cap(cvc::app &app) {
  return uris(app).store_cap.load(std::memory_order_relaxed);
}
void set_store_file_byte_cap(cvc::app &app, std::size_t bytes) {
  uris(app).store_cap.store(bytes, std::memory_order_relaxed);
}

// --- the temp-file bridge (§13.4): a resolved URI as a local path a reader can open ----------

ResolvedFile &ResolvedFile::operator=(ResolvedFile &&other) noexcept {
  if (this != &other) {
    // Drop any temp file we currently own before taking over `other`'s state.
    if (is_temp_ && !path.empty()) {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
    ok = other.ok;
    path = std::move(other.path);
    error = std::move(other.error);
    is_temp_ = other.is_temp_;
    other.ok = false;
    other.is_temp_ = false;
    other.path.clear();
  }
  return *this;
}

ResolvedFile::~ResolvedFile() {
  if (is_temp_ && !path.empty()) {
    std::error_code ec;
    std::filesystem::remove(path, ec); // best-effort; never throw from a destructor
  }
}

ResolvedFile resolve_to_file(cvc::app &app, const std::string &uri, const std::string &base) {
  namespace fs = std::filesystem;
  ResolvedFile rf;
  const Uri u = parse_uri(uri);
  // file:// (and a bare path) with NO registered override: the reader opens the resolved path in
  // place — no fetch, no copy. If a host has OVERRIDDEN the file scheme (a sandbox/remap/virtual
  // FS handler), fall through so its bytes go through the temp bridge like any other scheme —
  // matching what resolve() does for import:/load:.
  if (u.scheme == "file" && !file_scheme_overridden(app)) {
    rf.ok = true;
    rf.path = resolve_file_path(u.path, base);
    rf.is_temp_ = false;
    return rf;
  }
  // Any other scheme (or an overridden file): fetch the bytes, then spill them to a temp file the
  // reader can open. Keep the source's extension so an extension-keyed reader (geometry_file_io)
  // still dispatches.
  const UriResult r = resolve(app, uri, base);
  if (!r.ok) {
    rf.error = r.error;
    return rf;
  }
  // Extension from the FINAL path segment only: a '.' earlier in the path — a dotted directory, or
  // (for a non-file URI, where u.path includes the host) the host's TLD dot — must not leak a '/'
  // into the temp name and break the open.
  std::string ext;
  {
    const std::size_t slash = u.path.find_last_of('/');
    const std::size_t seg = (slash == std::string::npos) ? 0 : slash + 1;
    if (const std::size_t dot = u.path.find_last_of('.'); dot != std::string::npos && dot > seg)
      ext = u.path.substr(dot);
  }
  std::error_code ec;
  const fs::path tdir = fs::temp_directory_path(ec);
  std::string werr;
  const std::string path =
      write_new_file(ec ? fs::path(".") : tdir, "ari-src-", ext, r.content, werr);
  if (path.empty()) {
    rf.error = "ari: " + werr + " for '" + uri + "'";
    return rf;
  }
  rf.ok = true;
  rf.path = path;
  rf.is_temp_ = true;
  return rf;
}

} // namespace ariadne
} // namespace cvc
