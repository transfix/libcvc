// Fuzz the archive reader (fuzz_harness.h): cvc::archive::unpack, which reads a data package's zip
// or tar (plain, gzip or zstd) and which SH13's strict .aria reader is to build on. Last in 4.12's
// order: a sandboxed document's data: may not be an archive, and an .aria is SH13's to check.

#include "fuzz_harness.h"

#include <cvc/utility/archive.h>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string_view bytes(reinterpret_cast<const char *>(data), size);
  cvc::archive::limits lim;
  lim.max_entries = 256;
  lim.max_bytes = 16u << 20; // the fuzzer's memory: a header may claim anything
  try {
    (void)cvc::archive::sniff(bytes);
    (void)cvc::archive::unpack(bytes, lim);
  } catch (const std::exception &) {
  }
  try {
    (void)cvc::archive::decompress(bytes, lim.max_bytes);
  } catch (const std::exception &) {
  }
  return 0;
}

// A zip, a tar, and the tar gzipped and zstd-compressed, of two small files.
std::vector<std::string> cvc_fuzz_seeds() {
  const std::vector<std::pair<std::string, std::string>> files = {
      {"aria.manifest", "{\"version\": 1, \"entry\": \"main.ari\"}\n"},
      {"data/t.json", "{\"a\": [1, 2, 3]}\n"}};
  std::vector<std::string> out{cvc::archive::pack_zip(files)};
  const std::string tar = cvc::archive::pack_tar(files);
  out.push_back(tar);
  try {
    out.push_back(cvc::archive::gzip(tar));
    out.push_back(cvc::archive::zstd(tar));
  } catch (const std::exception &) {
  }
  return out;
}
