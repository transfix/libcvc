/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_replica.h — a sandboxed application's state, both ways across its sandbox process's pipe
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5 part 1, SH17b). The shell's tree stays the tree of
// record for the mount's subtree (includes.<as>); the sandbox process holds a replica rooted at the
// same path, so a program there reads and writes the keys it would in process.
//
// One per open out-of-process mount, on the shell's side, over the app's tree:
//   - a state_cluster_shard whose root is the mount's subtree: its journal carries the shell's own
//     writes there to the pipe (pump), never one under a settings hole;
//   - the read scope keeps everything outside the subtree off the pipe;
//   - open() sends the child its root, then the subtree as one snapshot, following no link: a
//     settings hole crosses as its value, under the hole's own path, and so does its value each
//     time its target changes (pump);
//   - the child's writes come through a MountWriteGate (mount_write_gate.h). The pipe's reader
//     checks each one alone and queues what passes, up to 10,000 (past that the pipe closes and
//     the application stops). The shell's thread applies them at its drain (apply), at most 2000 a
//     frame, each checked again against the tree (links, the memory cap) and stamped with the
//     shell's own clock and sequence, never the child's;
//   - a refused write is counted and named, and the first is posted once (take_notice). One under
//     the mount is answered with the key's current value, so the replica does not drift; one
//     outside it is answered with nothing, so the gate cannot be used to read the shell's state.
//
// Host thread for everything but the counters.
#ifndef CVC_ARIADNE_SANDBOX_REPLICA_H
#define CVC_ARIADNE_SANDBOX_REPLICA_H

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/mount_write_gate.h>
#include <cvc/state/state_transport.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
class state_cluster_shard;
} // namespace cvc

namespace cvc::ariadne {

class SandboxProcess;

constexpr std::size_t kSandboxApplyPerFrame = 2000; // 4.5: the child's writes applied a frame
constexpr std::size_t kSandboxBacklogMax = 10000;   // 4.5: waiting past this stops it

struct SandboxReplicaStats {
  std::uint64_t applied = 0;  // the child's writes applied to the shell's tree
  std::uint64_t refused = 0;  // refused, on the pipe or at the apply
  std::uint64_t answered = 0; // refusals answered with the key's value as the shell has it
  std::uint64_t sent = 0;     // the shell's writes sent to the child (holes' values included)
  std::size_t backlog = 0;    // admitted, waiting for the shell's thread
  std::map<std::string, std::uint64_t> refused_by; // by reason
  std::string last_refusal;                        // the last one's reason and path
};

class SandboxReplica {
public:
  // The mount at `root` (its includes.<as>, resolved) in `app`, across `process`'s pipe.
  SandboxReplica(cvc::app &app, std::shared_ptr<SandboxProcess> process, std::string root);
  ~SandboxReplica();
  SandboxReplica(const SandboxReplica &) = delete;
  SandboxReplica &operator=(const SandboxReplica &) = delete;

  const std::string &root() const noexcept;
  const std::shared_ptr<SandboxProcess> &process() const noexcept;
  // Starts it: the child's replica is made at the root and sent the subtree. False when the
  // process has no pipe (a build without sandbox processes) or is not running.
  bool open();
  bool opened() const noexcept;

  // What the gate holds the child to, as the shell has it now.
  void set_holes(std::vector<MountWriteGate::Hole> holes);
  void set_world_running(bool running);
  void set_memory_cap(std::uint64_t bytes); // 0: none

  // Each frame, on the shell's thread: the child's admitted writes, at most `max` (applied, or
  // refused and answered), and the refusals the pipe made since (answered); then the shell's own
  // writes under the mount and the holes' new values, to the child. Each returns how many.
  std::size_t apply(std::size_t max = kSandboxApplyPerFrame);
  std::size_t pump();

  // The snapshot open() sends: the subtree, following no link, each hole as its value.
  std::vector<cvc::state_transport::snapshot_entry> snapshot() const;

  SandboxReplicaStats stats() const;
  // The first refusal's words, once ("" after, and before any).
  std::string take_notice();
  const MountWriteGate &gate() const;
  cvc::state_cluster_shard &shard();

  struct Impl;

private:
  std::unique_ptr<Impl> m_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_REPLICA_H
