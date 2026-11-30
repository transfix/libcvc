// .aria archives (docs/roadmap/ARIADNE_SHELL.md 4.12, SH13): the manifest, the strict zip reader
// (each of its rules refuses its case), pins, signatures (verified, missing, wrong, by a retired
// key, by a key no account lists) and `ari pack`'s writer. Hostile archives are built byte by
// byte here, since the library's own writer refuses to make them.

#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/world_pack.h>
#include <cvc/state/state_blob_store.h>
#include <cvc/utility/archive.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

using Files = std::vector<std::pair<std::string, std::string>>;

std::string sha(const std::string &bytes) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}

const Files kFiles = {
    {"main.ari", "meta: { name: Orrery }\nimport: lib/planets.ari\nroot:\n  - include: planets\n"},
    {"lib/planets.ari", "units:\n  planets: { text: Mercury Venus Earth Mars }\n"},
    {"icons/o-16.png", std::string("\x89PNG\r\n\x1a\n", 8) + std::string(40, 'x')},
};

AriaManifest manifest_for(const Files &files, const std::string &entry = "main.ari") {
  AriaManifest m;
  m.entry = entry;
  m.name = "Orrery";
  m.version = "1.2.0";
  for (const auto &[path, bytes] : files)
    m.files.push_back({sha(bytes), bytes.size(), path});
  return m;
}

// A zip entry as a hostile writer might make it: every field the reader checks can be set.
struct Raw {
  std::string name;
  std::string data;                 // the payload as stored: raw bytes, or a deflate stream
  unsigned method = 0;              // 0 stored, 8 deflate
  std::uint64_t usize = UINT64_MAX; // UINT64_MAX: data's size (stored)
  std::uint32_t crc = 0;
  bool crc_set = false;
  unsigned flags = 0x0800;
  unsigned made_by = 20;
  std::uint32_t attrs = 0;
  std::string local_name; // "" the name
  bool listed = true;     // false: its local entry is there, the central directory omits it
};

Raw stored(const std::string &name, const std::string &bytes) {
  Raw r;
  r.name = name;
  r.data = bytes;
  r.crc = cvc::archive::crc32(bytes);
  r.crc_set = true;
  return r;
}

Raw deflated(const std::string &name, const std::string &bytes) {
  Raw r = stored(name, bytes);
  r.data = cvc::archive::deflate(bytes);
  r.method = 8;
  r.usize = bytes.size();
  return r;
}

void put16(std::string &s, std::uint32_t v) {
  s += static_cast<char>(v & 0xFF);
  s += static_cast<char>((v >> 8) & 0xFF);
}
void put32(std::string &s, std::uint32_t v) {
  put16(s, v & 0xFFFF);
  put16(s, v >> 16);
}

std::string raw_zip(const std::vector<Raw> &entries, const std::string &comment = "") {
  std::string out, central;
  std::uint32_t listed = 0;
  for (const Raw &e : entries) {
    const std::uint32_t usize =
        static_cast<std::uint32_t>(e.usize == UINT64_MAX ? e.data.size() : e.usize);
    const std::uint32_t crc = e.crc_set ? e.crc : cvc::archive::crc32(e.data);
    const std::uint32_t offset = static_cast<std::uint32_t>(out.size());
    const std::string &lname = e.local_name.empty() ? e.name : e.local_name;
    put32(out, 0x04034b50u);
    put16(out, 20);
    put16(out, e.flags);
    put16(out, e.method);
    put16(out, 0);
    put16(out, 0x21);
    put32(out, crc);
    put32(out, static_cast<std::uint32_t>(e.data.size()));
    put32(out, usize);
    put16(out, static_cast<std::uint32_t>(lname.size()));
    put16(out, 0);
    out += lname;
    out += e.data;
    if (!e.listed)
      continue;
    ++listed;
    put32(central, 0x02014b50u);
    put16(central, e.made_by);
    put16(central, 20);
    put16(central, e.flags);
    put16(central, e.method);
    put16(central, 0);
    put16(central, 0x21);
    put32(central, crc);
    put32(central, static_cast<std::uint32_t>(e.data.size()));
    put32(central, usize);
    put16(central, static_cast<std::uint32_t>(e.name.size()));
    put16(central, 0);
    put16(central, 0);
    put16(central, 0);
    put16(central, 0);
    put32(central, e.attrs);
    put32(central, offset);
    central += e.name;
  }
  const std::uint32_t cd = static_cast<std::uint32_t>(out.size());
  out += central;
  put32(out, 0x06054b50u);
  put16(out, 0);
  put16(out, 0);
  put16(out, listed);
  put16(out, listed);
  put32(out, static_cast<std::uint32_t>(central.size()));
  put32(out, cd);
  put16(out, static_cast<std::uint32_t>(comment.size()));
  out += comment;
  return out;
}

