// `ari run --headless`'s loop: see inc/cvc/ariadne/headless.h.

#include <cvc/ariadne/headless.h>

namespace cvc {
namespace ariadne {

HeadlessExit run_headless(AppRuntime &, const HeadlessOptions &) {
  HeadlessExit how;
  how.status = -1; // not written yet
  return how;
}

} // namespace ariadne
} // namespace cvc
