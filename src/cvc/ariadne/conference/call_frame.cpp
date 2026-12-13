/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/conference/call_frame.h>
#ifdef CVC_HAVE_SODIUM
#include <sodium.h>
#endif

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

const char kHelloLabel[] = "cvc-call-v1";
const char kWrapLabel[] = "cvc-call-keys-v1";
const char kSafetyLabel[] = "cvc-call-safety-v1";
#ifdef CVC_HAVE_SODIUM
const char kKdfContext[] = "cvccall1"; // crypto_kdf_CONTEXTBYTES (8)
#endif

void put_be(std::string &m, std::uint64_t v, int bytes) {
  for (int shift = 8 * (bytes - 1); shift >= 0; shift -= 8)
    m.push_back(static_cast<char>((v >> shift) & 0xff));
}

// A part: its length (4 bytes, big-endian), then its bytes, as x9_signed_message frames its parts.
void put_part(std::string &m, std::string_view part) {
  put_be(m, part.size(), 4);
  m.append(part.data(), part.size());
}

std::string be(std::uint64_t v, int bytes) {
  std::string s;
  put_be(s, v, bytes);
  return s;
}

// The fewest bytes (1 to 8) that hold V.
int be_bytes(std::uint64_t v) {
  int n = 1;
  while (n < 8 && (v >> (8 * n)) != 0)
    ++n;
  return n;
}

#ifdef CVC_HAVE_SODIUM
const unsigned char *u8(std::string_view s) {
  return reinterpret_cast<const unsigned char *>(s.data());
}
#endif

} // namespace

bool call_frame_available() noexcept {
#ifdef CVC_HAVE_SODIUM
  return sodium_init() >= 0;
#else
  return false;
#endif
}

std::string call_hello_message(const std::string &call, const std::string &pid,
                               const std::string &token_digest, const std::string &device_key,
                               const std::string &ephemeral) {
  std::string m = kHelloLabel;
  for (const std::string *part : {&call, &pid, &token_digest, &device_key, &ephemeral})
    put_part(m, *part);
  return m;
}

std::string call_token_digest(const std::string &token) {
#ifdef CVC_HAVE_SODIUM
  if (!call_frame_available())
    return std::string();
  std::string d(32, '\0');
  crypto_generichash(reinterpret_cast<unsigned char *>(d.data()), d.size(), u8(token), token.size(),
                     nullptr, 0);
  return d;
#else
  (void)token;
  return std::string();
#endif
}

namespace {
std::string wrap_ad(const std::string &call, const std::string &from, const std::string &to,
                    std::uint32_t kid) {
  std::string ad = kWrapLabel;
  for (const std::string *part : {&call, &from, &to})
    put_part(ad, *part);
  put_be(ad, kid, 4);
  return ad;
}
} // namespace

std::string call_wrap_key(const std::string &pairwise, std::uint32_t kid, const std::string &key,
                          const std::string &call, const std::string &from, const std::string &to) {
#ifdef CVC_HAVE_SODIUM
  static_assert(crypto_aead_xchacha20poly1305_ietf_NPUBBYTES == 24);
  static_assert(crypto_aead_xchacha20poly1305_ietf_ABYTES == 16);
  static_assert(4 + 24 + kCallKeyBytes + 16 == kCallWrapBytes);
  if (!call_frame_available() || pairwise.size() != crypto_aead_xchacha20poly1305_ietf_KEYBYTES ||
      key.size() != kCallKeyBytes)
    return std::string();
  std::string out = be(kid, 4);
  unsigned char nonce[crypto_aead_xchacha20poly1305_ietf_NPUBBYTES];
  randombytes_buf(nonce, sizeof nonce);
  out.append(reinterpret_cast<const char *>(nonce), sizeof nonce);
  const std::string ad = wrap_ad(call, from, to, kid);
  std::string sealed(kCallKeyBytes + crypto_aead_xchacha20poly1305_ietf_ABYTES, '\0');
  unsigned long long n = 0;
  if (crypto_aead_xchacha20poly1305_ietf_encrypt(reinterpret_cast<unsigned char *>(sealed.data()),
                                                 &n, u8(key), key.size(), u8(ad), ad.size(),
                                                 nullptr, nonce, u8(pairwise)) != 0 ||
      n != sealed.size())
    return std::string();
  return out + sealed;
#else
  (void)pairwise;
  (void)kid;
  (void)key;
  (void)call;
  (void)from;
  (void)to;
  return std::string();
#endif
}