// A good archive's entries: the manifest, then each file stored.
std::vector<Raw> good_entries(const Files &files = kFiles) {
  std::vector<Raw> out{stored(kAriaManifest, write_aria_manifest(manifest_for(files)))};
  for (const auto &[path, bytes] : files)
    out.push_back(stored(path, bytes));
  return out;
}

std::string refusal(const std::string &zip, AriaOpenOptions o = {}) {
  const AriaContents c = open_aria(zip, o);
  return c.ok ? std::string("(opened)") : c.error;
}

#define EXPECT_REFUSED(zip, part)                                                                  \
  do {                                                                                             \
    const std::string why_ = refusal(zip);                                                         \
    EXPECT_NE(why_.find(part), std::string::npos) << "refused for: " << why_;                      \
  } while (0)

struct TempDir {
  fs::path path;
  // A fresh directory of its own: other checkouts on the machine run these tests in the same
  // temporary directory.
  explicit TempDir(const std::string &name)
      : path(fs::temp_directory_path() / (name + "-" + std::to_string(std::random_device{}()) +
                                          "-" + std::to_string(std::random_device{}()))) {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write_files(const fs::path &root, const Files &files) {
  for (const auto &[path, bytes] : files) {
    fs::create_directories((root / path).parent_path());
    std::ofstream(root / path, std::ios::binary) << bytes;
  }
}

} // namespace

// ── names and the manifest ──────────────────────────────────────────────────────────────────────

TEST(AriaPath, RefusesWhatADiskOrAZipReaderWouldMisread) {
  for (const char *ok : {"main.ari", "lib/planets.ari", "a b/c-d_e.f", "console/x", "COM10.txt"})
    EXPECT_TRUE(aria_path_ok(ok)) << ok;
  const std::pair<const char *, const char *> bad[] = {
      {"", "empty"},
      {"/etc/passwd", "absolute"},
      {"a/../../x", ".."},
      {"./a", ". segment"},
      {"a//b", "empty part"},
      {"dir/", "directory"},
      {"a\\b", "Windows separator"},
      {"c:/x", "':'"},
      {"a.ari:stream", "':'"},
      {"a\tb", "control"},
      {"what?.ari", "cannot hold"},
      {"trailing.", "ending in"},
      {"trailing ", "ending in"},
      {"CON", "device"},
      {"lib/nul.ari", "device"},
      {"Com3.png", "device"},
      {"lpt1", "device"},
  };
  for (const auto &[path, part] : bad) {
    std::string why;
    EXPECT_FALSE(aria_path_ok(path, &why)) << path;
    EXPECT_NE(why.find(part), std::string::npos) << path << ": " << why;
  }
  EXPECT_FALSE(aria_path_ok(std::string(513, 'a')));
  EXPECT_FALSE(aria_path_ok(std::string(256, 'a') + "/x"));
}

TEST(AriaManifest, ItsTextReadsBackToTheSameManifest) {
  AriaManifest m = manifest_for(kFiles);
  m.description = "A clockwork solar system";
  m.publisher = "alice@tx.wtf";
  m.icons.push_back({16, "icons/o-16.png"});
  const std::string text = write_aria_manifest(m);
  EXPECT_EQ(text.rfind("aria 1\nentry main.ari\nname Orrery\n", 0), 0u) << text;
  AriaManifest back;
  std::string why;
  ASSERT_TRUE(parse_aria_manifest(text, back, &why)) << why;
  EXPECT_EQ(back.entry, "main.ari");
  EXPECT_EQ(back.name, "Orrery");
  EXPECT_EQ(back.version, "1.2.0");
  EXPECT_EQ(back.description, m.description);
  EXPECT_EQ(back.publisher, m.publisher);
  ASSERT_EQ(back.icons.size(), 1u);
  EXPECT_EQ(back.icons[0], (AriaIcon{16, "icons/o-16.png"}));
  ASSERT_EQ(back.files.size(), 3u);
  EXPECT_EQ(back.files[0].path, "icons/o-16.png") << "sorted by path";
  EXPECT_EQ(write_aria_manifest(back), text);
  // Its file lines are world-pack index lines, read by the same checker.
  const std::string line =
      back.files[1].sha256 + " " + std::to_string(back.files[1].size) + " " + back.files[1].path;
  EXPECT_NE(text.find(line + "\n"), std::string::npos);
  world_pack::entry e;
  ASSERT_TRUE(parse_world_pack_line(line, e, &why)) << why;
  EXPECT_EQ(e.path, back.files[1].path);
  EXPECT_TRUE(world_pack_entry_matches(e, kFiles[1].second));
  EXPECT_FALSE(world_pack_entry_matches(e, kFiles[1].second + "x", &why));
  EXPECT_NE(why.find("size"), std::string::npos);
}

TEST(AriaManifest, RefusesWhatItDoesNotKnow) {
  const std::string good = write_aria_manifest(manifest_for(kFiles));
  const std::string line = sha(kFiles[0].second) + " " + std::to_string(kFiles[0].second.size());
  const std::pair<std::string, const char *> bad[] = {
      {"", "empty manifest"},
      {"aria 2\nentry main.ari\n", "does not read"},
      {"name x\naria 1\n", "first item"},
      {good + "colour blue\n", "unknown item"},
      {good + "name Again\n", "second 'name'"},
      {good + "aria 1\n", "second 'aria'"},
      {"aria 1\n" + line + " main.ari\n", "no entry"},
      {"aria 1\nentry other.ari\n" + line + " main.ari\n", "not among"},
      {"aria 1\nentry main.ari\n" + line + " main.ari\n" + line + " main.ari\n", "twice"},
      {"aria 1\nentry main.ari\n" + line + " main.ari\n" + line + " MAIN.ari\n", "case"},
      {"aria 1\nentry main.ari\n" + line + " main.ari\n" + line + " ../up.ari\n", "leaves"},
      {"aria 1\nentry main.ari\n" + line + " main.ari\n" + line + " aria.sig\n", "own"},
      {"aria 1\nentry lib.txt\n" + line + " lib.txt\n", "not an .ari"},
      {"aria 1\nentry main.ari\nicon 16 none.png\n" + line + " main.ari\n", "icon"},
      {"aria 1\r\nentry main.ari\n", "CR"},
      {"aria 1\nentry main.ari\nname a\x01"
       "b\n" +
           line + " main.ari\n",
       "control"},
  };
  for (const auto &[text, part] : bad) {
    AriaManifest m;
    std::string why;
    EXPECT_FALSE(parse_aria_manifest(text, m, &why)) << text;
    EXPECT_NE(why.find(part), std::string::npos) << text << "\n-> " << why;
  }
}

// ── packing and opening ─────────────────────────────────────────────────────────────────────────

TEST(AriaArchive, APackedDirectoryOpensAndAPinnedOneVerifies) {
  TempDir dir("aria_pack_dir");
  write_files(dir.path, kFiles);
  write_files(dir.path, {{".git/config", "x"}, {"notes/.hidden", "y"}});
  write_files(dir.path, {{"main.ari", "meta:\n  name: Orrery\n  version: 1.2.0\n  description: "
                                      "Planets\n  icons:\n    - { src: icons/o-16.png, size: 16 }\n"
                                      "import: lib/planets.ari\nload: missing.ari\n"}});
  const AriaPacked p = pack_aria(dir.path.string(), {});
  ASSERT_TRUE(p.ok) << p.error;
  EXPECT_EQ(p.manifest.entry, "main.ari");
  EXPECT_EQ(p.manifest.name, "Orrery");
  EXPECT_EQ(p.manifest.version, "1.2.0");
  EXPECT_EQ(p.manifest.description, "Planets");
  ASSERT_EQ(p.manifest.icons.size(), 1u);
  EXPECT_EQ(p.manifest.icons[0].src, "icons/o-16.png");
  EXPECT_EQ(p.manifest.files.size(), 3u) << "the hidden ones left out";
  bool warned_hidden = false, warned_missing = false;
  for (const std::string &w : p.warnings) {
    warned_hidden = warned_hidden || w.find("hidden") != std::string::npos;
    warned_missing = warned_missing || w.find("missing.ari") != std::string::npos;
  }
  EXPECT_TRUE(warned_hidden);
  EXPECT_TRUE(warned_missing) << "a reference outside the archive is a warning";
  EXPECT_EQ(pack_aria(dir.path.string(), {}).archive, p.archive)
      << "the same files, the same bytes";

  AriaOpenOptions o;
  o.pin = p.manifest_sha256;
  const AriaContents c = open_aria(p.archive, o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.manifest_sha256, p.manifest_sha256);
  EXPECT_EQ(c.signature.status, AriaSigned::none);
  ASSERT_EQ(c.files.size(), 3u);
  for (const auto &[path, bytes] : c.files) {
    std::ifstream in(dir.path / path, std::ios::binary);
    EXPECT_EQ(bytes, std::string(std::istreambuf_iterator<char>(in), {})) << path;
  }
  o.pin = std::string(64, 'a');
  EXPECT_NE(refusal(p.archive, o).find("pin"), std::string::npos);

  // No main.ari and two .ari at the top: the entry must be named.
  TempDir two("aria_pack_two");
  write_files(two.path, {{"a.ari", "root: []\n"}, {"b.ari", "root: []\n"}});
  EXPECT_NE(pack_aria(two.path.string(), {}).error.find("name the entry"), std::string::npos);
  AriaPackOptions named;
  named.entry = "b.ari";
  EXPECT_TRUE(pack_aria(two.path.string(), named).ok);
}

TEST(AriaArchive, ATamperedFileIsRefused) {
  std::vector<Raw> entries = good_entries();
  const std::string manifest = entries[0].data;
  ASSERT_EQ(refusal(raw_zip(entries)), "(opened)");
  // The same size, other bytes: only its SHA-256 tells.
  std::string changed = kFiles[1].second;
  changed[10] ^= 1;
  entries[2] = stored("lib/planets.ari", changed);
  EXPECT_REFUSED(raw_zip(entries), "SHA-256");
  // The manifest changed to match: a pin on the original refuses it.
  Files files = kFiles;
  files[1].second = changed;
  std::vector<Raw> rewritten = good_entries(files);
  AriaOpenOptions pinned;
  pinned.pin = sha(manifest);
  EXPECT_EQ(refusal(raw_zip(rewritten)), "(opened)") << "unpinned, it is a new archive";
  EXPECT_NE(refusal(raw_zip(rewritten), pinned).find("pin"), std::string::npos);
}

// ── each zip rule refuses its case ───────────────────────────────────────────────────────────────

TEST(AriaZipRules, ExactlyTheManifestsFiles) {
  std::vector<Raw> extra = good_entries();
  extra.push_back(stored("extra.txt", "smuggled"));
  EXPECT_REFUSED(raw_zip(extra), "does not list: \"extra.txt\"");
  std::vector<Raw> missing = good_entries();
  missing.pop_back();
  EXPECT_REFUSED(raw_zip(missing), "does not hold: \"icons/o-16.png\"");
  std::vector<Raw> no_manifest = good_entries();
  no_manifest.erase(no_manifest.begin());
  EXPECT_REFUSED(raw_zip(no_manifest), "no aria.manifest");
}

TEST(AriaZipRules, NoAbsolutePathDotDotLinkOrDirectory) {
  std::vector<Raw> abs = good_entries();
  abs.push_back(stored("/etc/passwd", "x"));
  EXPECT_REFUSED(raw_zip(abs), "absolute path");
  std::vector<Raw> up = good_entries();
  up.push_back(stored("lib/../../escape.ari", "x"));
  EXPECT_REFUSED(raw_zip(up), ".. segment");
  std::vector<Raw> back = good_entries();
  back.push_back(stored("..\\escape.ari", "x"));
  EXPECT_REFUSED(raw_zip(back), "unsafe name");
  std::vector<Raw> link = good_entries();
  Raw l = stored("lib/link", "/etc/passwd");
  l.made_by = 3 << 8; // Unix
  l.attrs = 0xA1FFu << 16;
  link.push_back(l);
  EXPECT_REFUSED(raw_zip(link), "a link in the archive");
  std::vector<Raw> dir = good_entries();
  dir.push_back(stored("lib/", ""));
  EXPECT_REFUSED(raw_zip(dir), "directory");
  std::vector<Raw> device = good_entries();
  Raw fifo = stored("pipe", "");
  fifo.made_by = 3 << 8;
  fifo.attrs = 0x11A4u << 16;
  device.push_back(fifo);
  EXPECT_REFUSED(raw_zip(device), "regular file");
}

TEST(AriaZipRules, NoDuplicateName) {
  std::vector<Raw> twice = good_entries();
  twice.push_back(stored("main.ari", "meta: { name: Evil }\n"));
  EXPECT_REFUSED(raw_zip(twice), "duplicate name");
  std::vector<Raw> cased = good_entries();
  cased.push_back(stored("Main.ari", "x"));
  EXPECT_REFUSED(raw_zip(cased), "only case tells apart");
}

TEST(AriaZipRules, NoEntryOutsideTheCentralDirectory) {
  std::vector<Raw> hidden = good_entries();
  Raw h = stored("hidden.ari", "meta: { name: Hidden }\n");
  h.listed = false;
  hidden.insert(hidden.begin() + 1, h);
  EXPECT_REFUSED(raw_zip(hidden), "outside the central directory");
  std::vector<Raw> trailing = good_entries();
  trailing.push_back(h); // after the last listed entry, before the directory
  EXPECT_REFUSED(raw_zip(trailing), "outside the central directory");
  std::vector<Raw> renamed = good_entries();
  renamed[1].local_name = "evil.ari"; // main.ari's length, another name in the local header
  EXPECT_REFUSED(raw_zip(renamed), "disagrees with the central directory");
  EXPECT_REFUSED(raw_zip(good_entries(), "a comment"), "comment");
}

TEST(AriaZipRules, EachSizeIsCheckedBeforeItIsInflatedAndItsHashAfter) {
  // The directory says more than the manifest: refused before anything is inflated.
  std::vector<Raw> bigger = good_entries();
  bigger[2] = deflated("lib/planets.ari", kFiles[1].second + std::string(5000, ' '));
  EXPECT_REFUSED(raw_zip(bigger), "bytes in the archive but");
  // The directory agrees with the manifest, but the stream inflates to more: refused by the
  // inflater at the manifest's size, never past it.
  std::vector<Raw> bomb = good_entries();
  Raw b = deflated("lib/planets.ari", std::string(1 << 20, 'A'));
  b.usize = kFiles[1].second.size();
  bomb[2] = b;
  EXPECT_REFUSED(raw_zip(bomb), "size cap");
  // ... and to fewer.
  std::vector<Raw> short_stream = good_entries();
  Raw s = deflated("lib/planets.ari", kFiles[1].second.substr(0, 10));
  s.usize = kFiles[1].second.size();
  short_stream[2] = s;
  EXPECT_REFUSED(raw_zip(short_stream), "shorter than its size");
  // Deflated and intact: opens, its hash checked after.
  std::vector<Raw> ok = good_entries();
  ok[2] = deflated("lib/planets.ari", kFiles[1].second);
  EXPECT_EQ(refusal(raw_zip(ok)), "(opened)");
  std::vector<Raw> crc = good_entries();
  crc[2].crc ^= 1;
  EXPECT_REFUSED(raw_zip(crc), "CRC");
}

TEST(AriaZipRules, TheTotalAndTheCountAreCapped) {
  AriaOpenOptions capped;
  capped.limits.max_bytes = 100;
  EXPECT_NE(refusal(raw_zip(good_entries()), capped).find("more than 100 bytes"),
            std::string::npos);
  AriaOpenOptions few;
  few.limits.max_files = 2;
  EXPECT_NE(refusal(raw_zip(good_entries()), few).find("more than 2 files"), std::string::npos);
  AriaOpenOptions tiny;
  tiny.limits.max_archive = 64;
  EXPECT_NE(refusal(raw_zip(good_entries()), tiny).find("over 64 bytes"), std::string::npos);
  AriaOpenOptions manifest_cap;
  manifest_cap.limits.max_manifest = 16;
  EXPECT_NE(refusal(raw_zip(good_entries()), manifest_cap).find("aria.manifest is over"),
            std::string::npos);
}

TEST(AriaZipRules, NoEncryptionDataDescriptorOtherMethodOrZip64) {
  std::vector<Raw> enc = good_entries();
  enc[1].flags |= 1;
  EXPECT_REFUSED(raw_zip(enc), "encrypted");
  std::vector<Raw> desc = good_entries();
  desc[1].flags |= 8;
  EXPECT_REFUSED(raw_zip(desc), "data descriptor");
  std::vector<Raw> method = good_entries();
  method[1].method = 12; // bzip2
  EXPECT_REFUSED(raw_zip(method), "compression method 12");
  std::string z64 = raw_zip(good_entries());
  z64[z64.size() - 22 + 10] = '\xFF'; // the entry count says "see the zip64 record"
  z64[z64.size() - 22 + 11] = '\xFF';
  z64[z64.size() - 22 + 8] = '\xFF';
  z64[z64.size() - 22 + 9] = '\xFF';
  EXPECT_REFUSED(z64, "zip64");
  EXPECT_REFUSED(std::string("not a zip at all, just text that is long enough"), "not a zip");
}

// ── signatures ───────────────────────────────────────────────────────────────────────────────────

namespace {
AriaSigningKey key_for(char fill) {
  AriaSigningKey k;
  EXPECT_TRUE(aria_signing_key_from_seed(std::string(32, fill), k));
  return k;
}
std::string signed_archive(const AriaSigningKey &key, const std::string &publisher,
                           std::string *manifest_out = nullptr) {
  AriaManifest m = manifest_for(kFiles);
  m.publisher = publisher;
  const std::string text = write_aria_manifest(m);
  AriaSignature sig;
  EXPECT_TRUE(aria_sign(key, text, sig));
  std::vector<Raw> entries{stored(kAriaManifest, text)};
  for (const auto &[path, bytes] : kFiles)
    entries.push_back(stored(path, bytes));
  entries.push_back(stored(kAriaSignature, write_aria_signature(sig)));
  if (manifest_out)
    *manifest_out = text;
  return raw_zip(entries);
}
} // namespace

#define NEEDS_SIGNATURES()                                                                         \
  if (!aria_signatures_available())                                                                \
  GTEST_SKIP() << "libcvc built without Ed25519 (OpenSSL)"

TEST(AriaSignature, VerifiedMissingWrongRetiredOrUnbound) {
  NEEDS_SIGNATURES();
  const AriaSigningKey alice = key_for('a'), old = key_for('o'), mallory = key_for('m');
  const PublisherKeys keys = [&](const std::string &who) {
    if (who == "alice@tx.wtf")
      return std::vector<PublisherKey>{{alice.public_key, false}, {old.public_key, true}};
    return std::vector<PublisherKey>{};
  };
  AriaOpenOptions o;
  o.publisher_keys = keys;
  // Verified: a key alice's account lists, active.
  AriaContents c = open_aria(signed_archive(alice, "alice@tx.wtf"), o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.signature.status, AriaSigned::verified);
  EXPECT_STREQ(aria_signed_name(c.signature.status), "verified");
  EXPECT_EQ(c.signature.key.size(), 64u);
  // Missing: opens, unsigned.
  c = open_aria(raw_zip(good_entries()), o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.signature.status, AriaSigned::none);
  EXPECT_STREQ(aria_signed_name(c.signature.status), "unsigned");
  // By a key alice rotated out: opens, labelled.
  c = open_aria(signed_archive(old, "alice@tx.wtf"), o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.signature.status, AriaSigned::retired);
  // Unbound: a good signature by a key alice does not list, or with no publisher, or nobody to ask.
  c = open_aria(signed_archive(mallory, "alice@tx.wtf"), o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.signature.status, AriaSigned::unbound);
  EXPECT_NE(c.signature.why.find("does not list"), std::string::npos);
  c = open_aria(signed_archive(alice, ""), o);
  EXPECT_EQ(c.signature.status, AriaSigned::unbound);
  c = open_aria(signed_archive(alice, "alice@tx.wtf"), {});
  EXPECT_EQ(c.signature.status, AriaSigned::unbound);
  // Wrong: the signature's bytes changed, or it is another manifest's: refused.
  std::string manifest;
  signed_archive(alice, "alice@tx.wtf", &manifest);
  AriaSignature flipped;
  ASSERT_TRUE(aria_sign(alice, manifest, flipped));
  flipped.signature[5] ^= 1;
  std::vector<Raw> bad_sig{stored(kAriaManifest, manifest)};
  for (const auto &[path, bytes] : kFiles)
    bad_sig.push_back(stored(path, bytes));
  bad_sig.push_back(stored(kAriaSignature, write_aria_signature(flipped)));
  c = open_aria(raw_zip(bad_sig), o);
  EXPECT_FALSE(c.ok);
  EXPECT_EQ(c.signature.status, AriaSigned::wrong);
  EXPECT_NE(c.error.find("aria.sig"), std::string::npos) << c.error;
  AriaSignature other;
  ASSERT_TRUE(aria_sign(alice, manifest + "# changed\n", other));
  std::vector<Raw> swapped{stored(kAriaManifest, manifest)};
  for (const auto &[path, bytes] : kFiles)
    swapped.push_back(stored(path, bytes));
  swapped.push_back(stored(kAriaSignature, write_aria_signature(other)));
  c = open_aria(raw_zip(swapped), o);
  EXPECT_FALSE(c.ok);
  EXPECT_EQ(c.signature.status, AriaSigned::wrong);
  std::vector<Raw> garbage = good_entries();
  garbage.push_back(stored(kAriaSignature, "not a signature"));
  c = open_aria(raw_zip(garbage), o);
  EXPECT_FALSE(c.ok);
  EXPECT_EQ(c.signature.status, AriaSigned::wrong);
  // The signature covers the manifest, not the zip: repacked with deflate, it still verifies.
  std::vector<Raw> repacked{deflated(kAriaManifest, manifest)};
  for (const auto &[path, bytes] : kFiles)
    repacked.push_back(deflated(path, bytes));
  AriaSignature sig;
  ASSERT_TRUE(aria_sign(alice, manifest, sig));
  repacked.push_back(stored(kAriaSignature, write_aria_signature(sig)));
  c = open_aria(raw_zip(repacked), o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.signature.status, AriaSigned::verified);
}

TEST(AriaSignature, ASigningKeyFileRoundTripsAndIsNeverReplaced) {
  NEEDS_SIGNATURES();
  AriaSigningKey k;
  ASSERT_TRUE(aria_new_signing_key(k));
  EXPECT_EQ(k.seed.size(), 32u);
  EXPECT_EQ(k.public_key.size(), 32u);
  AriaSigningKey back;
  std::string why;
  ASSERT_TRUE(parse_aria_signing_key(write_aria_signing_key(k), back, &why)) << why;
  EXPECT_EQ(back.seed, k.seed);
  EXPECT_EQ(back.public_key, k.public_key);
  std::string text = write_aria_signing_key(k);
  const std::size_t pub = text.find("\npublic ") + 8;
  text[pub] = text[pub] == '0' ? '1' : '0';
  EXPECT_FALSE(parse_aria_signing_key(text, back, &why));
  EXPECT_NE(why.find("not its seed's"), std::string::npos);
  TempDir dir("aria_signing_key");
  const std::string path = (dir.path / "key").string();
  ASSERT_TRUE(save_aria_signing_key(path, k, &why)) << why;
  EXPECT_FALSE(save_aria_signing_key(path, key_for('z'), &why));
  EXPECT_NE(why.find("never replaced"), std::string::npos);
  ASSERT_TRUE(load_aria_signing_key(path, back, &why)) << why;
  EXPECT_EQ(back.public_key, k.public_key);
  // ... and it signs what pack_aria writes.
  TempDir src("aria_signed_pack");
  write_files(src.path, kFiles);
  AriaPackOptions po;
  po.key = &back;
  po.publisher = "alice@tx.wtf";
  const AriaPacked p = pack_aria(src.path.string(), po);
  ASSERT_TRUE(p.ok) << p.error;
  AriaOpenOptions o;
  o.publisher_keys = [&](const std::string &) {
    return std::vector<PublisherKey>{{k.public_key, false}};
  };
  const AriaContents c = open_aria(p.archive, o);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.signature.status, AriaSigned::verified);
}

