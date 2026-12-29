// A process's snapshot as sealed bytes (process_snapshot.h): a state subtree as CBOR entries, and
// the app's key that seals them.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hasher
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/snapshot_digest.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <mutex>
#include <random>
#include <stdexcept>
#include <vector>

namespace cvc::state_exec {

namespace {

// The data type a host object's node names (the codec writes it beside the payload), if any.
std::string data_type_of(cvc::state &holder) {
  try {
    if (cvc::state *t = holder.findDescendant("__data_type__"))
      return t->value();
  } catch (const std::exception &) {
  }
  return std::string();
}

constexpr std::string_view kSealPrefix = "cvcsnap1";
constexpr std::size_t kDigestBytes = 7 + 64; // "sha256:" and 64 hex digits (snapshot_digest)
constexpr std::size_t kTagBytes = 32;
constexpr std::size_t kHeaderBytes = kSealPrefix.size() + kDigestBytes + kTagBytes;
constexpr std::size_t kMinKeyBytes = 16;

// The app's snapshot key: made at its first seal, unless a host set one first.
struct snapshot_key_slot {
  static constexpr const char *app_slot = "cvc.state_exec.snapshot_key";
  std::mutex m;
  std::string key;

  std::string get() {
    std::lock_guard<std::mutex> lock(m);
    if (key.empty()) {
      std::random_device rd; // the OS's generator (rand_s, /dev/urandom)
      std::string k(kTagBytes, '\0');
      for (char &c : k)
        c = static_cast<char>(rd() & 0xFFu);
      key = std::move(k);
    }
    return key;
  }
};

// SHA-256 of `a` then `b`, as 32 bytes.
std::string sha256_raw(const std::string &a, const std::string &b) {
  cvc::sha256_hasher h;
  h.update(a);
  h.update(b);
  const std::string hex = h.hex();
  std::string out(hex.size() / 2, '\0');
  const auto nibble = [](char c) {
    return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10);
  };
  for (std::size_t i = 0; i < out.size(); ++i)
    out[i] = static_cast<char>(nibble(hex[2 * i]) << 4 | nibble(hex[2 * i + 1]));
  return out;
}

// HMAC-SHA256 (RFC 2104) of `message` under `key`, as 32 bytes.
std::string hmac_sha256(const std::string &key, const std::string &message) {
  std::string k = key.size() > 64 ? sha256_raw(key, std::string()) : key;
  k.resize(64, '\0');
  std::string ipad(64, '\0'), opad(64, '\0');
  for (std::size_t i = 0; i < 64; ++i) {
    ipad[i] = static_cast<char>(k[i] ^ 0x36);
    opad[i] = static_cast<char>(k[i] ^ 0x5c);
  }
  return sha256_raw(opad, sha256_raw(ipad, message));
}

// Equal, in time that depends only on the length.
bool same_bytes(const std::string &a, const std::string &b) {
  if (a.size() != b.size())
    return false;
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
    diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

} // namespace

std::string encode_state_entries(cvc::state &node, const std::vector<std::string> &skip) {
  std::vector<value_t> entries;
  // Pre-order, each entry [parent index, name, value]; the root is entry 0, its parent -1.
  struct Item {
    cvc::state *node;
    std::int64_t parent;
    std::string name;
  };
  std::vector<Item> todo{{&node, -1, std::string()}};
  while (!todo.empty()) {
    Item it = std::move(todo.back());
    todo.pop_back();
    if (!it.node->data().empty()) {
      const std::string type = data_type_of(*it.node);
      throw std::runtime_error("it holds a host object" +
                               (type.empty() ? std::string() : " (" + type + ")") +
                               ", which cannot cross to another process");
    }
    const std::int64_t index = static_cast<std::int64_t>(entries.size());
    entries.push_back(make_list({value_t(it.parent), value_t(it.name), value_t(it.node->value())}));
    const std::vector<std::string> kids = it.node->childNames();
    for (auto k = kids.rbegin(); k != kids.rend(); ++k) { // the stack pops them in order
      if (index == 0 && std::find(skip.begin(), skip.end(), *k) != skip.end())
        continue; // one of `node`'s own that the caller leaves out
      if (cvc::state *child = it.node->findDescendant(*k))
        todo.push_back({child, index, *k});
    }
  }
  return encode_cbor(make_list(std::move(entries)));
}

void decode_state_entries(const std::string &bytes, cvc::state &into, const char *what) {
  const std::string w(what);
  value_t all;
  try {
    all = decode_cbor(bytes);
  } catch (const std::invalid_argument &e) {
    throw std::runtime_error(w + " that is not CBOR: " + e.what());
  }
  const auto *list = std::get_if<list_ptr>(&all.v);
  if (!list || !*list || (*list)->empty())
    throw std::runtime_error(w + " that is not a list of entries");
  std::vector<cvc::state *> nodes;
  nodes.reserve((*list)->size());
  for (const value_t &e : **list) {
    const auto *entry = std::get_if<list_ptr>(&e.v);
    if (!entry || !*entry || (*entry)->size() != 3)
      throw std::runtime_error(w + " with an entry that is not [parent, name, value]");
    const auto *parent = std::get_if<std::int64_t>(&(**entry)[0].v);
    const auto *name = std::get_if<std::string>(&(**entry)[1].v);
    const auto *value = std::get_if<std::string>(&(**entry)[2].v);
    if (!parent || !name || !value)
      throw std::runtime_error(w + " with an entry of the wrong types");
    cvc::state *n = nullptr;
    if (nodes.empty()) {
      if (*parent != -1)
        throw std::runtime_error(w + " whose first entry is not its root");
      n = &into;
    } else {
      if (*parent < 0 || static_cast<std::size_t>(*parent) >= nodes.size() || name->empty() ||
          name->find(cvc::state::SEPARATOR[0]) != std::string::npos)
        throw std::runtime_error(w + " with an entry out of place");
      n = &(*nodes[static_cast<std::size_t>(*parent)])(*name);
    }
    if (!value->empty())
      n->value(*value);
    nodes.push_back(n);
  }
}

std::string seal_snapshot(cvc::app &app, cvc::state &node) {
  const std::string entries = encode_state_entries(node);
  std::string out(kSealPrefix);
  out += snapshot_digest(entries);
  out += entries;
  const std::string tag = hmac_sha256(app.slot<snapshot_key_slot>().get(), out);
  out.insert(kSealPrefix.size() + kDigestBytes, tag);
  return out;
}

void unseal_snapshot(cvc::app &app, const std::string &bytes, cvc::state &into) {
  if (bytes.size() <= kHeaderBytes || bytes.compare(0, kSealPrefix.size(), kSealPrefix) != 0)
    throw snapshot_refused("seal", "not a process's snapshot (its bytes don't start as one does)");
  // The checksum first: bytes that changed since the snapshot was taken are said to be that.
  const std::string sent = bytes.substr(kSealPrefix.size(), kDigestBytes);
  const std::string_view entries = std::string_view(bytes).substr(kHeaderBytes);
  if (std::string why = check_snapshot_digest(sent, snapshot_digest(entries)); !why.empty())
    throw snapshot_refused("checksum", why + " (the snapshot's bytes changed after it was taken)");
  // Then the seal: a checksum anyone can compute, so only the app's key says the app made them.
  const std::string tag = bytes.substr(kSealPrefix.size() + kDigestBytes, kTagBytes);
  std::string sealed(kSealPrefix);
  sealed += sent;
  sealed += entries;
  if (!same_bytes(tag, hmac_sha256(app.slot<snapshot_key_slot>().get(), sealed)))
    throw snapshot_refused(
        "seal", "the snapshot's seal doesn't match: this app did not make it, or it was edited");
  try {
    decode_state_entries(std::string(entries), into, "a snapshot");
  } catch (const std::runtime_error &e) { // sealed here, so never seen; said as the others are
    throw snapshot_refused("seal", e.what());
  }
}

std::string snapshot_checksum(const std::string &bytes) {
  if (bytes.size() <= kHeaderBytes || bytes.compare(0, kSealPrefix.size(), kSealPrefix) != 0)
    return std::string();
  return bytes.substr(kSealPrefix.size(), kDigestBytes);
}

void set_snapshot_key(cvc::app &app, const std::string &key) {
  if (key.size() < kMinKeyBytes)
    throw std::invalid_argument("set_snapshot_key: the key has " + std::to_string(key.size()) +
                                " bytes; it needs at least " + std::to_string(kMinKeyBytes));
  snapshot_key_slot &slot = app.slot<snapshot_key_slot>();
  std::lock_guard<std::mutex> lock(slot.m);
  slot.key = key;
}

} // namespace cvc::state_exec
