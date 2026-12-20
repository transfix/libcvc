// relay_stream_e2ee.cpp — see the header: a relay byte stream's end-to-end encryption (X9).

#include <algorithm>
#include <cstdint>
#include <cvc/state/relay_stream_e2ee.h>
#include <cvc/state/state_device_key.h>
#include <string>
#include <utility>

#ifdef CVC_HAVE_SODIUM
#include <sodium.h>
#endif

namespace cvc {

namespace {

const char kLabel[] = "cvc-x9-v1";
const char kFingerprintLabel[] = "cvc-x9-fingerprint-v1";
constexpr unsigned char kHelloVersion = 1;

void put_part(std::string &m, const std::string &part) {
  const std::uint32_t n = static_cast<std::uint32_t>(part.size());
  for (int shift = 24; shift >= 0; shift -= 8)
    m.push_back(static_cast<char>((n >> shift) & 0xff));
  m += part;
}

#ifdef CVC_HAVE_SODIUM
const unsigned char *u8(std::string_view s) {
  return reinterpret_cast<const unsigned char *>(s.data());
}
unsigned char *u8(std::string &s) { return reinterpret_cast<unsigned char *>(s.data()); }
#endif

} // namespace

bool relay_stream_e2ee_available() noexcept {
#ifdef CVC_HAVE_SODIUM
  return device_keys_available() && sodium_init() >= 0;
#else
  return false;
#endif
}

std::string x9_signed_message(const std::string &stream_id, bool opener, const std::string &own_pid,
                              const std::string &peer_pid, const std::string &device_key,
                              const std::string &ephemeral, const std::string &tag) {
  std::string m = kLabel;
  for (const std::string &part : {stream_id, std::string(opener ? "opener" : "receiver"), own_pid,
                                  peer_pid, device_key, ephemeral, tag})
    put_part(m, part);
  return m;
}

struct x9_session::impl {
  std::string stream_id, own_pid, peer_pid, tag;
  bool opener = false;
  std::string device_key, hello, peer_key;
  bool ready = false, has_header = false, failed = false;
#ifdef CVC_HAVE_SODIUM
  unsigned char pk[crypto_kx_PUBLICKEYBYTES] = {};
  unsigned char sk[crypto_kx_SECRETKEYBYTES] = {};
  unsigned char key[crypto_secretstream_xchacha20poly1305_KEYBYTES] = {};
  crypto_secretstream_xchacha20poly1305_state st{};
  ~impl() {
    sodium_memzero(sk, sizeof sk);
    sodium_memzero(key, sizeof key);
    sodium_memzero(&st, sizeof st);
  }
#endif
};

x9_session::x9_session() : _impl(new impl()) {}
x9_session::~x9_session() = default;

std::unique_ptr<x9_session> x9_session::start(const state_device_signer &signer,
                                              const std::string &stream_id, bool opener,
                                              const std::string &own_pid,
                                              const std::string &peer_pid, const std::string &tag) {
#ifdef CVC_HAVE_SODIUM
  if (!relay_stream_e2ee_available() || signer.public_key().size() != kX9DeviceKeyBytes)
    return nullptr;
  std::unique_ptr<x9_session> s(new x9_session());
  impl &m = *s->_impl;
  m.stream_id = stream_id;
  m.own_pid = own_pid;
  m.peer_pid = peer_pid;
  m.tag = tag;
  m.opener = opener;
  m.device_key = signer.public_key();
  if (crypto_kx_keypair(m.pk, m.sk) != 0)
    return nullptr;
  const std::string eph(reinterpret_cast<const char *>(m.pk), sizeof m.pk);
  const std::string sig =
      signer.sign(x9_signed_message(stream_id, opener, own_pid, peer_pid, m.device_key, eph, tag));
  if (sig.size() != 64)
    return nullptr;
  m.hello.reserve(kX9HelloBytes);
  m.hello.push_back(static_cast<char>(kHelloVersion));
  m.hello += m.device_key;
  m.hello += eph;
  m.hello += sig;
  return s;
#else
  (void)signer;
  (void)stream_id;
  (void)opener;
  (void)own_pid;
  (void)peer_pid;
  (void)tag;
  return nullptr;
#endif
}

const std::string &x9_session::hello() const { return _impl->hello; }
const std::string &x9_session::device_key() const { return _impl->device_key; }
bool x9_session::opener() const { return _impl->opener; }
bool x9_session::ready() const { return _impl->ready; }
const std::string &x9_session::peer_key() const { return _impl->peer_key; }

std::string x9_session::finish(const std::string &peer_hello, const std::string &peer_key) {
#ifdef CVC_HAVE_SODIUM
  impl &m = *_impl;
  if (m.ready)
    return "the handshake is done already";
  const std::string &peer = m.peer_pid;
  if (peer_hello.size() != kX9HelloBytes ||
      static_cast<unsigned char>(peer_hello[0]) != kHelloVersion)
    return peer + "'s handshake is not an X9 handshake";
  if (peer_key.size() != kX9DeviceKeyBytes)
    return "no device key is published for " + peer;
  const std::string their_key = peer_hello.substr(1, 32);
  const std::string their_eph = peer_hello.substr(33, 32);
  const std::string their_sig = peer_hello.substr(65, 64);
  if (sodium_memcmp(u8(their_key), u8(peer_key), kX9DeviceKeyBytes) != 0)
    return "the device key in " + peer + "'s handshake is not the one the relay published for it";
  // The peer signed with its own role, and its pid first.
  if (!verify_device_proof(
          peer_key,
          x9_signed_message(m.stream_id, !m.opener, peer, m.own_pid, their_key, their_eph, m.tag),
          their_sig))
    return peer + "'s handshake is not signed by its device key";
  unsigned char rx[crypto_kx_SESSIONKEYBYTES], tx[crypto_kx_SESSIONKEYBYTES];
  const int made = m.opener ? crypto_kx_client_session_keys(rx, tx, m.pk, m.sk, u8(their_eph))
                            : crypto_kx_server_session_keys(rx, tx, m.pk, m.sk, u8(their_eph));
  sodium_memzero(m.sk, sizeof m.sk);
  if (made != 0) {
    sodium_memzero(rx, sizeof rx);
    sodium_memzero(tx, sizeof tx);
    return peer + "'s ephemeral key is not usable";
  }
  // The stream runs opener to receiver: the opener's tx is the receiver's rx.
  static_assert(sizeof m.key == crypto_kx_SESSIONKEYBYTES);
  std::copy(m.opener ? tx : rx, (m.opener ? tx : rx) + sizeof m.key, m.key);
  sodium_memzero(rx, sizeof rx);
  sodium_memzero(tx, sizeof tx);
  m.peer_key = peer_key;
  m.ready = true;
  return std::string();
#else
  (void)peer_hello;
  (void)peer_key;
  return "this build has no libsodium";
#endif
}

std::string x9_session::header() {
#ifdef CVC_HAVE_SODIUM
  impl &m = *_impl;
  if (!m.ready || !m.opener || m.has_header || m.failed) // failed: wiped, its key with it
    return std::string();
  std::string h(crypto_secretstream_xchacha20poly1305_HEADERBYTES, '\0');
  static_assert(crypto_secretstream_xchacha20poly1305_HEADERBYTES == kX9HeaderBytes);
  const int made = crypto_secretstream_xchacha20poly1305_init_push(&m.st, u8(h), m.key);
  sodium_memzero(m.key, sizeof m.key); // the state holds what it needs
  if (made != 0)
    return std::string();
  m.has_header = true;
  return h;
#else
  return std::string();
#endif
}

std::string x9_session::seal(std::string_view plaintext, bool final) {
#ifdef CVC_HAVE_SODIUM
  impl &m = *_impl;
  if (!m.has_header || !m.opener || m.failed)
    return std::string();
  static_assert(crypto_secretstream_xchacha20poly1305_ABYTES == kX9ChunkOverhead);
  std::string out(plaintext.size() + crypto_secretstream_xchacha20poly1305_ABYTES, '\0');
  unsigned long long n = 0;
  if (crypto_secretstream_xchacha20poly1305_push(
          &m.st, u8(out), &n, u8(plaintext), plaintext.size(), nullptr, 0,
          final ? crypto_secretstream_xchacha20poly1305_TAG_FINAL
                : crypto_secretstream_xchacha20poly1305_TAG_MESSAGE) != 0)
    return std::string();
  out.resize(static_cast<std::size_t>(n));
  return out;
#else
  (void)plaintext;
  (void) final;
  return std::string();
#endif
}

bool x9_session::take_header(std::string_view header) {
#ifdef CVC_HAVE_SODIUM
  impl &m = *_impl;
  if (!m.ready || m.opener || m.has_header || m.failed || header.size() != kX9HeaderBytes)
    return false;
  const int made = crypto_secretstream_xchacha20poly1305_init_pull(&m.st, u8(header), m.key);
  sodium_memzero(m.key, sizeof m.key);
  if (made != 0)
    return false;
  m.has_header = true;
  return true;
#else
  (void)header;
  return false;
#endif
}

bool x9_session::open(std::string_view message, std::string &plaintext, bool &final) {
  final = false;
  plaintext.clear();
#ifdef CVC_HAVE_SODIUM
  impl &m = *_impl;
  if (!m.has_header || m.opener || m.failed ||
      message.size() < crypto_secretstream_xchacha20poly1305_ABYTES)
    return false;
  plaintext.resize(message.size() - crypto_secretstream_xchacha20poly1305_ABYTES);
  unsigned long long n = 0;
  unsigned char tag = 0;
  if (crypto_secretstream_xchacha20poly1305_pull(&m.st, u8(plaintext), &n, &tag, u8(message),
                                                 message.size(), nullptr, 0) != 0) {
    m.failed = true; // its state is spent: nothing after a bad message opens
    plaintext.clear();
    return false;
  }
  plaintext.resize(static_cast<std::size_t>(n));
  final = tag == crypto_secretstream_xchacha20poly1305_TAG_FINAL;
  return true;
#else
  (void)message;
  return false;
#endif
}

void x9_session::wipe() {
  impl &m = *_impl;
#ifdef CVC_HAVE_SODIUM
  sodium_memzero(m.sk, sizeof m.sk);
  sodium_memzero(m.key, sizeof m.key);
  sodium_memzero(&m.st, sizeof m.st);
#endif
  m.has_header = false;
  m.failed = true;
}

std::string x9_fingerprint(const std::string &key_a, const std::string &key_b) {
#ifdef CVC_HAVE_SODIUM
  if (key_a.size() != kX9DeviceKeyBytes || key_b.size() != kX9DeviceKeyBytes || sodium_init() < 0)
    return std::string();
  const bool a_first = key_a < key_b;
  std::string in = kFingerprintLabel;
  in += a_first ? key_a : key_b;
  in += a_first ? key_b : key_a;
  unsigned char h[20];
  crypto_generichash(h, sizeof h, u8(in), in.size(), nullptr, 0);
  char hex[41];
  sodium_bin2hex(hex, sizeof hex, h, sizeof h);
  std::string out;
  for (int i = 0; i < 40; ++i) {
    if (i && i % 5 == 0)
      out.push_back(' ');
    out.push_back(hex[i]);
  }
  return out;
#else
  (void)key_a;
  (void)key_b;
  return std::string();
#endif
}

} // namespace cvc
