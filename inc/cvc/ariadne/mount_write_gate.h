/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// mount_write_gate.h — what a sandbox process may write into the shell's tree
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5, SH17b). The shell installs one on its end of the
// process's pipe (state_transport_pipe::set_inbound_gate), as a relay installs room_write_gate on
// its transports. The sandbox process is untrusted (rule 2): every Mutation it sends is checked as
// if it came from the network, in two steps.
//
// On the pipe's reader thread, from the mutation alone (admit):
//   - path: at or below the mount's root (includes.<as>, resolved), canonical (no empty or
//     whitespace-padded segment, which the tree would trim or skip onto another key), at most 16
//     segments and 512 bytes below the root;
//   - operation: a value, data, a comment, a property, a touch, a reset or a delete. Never a
//     delegation or a revocation (which skip every shard gate, state_cluster_shard.cpp), nor a
//     read-only or hidden flag; a reset or a delete never of the root itself;
//   - size: its value (and payload) at most 1 MiB;
//   - type: a value's type_name is a plain value's ("", std::string, int, double, bool, ...), and
//     a data payload's one of the buffer codecs listed (set_codecs) that has a check, inline, its
//     bytes checked (state_volume_codec.h check_buffer: the header against the bytes, every index,
//     the caps of set_buffer_caps, strictly) before its decoder runs (SH17d);
//   - owner: not a key the shell owns under the mount. The shell's alone: tree.*, ariadne.*,
//     args and argv, and the settings holes (a hole node takes only a value, and only when it is
//     planted read-write; nothing below it). The world's while a world runs (set_world_running):
//     scene.world, physics, vehicles, entities and spawns. viewers.main.camera.* is written by
//     both, and the last write the shell applies wins. A reset or a delete that would take one of
//     these with it is refused too. A dataset's status, error, progress and rev (set_datasets,
//     SH17d-9) and its outputs (set_dataset_outputs, SH17d-10) are the shell's store's: no write
//     at or below one, and no reset or delete that takes one. Of ariadne.*, a value on one of the
//     action caps it asks for itself (kOwnActionCaps, SH17d-11) is the document's.
// On the shell's thread, against its tree, just before the mutation is applied (check_apply):
//   - links: the path is walked through the tree, and each link node on it is judged by where the
//     write lands, as in process (state::childThroughLinks, value(v)). Through a writable
//     transparent link it lands where the link leads: a write below one is refused (the child
//     writes where it leads), and a value on one is taken only when that is inside the mount, or
//     the link is a settings hole planted read-write (the write then goes through the hole, as in
//     process). Through any other link it lands on the link node itself, its own value or its own
//     children, which are inside the mount wherever the link leads: taken (5.4: a nested load:'s
//     read-only hole, which the child holds as a link too). A reset or a delete of a link node is
//     taken when the link leads inside the mount, and refused otherwise; one over a link to
//     outside it, the link nodes' own children searched too, is refused, and one over a hole too;
//   - memory: what it would add to the shell's copy of the mount, against the mount's memory cap
//     (weighed as SH12's sandbox_state_bytes weighs it).
// A refusal names its reason; SandboxReplica counts it and answers it (sandbox_replica.h).
#ifndef CVC_ARIADNE_MOUNT_WRITE_GATE_H
#define CVC_ARIADNE_MOUNT_WRITE_GATE_H

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_change_journal.h>
#include <cvc/state/state_inbound_gate.h>
#include <cvc/state/state_volume_codec.h> // buffer_caps, check_buffer
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
}

namespace cvc::ariadne {

constexpr std::size_t kMountWriteDepthMax = 16;                   // segments below the mount's root
constexpr std::size_t kMountWritePathMax = 512;                   // bytes below the mount's root
constexpr std::size_t kMountWriteValueMax = std::size_t{1} << 20; // 1 MiB

// SH17d-9 the store's own keys of a dataset that its sandbox process reads as in process
// (sandbox_replica.h set_datasets), under the dataset's entry: written by the shell's store alone.
// SH17d-10 rev too, which a program polls to see an output change.
inline constexpr std::array<std::string_view, 4> kDatasetStatusLeaves = {"status", "error",
                                                                         "progress", "rev"};

// SH17d-11 the action caps a mounted document may ask for itself, below its mount at
// ariadne.limits (ARIADNE_SPEC.md 7.5). A value on one is a request, which the shell reads at each
// submission and holds to what the entry's limits.own_max.<cap> and its outer document's caps allow
// (Runtime::Impl::action_caps), so it is taken as in process.
inline constexpr std::array<std::string_view, 3> kOwnActionCaps = {
    "action_max_steps", "action_max_time", "action_max_memory"};

class MountWriteGate final : public cvc::state_inbound_gate {
public:
  // A settings hole planted in the mount: its node (absolute) and whether a write goes through it.
  struct Hole {
    std::string path, target;
    bool writable = false;
    bool operator==(const Hole &) const = default;
  };

