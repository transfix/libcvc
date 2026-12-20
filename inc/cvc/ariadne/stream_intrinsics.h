/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_STREAM_INTRINSICS_H__
#define __CVC_ARIADNE_STREAM_INTRINSICS_H__

// Ariadne DSL surface for cvc::ariadne::stream (roadmap STATE_BINARY_STREAMING.md Phase 2,
// PR6 core). Opt-in, exactly like register_net_intrinsics: a host/test calls
// register_stream_intrinsics(app) to add the program-lane verbs:
//
//   (stream-open OPTS)   OPTS = dict { "id" "codec" … [sizing/heartbeat] }. A VIDEO stream for a
//                        raster codec ("rgba8"/"rgb8"/"graya8"/"gray8") takes "w"/"h"; an AUDIO
//                        stream (codec "f32", interleaved float PCM) takes "rate"/"ch" and an
//                        optional "frames_per_chunk" (default 1024) instead. Scoped to the calling
//                        document (ictx.root_path), returns a handle dict
//                        { "ok" "id" "token" "seq_channel" "evt_channel" } (or
//                        { "ok" #f "error" } on failure).
//   (stream-info H)      H = the handle dict or its "token" string. Returns a dict
//                        { "ok" "live" "id" "token" "seq_channel" "evt_channel"
//                          "published" "subscribers" } for a live stream.
//   (stream-close H)     Closes + drops the stream. Returns { "ok" #t/#f }.
//
// The same call registers the raster verbs (cvc/ariadne/stream/raster.h; docs/ARIADNE.md §5.4,
// "Live textures"), owned by the calling document as its streams are:
//   (raster-open OPTS)   OPTS = (dict "id" ... "w" ... "h" ... ["key_every" n] ["subscribers" n]
//                        ["mirror" path]); the mirror resolves as a bind does. Returns
//                        { "ok" "id" "token" "mirror" "w" "h" }, the one already open on that
//                        token when there is one.
//   (raster-fill R RECT RGBA), (raster-grid R RECT VALUES [OPTS]) paint (RECT = (list x y w h));
//   (raster-publish R) sends what was painted (returns the frame's number, 0 for none);
//   (raster-key R) sends a key frame; (raster-close R).
// bind_raster_intrinsics binds the raster verbs alone into a program's environment. A sandbox
// process binds them so, keeping nothing of its rasters in state (raster_params::keep_in_state):
// its tree is its mount's replica, and its rasters' frames go to the shell as pictures
// (ARIADNE_SHELL_SH17.md SH17d-5, sandbox_rasters.h). There `mirror` is refused.
//
// OWNERSHIP (PR6-core model B): the opened stream is owned by the CALLING DOCUMENT's
// se::document_scope (reached via ictx.document), keyed by its canonical token — NOT a
// process-static table keyed by app*. It lives until (stream-close) or document teardown:
// when the Runtime tears down it clear()s the scope, closing any stream the author left
// open while the app and its state tree are still alive (the non-singleton lifetime the
// app*-keyed table could not give). Opening requires a document scope, so the verbs run
// on the action/resident lanes (ictx.document is installed there), not the load-time
// init: lane (which fails cleanly). A stream opened here has NO producer (device capture
// is Phase 3); a producer is attached separately and must be stopped before (stream-close).
//
// An application that runs in a process of its own (ARIADNE_SHELL_SH17.md SH17d-7c) calls these
// verbs as granted host verbs: they run in the shell, at its scope, where its producers and
// consumers are (a camera, a microphone, a speaker, a call's link), and its streams are the
// shell's. They keep no descriptor (stream_registry::set_process_scope), so nothing of them crosses
// into its process's tree; (stream-open) bounds what it opens (kSandboxStreamsMax,
// kSandboxStreamBytes, the sandbox's picture caps); and they close when it quits, its process
// stops or its mount closes (close_scope_streams).

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace state_exec {
class async_scheduler;
class document_scope;
struct environment;
struct intrinsics_context;
} // namespace state_exec
namespace ariadne {
namespace stream {
class raster_stream;
class stream;
} // namespace stream

void register_stream_intrinsics(cvc::app &app);
// The raster verbs, bound into `env` for a program whose context is `ictx` (its root_path and its
// document, which owns what it opens; none on the init: lane, where raster-open refuses), as
// register_stream_intrinsics's provider binds them.
void bind_raster_intrinsics(cvc::app &app, const std::shared_ptr<cvc::state_exec::environment> &env,
                            cvc::state_exec::intrinsics_context &ictx, bool keep_in_state = true);
// Calls `fn` with each raster DOC's table holds (raster-open), under the table's lock: `fn` must
// not open or close one. Host thread, between pumps (the raster verbs run on the host thread).
void for_each_document_raster(cvc::state_exec::document_scope *doc,
                              const std::function<void(cvc::ariadne::stream::raster_stream &)> &fn);

// Look up a stream opened by (stream-open) in this document's scope, by its canonical token (the
// value (stream-open) returns as "token"; a handle dict's "token" field). Returns nullptr when the
// document holds no such open stream (or `doc` is null). This is the cross-module accessor onto the
// document-owned stream table that the (stream-open) verbs keep private: it lets a companion module
// — e.g. the cvcGL media verbs (stream-capture-*) — attach a producer to a document-owned stream
// without owning, or even seeing the type of, that table. The returned stream stays owned by the
// document scope; the caller borrows it (e.g. to call start_producer) and must not delete it.
stream::stream *document_stream(cvc::state_exec::document_scope *doc, const std::string &token);

// Transfer ownership of an already-open stream S into DOC's document-scoped stream table (the same
// table (stream-open) fills), so it lives until (stream-close) or document teardown and is
// reachable by document_stream() and the (stream-info/-close/-capture/-play) verbs. Returns S's
// token, or "" when DOC is null / its table is unavailable (S is then destroyed). Used e.g. by
// (room-subscribe) to hand a pulled proxy stream to the document so the usual playback/render verbs
// can consume it.
// OWNER is the scope of the program it is for (its streams go with it, close_scope_streams); "" is
// the stream's own scope.
std::string own_document_stream(cvc::state_exec::document_scope *doc,
                                std::unique_ptr<cvc::ariadne::stream::stream> s,
                                const std::string &owner = std::string());

// Re-point every stream DOC's table owns that posts to FROM at TO (stream::retarget), and return
// how many: an isolated document whose programs move to another scheduler takes the streams it owns
// along, whatever scope each was opened under (a room-subscribe proxy carries its publisher's), and
// no other owner's. Host thread, between pumps.
std::size_t retarget_document_streams(cvc::state_exec::document_scope *doc,
                                      cvc::state_exec::async_scheduler *from,
                                      cvc::state_exec::async_scheduler *to);
// Close and drop every stream DOC's table owns (as its teardown does), when they cannot be
// re-pointed: none may be left naming a scheduler that goes. Host thread, between pumps.
void close_document_streams(cvc::state_exec::document_scope *doc);

// ARIADNE_SHELL_SH17.md SH17d-7c: an application that runs in a process of its own holds at most
// this many streams in the shell at once (those opened at its calls, and taken: room-subscribe),
// and their frame pools at most this many bytes in all.
constexpr std::size_t kSandboxStreamsMax = 32;
constexpr std::size_t kSandboxStreamBytes = std::size_t{512} << 20;

// The tokens of the streams DOC's table holds for a program at or under SCOPE: the scope that
// opened each, or took it (own_document_stream's owner). Sorted.
std::vector<std::string> scope_streams(cvc::state_exec::document_scope *doc,
                                       const std::string &scope);
// Close and drop those, as (stream-close) does, each companion's hold on them let go first
// (add_stream_closer), and return how many: an application's streams go when it quits, its
// process stops or its mount closes (SH17d-7c). Host thread, between pumps.
std::size_t close_scope_streams(cvc::app &app, cvc::state_exec::document_scope *doc,
                                const std::string &scope);
// A companion module's hold on a document's streams (cvcGL's audio players), let go before
// close_scope_streams closes them: called with the document and the tokens going. One per KEY,
// the app's own (a later one under a key replaces it).
using StreamCloser = std::function<void(cvc::state_exec::document_scope *doc,
                                        const std::vector<std::string> &tokens)>;
void add_stream_closer(cvc::app &app, const std::string &key, StreamCloser closer);

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_STREAM_INTRINSICS_H__
