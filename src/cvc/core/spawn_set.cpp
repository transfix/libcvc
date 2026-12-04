// A host's spawn set (Stage 3, S3-Q3, S3-Q4; spawn_set.h has the rules). S3b.0's stub: nothing in
// the tree makes one yet, and the constructor refuses. S3b.1 (S) owns this file and builds it.
#include <cvc/core/app.h>
#include <cvc/core/spawn_set.h>
#include <cvc/state/state_exec/detail/spawn_targets.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/types.h>
#include <stdexcept>

namespace cvc {

namespace se = cvc::state_exec;

struct spawn_set::impl final : se::detail::spawn_targets {
  std::string owner_;
  const std::string &owner() const noexcept override { return owner_; }
  int place(se::detail::spawn_request &&) override {
    throw std::logic_error("spawn_set: not built yet (S3b.1)");
  }
  std::optional<se::published_process> ended(int) const override { return std::nullopt; }
};

spawn_set::spawn_set(cvc::app &, std::string owner, options) {
  if (owner.empty())
    throw std::invalid_argument("spawn_set: owner \"\" has no spawn set");
  throw std::logic_error("spawn_set: not built yet (S3b.1)");
}

spawn_set::~spawn_set() = default;

int spawn_set::spawn(const std::string &, se::execute_options, se::value_t) {
  throw std::logic_error("spawn_set: not built yet (S3b.1)");
}

std::vector<se::exec_group *> spawn_set::groups() const { return {}; }

void spawn_set::service() {}

std::optional<se::published_process> spawn_set::ended(int pid) const {
  return impl_ ? impl_->ended(pid) : std::nullopt;
}

const std::string &spawn_set::owner() const noexcept { return impl_->owner_; }

bool spawn_set::closed() const noexcept { return true; }

} // namespace cvc
