/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cvc/ariadne/sandbox_buffers.h>
#include <cvc/state/state_blob_store.h>
#include <cvc/state/state_volume_codec.h>

namespace se = cvc::state_exec;

namespace cvc::ariadne {

namespace {

constexpr std::size_t kTypeMax = 64;

se::value_t field(const se::value_t &msg, const char *key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return v;
  return se::value_t();
}

bool hex_digest(const std::string &s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

std::uint64_t chunks_for(std::uint64_t size) {
  return size / kSandboxChunk + (size % kSandboxChunk != 0 ? 1 : 0);
}

std::string bytes_words(std::uint64_t n) { return std::to_string(n) + " bytes"; }

} // namespace

se::value_t SandboxBufferRef::to_value() const {
  std::vector<se::value_t> digests;
  digests.reserve(chunks.size());
  for (const std::string &d : chunks)
    digests.emplace_back(d);
  return se::make_dict({{"id", se::value_t(static_cast<std::int64_t>(id))},
                        {"type", se::value_t(type)},
                        {"size", se::value_t(static_cast<std::int64_t>(size))},
                        {"chunks", se::make_list(std::move(digests))}});
}

bool SandboxBufferRef::from_value(const se::value_t &v, SandboxBufferRef &out, std::string &why) {
  if (!std::holds_alternative<se::dict_ptr>(v.v)) {
    why = "a buffer that is not named by a map";
    return false;
  }
  const se::value_t id = field(v, "id"), type = field(v, "type"), size = field(v, "size"),
                    chunks = field(v, "chunks");
  const auto *i = std::get_if<std::int64_t>(&id.v);
  const auto *t = std::get_if<std::string>(&type.v);
  const auto *n = std::get_if<std::int64_t>(&size.v);
  const auto *l = std::get_if<se::list_ptr>(&chunks.v);
  if (!i || *i < 1 || !t || t->empty() || t->size() > kTypeMax || !n || *n < 0 || !l || !*l) {
    why = "a malformed buffer (its id, type, size or chunks)";
    return false;
  }
  const std::uint64_t want = chunks_for(static_cast<std::uint64_t>(*n));
  if ((*l)->size() != want) {
    why = "a buffer of " + bytes_words(static_cast<std::uint64_t>(*n)) + " named in " +
          std::to_string((*l)->size()) + " chunks, not " + std::to_string(want);
    return false;
  }
  SandboxBufferRef r;
  r.id = static_cast<std::uint64_t>(*i);
  r.type = *t;
  r.size = static_cast<std::uint64_t>(*n);
  r.chunks.reserve((*l)->size());
  for (const se::value_t &e : **l) {
    const auto *d = std::get_if<std::string>(&e.v);
    if (!d || !hex_digest(*d)) {
      why = "a buffer with a chunk digest that is not a sha256";
      return false;
    }
    r.chunks.push_back(*d);
  }
  out = std::move(r);
  return true;
}

SandboxBuffers::SandboxBuffers(Fetch fetch, std::uint64_t offered_max)
    : _fetch(std::move(fetch)), _offered_cap(offered_max), _offered_max(offered_max) {}

SandboxBuffers::~SandboxBuffers() = default;

bool SandboxBuffers::offer(const std::string &type, std::shared_ptr<const std::string> bytes,
                           SandboxBufferRef &ref, std::string &why) {
  if (!bytes)
    bytes = std::make_shared<const std::string>();
  if (type.empty() || type.size() > kTypeMax) {
    why = "a buffer type that is empty or past " + std::to_string(kTypeMax) + " bytes";
    return false;
  }
  if (_stopped.load()) {
    why = "it stopped";
    return false;
  }
  // The digests before the lock: hashing a large buffer takes a while.
  std::vector<std::string> digests;
  const std::uint64_t size = bytes->size();
  digests.reserve(chunks_for(size));
  for (std::uint64_t at = 0; at < size; at += kSandboxChunk) {
    const std::size_t n =
        static_cast<std::size_t>(std::min<std::uint64_t>(kSandboxChunk, size - at));
    digests.push_back(
        cvc::sha256_hex(reinterpret_cast<const unsigned char *>(bytes->data()) + at, n));
  }
  std::lock_guard<std::mutex> l(_mu);
  if (_offered_bytes + size > _offered_max || size > _offered_max) {
    why = "a buffer of " + bytes_words(size) + " with " + bytes_words(_offered_bytes) +
          " waiting for the other side already, past the " + bytes_words(_offered_max) +
          " that may wait";
    return false;
  }
  const std::uint64_t id = ++_next_id;
  for (std::size_t i = 0; i < digests.size(); ++i)
    _by_digest.emplace(digests[i], std::make_pair(id, i));
  ref.id = id;
  ref.type = type;
  ref.size = size;
  ref.chunks = digests;
  _offered[id] = Offered{std::move(bytes), std::move(digests)};
  _offered_bytes += size;
  ++_stats.offered;
  return true;
}

bool SandboxBuffers::chunk(const std::string &digest, std::vector<unsigned char> &out) {
  std::shared_ptr<const std::string> bytes;
  std::size_t index = 0;
  {
    std::lock_guard<std::mutex> l(_mu);
    const auto it = _by_digest.find(digest);
    if (it == _by_digest.end())
      return false;
    const auto o = _offered.find(it->second.first);
    if (o == _offered.end())
      return false;
    bytes = o->second.bytes;
    index = it->second.second;
    ++_stats.chunks_sent;
  }
  const std::size_t at = index * kSandboxChunk;
  const std::size_t n = std::min(kSandboxChunk, bytes->size() - at);
  out.assign(reinterpret_cast<const unsigned char *>(bytes->data()) + at,
             reinterpret_cast<const unsigned char *>(bytes->data()) + at + n);
  return true;
}

void SandboxBuffers::release(std::uint64_t id) {
  std::lock_guard<std::mutex> l(_mu);
  const auto o = _offered.find(id);
  if (o == _offered.end())
    return;
  for (const std::string &d : o->second.digests) {
    auto [first, last] = _by_digest.equal_range(d);
    for (auto it = first; it != last;) {
      if (it->second.first == id)
        it = _by_digest.erase(it);
      else
        ++it;
    }
  }
  _offered_bytes -= o->second.bytes->size();
  _offered.erase(o);
}

void SandboxBuffers::release_all() {
  std::lock_guard<std::mutex> l(_mu);
  _offered.clear();
  _by_digest.clear();
  _offered_bytes = 0;
}

std::uint64_t SandboxBuffers::offered_bytes() const {
  std::lock_guard<std::mutex> l(_mu);
  return _offered_bytes;
}

std::size_t SandboxBuffers::offered_count() const {
  std::lock_guard<std::mutex> l(_mu);
  return _offered.size();
}

void SandboxBuffers::set_offered_max(std::uint64_t bytes) {
  std::lock_guard<std::mutex> l(_mu);
  _offered_max = std::min(bytes, _offered_cap);
}

bool SandboxBuffers::pull(const SandboxBufferRef &ref, std::uint64_t max_bytes,
                          const cvc::buffer_caps &caps, std::string &out, std::string &why) {
  const auto refuse = [&](std::string words) {
    why = std::move(words);
    std::lock_guard<std::mutex> l(_mu);
    ++_stats.refused;
    return false;
  };
  if (_stopped.load())
    return refuse("it stopped");
  const bool typed = ref.type != kSandboxBytes;
  if (typed && !cvc::has_buffer_check(ref.type))
    return refuse("a buffer of a type the shell does not take ('" + ref.type.substr(0, kTypeMax) +
                  "')");
  if (ref.size > max_bytes)
    return refuse("a buffer of " + bytes_words(ref.size) + ", past the " + bytes_words(max_bytes) +
                  " that may be taken");
  if (ref.chunks.size() != chunks_for(ref.size))
    return refuse("a buffer of " + bytes_words(ref.size) + " named in " +
                  std::to_string(ref.chunks.size()) + " chunks");
  std::string bytes;
  bytes.reserve(static_cast<std::size_t>(ref.size));
  std::vector<unsigned char> got;
  for (std::size_t i = 0; i < ref.chunks.size(); ++i) {
    if (_stopped.load())
      return refuse("it stopped");
    const std::uint64_t at = std::uint64_t{i} * kSandboxChunk;
    const std::size_t want =
        static_cast<std::size_t>(std::min<std::uint64_t>(kSandboxChunk, ref.size - at));
    const std::string which =
        "chunk " + std::to_string(i + 1) + " of " + std::to_string(ref.chunks.size());
    got.clear();
    if (!_fetch || !_fetch(ref.chunks[i], got))
      return refuse(which + " did not come");
    if (got.size() != want)
      return refuse(which + " is " + bytes_words(got.size()) + ", not " + bytes_words(want));
    if (cvc::sha256_hex(got) != ref.chunks[i])
      return refuse(which + " does not match its digest");
    bytes.append(reinterpret_cast<const char *>(got.data()), got.size());
  }
  if (typed) {
    const cvc::buffer_check c = cvc::check_buffer(
        ref.type, reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), caps);
    if (!c.refusal.empty())
      return refuse(c.refusal);
  }
  out = std::move(bytes);
  std::lock_guard<std::mutex> l(_mu);
  ++_stats.pulled;
  _stats.bytes_pulled += ref.size;
  return true;
}

void SandboxBuffers::stop() {
  _stopped.store(true);
  release_all();
}

bool SandboxBuffers::stopped() const noexcept { return _stopped.load(); }

SandboxBufferStats SandboxBuffers::stats() const {
  std::lock_guard<std::mutex> l(_mu);
  return _stats;
}

} // namespace cvc::ariadne
