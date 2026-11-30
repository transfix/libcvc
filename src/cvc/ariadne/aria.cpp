/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

// Ariadne — .aria archives. See inc/cvc/ariadne/aria.h.

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/doc_fetch.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/state/state_device_key.h> // verify_device_proof, device_random_bytes
#include <cvc/utility/archive.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>

#if defined(CVC_HAVE_DEVICE_KEYS)
#include <openssl/crypto.h>
#include <openssl/evp.h>
#endif

#ifdef CVC_ARIADNE_HAVE_YAML
#include <yaml-cpp/yaml.h>
#endif

namespace cvc {
namespace ariadne {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kKeyBytes = 32;
constexpr std::size_t kSignatureBytes = 64;
constexpr std::uint64_t kMaxSignatureFile = 4096;

std::string lower(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string upper(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

std::string to_hex(const std::string &raw) {
  static const char *const digits = "0123456789abcdef";
  std::string out;
  out.reserve(raw.size() * 2);
  for (const unsigned char c : raw) {
    out += digits[c >> 4];
    out += digits[c & 15];
  }
  return out;
}

bool from_hex(const std::string &hex, std::string &out) {
  if (hex.size() % 2)
    return false;
  std::string raw;
  raw.reserve(hex.size() / 2);
  const auto nib = [](char c) {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    const int hi = nib(hex[i]), lo = nib(hex[i + 1]);
    if (hi < 0 || lo < 0)
      return false;
    raw += static_cast<char>(hi << 4 | lo);
  }
  out = std::move(raw);
  return true;
}

bool is_hex64(const std::string &s) {
  std::string raw;
  return s.size() == 64 && from_hex(s, raw);
}

std::string sha256_of(const std::string &bytes) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}

bool ends_with_ci(const std::string &s, const std::string &tail) {
  return s.size() >= tail.size() && lower(s.substr(s.size() - tail.size())) == tail;
}

// The lines of a small text file: false for a CR, so the bytes a pin or signature covers have one
// spelling.
std::vector<std::string> split_lines(const std::string &text) {
  std::vector<std::string> out;
  std::size_t at = 0;
  while (at < text.size()) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    out.push_back(text.substr(at, end - at));
    at = end + 1;
  }
  return out;
}

bool read_file(const fs::path &p, std::string &out, std::uint64_t cap) {
  std::error_code ec;
  const auto size = fs::file_size(p, ec);
  if (ec || size > cap)
    return false;
  std::ifstream in(p, std::ios::binary);
  if (!in)
    return false;
  out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return true;
}

// ── the strict zip reader ────────────────────────────────────────────────────────────────────────

struct ZipEntry {
  std::string name;
  unsigned method = 0;
  std::uint32_t crc = 0;
  std::uint64_t csize = 0, usize = 0, local = 0, data = 0;
};

class StrictZip {
public:
  explicit StrictZip(std::string_view z) : z_(z) {}