bool call_unwrap_key(const std::string &pairwise, std::string_view wrapped, const std::string &call,
                     const std::string &from, const std::string &to, std::uint32_t &kid,
                     std::string &key) {
#ifdef CVC_HAVE_SODIUM
  if (!call_frame_available() || pairwise.size() != crypto_aead_xchacha20poly1305_ietf_KEYBYTES ||
      wrapped.size() != kCallWrapBytes)
    return false;
  std::uint32_t k = 0;
  for (int i = 0; i < 4; ++i)
    k = (k << 8) | static_cast<unsigned char>(wrapped[i]);
  const unsigned char *nonce = u8(wrapped.substr(4, 24));
  const std::string_view sealed = wrapped.substr(28);
  const std::string ad = wrap_ad(call, from, to, k);
  std::string plain(kCallKeyBytes, '\0');
  unsigned long long n = 0;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(reinterpret_cast<unsigned char *>(plain.data()),
                                                 &n, nullptr, u8(sealed), sealed.size(), u8(ad),
                                                 ad.size(), nonce, u8(pairwise)) != 0 ||
      n != kCallKeyBytes) {
    sodium_memzero(plain.data(), plain.size());
    return false;
  }
  kid = k;
  key = std::move(plain);
  return true;
#else
  (void)pairwise;
  (void)wrapped;
  (void)call;
  (void)from;
  (void)to;
  (void)kid;
  (void)key;
  return false;
#endif
}

std::string call_sframe_header(std::uint64_t kid, std::uint64_t ctr) {
  std::string h(1, '\0');
  unsigned char config = 0;
  if (kid < 8)
    config |= static_cast<unsigned char>(kid << 4);
  else
    config |= static_cast<unsigned char>(0x80 | ((be_bytes(kid) - 1) << 4));
  if (ctr < 8)
    config |= static_cast<unsigned char>(ctr);
  else
    config |= static_cast<unsigned char>(0x08 | (be_bytes(ctr) - 1));
  h[0] = static_cast<char>(config);
  if (kid >= 8)
    put_be(h, kid, be_bytes(kid));
  if (ctr >= 8)
    put_be(h, ctr, be_bytes(ctr));
  return h;
}

bool call_sframe_parse(std::string_view payload, std::uint64_t &kid, std::uint64_t &ctr,
                       std::size_t &header_bytes) {
  if (payload.empty())
    return false;
  const unsigned char config = static_cast<unsigned char>(payload[0]);
  std::size_t at = 1;
  const auto field = [&](bool extended, unsigned v, std::uint64_t &out) {
    if (!extended) {
      out = v;
      return true;
    }
    const std::size_t len = v + 1;
    if (payload.size() < at + len)
      return false;
    std::uint64_t x = 0;
    for (std::size_t i = 0; i < len; ++i)
      x = (x << 8) | static_cast<unsigned char>(payload[at + i]);
    at += len;
    out = x;
    return true;
  };
  std::uint64_t k = 0, c = 0;
  if (!field((config & 0x80) != 0, (config >> 4) & 0x07, k) ||
      !field((config & 0x08) != 0, config & 0x07, c))
    return false;
  kid = k;
  ctr = c;
  header_bytes = at;
  return true;
}

