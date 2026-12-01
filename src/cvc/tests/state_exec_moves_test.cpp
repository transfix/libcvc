// Stage 3's move core (docs/STATE_EXEC_THREADED.md 4.3, 4.7, 4.15; S3.md S3a, section 4:
// WK-1..WK-10, PT-1, AD-1..AD-9, GT-1): the isolation walk, the process table's ordered insert,
// posted processes, moves between groups and the owner gate.
#include <cvc/core/app.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/detail/spawn_targets.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace se = cvc::state_exec;

namespace {

// S3a.0: what the interface commit builds (the gate, the registry, the directory's move, the
// refusals' names); the rest are its stubs.
TEST(MovesInterfaces, TheOwnerGateCountsWhatIsInFlight) {
  se::detail::owner_gate g;
  EXPECT_FALSE(g.closing());
  EXPECT_TRUE(g.enter());
  EXPECT_TRUE(g.enter());
  EXPECT_EQ(g.in_flight(), 2u);
  g.close();
  EXPECT_TRUE(g.closing());
  EXPECT_FALSE(g.enter()); // refused while closing, and not counted
  EXPECT_EQ(g.in_flight(), 2u);
  g.close(); // two closers nest
  g.reopen();
  EXPECT_TRUE(g.closing());
  g.leave();
  g.leave();
  EXPECT_EQ(g.in_flight(), 0u);
  g.reopen();
  EXPECT_FALSE(g.closing());
  EXPECT_TRUE(g.enter());
}

TEST(MovesInterfaces, TheRouterHandsOutOneGatePerOwner) {
  cvc::app app;
  se::exec_router &router = app.exec_router();
  std::shared_ptr<se::detail::owner_gate> a = router.owner_gate("doc.a");
  ASSERT_TRUE(a);
  EXPECT_EQ(router.owner_gate("doc.a"), a);
  EXPECT_NE(router.owner_gate("doc.b"), a);
  a->close();
  EXPECT_TRUE(router.owner_gate("doc.a")->closing()); // the same gate while one holds it
  a->reopen();
}

struct test_targets final : se::detail::spawn_targets {
  explicit test_targets(std::string o) : owner_(std::move(o)) {}
  const std::string &owner() const noexcept override { return owner_; }
  std::string owner_;
};

TEST(MovesInterfaces, TheSpawnTargetRegistryIsByOwner) {
  cvc::app app;
  se::exec_router &router = app.exec_router();
  EXPECT_EQ(router.spawn_targets_of("doc.a"), nullptr);
  auto t = std::make_shared<test_targets>("doc.a");
  router.register_spawn_targets("doc.a", t);
  EXPECT_EQ(router.spawn_targets_of("doc.a"), t);
  EXPECT_EQ(router.spawn_targets_of(""), nullptr);
  EXPECT_THROW(router.register_spawn_targets("doc.a", std::make_shared<test_targets>("doc.a")),
               std::logic_error);
  EXPECT_THROW(router.register_spawn_targets("", std::make_shared<test_targets>("")),
               std::invalid_argument);
  EXPECT_THROW(router.register_spawn_targets("doc.b", nullptr), std::invalid_argument);
  std::shared_ptr<se::detail::spawn_targets> held = router.spawn_targets_of("doc.a");
  router.unregister_spawn_targets("doc.a");
  EXPECT_EQ(router.spawn_targets_of("doc.a"), nullptr);
  EXPECT_EQ(held->owner(), "doc.a"); // a holder keeps it alive
  router.unregister_spawn_targets("doc.a");
}

TEST(MovesInterfaces, TheDirectoryMoveKeepsTheOwner) {
  cvc::app app;
  se::exec_group::options a;
  a.name = "a";
  a.app = &app;
  se::exec_group ga(a);
  se::exec_group::options b;
  b.name = "b";
  b.app = &app;
  se::exec_group gb(b);
  se::exec_directory &dir = app.exec_router().directory();
  dir.add(100000, ga.route(), "doc.a");
  dir.move(100000, gb.route());
  const std::optional<se::directory_entry> e = dir.find(100000);
  ASSERT_TRUE(e);
  EXPECT_EQ(e->group, gb.route());
  EXPECT_EQ(e->owner, "doc.a");
  dir.remove(100000);
}

TEST(MovesInterfaces, EachRefusalHasAName) {
  EXPECT_EQ(se::to_string(se::move_refusal::none), "none");
  EXPECT_EQ(se::to_string(se::move_refusal::not_ready), "not ready");
  EXPECT_EQ(se::to_string(se::move_refusal::shared), "shared");
  EXPECT_EQ(se::to_string(se::move_refusal::target_closed), "target closed");
}

TEST(MovesInterfaces, TheSyncSchedulerRefusesAMove) {
  se::scheduler sched;
  bool result = true;
  se::control_cmd cmd;
  cmd.what = se::control_cmd::kind::move;
  cmd.move = std::make_shared<se::move_order>();
  cmd.done = [&](bool r) { result = r; };
  EXPECT_TRUE(sched.post_control(-1, std::move(cmd)));
  sched.step(); // applies what is posted at its top
  EXPECT_FALSE(result);
}

} // namespace