  // The central directory's entries, in its order, every rule of aria.h's reader checked but the
  // ones that need the manifest. Throws std::runtime_error naming the rule.
  std::vector<ZipEntry> entries(std::size_t max_entries) {
    if (z_.size() < 22)
      fail("not a zip archive (it is too short)");
    const std::uint64_t eocd = z_.size() - 22;
    if (u32(eocd) != 0x06054b50u)
      fail("not a zip archive, or one with an archive comment, which a strict reader refuses");
    if (u16(eocd + 4) != 0 || u16(eocd + 6) != 0 || u16(eocd + 8) != u16(eocd + 10))
      fail("a zip archive that spans disks");
    const std::uint64_t n = u16(eocd + 10);
    const std::uint64_t cd_size = u32(eocd + 12), cd = u32(eocd + 16);
    if (n == 0xFFFFu || cd == 0xFFFFFFFFu || cd_size == 0xFFFFFFFFu)
      fail("a zip64 archive, which a strict reader refuses");
    if (u16(eocd + 20) != 0)
      fail("a zip archive with a comment, which a strict reader refuses");
    if (cd > eocd || cd + cd_size != eocd)
      fail("bytes outside the central directory (between it and its end record)");
    if (n > max_entries)
      fail("an archive of more than " + std::to_string(max_entries) + " entries");
    std::vector<ZipEntry> out;
    std::set<std::string> names, folded;
    std::uint64_t p = cd;
    for (std::uint64_t i = 0; i < n; ++i) {
      if (p + 46 > eocd || u32(p) != 0x02014b50u)
        fail("a corrupt central directory");
      const unsigned made_by = u16(p + 4);
      const unsigned flags = u16(p + 8);
      ZipEntry e;
      e.method = u16(p + 10);
      e.crc = u32(p + 16);
      e.csize = u32(p + 20);
      e.usize = u32(p + 24);
      const std::uint64_t nlen = u16(p + 28), xlen = u16(p + 30), clen = u16(p + 32);
      const unsigned disk = u16(p + 34);
      const std::uint32_t attrs = u32(p + 38);
      e.local = u32(p + 42);
      if (p + 46 + nlen + xlen + clen > eocd)
        fail("a corrupt central directory");
      e.name = std::string(span(p + 46, nlen));
      p += 46 + nlen + xlen + clen;
      const std::string quoted = "\"" + e.name + "\"";
      if (!e.name.empty() && e.name.back() == '/')
        fail("a directory in the archive: " + quoted);
      std::string why;
      if (!aria_path_ok(e.name, &why))
        fail("an unsafe name in the archive: " + quoted + " (" + why + ")");
      const std::uint32_t type = (attrs >> 16) & 0xF000u;
      if (type == 0xA000u)
        fail("a link in the archive: " + quoted);
      if ((type != 0 && type != 0x8000u) || ((made_by >> 8) == 0 && (attrs & 0x10u)))
        fail("something other than a regular file in the archive: " + quoted);
      if (flags & 1u)
        fail("an encrypted entry in the archive: " + quoted);
      if (flags & 8u)
        fail("an entry with a data descriptor (its sizes after its data): " + quoted);
      if (flags & ~0x0806u) // UTF-8 names and deflate's speed bits only
        fail("an entry with flags a strict reader refuses: " + quoted);
      if (e.method != 0 && e.method != 8)
        fail("zip compression method " + std::to_string(e.method) +
             " (only stored and deflate): " + quoted);
      if (e.method == 0 && e.csize != e.usize)
        fail("a stored entry with two sizes: " + quoted);
      if (disk != 0)
        fail("a zip archive that spans disks");
      if (!names.insert(e.name).second)
        fail("a duplicate name in the archive: " + quoted);
      if (!folded.insert(lower(e.name)).second)
        fail("two names in the archive that only case tells apart: " + quoted);
      out.push_back(std::move(e));
    }
    if (p != eocd)
      fail("bytes outside the central directory (it holds more than its entries)");
    // Each local header agrees with its directory entry, and the entries tile the file from its
    // first byte to the directory: no gap holds an entry the directory does not list.
    for (ZipEntry &e : out) {
      if (e.local + 30 > cd || u32(e.local) != 0x04034b50u)
        fail("a corrupt local header: \"" + e.name + "\"");
      const std::uint64_t nlen = u16(e.local + 26), xlen = u16(e.local + 28);
      if (u16(e.local + 6) != 0 && (u16(e.local + 6) & ~0x0806u))
        fail("a local header with flags a strict reader refuses: \"" + e.name + "\"");
      if (u16(e.local + 8) != e.method || u32(e.local + 14) != e.crc ||
          u32(e.local + 18) != e.csize || u32(e.local + 22) != e.usize ||
          e.local + 30 + nlen > cd || span(e.local + 30, nlen) != e.name)
        fail("a local header that disagrees with the central directory: \"" + e.name + "\"");
      e.data = e.local + 30 + nlen + xlen;
      if (e.data > cd || e.csize > cd - e.data)
        fail("an entry that runs into the central directory: \"" + e.name + "\"");
    }
    std::vector<const ZipEntry *> by_offset;
    for (const ZipEntry &e : out)
      by_offset.push_back(&e);
    std::sort(by_offset.begin(), by_offset.end(),
              [](const ZipEntry *a, const ZipEntry *b) { return a->local < b->local; });
    std::uint64_t at = 0;
    for (const ZipEntry *e : by_offset) {
      if (e->local > at)
        fail("bytes outside the central directory (at byte " + std::to_string(at) +
             ": an entry it does not list)");
      if (e->local < at)
        fail("entries that overlap (at byte " + std::to_string(e->local) + ")");
      at = e->data + e->csize;
    }
    if (at != cd)
      fail("bytes outside the central directory (at byte " + std::to_string(at) +
           ": an entry it does not list)");
    return out;
  }

  // An entry's bytes: its usize, its CRC checked.
  std::string extract(const ZipEntry &e) const {
    const std::string_view packed = span(e.data, e.csize);
    std::string bytes =
        e.method == 0 ? std::string(packed) : cvc::archive::inflate(packed, e.usize);
    if (cvc::archive::crc32(bytes) != e.crc)
      fail("\"" + e.name + "\" fails its CRC check");
    return bytes;
  }

private:
  [[noreturn]] static void fail(const std::string &why) { throw std::runtime_error(why); }
  std::string_view span(std::uint64_t at, std::uint64_t n) const {
    if (at > z_.size() || n > z_.size() - at)
      fail("a truncated zip archive");
    return z_.substr(static_cast<std::size_t>(at), static_cast<std::size_t>(n));
  }
  std::uint32_t u16(std::uint64_t at) const {
    const auto s = span(at, 2);
    return static_cast<unsigned char>(s[0]) | static_cast<unsigned char>(s[1]) << 8;
  }
  std::uint32_t u32(std::uint64_t at) const { return u16(at) | u16(at + 2) << 16; }

