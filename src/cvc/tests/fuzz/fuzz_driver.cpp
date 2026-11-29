// The standalone fuzz driver (fuzz_harness.h): for a build without libFuzzer.
//
//   <harness> [--runs N] [--seed S] [--max-len BYTES] [--write-seeds DIR] [FILE|DIR ...]
//
// Runs every input once (the harness's own seeds, then each FILE, each regular file of each DIR),
// then N mutations (default 1000) of inputs picked from them, each 1 to 4 edits: a bit flipped, a
// byte or a 32-bit word set to an edge value, a range deleted, duplicated or filled with random
// bytes, the input cut short. The generator is seeded with S (default 1), so a run repeats, and a
// failing input can be found again by its run number, which goes to stderr before each run when
// CVC_FUZZ_VERBOSE is set. A crash is the run's failure; the driver itself never fails an input.

#include "fuzz_harness.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string read_file(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void run(const std::string &input) {
  LLVMFuzzerTestOneInput(reinterpret_cast<const std::uint8_t *>(input.data()), input.size());
}

std::string mutate(std::string s, std::mt19937_64 &rng, std::size_t max_len) {
  const auto pick = [&](std::size_t n) {
    return n == 0 ? std::size_t{0} : static_cast<std::size_t>(rng() % n);
  };
  static constexpr std::uint8_t kEdgeBytes[] = {0x00, 0x01, 0x7F, 0x80, 0xFF};
  static constexpr std::uint32_t kEdgeWords[] = {
      0u, 1u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0x0000FFFFu, 0x00010000u, 0x40000000u};
  const int edits = 1 + static_cast<int>(rng() % 4);
  for (int e = 0; e < edits; ++e) {
    switch (rng() % 8) {
    case 0: // a bit flipped
      if (!s.empty())
        s[pick(s.size())] ^= static_cast<char>(1u << (rng() % 8));
      break;
    case 1: // a byte set to an edge value
      if (!s.empty())
        s[pick(s.size())] = static_cast<char>(kEdgeBytes[pick(std::size(kEdgeBytes))]);
      break;
    case 2: // a word set to an edge value, either byte order
      if (s.size() >= 4) {
        std::uint32_t w = kEdgeWords[pick(std::size(kEdgeWords))];
        if (rng() & 1)
          w = (w >> 24) | ((w >> 8) & 0xFF00u) | ((w << 8) & 0xFF0000u) | (w << 24);
        std::memcpy(&s[pick(s.size() - 3)], &w, 4);
      }
      break;
    case 3: { // a range deleted
      if (s.empty())
        break;
      const std::size_t at = pick(s.size());
      s.erase(at, 1 + pick(std::min<std::size_t>(64, s.size() - at)));
      break;
    }
    case 4: { // a range duplicated
      if (s.empty() || s.size() >= max_len)
        break;
      const std::size_t at = pick(s.size());
      const std::size_t n = 1 + pick(std::min<std::size_t>(256, s.size() - at));
      s.insert(at, s.substr(at, n));
      break;
    }
    case 5: { // random bytes in
      const std::size_t at = pick(s.size() + 1);
      std::string junk(1 + pick(16), '\0');
      for (char &c : junk)
        c = static_cast<char>(rng());
      s.insert(at, junk);
      break;
    }
    case 6: // cut short
      if (!s.empty())
        s.resize(pick(s.size()));
      break;
    default: { // a byte copied from elsewhere in it
      if (s.size() >= 2)
        s[pick(s.size())] = s[pick(s.size())];
      break;
    }
    }
  }
  if (s.size() > max_len)
    s.resize(max_len);
  return s;
}

} // namespace

int main(int argc, char **argv) {
  long runs = 1000;
  unsigned long long seed = 1;
  std::size_t max_len = 1u << 20;
  std::string write_seeds;
  std::vector<std::string> inputs = cvc_fuzz_seeds();
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--runs" && i + 1 < argc)
      runs = std::atol(argv[++i]);
    else if (a == "--seed" && i + 1 < argc)
      seed = std::strtoull(argv[++i], nullptr, 10);
    else if (a == "--max-len" && i + 1 < argc)
      max_len = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
    else if (a == "--write-seeds" && i + 1 < argc)
      write_seeds = argv[++i];
    else if (std::filesystem::is_directory(a)) {
      for (const auto &e : std::filesystem::directory_iterator(a))
        if (e.is_regular_file())
          inputs.push_back(read_file(e.path()));
    } else if (std::filesystem::is_regular_file(a)) {
      inputs.push_back(read_file(a));
    } else {
      std::fprintf(stderr, "fuzz: no such file or option: %s\n", a.c_str());
      return 2;
    }
  }
  if (!write_seeds.empty()) {
    std::filesystem::create_directories(write_seeds);
    const std::vector<std::string> seeds = cvc_fuzz_seeds();
    for (std::size_t i = 0; i < seeds.size(); ++i)
      std::ofstream(std::filesystem::path(write_seeds) / ("seed" + std::to_string(i)),
                    std::ios::binary)
          << seeds[i];
    std::printf("fuzz: wrote %zu seeds to %s\n", seeds.size(), write_seeds.c_str());
    return 0;
  }
  if (inputs.empty())
    inputs.emplace_back();
  const bool verbose = std::getenv("CVC_FUZZ_VERBOSE") != nullptr;
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    if (verbose)
      std::fprintf(stderr, "fuzz: input %zu (%zu bytes)\n", i, inputs[i].size());
    run(inputs[i]);
  }
  std::mt19937_64 rng(seed);
  for (long r = 0; r < runs; ++r) {
    const std::string &base = inputs[static_cast<std::size_t>(rng() % inputs.size())];
    const std::string input = mutate(base, rng, max_len);
    if (verbose)
      std::fprintf(stderr, "fuzz: run %ld (%zu bytes)\n", r, input.size());
    run(input);
  }
  std::printf("fuzz: %zu inputs and %ld mutations, seed %llu: no crash\n", inputs.size(), runs,
              seed);
  return 0;
}
