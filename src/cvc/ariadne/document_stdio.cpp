// The kinds of host a document's stdio has: see inc/cvc/ariadne/document_stdio.h.

#include <cvc/ariadne/document_stdio.h>

namespace cvc {
namespace ariadne {

DocumentStdio edge_stdio(cvc::state_exec::stdio_edge &, bool) { return {}; }
DocumentStdio line_stdio(StdioLineFn) { return {}; }
DocumentStdio console_stdio() { return {}; }

} // namespace ariadne
} // namespace cvc
