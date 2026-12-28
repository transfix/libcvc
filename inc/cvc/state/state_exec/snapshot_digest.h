/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// snapshot_digest.h — the checksum of program state that leaves one process for another: a
// snapshot a move sends (Ariadne's moves, docs/roadmap/ARIADNE_SHELL_SH17.md 4.14 and 4.15) and
// the snapshots the DSL's state verbs take. The sender computes it over the bytes it sends; the
// receiver computes it again over the bytes it got, and compares, before it restores anything.
//
// The digest is SHA-256 (cvc::sha256_hasher, state_blob_store.h), written "sha256:" and 64
// lowercase hex digits, so that a later change of algorithm shows on the wire. Over several parts
// each part is preceded by its length as 8 bytes, little-endian, so that ("ab", "c") and ("a",
// "bc") give different digests.

#ifndef CVC_STATE_EXEC_SNAPSHOT_DIGEST_H
#define CVC_STATE_EXEC_SNAPSHOT_DIGEST_H

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace cvc::state_exec {

// "sha256:" and the SHA-256 of `bytes`, 64 lowercase hex digits.
std::string snapshot_digest(std::string_view bytes);
// The same over `parts` in order, each preceded by its length (8 bytes, little-endian).
std::string snapshot_digest(std::span<const std::string_view> parts);
std::string snapshot_digest(std::initializer_list<std::string_view> parts);

// The digest shortened for a message: "sha256:" and its first 12 hex digits (the whole of a
// digest that is not one).
std::string short_digest(std::string_view digest);

// "" when `got` (the receiver's digest) is `sent` (the sender's), else why not:
// "checksum mismatch: sent sha256:0123456789ab, got sha256:ba9876543210". A missing digest is a
// mismatch too ("checksum missing").
std::string check_snapshot_digest(std::string_view sent, std::string_view got);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_SNAPSHOT_DIGEST_H
