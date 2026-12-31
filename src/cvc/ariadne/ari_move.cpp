/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ari_move.cpp — how two ari reach and know each other for a move (ari_move.h;
// ARIADNE_SHELL_SH17.md 4.15). The TCP link runs a reader and a writer thread per connection; the
// relay link is pumped on the frame thread. The handshake is the channel's, on the frame thread.

#include "../net/private_file.h" // the token file: made and read owner-only

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/ari_move.h>
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path, room_join
#include <cvc/ariadne/conference/room_streams.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hasher
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <utility>

#if !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#define CVC_ARI_MOVE_TCP 1
#include <boost/asio.hpp>
#if defined(_WIN32)
#include <process.h> // _getpid
#include <windows.h>
// windows.h first
#include <bcrypt.h> // BCryptGenRandom, without OpenSSL
#pragma comment(lib, "bcrypt.lib")
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#endif

namespace cvc::ariadne {

namespace se = cvc::state_exec;
namespace fs = std::filesystem;

namespace {

std::string trimmed(std::string s) {
  const auto blank = [](unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  while (!s.empty() && blank(static_cast<unsigned char>(s.back())))
    s.pop_back();
  std::size_t i = 0;
  while (i < s.size() && blank(static_cast<unsigned char>(s[i])))
    ++i;
  return s.substr(i);
}

// A cryptographic random source, for a token and a challenge: OpenSSL's, else the OS's
// (BCryptGenRandom, /dev/urandom). Empty when neither answers: nothing is made from a weaker one.
std::string strong_random(std::size_t n) {
  std::string out = cvc::device_random_bytes(n);
  if (out.size() == n)
    return out;
  out.assign(n, '\0');
#if defined(_WIN32)
  if (BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()),
                                       static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
    return out;
#elif !defined(__wasi__)
  std::ifstream in("/dev/urandom", std::ios::binary); // a browser's is crypto.getRandomValues
  if (in.read(out.data(), static_cast<std::streamsize>(n)))
    return out;
#endif
  return std::string();
}

// An id's bytes, which only need to differ: the strong source, else the library's.
std::string id_bytes(std::size_t n) {
  std::string out = strong_random(n);
  if (out.size() == n)
    return out;
  std::random_device rd;
  out.resize(n);
  for (char &c : out)
    c = static_cast<char>(rd() & 0xff);
  return out;
}

void put_length(std::string &out, std::size_t n) {
  for (int i = 0; i < 4; ++i)
    out += static_cast<char>((n >> (8 * i)) & 0xff);
}

// Compares without stopping at the first difference.
bool same_bytes(const std::string &a, const std::string &b) {
  if (a.size() != b.size())
    return false;
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

se::value_t field(const se::value_t &map, const char *key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&map.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return v;
  return se::value_t();
}

std::string text(const se::value_t &v) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return *s;
  if (const auto *b = std::get_if<se::bytes_value>(&v.v))
    return b->data;
  return std::string();
}

// What a spec names: env:VAR's value, or the first line of file:PATH (or PATH). A secret's file
// (a token, a seed) must be the user's alone (private_file::check_readable_by_owner_only).
std::string read_spec(const std::string &spec, std::string &out, bool &missing, bool secret) {
  missing = false;
  if (spec.rfind("env:", 0) == 0) {
    const char *v = std::getenv(spec.substr(4).c_str());
    if (!v || !*v)
      return "the environment has no " + spec.substr(4);
    out = trimmed(v);
    return std::string();
  }
  const std::string path = spec.rfind("file:", 0) == 0 ? spec.substr(5) : spec;
  std::error_code ec;
  if (!fs::exists(fs::u8path(path), ec)) {
    missing = true;
    return "no file " + path;
  }
  if (std::string why; secret && !cvc::net::private_file::check_readable_by_owner_only(
                                     fs::u8path(path), "the file", &why))
    return why;
  std::ifstream in(fs::u8path(path), std::ios::binary);
  if (!in)
    return "cannot read " + path;
  std::string first;
  std::getline(in, first);
  out = trimmed(first);
  return out.empty() ? "an empty file " + path : std::string();
}

std::string default_name() {
  std::string host = "ari";
#if defined(CVC_ARI_MOVE_TCP)
  boost::system::error_code ec;
  const std::string h = boost::asio::ip::host_name(ec);
  if (!ec && !h.empty())
    host = "ari@" + h;
#if defined(_WIN32)
  return host + " " + std::to_string(_getpid());
#else
  return host + " " + std::to_string(getpid());
#endif
#else
  return host + " (browser)";
#endif
}

} // namespace

// ── addresses and credentials ───────────────────────────────────────────────────────────────────

std::string parse_move_address(const std::string &text, MoveAddress &out) {
  out = MoveAddress{};
  out.text = text;
  if (text.rfind("relay:", 0) == 0) {
    out.kind = MoveAddress::Kind::relay;
    out.name = text.substr(6);
    if (out.name.empty())
      return "relay: needs a name (relay:NAME)";
    return std::string();
  }
  std::string host, port;
  if (!text.empty() && text.front() == '[') {
    const std::size_t close = text.find(']');
    if (close == std::string::npos || close + 1 >= text.size() || text[close + 1] != ':')
      return "'" + text + "' is not [HOST]:PORT";
    host = text.substr(1, close - 1);
    port = text.substr(close + 2);
  } else {
    const std::size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0)
      return "'" + text + "' is not HOST:PORT or relay:NAME";
    host = text.substr(0, colon);
    port = text.substr(colon + 1);
  }
  if (port.empty() || port.size() > 5 ||
      !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return "'" + text + "' has no port";
  const unsigned long p = std::strtoul(port.c_str(), nullptr, 10);
  if (p > 65535)
    return "'" + text + "' has a port past 65535";
  out.host = host;
  out.port = static_cast<std::uint16_t>(p);
#if !defined(CVC_ARI_MOVE_TCP)
  return "a browser page cannot reach " + text + ": name a relay (relay:NAME)";
#else
  return std::string();
#endif
}

std::string move_hex(const std::string &bytes) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const unsigned char b : bytes) {
    out += digits[b >> 4];
    out += digits[b & 15];
  }
  return out;
}

std::string move_unhex(const std::string &hex) {
  if (hex.size() % 2)
    return std::string();
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(hex.size() / 2);
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0)
      return std::string();
    out += static_cast<char>((hi << 4) | lo);
  }
  return out;
}

