/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_sh17_pipe: what the shell parses from a sandbox process (docs/roadmap/ARIADNE_SHELL_SH17.md
// 4.13 items 1 to 4, SH17b). The input is the bytes a compromised sandbox process writes on its
// pipe, fed to the shell's end as SandboxReplica sets it up: the framing and its 4 MiB cap, the
// protobuf Frame of every kind, Hello first and once, the inbound gate (origin, path, operation,
// size, type, owner, holes), the held queue, and then what the shell's thread does with each
// admitted write (the gate's checks against a tree with a settings hole and a link to outside, the
// memory weight, the apply). Control messages go through decode_sandbox_control's strict CBOR.
//
// SH17c adds the call gate's CBOR arguments to this target as they are written. SH17d's buffer
// checks run here as the shell runs them: the gate admits the buffer codecs
// (MountWriteGate::sandbox_codecs), checks each set_data's bytes, and the shard decodes what it
// admits; fuzz_sh17_buffers fuzzes the checks and the decoders behind them directly.

#include "fuzz_harness.h"

#include <boost/any.hpp>
#include <cvc/ariadne/mount_write_gate.h>
#include <cvc/ariadne/sandbox.h> // sandbox_state_bytes
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/image/image.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_codec_registry.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_peer_registry.h>
#include <cvc/state/state_transport_pipe.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/volume.h>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace ca = cvc::ariadne;

const char *const kRoot = "apps.x";
const char *const kChild = "sandbox_1";

std::string framed(const std::string &body) {
  std::string out;
  const auto n = static_cast<std::uint32_t>(body.size());
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
  return out + body;
}

std::string hello_frame() {
  cvc::state_pipe_frame f;
  f.kind = 1;
  f.hello.node_id = kChild;
  f.hello.cluster_id = ca::kSandboxCluster;
  f.hello.sandbox = true;
  f.hello.protocol = 1;
  f.hello.app = "x";
  return framed(cvc::encode_state_pipe_frame(f));
}

cvc::state_pipe_frame mutation(const std::string &path, const std::string &value,
                               cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
  cvc::state_pipe_frame f;
  f.kind = 2;
  f.mutation.cluster_id = ca::kSandboxCluster;
  f.mutation.origin_node_id = kChild;
  f.mutation.sequence = 7;
  f.mutation.path = path;
  f.mutation.op = op;
  f.mutation.string_value = value;
  return f;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size == 0)
    return 0;
  // The first byte picks whether the shell already has its Hello (most inputs), so the frames
  // after it reach the gate; the rest is what the child writes.
  const bool greeted = (data[0] & 1) == 0;
  const std::string bytes(reinterpret_cast<const char *>(data) + 1, size - 1);

  // The body codec alone, on the whole input as one body.
  {
    cvc::state_pipe_frame f;
    std::string why;
    (void)cvc::decode_state_pipe_frame(bytes, f, &why);
  }

  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("shared.theme").value("light");
  tree("secret.key").value("s3cret");
  tree(std::string(kRoot) + ".k").value("v");
  cvc::state &hole = tree(std::string(kRoot) + ".host.settings.theme");
  hole.linkTo("shared.theme", cvc::state::link_mode::transparent);
  hole.setLinkWritable(true);
  cvc::state &door = tree(std::string(kRoot) + ".door");
  door.linkTo("secret.key", cvc::state::link_mode::transparent);
  door.setLinkWritable(true);

  auto gate = std::make_shared<ca::MountWriteGate>(kRoot);
  gate->set_holes({{std::string(kRoot) + ".host.settings.theme", "shared.theme", true}});
  gate->set_world_running(true);
  gate->set_codecs(ca::MountWriteGate::sandbox_codecs());
  cvc::state_cluster_shard shard(app, ca::kSandboxCluster, ca::kSandboxShellNode, kRoot);
  std::size_t written = 0;
  cvc::state_transport_pipe pipe(
      ca::kSandboxShellNode, ca::kSandboxCluster,
      [&written](std::string f) {
        written += f.size();
        return written < (std::size_t{64} << 20);
      },
      [](const std::string &) {});
  pipe.set_on_control([](const std::string &kind, const cvc::state_message &m, std::string &why) {
    if (!ca::sandbox_control_taken(kind)) {
      why = "not taken";
      return false;
    }
    try {
      (void)ca::decode_sandbox_control(m.bytes);
    } catch (const std::exception &e) {
      why = e.what();
      return false;
    }
    return true;
  });
  pipe.set_inbound_gate(gate);
  pipe.set_read_scope([](const std::string &, const std::string &) {
    return std::make_shared<const cvc::state_prefix_filter>(std::vector<std::string>{kRoot});
  });
  pipe.set_hold_inbound(256);
  pipe.set_snapshot_source(
      [](const std::string &) { return std::vector<cvc::state_transport::snapshot_entry>(); });
  pipe.register_shard(&shard);
  shard.adapter().attach();

  if (greeted) {
    const std::string h = hello_frame();
    pipe.feed(h.data(), h.size());
  }
  // In pieces, as a pipe brings them: the framing must not care where reads split.
  const std::size_t cut = bytes.empty() ? 0 : static_cast<unsigned char>(bytes[0]) % bytes.size();
  pipe.feed(bytes.data(), cut);
  pipe.feed(bytes.data() + cut, bytes.size() - cut);

  // The shell's thread, as SandboxReplica::apply does it.
  std::uint64_t weight = ca::sandbox_state_bytes(app, kRoot, 1u << 20) + gate->data_bytes();
  std::uint64_t seq = 0;
  for (cvc::state_mutation &m : pipe.take_inbound()) {
    if (!gate->check_apply(app, m).empty())
      continue;
    const std::uint64_t add = gate->added_bytes(app, m);
    if (weight + add > (1u << 20))
      continue;
    m.sequence = ++seq;
    m.hlc_time = shard.clock().now().packed();
    if (shard.ingest_remote(m).applied) {
      gate->applied(m);
      weight += add;
    }
  }
  shard.drain_local();
  pipe.unregister_shard(&shard);
  return 0;
}

