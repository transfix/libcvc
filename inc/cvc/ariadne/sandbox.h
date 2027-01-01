#ifndef CVC_ARIADNE_SANDBOX_H
#define CVC_ARIADNE_SANDBOX_H

// Ariadne — the sandbox around a document from a file or the network (docs/roadmap/
// ARIADNE_SHELL.md 4.12, SH12).
//
// A mount whose principal (principal.h) is `file:<dir>` or `remote:<origin>` is sandboxed: default
// deny, as the relay runs its clients' programs. What this header decides, and where it is applied:
//
//   - Host verbs and functions. A sandboxed program keeps the DSL's own builtins and intrinsics
//     and the host verbs below (sandbox_safe_verbs); every other host verb or function is bound to
//     one that raises a PermissionError naming it and the principal, unless the principal was
//     granted it by name (ScopePrincipal::host_verbs). (has? NAME) is false for those, and a
//     required one in its requires: refuses the mount. The Runtime applies it as it builds each
//     program's environment (finish_context, the init lane, a spawned child).
//   - Processes. (ps), (inspect), (kill), (pause) and (resume) see and touch only the processes
//     under its own scope, and it may have at most kSandboxMaxProcesses of them live at once.
//   - Channels. It names no '/'-global, and of the runtime's '#' channels only its own tick and
//     its own async calls' replies (state_exec channel_policy::sandbox).
//   - Local files and URIs (sandbox_uri_refusal): a `file:` document reads its own directory and
//     below; a `remote:` one its fetched set (files_root) and its own origin; cvc:// components and
//     cvcpkg:// packages are libcvc's and the registry's, so both may. `file://`, `state://` and
//     any other origin are refused. The loader checks every document, import and colour table a
//     sandboxed mount reads; the Runtime checks its data: entries and its scene's files.
//   - Formats (sandbox_format_refusal): only the ones the shipped documents load, since the native
//     readers are not memory-safe: documents (.ari, .aria), pictures (PNG, JPEG), models (.glb,
//     .off), volumes (RawIV, MRC), contours (.contour, .ser, .cvcc), VolumeGridRover point classes
//     (.vgr), JSON, PDB molecules, video (MP4), and cvcpkg data packages (the registry's SHA-256
//     checks them). A picture's or a video's bytes are checked by their signature too. A scene's
//     built-in Stanford bunny (a .bunny name) reads no file, so it is not checked as one.
//   - What is fetched, not only its URI: a dataset is not unpacked when it is an archive, and its
//     files are checked by the names they arrive under (sandbox_fetched_refusal; the data store,
//     DataSpec::sandbox); a model is read as a stranger's (model_read_options::untrusted: no
//     texture file, an embedded texture only as PNG or JPEG); a scene node's file named by its
//     state keys is checked as it is read (SceneNode::sandbox; cvcGL's mesh_lab and fe_lab).
//   - The app root ('/'): it names nothing there (sandbox_root_refusal). A widget's bind stays in
//     its own scope, a state: seed or a load:'s link: there is left out, a scene's bind there
//     refuses the mount, and a lock key there raises (state_exec).
//   - python: blocks and other native extensions refuse the mount (the loader). wasm: is allowed.
//
// A refusal is named: its text says what was refused and why, and the readers post it to the
// notification feed once per scope and thing (sandbox_notify).

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/principal.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// file:<dir> or remote:<origin> (anything but `local`).
bool sandboxed_principal(const std::string &principal);

// ── Host verbs and functions ─────────────────────────────────────────────────────────────────

// The host verbs and functions a sandboxed program gets without a grant, beyond the DSL's own
// builtins and intrinsics: its notifications, (has?), the mount verbs (which refuse for a mounted
// document anyway), and the network verbs SH11 binds to its principal's own origin. Sorted.
std::span<const std::string_view> sandbox_safe_verbs();
bool sandbox_safe_verb(std::string_view name);
// Whether a program running as `who` may call host verb `name`: a local one any, a sandboxed one
// a safe one or one it was granted by name.
bool sandbox_verb_allowed(const ScopePrincipal &who, std::string_view name);
// The PermissionError's text for host verb `name` refused to `principal`.
std::string sandbox_verb_refusal(const std::string &principal, std::string_view name);

// The DSL intrinsics a sandboxed program keeps, confined to the processes under its own scope.
std::span<const std::string_view> sandbox_confined_intrinsics();
// How many processes may be live under one sandboxed mount at once: (spawn) and (fork) past it
// raise a PermissionError.
inline constexpr std::size_t kSandboxMaxProcesses = 64;

// ── Local files and URIs ─────────────────────────────────────────────────────────────────────

// Where `who`'s local files are, absolute and in the form std::filesystem::weakly_canonical gives:
// its files_root, else a file:<dir> principal's directory; "" for none (a remote: one with no
// fetched set, or a local principal, which this does not confine).
std::string sandbox_files_root(const ScopePrincipal &who);

// Why a program or document running as `who` may not read `uri` (a relative path against `base`,
// the reading document's directory): "" when it may. A local `who` may read anything.
std::string sandbox_uri_refusal(const ScopePrincipal &who, const std::string &uri,
                                const std::string &base);

// Where `who` may write, in the same form: a file:<dir> principal's own files; "" for none (any
// other sandboxed document, whose files were fetched) and for a local principal.
std::string sandbox_write_root(const ScopePrincipal &who);