std::string read_move_token(const std::string &spec, bool create, std::string &token) {
  bool missing = false;
  std::string why = read_spec(spec, token, missing, true);
  if (why.empty() || !missing || !create)
    return why.empty() ? std::string() : "--move-token: " + why;
  const std::string path = spec.rfind("file:", 0) == 0 ? spec.substr(5) : spec;
  // 256 bits from a cryptographic source, in a file nobody else may read from the moment it
  // exists (private_file::create_new).
  const std::string bytes = strong_random(32);
  if (bytes.size() != 32)
    return "--move-token: this build has no cryptographic random source to make a token with; "
           "write 64 hex digits of your own to " +
           path;
  token = move_hex(bytes);
  bool existed = false;
  if (cvc::net::private_file::create_new(fs::u8path(path), token + "\n", "the token file", &why,
                                         &existed))
    return std::string();
  if (existed) // another ari made it first: take that one
    return (why = read_spec(spec, token, missing, true)).empty() ? std::string()
                                                                 : "--move-token: " + why;
  token.clear();
  return "--move-token: " + why;
}

std::string read_move_seed(const std::string &spec, std::string &seed) {
  if (spec == "device") {
    seed = cvc::load_device_seed();
    return seed.size() == 32 ? std::string()
                             : std::string("--move-key device: this host has no device key");
  }
  std::string hex;
  bool missing = false;
  if (std::string why = read_spec(spec, hex, missing, true); !why.empty())
    return "--move-key: " + why;
  seed = move_unhex(hex);
  return seed.size() == 32 ? std::string() : "--move-key: not 64 hex digits (a 32-byte seed)";
}

std::string read_move_trust(const std::string &spec, std::vector<std::string> &keys) {
  if (const std::string key = move_unhex(spec); key.size() == 32) {
    keys.push_back(key);
    return std::string();
  }
  std::ifstream in(fs::u8path(spec.rfind("file:", 0) == 0 ? spec.substr(5) : spec));
  if (!in)
    return "--move-trust: '" + spec + "' is neither a public key (64 hex digits) nor a file";
  std::string line;
  std::size_t n = 0;
  while (std::getline(in, line)) {
    line = trimmed(line.substr(0, line.find('#')));
    if (line.empty())
      continue;
    const std::string key = move_unhex(line.substr(0, line.find_first_of(" \t")));
    if (key.size() != 32)
      return "--move-trust: '" + line + "' in " + spec + " is not a public key";
    keys.push_back(key);
    ++n;
  }
  return n ? std::string() : "--move-trust: " + spec + " lists no key";
}

namespace {
constexpr const char *kKeyScope = "cvc-ari-move"; // the key a seed gives for moves
}

std::string move_public_key(const std::string &seed) {
  const auto signer = cvc::state_device_signer::derive(seed, kKeyScope);
  return signer ? signer->public_key() : std::string();
}

std::string move_proof_message(const std::string &nonce, const std::string &from,
                               const std::string &to) {
  std::string out = "cvc-ari-move-v1";
  for (const std::string *part : {&nonce, &from, &to}) {
    put_length(out, part->size());
    out += *part;
  }
  return out;
}

std::string move_hmac(const std::string &key, const std::string &message) {
  std::string k = key.size() > 64 ? move_unhex([&] {
    cvc::sha256_hasher h;
    h.update(key);
    return h.hex();
  }())
                                  : key;
  k.resize(64, '\0');
  std::string inner_pad(64, '\0'), outer_pad(64, '\0');
  for (std::size_t i = 0; i < 64; ++i) {
    inner_pad[i] = static_cast<char>(k[i] ^ 0x36);
    outer_pad[i] = static_cast<char>(k[i] ^ 0x5c);
  }
  cvc::sha256_hasher inner;
  inner.update(inner_pad);
  inner.update(message);
  cvc::sha256_hasher outer;
  outer.update(outer_pad);
  outer.update(move_unhex(inner.hex()));
  return move_unhex(outer.hex());
}

// ── frames ──────────────────────────────────────────────────────────────────────────────────────

std::string encode_move_frame(const se::value_t &frame) {
  const std::string body = se::encode_cbor(frame);
  std::string out;
  out.reserve(body.size() + 4);
  put_length(out, body.size());
  out += body;
  return out;
}

bool MoveFrameReader::feed(const std::string &bytes) {
  if (!error_.empty())
    return false;
  buf_ += bytes;
  for (;;) {
    if (buf_.size() - taken_ < 4)
      break;
    std::size_t n = 0;
    for (int i = 0; i < 4; ++i)
      n |= static_cast<std::size_t>(static_cast<unsigned char>(buf_[taken_ + i])) << (8 * i);
    if (n > kAriMoveFrameMax) {
      error_ = "a frame of " + std::to_string(n) + " bytes, past the most a move sends";
      return false;
    }
    if (buf_.size() - taken_ - 4 < n)
      break;
    se::value_t v;
    try {
      v = se::decode_cbor(std::string_view(buf_).substr(taken_ + 4, n));
    } catch (const std::exception &e) {
      error_ = std::string("a frame that is not CBOR: ") + e.what();
      return false;
    }
    if (!std::get_if<se::dict_ptr>(&v.v)) {
      error_ = "a frame that is not a map";
      return false;
    }
    ready_.push_back(std::move(v));
    taken_ += 4 + n;
  }
  if (taken_ > (std::size_t{1} << 20) || taken_ == buf_.size()) {
    buf_.erase(0, taken_);
    taken_ = 0;
  }
  return true;
}