  std::string_view z_;
};

bool reserved(const std::string &name) { return name == kAriaManifest || name == kAriaSignature; }

// The size and SHA-256 rules both checkers share, then the set: every manifest file present.
std::string check_counts(const AriaManifest &m, const AriaLimits &lim) {
  if (m.files.size() > lim.max_files)
    return "the manifest lists more than " + std::to_string(lim.max_files) + " files";
  std::uint64_t total = 0;
  for (const world_pack::entry &e : m.files) {
    total += e.size;
    if (e.size > lim.max_bytes || total > lim.max_bytes)
      return "the files come to more than " + std::to_string(lim.max_bytes) + " bytes";
  }
  return {};
}

} // namespace

// ── paths and the manifest ──────────────────────────────────────────────────────────────────────

bool aria_path_ok(const std::string &path, std::string *why) {
  const auto bad = [&](const std::string &what) {
    if (why)
      *why = what;
    return false;
  };
  if (path.empty())
    return bad("an empty name");
  if (path.size() > 512)
    return bad("a name longer than 512 bytes");
  if (path.front() == '/')
    return bad("an absolute path");
  if (path.back() == '/')
    return bad("a directory");
  for (const unsigned char c : path) {
    if (c < 0x20 || c == 0x7f)
      return bad("a control character");
    if (c == '\\')
      return bad("a '\\', a Windows separator");
    if (c == ':')
      return bad("a ':', a drive or a Windows stream");
    if (std::strchr("*?\"<>|", c))
      return bad("a character a Windows disk cannot hold");
  }
  std::size_t at = 0;
  while (at <= path.size()) {
    const std::size_t end = std::min(path.find('/', at), path.size());
    const std::string part = path.substr(at, end - at);
    at = end + 1;
    if (part.empty())
      return bad("an empty part");
    if (part == "..")
      return bad("a .. segment");
    if (part == ".")
      return bad("a . segment");
    if (part.size() > 255)
      return bad("a part longer than 255 bytes");
    if (part.back() == '.' || part.back() == ' ')
      return bad("a part ending in '.' or ' ', which a Windows disk drops");
    const std::string stem = upper(part.substr(0, part.find('.')));
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL"};
    bool device = std::find(std::begin(devices), std::end(devices), stem) != std::end(devices);
    device =
        device || (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) &&
                   stem[3] >= '0' && stem[3] <= '9');
    if (device)
      return bad("a Windows device name");
  }
  return true;
}

bool parse_aria_manifest(const std::string &text, AriaManifest &out, std::string *why) {
  AriaManifest m;
  bool have_format = false;
  std::set<std::string> items, paths, folded;
  int n = 0;
  std::string err;
  const auto bad = [&](const std::string &what) {
    if (why)
      *why = n > 0 ? "line " + std::to_string(n) + ": " + what : what;
    return false;
  };
  for (const std::string &line : split_lines(text)) {
    ++n;
    for (const unsigned char c : line)
      if (c < 0x20 || c == 0x7f)
        return bad(c == '\r' ? "a CR (the manifest's lines end in LF alone)"
                             : "a control character");
    if (line.empty() || line.front() == '#')
      continue;
    const std::size_t sp = line.find(' ');
    const std::string key = line.substr(0, sp);
    const std::string rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
    if (!have_format) {
      if (key != "aria")
        return bad("not an .aria manifest (its first item is not 'aria 1')");
      if (rest != "1")
        return bad("format 'aria " + rest + "', which this libcvc does not read (it reads 1)");
      have_format = true;
      continue;
    }
    if (is_hex64(key)) {
      world_pack::entry e;
      if (!parse_world_pack_line(line, e, &err))
        return bad(err);
      if (!aria_path_ok(e.path, &err))
        return bad(e.path + ": " + err);
      if (reserved(e.path))
        return bad(e.path + " is the archive's own, not one of its files");
      if (!paths.insert(e.path).second)
        return bad(e.path + " is listed twice");
      if (!folded.insert(lower(e.path)).second)
        return bad(e.path + " and another file only case tells apart");
      m.files.push_back(std::move(e));
      continue;
    }
    if (key == "icon") {
      const std::size_t s2 = rest.find(' ');
      const std::string size = rest.substr(0, s2);
      AriaIcon icon;
      icon.src = s2 == std::string::npos ? std::string() : rest.substr(s2 + 1);
      if (size.empty() || size.size() > 4 ||
          size.find_first_not_of("0123456789") != std::string::npos || std::stoi(size) == 0)
        return bad("an icon is 'icon <size> <path>', its size in pixels");
      icon.size = std::stoi(size);
      if (!aria_path_ok(icon.src, &err))
        return bad("icon " + icon.src + ": " + err);
      m.icons.push_back(std::move(icon));
      continue;
    }
    std::string *field = key == "entry"         ? &m.entry
                         : key == "name"        ? &m.name
                         : key == "version"     ? &m.version
                         : key == "description" ? &m.description
                         : key == "publisher"   ? &m.publisher
                                                : nullptr;
    if (!field)
      return bad(key == "aria" ? "a second 'aria' item" : "an unknown item '" + key + "'");
    if (!items.insert(key).second)
      return bad("a second '" + key + "'");
    if (rest.empty())
      return bad("an empty '" + key + "'");
    *field = rest;
  }
  n = 0;
  if (!have_format)
    return bad("an empty manifest");
  if (m.entry.empty())
    return bad("the manifest names no entry document");
  if (!aria_path_ok(m.entry, &err))
    return bad("entry " + m.entry + ": " + err);
  if (!paths.count(m.entry))
    return bad("the entry " + m.entry + " is not among the manifest's files");
  if (!ends_with_ci(m.entry, ".ari"))
    return bad("the entry " + m.entry + " is not an .ari document");
  for (const AriaIcon &icon : m.icons)
    if (!paths.count(icon.src))
      return bad("the icon " + icon.src + " is not among the manifest's files");
  out = std::move(m);
  return true;
}