// ── an archive already unpacked (the shell's cache) ─────────────────────────────────────────────

TEST(AriaDirectory, AnUnpackedArchiveIsCheckedAgainstItsManifest) {
  const std::string manifest = write_aria_manifest(manifest_for(kFiles));
  TempDir dir("aria_unpacked");
  write_files(dir.path, kFiles);
  write_files(dir.path, {{kAriaManifest, manifest}});
  AriaOpenOptions o;
  o.pin = sha(manifest);
  AriaContents c = check_aria_dir(dir.path.string(), o, true);
  ASSERT_TRUE(c.ok) << c.error;
  EXPECT_EQ(c.manifest.entry, "main.ari");
  EXPECT_TRUE(c.files.empty()) << "nothing read into memory";
  o.pin = std::string(64, 'b');
  EXPECT_NE(check_aria_dir(dir.path.string(), o, false).error.find("pin"), std::string::npos);
  o.pin.clear();
  // The same size, other bytes: only a check that hashes sees it.
  std::string changed = kFiles[1].second;
  changed[3] ^= 1;
  write_files(dir.path, {{"lib/planets.ari", changed}});
  EXPECT_TRUE(check_aria_dir(dir.path.string(), o, false).ok);
  EXPECT_NE(check_aria_dir(dir.path.string(), o, true).error.find("SHA-256"), std::string::npos);
  write_files(dir.path, {{"lib/planets.ari", changed + "!"}});
  EXPECT_NE(check_aria_dir(dir.path.string(), o, false).error.find("size"), std::string::npos);
  write_files(dir.path, {{"lib/planets.ari", kFiles[1].second}, {"stray.txt", "x"}});
  EXPECT_NE(check_aria_dir(dir.path.string(), o, false).error.find("does not list"),
            std::string::npos);
}
