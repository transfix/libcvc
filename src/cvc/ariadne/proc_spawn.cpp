// Ariadne — proc-spawn and proc-kill (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9b): not bound yet.

#include <cvc/ariadne/proc_host.h>
#include <cvc/state/state_exec/intrinsics.h>

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

void bind_proc_verbs(cvc::app &app, const se::environment_ptr &env, se::intrinsics_context &ictx,
                     std::shared_ptr<const ProcGrant> grant) {
  if (ictx.host)
    bind_proc_verbs(app, env, *ictx.host, ictx.root_path, std::move(grant));
}
std::vector<std::string> scope_programs(se::document_scope *, const std::string &) { return {}; }
std::size_t close_scope_programs(se::document_scope *, const std::string &) { return 0; }
bool program_uses(se::document_scope *, const std::string &) { return false; }
void keep_program_channels(se::document_scope *, se::scheduler_base &) {}

} // namespace ariadne
} // namespace cvc