std::string write_aria_manifest(const AriaManifest &m) {
  const auto one_line = [](std::string s) {
    for (char &c : s)
      if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
        c = ' ';
    return s;
  };
  std::string out = "aria 1\n";
  out += "entry " + m.entry + "\n";
  const std::pair<const char *, const std::string *> items[] = {{"name", &m.name},
                                                                {"version", &m.version},
                                                                {"description", &m.description},
                                                                {"publisher", &m.publisher}};
  for (const auto &[key, value] : items)
    if (!value->empty())
      out += std::string(key) + " " + one_line(*value) + "\n";
  for (const AriaIcon &icon : m.icons)
    out += "icon " + std::to_string(icon.size) + " " + icon.src + "\n";
  std::vector<world_pack::entry> files = m.files;
  std::sort(files.begin(), files.end(),
            [](const world_pack::entry &a, const world_pack::entry &b) { return a.path < b.path; });
  for (const world_pack::entry &e : files)
    out += e.sha256 + " " + std::to_string(e.size) + " " + e.path + "\n";
  return out;
}

// ── signing keys and signatures ─────────────────────────────────────────────────────────────────

bool aria_signatures_available() { return cvc::device_keys_available(); }

bool aria_signing_key_from_seed(const std::string &seed, AriaSigningKey &out) {
#if defined(CVC_HAVE_DEVICE_KEYS)
  if (seed.size() != kKeyBytes)
    return false;
  EVP_PKEY *key = EVP_PKEY_new_raw_private_key(
      EVP_PKEY_ED25519, nullptr, reinterpret_cast<const unsigned char *>(seed.data()), seed.size());
  if (key == nullptr)
    return false;
  unsigned char pub[kKeyBytes];
  std::size_t len = sizeof(pub);
  const bool ok = EVP_PKEY_get_raw_public_key(key, pub, &len) == 1 && len == sizeof(pub);
  EVP_PKEY_free(key);
  if (!ok)
    return false;
  out.seed = seed;
  out.public_key.assign(reinterpret_cast<const char *>(pub), len);
  return true;
#else
  (void)seed;
  (void)out;
  return false;
#endif
}

bool aria_new_signing_key(AriaSigningKey &out) {
  const std::string seed = cvc::device_random_bytes(kKeyBytes);
  return seed.size() == kKeyBytes && aria_signing_key_from_seed(seed, out);
}

std::string write_aria_signing_key(const AriaSigningKey &key) {
  return "# An .aria signing key (docs/roadmap/ARIADNE_SHELL.md 4.12). Keep it secret: whoever\n"
         "# holds it signs as its publisher. Its public key goes on the publisher's account.\n"
         "aria-signing-key 1\nseed " +
         to_hex(key.seed) + "\npublic " + to_hex(key.public_key) + "\n";
}

bool parse_aria_signing_key(const std::string &text, AriaSigningKey &out, std::string *why) {
  const auto bad = [&](const std::string &what) {
    if (why)
      *why = what;
    return false;
  };
  std::map<std::string, std::string> items;
  bool format = false;
  for (std::string line : split_lines(text)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty() || line.front() == '#')
      continue;
    const std::size_t sp = line.find(' ');
    const std::string key = line.substr(0, sp);
    const std::string rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
    if (!format) {
      if (key != "aria-signing-key" || rest != "1")
        return bad("not an .aria signing key (its first item is not 'aria-signing-key 1')");
      format = true;
      continue;
    }
    if (key != "seed" && key != "public")
      return bad("an unknown item '" + key + "'");
    items[key] = rest;
  }
  std::string seed, pub;
  if (!from_hex(items["seed"], seed) || seed.size() != kKeyBytes)
    return bad("its seed is not 64 hex digits");
  AriaSigningKey key;
  if (!aria_signing_key_from_seed(seed, key))
    return bad("this build cannot sign (it has no Ed25519)");
  if (items.count("public") && (!from_hex(items["public"], pub) || pub != key.public_key))
    return bad("its public key is not its seed's");
  out = std::move(key);
  return true;
}

