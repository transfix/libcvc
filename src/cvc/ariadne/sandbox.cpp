// Ariadne — the sandbox around a document from a file or the network. See
// inc/cvc/ariadne/sandbox.h.

#include <algorithm>
#include <cctype>
#include <cvc/ariadne/grants.h>      // policy_origin
#include <cvc/ariadne/mount_scene.h> // MountScene: a mount's datasets and scene
#include <cvc/ariadne/proc_host.h>   // is_proc_verb: never granted by name (ARIADNE_STDIO.md 5.10)
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/uri.h> // parse_uri, resolve_file_path
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/state/state.h>     // sandbox_state_bytes: a mount's subtree
#include <cvc/utility/archive.h> // sandbox_fetched_refusal: what an archive holds
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <system_error>

namespace cvc {
namespace ariadne {

namespace {

// Sorted, so sandbox_safe_verb can search it.
constexpr std::string_view kSafeVerbs[] = {
    // Its own applications (ARIADNE_SHELL.md 4.2): a mounted document's app-close raises; its
    // app-open and app-info ask its shell, which answers them only under request.open, after its
    // own input, and opens the document sandboxed by its own principal (4.12, SH14).
    "app-close",
    "app-info",
    "app-open",
    // The main window's look (ARIADNE_SHELL_SH18b.md): Put back is the document's own and raises
    // for a mount; a request to change it is answered by request.main_window and the user, its
    // sources checked as the document's own reach.
    "app-put-back-main-window",
    // The main window (4.14): an application's request is answered by its request.main_view
    // token and the document's override; app-view is the document's own and raises for a mount.
    "app-request-view",
    "app-set-main-window",
    "app-view",
    // Installing a theme (ARIADNE_THEMES.md 7.3) is the outermost document's and raises for a
    // mount.
    "appearance-install",
    // The network, which SH11 binds to the principal's own origin and the origins it was granted,
    // with its own credentials (net_host.h).
    "fetch",
    "has?",
    "http-get",
    "http-request",
    "net-allowed?",
    "net-auth-clear",
    "net-auth-forget",
    "net-auth-has?",
    // Its notifications: posting, and dropping its own. Reading or clearing the feed's other
    // entries (notify-list, notify-read, notify-clear, notify-read-all, notify-status) needs a
    // grant: the feed is every application's.
    "notify",
    "notify-clear-all",
    // A raster it draws and shows (stream_intrinsics.cpp): its own pixels.
    "raster-close",
    "raster-fill",
    "raster-grid",
    "raster-key",
    "raster-open",
    "raster-paint",
    "raster-publish",
    "ws-close",
    "ws-open",
    "ws-open?",
    "ws-poll",
    "ws-recv",
    "ws-send",
};

constexpr std::string_view kConfined[] = {"inspect", "kill", "pause", "ps", "resume", "snapshot"};

// The major brands of an MP4 video's ftyp box (ISO/IEC 14496-12 and -14, DASH, Apple's M4V).
constexpr std::string_view kMp4Brands[] = {"isom", "iso2", "iso3", "iso4", "iso5", "iso6", "iso7",
                                           "iso8", "iso9", "mp41", "mp42", "avc1", "dash", "M4V "};

// The models are those that name no other file: a .glb, a .ply and an .stl read from their bytes
// (read_model_from_memory, untrusted: no texture file is opened), an .off by libcvc's own reader.
// Not an .obj, a .gltf, a .dae or an .fbx: each can name another file (an .obj its materials'
// .mtl, a .gltf its buffers), which a read from memory still opens, from the disk, wherever the
// name points (Assimp's MemoryIOSystem passes any other name to the file system).
constexpr SandboxFormat kFormats[] = {
    {".ari", "an Ariadne document", {""}},
    {".aria", "an Ariadne archive", {""}},
    {".png", "a PNG picture", {"bytes", ""}},
    {".jpg", "a JPEG picture", {"bytes", ""}},
    {".jpeg", "a JPEG picture", {"bytes", ""}},
    {".glb", "a glTF model", {"mesh", ""}},
    {".off", "an OFF model", {"mesh", ""}},
    {".ply", "a PLY model", {"mesh", ""}},
    {".stl", "an STL model", {"mesh", ""}},
    {".rawiv", "a RawIV volume", {"volume", ""}},
    {".mrc", "an MRC volume", {"volume", ""}},
    {".contour", "contours", {"contours", ""}},
    {".ser", "contours", {"contours", ""}},
    {".cvcc", "contours", {"contours", ""}},
    {".vgr", "VolumeGridRover point classes", {"point_classes", ""}},
    {".json", "JSON", {"json", "heightfield", ""}},
    {".pdb", "a PDB molecule", {"bytes", ""}},
    {".cif", "a PDBx/mmCIF molecule", {"bytes", ""}},
    {".mmcif", "a PDBx/mmCIF molecule", {"bytes", ""}},
    {".mp4", "an MP4 video", {"bytes", ""}},
};

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

bool starts_with(const std::string &s, std::string_view p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

// `p` is `root` or under it, both absolute and canonical. Windows compares case-insensitively, as
// its file system does.
bool within(const std::filesystem::path &root, const std::filesystem::path &p) {
  auto r = root.begin(), q = p.begin();
  for (; r != root.end(); ++r, ++q) {
    if (r->empty())
      continue; // a trailing separator's empty element
    if (q == p.end())
      return false;
#ifdef _WIN32
    if (lower(r->string()) != lower(q->string()))
      return false;
#else
    if (*r != *q)
      return false;
#endif
  }
  return true;
}

std::filesystem::path canonical_path(const std::string &path) {
  std::error_code ec;
  const std::filesystem::path p(path);
  const std::filesystem::path c = std::filesystem::weakly_canonical(p, ec);
  return ec ? p.lexically_normal() : c;
}

// The origin of an http(s) URL as a policy writes it (scheme://host[:port]), or "".
std::string url_origin(const Uri &u) {
  const std::size_t end = u.path.find_first_of("/#");
  return policy_origin(u.scheme + "://" + u.path.substr(0, end));
}

// A URI's extension, lower case with its dot: of its path's last segment, without a fragment.
std::string extension_of(const std::string &uri) {
  const Uri u = parse_uri(uri);
  std::string path = u.path;
  if (u.scheme != "file")
    if (const std::size_t hash = path.find('#'); hash != std::string::npos)
      path.resize(hash);
  const std::size_t slash = path.find_last_of("/\\");
  const std::string last = slash == std::string::npos ? path : path.substr(slash + 1);
  const std::size_t dot = last.rfind('.');
  return dot == std::string::npos || dot == 0 ? std::string() : lower(last.substr(dot));
}

struct notice_slot {
  static constexpr const char *app_slot = "cvc.ariadne.sandbox-notices";
  std::mutex m;
  std::set<std::string> posted;
};

} // namespace

bool sandboxed_principal(const std::string &principal) { return principal != "local"; }

std::span<const std::string_view> sandbox_safe_verbs() { return kSafeVerbs; }

namespace {
// An async verb's `-async` form (register_async_fn binds both) goes as its plain form does: the
// verb it names, without the suffix. Any other name is itself.
std::string_view plain_form(std::string_view name) {
  constexpr std::string_view kAsync = "-async";
  if (name.size() > kAsync.size() && name.substr(name.size() - kAsync.size()) == kAsync)
    return name.substr(0, name.size() - kAsync.size());
  return name;
}
} // namespace

bool sandbox_safe_verb(std::string_view name) {
  return std::binary_search(std::begin(kSafeVerbs), std::end(kSafeVerbs), plain_form(name));
}

bool sandbox_verb_allowed(const ScopePrincipal &who, std::string_view name) {
  if (who.local() || sandbox_safe_verb(name))
    return true;
  const std::string_view plain = plain_form(name);
  // ARIADNE_STDIO.md 5.10: a grant by name alone (a shell entry's verbs:, a bare answer) never
  // lets a sandboxed document run programs. Its user's grant of lines comes with IO-9c.
  if (is_proc_verb(std::string(plain)))
    return false;
  return std::find(who.host_verbs.begin(), who.host_verbs.end(), plain) != who.host_verbs.end();
}

std::string sandbox_verb_refusal(const std::string &principal, std::string_view name) {
  return std::string(name) + ": a sandboxed document (" + principal +
         ") may not call it without a grant (ARIADNE_SHELL.md 4.12; the shell entry's verbs: "
         "list grants one by name)";
}

std::span<const std::string_view> sandbox_confined_intrinsics() { return kConfined; }

std::string sandbox_files_root(const ScopePrincipal &who) {
  if (who.local())
    return std::string();
  std::string root = who.files_root;
  if (root.empty() && starts_with(who.principal, "file:"))
    root = who.principal.substr(5);
  if (root.empty())
    return std::string();
  return canonical_path(resolve_file_path(root, std::string())).string();
}

std::string sandbox_uri_refusal(const ScopePrincipal &who, const std::string &uri,
                                const std::string &base) {
  if (who.local())
    return std::string();
  const std::string by = " (a sandboxed document, " + who.principal + "; ARIADNE_SHELL.md 4.12)";
  const Uri u = parse_uri(uri);
  if (u.scheme == "cvc" || u.scheme == "cvcpkg")
    return std::string(); // libcvc's own components; a registry package its SHA-256 checks
  if (u.scheme == "http" || u.scheme == "https") {
    const std::string origin = url_origin(u);
    if (origin.empty())
      return "'" + uri + "' is not a URL it may fetch" + by;
    if (starts_with(who.principal, "remote:") && policy_origin(who.principal.substr(7)) == origin)
      return std::string();
    if (std::find(who.net_origins.begin(), who.net_origins.end(), origin) != who.net_origins.end())
      return std::string();
    return "'" + uri + "' is on " + origin + ", which is not its own origin or one it was granted" +
           by;
  }
  if (u.scheme != "file")
    return "'" + uri + "': a " + u.scheme + ":// URI is not one it may read" + by;
  if (starts_with(lower(uri), "file:"))
    return "'" + uri + "': a file:// URI is not one it may read" + by;
  const std::string root = sandbox_files_root(who);
  if (root.empty())
    return "'" + uri + "' is a local file, and it has none" + by;
  const std::filesystem::path p = canonical_path(resolve_file_path(u.path, base));
  if (!within(std::filesystem::path(root), p))
    return "'" + uri + "' is outside its own directory (" + root + ")" + by;
  return std::string();
}

std::string sandbox_write_refusal(const ScopePrincipal &who, const std::string &file,
                                  const std::string &base) {
  if (who.local())
    return std::string();
  const std::string by = " (a sandboxed document, " + who.principal + "; ARIADNE_SHELL.md 4.12)";
  const std::string root = starts_with(who.principal, "file:") ? sandbox_files_root(who) : "";
  if (root.empty())
    return "'" + file + "': it has no directory of its own to write in" + by;
  const std::filesystem::path p = canonical_path(resolve_file_path(file, base));
  if (!within(std::filesystem::path(root), p))
    return "'" + file + "' is outside its own directory (" + root + ")" + by;
  return std::string();
}

std::string sandbox_root_refusal(const std::string &principal, const std::string &key,
                                 const std::string &verb) {
  return "'" + key + "' is at the app root, which a sandboxed document (" + principal +
         ") may not " + verb + " (ARIADNE_SHELL.md 4.12)";
}

std::span<const SandboxFormat> sandbox_formats() { return kFormats; }

bool sandbox_builtin_mesh(const std::string &uri) {
  // volume/bunny_io.cpp returns BUNNY_VERTS whatever the name. A bare path (parse_uri's "file"
  // scheme, with no "file:" written) is read by no handler that fetches; a URI is checked as one.
  return parse_uri(uri).scheme == "file" && !starts_with(lower(uri), "file:") &&
         extension_of(uri) == ".bunny";
}

std::string sandbox_format_refusal(const std::string &uri, const std::string &decoder,
                                   bool allow_no_ext) {
  if (parse_uri(uri).scheme == "cvcpkg")
    return std::string(); // the registry's SHA-256 checks what it holds (§5.17)
  const std::string ext = extension_of(uri);
  const std::string tail =
      ", and a sandboxed document loads only the formats the shipped documents load "
      "(ARIADNE_SHELL.md 4.12)";
  if (ext.empty())
    return allow_no_ext ? std::string() : "'" + uri + "' names no format" + tail;
  for (const SandboxFormat &f : kFormats) {
    if (ext != f.ext)
      continue;
    if (decoder.empty())
      return std::string();
    for (const char *d : f.decoders)
      if (d && *d && decoder == d)
        return std::string();
    return "'" + uri + "' is " + f.kind + ", which is not read as " + decoder + tail;
  }
  return "'" + uri + "' is a " + ext + " file" + tail;
}

std::string sandbox_media_bytes_refusal(std::string_view b) {
  if (b.size() >= 8 && b.compare(0, 8, std::string_view("\x89PNG\r\n\x1a\n", 8)) == 0)
    return std::string();
  if (b.size() >= 3 && b.compare(0, 3, std::string_view("\xFF\xD8\xFF", 3)) == 0)
    return std::string();
  // An ISO base media file whose major brand is a video's. AVIF and HEIC pictures are ISO base
  // media files too (avif, avis, heic, heix, mif1, msf1, ...), which ImageMagick decodes.
  if (b.size() >= 12 && b.compare(4, 4, "ftyp") == 0)
    for (std::string_view brand : kMp4Brands)
      if (b.compare(8, 4, brand) == 0)
        return std::string();
  return "its bytes are not a PNG or JPEG picture or an MP4 video, and a sandboxed document shows "
         "only those (ARIADNE_SHELL.md 4.12)";
}

std::string sandbox_fetched_refusal(const std::string &uri, std::string_view bytes) {
  if (parse_uri(uri).scheme == "cvcpkg")
    return std::string(); // a package is an archive, which the registry's SHA-256 checks (§5.17)
  if (cvc::archive::classify(bytes) == cvc::archive::kind::plain)
    return std::string();
  return "'" + uri + "' holds " + cvc::archive::format_name(cvc::archive::sniff(bytes)) +
         " data, which a sandboxed document's dataset may not unpack; it loads only the formats "
         "the shipped documents load (ARIADNE_SHELL.md 4.12)";
}

std::string sandbox_fetched_name_refusal(const std::string &uri, const std::string &name,
                                         const std::string &decoder) {
  if (parse_uri(uri).scheme == "cvcpkg")
    return std::string();
  // A name is a path inside what was fetched, never a URI: read it as a bare file name.
  const std::size_t slash = name.find_last_of("/\\");
  const std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
  std::string why = sandbox_format_refusal(base.empty() ? name : base, decoder);
  return why.empty() ? why : "'" + uri + "' arrived as " + why;
}

std::string sandbox_scene_refusal(const MountScene &ms, const ScopePrincipal &who) {
  if (who.local())
    return std::string();
  for (const DataSpec &d : ms.data) {
    const std::string what = "data." + d.name + ": ";
    if (!d.generate.empty())
      return what + "a dataset made by a generator (" + d.generate +
             ") runs native code over its parameters, which a sandboxed document (" +
             who.principal + ") may not (ARIADNE_SHELL.md 4.12)";
    if (d.uri.empty())
      continue; // none: the loader fills a uri: { arg } in, or leaves the dataset out
    if (std::string why = sandbox_uri_refusal(who, d.uri, d.base); !why.empty())
      return what + why;
    if (std::string why = sandbox_format_refusal(d.uri, d.as); !why.empty())
      return what + why;
  }
  // A key at the app root ('/'), which the realizer would resolve outside the mount.
  const auto root_key = [&](const std::string &key, const std::string &where) {
    return !key.empty() && key[0] == '/' ? where + sandbox_root_refusal(who.principal, key, "bind")
                                         : std::string();
  };
  // Every file a node or an asset reads, with the directory it resolves in.
  std::vector<std::pair<std::string, const SceneNode *>> files;
  std::vector<const SceneNode *> todo;
  std::string why;
  const auto scene_nodes = [&](const Scene &s) {
    for (const SceneNode &n : s.nodes)
      todo.push_back(&n);
    for (const SceneAsset &a : s.assets)
      todo.push_back(&a.source);
    for (const std::string *k : {&s.clock.speed_key, &s.clock.paused_key, &s.clock.time_key,
                                 &s.clock.tick_key, &s.vehicle_intents, &s.vehicle_poses})
      if (why.empty())
        why = root_key(*k, "its scene: ");
  };
  scene_nodes(ms.scene);
  for (const Scene &s : ms.scenes)
    scene_nodes(s);
  if (!why.empty())
    return why;
  // Every string a custom node's settings hold.
  const auto props_root_key = [&](const Value &v, const std::string &where) {
    std::vector<const Value *> values{&v};
    while (!values.empty()) {
      const Value *x = values.back();
      values.pop_back();
      if (x->is_scalar()) {
        if (std::string r = root_key(x->scalar, where); !r.empty())
          return r;
      }
      for (const Value &i : x->items)
        values.push_back(&i);
      for (const Value::Entry &e : x->entries)
        values.push_back(&e.second);
    }
    return std::string();
  };
  while (!todo.empty()) {
    const SceneNode *n = todo.back();
    todo.pop_back();
    for (const std::string *f : {&n->source_file, &n->source_sdf_mesh})
      if (!f->empty() && !sandbox_builtin_mesh(*f))
        files.emplace_back(*f, n);
    if (!n->material_texture.empty())
      files.emplace_back(n->material_texture, n);
    if (n->has_heightfield && !n->heightfield.file.empty())
      files.emplace_back(n->heightfield.file, n); // a DEM (generator: dem)
    const std::string where = "its scene's '" + n->id + "': ";
    std::vector<const std::string *> keys{&n->visible_bind, &n->opacity_bind, &n->source_data};
    if (scene_repeat_count(n->repeat).kind == SceneRepeatCount::Kind::key)
      keys.push_back(&n->repeat);
    for (const SceneClipPlane &p : n->clip.planes)
      keys.push_back(&p.offset_bind);
    for (const std::string *k : keys)
      if (std::string r = root_key(*k, where); !r.empty())
        return r;
    if (std::string r = props_root_key(n->props, where); !r.empty())
      return r;
    for (const SceneNode &c : n->children)
      todo.push_back(&c);
  }
  for (const auto &[file, node] : files) {
    const std::string what = "its scene's '" + node->id + "': ";
    if (std::string why = sandbox_uri_refusal(who, file, node->base_dir); !why.empty())
      return what + why;
    if (std::string why = sandbox_format_refusal(file); !why.empty())
      return what + why;
  }
  return std::string();
}

std::string sandbox_media_refusal(cvc::app &app, const std::string &scope, const std::string &uri,
                                  const std::string &base, bool notify) {
  if (scope.empty())
    return std::string();
  const ScopePrincipal who = scope_principal(app, scope);
  if (who.local())
    return std::string();
  std::string why = sandbox_uri_refusal(who, uri, base);
  if (why.empty())
    why = sandbox_format_refusal(uri, std::string(), /*allow_no_ext=*/true);
  if (!why.empty() && notify)
    sandbox_notify(app, scope, "Refused " + why);
  return why;
}

std::uint64_t sandbox_state_bytes(cvc::app &app, const std::string &scope, std::uint64_t cap) {
  constexpr std::uint64_t kOver = ~std::uint64_t{0} >> 1;
  cvc::state *top = cvc::state::instance(app).findDescendant(scope);
  if (!top)
    return 0;
  std::uint64_t bytes = 0;
  std::size_t nodes = 0;
  std::vector<cvc::state *> todo{top};
  while (!todo.empty()) {
    cvc::state *n = todo.back();
    todo.pop_back();
    if (++nodes > kSandboxStateNodes)
      return kOver;
    bytes += kSandboxStateNodeBytes + n->name().size() + n->value().size();
    if (cap && bytes > cap)
      return bytes;
    for (const std::string &c : n->childNames())
      if (cvc::state *child = n->findDescendant(c); child && !child->isLink())
        todo.push_back(child);
  }
  return bytes;
}

void sandbox_notify(cvc::app &app, const std::string &scope, const std::string &text) {
  notice_slot &s = app.slot<notice_slot>();
  {
    std::lock_guard<std::mutex> lock(s.m);
    if (!s.posted.insert(scope + '\n' + text).second)
      return;
  }
  cvc::notification n;
  n.text = text;
  n.level = 1;
  n.path = scope;
  cvc::notify(app, std::move(n));
}

} // namespace ariadne
} // namespace cvc