bool MoveFrameReader::next(se::value_t &out) {
  if (ready_.empty())
    return false;
  out = std::move(ready_.front());
  ready_.erase(ready_.begin());
  return true;
}

// ── the TCP link (native) ───────────────────────────────────────────────────────────────────────

#if defined(CVC_ARI_MOVE_TCP)
namespace {

namespace asio = boost::asio;
using tcp = asio::ip::tcp;

#if defined(_WIN32)
using native_socket = SOCKET;
#else
using native_socket = int;
#endif

// One connection's state, shared by its link and its two threads (which outlive the link when it
// goes first: they hold it until their socket call returns).
struct TcpShared {
  asio::io_context io;
  tcp::socket sock{io};
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::string> out; // frames to write
  MoveFrameReader reader;
  std::vector<se::value_t> in;
  bool up = false;
  bool open = true;
  bool closing = false; // close(): the writer sends what is queued, then shuts the socket
  std::string why;
  std::string peer;

  void fail(const std::string &w) {
    std::lock_guard<std::mutex> lock(m);
    if (open) {
      open = false;
      why = w;
    }
    cv.notify_all();
  }
  void shut() {
    boost::system::error_code ec;
    sock.shutdown(tcp::socket::shutdown_both, ec);
  }
};

void tcp_writer(std::shared_ptr<TcpShared> s) {
  const native_socket fd = s->sock.native_handle();
  for (;;) {
    std::string frame;
    {
      std::unique_lock<std::mutex> lock(s->m);
      s->cv.wait(lock, [&] { return !s->out.empty() || !s->open || s->closing; });
      if (s->out.empty() || !s->open)
        break;
      frame = std::move(s->out.front());
      s->out.pop_front();
    }
    std::size_t sent = 0;
    while (sent < frame.size()) {
#if defined(_WIN32)
      const int n = ::send(fd, frame.data() + sent, static_cast<int>(frame.size() - sent), 0);
#elif defined(MSG_NOSIGNAL)
      const ssize_t n = ::send(fd, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);
#else
      const ssize_t n = ::send(fd, frame.data() + sent, frame.size() - sent, 0);
#endif
      if (n <= 0) {
        s->fail("the connection to " + s->peer + " broke");
        s->shut();
        return;
      }
      sent += static_cast<std::size_t>(n);
    }
  }
  s->shut(); // closed, or closing with nothing left to send
}

void tcp_reader(std::shared_ptr<TcpShared> s) {
  const native_socket fd = s->sock.native_handle();
  std::string buf(64 << 10, '\0');
  for (;;) {
#if defined(_WIN32)
    const int n = ::recv(fd, buf.data(), static_cast<int>(buf.size()), 0);
#else
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
#endif
    if (n <= 0) {
      s->fail(n == 0 ? s->peer + " closed the connection"
                     : "the connection to " + s->peer + " broke");
      return;
    }
    std::lock_guard<std::mutex> lock(s->m);
    if (!s->reader.feed(buf.substr(0, static_cast<std::size_t>(n)))) {
      s->open = false;
      s->why = s->peer + " sent " + s->reader.error();
      s->cv.notify_all();
      s->shut();
      return;
    }
    se::value_t f;
    while (s->reader.next(f))
      s->in.push_back(std::move(f));
  }
}

class TcpLink final : public MoveLink {
public:
  explicit TcpLink(std::shared_ptr<TcpShared> s) : s_(std::move(s)) {}
  ~TcpLink() override { close("closed"); }

  // A dial: the connect and then the reads on a thread of its own, so the frame never waits.
  static std::unique_ptr<MoveLink> dial(const MoveAddress &a) {
    auto s = std::make_shared<TcpShared>();
    s->peer = a.text;
    std::thread([s, host = a.host, port = a.port] {
      boost::system::error_code ec;
      tcp::resolver resolver(s->io);
      const auto found = resolver.resolve(host, std::to_string(port), ec);
      if (!ec)
        asio::connect(s->sock, found, ec);
      if (ec) {
        s->fail("could not reach " + s->peer + ": " + ec.message());
        return;
      }
      {
        std::lock_guard<std::mutex> lock(s->m);
        if (!s->open) {
          s->shut();
          return;
        }
        s->up = true;
      }
      std::thread(tcp_writer, s).detach();
      tcp_reader(s);
    }).detach();
    return std::make_unique<TcpLink>(s);
  }
  // An accepted connection: up at once.
  static std::unique_ptr<MoveLink> accepted(std::shared_ptr<TcpShared> s) {
    s->up = true;
    std::thread(tcp_writer, s).detach();
    std::thread(tcp_reader, s).detach();
    return std::make_unique<TcpLink>(s);
  }

