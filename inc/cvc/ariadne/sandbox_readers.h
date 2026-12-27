/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_readers.h — a sandboxed mount's data decoded in its own process
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d).
//
// The shell fetches, the sandbox process decodes, the shell checks and keeps:
//   1. a request bound under a mount whose application runs in a process of its own carries the
//      mount's scope (DataSpec::process); the data store fetches and unpacks its files as for any
//      request, then hands them to the mount's SandboxDecodeRoute instead of a decoder;
//   2. the route offers each file's bytes (sandbox_buffers.h) and asks the process to decode them:
//      {k: "decode", as, uri, sandbox, files: [{path, buffer}]};
//   3. the process pulls the files and runs the same decoder on them, on a thread of its own, into
//      a node of an app of its own; it offers each output that holds data as a typed buffer (its
//      codec's bytes) and the outputs' names and values as one CBOR list, and replies
//      {state, buffers} (or {error}, the decoder's own words);
//   4. the route pulls the list, then each buffer, each refused by name past what it may take (the
//      kind's caps, sandbox_buffer_caps, and what is left of the mount's memory cap) before any
//      chunk is asked for, and checked whole by its codec before it is decoded; then the outputs
//      are written under the store node as the decoder would have written them, and
//      {k: "decode.done"} lets the process drop what it offered.
// The decoders that parse nothing (files, bytes, text) still run in the shell.
//
// A picture a widget in the mount shows (SH17d-4a) goes the same way: the image cache fetches it
// and hands its bytes to the mount's route (ImageCache::set_decode_route), which offers them and
// asks {k: "picture", buffer, max_px, max_side, max_pixels, max_bytes}; the process decodes them
// as the cache would (media::decode_picture) and replies {frames, delays}, each frame a
// cvc.image.v1 buffer; the route pulls each, refused past the long side asked for, the kind's caps
// and what is left of the memory cap, and the cache checks the whole again and fits it here.
//
// A picture another document names, shown before that document runs anywhere (an application's
// meta.icons in the Launcher and the Apps menu, SH17d-4b), goes to the shell's decode-only process
// (SandboxDecodeOnly): a short-lived `ari-sandbox --decode`, which takes the readers' kinds alone,
// opens no application and runs no program.
//
// The outputs list: a CBOR array of [path, value, buffer, held] entries: `path` an output's name
// under the store node ("volume", "json.a.0"), its value, the index of its buffer in the reply's
// `buffers` (-1: none), and how the decoder held its data (1: a shared_ptr<const T>, as the
// built-ins do; 0: a T).
#ifndef CVC_ARIADNE_SANDBOX_READERS_H
#define CVC_ARIADNE_SANDBOX_READERS_H

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/sandbox_buffers.h>
#include <cvc/ariadne/sandbox_process.h> // SandboxOptions (SandboxDecodeOnly)
#include <cvc/ariadne/scene_geometry.h>  // SceneSourceAsk (scene_source)
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class SandboxProcess;

// How long the shell waits for a decode's reply, in seconds.
inline constexpr double kSandboxDecodeWait = 120.0;
// The most files one decode sends, and typed buffers its reply names.
inline constexpr std::size_t kSandboxDecodeFiles = 4096;
inline constexpr std::size_t kSandboxDecodeBuffers = 256;
// The most bytes of the outputs list (its names and values) a reply may offer.
inline constexpr std::uint64_t kSandboxDecodeStateMax = std::uint64_t{16} << 20;
// The capability a sandbox process names in its Hello when it decodes, and when it decodes
// pictures.
inline constexpr const char *kSandboxReadersCapability = "readers";
inline constexpr const char *kSandboxPicturesCapability = "pictures";
// The most frames a picture's reply names (decode_image_animation's).
inline constexpr std::size_t kSandboxPictureFrames = 512;
// SH17d-4b the capability ari-sandbox names in its Hello when it was started decode-only
// (--decode), the application id it is started with, and how long it stays with no picture to
// decode, in seconds.
inline constexpr const char *kSandboxDecodeOnlyCapability = "decode-only";
inline constexpr const char *kSandboxDecodeOnlyApp = "decode";
inline constexpr double kSandboxDecodeOnlyIdle = 10.0;

