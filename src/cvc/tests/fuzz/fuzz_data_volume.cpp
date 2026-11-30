// Fuzz the volume readers (fuzz_harness.h): a dataset's bytes through the data store's volume
// decoder (data.cpp decode_volume), as a sandboxed document's data: entry reaches it: RawIV and
// MRC, the two the sandbox allows. The input's first byte picks which.

#include "fuzz_harness.h"

#include <cstring>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <memory>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size < 1)
    return 0;
  cvc::ariadne::DataSpec spec;
  spec.name = "v";
  spec.uri = (data[0] & 1) ? "fuzz.mrc" : "fuzz.rawiv";
  spec.as = "volume";
  std::vector<cvc::archive::file> files{
      {spec.uri,
       std::make_shared<const std::string>(reinterpret_cast<const char *>(data) + 1, size - 1)}};
  cvc::app app; // an app of its own each time: no state outlives an input (and no singleton)
  try {
    cvc::ariadne::DataStore::of(app)->put("fuzz", spec, std::move(files));
  } catch (const std::exception &) {
  }
  return 0;
}

namespace {
// Big-endian (RawIV) and little-endian (MRC) words.
void be32(std::string &s, std::uint32_t v) {
  for (int i = 3; i >= 0; --i)
    s += static_cast<char>((v >> (8 * i)) & 0xFF);
}
void le32(std::string &s, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    s += static_cast<char>((v >> (8 * i)) & 0xFF);
}
std::uint32_t bits(float f) {
  std::uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}
} // namespace

// A 4x4x4 volume of bytes as RawIV (its 68-byte header, then the values), and a 4x4x4 volume of
// floats as MRC (its 1024-byte header, then the values); each led by the byte that picks it.
std::vector<std::string> cvc_fuzz_seeds() {
  std::string rawiv(1, '\0');
  for (float f : {0.f, 0.f, 0.f, 3.f, 3.f, 3.f}) // min, max
    be32(rawiv, bits(f));
  be32(rawiv, 64); // vertices
  be32(rawiv, 27); // cells
  for (int i = 0; i < 3; ++i)
    be32(rawiv, 4);                              // dimensions
  for (float f : {0.f, 0.f, 0.f, 1.f, 1.f, 1.f}) // origin, span
    be32(rawiv, bits(f));
  for (int i = 0; i < 64; ++i)
    rawiv += static_cast<char>(i * 4);

  std::string mrc(1, '\1');
  std::string header;
  for (int i = 0; i < 3; ++i)
    le32(header, 4); // nx ny nz
  le32(header, 2);   // mode: float32
  for (int i = 0; i < 3; ++i)
    le32(header, 0); // the start indices
  for (int i = 0; i < 3; ++i)
    le32(header, 4); // the sampling
  for (int i = 0; i < 3; ++i)
    le32(header, bits(4.f)); // the cell's lengths
  for (int i = 0; i < 3; ++i)
    le32(header, bits(90.f)); // ... and angles
  for (std::uint32_t axis : {1u, 2u, 3u})
    le32(header, axis);
  for (float f : {0.f, 63.f, 31.5f}) // min, max, mean
    le32(header, bits(f));
  header.resize(208, '\0');
  header += "MAP ";
  header += std::string("\x44\x44\0\0", 4); // little-endian machine stamp
  header.resize(1024, '\0');
  mrc += header;
  for (int i = 0; i < 64; ++i) {
    std::string w;
    le32(w, bits(static_cast<float>(i)));
    mrc += w;
  }
  return {rawiv, mrc};
}