  bool send(const se::value_t &frame) override {
    std::string bytes = encode_move_frame(frame);
    std::lock_guard<std::mutex> lock(s_->m);
    if (!s_->open || s_->closing)
      return false;
    s_->out.push_back(std::move(bytes));
    s_->cv.notify_all();
    return true;
  }
  std::vector<se::value_t> take() override {
    std::lock_guard<std::mutex> lock(s_->m);
    return std::exchange(s_->in, {});
  }
  bool up() const override {
    std::lock_guard<std::mutex> lock(s_->m);
    return s_->up;
  }
  bool open() const override {
    std::lock_guard<std::mutex> lock(s_->m);
    return s_->open && !s_->closing;
  }
  std::string why() const override {
    std::lock_guard<std::mutex> lock(s_->m);
    return s_->why;
  }
  void close(const std::string &why) override {
    std::lock_guard<std::mutex> lock(s_->m);
    if (s_->closing || !s_->open)
      return;
    s_->closing = true; // what is queued still goes (a refusal), then the socket shuts
    s_->why = why;
    s_->cv.notify_all();
    if (!s_->up) // a dial not connected yet: it shuts the socket once it is
      s_->open = false;
  }
  std::string peer() const override { return s_->peer; }

private:
  std::shared_ptr<TcpShared> s_;
};

// The port a target accepts moves on: one thread accepting, until the listener goes.
struct TcpListener {
  asio::io_context io;
  tcp::acceptor acceptor{io};
  std::thread thread;
  std::atomic<bool> stopping{false};
  std::mutex m;
  std::vector<std::shared_ptr<TcpShared>> accepted;
  std::string bound; // HOST:PORT as bound

  std::string listen(const MoveAddress &a) {
    boost::system::error_code ec;
    const asio::ip::address addr =
        asio::ip::make_address(a.host == "localhost" ? "127.0.0.1" : a.host, ec);
    if (ec)
      return "--accept-moves: '" + a.host + "' is not an address to listen on";
    const tcp::endpoint at(addr, a.port);
    acceptor.open(at.protocol(), ec);
    if (!ec)
      acceptor.set_option(tcp::acceptor::reuse_address(false), ec);
    if (!ec)
      acceptor.bind(at, ec);
    if (!ec)
      acceptor.listen(asio::socket_base::max_listen_connections, ec);
    if (ec)
      return "--accept-moves: cannot listen on " + a.text + ": " + ec.message();
    const tcp::endpoint local = acceptor.local_endpoint(ec);
    bound = (local.address().is_v6() ? "[" + local.address().to_string() + "]"
                                     : local.address().to_string()) +
            ":" + std::to_string(local.port());
    thread = std::thread([this] {
      while (!stopping) {
        auto s = std::make_shared<TcpShared>();
        boost::system::error_code e;
        acceptor.accept(s->sock, e);
        if (stopping)
          break;
        if (e)
          continue;
        tcp::endpoint remote = s->sock.remote_endpoint(e);
        s->peer = e ? std::string("a peer")
                    : remote.address().to_string() + ":" + std::to_string(remote.port());
        std::lock_guard<std::mutex> lock(m);
        accepted.push_back(std::move(s));
      }
    });
    return std::string();
  }
  ~TcpListener() {
    stopping = true;
    if (thread.joinable()) {
      boost::system::error_code ec;
      const tcp::endpoint at = acceptor.local_endpoint(ec);
      if (!ec) { // wake its accept with a connection of our own
        asio::io_context wake_io;
        tcp::socket wake(wake_io);
        const asio::ip::address to = at.address().is_unspecified()
                                         ? asio::ip::address(asio::ip::make_address("127.0.0.1"))
                                         : at.address();
        wake.connect(tcp::endpoint(to, at.port()), ec);
      }
      thread.join();
    }
  }
};

} // namespace
#endif // CVC_ARI_MOVE_TCP

// ── the relay link (native and browser) ─────────────────────────────────────────────────────────

namespace {

using conference::room_stream_client;

// The window a move's receiving end grants (the relay's largest, relay_stream_limits).
constexpr std::uint64_t kRelayWindow = std::uint64_t{4} << 20;

// One link's two streams. The host's pump gives a dialed link its back stream, by the link's id.
struct RelayState {
  std::shared_ptr<room_stream_client> client;
  std::string id;          // the link's: each stream's meta
  std::string peer_pid;    // the other end
  std::string peer_text;   // what messages call it
  std::string out_h, in_h; // this end's stream and the other end's
  std::string pending;     // frames not sent yet, as bytes
  MoveFrameReader reader;
  std::vector<se::value_t> in;
  bool open = true;
  bool closing = false;
  std::string why;
  // The outcome of open(), which comes on another thread.
  std::mutex m;
  bool opened = false;
  std::string refused;
};

class RelayLink final : public MoveLink {
public:
  explicit RelayLink(std::shared_ptr<RelayState> s) : s_(std::move(s)) {}
  ~RelayLink() override { close("closed"); }

  bool send(const se::value_t &frame) override {
    if (!s_->open || s_->closing)
      return false;
    s_->pending += encode_move_frame(frame);
    return true;
  }
  std::vector<se::value_t> take() override { return std::exchange(s_->in, {}); }
  bool up() const override {
    std::lock_guard<std::mutex> lock(s_->m);
    return s_->opened && !s_->in_h.empty();
  }
  bool open() const override { return s_->open && !s_->closing; }
  std::string why() const override { return s_->why; }
  void close(const std::string &why) override {
    if (!s_->open)
      return;
    if (!s_->closing) {
      s_->closing = true;
      s_->why = why;
    }
    flush();
    if (s_->pending.empty() || !s_->client) // all of it went (a refusal): now the streams end
      end(why);
  }
  std::string peer() const override { return s_->peer_text; }

