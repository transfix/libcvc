/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// snapshot_digest.cpp — the checksum of moved program state (snapshot_digest.h).

#include <cstdint>
#include <cvc/state/state_blob_store.h>
#include <cvc/state/state_exec/snapshot_digest.h>
#include <vector>

namespace cvc::state_exec {

namespace {

constexpr std::string_view kPrefix = "sha256:";

} // namespace

std::string snapshot_digest(std::string_view bytes) {
  cvc::sha256_hasher h;
  h.update(bytes.data(), bytes.size());
  return std::string(kPrefix) + h.hex();
}

std::string snapshot_digest(std::span<const std::string_view> parts) {
  cvc::sha256_hasher h;
  for (const std::string_view part : parts) {
    unsigned char size[8];
    std::uint64_t n = part.size();
    for (unsigned char &b : size) {
      b = static_cast<unsigned char>(n & 0xff);
      n >>= 8;
    }
    h.update(size, sizeof size);
    h.update(part.data(), part.size());
  }
  return std::string(kPrefix) + h.hex();
}

std::string snapshot_digest(std::initializer_list<std::string_view> parts) {
  const std::vector<std::string_view> all(parts);
  return snapshot_digest(std::span<const std::string_view>(all));
}

std::string short_digest(std::string_view digest) {
  if (digest.size() == kPrefix.size() + 64 && digest.substr(0, kPrefix.size()) == kPrefix)
    return std::string(digest.substr(0, kPrefix.size() + 12));
  return std::string(digest);
}

std::string check_snapshot_digest(std::string_view sent, std::string_view got) {
  if (sent.empty() || got.empty())
    return "checksum missing";
  if (sent == got)
    return std::string();
  return "checksum mismatch: sent " + short_digest(sent) + ", got " + short_digest(got);
}

} // namespace cvc::state_exec
