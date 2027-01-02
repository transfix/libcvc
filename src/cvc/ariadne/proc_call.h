#ifndef CVC_ARIADNE_PROC_CALL_H
#define CVC_ARIADNE_PROC_CALL_H

// What proc-run (proc_host.cpp) and proc-spawn (proc_spawn.cpp) share: the host's settings, the
// checks a call passes before anything starts, and a document's count of what it runs. Internal to
// the library (cvc/ariadne/proc_host.h is the hosts' header).

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/ariadne/proc_host.h>
#include <cvc/core/process.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
namespace proc_detail {

// One scope's programs: how many are running, and when the last minute's started.
struct ScopeUse {
  int live = 0;
  std::deque<std::chrono::steady_clock::time_point> starts;
};

// Programs whose documents have gone: told to stop, and not waited for there, since a document
// closes on the host's own thread. The app waits for them as it goes, or as they have ended.
class Leaving {
public:
  void add(std::shared_ptr<cvc::process::Stream> stream);

private:
  std::mutex m_;
  std::vector<std::shared_ptr<cvc::process::Stream>> streams_; // each destructor waits for its end
};

// What enable_proc turned on.
struct ProcHost {
  std::shared_ptr<std::atomic<bool>> on = std::make_shared<std::atomic<bool>>(true);
  cvc::process::ProcPolicy policy;
  bool any = false;
  cvc::process::ProcLimits limits;
  std::vector<std::pair<std::string, std::string>> env; // what programs get, read once
  std::filesystem::path cwd;                            // the host's working folder, then
  std::weak_ptr<Leaving> leaving;                       // the app's

  std::mutex m; // the rest
  std::map<std::string, ScopeUse> use;
  std::uint64_t next_n = 0, starts = 0, unbounded_starts = 0;
  std::function<void(const ProcEvent &)> sink;
  // proc-spawn's programs that have not ended, by N: what stops one, from any thread
  // (disable_proc).
  std::map<std::uint64_t, std::function<void()>> spawned;
};
using ProcHostPtr = std::shared_ptr<ProcHost>;

// `app`'s, or null while its programs are off.
ProcHostPtr current_host(cvc::app &app);

// An event to the host's sink, from any thread, outside the host's lock.
void emit(const ProcHostPtr &h, const ProcEvent &e);

// "<verb>: <message>", raised as `cls`.
[[noreturn]] void raise(const char *verb, const char *cls, const std::string &message);

// What a refusal names: the verb and the caller, and the program it asked for.
struct Caller {
  const char *verb; // "proc-run", "proc-spawn"
  std::string scope;
  std::string program; // as the document named it
  std::size_t argc = 0;
};
// A refusal: logged, then raised as "<verb>: <program>: <reason>".
[[noreturn]] void refuse(const ProcHostPtr &h, const Caller &who, const char *cls,
                         const std::string &reason);

// The options both verbs take: OPTS' env, cwd and binary.
struct SharedOpts {
  std::optional<std::vector<std::string>> env;
  std::string cwd;
  bool binary = false;
};
// Take `key` into `o`: false when it is not one of the three.
bool shared_opt(const char *verb, const std::string &key, const cvc::state_exec::value_t &value,
                SharedOpts &o);

// A call that may run: its program, arguments, environment and folder, and the line that let it.
struct CheckedCall {
  Caller who;
  std::filesystem::path path;
  std::vector<std::string> args;
  std::vector<std::pair<std::string, std::string>> env;
  std::filesystem::path cwd;
  std::string line;
  bool unbounded = false; // through a `*` line or --proc-allow-any
};
// Every check but the limits', in the order proc_host.h gives them: PROGRAM and ARGS (the call's
// values), the host's lines (those `grant` reaches, for a mount), the folder and the {path}s.
// Raises what the document catches.
CheckedCall check_call(const ProcHostPtr &h, const char *verb, const std::string &scope,
                       const std::shared_ptr<const ProcGrant> &grant,
                       const cvc::state_exec::value_t &program,
                       const cvc::state_exec::value_t &args, const SharedOpts &opts);

// Count one more program of the call's document: refused (RuntimeError) past --proc-max-live
// running or --proc-rate started in the last minute. leave() once it has ended, or did not start.
void enter(const ProcHostPtr &h, const Caller &who);
void leave(const ProcHostPtr &h, const std::string &scope);

// The start event of `call`, its `n` and pid left for the caller.
ProcEvent start_event(const CheckedCall &call);

// Text a program wrote, as a DSL string: what is not UTF-8 replaced with U+FFFD.
std::string as_text(const std::string &s);

} // namespace proc_detail

// proc-spawn and proc-kill, bound by bind_proc_verbs for a program with a context (proc_spawn.cpp).
void bind_spawn_verbs(const proc_detail::ProcHostPtr &h,
                      const cvc::state_exec::environment_ptr &env,
                      cvc::state_exec::intrinsics_context *ictx,
                      const std::shared_ptr<const ProcGrant> &grant);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_PROC_CALL_H