  void pump() override {
    RelayState &s = *s_;
    if (!s.open || !s.client)
      return;
    {
      std::lock_guard<std::mutex> lock(s.m);
      if (!s.refused.empty()) {
        s.open = false;
        s.why = s.peer_text + " refused the move's stream: " + s.refused;
        return;
      }
    }
    flush();
    if (s.closing && s.pending.empty()) {
      end(s.why);
      return;
    }
    if (!s.in_h.empty()) {
      const room_stream_client::read_result r = s.client->read(s.in_h);
      if (!r.bytes.empty() && !s.reader.feed(r.bytes)) {
        end(s.peer_text + " sent " + s.reader.error());
        return;
      }
      se::value_t f;
      while (s.reader.next(f))
        s.in.push_back(std::move(f));
      if (r.ended) {
        s.open = false;
        s.why = r.code == "done" ? s.peer_text + " closed the move"
                                 : s.peer_text + "'s stream ended (" + r.code +
                                       (r.reason.empty() ? "" : ": " + r.reason) + ")";
        s.client->close(s.out_h, "", s.why);
        return;
      }
    }
    room_stream_client::status st;
    if (!s.out_h.empty() && s.client->status_of(s.out_h, st) && st.state == "ended") {
      s.open = false;
      s.why = "the move's stream to " + s.peer_text + " ended (" + st.code +
              (st.reason.empty() ? "" : ": " + st.reason) + ")";
    }
  }

private:
  void flush() {
    RelayState &s = *s_;
    bool opened = false;
    {
      std::lock_guard<std::mutex> lock(s.m);
      opened = s.opened;
    }
    if (!opened || s.pending.empty() || s.out_h.empty())
      return;
    std::size_t taken = 0;
    std::string error;
    if (s.client->send(s.out_h, s.pending, taken, error) && taken)
      s.pending.erase(0, taken);
  }
  void end(const std::string &why) {
    RelayState &s = *s_;
    if (!s.open)
      return;
    s.open = false;
    if (s.why.empty())
      s.why = why;
    if (s.client) {
      if (!s.out_h.empty())
        s.client->close(s.out_h, "done", why);
      if (!s.in_h.empty())
        s.client->close(s.in_h, "done", why);
    }
  }
  std::shared_ptr<RelayState> s_;
};

// Open S's own stream to its peer, its outcome kept for its pump.
void open_out(const std::shared_ptr<RelayState> &s, const char *tag) {
  room_stream_client::open_options opts;
  opts.tag = tag;
  std::string error;
  s->out_h = s->client->open(
      s->peer_pid, s->id, opts,
      [weak = std::weak_ptr<RelayState>(s)](const room_stream_client::outcome &o) {
        if (const auto st = weak.lock()) {
          std::lock_guard<std::mutex> lock(st->m);
          if (o.ok)
            st->opened = true;
          else
            st->refused = o.code + (o.reason.empty() ? "" : ": " + o.reason);
        }
      },
      &error);
  if (s->out_h.empty()) {
    std::lock_guard<std::mutex> lock(s->m);
    s->refused = error.empty() ? "it could not be opened" : error;
  }
}

} // namespace

// ── the channel: the handshake ──────────────────────────────────────────────────────────────────

struct MoveChannel::Impl {
  std::unique_ptr<MoveLink> link;
  MoveCredentials creds;
  std::string self;
  bool sender = false;
  bool accepting = false;
  Phase phase = Phase::greeting;
  bool hello_sent = false;
  std::string why, peer_name, how, nonce;
  // The challenge both proved themselves on, kept for the offer's seal; the target's, the key
  // that proved the sender (empty for a token).
  std::string session, peer_key;
  std::vector<se::value_t> early; // frames since the welcome, for take()

  void fail(const std::string &w) {
    if (phase == Phase::closed)
      return;
    phase = Phase::closed;
    why = w;
    link->close(w);
  }
  void refuse(const std::string &w) {
    link->send(se::make_dict({{"k", se::value_t("refused")}, {"why", se::value_t(w)}}));
    fail("it refused " + (peer_name.empty() ? link->peer() : peer_name) + ": " + w);
  }
  void on_frame(const se::value_t &f) {
    const std::string k = text(field(f, "k"));
    if (phase == Phase::ready) {
      early.push_back(f);
      return;
    }
    if (k == "refused") {
      fail(link->peer() + " refused the move: " + text(field(f, "why")));
      return;
    }
    if (!sender && k == "hello") {
      peer_name = text(field(f, "from"));
      if (!accepting) {
        refuse("this ari does not accept moves");
        return;
      }
      nonce = strong_random(32);
      if (nonce.size() != 32) {
        refuse("this ari has no cryptographic random source for a challenge");
        return;
      }
      link->send(se::make_dict({{"k", se::value_t("challenge")},
                                {"nonce", se::value_t(se::bytes_value{nonce})},
                                {"to", se::value_t(self)}}));
      return;
    }
    if (sender && k == "challenge") {
      const std::string n = text(field(f, "nonce"));
      peer_name = text(field(f, "to"));
      if (n.size() != 32) {
        fail(link->peer() + " sent a challenge that is not 32 bytes");
        return;
      }
      const std::string message = move_proof_message(n, self, peer_name);
      session = n;
      std::vector<std::pair<std::string, se::value_t>> proof{{"k", se::value_t("proof")}};
      if (!creds.token.empty())
        proof.emplace_back("hmac", se::value_t(se::bytes_value{move_hmac(creds.token, message)}));
      if (!creds.seed.empty())
        if (const auto signer = cvc::state_device_signer::derive(creds.seed, kKeyScope)) {
          proof.emplace_back("key", se::value_t(se::bytes_value{signer->public_key()}));
          proof.emplace_back("sig", se::value_t(se::bytes_value{signer->sign(message)}));
        }
      if (creds.insecure)
        proof.emplace_back("insecure", se::value_t(true)); // it may prove nothing
      else if (proof.size() == 1) {
        fail("this ari has no --move-token or --move-key to prove itself to " + link->peer());
        return;
      }
      link->send(se::make_dict(std::move(proof)));
      return;
    }
    if (!sender && k == "proof" && !nonce.empty()) {
      const std::string message = move_proof_message(nonce, peer_name, self);
      session = nonce;
      nonce.clear(); // one proof per challenge
      const std::string hmac = text(field(f, "hmac"));
      const std::string key = text(field(f, "key")), sig = text(field(f, "sig"));
      if (!creds.token.empty() && !hmac.empty() &&
          same_bytes(hmac, move_hmac(creds.token, message)))
        how = "token";
      else if (key.size() == 32 && !sig.empty() &&
               std::find(creds.trusted.begin(), creds.trusted.end(), key) != creds.trusted.end() &&
               cvc::verify_device_proof(key, message, sig)) {
        how = "key " + move_hex(key).substr(0, 16);
        peer_key = key;
      }
      if (how.empty() && creds.insecure)
        how = "insecure"; // --move-insecure: taken with no proof of who sent it
      if (how.empty()) {
        const se::value_t said = field(f, "insecure");
        const bool *insecure = std::get_if<bool>(&said.v);
        refuse(insecure && *insecure
                   ? "this ari takes no move without a proof (it was not started with "
                     "--move-insecure)"
                   : "its proof did not check (neither this ari's token nor a key it trusts)");
        return;
      }
      link->send(se::make_dict({{"k", se::value_t("welcome")}, {"how", se::value_t(how)}}));
      phase = Phase::ready;
      return;
    }
    if (sender && k == "welcome") {
      how = text(field(f, "how"));
      phase = Phase::ready;
      return;
    }
    fail(link->peer() + " sent '" + k + "' before the move's handshake was done");
  }
};