bool save_aria_signing_key(const std::string &path, const AriaSigningKey &key, std::string *why) {
  std::error_code ec;
  if (fs::exists(fs::path(path), ec)) {
    if (why)
      *why = path + " is there already (a signing key is never replaced)";
    return false;
  }
  {
    std::ofstream o(fs::path(path), std::ios::binary);
    o << write_aria_signing_key(key);
    if (!o) {
      if (why)
        *why = "cannot write " + path;
      return false;
    }
  }
#if !defined(_WIN32)
  fs::permissions(fs::path(path), fs::perms::owner_read | fs::perms::owner_write,
                  fs::perm_options::replace, ec);
#endif
  return true;
}

bool load_aria_signing_key(const std::string &path, AriaSigningKey &out, std::string *why) {
  std::string text;
  if (!read_file(fs::path(path), text, 64 * 1024)) {
    if (why)
      *why = "cannot read " + path;
    return false;
  }
  std::string err;
  if (!parse_aria_signing_key(text, out, &err)) {
    if (why)
      *why = path + ": " + err;
    return false;
  }
  return true;
}

std::string aria_signed_message(const std::string &manifest_text) {
  return std::string("cvc-aria-manifest/v1") + '\0' + manifest_text;
}

bool aria_sign(const AriaSigningKey &key, const std::string &manifest_text, AriaSignature &out) {
#if defined(CVC_HAVE_DEVICE_KEYS)
  if (key.seed.size() != kKeyBytes)
    return false;
  EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(
      EVP_PKEY_ED25519, nullptr, reinterpret_cast<const unsigned char *>(key.seed.data()),
      key.seed.size());
  if (pkey == nullptr)
    return false;
  const std::string message = aria_signed_message(manifest_text);
  std::string sig(kSignatureBytes, '\0');
  std::size_t len = sig.size();
  EVP_MD_CTX *ctx = EVP_MD_CTX_new();
  const bool ok = ctx != nullptr && EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
                  EVP_DigestSign(ctx, reinterpret_cast<unsigned char *>(sig.data()), &len,
                                 reinterpret_cast<const unsigned char *>(message.data()),
                                 message.size()) == 1 &&
                  len == kSignatureBytes;
  EVP_MD_CTX_free(ctx);
  EVP_PKEY_free(pkey);
  if (!ok)
    return false;
  out.key = key.public_key;
  out.signature = std::move(sig);
  return true;
#else
  (void)key;
  (void)manifest_text;
  (void)out;
  return false;
#endif
}

std::string write_aria_signature(const AriaSignature &sig) {
  return "aria-sig 1\nkey " + to_hex(sig.key) + "\nsignature " + to_hex(sig.signature) + "\n";
}

bool parse_aria_signature(const std::string &text, AriaSignature &out, std::string *why) {
  const auto bad = [&](const std::string &what) {
    if (why)
      *why = what;
    return false;
  };
  const std::vector<std::string> lines = split_lines(text);
  if (lines.size() != 3 || lines[0] != "aria-sig 1" || lines[1].rfind("key ", 0) != 0 ||
      lines[2].rfind("signature ", 0) != 0)
    return bad("not a signature (its lines are 'aria-sig 1', 'key <hex>', 'signature <hex>')");
  AriaSignature s;
  if (!from_hex(lines[1].substr(4), s.key) || s.key.size() != kKeyBytes)
    return bad("its key is not 64 hex digits");
  if (!from_hex(lines[2].substr(10), s.signature) || s.signature.size() != kSignatureBytes)
    return bad("its signature is not 128 hex digits");
  out = std::move(s);
  return true;
}

bool aria_signature_valid(const AriaSignature &sig, const std::string &manifest_text) {
  return cvc::verify_device_proof(sig.key, aria_signed_message(manifest_text), sig.signature);
}

const char *aria_signed_name(AriaSigned s) {
  switch (s) {
  case AriaSigned::none:
    return "unsigned";
  case AriaSigned::verified:
    return "verified";
  case AriaSigned::retired:
    return "retired";
  case AriaSigned::unbound:
    return "unbound";
  case AriaSigned::wrong:
    return "wrong";
  case AriaSigned::unchecked:
    return "unchecked";
  }
  return "unsigned";
}

