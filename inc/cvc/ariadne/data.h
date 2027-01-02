/*
  Copyright 2026 The University of Texas at Austin
  This file is part of libcvc.
  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
#ifndef CVC_ARIADNE_DATA_H
#define CVC_ARIADNE_DATA_H
// Ariadne data (docs/ARIADNE.md §5.17, docs/roadmap/ARIADNE_DATA_ROADMAP.md): a document's
// datasets, named by URI in its `data:` block, loaded off the frame thread into one shared place in
// the state tree.
//
//   data:
//     city:
//       uri: cvcpkg://cy-pca/scene-austin-south-small   # file, https, cvcpkg, state, ...
//       path: share/cvc-scenes/austin_south             # the part of the archive to keep
//       as: city_bundle                                 # the decoder
//
// The store is the app root's `data` subtree, one node per request (DataSpec), keyed by what was
// asked for, so a request made twice is loaded once:
//
//   data.<key>              value: the status (idle, fetching, unpacking, decoding, ready, error)
//     status error progress bytes sha256 uri canonical as
//     rev                   bumped each time a load completes: the leaf a watcher polls
//     files                 value: the file count; files.<i>: value its path, data() its bytes
//     ...                   what the decoder wrote (city_bundle: world, terrain, buildings, bounds)
//
// A document's `data.<name>` is a transparent link to its request's node, so a widget binds
// `data.city.status`, a program reads `(state-get "data.city.rev")` and a host asks for
// `<prefix>.data.city`, and all of them reach the same node. Bytes and decoded objects sit on the
// nodes' data() behind shared_ptrs (DataBytes, std::shared_ptr<const T>), so a reader copies a
// pointer, never the payload.
//
// Sources: a file or directory (relative to the document), https:// (the host's network, as
// enable_net set it), cvcpkg://ORG/NAME[@VERSION] (a cvcpkg data package: the registry's newest
// noarch build, its archive checked against the registry's sha256 and kept in a local cache),
// state://PATH?data, and any scheme with a registered URI handler. Archives (tar, gzip or zstd
// tar, zip) are unpacked in memory (cvc/utility/archive.h).
//
// A dataset can be made instead of fetched (data-generate, ARIADNE_WORLDS section 18.8): a
// generator makes its files from params, and they are decoded as a fetched one's are. The
// built-in generated_world makes a world (cvc::world::generate_world) and writes it as a version 2
// city bundle, so a generated world is the same kind of dataset as a loaded city:
//
//   data:
//     world:
//       generate: generated_world
//       params: { seed: 7, half_m: 1000, preset: 1 }
//
// Saving is the app's too (data_save, a program's (data-save PATH FILE [AS])): what a state key's
// data channel holds, encoded by an encoder (register_data_encoder; the built-ins write a volume,
// point classes, a volume grid session and bytes) and written beside the document, or in a
// browser downloaded. So a node that edits data in memory (a volume_grid's point classes) reads
// and writes no file itself: the app loads its data onto the tree, and saves it from there.
#include <boost/any.hpp>
#include <cstddef>
#include <cstdint>
#include <cvc/utility/archive.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cvc {
class app;
class state;
namespace net {
class NetPolicy;
}
namespace ariadne {

class FileSource; // files.h: a file the user picked

// One entry of a data: block, or one (data-load ...) call.
struct DataSpec {
  std::string name;  // the document's name for it: <prefix>.data.<name>
  std::string uri;   // where it comes from
  std::string path;  // a directory inside the archive or directory: only its files, it stripped
  std::string as;    // the decoder; empty: files for an archive or directory, else by extension
  bool lazy = false; // load: lazy: bound now, loaded when something asks for it
  std::string base;  // the document's directory, which a relative file uri is relative to
  // A dataset made, not fetched: the generator (register_data_generator) and its params, a JSON
  // object. Its files decode as city_bundle unless `as` says otherwise. `uri` may then name the
  // dataset, for one its owner remakes in place (a generated_world node's: DataStore::put);
  // without one the params name it. Either way `base` is part of it too (the generator resolves
  // the params' relative paths there), so the same params share one dataset only from one
  // directory, however its path is spelled.
  std::string generate;
  std::string params;
  // `uri: { arg: <name> }` (docs/roadmap/ARIADNE_SHELL.md 4.1): the uri is the document's argument
  // <name> (its args: block, doc_args.h), filled in once its command line is parsed: by the host
  // for the outermost document, a relative path relative to the working directory; by the loader
  // for a mounted one (4.6), a relative path where it was written (the argv's in the directory of
  // the document that passes it, a default in the fragment's own). Empty: `uri` as written.
  std::string uri_arg;
  // A sandboxed document's request (docs/roadmap/ARIADNE_SHELL.md 4.12, sandbox.h): its principal,
  // which the Runtime fills in as it binds the mount's data; "" for a trusted one. What is fetched
  // is checked again before a decoder sees it (sandbox_fetched_refusal: no archive is unpacked, and
  // each file's name, a redirect's included, is on the list for the decoder), and a model is read
  // as a stranger's (model_read_options::untrusted). It is part of the request, so a sandboxed load
  // shares no store node with a trusted one.
  std::string sandbox;
  // SH17d (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) the scope of the sandbox process that decodes
  // it: a mount whose application runs in a process of its own (DataStore::set_decode_route). bind
  // fills it in for a request made under that scope; "" decodes here. It is part of the request,
  // so what a process decoded is kept apart for its mount, and no other request shares it.
  std::string process;
  // A file the user picked ((data-open NAME FILE), docs/ARIADNE.md §5.17): read in place of `uri`,
  // which only names it ("picked:N/<name>", never its path), a slice at a time. Natively, and on a
  // build's worker thread, each slice is waited for; in a browser build without threads the page's
  // File answers each later, and the next is asked from there. Its name picks the decoder, as a
  // fetched file's does. A reload reads it again (a file on disk that changed size since it was
  // picked fails, as http-upload's does).
  std::shared_ptr<FileSource> file;
  // ACV-5 coverage (doc_coverage.h): the data: entry's element, which the store counts as realized
  // when its load ends, ready or failed; 0 (coverage off, or not from a document) counts nothing.
  // Not part of the request.
  std::uint32_t origin = 0;
};

// A file's bytes, as a store node holds them.
using DataBytes = std::shared_ptr<const std::string>;

// The state tree's root for the store.
inline constexpr const char *kDataRoot = "data";

// What a decoder gets: the request, its files (`path:` already stripped) and where to write.
struct DataDecode {
  cvc::app &app;
  const DataSpec &spec;
  std::string node; // the store node, "data.<key>": write the outputs under it
  const std::vector<cvc::archive::file> &files;

  // The file at `path` (as in files), or null.
  DataBytes file(const std::string &path) const;
  // The first file whose name (the last path component) is `name`, or null.
  const cvc::archive::file *find(const std::string &name) const;
  // The output node `child` under node (made when absent).
  cvc::state &out(const std::string &child) const;
};
using DataDecoder = std::function<void(DataDecode &)>;

// Register (or replace) `app`'s decoder named `as` (an empty decoder removes it). Every app
// starts with the built-ins: files, bytes, text, json, mesh, heightfield, volume, city_bundle,
// point_classes (a .vgr's classes, cvc/volume/point_classes.h, at `classes`), nav_runs (a
// cvc::nav::run_collection from a cvc.nav.runs/1 index and the files it names, at `runs`),
// volume_grid_session (a volume grid session's JSON, cvc/volume/volume_grid.h, at `session`),
// contours (a cvc::contour_stack, cvc/geometry/contours.h, at `contours`: .ser, .contour, .cvcc and
// the other formats the app reads; a .ser's section files come from its archive or the page's
// preload), molecule (a cvc::mol::molecule, cvc/mol/molecule.h, at `molecule`: .pdb, .ent, .pqr
// and .xyzr, and any other format the app's molecule handlers read), f2d (F2Dock's input, a
// cvc::mol::f2d_molecule, cvc/mol/f2d_io.h, at `f2d`: .f2d), f2d_points (TexMol's points file, a
// cvc::mol::f2d_points, at `points`; named by as: alone, since .xyz is other software's too),
// dock_results (a docking run's poses, a cvc::mol::dock_results, cvc/mol/dock_io.h, at `poses`:
// .out, and a <name>_out.txt by as: alone) and dock_input (a run's parameters and the files it
// names, a cvc::mol::dock_input, at `input`: .inp).
// Thread-safe; a decoder runs on a load's worker thread and throws std::exception to fail the
// load. Another app's documents don't see it.
void register_data_decoder(cvc::app &app, const std::string &as, DataDecoder decoder);

// How many times `app`'s built-in decoders have written a file to a temporary directory, for a
// reader that takes only a path. The built-in formats' readers read from memory (a sandbox process
// may open no file: docs/roadmap/ARIADNE_SHELL_SH17.md 4.6), so this counts the files of formats
// that only a handler an application added reads (a molecule or F2D format, say). Thread-safe.
std::uint64_t data_decode_spills(cvc::app &app);
bool has_data_decoder(cvc::app &app, const std::string &as);

// Runs `app`'s decoder spec.as on `files`, writing its outputs under the state node `node` (made
// when absent), as a load's decoding does but with no store: what a sandbox process does for the
// shell (SH17d, sandbox_readers.h). Throws std::exception as the decoder does, or for no decoder
// of that name.
void run_data_decoder(cvc::app &app, const DataSpec &spec, const std::string &node,
                      const std::vector<cvc::archive::file> &files);

// The decoders that parse nothing (files, bytes, text): a request whose decoder is one of these is
// decoded here even when its process would decode it.
bool data_decoder_parses(const std::string &as);

// SH17d where a request with a process decodes (DataSpec::process): given the request (its `as`
// filled in) and its files, on the load's worker thread and holding nothing of the store's, it
// returns what writes the outputs, which the store runs as a decoder (holding the app). Throws
// std::exception, saying why, to fail the load.
using DataDecodeRoute =
    std::function<DataDecoder(const DataSpec &spec, const std::vector<cvc::archive::file> &files)>;
std::vector<std::string> data_decoders(cvc::app &app);

// What a request with `generate:` runs in place of a fetch: it makes the dataset's files from
// d.spec.params (a version 2 city bundle's, for city_bundle), on the load's worker thread and
// holding the app as a decoder does, and may write outputs of its own under d.node (d.out), beside
// the decoder's. d.files is empty, but for real_place, whose first step fetches them as a uri's
// are fetched. A generator that makes no files and names no `as:` has written
// its outputs itself, and no decoder runs (cvcGL's sdf: a mesh's signed distance field, as
// `volume`). Throws std::exception to fail the load. Every app starts with
// generated_world (scene_generated_world.h: the world as a version 2 bundle, and the world itself
// as `generated`) and real_place (real_place_dataset.h: a real place, fetched from public data and
// built as a version 2 bundle). Thread-safe, per app, as the decoders are.
using DataGenerator = std::function<std::vector<cvc::archive::file>(DataDecode &)>;
void register_data_generator(cvc::app &app, const std::string &name, DataGenerator generator);
bool has_data_generator(cvc::app &app, const std::string &name);
std::vector<std::string> data_generators(cvc::app &app);

// What an encoder gets: the payload to write (a state node's data()) and the file it is for, whose
// extension names the format where an encoder writes several (.rawiv, .mrc, ...).
struct DataEncode {
  cvc::app &app;
  const boost::any &payload;
  std::string file;
};
// The file's bytes. Throws std::exception (saying why) when it can't encode the payload.
using DataEncoder = std::function<std::string(const DataEncode &)>;

// Register (or replace) `app`'s encoder named `as` (an empty encoder removes it). Every app starts
// with: bytes (DataBytes or a std::string), volume (a cvc::volume, in any format libcvc writes, by
// the file's extension; or a std::vector<cvc::volume> as one file's variables, in a format that
// holds several, such as .rawv), mesh (a cvc::geometry in any format libcvc writes, by the file's
// extension: .off, .ply, .raw, ...), point_classes (cvc::point_classes as .vgr),
// volume_grid_session (its JSON), contours (a cvc::contour_stack in a one-file format: .cvcc,
// .contour or .pcd), molecule (a cvc::mol::molecule as .pdb, .ent, .pqr or .xyzr, by the file's
// extension), f2d (a cvc::mol::f2d_molecule as .f2d), f2d_points (a cvc::mol::f2d_points as
// TexMol's points file), dock_results (a cvc::mol::dock_results as F2Dock's pose table) and
// dock_input (a cvc::mol::dock_input as F2Dock's .inp). Each takes the payload as a
// std::shared_ptr<const T>, a std::shared_ptr<T> or a T. Thread-safe and per app, as the decoders
// are.
void register_data_encoder(cvc::app &app, const std::string &as, DataEncoder encoder);
bool has_data_encoder(cvc::app &app, const std::string &as);
std::vector<std::string> data_encoders(cvc::app &app);

// The built-in encoder a payload takes when no `as` names one (by its type), or "".
std::string default_data_encoder(const boost::any &payload);

// What data_save writes: the bytes of `file` (its name picks a format by extension, and is all that
// is read of it), for a host that puts them somewhere itself, a place the user picked
// (FileTarget, files.h). Throws as data_save does.
std::string data_encode(cvc::app &app, const std::string &path, const std::string &file,
                        const std::string &as = std::string());

// Save what the state node at `path` (an absolute state path, followed through links) holds on its
// data channel as `file`, through the encoder `as` (empty: default_data_encoder). A relative file
// is the document's directory's (`base`; empty, the working directory's). A document whose
// directory is a URL (an https:// one) writes no file. In a browser the file downloads under its
// name instead. Throws std::runtime_error saying why: nothing at `path`, no encoder, the encoder's
// own error, or the file not written.
void data_save(cvc::app &app, const std::string &path, const std::string &file,
               const std::string &as = std::string(), const std::string &base = std::string());

// Save a whole dataset as its files (ARIADNE_WORLDS section 18.8, GB4: the terrain lab's Save): the
// files the store holds for the dataset at `path` (a store path or a document's link to one), each
// at its path, as a directory `target` (made when absent), or one zip (archive::pack_zip) when
// `target` ends in .zip. A relative target is the document's directory's (`base`), as for
// data_save, and a document whose directory is a URL saves nothing. In a browser it is always a
// zip, downloaded under target's name (.zip added when it has none). A world's bundle saved this
// way loads again as `data: { <name>: { uri: <target>, as: city_bundle } }`, the same world.
//
// With `exports`, a world's files for other software go in too, under export/
// (world::city_bundle_exports: the terrain as a glb, a 16-bit height map and its JSON), made from
// the dataset's `world` and `water_level`.
struct DataSaveOptions {
  bool exports = false;
};
struct DataSaved {
  std::string where;       // the directory or zip written, or in a browser the download's name
  std::size_t files = 0;   // how many files
  std::uint64_t bytes = 0; // their bytes, before any compression
};
// Throws std::runtime_error saying why: no dataset at `path`, one with no files (not loaded yet,
// or made by a build that writes no bundle), exports asked of a dataset with no world, the
// document not local, or a write failing.
DataSaved data_save_files(cvc::app &app, const std::string &path, const std::string &target,
                          const std::string &base = std::string(),
                          const DataSaveOptions &options = {});

// The store key of a request: a slug of its source and a hash of the request (uri, path, as; a
// made one's generator, params or uri, as and base) and of its sandbox and process, when it has
// them.
std::string data_key(const DataSpec &spec);

// The local cache of downloaded archives, by hash: CVC_DATA_CACHE, else the user's cache directory
// (%LOCALAPPDATA%\cvc\data, ~/Library/Caches/cvc/data, $XDG_CACHE_HOME/cvc/data or
// ~/.cache/cvc/data). Empty where there is none (a browser): downloads are not kept.
std::string data_cache_dir();

// How DataStore::wait passes the time between its looks at a dataset's status.
enum class DataWait {
  sleep, // the calling thread sleeps
  yield, // on a browser's main thread, in a module linked with -sJSPI or -sASYNCIFY, the page
         // runs (emscripten_sleep); anywhere else, as sleep
};

// The app's data store: the one load per request, the workers doing them, and the links that
// name them. Shared by every document and host in the app, and kept as long as the app is: when
// the app's state tree goes, the store stops (a load still running writes nothing more) and goes.
class DataStore {
public:
  static std::shared_ptr<DataStore> of(cvc::app &app);
  ~DataStore();
  DataStore(const DataStore &) = delete;
  DataStore &operator=(const DataStore &) = delete;

  // Start loading `spec` unless it is loading or loaded (`reload` loads it again): returns its
  // store node's path, "data.<key>". Never throws: a failure is the node's status and error.
  std::string load(const DataSpec &spec, bool reload = false);

  // A document's entry: <prefix>.data.<name> becomes a transparent link to `spec`'s store node,
  // which is loaded now unless spec.lazy. Returns the store path.
  std::string bind(const std::string &prefix, const DataSpec &spec);

  // §12 a mounted document's directory, which a relative URI its programs load (data-load,
  // data-generate) resolves against, as its data: block's do: `dir` for the programs whose scope
  // is `scope` (the mount's absolute sub-prefix) or under it. The Runtime records a mount's as it
  // opens; "" forgets it. base_of: the directory recorded for `scope` or the innermost scope over
  // it, "" when none is (the document's own programs: its directory is its host's to say).
  void set_base(const std::string &scope, std::string dir);
  std::string base_of(const std::string &scope) const;

  // SH17d the requests bound under `scope` (a mount's absolute sub-prefix) or below it decode
  // through `route`, in the scope's sandbox process: bind sets their DataSpec::process to `scope`.
  // The Runtime sets one as a mount's process starts; an empty route forgets it, and a request
  // whose process has no route fails ("its sandbox process is not running"). Thread-safe.
  void set_decode_route(const std::string &scope, DataDecodeRoute route);

  // A dataset its owner has already made (a generated_world node's world, as its bundle's files):
  // `also` first (outputs of the owner's own, such as the made world), then `files` decoded as a
  // load of `spec` would decode them, now and on this thread; then <prefix>.data.<spec.name>
  // links to it. Put again under the same request, it replaces the outputs and its rev goes up.
  // With no files only `also` writes (a build with no glb writer puts the world as it was made).
  // reload() makes it again from spec's generator. Returns the store path; throws what the
  // decoder throws, leaving the node in error.
  std::string put(const std::string &prefix, const DataSpec &spec,
                  std::vector<cvc::archive::file> files, const DataDecoder &also = nullptr);

  // A new dataset held in memory, with no source ((data-new NAME), docs/ARIADNE.md §5.17): a store
  // node of its own each call ("data.new-<name>-<n>"), ready at once with rev 1 and no outputs,
  // which a program then puts there (set_output: a tool's result as a dataset of its own). Then
  // <prefix>.data.<name> links to it, leaving any dataset it named before. Nothing reloads it
  // (reload() returns ""), and no request shares it. Returns the store path; throws
  // std::invalid_argument when `name` is not one state key.
  std::string make(const std::string &prefix, const std::string &name);

  // (data-close NAME): <prefix>.data.<name> is no longer a dataset of that document. When the
  // dataset is the program's own, one make() made or a file the user picked (data-open), and no
  // other entry this store linked names it, its store node goes too, outputs and all, once it is
  // ready or failed (a picked file still being read is left to finish). A dataset loaded from a
  // URI stays in the store, which other documents and hosts share by its path. Returns false when
  // the entry named no dataset; throws std::invalid_argument when `name` is not one state key.
  bool close(const std::string &prefix, const std::string &name);

  // The store node a path names: the store path itself, or a document's link to one. "" when the
  // path is neither.
  std::string resolve(const std::string &path) const;

  // SH17d-9 the entries this store linked under `scope` (a mount's absolute sub-prefix), as bind,
  // put, make and data-open linked them and close has not forgotten, each with the store node it
  // links to (data.<key>), by entry. As the store remembers them: a caller checks the tree.
  std::map<std::string, std::string> entries_under(const std::string &scope) const;

  // Put `payload` as the output `item` of the dataset `path` names (a store path or a document's
  // link to one), as a decoder writes its outputs, and raise its rev, so every node viewing the
  // dataset follows it: a filter's volume put back where the scene shows it. A write to
  // <prefix>.data.<name>.<item> through the document's link makes a node under the link instead;
  // this reaches the store node. `item` is one word, and not one of the store's own keys (status,
  // error, progress, bytes, sha256, uri, canonical, as, size, rev, files). Reloading the dataset
  // makes its outputs again from its source. Returns the store path; throws std::invalid_argument
  // naming the problem (no dataset there, a bad item, an empty payload).
  std::string set_output(const std::string &path, const std::string &item,
                         const boost::any &payload);

  // Load `path`'s request if it was bound lazily and is not loaded yet.
  void touch(const std::string &path);

  // Load `path`'s request again (a changed file, a newer package): its rev goes up when it is
  // done. Returns the store path, or "" when `path` names no request this store has seen.
  std::string reload(const std::string &path);

  // Wait until the node at `path` (a store path or a link to one) is ready or failed, at most
  // `timeout_seconds` (negative: as long as it takes). True when it is ready.
  //
  // On a browser's main thread a wait that sleeps (DataWait::sleep) can wait for nothing:
  //  - A threaded build (-pthread) runs each load on a std::thread. When the pthread pool
  //    (-sPTHREAD_POOL_SIZE) has no Worker free, the thread needs a new Worker, and the browser
  //    starts one only after main returns to its event loop. So the load never starts, and the
  //    wait runs to its timeout (CVC-DBG/cvcdbg#341: demo3's own threads held the whole pool).
  //  - A build without threads reads a picked file (DataSpec::file) on the page's event loop, so
  //    the wait returns false at once while the file is unread.
  // DataWait::yield lets the page run between looks instead, which needs the module linked with
  // -sJSPI or -sASYNCIFY (without either it sleeps). Under JSPI the module suspends there, which
  // works only with no JS frame between the export the page called and the wait: a wait reached
  // from main(), or a loop main runs, can yield; one reached from a callback the page makes (a DOM
  // or SDL event, an emscripten_set_main_loop frame) throws SuspendError. Under Asyncify the stack
  // unwinds instead, and the same rule holds (and, under -sASYNCIFY_IGNORE_INDIRECT, no indirect
  // call between). So the caller says when its stack can yield. A host whose wait runs in such a
  // callback polls data_status() from one frame to the next instead of waiting.
  bool wait(const std::string &path, double timeout_seconds = -1.0, DataWait how = DataWait::sleep);

  // Whether a load is running now (a worker that has not finished): what a host's settle waits
  // for besides its requests (AppRuntime::idle), so a snapshot shows a dataset that was loading.
  bool loading() const;

  // The network for https:// and cvcpkg:// sources. By default the host's (enable_net); a host
  // that vouches for its documents, or a test, sets one here (null: every origin).
  void set_network(std::shared_ptr<const cvc::net::NetPolicy> policy);

  // Stop: loads still running end without writing anything more, and their workers are left to
  // finish on their own.
  void shutdown();

  struct Impl;

private:
  explicit DataStore(cvc::app &app);
  std::shared_ptr<Impl> impl_;
};

// Readers for hosts. The bytes of the file `file_path` of the store node (or link) at `path`, or
// null; the paths of its files; and the status.
DataBytes data_file(cvc::app &app, const std::string &path, const std::string &file_path);
std::vector<std::string> data_files(cvc::app &app, const std::string &path);
std::string data_status(cvc::app &app, const std::string &path);

// Whether `name` is one of a store node's own keys (status, error, progress, bytes, sha256, uri,
// canonical, as, size, rev, files), not an output a decoder or data-put wrote beside them.
bool data_store_key(const std::string &name);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_DATA_H