call_frame_key::call_frame_key(const std::string &sender_key) {
#ifdef CVC_HAVE_SODIUM
  static_assert(crypto_kdf_CONTEXTBYTES == sizeof kKdfContext - 1);
  if (!call_frame_available() || sender_key.size() != crypto_kdf_KEYBYTES)
    return;
  unsigned char salt16[16];
  if (crypto_kdf_derive_from_key(key.data(), key.size(), 1, kKdfContext, u8(sender_key)) != 0 ||
      crypto_kdf_derive_from_key(salt16, sizeof salt16, 2, kKdfContext, u8(sender_key)) != 0) {
    sodium_memzero(key.data(), key.size());
    sodium_memzero(salt16, sizeof salt16);
    return;
  }
  std::memcpy(salt.data(), salt16, salt.size());
  sodium_memzero(salt16, sizeof salt16);
  ok = true;
#else
  (void)sender_key;
#endif
}

call_frame_key::~call_frame_key() {
#ifdef CVC_HAVE_SODIUM
  sodium_memzero(key.data(), key.size());
  sodium_memzero(salt.data(), salt.size());
#endif
}

std::array<unsigned char, 12> call_frame_nonce(const call_frame_key &k, std::uint64_t ctr) {
  std::array<unsigned char, 12> n = k.salt;
  for (int i = 0; i < 8; ++i)
    n[11 - i] ^= static_cast<unsigned char>((ctr >> (8 * i)) & 0xff);
  return n;
}

std::string call_frame_ad(std::string_view header, const std::string &call, const media_frame &f) {
  std::string ad(header);
  put_part(ad, call);
  put_part(ad, f.origin_node_id);
  put_part(ad, f.stream_id);
  put_part(ad, f.codec);
  put_part(ad, be(f.width, 4));
  put_part(ad, be(f.height, 4));
  put_part(ad, be(f.layer & 0xff, 1));
  put_part(ad, be(static_cast<std::uint64_t>(f.seq), 8));
  std::uint64_t pts = 0;
  static_assert(sizeof pts == sizeof f.pts_seconds);
  std::memcpy(&pts, &f.pts_seconds, sizeof pts);
  put_part(ad, be(pts, 8));
  put_part(ad, be(f.sample_rate, 4));
  put_part(ad, be(f.channels, 4));
  return ad;
}

bool call_frame_seal(const call_frame_key &k, std::uint64_t kid, std::uint64_t ctr,
                     const std::string &call, media_frame &f) {
#ifdef CVC_HAVE_SODIUM
  static_assert(crypto_aead_chacha20poly1305_ietf_ABYTES == kCallFrameTagBytes);
  static_assert(crypto_aead_chacha20poly1305_ietf_NPUBBYTES == 12);
  if (!k.ok || f.layer > kCallLayerMax)
    return false;
  const std::string header = call_sframe_header(kid, ctr);
  const std::string ad = call_frame_ad(header, call, f);
  const std::array<unsigned char, 12> nonce = call_frame_nonce(k, ctr);
  std::vector<std::uint8_t> out(header.size() + f.payload.size() + kCallFrameTagBytes);
  std::memcpy(out.data(), header.data(), header.size());
  unsigned long long n = 0;
  if (crypto_aead_chacha20poly1305_ietf_encrypt(out.data() + header.size(), &n, f.payload.data(),
                                                f.payload.size(), u8(ad), ad.size(), nullptr,
                                                nonce.data(), k.key.data()) != 0 ||
      n != f.payload.size() + kCallFrameTagBytes)
    return false;
  sodium_memzero(f.payload.data(), f.payload.size());
  f.payload = std::move(out);
  return true;
#else
  (void)k;
  (void)kid;
  (void)ctr;
  (void)call;
  (void)f;
  return false;
#endif
}

