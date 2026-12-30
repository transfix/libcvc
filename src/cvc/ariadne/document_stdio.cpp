// The kinds of host a document's stdio has: see inc/cvc/ariadne/document_stdio.h.

#include <cvc/ariadne/document_stdio.h>
#include <cvc/state/state_exec/builtins.h> // print_to_stdout, print_to_stderr
#include <cvc/state/state_exec/stdio_pump.h>
#include <memory>
#include <utility>

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

DocumentStdio edge_stdio(se::stdio_edge &edge, bool read_stdin) {
  DocumentStdio io;
  io.in = read_stdin ? &edge : nullptr;
  io.sink = [&edge](const std::string &own, const std::string &mount) {
    se::stdio_edge_sink_options o;
    o.own_scope = own;
    o.mounted = !mount.empty();
    // A mount's is labelled with the mount, whatever scope inside it sent it. On the document's
    // own keys a message from elsewhere (a host's, another document's through a '/' name) is
    // labelled with where it came from.
    o.label = [mount](const std::string &scope) { return mount.empty() ? scope : mount; };
    return se::stdio_edge_sink(edge, std::move(o));
  };
  return io;
}

DocumentStdio line_stdio(StdioLineFn line) {
  DocumentStdio io;
  auto fn = std::make_shared<const StdioLineFn>(std::move(line));
  io.sink = [fn](const std::string &, const std::string &mount) {
    se::stdio_sink sink;
    sink.write = [fn, label = se::stdio_label(mount)](se::stdio_name n, const se::value_t &msg) {
      se::each_stdio_line(se::stdio_payload(msg),
                          [&](std::string_view one) { (*fn)(n, label, one); });
    };
    return sink;
  };
  return io;
}

DocumentStdio console_stdio() {
  DocumentStdio io;
  io.sink = [](const std::string &, const std::string &) {
    se::stdio_sink sink;
    sink.write = [](se::stdio_name n, const se::value_t &msg) {
      // The writers add the newline print's message already ends with.
      std::string text = se::stdio_payload(msg);
      if (!text.empty() && text.back() == '\n')
        text.pop_back();
      if (n == se::stdio_name::err)
        se::print_to_stderr(std::move(text));
      else
        se::print_to_stdout(std::move(text));
    };
    return sink;
  };
  return io;
}

StdioLog::StdioLog(Options options) : o_(std::move(options)) {}

DocumentStdio StdioLog::stdio() { return console_stdio(); }

void StdioLog::step() noexcept {}

} // namespace ariadne
} // namespace cvc
