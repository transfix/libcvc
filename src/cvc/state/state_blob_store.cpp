/*
  Copyright 2025 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cvc/state/state_blob_store.h>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace cvc {

namespace {

// ---- Self-contained SHA-256 implementation (FIPS 180-4) ----
// This avoids a hard dependency on OpenSSL for the distributed-
// state layer. It is intentionally simple and unrolled-free; we
// can swap in a vectorized backend later behind sha256_hex().

constexpr std::uint32_t k_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u};

inline std::uint32_t rotr32(std::uint32_t x, std::uint32_t n) { return (x >> n) | (x << (32 - n)); }

void sha256_compress(std::uint32_t state[8], const unsigned char block[64]) {
  std::uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
           (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
           (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
           (static_cast<std::uint32_t>(block[i * 4 + 3]));
  }
  for (int i = 16; i < 64; ++i) {
    std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
  for (int i = 0; i < 64; ++i) {
    std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
    std::uint32_t ch = (e & f) ^ (~e & g);
    std::uint32_t temp1 = h + S1 + ch + k_sha256_k[i] + w[i];
    std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
    std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    std::uint32_t temp2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
}

std::string sha256_hex_impl(const unsigned char *data, std::size_t len) {
  std::uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  std::uint64_t total_bits = static_cast<std::uint64_t>(len) * 8u;

  // Process full 64-byte blocks.
  std::size_t i = 0;
  while (i + 64 <= len) {
    sha256_compress(state, data + i);
    i += 64;
  }
  // Final block(s): copy remainder, append 0x80, pad, append length.
  unsigned char buf[128] = {0};
  std::size_t rem = len - i;
  if (rem > 0)
    std::memcpy(buf, data + i, rem);
  buf[rem] = 0x80;
  std::size_t pad_end = (rem < 56) ? 56 : 120;
  for (int b = 7; b >= 0; --b) {
    buf[pad_end + b] = static_cast<unsigned char>(total_bits & 0xffu);
    total_bits >>= 8;
  }
  sha256_compress(state, buf);
  if (pad_end == 120)
    sha256_compress(state, buf + 64);

  static const char hex[] = "0123456789abcdef";
  std::string out;
  out.resize(64);
  for (int w = 0; w < 8; ++w) {
    std::uint32_t v = state[w];
    for (int b = 0; b < 4; ++b) {
      unsigned char byte = static_cast<unsigned char>((v >> (24 - b * 8)) & 0xffu);
      out[w * 8 + b * 2] = hex[byte >> 4];
      out[w * 8 + b * 2 + 1] = hex[byte & 0xf];
    }
  }
  return out;
}

} // anonymous namespace

std::string sha256_hex(const unsigned char *data, std::size_t len) {
  return sha256_hex_impl(data, len);
}

std::string sha256_hex(const std::vector<unsigned char> &bytes) {
  return sha256_hex_impl(bytes.data(), bytes.size());
}

sha256_hasher::sha256_hasher()
    : _state{0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
             0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u},
      _block{} {}

void sha256_hasher::update(const void *data, std::size_t len) {
  if (_done)
    throw std::logic_error("sha256_hasher: update after hex()");
  const unsigned char *p = static_cast<const unsigned char *>(data);
  _total += static_cast<std::uint64_t>(len);
  if (_fill > 0) {
    const std::size_t take = std::min<std::size_t>(len, 64 - _fill);
    std::memcpy(_block + _fill, p, take);
    _fill += take;
    p += take;
    len -= take;
    if (_fill < 64)
      return;
    sha256_compress(_state, _block);
    _fill = 0;
  }
  while (len >= 64) {
    sha256_compress(_state, p);
    p += 64;
    len -= 64;
  }
  if (len > 0) {
    std::memcpy(_block, p, len);
    _fill = len;
  }
}

std::string sha256_hasher::hex() {
  if (_done)
    throw std::logic_error("sha256_hasher: hex() twice");
  _done = true;
  std::uint64_t total_bits = _total * 8u;
  unsigned char buf[128] = {0};
  std::memcpy(buf, _block, _fill);
  buf[_fill] = 0x80;
  const std::size_t pad_end = (_fill < 56) ? 56 : 120;
  for (int b = 7; b >= 0; --b) {
    buf[pad_end + b] = static_cast<unsigned char>(total_bits & 0xffu);
    total_bits >>= 8;
  }
  sha256_compress(_state, buf);
  if (pad_end == 120)
    sha256_compress(_state, buf + 64);
  static const char hexd[] = "0123456789abcdef";
  std::string out(64, '0');
  for (int w = 0; w < 8; ++w)
    for (int b = 0; b < 4; ++b) {
      const unsigned char byte = static_cast<unsigned char>((_state[w] >> (24 - b * 8)) & 0xffu);
      out[w * 8 + b * 2] = hexd[byte >> 4];
      out[w * 8 + b * 2 + 1] = hexd[byte & 0xf];
    }
  return out;
}

// ---------------- memory_state_blob_store ----------------

memory_state_blob_store::memory_state_blob_store() : _bytes_stored(0) {}

memory_state_blob_store::~memory_state_blob_store() = default;

state_blob_ref memory_state_blob_store::put(const std::vector<unsigned char> &bytes,
                                            const std::string &codec) {
  std::string digest = sha256_hex(bytes);
  std::lock_guard<std::mutex> lk(_mutex);
  auto it = _blobs.find(digest);
  if (it == _blobs.end()) {
    _bytes_stored += bytes.size();
    _blobs.emplace(digest, bytes);
  }
  state_blob_ref ref;
  ref.digest = digest;
  ref.size_bytes = bytes.size();
  ref.codec = codec;
  return ref;
}

bool memory_state_blob_store::get(const std::string &digest,
                                  std::vector<unsigned char> &out) const {
  std::lock_guard<std::mutex> lk(_mutex);
  auto it = _blobs.find(digest);
  if (it == _blobs.end())
    return false;
  out = it->second;
  return true;
}

bool memory_state_blob_store::has(const std::string &digest) const {
  std::lock_guard<std::mutex> lk(_mutex);
  return _blobs.find(digest) != _blobs.end();
}

bool memory_state_blob_store::erase(const std::string &digest) {
  std::lock_guard<std::mutex> lk(_mutex);
  auto it = _blobs.find(digest);
  if (it == _blobs.end())
    return false;
  _bytes_stored -= it->second.size();
  _blobs.erase(it);
  return true;
}

std::size_t memory_state_blob_store::size() const {
  std::lock_guard<std::mutex> lk(_mutex);
  return _blobs.size();
}

std::uint64_t memory_state_blob_store::bytes_stored() const {
  std::lock_guard<std::mutex> lk(_mutex);
  return _bytes_stored;
}

std::vector<std::string> memory_state_blob_store::digests() const {
  std::lock_guard<std::mutex> lk(_mutex);
  std::vector<std::string> out;
  out.reserve(_blobs.size());
  for (const auto &kv : _blobs)
    out.push_back(kv.first);
  return out;
}

// ---------------- file_state_blob_store ----------------

file_state_blob_store::file_state_blob_store(const std::string &root_dir)
    : _root_dir(root_dir), _bytes_stored(0) {
  namespace fs = std::filesystem;
  fs::create_directories(_root_dir);
  scan_directory();
}

file_state_blob_store::~file_state_blob_store() = default;

std::string file_state_blob_store::blob_path(const std::string &digest) const {
  // git-style two-character prefix: <root>/ab/cdef0123...
  if (digest.size() < 3)
    return _root_dir + "/" + digest;
  return _root_dir + "/" + digest.substr(0, 2) + "/" + digest.substr(2);
}

void file_state_blob_store::scan_directory() {
  namespace fs = std::filesystem;
  if (!fs::exists(_root_dir))
    return;
  for (auto &prefix_entry : fs::directory_iterator(_root_dir)) {
    if (!prefix_entry.is_directory())
      continue;
    auto prefix = prefix_entry.path().filename().string();
    if (prefix.size() != 2)
      continue;
    for (auto &blob_entry : fs::directory_iterator(prefix_entry.path())) {
      if (!blob_entry.is_regular_file())
        continue;
      auto suffix = blob_entry.path().filename().string();
      auto digest = prefix + suffix;
      auto sz = static_cast<std::uint64_t>(blob_entry.file_size());
      _index.emplace(digest, sz);
      _bytes_stored += sz;
    }
  }
}

state_blob_ref file_state_blob_store::put(const std::vector<unsigned char> &bytes,
                                          const std::string &codec) {
  namespace fs = std::filesystem;
  std::string digest = sha256_hex(bytes);

  std::lock_guard<std::mutex> lk(_mutex);
  if (_index.find(digest) == _index.end()) {
    auto path = blob_path(digest);
    fs::create_directories(fs::path(path).parent_path());

    // Write to a temp file first, then rename for atomicity.
    auto tmp = path + ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary);
      if (!out)
        throw std::runtime_error("file_state_blob_store: cannot write " + tmp);
      out.write(reinterpret_cast<const char *>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    fs::rename(tmp, path);

    _index.emplace(digest, bytes.size());
    _bytes_stored += bytes.size();
  }

  state_blob_ref ref;
  ref.digest = digest;
  ref.size_bytes = bytes.size();
  ref.codec = codec;
  return ref;
}

bool file_state_blob_store::get(const std::string &digest, std::vector<unsigned char> &out) const {
  std::lock_guard<std::mutex> lk(_mutex);
  if (_index.find(digest) == _index.end())
    return false;

  auto path = blob_path(digest);
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in)
    return false;
  auto sz = static_cast<std::size_t>(in.tellg());
  in.seekg(0);
  out.resize(sz);
  in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(sz));
  return true;
}

bool file_state_blob_store::has(const std::string &digest) const {
  std::lock_guard<std::mutex> lk(_mutex);
  return _index.find(digest) != _index.end();
}

bool file_state_blob_store::erase(const std::string &digest) {
  namespace fs = std::filesystem;
  std::lock_guard<std::mutex> lk(_mutex);
  auto it = _index.find(digest);
  if (it == _index.end())
    return false;
  _bytes_stored -= it->second;
  _index.erase(it);
  auto path = blob_path(digest);
  std::error_code ec;
  fs::remove(path, ec);
  return true;
}

std::size_t file_state_blob_store::size() const {
  std::lock_guard<std::mutex> lk(_mutex);
  return _index.size();
}

std::uint64_t file_state_blob_store::bytes_stored() const {
  std::lock_guard<std::mutex> lk(_mutex);
  return _bytes_stored;
}

std::vector<std::string> file_state_blob_store::digests() const {
  std::lock_guard<std::mutex> lk(_mutex);
  std::vector<std::string> out;
  out.reserve(_index.size());
  for (const auto &kv : _index)
    out.push_back(kv.first);
  return out;
}

} // namespace cvc
