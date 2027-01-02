// One case of a document's `tests:` block (docs/ARIADNE.md §13): its name, its program and the
// step cap it runs under. The loader reads them (LoadResult::tests, MountResult::tests), and `ari
// test` and `arigl test` run them (host_test.h).
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace cvc {
namespace ariadne {

struct TestSpec {
  std::string name;
  std::string program;
  // Its own `max_steps:` (the map form, `name: {run: PROGRAM, max_steps: N}`): the step cap it
  // runs under in place of the run's (ariadne.limits.action_max_steps, which `--max-steps`
  // sets), 0 for none. Empty when it gives none.
  std::optional<std::uint64_t> max_steps;
  // The file it is written in, when a test suite's load gathered it (§13: the suite's, or its
  // target's, whose tests run first); empty for a document's own load, whose tests are all its.
  std::string source;
};

} // namespace ariadne
} // namespace cvc
