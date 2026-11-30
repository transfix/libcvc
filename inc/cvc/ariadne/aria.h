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

// Ariadne — .aria archives: an application and what it refers to in one zip, with a manifest that
// a link's pin and a publisher's signature cover (docs/roadmap/ARIADNE_SHELL.md 4.12, SH13).
//
// An archive holds exactly:
//   - the files of a directory: the entry document, the documents it imports or loads, its data;
//   - `aria.manifest`, which describes them (below);
//   - optionally `aria.sig`, an Ed25519 signature over the manifest's bytes.
// A pin (`#sha256=<hex>` on the link) and the signature cover the manifest, and the manifest
// covers every file by its size and SHA-256, so packing the same files again with another
// compressor changes neither.
//
// The manifest is UTF-8 text, one item per line, LF line ends; blank and '#' lines are skipped:
//
//   aria 1                                  the format; the first item
//   entry apps/orrery/main.ari              the document the shell runs (required, an .ari)
//   name Orrery                             the entry's meta: name, version and description
//   version 1.2.0
//   description A clockwork solar system
//   publisher alice@tx.wtf                  who signs it: the account its key is bound to
//   icon 16 apps/orrery/icons/o-16.png      the entry's meta.icons: a size and a file
//   3f2a...  1234 apps/orrery/main.ari      every file: <sha256> <size> <path>
//
// The file lines are world-pack.index lines (world_pack.h, OW5k), parsed and checked by the same
// code, so one checker serves both. Any other item, or an item twice, is an error.
//
// The reader (open_aria) is strict, since a zip from a stranger is a classic way in:
//   - the archive holds exactly the manifest's files, the manifest and the signature;
//   - no absolute path, `..` segment, link, directory, duplicate name (also when only case tells
//     two apart, as a Windows or macOS disk would not), or name a Windows disk cannot hold;
//   - no bytes outside what the central directory lists: its entries tile the file from its first
//     byte to the directory, and each local header agrees with its directory entry;
//   - no encryption, data descriptor, zip64 or archive comment; stored or deflate only;
//   - each file's size is checked against its manifest before it is inflated, and its SHA-256
//     after; the total size and the number of files are capped before anything is inflated;
//   - the manifest is checked against the pin before it is parsed.
//
// A signature (`aria.sig`) is three lines:
//
//   aria-sig 1
//   key <64 hex: the signing key's Ed25519 public key, which is also its id>
//   signature <128 hex: Ed25519 over aria_signed_message(the manifest's bytes)>
//
// The key is a signing key of the publisher's own, never their end-to-end identity key: their
// account lists it (PublisherKeys), active or retired. Checking needs OpenSSL's Ed25519 (the build
// that has device keys, state_device_key.h); without it a signature is reported `unchecked`.

#ifndef CVC_ARIADNE_ARIA_H
#define CVC_ARIADNE_ARIA_H

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/world_pack.h>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

constexpr const char *kAriaManifest = "aria.manifest";
constexpr const char *kAriaSignature = "aria.sig";

// An icon of the entry's meta.icons: a file of the archive and the size it is drawn for.
struct AriaIcon {
  int size = 0;
  std::string src;
  bool operator==(const AriaIcon &) const = default;
};

struct AriaManifest {
  int format = 1;
  std::string entry; // the document to run, a path of `files`
  std::string name, version, description;
  std::string publisher; // "" for none
  std::vector<AriaIcon> icons;
  std::vector<world_pack::entry> files; // every file but the manifest and the signature
};

// Whether `path` may name a file of an archive (and so a file the shell writes to its cache):
// relative, '/'-separated, each part non-empty and not "." or "..", no '\', ':' or control
// character, nor any of * ? " < > |, no part ending in '.' or ' ', no Windows device name (CON,
// NUL, COM1, ... with or without an extension), at most 512 bytes, each part at most 255. False,
// with `why` naming the rule, otherwise.
bool aria_path_ok(const std::string &path, std::string *why = nullptr);

// Parse a manifest (above). False, with `why` naming the line, for anything else: a missing or
// unknown format, a missing entry, an unknown item or one given twice, a path aria_path_ok
// refuses, a file listed twice (or only told apart by case), the manifest or signature listed as
// a file, an entry or icon not among the files, an entry that is not an .ari.
bool parse_aria_manifest(const std::string &text, AriaManifest &out, std::string *why = nullptr);
// The manifest's text: its items in the order above, the files sorted by path. parse_aria_manifest
// reads it back to the same manifest.
std::string write_aria_manifest(const AriaManifest &m);

struct AriaLimits {
  std::size_t max_files = 4096;                     // files, the manifest and signature aside
  std::uint64_t max_bytes = 512ull * 1024 * 1024;   // the files' total size, inflated
  std::uint64_t max_manifest = 1024 * 1024;         // the manifest's size
  std::uint64_t max_archive = 512ull * 1024 * 1024; // the archive's own size
};

// ── signing keys and signatures ─────────────────────────────────────────────────────────────────

// Whether this build signs and checks signatures (OpenSSL's Ed25519).
bool aria_signatures_available();