AriaSignatureCheck check_aria_signature(const std::string &manifest_text,
                                        const std::string *sig_text, const AriaManifest &manifest,
                                        const PublisherKeys &keys) {
  AriaSignatureCheck r;
  if (!sig_text)
    return r;
  AriaSignature sig;
  if (!parse_aria_signature(*sig_text, sig, &r.why)) {
    r.status = AriaSigned::wrong;
    return r;
  }
  r.key = to_hex(sig.key);
  if (!aria_signatures_available()) {
    r.status = AriaSigned::unchecked;
    r.why = "this build cannot check signatures (it has no Ed25519)";
    return r;
  }
  if (!aria_signature_valid(sig, manifest_text)) {
    r.status = AriaSigned::wrong;
    r.why = "the signature is not its key's over this manifest";
    return r;
  }
  r.status = AriaSigned::unbound;
  if (manifest.publisher.empty()) {
    r.why = "the manifest names no publisher";
    return r;
  }
  if (!keys) {
    r.why = "no publisher's keys can be looked up here";
    return r;
  }
  for (const PublisherKey &k : keys(manifest.publisher))
    if (k.key == sig.key) {
      r.status = k.retired ? AriaSigned::retired : AriaSigned::verified;
      return r;
    }
  r.why = manifest.publisher + " does not list this key";
  return r;
}

// ── reading archives ─────────────────────────────────────────────────────────────────────────────

namespace {

// The manifest's bytes checked against the pin, the signature, then the manifest parsed: what both
// readers do before they look at a file. False, with c.error, when it is refused.
bool take_manifest(AriaContents &c, std::string manifest_text, const std::string *sig_text,
                   const AriaOpenOptions &o) {
  c.manifest_text = std::move(manifest_text);
  c.manifest_sha256 = sha256_of(c.manifest_text);
  if (!o.pin.empty() && c.manifest_sha256 != lower(o.pin)) {
    c.error = "its manifest does not match the link's pin (its SHA-256 is " + c.manifest_sha256 +
              ", the link pins " + lower(o.pin) + ")";
    return false;
  }
  std::string why;
  if (!parse_aria_manifest(c.manifest_text, c.manifest, &why)) {
    c.error = std::string(kAriaManifest) + ": " + why;
    return false;
  }
  if (sig_text)
    c.signature_text = *sig_text;
  c.signature = check_aria_signature(c.manifest_text, sig_text, c.manifest, o.publisher_keys);
  if (c.signature.status == AriaSigned::wrong) {
    c.error = std::string(kAriaSignature) + ": " + c.signature.why;
    return false;
  }
  if (const std::string over = check_counts(c.manifest, o.limits); !over.empty()) {
    c.error = over;
    return false;
  }
  return true;
}

} // namespace

AriaContents open_aria(std::string_view zip, const AriaOpenOptions &o) {
  AriaContents c;
  try {
    if (zip.size() > o.limits.max_archive)
      throw std::runtime_error("an archive over " + std::to_string(o.limits.max_archive) +
                               " bytes");
    StrictZip z(zip);
    const std::vector<ZipEntry> entries = z.entries(o.limits.max_files + 2);
    std::map<std::string, const ZipEntry *> by_name;
    for (const ZipEntry &e : entries)
      by_name[e.name] = &e;
    const auto manifest = by_name.find(kAriaManifest);
    if (manifest == by_name.end())
      throw std::runtime_error(std::string("no ") + kAriaManifest + " in the archive");
    if (manifest->second->usize > o.limits.max_manifest)
      throw std::runtime_error(std::string(kAriaManifest) + " is over " +
                               std::to_string(o.limits.max_manifest) + " bytes");
    std::string sig_text;
    const auto sig = by_name.find(kAriaSignature);
    if (sig != by_name.end()) {
      if (sig->second->usize > kMaxSignatureFile)
        throw std::runtime_error(std::string(kAriaSignature) + " is over " +
                                 std::to_string(kMaxSignatureFile) + " bytes");
      sig_text = z.extract(*sig->second);
    }
    if (!take_manifest(c, z.extract(*manifest->second), sig != by_name.end() ? &sig_text : nullptr,
                       o))
      return c;
    std::set<std::string> listed;
    for (const world_pack::entry &f : c.manifest.files)
      listed.insert(f.path);
    for (const ZipEntry &e : entries)
      if (!reserved(e.name) && !listed.count(e.name))
        throw std::runtime_error("the archive holds a file its manifest does not list: \"" +
                                 e.name + "\"");
    for (const world_pack::entry &f : c.manifest.files) {
      const auto it = by_name.find(f.path);
      if (it == by_name.end())
        throw std::runtime_error("the manifest lists a file the archive does not hold: \"" +
                                 f.path + "\"");
      if (it->second->usize != f.size)
        throw std::runtime_error("\"" + f.path + "\" is " + std::to_string(it->second->usize) +
                                 " bytes in the archive but " + std::to_string(f.size) +
                                 " in its manifest");
    }
    for (const world_pack::entry &f : c.manifest.files) { // sizes all checked: now inflate
      std::string bytes = z.extract(*by_name.at(f.path));
      std::string why;
      if (!world_pack_entry_matches(f, bytes, &why))
        throw std::runtime_error(why + " (the file was changed after the manifest was made)");
      c.files.emplace_back(f.path, std::move(bytes));
    }
  } catch (const std::exception &e) {
    c.ok = false;
    c.error = e.what();
    c.files.clear();
    return c;
  }
  c.ok = true;
  return c;
}