// Streams a sandbox process could send: its state's mutations of each kind, under the mount and
// outside it, through the hole and the link, a delegation, buffers in each codec (and one replaced,
// one forged), a message, control messages, the snapshot and chunk requests, a ping, and frames of
// kinds the pipe does not take.
std::vector<std::string> cvc_fuzz_seeds() {
  namespace se = cvc::state_exec;
  const auto seed = [](const std::vector<cvc::state_pipe_frame> &frames) {
    std::string s(1, '\0'); // greeted
    for (const cvc::state_pipe_frame &f : frames)
      s += framed(cvc::encode_state_pipe_frame(f));
    return s;
  };
  const std::string root = kRoot;
  std::vector<std::string> out;
  out.push_back(seed({mutation(root + ".a", "1"), mutation(root + ".b.c", "2"),
                      mutation(root + ".a", "", cvc::state_mutation_op::delete_subtree)}));
  out.push_back(
      seed({mutation("secret.key", "x"), mutation(root + ".door", "x"),
            mutation(root + ".door.under", "x"), mutation(root + ".host.settings.theme", "dark"),
            mutation(root + ".host", "", cvc::state_mutation_op::delete_subtree)}));
  out.push_back(seed({mutation(root + ".s", "c2", cvc::state_mutation_op::delegate_subtree),
                      mutation(root + ".tree.w", "1"), mutation(root + ".physics.g", "0"),
                      mutation(root + ".args", "x")}));
  {
    cvc::state_pipe_frame typed = mutation(root + ".t", "x");
    typed.mutation.type_name = "cvc::geometry";
    cvc::state_pipe_frame data = mutation(root + ".v", "", cvc::state_mutation_op::set_data);
    data.mutation.type_name = "cvc.volume.v1";
    data.mutation.payload = cvc::state_payload::inline_data(std::vector<unsigned char>(32, 1));
    cvc::state_pipe_frame spoof = mutation(root + ".s", "x");
    spoof.mutation.origin_node_id = "shell";
    out.push_back(seed({typed, data, spoof}));
  }
  {
    cvc::app app;
    cvc::state_codec_registry reg;
    cvc::register_volume_geometry_codecs(app, reg);
    const auto buffer = [&](const std::string &path, const char *type, const boost::any &v) {
      cvc::state_pipe_frame f = mutation(path, "", cvc::state_mutation_op::set_data);
      f.mutation.type_name = type;
      f.mutation.payload = cvc::state_payload::inline_data(reg.encode(type, v));
      return f;
    };
    cvc::dimension d;
    d.xdim = d.ydim = d.zdim = 4;
    cvc::geometry geo(app);
    geo.points() = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}};
    geo.tris().push_back({{0, 1, 2}});
    cvc::state_pipe_frame forged = buffer(root + ".f", "cvc::geometry", boost::any(geo));
    forged.mutation.payload.inline_bytes[8] = 0xff; // 255 points, in bytes that hold 4
    out.push_back(
        seed({buffer(root + ".v", "cvc::volume", boost::any(cvc::volume(app, d, cvc::UChar))),
              buffer(root + ".g", "cvc::geometry", boost::any(geo)),
              buffer(root + ".i", "cvc::image",
                     boost::any(cvc::image(2, 2, cvc::image::pixel_format::RGB))),
              buffer(root + ".g", "cvc::geometry", boost::any(geo)), forged,
              mutation(root + ".v", "", cvc::state_mutation_op::delete_subtree)}));
  }
  {
    cvc::state_pipe_frame msg;
    msg.kind = 3;
    msg.message.origin_node_id = kChild;
    msg.message.path = root + ".inbox";
    msg.message.string_value = "hi";
    cvc::state_pipe_frame ctl;
    ctl.kind = 3;
    ctl.message.path = std::string(cvc::state_transport_pipe::kControlPrefix) + "reply";
    ctl.message.bytes = ca::encode_sandbox_control(
        se::make_dict({{"k", se::value_t("reply")}, {"id", se::value_t(std::int64_t{1})}}));
    cvc::state_pipe_frame snap;
    snap.kind = 6;
    snap.path_prefix = root;
    cvc::state_pipe_frame chunk;
    chunk.kind = 4;
    chunk.digest = std::string(64, 'a');
    cvc::state_pipe_frame ping;
    ping.kind = 10;
    ping.seq = 3;
    out.push_back(seed({msg, ctl, snap, chunk, ping}));
  }
  {
    cvc::state_pipe_frame push;
    push.kind = 7;
    cvc::state_transport::snapshot_entry e;
    e.path = root + ".pushed";
    e.string_value = "x";
    push.entries.push_back(e);
    cvc::state_pipe_frame heartbeat;
    heartbeat.kind = 8;
    out.push_back(seed({push, heartbeat}));
  }
  out.push_back(std::string(1, '\1') + hello_frame() + hello_frame()); // a second Hello
  return out;
}
