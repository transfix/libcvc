/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_rasters.h — a sandboxed application's rasters, painted in its own process and shown in
// the shell (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d-5).
//
// The raster verbs (raster-open, -fill, -grid, -publish, -key, -close; stream_intrinsics.h) run in
// the sandbox process, not as calls: the shell offers them there as the process's own (the scope's
// "own" list, sandbox_own_verb), and the process binds them itself, keeping nothing of its rasters
// in state (raster_params::keep_in_state): its tree is the mount's replica. Each frame a raster
// publishes crosses to the shell as a picture, into a raster_relay at the token it has there
// (<root>.streams.<id>, as in process), so the shell's consumers (a live texture) find it as they
// find one painted in process.
//
// The protocol: control messages on the pipe's own @sandbox.<kind> paths, beside SH17c's
// (sandbox_programs.h). The sandbox process sends, in batches:
//   raster        {token, w, h}           a raster opened;
//   raster-frame  {token, bytes, more}    one of its frames (rgba8.patch, raster.h), in parts of at
//                                         most kSandboxRasterPart bytes: `more` while another part
//                                         of the same frame follows;
//   raster-closed {token}                 a raster closed;
//   raster-end    {}                      the batch's end.
// The shell answers each batch's end with raster-ack {}, and the next batch waits for it: at most
// one batch is on its way at once, so a program that publishes faster than the shell takes frames
// costs the shell nothing. A batch holds what was published since the last one, at most
// kSandboxRasterBatch bytes (a larger key frame goes alone). A raster whose frames could not all
// go (the subscription's ring of 8 lost some, or the batch was full) sends a key frame of its
// pixels as they are instead, at the next batch: the shell may see paint not yet published then,
// which the next frame sends anyway.
//
// The shell checks each message as if it came from the network (4's rule 2): a raster's token
// under the application's scope, its size (8192 a side, 40 MP, sandbox_buffer_caps()), at most
// kSandboxRastersMax at once, and its canvas against what is left of the mount's memory cap; a
// frame's parts against the most a frame of that raster takes, the frame as a whole by
// raster_relay::push. A refused message drops that raster or that frame, and says why; the rest go
// on. Its canvases count to the mount's memory (bytes()).

#ifndef CVC_ARIADNE_SANDBOX_RASTERS_H
#define CVC_ARIADNE_SANDBOX_RASTERS_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace cvc {
class app;
}
namespace cvc::state_exec {
class document_scope;
}

namespace cvc::ariadne {

constexpr std::size_t kSandboxRasterPart = std::size_t{1} << 20;   // a frame's part: 1 MiB
constexpr std::size_t kSandboxRasterBatch = std::size_t{16} << 20; // a batch: 16 MiB
constexpr std::size_t kSandboxRastersMax = 64;                     // open at once, an application's
inline constexpr const char *kSandboxRasterAck = "raster-ack";

// Whether `verb` is one a sandbox process binds itself (the raster verbs), not a call.
bool sandbox_own_verb(std::string_view verb);
// Whether `kind` is one of the raster messages the shell takes from a sandbox process.
bool sandbox_raster_kind(std::string_view kind);

// The sandbox process's side: the rasters its document holds, their frames sent to the shell.
// Host thread (the raster verbs run there), between program slices.
class SandboxRasterSender {
public:
  using Send = std::function<bool(const cvc::state_exec::value_t &msg)>;
  SandboxRasterSender(cvc::state_exec::document_scope &doc, Send send);
  ~SandboxRasterSender();
  SandboxRasterSender(const SandboxRasterSender &) = delete;
  SandboxRasterSender &operator=(const SandboxRasterSender &) = delete;

  // Sends a batch of what changed since the last one: the rasters opened and closed, and their
  // frames. Nothing while the last batch waits for its raster-ack.
  void send();
  // The shell's raster-ack: the next batch may go.
  void on_ack();

  struct Stats {
    std::uint64_t batches = 0, frames = 0, keys = 0, bytes = 0; // keys: of its pixels, after a loss
  };
  Stats stats() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_;
};

// The shell's side, one per application's process: a raster_relay for each raster it opened.
// Host thread.
class SandboxRasterRelays {
public:
  // `sub`: the application's scope; its rasters' tokens must be under it.
  SandboxRasterRelays(cvc::app &app, std::string sub);
  ~SandboxRasterRelays();
  SandboxRasterRelays(const SandboxRasterRelays &) = delete;
  SandboxRasterRelays &operator=(const SandboxRasterRelays &) = delete;

  // One raster message from its process (sandbox_raster_kind). False, with `why`, for one refused.
  bool take(const std::string &kind, const cvc::state_exec::value_t &msg, std::string &why);
  // Each frame: a key frame for each relay's new subscribers.
  void poll();
  // What is left of the mount's memory cap for another canvas (unset: no cap).
  void set_room(std::uint64_t bytes);

  std::uint64_t bytes() const; // its canvases'
  std::size_t count() const;   // rasters open
  struct Stats {
    std::uint64_t batches = 0, frames = 0, refused = 0;
    std::string last_refusal;
  };
  Stats stats() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_RASTERS_H