AriaContents check_aria_dir(const std::string &dir, const AriaOpenOptions &o, bool hash_files) {
  AriaContents c;
  const fs::path root(dir);
  std::string manifest_text, sig_text;
  if (!read_file(root / kAriaManifest, manifest_text, o.limits.max_manifest)) {
    c.error = "no readable " + std::string(kAriaManifest) + " in " + dir;
    return c;
  }
  std::error_code ec;
  const bool has_sig = fs::exists(root / kAriaSignature, ec);
  if (has_sig && !read_file(root / kAriaSignature, sig_text, kMaxSignatureFile)) {
    c.error = "an unreadable " + std::string(kAriaSignature) + " in " + dir;
    return c;
  }
  if (!take_manifest(c, std::move(manifest_text), has_sig ? &sig_text : nullptr, o))
    return c;
  std::set<std::string> listed;
  for (const world_pack::entry &f : c.manifest.files)
    listed.insert(f.path);
  for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    if (it->is_directory())
      continue;
    const std::string rel = it->path().lexically_relative(root).generic_string();
    if (!it->is_regular_file() || (!reserved(rel) && !listed.count(rel))) {
      c.error = dir + " holds a file its manifest does not list: " + rel;
      return c;
    }
  }
  for (const world_pack::entry &f : c.manifest.files) {
    const fs::path p = root / fs::path(f.path);
    const auto size = fs::file_size(p, ec);
    if (ec || size != f.size) {
      c.error = f.path + (ec ? ": missing" : ": its size is not the manifest's");
      return c;
    }
    if (hash_files) {
      std::string bytes, why;
      if (!read_file(p, bytes, f.size) || !world_pack_entry_matches(f, bytes, &why)) {
        c.error = why.empty() ? f.path + ": unreadable" : why;
        return c;
      }
    }
  }
  c.ok = true;
  return c;
}

// ── writing archives ─────────────────────────────────────────────────────────────────────────────

namespace {

// The entry document's meta: name, version, description, icons (relative to the document).
void read_meta(const std::string &yaml, AriaManifest &m, std::vector<std::string> &icon_srcs,
               std::vector<int> &icon_sizes, std::vector<std::string> &warnings) {
#ifdef CVC_ARIADNE_HAVE_YAML
  try {
    const YAML::Node doc = YAML::Load(yaml);
    const YAML::Node meta = doc.IsMap() ? doc["meta"] : YAML::Node();
    if (!meta || !meta.IsMap())
      return;
    const auto text = [&](const char *key, std::string &into) {
      if (meta[key] && meta[key].IsScalar())
        into = meta[key].Scalar();
    };
    text("name", m.name);
    text("version", m.version);
    text("description", m.description);
    if (meta["icons"] && meta["icons"].IsSequence())
      for (const YAML::Node &i : meta["icons"]) {
        if (!i.IsMap() || !i["src"] || !i["size"]) {
          warnings.push_back("meta.icons: an icon without src and size was left out");
          continue;
        }
        icon_srcs.push_back(i["src"].as<std::string>());
        icon_sizes.push_back(i["size"].as<int>(0));
      }
  } catch (const std::exception &e) {
    warnings.push_back(std::string("the entry document's meta: was not read: ") + e.what());
  }
#else
  (void)yaml;
  (void)m;
  (void)icon_srcs;
  (void)icon_sizes;
  warnings.push_back("this libcvc has no YAML parser, so the entry's meta: was not read");
#endif
}

// `ref`, written in the archive's file `from`, as an archive path; "" when it is not a relative
// file reference.
std::string archive_ref(const std::string &from, const std::string &ref) {
  std::string out;
  if (!resolve_doc_ref("/" + from, ref, out) || out.size() < 2)
    return {};
  return out.substr(1);
}

} // namespace

