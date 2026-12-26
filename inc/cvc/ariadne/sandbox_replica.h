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
//     outside it is answered with nothing, so the gate cannot be used to read the shell's state;
//   - the links inside the mount (a nested load:'s holes, ARIADNE_SHELL_SH17.md 5.4) are made in
//     the child's replica too, so a program there reads and writes through them as in process.
//     A link is no write: neither shard journals one, and the wire has no operation for it. The
//     shell sends each link node the Runtime planted under the mount (set_links) whose target lies
//     inside it, as a "links" control message on the pipe's own path (@sandbox.links): after the
//     snapshot at open, and as they change (pump: the links cleared before the frame's journal,
//     the links made after it). The child makes them outside its journal (apply_sandbox_links).
//     The child sends none back: the shell takes no "links" from it, and the gate judges the writes
//     it makes through them where they land (mount_write_gate.h);
//   - a dataset its documents bound (SH17d-9: <scope>.data.<name>, a link to the store's node
//     data.<key>, outside the mount) has its status, error, progress and rev in the child's
//     replica, under its entry, so a program there reads them as it would in process: in the
//     snapshot at open, and each time the store changes one (pump). They are the shell's: the gate
//     refuses the child's writes to them, and a refused one is answered with the store's value. One
//     the store no longer has, or a dataset no longer bound, goes from the child;
//   - so does each of its outputs (SH17d-10: a decoder's, or one data-put made), by name and
//     never itself: <entry>.<item> has the output's value (its name) and, on data(), a
//     SandboxDataOutput, the reference the shell gave the child for it. A program there finds it
//     with state-data-get as in process, and a host call it passes it to crosses it back by
//     reference (a call's arguments are at most 64 KiB of CBOR, so no output could cross itself),
//     for the shell to put the store's own payload in its place (output). A data-put of one, as
//     volume_filters' on_tick does, copies an output under another name inside the store. Nothing
//     else of the store crosses: its other keys and the entry's own value stay the shell's.
//
// Host thread for everything but the counters.
#ifndef CVC_ARIADNE_SANDBOX_REPLICA_H
#define CVC_ARIADNE_SANDBOX_REPLICA_H

#include <boost/any.hpp>
#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/mount_write_gate.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_transport.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
class state_cluster_shard;
class state_codec_registry;
} // namespace cvc

namespace cvc::ariadne {

class SandboxProcess;

// A link inside the mount, as the child makes it: its node and its target (both absolute, at or
// below the mount's root), whether a write goes through it, and whether a read does.
struct SandboxLink {
  std::string path, target;
  bool writable = false;
  bool transparent = true;
  bool operator==(const SandboxLink &) const = default;
};

constexpr std::size_t kSandboxLinksPerMessage = 256; // a "links" message's entries, at most

// SH17d-9 a dataset bound under the mount: its entry (<scope>.data.<name>, absolute) and the store
// node it links to (data.<key>, DataStore::entries_under).
struct SandboxDataset {
  std::string path, node;
  bool operator==(const SandboxDataset &) const = default;
};

// SH17d-10 one of a dataset's outputs, as the child holds it on <entry>.<item>'s data(): the id the
// shell gave it, unique within the replica. It crosses the pipe under kSandboxDataOutputType's
// codec (register_sandbox_codecs) and a host call's arguments as a handle (SandboxOutputHandles).
struct SandboxDataOutput {
  std::uint64_t id = 0;
  bool operator==(const SandboxDataOutput &) const = default;
};
inline constexpr char kSandboxDataOutputType[] = "cvc::ariadne::SandboxDataOutput";

// The child's shard decodes what the replica sends with a shard's own codecs and these: a
// SandboxDataOutput. A sandbox process calls it on its replica's shard when the shell opens it.
void register_sandbox_codecs(cvc::state_codec_registry &registry);

// The child's handle table for a host call's arguments: a SandboxDataOutput crosses as its id, and
// any other host object does not cross. It gives no object back (get: none).
class SandboxOutputHandles final : public cvc::state_exec::cbor_handles {
public:
  std::uint64_t put(const cvc::state_exec::data_object_ptr &obj) override;
  cvc::state_exec::data_object_ptr get(std::uint64_t handle) const override;
};

// A "links" control message: the links to make (or make again, changed) and the link nodes to
// clear. One CBOR map: {k: "links", set: [[path, target, writable, transparent] ...],
// clear: [path ...]}.
cvc::state_exec::value_t encode_sandbox_links(const std::vector<SandboxLink> &set,
                                              const std::vector<std::string> &clear);
// The child's side: makes and clears what `msg` says in `app`'s tree, outside `shard`'s journal
// (its adapter's suppression scope), so nothing of it crosses back. Each path and target must be
// canonical and at or below `root`; anything else, or a message that is not one, is refused
// (false, with why) and nothing is changed.
bool apply_sandbox_links(cvc::app &app, cvc::state_cluster_shard &shard, const std::string &root,
                         const cvc::state_exec::value_t &msg, std::string &why);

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
  void set_own_windows(std::vector<std::string> windows, std::vector<std::string> tabs);
  void set_memory_cap(std::uint64_t bytes); // 0: none
  // The link nodes the shell planted under the mount (a nested load:'s holes). Each one that is a
  // link now, is no settings hole and lies under none, and whose target lies inside the mount (a
  // settings hole's own node included, nothing below one) is made in the child's replica.
  void set_links(std::vector<std::string> nodes);
  // The links the child holds now, as the shell sent them.
  std::vector<SandboxLink> links() const;
  // SH17d-9 the datasets bound under the mount. Each one whose entry is a link to its store node
  // now, and is no settings hole and lies under no hole and no link the child holds, has its
  // status, error, progress and rev (kDatasetStatusLeaves, those the store has) and (SH17d-10) its
  // outputs by reference in the child's replica, under the entry.
  void set_datasets(std::vector<SandboxDataset> datasets);
  // SH17d-10 the store's payload, as the store has it now, of the output of one of its datasets
  // that `id` names (the reference the child holds for it): empty for an id that names none now.
  // On the shell's thread.
  boost::any output(std::uint64_t id) const;

  // Each frame, on the shell's thread: the child's admitted writes, at most `max` (applied, or
  // refused and answered), and the refusals the pipe made since (answered); then the shell's own
  // writes under the mount and the holes' new values, to the child. Each returns how many.
  std::size_t apply(std::size_t max = kSandboxApplyPerFrame);
  std::size_t pump();

  // The snapshot open() sends: the subtree, following no link, each hole as its value. A node the
  // child holds as a link that writes through is left out (its own value would land on the target
  // there); its own value crosses when its link is cleared.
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

// SH17d-10 the shell's handle table for a host call's arguments from `replica`'s process: a handle
// is the reference to one of its data's outputs (SandboxReplica::output), and reads as a data
// object of the store's payload, as state-data-get gives it in process. It gives no handle (put
// throws): no data object crosses back.
class SandboxOutputLookup final : public cvc::state_exec::cbor_handles {
public:
  explicit SandboxOutputLookup(const SandboxReplica &replica) : replica_(replica) {}
  std::uint64_t put(const cvc::state_exec::data_object_ptr &obj) override;
  cvc::state_exec::data_object_ptr get(std::uint64_t handle) const override;

private:
  const SandboxReplica &replica_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_REPLICA_H
