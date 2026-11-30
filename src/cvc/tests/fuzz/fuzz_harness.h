#ifndef CVC_FUZZ_HARNESS_H
#define CVC_FUZZ_HARNESS_H

// libcvc's fuzz harnesses: the native readers a stranger's bytes reach once a sandboxed document
// loads them (docs/roadmap/ARIADNE_SHELL.md 4.12, SH12), in the order of their exposure: the media
// player (FFmpeg), the image decoders, the glTF and mesh readers, the volume readers, the YAML
// parser (with the .ari loader over it) and the archive reader.
//
// Each harness is one LLVMFuzzerTestOneInput. Built with CVC_FUZZ_LIBFUZZER (clang), it links
// libFuzzer and its sanitizers; otherwise it links fuzz_driver.cpp, a small deterministic mutator
// that every platform can run, and ctest runs a short smoke pass of it over the harness's seeds
// (cvc_fuzz_seeds, valid inputs built in code, so no binary files live in the repository) and any
// seed files the test names.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size);

// Valid inputs for the harness's reader, which the standalone driver mutates. libFuzzer builds
// can write them out as a starting corpus (--write-seeds DIR).
std::vector<std::string> cvc_fuzz_seeds();

#endif // CVC_FUZZ_HARNESS_H
