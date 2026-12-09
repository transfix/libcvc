/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_buffers.h — buffers that a sandbox process and the shell hand each other in chunks
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d).
//
// A file's bytes, a decoded mesh or volume, or a picture can be far larger than a pipe frame
// (4 MiB), so no buffer rides a frame whole:
//   1. the end that has it offers it: it keeps the bytes as 1 MiB chunks, each named by its
//      sha256, and names the buffer in a control message by a SandboxBufferRef (its id, its type,
//      its size and its chunks' digests);
//   2. the other end checks the ref against what it will take, the size first (its caps, and
//      what is left of the mount's memory cap), before it asks for any byte;
//   3. it pulls the chunks with the pipe's ChunkRequest, one at a time, at its own pace, on a
//      thread of its own (never the pipe's reader: a pull waits for each answer);
//   4. it checks each chunk against its digest and size, and a typed buffer as a whole against
//      its codec's check (check_buffer, with the caps it gives) before anything is decoded from it.
//
// One SandboxBuffers at each end of a sandbox process's pipe: the shell's offers the files a
// decoder reads, and the sandbox process's offers what it decoded. An end has at most
// `offered_max` bytes on offer (4.6: 64 MiB, or less when the mount's memory cap leaves less).
// Past that an offer is refused, until the peer has taken what waits and the offers are released.
// When the process stops, stop() ends a pull in progress and drops what is on offer.
//
// Thread-safe.
#ifndef CVC_ARIADNE_SANDBOX_BUFFERS_H
#define CVC_ARIADNE_SANDBOX_BUFFERS_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cvc {
struct buffer_caps;
}

namespace cvc::ariadne {

constexpr std::size_t kSandboxChunk = std::size_t{1} << 20;           // 4.6: 1 MiB chunks
constexpr std::uint64_t kSandboxOfferedMax = std::uint64_t{64} << 20; // 4.6: 64 MiB waiting
// The type of a buffer that is bytes and nothing more: a file, kept as it is.
inline constexpr const char *kSandboxBytes = "bytes";

// One buffer on offer, as a control message names it.
struct SandboxBufferRef {
  std::uint64_t id = 0;            // the offering end's, at least 1
  std::string type;                // a codec's type name (check_buffer's), or kSandboxBytes
  std::uint64_t size = 0;          // its bytes
  std::vector<std::string> chunks; // the sha256 of each kSandboxChunk bytes (the last fewer), hex

  // {id, type, size, chunks}, a map for a control message.
  cvc::state_exec::value_t to_value() const;
  // The ref a control message's value names. False, with why, for one malformed: not a map, an id
  // of 0, a type that is empty or longer than 64 bytes, chunks that do not cover `size` in
  // kSandboxChunk pieces, or a digest that is not 64 lowercase hex digits.
  static bool from_value(const cvc::state_exec::value_t &v, SandboxBufferRef &out,
                         std::string &why);
};

struct SandboxBufferStats {
  std::uint64_t offered = 0;      // buffers offered
  std::uint64_t pulled = 0;       // buffers pulled whole and checked
  std::uint64_t refused = 0;      // pulls refused (their size, a chunk, the check, stopped)
  std::uint64_t chunks_sent = 0;  // chunks this end gave the peer
  std::uint64_t bytes_pulled = 0; // bytes of the pulls that passed
};

class SandboxBuffers {
public:
  // A chunk pulled from the peer: true, with its bytes, when the peer answered with it
  // (state_transport_pipe::fetch_chunk, which waits for the answer).
  using Fetch = std::function<bool(const std::string &digest, std::vector<unsigned char> &out)>;

  explicit SandboxBuffers(Fetch fetch, std::uint64_t offered_max = kSandboxOfferedMax);
  ~SandboxBuffers();
  SandboxBuffers(const SandboxBuffers &) = delete;
  SandboxBuffers &operator=(const SandboxBuffers &) = delete;

  // ── What this end offers ──
  // Keep `bytes` on offer as a buffer of `type` and name it in `ref`. No copy is made: the chunks
  // are views of `bytes`. False, with why, past offered_max (counting what is on offer already) or
  // after stop().
  bool offer(const std::string &type, std::shared_ptr<const std::string> bytes,
             SandboxBufferRef &ref, std::string &why);
  // The chunk named `digest` of a buffer on offer (for state_transport_pipe::set_chunk_source).
  bool chunk(const std::string &digest, std::vector<unsigned char> &out);
  // The peer has buffer `id`, or will not take it: its chunks go.
  void release(std::uint64_t id);
  void release_all();
  std::uint64_t offered_bytes() const;
  std::size_t offered_count() const;
  // A lower bound for what may wait, as the mount's memory cap changes (never above the bound the
  // constructor was given). What is on offer already stays.
  void set_offered_max(std::uint64_t bytes);

  // ── What the peer offers ──
  // The buffer `ref` names, pulled into `out`: refused, with why, before any chunk is asked for
  // when its size is past `max_bytes` or its type is neither kSandboxBytes nor one check_buffer
  // knows; then each chunk is pulled and checked against its digest and size; then a typed buffer
  // is checked whole against `caps`. Call it from a thread that is not the pipe's reader.
  bool pull(const SandboxBufferRef &ref, std::uint64_t max_bytes, const cvc::buffer_caps &caps,
            std::string &out, std::string &why);

  // The process stopped: a pull in progress ends at its next chunk ("it stopped"), none starts,
  // and what was on offer goes.
  void stop();
  bool stopped() const noexcept;

  SandboxBufferStats stats() const;

private:
  struct Offered {
    std::shared_ptr<const std::string> bytes;
    std::vector<std::string> digests;
  };
  const Fetch _fetch;
  const std::uint64_t _offered_cap;
  mutable std::mutex _mu;
  std::uint64_t _offered_max;
  std::uint64_t _next_id = 0;
  std::uint64_t _offered_bytes = 0;
  std::map<std::uint64_t, Offered> _offered;
  // digest -> the buffers (id, chunk index) that hold it
  std::multimap<std::string, std::pair<std::uint64_t, std::size_t>> _by_digest;
  SandboxBufferStats _stats;
  std::atomic<bool> _stopped{false};
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_BUFFERS_H
