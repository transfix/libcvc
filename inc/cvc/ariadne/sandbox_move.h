/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_move.h — moving a running application out of the shell into a process of its own
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.14; SH17f).
//
// The shell freezes the application's family of processes, snapshots it with one
// async_scheduler::snapshot_family, and sends the snapshot to the application's new sandbox
// process, which restores it frozen with the same pids. On its answer the shell kills its own
// copies and routes the application out; on a refusal, or no answer in 5 s, it kills the sandbox
// process and thaws its copies. The family never runs on both sides at once (td 4.20).
//
// The control messages it adds to the pipe's own @sandbox.<kind> paths (sandbox_programs.h has the
// rest), each one CBOR map:
//   shell -> process:
//     adopt   {id, part, parts, bytes, manifest}  the snapshot's bytes (encode_move_snapshot) in
//             parts of at most kMovePartBytes; the last part carries the manifest: one map per
//             member, {pid, kind, scope, id, channel, body, prelude, max_step_time, lock_timeout},
//             kind "tick" (a mount's on_tick: resident), "action" or "process" (a started program
//             whose end the shell waits for, by start id) or "child" (spawned or forked);
//     thaw    {id}                    the shell killed its copies: the family runs from now;
//     post    {key, value}            a message sent on one of the family's keys since the
//             snapshot, its value the CBOR of the value (value_cbor.h, symbols kept);
//   process -> shell:
//     adopted {id, refused}           restored frozen ("" refused), or why it was not.

#ifndef CVC_ARIADNE_SANDBOX_MOVE_H
#define CVC_ARIADNE_SANDBOX_MOVE_H

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace cvc {
class app;
class state;
} // namespace cvc
namespace cvc::state_exec {
struct control_cmd;
}

namespace cvc::ariadne {

// 4.14: how long the shell tries to find the family eligible, a frame at a time, before it gives
// up and says why; and how long it waits for the sandbox process's answer before it rolls back.
constexpr double kMoveTrySeconds = 1.0;
constexpr double kMoveAckSeconds = 5.0;
// The snapshot crosses in parts of at most this many bytes, at most kMoveBytesMax in all.
constexpr std::size_t kMovePartBytes = std::size_t{1} << 20;
constexpr std::size_t kMoveBytesMax = std::size_t{64} << 20;

// The subtree at `node` (what snapshot_family wrote) as bytes: one CBOR array of [parent, name,
// value] entries in pre-order, so its depth does not follow the tree's. Throws std::runtime_error
// for a node that holds a host object (a data object's payload), which cannot cross; the message
// names its type.
// `skip` names children of `node` left out (a document moved to another ari: its argv and args,
// which go as its command line; ARIADNE_SHELL_SH17.md 4.15).
std::string encode_move_snapshot(cvc::state &node, const std::vector<std::string> &skip = {});
// Writes what encode_move_snapshot made under `into` (which should be empty). Throws
// std::runtime_error for bytes that are not such a snapshot.
void decode_move_snapshot(const std::string &bytes, cvc::state &into);

// Why the application's state at `top` (its mount) cannot move yet, or empty. The move carries its
// nodes' values through the replica, which carries no node's data channel, so a node under it
// (links not followed) holding data refuses the move: what state-data-set stored (an object
// instance, bytes, any value) or a host put there. The reason names the node's full path. A tree
// past kSandboxStateNodes nodes refuses it too.
std::string move_state_refusal(cvc::state &top, const std::vector<std::string> &skip = {});

// The moved-away pids' forwarder (exec_router::set_moved_away_forwarder), one per app: each place
// (a moved application's "sandbox:<as>") with where a control for one of its pids goes, called on
// any thread with the pid there. Installed at the first place, and kept for the app's life.
using MovedPlaceFn = std::function<bool(int pid, const cvc::state_exec::control_cmd &cmd)>;
void set_moved_place(cvc::app &app, const std::string &place, MovedPlaceFn to);
// The place's entries go (its family ended there: its process stopped), and its forwarder.
void forget_moved_place(cvc::app &app, const std::string &place);

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_MOVE_H