// The control kinds the readers take from the shell: decode, picture and decode.done.
bool sandbox_readers_kind(const std::string &kind);

// What a route has done: decodes asked for (data and pictures), ended well, failed (the process's
// error included), the pictures of those that ended well, and the bytes of the buffers it took.
struct SandboxDecodeStats {
  std::uint64_t asked = 0, decoded = 0, failed = 0, pictures = 0, bytes = 0;
};

// The shell's end, one per mount whose application runs in a process. Thread-safe.
class SandboxDecodeRoute {
public:
  SandboxDecodeRoute();
  ~SandboxDecodeRoute();
  SandboxDecodeRoute(const SandboxDecodeRoute &) = delete;
  SandboxDecodeRoute &operator=(const SandboxDecodeRoute &) = delete;

  // The mount's process now (null: it stopped). What it offered goes; a decode in progress with
  // the last one fails.
  void set_process(const std::shared_ptr<SandboxProcess> &process);
  // What the mount may still take: its memory cap less what it holds (UINT64_MAX: no cap). A
  // buffer past it is refused, naming the bytes, before any chunk is asked for.
  void set_room(std::uint64_t bytes);
  std::uint64_t room() const;
  // What the store holds of what this route's process decoded (the decoded objects' bytes, as
  // their codecs count them), for the mount's memory: each store node's last decode.
  std::uint64_t held_bytes() const;
  SandboxDecodeStats stats() const;
  // The buffers it offers its process's files with, which answer that process's chunk requests
  // (null while it has no process): SH17d-7b's players offer their media with them.
  std::shared_ptr<SandboxBuffers> buffers() const;

  // A DataDecodeRoute's work: `spec`'s files decoded in the process, and what writes the outputs
  // under the store node. Throws std::runtime_error saying why: no process, its process stopped or
  // did not answer, the decoder's own error, or what was refused of its reply.
  DataDecoder decode(const DataSpec &spec, const std::vector<cvc::archive::file> &files);

  // As the data store takes it (DataStore::set_decode_route), holding the route weakly: once it
  // has gone, a load fails as for no process.
  static DataDecodeRoute route_of(const std::shared_ptr<SandboxDecodeRoute> &route);

  // A picture's bytes decoded in the process as the image cache would decode them here: its
  // frames, each pulled past no cap (the long side asked for, sandbox_buffer_caps, what is left of
  // the memory cap), or the error saying why not, in the same words as decode(). Never throws.
  media::PictureDecoded picture(std::shared_ptr<const std::string> bytes,
                                const media::PictureAsk &ask);
  // As the image cache takes it (ImageCache::set_decode_route), holding the route weakly.
  static media::PictureRoute picture_route_of(const std::shared_ptr<SandboxDecodeRoute> &route);

  // SH17d-6 a file a scene node's key names (its source:, its sdf: mesh, its material: texture, its
  // heightfield's DEM) decoded in the process: a mesh, a volume, a molecule's surface, a model or a
  // DEM's samples by its data decoder (decode(), as one file), contour_lab's contours with the
  // files beside it (SceneSourceAsk::beside), its object pulled and checked as decode() checks it;
  // a picture as picture() decodes one, at the full size its caps allow. What it holds counts
  // toward held_bytes(), by the node, key and kind. Throws std::runtime_error in the same words as
  // decode().
  SceneSourceDecoded scene_source(cvc::app &app, const SceneSourceAsk &ask);
  // As the scene readers take it (set_scene_source_route), holding the route weakly.
  static SceneSourceRoute scene_route_of(const std::shared_ptr<SandboxDecodeRoute> &route);

  struct Impl;

private:
  std::shared_ptr<Impl> m_;
};