  explicit MountWriteGate(std::string root);

  const std::string &root() const noexcept { return _root; }

  // The holes planted now (the shell's thread; the reader's thread reads a copy).
  void set_holes(std::vector<Hole> holes);
  std::vector<Hole> holes() const;
  // SH17d-8 (coordinator 2026-12-19) the application's own windows and tab sets, by the ids its
  // document gives them (its components' included; a row's {placeholder} in an id stands for one
  // or more characters): a value on tree.<id>.open of one of its windows, or on tree.<id>.tab of
  // one of its tab sets, is taken from the child, as the document sets it in the shell's process;
  // the last write the shell applies wins. Every other key under tree stays the shell's, another
  // application's windows and the shell's own among them. None by default.
  void set_own_windows(std::vector<std::string> windows, std::vector<std::string> tabs);
  // SH17d-9 the datasets bound under the mount, by their entries (<scope>.data.<name>, absolute):
  // each one's status, error, progress and rev (kDatasetStatusLeaves) are the shell's store's. A
  // write at or below one is refused, and so is a reset or a delete that would take one with it.
  // None by default.
  void set_datasets(std::vector<std::string> entries);
  // SH17d-10 the outputs of those datasets that its process holds (<entry>.<item>, absolute), as
  // the store has them: refused as the status leaves are. None by default.
  void set_dataset_outputs(std::vector<std::string> paths);
  // Whether a world runs for the mount now: its keys are then the world's.
  void set_world_running(bool running) noexcept { _world.store(running); }
  bool world_running() const noexcept { return _world.load(); }
  // The buffer codecs a data payload may carry, by their type names (none by default; one with no
  // check_buffer is never admitted). SandboxReplica lists sandbox_codecs(): cvc::volume,
  // cvc::geometry and cvc::image.
  void set_codecs(std::set<std::string> codecs);
  static std::set<std::string> sandbox_codecs();
  // The caps a payload is checked against (sandbox_buffer_caps() by default).
  void set_buffer_caps(const cvc::buffer_caps &caps);

  // The data payloads the shell's copy holds from the child, by path: what each decoded to
  // (check_buffer's bytes). The state's own weight (sandbox_state_bytes) counts values only, so
  // the memory cap adds this. applied() records a mutation the shell applied (the shell's thread).
  void applied(const cvc::state_mutation &m);
  std::uint64_t data_bytes() const;

  // The mutation alone (any thread): "" when admitted, else why not.
  std::string refusal(const cvc::state_mutation &m) const;
  // Against `app`'s tree, just before it is applied (the shell's thread): "" when it may be
  // applied, else why not.
  std::string check_apply(cvc::app &app, const cvc::state_mutation &m) const;
  // What applying `m` adds to the weight of the shell's copy of the mount (a value's bytes, data's
  // decoded bytes, and a node's own weight when it makes one; 0 for what frees). As
  // sandbox_state_bytes weighs a node.
  std::uint64_t added_bytes(cvc::app &app, const cvc::state_mutation &m) const;

  // Whether `path` is at or below the root, canonical, and within the depth and length below it.
  bool inside(const std::string &path) const {
    std::vector<std::string> rest;
    return below_root(path, rest);
  }
  // Whether a type_name is a plain value's.
  static bool plain_type(const std::string &type_name);

  // state_inbound_gate: the peer may write `m` when refusal(m) is "". A message is admitted on a
  // canonical path at or below the root (SH17c's calls come there).
  bool admit(const std::string &node_id, const cvc::state_mutation &m) const override;
  bool admit(const std::string &node_id, const cvc::state_message &m) const override;

private:
  // PATH's segments below the root (none for the root itself), or false when it is not at or below
  // the root, or is not canonical, or is too deep or long below it.
  bool below_root(const std::string &path, std::vector<std::string> &rest) const;
  // SH17d-9 why `m` may not write a dataset's status leaf or (SH17d-10) output, or "" (with _mu
  // held).
  std::string dataset_refusal(const cvc::state_mutation &m) const;

  std::string _root;
  std::vector<std::string> _root_segments;
  std::atomic<bool> _world{false};
  mutable std::mutex _mu;
  std::vector<Hole> _holes;
  std::vector<std::string> _windows, _tabs; // set_own_windows
  std::vector<std::string> _datasets;       // set_datasets
  std::vector<std::string> _outputs;        // set_dataset_outputs
  std::set<std::string> _codecs;
  cvc::buffer_caps _caps;
  std::map<std::string, std::uint64_t> _data; // applied payloads' decoded bytes, by path
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_MOUNT_WRITE_GATE_H
