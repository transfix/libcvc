// Zip archives as a hostile writer might make them, byte by byte, for the tests of the strict
// .aria reader (docs/roadmap/ARIADNE_SHELL.md 4.12, SH13: ariadne_aria_test) and the golden that
// serves them (SH15: shell_remote_golden). The library's own writer refuses to make them.
#ifndef CVC_TESTS_ARIA_TEST_ZIP_H
#define CVC_TESTS_ARIA_TEST_ZIP_H

#include <cstdint>
#include <cvc/utility/archive.h>
#include <string>
#include <vector>

namespace cvc_test {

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

inline Raw stored(const std::string &name, const std::string &bytes) {
  Raw r;
  r.name = name;
  r.data = bytes;
  r.crc = cvc::archive::crc32(bytes);
  r.crc_set = true;
  return r;
}

inline Raw deflated(const std::string &name, const std::string &bytes) {
  Raw r = stored(name, bytes);
  r.data = cvc::archive::deflate(bytes);
  r.method = 8;
  r.usize = bytes.size();
  return r;
}

inline void put16(std::string &s, std::uint32_t v) {
  s += static_cast<char>(v & 0xFF);
  s += static_cast<char>((v >> 8) & 0xFF);
}
inline void put32(std::string &s, std::uint32_t v) {
  put16(s, v & 0xFFFF);
  put16(s, v >> 16);
}

inline std::string raw_zip(const std::vector<Raw> &entries, const std::string &comment = "") {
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

} // namespace cvc_test

#endif // CVC_TESTS_ARIA_TEST_ZIP_H