AriaPacked pack_aria(const std::string &dir, const AriaPackOptions &o) {
  AriaPacked r;
  const auto fail = [&](const std::string &why) {
    r.ok = false;
    r.error = why;
    r.archive.clear();
    return r;
  };
  std::error_code ec;
  const fs::path root = fs::absolute(fs::path(dir), ec).lexically_normal();
  if (ec || !fs::is_directory(root, ec))
    return fail(dir + " is not a directory");
  std::map<std::string, std::string> files; // archive path -> bytes, sorted
  std::uint64_t total = 0;
  std::size_t hidden = 0;
  for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::end(it);
       it.increment(ec)) {
    const std::string rel = it->path().lexically_relative(root).generic_string();
    const std::string name = it->path().filename().string();
    if (!name.empty() && name.front() == '.') {
      ++hidden;
      if (it->is_directory())
        it.disable_recursion_pending();
      continue;
    }
    if (it->is_symlink()) {
      r.warnings.push_back(rel + " is a link: not packed");
      if (it->is_directory())
        it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file())
      continue;
    if (reserved(rel)) {
      r.warnings.push_back(rel + " in " + dir + " was replaced by the new one");
      continue;
    }
    std::string why;
    if (!aria_path_ok(rel, &why))
      return fail(rel + " cannot be packed: " + why);
    if (files.size() >= o.limits.max_files)
      return fail(dir + " holds more than " + std::to_string(o.limits.max_files) + " files");
    std::string bytes;
    if (!read_file(it->path(), bytes, o.limits.max_bytes))
      return fail("cannot read " + rel);
    total += bytes.size();
    if (total > o.limits.max_bytes)
      return fail("the files come to more than " + std::to_string(o.limits.max_bytes) + " bytes");
    files[rel] = std::move(bytes);
  }
  if (ec)
    return fail("cannot list " + dir + ": " + ec.message());
  if (hidden)
    r.warnings.push_back(std::to_string(hidden) +
                         " hidden file(s) or folder(s) (a name starting with '.') not packed");
  // The entry: named, else main.ari, else the one .ari at the top.
  std::string entry = o.entry;
  if (entry.empty()) {
    if (files.count("main.ari")) {
      entry = "main.ari";
    } else {
      for (const auto &[path, bytes] : files)
        if (path.find('/') == std::string::npos && ends_with_ci(path, ".ari")) {
          if (!entry.empty())
            return fail(dir + " has more than one .ari at its top (" + entry + ", " + path +
                        "): name the entry");
          entry = path;
        }
    }
    if (entry.empty())
      return fail(dir + " has no main.ari, nor one .ari at its top: name the entry");
  }
  if (!files.count(entry))
    return fail("the entry " + entry + " is not in " + dir);
  AriaManifest &m = r.manifest;
  m.entry = entry;
  m.publisher = o.publisher;
  std::vector<std::string> srcs;
  std::vector<int> sizes;
  read_meta(files.at(entry), m, srcs, sizes, r.warnings);
  for (std::size_t i = 0; i < srcs.size(); ++i) {
    const std::string p = archive_ref(entry, srcs[i]);
    if (p.empty() || !files.count(p) || sizes[i] <= 0 || sizes[i] > 9999) {
      r.warnings.push_back("meta.icons: " + srcs[i] + " is not a file of " + dir +
                           " with a size: left out");
      continue;
    }
    m.icons.push_back({sizes[i], p});
  }
  // A document naming a file the archive lacks still packs: the loader reports it where it runs.
  for (const auto &[path, bytes] : files) {
    if (!ends_with_ci(path, ".ari"))
      continue;
    for (const DocReference &ref : document_references(bytes)) {
      const std::string p = archive_ref(path, ref.uri);
      if (!p.empty() && ref.uri.find('{') == std::string::npos && !files.count(p))
        r.warnings.push_back(path + " names " + ref.uri + ", which is not in " + dir);
    }
  }
  for (const auto &[path, bytes] : files)
    m.files.push_back({sha256_of(bytes), bytes.size(), path});
  r.manifest_text = write_aria_manifest(m);
  r.manifest_sha256 = sha256_of(r.manifest_text);
  std::string why;
  if (AriaManifest check; !parse_aria_manifest(r.manifest_text, check, &why))
    return fail("the manifest made for " + dir + " does not read back: " + why);
  std::vector<std::pair<std::string, std::string>> zip_files;
  zip_files.emplace_back(kAriaManifest, r.manifest_text);
  for (auto &[path, bytes] : files)
    zip_files.emplace_back(path, std::move(bytes));
  if (o.key) {
    AriaSignature sig;
    if (!aria_sign(*o.key, r.manifest_text, sig))
      return fail(aria_signatures_available() ? "the archive could not be signed"
                                              : "this build cannot sign (it has no Ed25519)");
    zip_files.emplace_back(kAriaSignature, write_aria_signature(sig));
  }
  try {
    r.archive = cvc::archive::pack_zip(zip_files);
  } catch (const std::exception &e) {
    return fail(e.what());
  }
  r.ok = true;
  return r;
}

} // namespace ariadne
} // namespace cvc