std::unique_ptr<MoveChannel> MoveChannel::sender(std::unique_ptr<MoveLink> link,
                                                 const MoveCredentials &creds,
                                                 const std::string &self) {
  std::unique_ptr<MoveChannel> c(new MoveChannel());
  c->m_ = std::make_unique<Impl>();
  c->m_->link = std::move(link);
  c->m_->creds = creds;
  c->m_->self = self;
  c->m_->sender = true;
  return c;
}

std::unique_ptr<MoveChannel> MoveChannel::receiver(std::unique_ptr<MoveLink> link,
                                                   const MoveCredentials &creds,
                                                   const std::string &self, bool accepting) {
  std::unique_ptr<MoveChannel> c(new MoveChannel());
  c->m_ = std::make_unique<Impl>();
  c->m_->link = std::move(link);
  c->m_->creds = creds;
  c->m_->self = self;
  c->m_->accepting = accepting;
  return c;
}

MoveChannel::~MoveChannel() = default;

void MoveChannel::pump() {
  Impl &m = *m_;
  m.link->pump();
  if (m.phase == Phase::closed)
    return;
  if (m.sender && !m.hello_sent && m.link->up()) {
    m.link->send(se::make_dict({{"k", se::value_t("hello")},
                                {"v", se::value_t(std::int64_t{1})},
                                {"from", se::value_t(m.self)}}));
    m.hello_sent = true;
  }
  // Every frame that came goes through the handshake; once welcomed, frames wait for take().
  for (const se::value_t &f : m.link->take())
    m.on_frame(f);
  if (m.phase != Phase::closed && !m.link->open()) // what came before its end stays for take()
    m.fail(m.link->why().empty() ? "the link closed" : m.link->why());
}

MoveChannel::Phase MoveChannel::phase() const { return m_->phase; }
std::string MoveChannel::why() const { return m_->why; }
std::string MoveChannel::peer() const { return m_->link->peer(); }
std::string MoveChannel::peer_name() const { return m_->peer_name; }
std::string MoveChannel::how() const { return m_->how; }

bool MoveChannel::send(const se::value_t &frame) {
  return m_->phase == Phase::ready && m_->link->send(frame);
}

std::vector<se::value_t> MoveChannel::take() { return std::exchange(m_->early, {}); }

void MoveChannel::close(const std::string &why) { m_->fail(why); }

namespace {
// What a seal signs: the challenge and both names, as the proof did, then the checksum.
std::string seal_message(const std::string &session, const std::string &from, const std::string &to,
                         const std::string &digest) {
  std::string out = move_proof_message(session, from, to) + "seal";
  put_length(out, digest.size());
  return out + digest;
}
} // namespace

std::vector<std::pair<std::string, se::value_t>>
MoveChannel::seal(const std::string &digest) const {
  const Impl &m = *m_;
  std::vector<std::pair<std::string, se::value_t>> out;
  if (!m.sender || m.session.empty())
    return out;
  const std::string message = seal_message(m.session, m.self, m.peer_name, digest);
  if (!m.creds.token.empty())
    out.emplace_back("seal_hmac", se::value_t(se::bytes_value{move_hmac(m.creds.token, message)}));
  if (!m.creds.seed.empty())
    if (const auto signer = cvc::state_device_signer::derive(m.creds.seed, kKeyScope))
      out.emplace_back("seal_sig", se::value_t(se::bytes_value{signer->sign(message)}));
  return out;
}

bool MoveChannel::seal_ok(const se::value_t &offer, const std::string &digest) const {
  const Impl &m = *m_;
  if (m.sender || m.session.empty() || m.how.empty())
    return false;
  if (m.how == "insecure")
    return true; // nothing proved, so nothing to seal to: the checksum alone is checked
  const std::string message = seal_message(m.session, m.peer_name, m.self, digest);
  if (m.how == "token") {
    const std::string hmac = text(field(offer, "seal_hmac"));
    return !m.creds.token.empty() && !hmac.empty() &&
           same_bytes(hmac, move_hmac(m.creds.token, message));
  }
  const std::string sig = text(field(offer, "seal_sig"));
  return m.peer_key.size() == 32 && !sig.empty() &&
         cvc::verify_device_proof(m.peer_key, message, sig);
}