// A publisher's signing key: the 32-byte Ed25519 seed and its public key, raw bytes.
struct AriaSigningKey {
  std::string seed;
  std::string public_key;
};
// A new key from fresh random bytes; false when this build has no signatures.
bool aria_new_signing_key(AriaSigningKey &out);
// The key for `seed` (32 bytes); false for another length or when this build has no signatures.
bool aria_signing_key_from_seed(const std::string &seed, AriaSigningKey &out);
// A key file's text:
//   aria-signing-key 1
//   seed <64 hex>
//   public <64 hex>
std::string write_aria_signing_key(const AriaSigningKey &key);
// Read a key file's text back; false, with `why`, when it is not one or its public key is not its
// seed's.
bool parse_aria_signing_key(const std::string &text, AriaSigningKey &out,
                            std::string *why = nullptr);
// Write a key file at `path`, readable by its owner only where the OS allows; refuses to replace
// a file that is there. Load one. False, with `why`, when it cannot.
bool save_aria_signing_key(const std::string &path, const AriaSigningKey &key,
                           std::string *why = nullptr);
bool load_aria_signing_key(const std::string &path, AriaSigningKey &out,
                           std::string *why = nullptr);

struct AriaSignature {
  std::string key;       // 32 raw bytes: the public key, and so the key's id
  std::string signature; // 64 raw bytes
};
// The bytes a signature covers: a fixed label, a zero byte, then the manifest's bytes, so a
// signing key's signature over anything else is never read as a manifest's.
std::string aria_signed_message(const std::string &manifest_text);
bool aria_sign(const AriaSigningKey &key, const std::string &manifest_text, AriaSignature &out);
std::string write_aria_signature(const AriaSignature &sig);
bool parse_aria_signature(const std::string &text, AriaSignature &out, std::string *why = nullptr);
// Whether `sig` is its key's over `manifest_text` (false too when this build cannot tell).
bool aria_signature_valid(const AriaSignature &sig, const std::string &manifest_text);

// A signing key a publisher's account lists, and whether they have rotated it out.
struct PublisherKey {
  std::string key; // 32 raw bytes
  bool retired = false;
};
// The keys the account `publisher` lists (a TX.WTF account publishes them beside its end-to-end
// identity key). Empty for an account that lists none, or one the host cannot look up.
using PublisherKeys = std::function<std::vector<PublisherKey>(const std::string &publisher)>;

enum class AriaSigned {
  none,      // no aria.sig: the archive opens marked unsigned
  verified,  // a valid signature by a key the manifest's publisher lists, not retired
  retired,   // ... by a key they list as retired: opens with "signed with a retired key"
  unbound,   // a valid signature, but no publisher named, or theirs does not list the key
  wrong,     // aria.sig is not a signature, or not its key's over this manifest: refused
  unchecked, // this build cannot check signatures
};
const char *aria_signed_name(AriaSigned s); // "unsigned", "verified", "retired", ...

struct AriaSignatureCheck {
  AriaSigned status = AriaSigned::none;
  std::string key; // the signing key, 64 hex ("" when none was read)
  std::string why; // what was wrong (wrong), or whose list lacks the key (unbound)
};
// Check `sig_text` (null: the archive has no aria.sig) over `manifest_text`, and the key against
// what `manifest.publisher`'s account lists through `keys` (null: none can be looked up).
AriaSignatureCheck check_aria_signature(const std::string &manifest_text,
                                        const std::string *sig_text, const AriaManifest &manifest,
                                        const PublisherKeys &keys);

// ── reading and writing archives ────────────────────────────────────────────────────────────────

struct AriaOpenOptions {
  std::string pin; // the manifest's SHA-256 (64 hex) the link names; "" when it is unpinned
  AriaLimits limits;
  PublisherKeys publisher_keys; // null: no account can be looked up (a signature is `unbound`)
};

struct AriaContents {
  bool ok = false;
  std::string error; // why the archive was refused
  std::string manifest_text;
  std::string manifest_sha256; // lowercase hex: what a pin names
  AriaManifest manifest;
  std::string signature_text; // aria.sig's bytes, "" when it has none
  AriaSignatureCheck signature;
  // The manifest's files with their bytes, in its order. Empty from check_aria_dir.
  std::vector<std::pair<std::string, std::string>> files;
};

// Read an archive strictly (above). ok false, with `error` naming the rule it broke, otherwise; a
// wrong signature refuses it, a missing one does not.
AriaContents open_aria(std::string_view zip, const AriaOpenOptions &options = {});

// Check an archive already unpacked at `dir` (the shell's cache): its aria.manifest against the
// pin, its signature, and every listed file there with its size, and its SHA-256 too when
// `hash_files` (reading each once). Nothing else may be there but the manifest and the signature.
AriaContents check_aria_dir(const std::string &dir, const AriaOpenOptions &options,
                            bool hash_files);

struct AriaPackOptions {
  std::string entry;     // relative to the directory; "" for main.ari, else its one top-level .ari
  std::string publisher; // the manifest's publisher ("" none)
  const AriaSigningKey *key = nullptr; // sign it with this key (null: unsigned)
  AriaLimits limits;
};

struct AriaPacked {
  bool ok = false;
  std::string error;
  std::string archive; // the zip's bytes
  std::string manifest_text;
  std::string manifest_sha256; // what a link pins it with
  AriaManifest manifest;
  std::vector<std::string> warnings; // a skipped file, a reference outside the archive
};

// Pack every regular file under `dir` (a part starting with '.' skipped, as a link is), with a
// manifest made from the entry document's meta (name, version, description, icons) and the files,
// and signed when the options carry a key. The same files make the same bytes.
AriaPacked pack_aria(const std::string &dir, const AriaPackOptions &options = {});

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_ARIA_H
