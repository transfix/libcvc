/*
  Copyright 2025 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_BLOB_STORE_H__
#define __CVC_STATE_BLOB_STORE_H__

#include <cstdint>
#include <cvc/core/namespace.h>
#include <cvc/state/state_change_journal.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cvc {

// ----------------
// cvc::state_blob_store
// ----------------
// Purpose:
//   Content-addressable storage for large payloads referenced by
//   state_blob_ref. Blob identity is the SHA-256 hex digest of the
//   contents. This is an abstract base class; the default
//   implementation is `memory_state_blob_store` which keeps bytes
//   in process memory. Later phases may add filesystem, object
//   storage, and zero-copy variants.
//
// Threading:
//   Implementations must be thread-safe. put/get/has/erase may be
//   called concurrently from multiple threads.
//
// Codec field:
//   The optional `codec` string on state_blob_ref is opaque to the
//   blob store. It is metadata for the codec registry and the
//   consuming peer; the store treats blobs as raw bytes.
//
class state_blob_store {
public:
  virtual ~state_blob_store() = default;

  // Store `bytes` and return a state_blob_ref describing it. If a
  // blob with the same content already exists the store is a no-op
  // and the existing ref is returned (with refcount semantics
  // implementation-defined; the in-memory default uses single-copy
  // dedup, no refcount).
  virtual state_blob_ref put(const std::vector<unsigned char> &bytes,
                             const std::string &codec = std::string()) = 0;

  // Retrieve the bytes for `digest`. Returns true on success and
  // writes the bytes to `out`. Returns false if not present.
  virtual bool get(const std::string &digest, std::vector<unsigned char> &out) const = 0;

  // True if the digest is known.
  virtual bool has(const std::string &digest) const = 0;

  // Remove a blob. Returns true if it was removed.
  virtual bool erase(const std::string &digest) = 0;

  // Number of distinct blobs.
  virtual std::size_t size() const = 0;

  // Sum of all blob byte sizes.
  virtual std::uint64_t bytes_stored() const = 0;

  // Snapshot of all known digests. Order is unspecified. The
  // default implementation is provided so existing concrete stores
  // need not override it; callers that want efficient enumeration
  // (e.g. for garbage collection) should provide a specialization.
  virtual std::vector<std::string> digests() const = 0;
};

// Compute the SHA-256 hex digest (lowercase) of `bytes`.
std::string sha256_hex(const std::vector<unsigned char> &bytes);
std::string sha256_hex(const unsigned char *data, std::size_t len);

// SHA-256 over bytes given a piece at a time: update() as often as needed, then hex() once (the
// lowercase digest sha256_hex gives for the same bytes in one piece). For large inputs that should
// not be copied into one buffer (a generated world's layers, world_spec.h's world_digest).
class sha256_hasher {
public:
  sha256_hasher();
  void update(const void *data, std::size_t len);
  void update(const std::string &bytes) { update(bytes.data(), bytes.size()); }
  // The digest. The hasher is spent: a later update() or hex() throws std::logic_error.
  std::string hex();

private:
  std::uint32_t _state[8];
  unsigned char _block[64];
  std::size_t _fill = 0;
  std::uint64_t _total = 0;
  bool _done = false;
};

// ----------------
// cvc::memory_state_blob_store
// ----------------
// Purpose:
//   In-process content-addressed blob store. All bytes live in RAM.
//   Suitable for tests, small payloads, and as a first-tier cache.
class memory_state_blob_store : public state_blob_store {
public:
  memory_state_blob_store();
  ~memory_state_blob_store() override;

  state_blob_ref put(const std::vector<unsigned char> &bytes,
                     const std::string &codec = std::string()) override;
  bool get(const std::string &digest, std::vector<unsigned char> &out) const override;
  bool has(const std::string &digest) const override;
  bool erase(const std::string &digest) override;
  std::size_t size() const override;
  std::uint64_t bytes_stored() const override;
  std::vector<std::string> digests() const override;

private:
  mutable std::mutex _mutex;
  std::unordered_map<std::string, std::vector<unsigned char>> _blobs;
  std::uint64_t _bytes_stored;
};

// ----------------
// cvc::file_state_blob_store
// ----------------
// Purpose:
//   Filesystem-backed content-addressed blob store. Blobs are stored
//   as individual files under a root directory using a git-style
//   two-character prefix layout:
//
//     <root>/ab/cdef0123456789...
//
//   The file name is the full SHA-256 hex digest. The first two
//   characters form a subdirectory to avoid very large directories.
//
//   On construction the store scans the root directory and populates
//   an in-memory index of known digests and sizes. All I/O is
//   synchronous; gets read from disk on every call (no in-memory
//   cache beyond the index). Callers that need a read cache should
//   layer a memory_state_blob_store in front.
//
// Threading:
//   Thread-safe. All public methods may be called concurrently.
//
class file_state_blob_store : public state_blob_store {
public:
  // Construct with `root_dir` as the storage directory. Creates it
  // (and parents) if it does not exist.
  explicit file_state_blob_store(const std::string &root_dir);
  ~file_state_blob_store() override;

  state_blob_ref put(const std::vector<unsigned char> &bytes,
                     const std::string &codec = std::string()) override;
  bool get(const std::string &digest, std::vector<unsigned char> &out) const override;
  bool has(const std::string &digest) const override;
  bool erase(const std::string &digest) override;
  std::size_t size() const override;
  std::uint64_t bytes_stored() const override;
  std::vector<std::string> digests() const override;

  const std::string &root_dir() const noexcept { return _root_dir; }

private:
  std::string blob_path(const std::string &digest) const;
  void scan_directory();

  std::string _root_dir;
  mutable std::mutex _mutex;
  std::unordered_map<std::string, std::uint64_t> _index; // digest -> size
  std::uint64_t _bytes_stored;
};

} // namespace cvc

#endif // __CVC_STATE_BLOB_STORE_H__