bool call_frame_open(const call_frame_key &k, const std::string &call, media_frame &f) {
#ifdef CVC_HAVE_SODIUM
  if (!k.ok || f.layer > kCallLayerMax) // the layer's byte is injective: dropped before anything
    return false;
  const std::string_view payload(reinterpret_cast<const char *>(f.payload.data()),
                                 f.payload.size());
  std::uint64_t kid = 0, ctr = 0;
  std::size_t hb = 0;
  if (!call_sframe_parse(payload, kid, ctr, hb) || payload.size() < hb + kCallFrameTagBytes)
    return false;
  const std::string ad = call_frame_ad(payload.substr(0, hb), call, f);
  const std::array<unsigned char, 12> nonce = call_frame_nonce(k, ctr);
  std::vector<std::uint8_t> plain(payload.size() - hb - kCallFrameTagBytes);
  unsigned long long n = 0;
  if (crypto_aead_chacha20poly1305_ietf_decrypt(plain.data(), &n, nullptr, u8(payload.substr(hb)),
                                                payload.size() - hb, u8(ad), ad.size(),
                                                nonce.data(), k.key.data()) != 0 ||
      n != plain.size())
    return false;
  f.payload = std::move(plain);
  return true;
#else
  (void)k;
  (void)call;
  (void)f;
  return false;
#endif
}

std::string call_safety_code(const std::string &call, std::vector<std::string> device_keys) {
#ifdef CVC_HAVE_SODIUM
  if (!call_frame_available())
    return std::string();
  for (const std::string &k : device_keys)
    if (k.size() != kCallKeyBytes)
      return std::string();
  std::sort(device_keys.begin(), device_keys.end());
  device_keys.erase(std::unique(device_keys.begin(), device_keys.end()), device_keys.end());
  constexpr std::uint64_t kHalf = 10000000000ull;                // 10^10: each half is 10 digits
  constexpr std::uint64_t kBelow = (UINT64_MAX / kHalf) * kHalf; // no bias below this
  static_assert(kBelow == 18446744070000000000ull);
  for (unsigned retry = 0; retry < 256; ++retry) {
    std::string in = kSafetyLabel;
    if (retry > 0)
      in.push_back(static_cast<char>(retry));
    put_part(in, call);
    for (const std::string &k : device_keys)
      in += k;
    unsigned char h[64];
    crypto_generichash(h, sizeof h, u8(in), in.size(), nullptr, 0);
    std::uint64_t kept[2];
    int n = 0;
    for (int i = 0; i < 8 && n < 2; ++i) {
      std::uint64_t x = 0;
      for (int b = 0; b < 8; ++b)
        x = (x << 8) | h[8 * i + b];
      if (x < kBelow)
        kept[n++] = x;
    }
    if (n < 2)
      continue;
    char digits[21];
    std::snprintf(digits, sizeof digits, "%010llu%010llu",
                  static_cast<unsigned long long>(kept[0] % kHalf),
                  static_cast<unsigned long long>(kept[1] % kHalf));
    std::string out;
    for (int g = 0; g < 4; ++g) {
      if (g)
        out.push_back(' ');
      out.append(digits + 5 * g, 5);
    }
    return out;
  }
  return std::string();
#else
  (void)call;
  (void)device_keys;
  return std::string();
#endif
}

bool call_replay_window::fresh(std::uint64_t ctr) const noexcept {
  if (!_any || ctr > _top)
    return true;
  const std::uint64_t back = _top - ctr;
  return back < 64 && ((_seen >> back) & 1u) == 0;
}

void call_replay_window::accept(std::uint64_t ctr) noexcept {
  if (!_any) {
    _any = true;
    _top = ctr;
    _seen = 1;
    return;
  }
  if (ctr > _top) {
    const std::uint64_t ahead = ctr - _top;
    _seen = ahead >= 64 ? 0 : _seen << ahead;
    _seen |= 1;
    _top = ctr;
    return;
  }
  const std::uint64_t back = _top - ctr;
  if (back < 64)
    _seen |= std::uint64_t{1} << back;
}

} // namespace conference
} // namespace ariadne
} // namespace cvc
