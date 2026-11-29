// Fuzz the YAML parser and the .ari loader over it (fuzz_harness.h): a fetched document's text as
// load_string parses it (yaml-cpp, then the loader's walk of every block). A remote document is
// parsed before anything of it runs, so this is the first native code its bytes meet.

#include "fuzz_harness.h"

#include <cvc/ariadne/loader.h>
#include <cvc/core/app.h>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > (1u << 18))
    return 0;   // a document of more than 256 KB: the parser's speed, not its safety
  cvc::app app; // an app of its own each time: no state outlives an input (and no singleton)
  (void)cvc::ariadne::load_string(app, std::string(reinterpret_cast<const char *>(data), size));
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  return {
      R"ari(meta: { name: Seed, min_libcvc: "0.0.0" }
state: { count: 0 }
init: (state-set "count" 1)
on_tick: (state-incr "count" 1)
units:
  row: { group: [ { text: "{label}" }, { button: Go, on: "(state-incr \"count\" 1)" } ] }
windows:
  - window: Seed
    id: seed
    children:
      - include: row
        args: { label: one }
      - text: count
        bind: count
      - slider_int: n
        bind: n
        min: 0
        max: 9
)ari",
      R"ari(meta: { name: Shell, min_libcvc: "0.0.0" }
requires: [{ name: net.origin, origins: [https://x.org], optional: true }]
data: { t: t.json }
root:
  - mounts: apps
    grants: [extend.tray]
  - load: other.ari
    as: o
    args: { who: me }
)ari",
      "{ meta: { name: J }, root: [ { text: [1, 2, {a: &x b}, *x] } ] }\n"};
}
