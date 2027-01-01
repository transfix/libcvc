// The kinds of host a document's stdio has: see inc/cvc/ariadne/document_stdio.h.

#include <cvc/ariadne/document_stdio.h>
#include <cvc/state/state_exec/builtins.h> // print_to_stdout, print_to_stderr
#include <cvc/state/state_exec/stdio_pump.h>
#include <memory>
#include <utility>

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

DocumentStdio edge_stdio(se::stdio_edge &edge, bool read_stdin, bool drop_when_gone) {
  DocumentStdio io;
  io.in = read_stdin ? &edge : nullptr;
  io.sink = [&edge, drop_when_gone](const std::string &own, const std::string &mount) {
    se::stdio_edge_sink_options o;
    o.drop_when_gone = drop_when_gone;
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
  io.own_streams = true;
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

DocumentStdio StdioLog::stdio() {
  return line_stdio([this](se::stdio_name n, const std::string &mount, std::string_view text) {
    line(n, mount, text);
  });
}

void StdioLog::step() noexcept { step_lines_ = step_bytes_ = 0; }

void StdioLog::line(se::stdio_name name, const std::string &mount, std::string_view text) {
  if (step_lines_ >= o_.step_lines || step_bytes_ + text.size() > o_.step_bytes) {
    // Said at the first and at each ten times as many: a flood of its own otherwise.
    if (++dropped_ == say_at_) {
      say_at_ *= 10;
      o_.write(se::stdio_name::err,
               o_.label + ": " + std::to_string(dropped_) + (dropped_ == 1 ? " line" : " lines") +
                   " of its output dropped: more than " + std::to_string(o_.step_lines) +
                   " lines or " + std::to_string(o_.step_bytes / 1024) + " KiB in one step");
    }
    return;
  }
  ++step_lines_;
  step_bytes_ += text.size();
  ++lines_;
  std::string out = o_.label + (name == se::stdio_name::err ? ": stderr" : ": stdout");
  if (!mount.empty())
    out += " [" + mount + "]";
  out += ": ";
  out += text;
  o_.write(name, out);
}

} // namespace ariadne
} // namespace cvc