// ── the host ────────────────────────────────────────────────────────────────────────────────────

struct MoveHost::Impl {
  cvc::app *app = nullptr;
  Options o;
  MoveAddress accept;
  bool accepting = false;
  // Its relay's session, not owned: the host that joined it (ari's main) holds it and lets go of
  // it before its runtime goes, and the session leaves then. Held here, it lived on into ~app,
  // after the runtime, and its leave() wrote into what was freed (glibc aborted both ari of a
  // move through the relay as they exited).
  std::weak_ptr<conference::relay_session> relay;
  bool had_relay = false; // given one: a session that went is not one it never joined
#if defined(CVC_ARI_MOVE_TCP)
  std::unique_ptr<TcpListener> listener;
#endif
  std::map<std::string, std::weak_ptr<RelayState>> dialing; // by link id, for its back stream
  std::vector<std::unique_ptr<MoveChannel>> incoming;
  std::string published; // the participant path its name went under

  std::shared_ptr<room_stream_client> streams(const conference::relay_session &r) const {
    return r.joined() ? room_stream_client::for_app(*app) : nullptr;
  }
  static std::string participants(const std::string &room) {
    const std::string p = conference::room_participant_path(room, "x");
    return p.substr(0, p.size() - 2);
  }
};

std::shared_ptr<MoveHost> MoveHost::make(cvc::app &app, Options o,
                                         std::shared_ptr<conference::relay_session> relay,
                                         std::string &error) {
  std::shared_ptr<MoveHost> h(new MoveHost());
  h->m_ = std::make_shared<Impl>();
  Impl &m = *h->m_;
  m.app = &app;
  m.relay = relay;
  m.had_relay = relay != nullptr;
  if (o.name.empty())
    o.name = default_name();
  if (const char *t = std::getenv("CVC_ARI_MOVE_TEST"); t && *t)
    o.test = t;
  m.o = std::move(o);
  if (!m.o.accept.empty()) {
    if (std::string why = parse_move_address(m.o.accept, m.accept); !why.empty()) {
      error = "--accept-moves: " + why;
      return nullptr;
    }
    if (m.o.creds.token.empty() && m.o.creds.trusted.empty() && !m.o.creds.insecure) {
      error = "--accept-moves needs --move-token or --move-trust: a move runs another ari's "
              "program here, so it must prove who sent it (--move-insecure takes moves with no "
              "proof, for testing)";
      return nullptr;
    }
    if (m.accept.kind == MoveAddress::Kind::relay) {
      if (!relay) {
        error = "--accept-moves " + m.o.accept + " needs a relay (--relay)";
        return nullptr;
      }
    } else {
#if defined(CVC_ARI_MOVE_TCP)
      m.listener = std::make_unique<TcpListener>();
      if (std::string why = m.listener->listen(m.accept); !why.empty()) {
        error = why;
        return nullptr;
      }
#else
      error = "--accept-moves " + m.o.accept +
              ": a browser page takes moves through its relay only (relay:NAME)";
      return nullptr;
#endif
    }
    m.accepting = true;
  }
  if (!m.o.to.empty()) {
    MoveAddress to;
    if (std::string why = parse_move_address(m.o.to, to); !why.empty()) {
      error = "--move-to: " + why;
      return nullptr;
    }
    if (to.kind == MoveAddress::Kind::relay && !relay) {
      error = "--move-to " + m.o.to + " needs a relay (--relay)";
      return nullptr;
    }
    if (m.o.creds.token.empty() && m.o.creds.seed.empty() && !m.o.creds.insecure) {
      error = "--move-to needs --move-token or --move-key to prove this ari to the target "
              "(or --move-insecure on both, for testing)";
      return nullptr;
    }
  }
  return h;
}

MoveHost::~MoveHost() = default;

const MoveHost::Options &MoveHost::options() const { return m_->o; }

std::string MoveHost::accepting() const {
  const Impl &m = *m_;
  if (!m.accepting)
    return std::string();
#if defined(CVC_ARI_MOVE_TCP)
  if (m.listener)
    return m.listener->bound;
#endif
  return m.accept.text;
}