// SH17d-4b (4.6) the shell's decode-only process: the pictures another document names, shown
// before that document runs anywhere (an application's meta.icons, in the Launcher and the Apps
// menu), decoded in a short-lived `ari-sandbox --decode` that opens no application and runs no
// program. Its launcher is its own, with the shell's options and --decode, so it takes none of the
// slots the user's limit counts. Started at the first picture and waited for (its Hello), then
// closed once no picture has been asked for `idle_seconds`; one that stopped (a crash) is started
// again at the next picture. Thread-safe.
class SandboxDecodeOnly {
public:
  explicit SandboxDecodeOnly(SandboxOptions options, double idle_seconds = kSandboxDecodeOnlyIdle);
  ~SandboxDecodeOnly();
  SandboxDecodeOnly(const SandboxDecodeOnly &) = delete;
  SandboxDecodeOnly &operator=(const SandboxDecodeOnly &) = delete;

  // As SandboxDecodeRoute::picture, its process started first when none runs. One that does not
  // start, or whose Hello names no decode-only, fails the picture saying so. Never throws.
  media::PictureDecoded picture(std::shared_ptr<const std::string> bytes,
                                const media::PictureAsk &ask);
  // As the image cache takes it (ImageCache::set_apart_route), holding it weakly.
  static media::PictureRoute picture_route_of(const std::shared_ptr<SandboxDecodeOnly> &d);
  // Its process closed once no picture is in progress and none has been asked for its idle time,
  // or forgotten once it stopped on its own: the shell calls it each frame.
  void close_idle();
  // Its process now (null while none runs), how many it has started, and what its route did.
  std::shared_ptr<SandboxProcess> process() const;
  int started() const;
  SandboxDecodeStats stats() const;

  struct Impl;

private:
  std::shared_ptr<Impl> m_;
};

// The longest params (DataSpec::params, JSON) one decode sends: SH17d-6c a molecule surface's, or
// contour_lab's read params.
inline constexpr std::size_t kSandboxDecodeParams = 4096;

// The sandbox process's end, made as it starts. Its decoders run in an app of its own, never the
// replica's, on a thread per decode. Thread-safe. Besides the built-in decoders, its app has
// SH17d-6c's molecule_surface: a molecule file's surface as a mesh, at `geometry`
// (molecule_surface_from_bytes, with DataSpec::params' molecule_surface_params_from_json), which
// the shell asks for a scene source's molecule (SandboxDecodeRoute::scene_source); SH17d-6d's
// model, a scene node's model for its clips, at `model` (scene_model_from_bytes, a cvc.model.v1
// buffer), and dem, a heightfield's DEM as its samples, at `volume` (dem_from_bytes); and
// contour_stack, contour_lab's contours read from memory (cvc::read_contours_from_memory, with
// DataSpec::params' contour_read_params_from_json) from its files, at `contours`.
class SandboxReaders {
public:
  using Send = std::function<bool(const cvc::state_exec::value_t &msg)>;
  // `send` sends a control message to the shell (a decode's reply); `fetch` asks the shell for a
  // chunk (state_transport_pipe::fetch_chunk).
  SandboxReaders(Send send, SandboxBuffers::Fetch fetch);
  ~SandboxReaders();
  SandboxReaders(const SandboxReaders &) = delete;
  SandboxReaders &operator=(const SandboxReaders &) = delete;

  // The app its decoders run in: the built-in ones, and any a test registers.
  cvc::app &app();
  // The chunk named `digest` of what it offers (state_transport_pipe::set_chunk_source).
  bool chunk(const std::string &digest, std::vector<unsigned char> &out);
  // decode, picture and decode.done: false, with why, for a malformed one (the pipe then closes).
  // A decode or a picture runs on a thread of its own and replies when it is done.
  bool on_control(const std::string &kind, const cvc::state_exec::value_t &msg, std::string &why);
  // How many decodes are running now.
  std::size_t running() const;
  // Test only: each typed buffer's bytes, before they are offered (a forged header, say).
  void set_tamper(std::function<void(const std::string &type, std::string &bytes)> tamper);

  struct Impl;

private:
  std::shared_ptr<Impl> m_;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_SANDBOX_READERS_H