// Why a program running as `who` may not write `file` (a relative path against `base`, the
// writing document's directory; data-save, data-save-files): "" when it may. A sandboxed `file:`
// document writes only within its own directory, and any other sandboxed document nowhere. A
// local `who` may write anywhere.
std::string sandbox_write_refusal(const ScopePrincipal &who, const std::string &file,
                                  const std::string &base);

// ── The app root ─────────────────────────────────────────────────────────────────────────────

// A key a document writes with a leading '/' names the app root (bind.h resolve_bind), the shell's
// keys among it. A sandboxed document names nothing there: its widget binds stay in its own scope
// (the node its programs reach by the same key), a state: seed or a load:'s link: there is left
// out, a scene's bind there refuses the mount, and a lock key there raises (state_exec). This is
// the text each gives: why `principal` may not `verb` (bind, write, link, lock) `key`.
std::string sandbox_root_refusal(const std::string &principal, const std::string &key,
                                 const std::string &verb);

// ── Formats ──────────────────────────────────────────────────────────────────────────────────

// One format a sandboxed document may load: its extension (lower case, with the dot), what it is,
// and the data decoders (data.h) that may read it ("" ends the list).
struct SandboxFormat {
  const char *ext;
  const char *kind;
  const char *decoders[3];
};
// Every format on the list, in documentation order (constant data).
std::span<const SandboxFormat> sandbox_formats();

// Why a sandboxed document may not load `uri` as `decoder` (a data entry's as:; "" for a file a
// node or widget reads): "" when its extension is on the list and the decoder may read it. A
// cvcpkg:// package passes whatever its decoder. A URI with no extension passes only when
// `allow_no_ext` (a picture or a video, whose bytes are checked by their signature instead).
std::string sandbox_format_refusal(const std::string &uri, const std::string &decoder = {},
                                   bool allow_no_ext = false);

// Whether a scene node's mesh source `uri` is the built-in Stanford bunny: a bare path (no scheme
// written) with the .bunny extension, whatever its name (stanford.bunny, x.bunny). Its reader
// returns the mesh compiled into libcvc and opens no file, so a sandboxed scene may use it
// wherever its directory is (sandbox_scene_refusal skips it).
bool sandbox_builtin_mesh(const std::string &uri);

// Why fetched `bytes` are not a picture or a video a sandboxed document may show: "" for PNG,
// JPEG or MP4 by their signature. An MP4 is an ISO base media file whose major brand is a video
// one (isom, iso2-iso9, mp41, mp42, avc1, dash, M4V); an AVIF or HEIC picture (avif, heic, mif1,
// ...) has the same ftyp box and is not one.
std::string sandbox_media_bytes_refusal(std::string_view bytes);

// Why a sandboxed document's dataset may not be decoded as `decoder` once it is fetched: the
// fetched `bytes` are an archive or a compressed file (a .glb that holds a zip), or a file it
// holds has a name off the list (`name`: a redirect's, a directory's or an archive's), checked as
// the URI was. "" when it may; a cvcpkg:// package (`uri`) is the registry's
// (sandbox_format_refusal).
std::string sandbox_fetched_refusal(const std::string &uri, std::string_view bytes);
std::string sandbox_fetched_name_refusal(const std::string &uri, const std::string &name,
                                         const std::string &decoder);

// ── The readers' checks ──────────────────────────────────────────────────────────────────────

// Why a mounted document running as `who` may not have its datasets and scene (mount_scene.h):
// a data: entry it may not read, in a format off the list, or made by a generator (native code
// over its parameters); a scene node's or asset's file (source: { file }, an SDF's mesh, a
// heightfield's DEM, a material's texture) it may not read or in a format off the list; a scene
// node's key at the app root (its visible:, its material's opacity, a clip's offset, its
// source: { data }, its repeat:, or any string in a custom node's settings that starts with '/').
// "" when it may, and for a local `who`. The Runtime refuses the mount, naming it, before any of it
// runs.
struct MountScene;
std::string sandbox_scene_refusal(const MountScene &scene, const ScopePrincipal &who);

// For a picture or a video a widget in `scope` shows (media.cpp): "" when `scope` runs as a local
// principal, or the URI is one it may read and its format is on the list; else why, which is also
// posted to the feed (sandbox_notify) when `notify` (the frame thread: the feed's mirror is the
// state tree's).
std::string sandbox_media_refusal(cvc::app &app, const std::string &scope, const std::string &uri,
                                  const std::string &base, bool notify = true);

// How much of `app`'s state tree a sandboxed mount at `scope` holds, as its memory budget counts
// it (4.11): each node's name and value and kSandboxStateNodeBytes for the node itself, links not
// followed (a granted hole is its parent's, a dataset the store's). The walk stops once it passes
// `cap` (0: no cap), and a tree of more than kSandboxStateNodes nodes weighs more than any cap.
inline constexpr std::size_t kSandboxStateNodes = 20000;
inline constexpr std::uint64_t kSandboxStateNodeBytes = 256;
std::uint64_t sandbox_state_bytes(cvc::app &app, const std::string &scope, std::uint64_t cap);

// Post `text` to the notification feed as `scope`'s refusal, once per scope and text.
void sandbox_notify(cvc::app &app, const std::string &scope, const std::string &text);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_SANDBOX_H