std::unique_ptr<MoveChannel> MoveHost::dial(const std::string &to, std::string &why) {
  Impl &m = *m_;
  MoveAddress a;
  if (why = parse_move_address(to, a); !why.empty())
    return nullptr;
  if (a.kind == MoveAddress::Kind::tcp) {
#if defined(CVC_ARI_MOVE_TCP)
    return MoveChannel::sender(TcpLink::dial(a), m.o.creds, m.o.name);
#else
    why = "a browser page reaches another ari through its relay only (relay:NAME)";
    return nullptr;
#endif
  }
  const std::shared_ptr<conference::relay_session> relay = m.relay.lock();
  const std::shared_ptr<room_stream_client> client = relay ? m.streams(*relay) : nullptr;
  if (!client) {
    why = relay         ? "its relay is not joined (" + relay->status() + ")"
          : m.had_relay ? std::string("its relay has gone")
                        : std::string("it joined no relay");
    return nullptr;
  }
  // The target's pid: the participant whose ari.moves is the name and who is in the room now. One
  // that left keeps its subtree, the name with it, for the relay's grace (arisrv
  // --leave-grace-s), marked presence.joined "0": an ari that exited or crashed, whose name a new
  // one may take meanwhile. Two present under one name are refused, not picked between.
  std::vector<std::string> here, gone;
  try {
    cvc::state &tree = cvc::state::instance(*m.app);
    if (cvc::state *all = tree.findDescendant(Impl::participants(relay->room())))
      for (const std::string &p : all->childNames()) {
        cvc::state *n = all->findDescendant(p + cvc::state::SEPARATOR + "ari" +
                                            cvc::state::SEPARATOR + "moves");
        if (!n || n->value() != a.name || p == relay->pid())
          continue;
        cvc::state *j = all->findDescendant(p + cvc::state::SEPARATOR + "presence" +
                                            cvc::state::SEPARATOR + "joined");
        (j && j->value() == "1" ? here : gone).push_back(p);
      }
  } catch (const std::exception &) {
  }
  if (here.size() > 1) {
    why = "more than one ari in room " + relay->room() + " accepts moves as '" + a.name +
          "' (pids " + here[0] + ", " + here[1] + (here.size() > 2 ? ", ..." : "") + ")";
    return nullptr;
  }
  if (here.empty()) {
    why = "no ari in room " + relay->room() + " accepts moves as '" + a.name + "'" +
          (gone.empty() ? std::string() : " now (pid " + gone[0] + " did, and has left)");
    return nullptr;
  }
  const std::string pid = here[0];
  auto s = std::make_shared<RelayState>();
  s->client = client;
  s->id = move_hex(id_bytes(12));
  s->peer_pid = pid;
  s->peer_text = to + " (pid " + pid + ")";
  open_out(s, kAriMoveTag);
  m.dialing[s->id] = s;
  return MoveChannel::sender(std::make_unique<RelayLink>(s), m.o.creds, m.o.name);
}

std::vector<std::unique_ptr<MoveChannel>> MoveHost::take_incoming() {
  Impl &m = *m_;
#if defined(CVC_ARI_MOVE_TCP)
  if (m.listener) {
    std::vector<std::shared_ptr<TcpShared>> got;
    {
      std::lock_guard<std::mutex> lock(m.listener->m);
      got.swap(m.listener->accepted);
    }
    for (auto &s : got)
      m.incoming.push_back(
          MoveChannel::receiver(TcpLink::accepted(std::move(s)), m.o.creds, m.o.name, true));
  }
#endif
  return std::exchange(m.incoming, {});
}

void MoveHost::pump() {
  Impl &m = *m_;
  const std::shared_ptr<conference::relay_session> relay = m.relay.lock();
  const std::shared_ptr<room_stream_client> client = relay ? m.streams(*relay) : nullptr;
  if (!client)
    return;
  client->reserve_tag(kAriMoveTag);
  client->reserve_tag(kAriMoveBackTag);
  // A relay lets the room's present participants stream to each other (arisrv's roster): this ari
  // is one while it moves through the relay, as a document's (room-join) makes it.
  try {
    const std::string joined = conference::room_participant_path(relay->room(), relay->pid()) +
                               cvc::state::SEPARATOR + "presence" + cvc::state::SEPARATOR +
                               "joined";
    if (cvc::state *p = cvc::state::instance(*m.app).findDescendant(joined);
        !p || p->value() != "1")
      conference::room_join(*m.app, relay->room(), relay->pid());
  } catch (const std::exception &) {
  }
  const bool by_relay = m.accepting && m.accept.kind == MoveAddress::Kind::relay;
  // The name it accepts moves as, in its participant subtree (the relay sends it on).
  if (by_relay) {
    const std::string at = conference::room_participant_path(relay->room(), relay->pid()) +
                           cvc::state::SEPARATOR + kAriMoveNameKey;
    try {
      cvc::state &n = cvc::state::instance(*m.app)(at);
      if (n.value() != m.accept.name)
        n.value(m.accept.name);
    } catch (const std::exception &) {
    }
  }
  room_stream_client::offer o;
  while (client->take_offer(o, kAriMoveTag)) {
    std::string error;
    if (!by_relay) {
      client->close(o.handle, "refused", "this ari does not accept moves");
      continue;
    }
    if (!client->accept(o.handle, kRelayWindow, error)) {
      client->close(o.handle, "refused", error);
      continue;
    }
    auto s = std::make_shared<RelayState>();
    s->client = client;
    s->id = o.meta;
    s->peer_pid = o.from_pid;
    s->peer_text = "relay pid " + o.from_pid;
    s->in_h = o.handle;
    open_out(s, kAriMoveBackTag);
    m.incoming.push_back(
        MoveChannel::receiver(std::make_unique<RelayLink>(s), m.o.creds, m.o.name, true));
  }
  while (client->take_offer(o, kAriMoveBackTag)) {
    const auto it = m.dialing.find(o.meta);
    const std::shared_ptr<RelayState> s = it == m.dialing.end() ? nullptr : it->second.lock();
    std::string error;
    if (!s || s->peer_pid != o.from_pid || !client->accept(o.handle, kRelayWindow, error)) {
      client->close(o.handle, "refused", "no move of this ari's");
      continue;
    }
    s->in_h = o.handle;
    m.dialing.erase(it);
  }
  std::erase_if(m.dialing, [](const auto &e) { return e.second.expired(); });
}

// ── per app ─────────────────────────────────────────────────────────────────────────────────────

namespace {
struct MoveHostSlot {
  static constexpr const char *app_slot = "cvc.ariadne.move_host";
  std::shared_ptr<MoveHost> host;
};
} // namespace

void install_move_host(cvc::app &app, std::shared_ptr<MoveHost> host) {
  app.slot<MoveHostSlot>().host = std::move(host);
}

std::shared_ptr<MoveHost> move_host(cvc::app &app) { return app.slot<MoveHostSlot>().host; }

} // namespace cvc::ariadne
