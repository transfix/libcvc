// Stage 2's router and process control across groups (docs/STATE_EXEC_THREADED.md 4.5, 4.6, 8.4;
// S2.md S2b, section 4: MS-1..MS-12, PL-6..PL-8, KO-3, RT-1, DT-3, DT-4).
#include <cvc/core/app.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <gtest/gtest.h>

namespace se = cvc::state_exec;

namespace {

// S2b.0: the handles and the registrations, which S2b.0 builds (the rest are its stubs).
TEST(RouterInterfaces, AClosedHandleRefusesEveryPost) {
  se::group_ref none;
  EXPECT_FALSE(none);
  EXPECT_TRUE(none.closed());
  EXPECT_FALSE(none.post_message("k", se::value_t(std::string("x"))));

  se::async_scheduler sched;
  const se::group_ref ref = se::group_ref::make(sched, nullptr);
  ASSERT_TRUE(ref);
  EXPECT_TRUE(ref.is_group0());
  EXPECT_FALSE(ref.closed());
  bool visited = false;
  EXPECT_TRUE(ref.visit([&](se::async_scheduler &s) { visited = &s == &sched; }));
  EXPECT_TRUE(visited);
  ref.close();
  EXPECT_TRUE(ref.closed());
  EXPECT_FALSE(ref.post_message("k", se::value_t(std::string("x"))));
  EXPECT_FALSE(ref.visit([](se::async_scheduler &) {}));
}

TEST(RouterInterfaces, TheLongestRegisteredPrefixIsTheHome) {
  cvc::app app;
  se::exec_router &router = app.exec_router();
  EXPECT_FALSE(router.active());
  se::exec_group::options a;
  a.name = "a";
  a.app = &app;
  a.channel_prefixes = {"docs.a"};
  se::exec_group ga(a);
  se::exec_group::options ab;
  ab.name = "ab";
  ab.app = &app;
  ab.channel_prefixes = {"docs.a.b"};
  se::exec_group gab(ab);
  EXPECT_TRUE(router.active());
  EXPECT_EQ(router.home_of("docs.a.x"), ga.route());
  EXPECT_EQ(router.home_of("docs.a"), ga.route());
  EXPECT_EQ(router.home_of("docs.a.b.c"), gab.route());
  EXPECT_EQ(router.home_of("docs.ab"), router.home_of("other")); // not under "docs.a"
  EXPECT_TRUE(router.home_of("other").is_group0());              // group 0, built for it
}

// S2b.0a: a teardown's forward skips closed homes; a plain group is an island; broadcast ids are
// unique in the app.
TEST(RouterInterfaces, ATeardownForwardsPastClosedHomes) {
  cvc::app app;
  se::exec_router &router = app.exec_router();
  se::exec_group::options a;
  a.name = "a";
  a.app = &app;
  a.channel_prefixes = {"docs.a"};
  se::exec_group ga(a);
  se::exec_group::options ab;
  ab.name = "ab";
  ab.app = &app;
  ab.channel_prefixes = {"docs.a.b"};
  se::exec_group gab(ab);
  se::exec_group::options plain;
  plain.name = "plain";
  plain.app = &app;
  se::exec_group gp(plain);
  EXPECT_TRUE(router.has_prefix(ga.route()));
  EXPECT_FALSE(router.has_prefix(gp.route())); // an island
  EXPECT_TRUE(router.has_prefix(router.home_of("other")));
  gab.route().close();                                  // as its teardown's first step does
  EXPECT_EQ(router.home_of("docs.a.b.c"), gab.route()); // its late queue takes posts until done
  EXPECT_EQ(router.new_home_of("docs.a.b.c"), ga.route());
  ga.route().close();
  EXPECT_TRUE(router.new_home_of("docs.a.b.c").is_group0());
  const std::uint64_t b1 = router.new_broadcast_id();
  EXPECT_NE(b1, 0u);
  EXPECT_NE(router.new_broadcast_id(), b1);
}

} // namespace

// --- R's unit tests (S2b.1, S2b.4) ---

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using se::value_t;
using route_kind = se::detail::route_entry::kind;

// A scheduler of an app for R's cases, with the intrinsics bound and no chroot (a channel's key is
// its name), pumped by hand on the test thread with steps-only budgets: an exec_group's (with the
// prefixes it is the home of), or group 0's. The context goes after the group, whose teardown kills
// and reaps its processes; group 0's processes must have ended before the world goes.
struct r_world {
  se::intrinsics_context ictx;
  se::environment_ptr env = se::builtins::make_default_environment();
  std::unique_ptr<se::exec_group> group; // null: group 0
  se::async_scheduler *sched = nullptr;

  r_world(cvc::app &app, const std::string &name, std::vector<std::string> prefixes = {}) {
    se::exec_group::options o;
    o.name = name;
    o.app = &app;
    o.watch_root = &cvc::state::instance(app);
    o.channel_prefixes = std::move(prefixes);
    group = std::make_unique<se::exec_group>(std::move(o));
    sched = &group->sched();
    bind(app);
  }
  explicit r_world(cvc::app &app) : sched(&app.exec_scheduler()) { bind(app); }
  ~r_world() { env.reset(); }
  r_world(const r_world &) = delete;
  r_world &operator=(const r_world &) = delete;

  void bind(cvc::app &app) {
    ictx.sched = sched;
    ictx.proc = se::make_process();
    ictx.proc->pid = 0;
    se::apply_chroot(ictx, cvc::state::instance(app), "");
    se::register_intrinsics(env, &ictx);
  }
  int submit(const std::string &src) {
    se::execute_options o;
    o.env = se::environment::extend(env);
    o.max_time = 300.0; // a backstop only
    return group ? group->execute(src, o) : sched->execute(src, o);
  }
  void pump() {
    if (group) {
      group->pump(se::pump_budget{100000, std::numeric_limits<double>::infinity()});
      return;
    }
    sched->drain_ingress();
    sched->wake_awaiting();
    sched->sync_run_steps(100000);
  }
  std::string result(int pid) const {
    const std::optional<value_t> r = sched->get_result(pid);
    const std::string *s = r ? std::get_if<std::string>(&r->v) : nullptr;
    return s ? *s : "(no string result)";
  }
  se::process_status status(int pid) const { return sched->get_process_info(pid)->status; }
  se::async_scheduler::ingress_stats counters() const { return sched->ingress_counters(); }
};

value_t str(const char *s) { return value_t(std::string(s)); }

// A message as msg-send's envelope carries it, with its payload.
value_t envelope(const char *payload) { return se::make_dict({{"payload", str(payload)}}); }

se::detail::route_entry entry(route_kind what, const std::string &key, value_t value = {}) {
  se::detail::route_entry e;
  e.what = what;
  e.key = key;
  e.value = std::move(value);
  return e;
}

se::control_cmd query(std::function<void(se::scheduler_base &)> fn) {
  se::control_cmd q;
  q.what = se::control_cmd::kind::query;
  q.query = std::move(fn);
  return q;
}

// The pending FIFO of `key`, emptied in order (strings, or envelopes' payloads).
std::vector<std::string> drain_fifo(se::async_scheduler &s, const std::string &key) {
  std::vector<std::string> out;
  while (const std::optional<value_t> m = s.pop_pending_message(key)) {
    if (const std::string *t = std::get_if<std::string>(&m->v)) {
      out.push_back(*t);
    } else if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&m->v)) {
      for (const auto &[k, v] : **d)
        if (k == "payload")
          out.push_back(std::get<std::string>(v.v));
    }
  }
  return out;
}

const char *const kReceive = R"((get-attr (msg-recv "h.k") "payload"))";

// S2b.1: messages, commands and router entries apply in post order across kinds (S2-Q10); the
// settled calls after them. Before, a drain applied every message, then the calls, then the
// commands.
TEST(RouterR, TheOrderedIngressAppliesInPostOrder) {
  se::async_scheduler sched;
  std::vector<std::size_t> seen;
  const auto look = [&] {
    return query([&](se::scheduler_base &s) { seen.push_back(s.pending_message_count("k")); });
  };
  ASSERT_TRUE(sched.post_message("k", str("a")));
  ASSERT_TRUE(sched.post_control(-1, look()));
  ASSERT_TRUE(sched.post_route(entry(route_kind::send, "k", str("b"))));
  ASSERT_TRUE(sched.post_control(-1, look()));
  ASSERT_TRUE(sched.post_message("k", str("c")));
  ASSERT_TRUE(sched.post_control(-1, look()));
  sched.drain_ingress();
  EXPECT_EQ(seen, (std::vector<std::size_t>{1, 2, 3}));
  EXPECT_EQ(drain_fifo(sched, "k"), (std::vector<std::string>{"a", "b", "c"}));

  // A settled call is applied after the queue, a command posted after it included: the command
  // sees the call's waiter still waiting.
  const int pid = sched.execute(std::string("(+ 1 2)"));
  auto call = std::make_shared<se::async_call>("probe", pid); // not tracked: its finish wakes
  ASSERT_TRUE(sched.receive_message(pid, call->channel()));
  se::process_status at_command = se::process_status::ready;
  sched.post_async_completion(call);
  sched.post_control(
      -1, query([&](se::scheduler_base &s) { at_command = s.get_process_info(pid)->status; }));
  sched.drain_ingress();
  EXPECT_EQ(at_command, se::process_status::waiting);
  EXPECT_EQ(sched.get_process_info(pid)->status, se::process_status::ready);
}

// The throw rule (exec_router.h; S0.7): the entry that threw is not put back and is counted; a
// command that threw is refused; what was not applied goes back to the front, ahead of later
// posts, and the next drain applies it.
TEST(RouterR, TheThrowRuleCountsTheEntryAndRequeuesTheRest) {
  se::async_scheduler sched;
  bool paused = false;
  const int pid = sched.execute(std::string("(begin (set i 0) (while #t (set i (+ i 1))))"));
  ASSERT_TRUE(sched.post_message("k", str("a")));
  ASSERT_TRUE(sched.post_control(
      -1, query([](se::scheduler_base &) { throw std::runtime_error("the query threw"); })));
  ASSERT_TRUE(sched.post_message("k", str("b")));
  se::control_cmd pause;
  pause.what = se::control_cmd::kind::pause;
  pause.done = [&](bool ok) { paused = ok; };
  ASSERT_TRUE(sched.post_control(pid, std::move(pause)));
  EXPECT_THROW(sched.drain_ingress(), std::runtime_error);
  EXPECT_EQ(sched.pending_message_count("k"), 1u) << "applied past the throw, or not before it";
  EXPECT_FALSE(paused);
  EXPECT_TRUE(sched.has_pending_ingress());
  EXPECT_TRUE(sched.has_pending_control());
  const se::async_scheduler::ingress_stats c = sched.ingress_counters();
  EXPECT_EQ(c.throw_dropped, 1u);
  EXPECT_EQ(c.control_refused, 1u);
  ASSERT_TRUE(sched.post_message("k", str("c"))); // after the throw: behind what went back
  sched.drain_ingress();
  EXPECT_TRUE(paused);
  EXPECT_EQ(sched.get_process_info(pid)->status, se::process_status::paused);
  EXPECT_EQ(drain_fifo(sched, "k"), (std::vector<std::string>{"a", "b", "c"}));
  EXPECT_EQ(sched.ingress_counters().throw_dropped, 1u);
}

// The destructor (S2-Q10): commands refused, plain messages dropped and counted, router entries
// bounced to their homes: a deliver as a requeue to its home (at the front there), a send to the
// key's home; a stale copy of a message a local waiter took is dropped and counted. With no router
// a router entry is dropped and counted.
TEST(RouterR, TheDestructorBouncesRouterEntries) {
  cvc::app app;
  r_world h(app, "h", {"h"});
  bool refused = false;
  se::async_scheduler::ingress_stats at_end;
  {
    se::async_scheduler x;
    x.set_router(&app.exec_router(), se::group_ref::make(x, nullptr)); // in no registration
    se::detail::route_entry d = entry(route_kind::deliver, "h.k", envelope("d"));
    d.from = h.group->route();
    d.pid = 99999;
    d.seq = 1;
    ASSERT_TRUE(x.post_route(std::move(d)));
    ASSERT_TRUE(x.post_route(entry(route_kind::send, "h.k", envelope("s"))));
    se::detail::route_entry stale = entry(route_kind::deliver, "h.k", envelope("z"));
    stale.from = h.group->route();
    stale.pid = 99998;
    stale.seq = 1;
    stale.requeue_if_stale = false;
    ASSERT_TRUE(x.post_route(std::move(stale)));
    ASSERT_TRUE(x.post_message("x#plain", str("p"))); // a '#' key: never routed, queued here
    se::control_cmd kill;
    kill.what = se::control_cmd::kind::kill;
    kill.done = [&](bool applied) {
      refused = !applied;
      at_end = x.ingress_counters(); // the entries before it are done with
    };
    ASSERT_TRUE(x.post_control(1, std::move(kill)));
  }
  EXPECT_TRUE(refused);
  EXPECT_EQ(at_end.destroy_dropped, 1u); // the plain message
  EXPECT_EQ(at_end.stale_dropped, 1u);
  h.sched->drain_ingress();
  EXPECT_EQ(drain_fifo(*h.sched, "h.k"), (std::vector<std::string>{"d", "s"}));
  EXPECT_EQ(h.counters().requeued, 1u);

  se::async_scheduler::ingress_stats lone;
  {
    se::async_scheduler y; // no router: nowhere to bounce to
    ASSERT_TRUE(y.post_route(entry(route_kind::send, "k", str("v"))));
    ASSERT_TRUE(y.post_message("k", str("w")));
    se::control_cmd kill;
    kill.what = se::control_cmd::kind::kill;
    kill.done = [&](bool) { lone = y.ingress_counters(); };
    ASSERT_TRUE(y.post_control(1, std::move(kill)));
  }
  EXPECT_EQ(lone.destroy_dropped, 2u);
}

// The cap (S2-Q10): capped entries (host messages, sends not uncapped) past ingress_cap() are
// refused and counted; nothing else is; a drain empties the count; 0 is no cap. The tree's
// state_exec.groups.ingress_cap applies unless set_ingress_cap was called. A msg-send to a home
// at its cap gives {status "error", path, reason "ingress full"}.
TEST(RouterR, TheIngressCapRefusesCappedEntriesOnly) {
  se::async_scheduler s;
  EXPECT_EQ(s.ingress_cap(), 65536u);
  s.set_ingress_cap(2);
  EXPECT_TRUE(s.post_message("k", str("a")));
  EXPECT_TRUE(s.post_message("k", str("b")));
  EXPECT_FALSE(s.post_message("k", str("c")));
  EXPECT_FALSE(s.post_route(entry(route_kind::send, "k", str("d"))));
  se::detail::route_entry rehomed = entry(route_kind::send, "k", str("e"));
  rehomed.uncapped = true;
  EXPECT_TRUE(s.post_route(std::move(rehomed)));
  EXPECT_TRUE(s.post_route(entry(route_kind::requeue, "k", str("f"))));
  EXPECT_TRUE(s.post_control(-1, query([](se::scheduler_base &) {})));
  EXPECT_EQ(s.ingress_counters().ingress_refused, 2u);
  s.drain_ingress();
  EXPECT_TRUE(s.post_message("k", str("g"))) << "a drain empties the cap's count";
  s.set_ingress_cap(0);
  for (int i = 0; i < 100; ++i)
    EXPECT_TRUE(s.post_message("k", str("h")));
  EXPECT_EQ(s.ingress_counters().ingress_refused, 2u);

  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("state_exec.groups.ingress_cap").value(std::string("1"));
  r_world home(app, "h", {"h"});
  home.pump(); // a run loop reads the tree's settings
  EXPECT_EQ(home.sched->ingress_cap(), 1u);
  r_world sender(app, "s");
  const int pid = sender.submit(R"((begin (msg-send "h.k" "one") (msg-send "h.k" "two")))");
  sender.pump();
  const std::optional<value_t> r = sender.sched->get_result(pid);
  ASSERT_TRUE(r && std::holds_alternative<se::dict_ptr>(r->v));
  std::vector<std::string> keys;
  std::string status, reason;
  for (const auto &[k, v] : *std::get<se::dict_ptr>(r->v)) {
    keys.push_back(k);
    if (k == "status")
      status = std::get<std::string>(v.v);
    if (k == "reason")
      reason = std::get<std::string>(v.v);
  }
  EXPECT_EQ(keys, (std::vector<std::string>{"status", "path", "reason"}));
  EXPECT_EQ(status, "error");
  EXPECT_EQ(reason, "ingress full");
  EXPECT_EQ(home.counters().ingress_refused, 1u);
  home.sched->set_ingress_cap(5); // wins over the tree's from now on
  tree("state_exec.groups.ingress_cap").value(std::string("3"));
  home.pump();
  EXPECT_EQ(home.sched->ingress_cap(), 5u);
  EXPECT_EQ(drain_fifo(*home.sched, "h.k").size(), 1u);
}

// deliver_to (td 4.6): only the wait it was meant for, by pid, recv_seq and key; recv_seq moves at
// every park, so an answered or older wait is stale.
TEST(RouterR, DeliverToIsForOneWaitOnly) {
  se::async_scheduler s;
  const int pid = s.execute(std::string("(+ 1 2)"));
  ASSERT_TRUE(s.receive_message(pid, "k")); // its first park: recv_seq 1
  EXPECT_FALSE(s.deliver_to(pid, 2, "k", str("x")));
  EXPECT_FALSE(s.deliver_to(pid, 1, "j", str("x")));
  EXPECT_FALSE(s.deliver_to(pid + 1, 1, "k", str("x")));
  EXPECT_EQ(s.get_process_info(pid)->status, se::process_status::waiting);
  EXPECT_TRUE(s.deliver_to(pid, 1, "k", str("x")));
  EXPECT_EQ(s.get_process_info(pid)->status, se::process_status::ready);
  EXPECT_FALSE(s.deliver_to(pid, 1, "k", str("x"))) << "an answered wait took a second message";
  ASSERT_TRUE(s.receive_message(pid, "k")); // recv_seq 2
  EXPECT_FALSE(s.deliver_to(pid, 1, "k", str("x")));
  EXPECT_TRUE(s.deliver_to(pid, 2, "k", str("y")));
  EXPECT_TRUE(s.check_tables());
}

// A requeue (S2-Q10) goes to the front of the pending FIFO, past max_pending_messages, whose
// drops are counted.
TEST(RouterR, ARequeueGoesToTheFrontPastTheCap) {
  se::async_scheduler s;
  s.max_pending_messages = 2;
  s.post_message("k", str("a"));
  s.post_message("k", str("b"));
  s.post_message("k", str("c")); // the FIFO is full: dropped
  s.drain_ingress();
  EXPECT_EQ(s.ingress_counters().pending_dropped, 1u);
  ASSERT_TRUE(s.post_route(entry(route_kind::requeue, "k", str("z"))));
  s.drain_ingress();
  EXPECT_EQ(s.pending_message_count("k"), 3u);
  EXPECT_EQ(s.ingress_counters().requeued, 1u);
  EXPECT_EQ(drain_fifo(s, "k"), (std::vector<std::string>{"z", "a", "b"}));
}

// Broadcast tracking (exec_router.h): with no local waiter and two remote ones, a message whose
// copies all come back stale is queued once at its home; with one copy taken, the other stale copy
// is dropped there. A copy of a message a local waiter took is dropped at its receiver when stale.
TEST(RouterR, BroadcastTrackingQueuesOnceOrDrops) {
  for (const bool one_taken : {false, true}) {
    cvc::app app;
    r_world h(app, "h", {"h"}), r1(app, "r1"), r2(app, "r2");
    const int p1 = r1.submit(kReceive), p2 = r2.submit(kReceive);
    r1.pump();
    r2.pump(); // each parks, and subscribes at h
    h.pump();  // two remote waiters
    ASSERT_EQ(r1.status(p1), se::process_status::waiting);
    ASSERT_TRUE(h.sched->post_message("h.k", envelope("hi")));
    h.pump(); // a tracked copy to each
    if (!one_taken)
      r1.sched->kill(p1);
    r2.sched->kill(p2);
    r1.pump();
    r2.pump(); // a stale copy goes back; a taken one says so
    h.pump();
    if (one_taken) {
      EXPECT_EQ(r1.result(p1), "hi");
      EXPECT_EQ(h.sched->pending_message_count("h.k"), 0u) << "delivered twice";
      EXPECT_EQ(h.counters().stale_dropped, 1u);
      EXPECT_EQ(h.counters().requeued, 0u);
    } else {
      EXPECT_EQ(h.sched->pending_message_count("h.k"), 1u) << "lost, or queued twice";
      EXPECT_EQ(h.counters().requeued, 1u);
    }
  }
  // A local waiter at the home took it: the remote copy goes untracked, dropped when stale.
  cvc::app app;
  r_world h(app, "h", {"h"}), r1(app, "r1");
  const int p1 = r1.submit(kReceive);
  r1.pump();
  const int ph = h.submit(kReceive);
  h.pump(); // r1's record, and h's own waiter
  ASSERT_TRUE(h.sched->post_message("h.k", envelope("hi")));
  h.pump();
  EXPECT_EQ(h.result(ph), "hi");
  r1.sched->kill(p1);
  r1.pump();
  h.pump();
  EXPECT_EQ(r1.counters().stale_dropped, 1u);
  EXPECT_EQ(h.sched->pending_message_count("h.k"), 0u);
  EXPECT_EQ(h.counters().requeued, 0u);
}

// A home's teardown (exec_router.h, S2b.0a): its pending messages (in FIFO order), its
// remote-waiter records (subscribes with the same seq), then its queued sends and host posts of
// keys it homed (uncapped, in queue order), go to the keys' new home, here group 0, built for it:
// group 0's FIFO keeps the order the dying home took them in, past group 0's own cap.
TEST(RouterR, ATornDownHomeForwardsWhatItHoldsInOrder) {
  cvc::app app;
  r_world r(app, "r");
  auto g = std::make_unique<r_world>(app, "g", std::vector<std::string>{"g"});
  ASSERT_TRUE(g->sched->post_message("g.k", envelope("a")));
  ASSERT_TRUE(g->sched->post_message("g.k", envelope("b")));
  const int p = r.submit(R"((get-attr (msg-recv "g.j") "payload"))");
  r.pump(); // subscribes at g
  g->pump();
  ASSERT_EQ(g->sched->pending_message_count("g.k"), 2u);
  ASSERT_TRUE(g->sched->post_route(entry(route_kind::send, "g.k", envelope("q")))); // queued
  ASSERT_TRUE(g->sched->post_message("g.k", envelope("h")));                        // queued
  se::async_scheduler &g0 = app.exec_scheduler();
  g0.max_pending_messages = 1; // a rehomed message is never dropped by its move
  g.reset();
  g0.drain_ingress();
  EXPECT_EQ(drain_fifo(g0, "g.k"), (std::vector<std::string>{"a", "b", "q", "h"}));
  EXPECT_EQ(g0.ingress_counters().pending_dropped, 0u);
  // r's wait moved with its record: a message there reaches it.
  ASSERT_TRUE(g0.post_message("g.j", envelope("moved")));
  g0.drain_ingress();
  r.pump();
  EXPECT_EQ(r.result(p), "moved");
}

// A teardown forwards its broadcast trackers (adopt, S2b.0a): a copy taken and one stale after
// the home went are answered at the new home, which adopted the tracker, so the stale copy is
// dropped there, not delivered a second time.
TEST(RouterR, ATornDownHomesTrackerIsAdopted) {
  cvc::app app;
  r_world r1(app, "r1"), r2(app, "r2");
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  const int p1 = r1.submit(kReceive), p2 = r2.submit(kReceive);
  r1.pump();
  r2.pump();
  h->pump(); // two records
  ASSERT_TRUE(h->sched->post_message("h.k", envelope("once")));
  h->pump(); // a tracked copy to each
  r2.sched->kill(p2);
  se::async_scheduler &g0 = app.exec_scheduler();
  h.reset(); // its tracker goes to group 0 as an adopt
  r1.pump(); // taken: to h, closed and unregistered, resolved again to group 0
  r2.pump(); // stale: a requeue, likewise
  g0.drain_ingress();
  EXPECT_EQ(r1.result(p1), "once");
  EXPECT_EQ(g0.total_pending_messages(), 0u) << "the stale copy was queued: a second delivery";
  EXPECT_EQ(g0.ingress_counters().stale_dropped, 1u);
  EXPECT_EQ(g0.ingress_counters().requeued, 0u);
}

// The next waiter for a requeue (S2b.0a) is the earliest local waiter (in park order, whatever
// the pids), else the earliest record: one waiter, not every one.
TEST(RouterR, ARequeueGoesToTheEarliestWaiterOnly) {
  se::async_scheduler s;
  const int p1 = s.execute(std::string("(+ 1 2)"));
  const int p2 = s.execute(std::string("(+ 1 2)"));
  ASSERT_TRUE(s.receive_message(p2, "k")); // parks first
  ASSERT_TRUE(s.receive_message(p1, "k"));
  ASSERT_TRUE(s.post_route(entry(route_kind::requeue, "k", str("v"))));
  s.drain_ingress();
  EXPECT_EQ(s.get_process_info(p2)->status, se::process_status::ready);
  EXPECT_EQ(s.get_process_info(p1)->status, se::process_status::waiting);
  EXPECT_TRUE(s.check_tables());

  cvc::app app;
  r_world h(app, "h", {"h"}), r1(app, "r1"), r2(app, "r2");
  const int q1 = r1.submit(kReceive), q2 = r2.submit(kReceive);
  r2.pump(); // subscribes first
  r1.pump();
  h.pump(); // records r2's wait, then r1's
  ASSERT_TRUE(h.sched->post_route(entry(route_kind::requeue, "h.k", envelope("next"))));
  h.pump();
  r1.pump();
  r2.pump();
  EXPECT_EQ(r2.result(q2), "next");
  EXPECT_EQ(r1.status(q1), se::process_status::waiting);
  EXPECT_EQ(h.sched->pending_message_count("h.k"), 0u);
}

// IO-9b: a host that waits to receive (channel_flow.h) is a waiter too: a requeue goes to one, in
// the order they wait, and is queued only when none does.
TEST(RouterR, IO9b_ARequeueGoesToOneHostThatWaits) {
  se::async_scheduler s;
  std::vector<std::string> got;
  const auto take = [&got](const std::string &name) {
    return [&got, name](const value_t *m, const se::channel_end *) {
      got.push_back(name + ":" + (m ? std::get<std::string>(m->v) : "end"));
    };
  };
  using kind = se::host_receive_result::kind;
  ASSERT_EQ(s.host_receive("k", take("first")).what, kind::waiting);
  ASSERT_EQ(s.host_receive("k", take("second")).what, kind::waiting);
  for (const char *m : {"a", "b", "c"}) {
    ASSERT_TRUE(s.post_route(entry(route_kind::requeue, "k", str(m))));
    s.drain_ingress();
  }
  EXPECT_EQ(got, (std::vector<std::string>{"first:a", "second:b"}));
  EXPECT_EQ(drain_fifo(s, "k"), (std::vector<std::string>{"c"}));
  EXPECT_FALSE(s.get_channel_stats("k").state) << "an undeclared key kept state for hosts gone";
}

// The same from end to end: a message on its way to a receiver in another group, killed meanwhile,
// comes back to a home where a host has begun to wait.
TEST(RouterR, IO9b_AMessageAKilledReceiverSendsBackReachesAHostThatWaits) {
  cvc::app app;
  r_world h(app, "h", {"h"}), r(app, "r");
  const int p = r.submit(kReceive);
  r.pump();
  h.pump(); // r's record
  ASSERT_TRUE(h.sched->post_message("h.k", str("kept")));
  h.pump(); // sent to r, which has not read it yet
  std::vector<std::string> got;
  const auto take = [&got](const value_t *m, const se::channel_end *) {
    got.push_back(m ? std::get<std::string>(m->v) : "end");
  };
  ASSERT_EQ(h.sched->host_receive("h.k", take).what, se::host_receive_result::kind::waiting);
  ASSERT_TRUE(r.sched->kill(p));
  r.pump(); // stale: back to its home
  h.pump();
  EXPECT_EQ(got, (std::vector<std::string>{"kept"}));
  EXPECT_EQ(h.sched->pending_message_count("h.k"), 0u);
}

// A deliver that a receiving group's done handle refuses is stale at once at the home (S2b.0a):
// applied there as a requeue (the front of the FIFO, here), not lost. (A closed handle not done yet
// takes it into its late queue, and the teardown sends it back as a stale one: S2b.R3.)
TEST(RouterR, ADeliverAClosedReceiverRefusesIsStaleAtOnce) {
  cvc::app app;
  r_world h(app, "h", {"h"}), r(app, "r");
  r.submit(kReceive);
  r.pump();
  h.pump();                 // r's record
  (void)r.group->route().close_for_good(); // as a finished teardown leaves it
  ASSERT_TRUE(h.sched->post_message("h.k", envelope("kept")));
  h.pump();
  EXPECT_EQ(drain_fifo(*h.sched, "h.k"), (std::vector<std::string>{"kept"}));
  EXPECT_EQ(h.counters().requeued, 1u);
}

// IO-9b: a strict channels: block lets the host's own names through in every group of the document,
// as it does in the group that keeps them: no document can declare them.
TEST(RouterR, IO9b_AStrictPolicyLetsTheHostsNamesThroughInEveryGroup) {
  cvc::app app;
  r_world h(app, "h", {"h"}), r(app, "r");
  se::channel_policy strict;
  strict.enforce = true;
  r.ictx.channels = &strict;
  const auto received = [&](const char *channel) {
    const int p = r.submit(std::string("(try (json-encode (list (msg-recv \"") + channel +
                           "\"))) (catch (e) (get-attr e \"message\")))");
    r.pump();
    h.pump();
    r.pump();
    const std::string got = se::is_finished(r.status(p)) ? r.result(p) : "(waits)";
    return got.rfind("channel policy: undeclared channel", 0) == 0 ? "undeclared" : got;
  };
  EXPECT_EQ(received("h.proc.1.stdout"), "undeclared");
  ASSERT_TRUE(h.sched->reserve_channels("h.proc."));
  EXPECT_EQ(received("h.proc.1.stdout"), "[null]") << "no program of that number: it has ended";
  EXPECT_EQ(received("h.proc.notes"), "undeclared") << "not one of the host's";
  EXPECT_EQ(received("h.jobs"), "undeclared");
  h.sched->release_channels("h.");
  EXPECT_EQ(received("h.proc.1.stdout"), "undeclared") << "the reservation has gone";
  r.ictx.channels = nullptr;
}

// An uncapped send (a rehomed message, S2b.0a) that finds no waiter joins the FIFO past
// max_pending_messages; a capped one is dropped there, and counted.
TEST(RouterR, AnUncappedSendGoesPastTheFifosCap) {
  se::async_scheduler s;
  s.max_pending_messages = 1;
  ASSERT_TRUE(s.post_route(entry(route_kind::send, "k", str("a"))));
  ASSERT_TRUE(s.post_route(entry(route_kind::send, "k", str("dropped"))));
  se::detail::route_entry moved = entry(route_kind::send, "k", str("b"));
  moved.uncapped = true;
  ASSERT_TRUE(s.post_route(std::move(moved)));
  s.drain_ingress();
  EXPECT_EQ(s.ingress_counters().pending_dropped, 1u);
  EXPECT_EQ(drain_fifo(s, "k"), (std::vector<std::string>{"a", "b"}));
}

// IO-1b (channel_flow.h): a send entry is copied at its home, as a local msg-send is; a rehomed one
// (uncapped: its old home took it, and copied it) or a copy (`copy`: a tee's, one hop, or a
// restored message) is not copied again.
TEST(RouterR, IO1b_ASendIsCopiedAtItsHomeButARehomedOneOrACopyIsNot) {
  se::async_scheduler s;
  se::channel_flow_policy tee;
  tee.copies = {"c"};
  ASSERT_TRUE(s.declare_channel("k", tee));
  ASSERT_TRUE(s.post_route(entry(route_kind::send, "k", envelope("a"))));
  s.drain_ingress();
  EXPECT_EQ(s.pending_message_count("c"), 1u) << "a routed send was not copied at its home";
  se::detail::route_entry rehomed = entry(route_kind::send, "k", envelope("b"));
  rehomed.uncapped = true;
  ASSERT_TRUE(s.post_route(std::move(rehomed)));
  se::detail::route_entry copy = entry(route_kind::send, "k", envelope("c"));
  copy.copy = true;
  ASSERT_TRUE(s.post_route(std::move(copy)));
  ASSERT_TRUE(s.post_message("k", envelope("d"))); // a host's post: copied
  s.drain_ingress();
  EXPECT_EQ(drain_fifo(s, "k"), (std::vector<std::string>{"a", "b", "c", "d"}));
  EXPECT_EQ(drain_fifo(s, "c"), (std::vector<std::string>{"a", "d"}));
}

// Islands (S2b.0a): with the router on (a group with a prefix exists), a group that registered no
// prefix keeps the keys no other group's prefix covers, as today: its own send and receive, and a
// host's post to it, stay in it, and another island does not see them. A group with a prefix sends
// such a key to group 0.
TEST(RouterR, AnIslandKeepsItsOwnKeys) {
  cvc::app app;
  r_world p(app, "p", {"p"}), a(app, "a"), b(app, "b");
  ASSERT_TRUE(app.exec_router().active());
  const int pa =
      a.submit(R"((begin (msg-send "a.k" "mine") (get-attr (msg-recv "a.k") "payload")))");
  const int pb = b.submit(R"((msg-pending "a.k"))");
  const int pp = p.submit(R"((begin (msg-send "z.k" "to group 0") "sent"))");
  a.pump();
  b.pump();
  p.pump();
  EXPECT_EQ(a.result(pa), "mine");
  const std::optional<value_t> nb = b.sched->get_result(pb);
  ASSERT_TRUE(nb);
  EXPECT_EQ(se::to_string(*nb), "0");
  ASSERT_TRUE(a.sched->post_message("a.j", str("host")));
  a.sched->drain_ingress();
  EXPECT_EQ(a.sched->pending_message_count("a.j"), 1u);
  se::async_scheduler &g0 = app.exec_scheduler();
  g0.drain_ingress();
  EXPECT_EQ(g0.pending_message_count("z.k"), 1u);
  EXPECT_EQ(g0.total_pending_messages(), 1u) << "an island's key reached group 0";
}

// An island homes nothing for another group (S2b.0a): its teardown forwards none of its own
// keys' messages, pending or queued; they die with it, counted (destroy_dropped).
TEST(RouterR, AnIslandsTeardownForwardsNothing) {
  cvc::app app;
  r_world p(app, "p", {"p"}); // the router on
  auto a = std::make_unique<r_world>(app, "a");
  ASSERT_TRUE(a->sched->post_message("a.k", str("pending")));
  a->pump();
  ASSERT_TRUE(a->sched->post_message("a.k", str("queued")));
  se::async_scheduler::ingress_stats at_end;
  se::control_cmd kill;
  kill.what = se::control_cmd::kind::kill;
  se::async_scheduler *const raw = a->sched;
  kill.done = [&](bool) { at_end = raw->ingress_counters(); }; // refused by its destructor
  ASSERT_TRUE(a->sched->post_control(1, std::move(kill)));
  a.reset();
  EXPECT_EQ(at_end.destroy_dropped, 2u);
  if (se::async_scheduler *g0 = app.exec_scheduler_probe()) {
    g0->drain_ingress();
    EXPECT_EQ(g0->total_pending_messages(), 0u) << "an island's message was forwarded";
  }
}

// C's calls (S2b.2, S2b.3) at R's sites: a pid is in the directory from its creation to its reap,
// and each run loop publishes; a floor set between run loops moves the table's generation, so the
// next publish shows it (no update() runs on that path).
TEST(RouterR, TheDirectoryAndThePublishFollowTheProcess) {
  cvc::app app;
  r_world a(app, "a");
  const int pid = a.submit(R"((get-attr (msg-recv "never") "payload"))");
  ASSERT_TRUE(app.exec_router().directory().find(pid).has_value());
  a.pump(); // parks: no status change from here on
  ASSERT_TRUE(a.sched->published_info(pid).has_value());
  EXPECT_EQ(a.sched->published_info(pid)->floor, 0);
  ASSERT_TRUE(a.sched->set_priority_floor(pid, 7));
  a.pump();
  EXPECT_EQ(a.sched->published_info(pid)->floor, 7);
  ASSERT_TRUE(a.sched->kill(pid));
  ASSERT_TRUE(a.sched->reap(pid));
  EXPECT_FALSE(app.exec_router().directory().find(pid).has_value());
}

// Ariadne's move (A's retire_from_router): the old group leaves the router under its token, after
// its processes were killed and reaped and the new group registered the same prefix; its teardown
// leaves again and finds nothing. When the token was held elsewhere the move only unregistered
// it: its teardown still forwards what it held for the prefix, to the group that has it now.
TEST(RouterR, LeavingTheRouterTwiceAndAfterAMove) {
  cvc::app app;
  auto old_group = std::make_unique<r_world>(app, "old", std::vector<std::string>{"d"});
  ASSERT_TRUE(old_group->sched->post_message("d.k", envelope("held")));
  const int pid = old_group->submit(R"((get-attr (msg-recv "never") "payload"))");
  old_group->pump();
  r_world moved(app, "new", {"d"}); // the same prefix, registered after
  ASSERT_TRUE(old_group->sched->kill(pid));
  ASSERT_TRUE(old_group->sched->reap(pid));
  old_group->sched->leave_router(); // no lock port closed first
  moved.sched->drain_ingress();
  EXPECT_EQ(drain_fifo(*moved.sched, "d.k"), (std::vector<std::string>{"held"}));
  const se::async_scheduler::ingress_stats before = old_group->counters();
  old_group->sched->leave_router(); // again: nothing to send
  old_group.reset();                // and its teardown's
  EXPECT_FALSE(moved.sched->has_pending_ingress());
  EXPECT_EQ(before.destroy_dropped, 0u);

  // Only unregistered by the move: the teardown forwards to the prefix's home now.
  auto held = std::make_unique<r_world>(app, "held", std::vector<std::string>{"e"});
  ASSERT_TRUE(held->sched->post_message("e.k", envelope("kept")));
  held->pump();
  r_world next(app, "next", {"e"});
  app.exec_router().unregister(held->group->route());
  held.reset();
  next.sched->drain_ingress();
  EXPECT_EQ(drain_fifo(*next.sched, "e.k"), (std::vector<std::string>{"kept"}));
}

// The cache of homes is checked against the router's epoch: a key homed at group 0 is sent to a
// group registered for it since.
TEST(RouterR, TheCacheOfHomesFollowsTheEpoch) {
  cvc::app app;
  r_world s(app, "s", {"s"}); // turns the router on
  const int a = s.submit(R"((begin (msg-send "x.k" "one") "sent"))");
  s.pump();
  ASSERT_EQ(s.result(a), "sent");
  se::async_scheduler &g0 = app.exec_scheduler();
  g0.drain_ingress();
  EXPECT_EQ(g0.pending_message_count("x.k"), 1u);
  r_world x(app, "x", {"x"});
  const int b = s.submit(R"((begin (msg-send "x.k" "two") "sent"))");
  s.pump();
  ASSERT_EQ(s.result(b), "sent");
  x.sched->drain_ingress();
  g0.drain_ingress();
  EXPECT_EQ(x.sched->pending_message_count("x.k"), 1u);
  // The first stays where it was (a registration moves nothing), and group 0 now reads the key as
  // homed at x: its own count of it is 0.
  EXPECT_EQ(g0.total_pending_messages(), 1u);
  EXPECT_EQ(g0.pending_message_count("x.k"), 0u);
}

// A post through a closed handle (its group torn down) is resolved again: a stale deliver's
// requeue to a home gone meanwhile reaches the key's new home. A host's post on a key homed
// elsewhere is forwarded there (async_scheduler::post_message, exec_router::post_message).
TEST(RouterR, AClosedHomeIsResolvedAgain) {
  cvc::app app;
  r_world r(app, "r");
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  se::detail::route_entry d = entry(route_kind::deliver, "h.k", envelope("back"));
  d.from = h->group->route();
  d.pid = 99999; // waits for nothing: stale
  d.seq = 1;
  ASSERT_TRUE(r.sched->post_route(std::move(d)));
  h.reset(); // unregistered and closed
  r.pump();
  se::async_scheduler &g0 = app.exec_scheduler();
  g0.drain_ingress();
  EXPECT_EQ(drain_fifo(g0, "h.k"), (std::vector<std::string>{"back"}));

  r_world y(app, "y", {"y"});
  ASSERT_TRUE(g0.post_message("y.k", str("from group 0")));
  ASSERT_TRUE(app.exec_router().post_message("y.k", str("from the pool")));
  y.sched->drain_ingress();
  EXPECT_EQ(drain_fifo(*y.sched, "y.k"),
            (std::vector<std::string>{"from group 0", "from the pool"}));
}

// RT-1: with groups that register no prefix, messaging never consults the router.
TEST(RouterR, NoPrefixNoConsultation) {
  cvc::app app;
  r_world a(app, "a"), b(app, "b");
  r_world g0(app);
  const int pa = a.submit(R"((get-attr (msg-recv "h.k") "payload"))");
  const int pb = b.submit(R"((begin (msg-send "h.k" "x") (msg-pending "h.k")))");
  const int p0 = g0.submit(R"((begin (msg-send "z" "y") (get-attr (msg-recv "z") "payload")))");
  a.pump();
  b.pump();
  g0.pump();
  EXPECT_EQ(a.status(pa), se::process_status::waiting); // b's send stays in b's group
  EXPECT_TRUE(se::is_finished(b.status(pb)));
  EXPECT_EQ(g0.result(p0), "y");
  EXPECT_FALSE(app.exec_router().active());
  EXPECT_EQ(app.exec_router().consulted(), 0u);
  a.sched->kill(pa);
}

// The protocol on threads: groups attached to a continuous pool (threads 0, 1, 2, 4), a sender in S
// and a receiver in R on a key homed at H, both remote. Every message arrives once, in the order
// sent (FIFO per sender group). CVC_ROUTER_R_THREADS=<n> runs one thread count.
TEST(RouterR, ARemoteReceiverGetsEveryMessageInOrderOnAPool) {
  std::vector<unsigned> counts{0, 1, 2, 4};
  if (const char *v = std::getenv("CVC_ROUTER_R_THREADS"); v && *v)
    counts = {static_cast<unsigned>(std::strtoul(v, nullptr, 10))};
  constexpr int kMessages = 300;
  for (const unsigned threads : counts) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    cvc::app app;
    cvc::state::instance(app)("state_exec.defaults.limits.async_steps_per_cpu_ms")
        .value(std::string("0"));
    cvc::pool_options opts;
    opts.threads = threads;
    opts.pump_steps = 97;
    opts.pump_seconds = std::numeric_limits<double>::infinity();
    cvc::exec_pool &pool = app.exec_pool(opts);
    r_world h(app, "h", {"h"}), r(app, "r"), s(app, "s");
    const std::string n = std::to_string(kMessages);
    const int pr = r.submit("(begin (set n 0) (set ok 0) (while (< n " + n +
                            ") (begin (if (= (get-attr (msg-recv \"h.k\") \"payload\") (str n)) "
                            "(set ok (+ ok 1)) nil) (set n (+ n 1)))) (str ok))");
    const int ps =
        s.submit("(begin (for i (range " + n + ") (msg-send \"h.k\" (str i))) \"sent\")");
    for (r_world *w : {&h, &r, &s})
      pool.attach(*w->group);
    bool done = false;
    const auto t0 = std::chrono::steady_clock::now();
    while (!done &&
           std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60)) { // hang guard
      if (!pool.pump_host(std::numeric_limits<double>::infinity()))
        pool.wait_for_work(0.01);
      pool.with_group(*r.group, [&] { done = se::is_finished(r.status(pr)); });
    }
    for (r_world *w : {&h, &r, &s})
      pool.detach(*w->group);
    ASSERT_TRUE(done) << "the receiver never ended";
    EXPECT_EQ(r.result(pr), n);
    EXPECT_EQ(s.result(ps), "sent");
    EXPECT_EQ(h.sched->pending_message_count("h.k"), 0u);
    const se::async_scheduler::ingress_stats c = h.counters();
    EXPECT_EQ(c.requeued + c.stale_dropped + c.ingress_refused + c.throw_dropped, 0u);
  }
}

// --- R's fixes after the R2 reviews (S2b.R2; R2a's and R2b's probes, adopted) ---

// Waits for `flag` up to `seconds`: a hang guard only (rule 7), never a speed assertion.
bool r_wait_for(const std::atomic<bool> &flag, double seconds) {
  const auto until = std::chrono::steady_clock::now() +
                     std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                         std::chrono::duration<double>(seconds));
  while (!flag.load()) {
    if (std::chrono::steady_clock::now() > until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

// C-M3 (R2a's probe PostMessageThroughAHandleRacingItsClose): group_ref::post_message held its
// handle's lock across async_scheduler::post_message, which read route_self_.closed() under the
// same lock again; with the group's close() waiting for the first hold, the second shared acquire
// queued behind the writer: the poster and the close waited for each other. Now the closed flag is
// read lock-free and the post goes into the group unrouted.
TEST(RouterR, APostThroughAHandleNeverDeadlocksWithItsClose) {
  for (int round = 0; round < 20; ++round) {
    auto *app = new cvc::app;
    auto *h = new r_world(*app, "h", {"h"}); // router on, h homes "h.*"
    h->sched->set_ingress_cap(0);
    const se::group_ref ref = h->group->route();
    struct flags {
      std::atomic<bool> posting{false}, poster_done{false}, closed{false};
    };
    auto f = std::make_shared<flags>();
    std::thread poster([f, ref] {
      while (ref.post_message("h.k", str("x")))
        f->posting = true;
      f->poster_done = true;
    });
    while (!f->posting.load())
      std::this_thread::yield();
    std::thread closer([f, ref] {
      ref.close();
      f->closed = true;
    });
    if (!r_wait_for(f->closed, 30.0) || !r_wait_for(f->poster_done, 30.0)) {
      ADD_FAILURE() << "round " << round << ": the poster and close() deadlocked";
      poster.detach(); // left blocked; the app and the group are leaked with them
      closer.detach();
      return;
    }
    poster.join();
    closer.join();
    delete h;
    delete app;
  }
}

// group_ref::post_message posts into its group, unrouted, a '#' key never capped (S2b.R2).
TEST(RouterR, APostThroughAHandleGoesIntoItsGroup) {
  cvc::app app;
  r_world zero(app), h(app, "h", {"h"});
  h.sched->set_ingress_cap(1);
  const se::group_ref ref = h.group->route();
  EXPECT_TRUE(ref.post_message("z.k", str("unrouted"))); // homed at group 0, posted into h
  EXPECT_FALSE(ref.post_message("z.k", str("capped")));
  EXPECT_TRUE(ref.post_message("h#reply", str("never capped")));
  h.sched->drain_ingress();
  EXPECT_EQ(h.sched->total_pending_messages(), 2u);
  EXPECT_EQ(zero.sched->total_pending_messages(), 0u);
}

// C-M4 (R2a's probe AnUnregisterAloneLosesTheMessagesItHomes): Ariadne's retire with the old
// group's token held elsewhere only unregisters it; the document went back to group 0, so no
// prefix covers its key. Its teardown dropped the message it had accepted as the key's home; a
// group that registered a prefix now forwards it, as the full path does.
TEST(RouterR, AnUnregisterAloneStillForwardsAtTheTeardown) {
  for (const bool token_held : {false, true}) {
    cvc::app app;
    r_world zero(app);
    auto d = std::make_unique<r_world>(app, "d", std::vector<std::string>{"d"});
    ASSERT_TRUE(app.exec_router().post_message("d.k", str("m")));
    d->pump(); // at its home: d's pending FIFO
    if (token_held) {
      std::atomic<bool> held{false}, release{false};
      se::async_scheduler &s = *d->sched;
      std::thread holder([&] {
        se::async_scheduler::pump_owner_scope token(s);
        held = true;
        while (!release.load())
          std::this_thread::yield();
      });
      while (!held.load())
        std::this_thread::yield();
      app.exec_router().unregister(d->group->route()); // retire_from_router's fallback
      release = true;
      holder.join();
    } else {
      se::async_scheduler::pump_owner_scope token(*d->sched);
      d->sched->leave_router(); // retire_from_router's full path
    }
    d.reset(); // the old group's teardown leaves again
    zero.pump();
    EXPECT_EQ(drain_fifo(*zero.sched, "d.k"), (std::vector<std::string>{"m"}))
        << (token_held ? "the fallback" : "the full path");
  }
}

// S-m1, C-m4 (R2b's probe Sm1_ATornDownHomeForwardsAMessageALaterPrefixCovers; R2a's
// ATeardownForwardsAMessageParkedBeforeALongerPrefix is the same case): a message its home
// accepted, on a key a longer prefix registered since covers, died at the home's teardown; it goes
// to that prefix's group now.
TEST(RouterR, ATornDownHomeForwardsAMessageALaterPrefixCovers) {
  cvc::app app;
  auto d = std::make_unique<r_world>(app, "d", std::vector<std::string>{"d"});
  ASSERT_TRUE(d->sched->post_message("d.x.k", envelope("accepted")));
  d->pump();                    // no waiter: queued at its home
  r_world x(app, "x", {"d.x"}); // the key's home from now on
  d.reset();
  x.sched->drain_ingress();
  EXPECT_EQ(drain_fifo(*x.sched, "d.x.k"), (std::vector<std::string>{"accepted"}))
      << "dropped at its home's teardown";
}

// C-M5 (after R2a's probe AnAnswerThatOutwaitsTheForwardIsNotADuplicate): a tracked broadcast's
// answers, refused by their closed home, waited at most 2^20 yields, then went to the new home
// ahead of the forwarded tracker: the stale copy was queued again although another copy was taken.
// R2 made them wait, with no cap, until the home unregistered after its forward; R3 (K-1) takes
// them into the closed home's late queue at once, and the home forwards them after the adopt.
TEST(RouterR, AnAnswerToAClosedHomeGoesAfterItsForward) {
  cvc::app app;
  r_world zero(app);
  r_world h(app, "h", {"h"}), r1(app, "r1"), r2(app, "r2");
  const int p1 = r1.submit(kReceive), p2 = r2.submit(kReceive);
  r1.pump();
  r2.pump(); // both park on "h.k" and subscribe at h
  h.pump();  // two remote waiters recorded
  ASSERT_TRUE(app.exec_router().post_message("h.k", envelope("m")));
  h.pump();                 // no local waiter, two remote: tracked, a copy to each
  h.group->route().close(); // h's teardown, step (1)
  std::atomic<bool> answered{false};
  std::thread receivers([&] {
    r1.pump(); // r1's process takes its copy: `taken`, into h's late queue
    r2.sched->kill(p2);
    r2.pump(); // its stale copy's requeue, into h's late queue too
    answered = true;
  });
  const bool went_on = r_wait_for(answered, 30.0); // a hang guard only
  EXPECT_TRUE(went_on) << "an answer waited on its closed home";
  if (went_on)
    EXPECT_FALSE(zero.sched->has_pending_ingress()) << "an answer went past its closed home";
  {
    se::async_scheduler::pump_owner_scope token(*h.sched);
    h.sched->leave_router(); // h's forward, the adopt, then the unregister
  }
  const bool done = r_wait_for(answered, 30.0);
  EXPECT_TRUE(done) << "the answers never went on after the unregister";
  if (!done) {
    receivers.detach();
    return;
  }
  receivers.join();
  zero.pump();
  EXPECT_EQ(r1.result(p1), "m");
  EXPECT_EQ(drain_fifo(*zero.sched, "h.k"), std::vector<std::string>{})
      << "a message one receiver took was queued again at the new home";
  EXPECT_EQ(zero.counters().stale_dropped, 1u);
}

// C-m1 (after R2a's probe ATeardownNeverWaitsForItsOwnUnregister): a's teardown sends a queued
// deliver from h back as a requeue; h is closed (its teardown on another thread), and home_of then
// gave a itself, closed and registered until its own step (3): it waited 2^20 yields on itself.
// No poster waits now (R3, K-1): the requeue and the kill's unsubscribe go into h's late queue,
// and h forwards them.
TEST(RouterR, ATeardownNeverWaitsOnItself) {
  cvc::app app;
  r_world zero(app);
  auto a = std::make_unique<r_world>(app, "a", std::vector<std::string>{"d"});
  r_world h(app, "h", {"d.h"});
  a->submit(R"((get-attr (msg-recv "d.h.k") "payload"))");
  a->pump(); // parks, subscribes at h
  h.pump();  // h records the remote waiter
  ASSERT_TRUE(app.exec_router().post_message("d.h.k", envelope("m")));
  h.pump(); // the deliver, into a's ingress (a is not pumped again)
  ASSERT_TRUE(a->sched->has_pending_ingress());
  se::exec_router &router = app.exec_router();
  h.group->route().close(); // h's teardown, step (1), on "another thread"
  const std::uint64_t before = router.consulted();
  a.reset(); // the deliver goes back as a requeue, its process's kill unsubscribes
  EXPECT_LT(router.consulted() - before, 1000u) << "a's teardown waited on a closed group";
  EXPECT_FALSE(zero.sched->has_pending_ingress()) << "a teardown's post went past a closed home";
  {
    se::async_scheduler::pump_owner_scope token(*h.sched);
    h.sched->leave_router(); // h forwards its late requeue to group 0
  }
  // The requeue reached group 0, not lost.
  zero.pump();
  EXPECT_EQ(zero.sched->total_pending_messages(), 1u);
}

// S-M1 (R2b's probe SM1_AKernelsReplyIsNeverRefusedByTheIngressCap): a kernel's reply on its '#'
// channel counted against the ingress cap, and with 65536 host posts waiting it was refused and
// lost (its posters ignore the result). A '#' key's post is never capped.
TEST(RouterR, AReplyOnAHashKeyIsNeverCapped) {
  cvc::app app;
  r_world g0(app);
  ASSERT_FALSE(app.exec_router().active());
  const int w = g0.submit(R"((msg-recv "task#1"))");
  g0.pump(); // waits for its kernel's reply
  for (int i = 0; i < 65536; ++i)
    ASSERT_TRUE(g0.sched->post_message("flood", se::value_t(int64_t(i))));
  EXPECT_FALSE(g0.sched->post_message("flood", se::value_t(int64_t(-1))));
  EXPECT_TRUE(g0.sched->post_message("task#1", se::value_t(std::string("done"))))
      << "the reply was refused, and its poster drops it";
  g0.pump();
  const bool ended = se::is_finished(g0.status(w));
  EXPECT_TRUE(ended) << "the waiter never got its only reply";
  if (!ended)
    g0.sched->kill(w);
  g0.sched->reap(w);
}

#ifdef NDEBUG
// S-m8: "" is group 0's prefix alone; another group's is ignored (a debug build asserts).
TEST(RouterR, OnlyGroupZeroRegistersTheEmptyPrefix) {
  cvc::app app;
  r_world zero(app), g(app, "g");
  app.exec_router().register_prefix(g.group->route(), "");
  EXPECT_FALSE(app.exec_router().active());
  EXPECT_FALSE(app.exec_router().has_prefix(g.group->route()));
  EXPECT_TRUE(app.exec_router().home_of("any.key").is_group0());
}
#endif

} // namespace

// --- Stage 2b router and control across groups (td 8.4, S2.md 4) ---
//
// K's cases (S2b.8), written against S2b.0's frozen interface (exec_router.h's header comment is
// the contract) before the implementation. A case drives its groups in an order it chooses: each
// step one pump of one group, by hand (exec_group::pump on a steps-only budget; group 0 under its
// pump owner) or through the pool (one pump_all of that group, deterministic or threaded), so the
// posts between groups land in a known order. Oracles are outcomes (results, statuses, queued
// counts and the ingress counters), each cross-group outcome compared with the same program in one
// group. Nothing asserts time: a wait for a deadline waits for the clock to pass it, and a ceiling
// only turns a hang into a failure (hard rule 7).

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace cvc::state_exec;
using rt_clock = std::chrono::steady_clock;

constexpr double kRtInf = std::numeric_limits<double>::infinity();
// No pump_all deadline: a steps-only pump, as a hand pump is (exec_pool.cpp reads max() as none).
constexpr rt_clock::time_point kRtNoDeadline = rt_clock::time_point::max();
// A pump's steps: far more than any scenario's programs take between two of its steps.
constexpr std::uint64_t kRtSteps = 5000;
// A process's own backstop; and the ceiling on any wait, far above what it takes (rule 7).
constexpr double kRtProcessCeiling = 300.0;
constexpr double kRtCeiling = 60.0;
// A timed receive's limit where a case waits for it to pass (MS-5, MS-12): short, since a case
// waits for the clock to pass it and assumes nothing else about it.
constexpr double kRtTimed = 0.02;

#ifdef NDEBUG
constexpr bool kRtDebug = false;
#else
constexpr bool kRtDebug = true;
#endif

// The sanitizer jobs set CVC_LOCKS_SANITIZER=1; their builds run 5-15x slower.
bool rt_sanitizer() {
  const char *v = std::getenv("CVC_LOCKS_SANITIZER");
  return v && *v && std::string(v) != "0";
}

// A bulk case's size: Release, Debug, under a sanitizer.
int rt_scaled(int release, int debug, int sanitizer) {
  return rt_sanitizer() ? sanitizer : kRtDebug ? debug : release;
}

double rt_since(rt_clock::time_point t) {
  return std::chrono::duration<double>(rt_clock::now() - t).count();
}

// The pool sizes a concurrent case runs at: 1 and 2 besides 4 (clamped to the machine), as the CI
// runners' 4 vCPUs give; 2 alone under a sanitizer, whose legs run near their timeout.
std::vector<unsigned> rt_thread_counts() {
  if (rt_sanitizer())
    return {2};
  return {1, 2, 4};
}

// What `pid` came to: its result (a string bare), or "<status exit-error>".
std::string rt_outcome(const async_scheduler &sched, int pid) {
  if (const auto r = sched.get_result(pid))
    return std::holds_alternative<std::string>(r->v) ? std::get<std::string>(r->v) : to_string(*r);
  const auto i = sched.get_process_info(pid);
  return std::string("<") + (i ? to_string(i->status) : "gone") + " " +
         sched.get_exit_error(pid).value_or("") + ">";
}

std::string rt_state(const async_scheduler &sched, int pid) {
  const auto i = sched.get_process_info(pid);
  return i ? to_string(i->status) : "gone";
}

bool rt_finished(const async_scheduler &sched, int pid) {
  const auto i = sched.get_process_info(pid);
  return !i || is_finished(i->status);
}

// Programs. Keys are resolved keys unless a case gives its world a chroot.
std::string rt_recv(const std::string &key) {
  return "(get-attr (msg-recv \"" + key + "\") \"payload\")";
}
std::string rt_send(const std::string &key, const std::string &payload) {
  return "(begin (msg-send \"" + key + "\" \"" + payload + "\") \"sent\")";
}
// A timed receive: (await f seconds) on a hand-built future of `key` (td 4.6: a future channel
// follows its key), its TimeoutError caught.
std::string rt_timed_recv(const std::string &key, double seconds) {
  return "(try (get-attr (await (dict \"__future__\" \"" + key + "\") " + std::to_string(seconds) +
         ") \"payload\") (catch (TimeoutError e) \"timeout\"))";
}
std::string rt_future_recv(const std::string &key) {
  return "(get-attr (await (dict \"__future__\" \"" + key + "\")) \"payload\")";
}
// An endless loop that calls the native `fn` each time round (a target for kills and pauses).
std::string rt_loop(const std::string &fn = "") {
  return "(begin (set i 0) (while #t (begin " + (fn.empty() ? std::string() : "(" + fn + ") ") +
         "(set i (+ i 1)))))";
}

// An app whose tree charges an async call no CPU time (S1.13), with its exec_pool built first when
// `po` is given, so threads above 0 make its lock manager shared (S1-Q1).
struct rt_app {
  cvc::app app;
  explicit rt_app(std::optional<cvc::pool_options> po = std::nullopt) {
    app.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
    // A shared lock manager, whoever pumps the groups (a thread of the case's, or the pool's).
    app.root()("state_exec.locks.threading").value(std::string("shared"));
    if (po)
      app.exec_pool(*po);
  }
  cvc::exec_pool &pool() { return app.exec_pool(); }
  exec_router &router() { return app.exec_router(); }
};

cvc::pool_options rt_pool(unsigned threads, bool deterministic = false) {
  cvc::pool_options po;
  po.threads = threads;
  po.deterministic = deterministic;
  return po;
}

// One chroot's program environment on a scheduler: the intrinsics bound to it, chrooted on the
// app's tree. Natives a case adds go in `env`.
struct rt_env {
  intrinsics_context ictx;
  environment_ptr env = builtins::make_default_environment();
};

// A scheduler of an app as a case uses it: group 0 (the app scheduler), or an exec_group named
// `name`, owned by `owner`, registering `prefixes` (exec_group::options::channel_prefixes), with
// environments by chroot. Group 0's processes this node made are killed and reaped when it goes,
// before their environments; a group goes before its environments, as group_world's do.
class rt_node {
public:
  explicit rt_node(cvc::app &app) : app_(app), sched_(&app.exec_scheduler()), name_("group 0") {}
  rt_node(cvc::app &app, const std::string &name, std::vector<std::string> prefixes,
          const std::string &owner = "",
          const std::function<void(exec_group::options &)> &tweak = {})
      : app_(app), name_(name) {
    exec_group::options o;
    o.name = name;
    o.owner = owner;
    o.app = &app;
    o.watch_root = &app.root();
    o.channel_prefixes = std::move(prefixes);
    if (tweak)
      tweak(o);
    group_ = std::make_unique<exec_group>(std::move(o));
    sched_ = &group_->sched();
  }
  rt_node(const rt_node &) = delete;
  rt_node &operator=(const rt_node &) = delete;
  ~rt_node() {
    for (auto &[chroot, e] : envs_)
      e->env.reset();
    if (group_) {
      group_.reset();
      return;
    }
    try {
      async_scheduler::pump_owner_scope token(*sched_);
      for (const int pid : pids_) {
        sched_->kill(pid);
        sched_->reap(pid);
      }
    } catch (...) {
    }
  }

  async_scheduler &sched() { return *sched_; }
  exec_group *group() { return group_.get(); }
  const std::string &name() const { return name_; }
  bool is_group0() const { return !group_; }

  environment_ptr env(const std::string &chroot = "") {
    std::unique_ptr<rt_env> &slot = envs_[chroot];
    if (!slot) {
      slot = std::make_unique<rt_env>();
      slot->ictx.sched = sched_;
      slot->ictx.proc = make_process();
      slot->ictx.proc->pid = 0;
      apply_chroot(slot->ictx, app_.root(), chroot);
      slot->ictx.host = group_ ? &group_->host() : &app_.exec_async_host();
      register_intrinsics(slot->env, &slot->ictx);
    }
    return slot->env;
  }

  // Submit, with `owner` when given (else the group's; group 0: unowned). On an attached group from
  // a host thread exec_group::execute takes the group's token itself.
  int submit(const std::string &script, const std::string &chroot = "",
             const std::string &owner = "") {
    execute_options o;
    o.env = environment::extend(env(chroot));
    o.max_time = kRtProcessCeiling;
    o.owner = owner;
    const int pid = group_ ? group_->execute(script, o) : sched_->execute(script, o);
    pids_.push_back(pid);
    return pid;
  }

  // One hand pump: the steps it took.
  std::uint64_t pump(std::uint64_t steps = kRtSteps) {
    if (group_)
      return group_->pump({steps, kRtInf}).steps;
    async_scheduler::pump_owner_scope token(*sched_);
    sched_->drain_ingress();
    sched_->wake_awaiting();
    return sched_->sync_run_steps(steps, std::nullopt);
  }
  // Whether a pump has work (between pumps, on the host thread).
  bool busy() {
    if (group_)
      return group_->wants_pump();
    const scheduler_stats s = sched_->get_stats();
    return sched_->has_pending_ingress() || s.ready + s.running > 0;
  }

  std::string outcome(int pid) { return rt_outcome(*sched_, pid); }
  std::string state(int pid) { return rt_state(*sched_, pid); }
  bool finished(int pid) { return rt_finished(*sched_, pid); }
  std::uint64_t steps_of(int pid) {
    const auto i = sched_->get_process_info(pid);
    return i ? i->step_count : 0;
  }
  bool posted() const { return sched_->has_pending_ingress(); }

private:
  cvc::app &app_;
  async_scheduler *sched_ = nullptr;
  std::string name_;
  std::map<std::string, std::unique_ptr<rt_env>> envs_; // before group_: it goes first
  std::unique_ptr<exec_group> group_;
  std::vector<int> pids_;
};

// Pump `nodes` by hand, round after round, until none has work (true), or the rounds run out.
bool rt_settle(const std::vector<rt_node *> &nodes, int rounds = 20000) {
  for (int round = 0; round < rounds; ++round) {
    for (rt_node *n : nodes)
      n->pump();
    if (std::none_of(nodes.begin(), nodes.end(), [](rt_node *n) { return n->busy(); }))
      return true;
  }
  return false;
}

void rt_wait_past(rt_clock::time_point t) {
  while (rt_clock::now() <= t)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

// Wait for `cond` (a counter, a flag), checking `give_up` too; false when the ceiling passed.
bool rt_wait_for(const std::function<bool()> &cond, double ceiling = kRtCeiling,
                 const std::function<bool()> &give_up = {}) {
  const auto t0 = rt_clock::now();
  while (!cond()) {
    if ((give_up && give_up()) || rt_since(t0) > ceiling)
      return false;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  return true;
}

// --- MS-12's matrix, which MS-5, MS-6 and DT-3 share ---

enum class rt_driver { hand, deterministic, threaded };

const char *rt_driver_name(rt_driver d) {
  return d == rt_driver::hand            ? "hand-pumped"
         : d == rt_driver::deterministic ? "deterministic"
                                         : "threaded";
}

// Where a cell's roles are: H, the key's home (always the first group, prefix "docs.h"); S, the
// sender; R, the receivers; Q, a second receiving group (the broadcast cells). The others' groups
// register "docs.x<i>", so the router is on in every layout, the single group's too.
struct rt_layout {
  const char *name;
  int s, r, q;
};
constexpr rt_layout kRtLayouts[] = {{"same group", 0, 0, 0},
                                    {"home remote", 1, 1, 1},
                                    {"receiver remote", 0, 1, 2},
                                    {"both remote", 1, 2, 3}};

// One cell's world: a fresh app, its group 0 and its groups, driven as `driver` says. pump(n) is
// one pump of n's group alone: by hand, or a pump_all of it (deterministic: on this thread;
// threaded: on any thread of the pool, each pump moved to another thread than the last). settle()
// pumps every group, group 0 by hand, until none has work. teardown_home() destroys H, whose keys
// then come home to group 0 (S2b.0a). Protocol expectations a cell checks on the way (a subscribe,
// send or deliver posted where the frozen protocol posts it, a counter) are collected in `misses`.
// With `router_off` (the single group only) no group registers a prefix, so the router stays off
// and is never consulted (check_router_off): today's messaging, the oracle MS-12 compares with.
class rt_cell {
public:
  rt_cell(rt_driver driver, const rt_layout &layout, unsigned threads, bool router_off = false)
      : driver_(driver) {
    std::optional<cvc::pool_options> po;
    if (driver == rt_driver::deterministic) {
      po = rt_pool(0, true);
    } else if (driver == rt_driver::threaded) {
      po = rt_pool(threads);
      po->inline_below = 0;
      po->force_move = true;
    }
    app_ = std::make_unique<rt_app>(po);
    g0_ = std::make_unique<rt_node>(app_->app);
    const int n = std::max({layout.s, layout.r, layout.q}) + 1;
    for (int i = 0; i < n; ++i) {
      const std::string name = i == 0 ? "h" : "x" + std::to_string(i);
      std::vector<std::string> prefixes;
      if (!router_off)
        prefixes.push_back("docs." + name);
      nodes_.push_back(std::make_unique<rt_node>(app_->app, name, std::move(prefixes), name));
    }
    h_ = nodes_[0].get();
    s_ = nodes_[layout.s].get();
    r_ = nodes_[layout.r].get();
    q_ = nodes_[layout.q].get();
  }
  rt_cell(const rt_cell &) = delete;
  rt_cell &operator=(const rt_cell &) = delete;
  ~rt_cell() {
    while (!nodes_.empty())
      nodes_.pop_back();
    g0_.reset();
  }

  rt_node &H() { return *h_; }
  rt_node &S() { return *s_; }
  rt_node &R() { return *r_; }
  rt_node &Q() { return *q_; }
  bool remote(const rt_node &n) const { return &n != h_; }

  void pump(rt_node &n) {
    if (driver_ == rt_driver::hand || n.is_group0()) {
      n.pump();
      return;
    }
    exec_group *g = n.group();
    const auto failed = app_->pool().pump_all(std::span<exec_group *const>(&g, 1),
                                              {kRtSteps, kRtInf}, kRtNoDeadline);
    if (!failed.empty())
      misses.push_back("group " + n.name() + "'s pump failed");
  }
  void settle() {
    for (int round = 0; round < 20000; ++round) {
      if (driver_ == rt_driver::hand) {
        for (auto &n : nodes_)
          n->pump();
      } else {
        std::vector<exec_group *> gs;
        for (auto &n : nodes_)
          gs.push_back(n->group());
        if (!app_->pool().pump_all(gs, {kRtSteps, kRtInf}, kRtNoDeadline).empty())
          misses.push_back("a pump failed");
      }
      g0_->pump();
      if (!g0_->busy() &&
          std::none_of(nodes_.begin(), nodes_.end(), [](auto &n) { return n->busy(); }))
        return;
    }
    misses.push_back("the groups did not settle");
  }
  // Destroy H (its teardown forwards what it holds to group 0, S2b.0a). The cell must not touch
  // H, or S, R or Q where one is H, afterwards.
  void teardown_home() {
    nodes_.erase(std::find_if(nodes_.begin(), nodes_.end(),
                              [this](const auto &n) { return n.get() == h_; }));
    home_gone_ = true;
  }
  // The frozen protocol posts here now (td 4.6; exec_router.h): `what` names the entry.
  void expect_posted(rt_node &to, const std::string &what) {
    if (!to.posted())
      misses.push_back(what + " was not posted to group " + to.name());
  }
  void kill(rt_node &n, int pid) {
    if (!n.sched().kill(pid))
      misses.push_back("the host's kill of " + std::to_string(pid) + " found nothing");
  }
  // Where messages on `key` are queued: its home's FIFO (H, or group 0 once H is gone), and every
  // other scheduler's (none, in every layout: only a home queues).
  std::string queues(const std::string &key) {
    rt_node *home = home_gone_ ? g0_.get() : h_;
    std::size_t elsewhere = home == g0_.get() ? 0 : g0_->sched().total_pending_messages();
    for (auto &n : nodes_)
      if (n.get() != home)
        elsewhere += n->sched().total_pending_messages();
    return "queued at the home " + std::to_string(home->sched().pending_message_count(key)) +
           ", elsewhere " + std::to_string(elsewhere);
  }
  std::uint64_t sum(std::uint64_t async_scheduler::ingress_stats::*field) {
    std::uint64_t n = g0_->sched().ingress_counters().*field;
    for (auto &node : nodes_)
      n += node->sched().ingress_counters().*field;
    return n;
  }
  void expect_count(const std::string &what, std::uint64_t got, std::uint64_t want) {
    if (got != want)
      misses.push_back(what + " " + std::to_string(got) + ", not " + std::to_string(want));
  }
  // "<role>: <outcome>".
  std::string line(const std::string &role, rt_node &n, int pid) {
    return role + ": " + n.outcome(pid);
  }
  // A router-off cell's router was never on nor consulted (RT-1's rule).
  void check_router_off() {
    if (app_->router().active())
      misses.push_back("the router is on with no prefix registered");
    if (app_->router().consulted() != 0)
      misses.push_back("the router was consulted " + std::to_string(app_->router().consulted()) +
                       " times with no prefix registered");
  }

  std::vector<std::string> misses;

private:
  rt_driver driver_;
  std::unique_ptr<rt_app> app_; // before g0_ and nodes_: the groups go first, then group 0's node
  std::unique_ptr<rt_node> g0_;
  std::vector<std::unique_ptr<rt_node>> nodes_;
  rt_node *h_ = nullptr, *s_ = nullptr, *r_ = nullptr, *q_ = nullptr;
  bool home_gone_ = false;
};

constexpr char kMsKey[] = "docs.h.k";

// A waiter present: R parks first (a subscribe to H), then S sends.
std::vector<std::string> ms12_waiter_present(rt_cell &c) {
  const int r = c.R().submit(rt_recv(kMsKey));
  c.pump(c.R());
  if (c.remote(c.R()))
    c.expect_posted(c.H(), "R's subscribe");
  c.pump(c.H());
  const int s = c.S().submit(rt_send(kMsKey, "present"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.expect_posted(c.H(), "S's send");
  c.settle();
  return {c.line("receiver", c.R(), r), c.line("sender", c.S(), s), c.queues(kMsKey)};
}

// No waiter: S sends, the home queues it, then R receives it from the home's FIFO.
std::vector<std::string> ms12_waiter_absent(rt_cell &c) {
  const int s = c.S().submit(rt_send(kMsKey, "absent"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.expect_posted(c.H(), "S's send");
  c.settle();
  const std::string before = c.queues(kMsKey);
  const int r = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("sender", c.S(), s), "before the receive: " + before, c.line("receiver", c.R(), r),
          c.queues(kMsKey)};
}

// A broadcast to three waiters: each gets it.
std::vector<std::string> ms12_broadcast(rt_cell &c) {
  std::vector<int> rs;
  for (int k = 0; k < 3; ++k)
    rs.push_back(c.R().submit(rt_recv(kMsKey)));
  c.pump(c.R());
  c.pump(c.H());
  const int s = c.S().submit(rt_send(kMsKey, "broadcast"));
  c.pump(c.S());
  c.settle();
  std::vector<std::string> out;
  for (const int r : rs)
    out.push_back(c.line("receiver", c.R(), r));
  out.push_back(c.line("sender", c.S(), s));
  out.push_back(c.queues(kMsKey));
  return out;
}

// A timed receive expiring with a message in flight (MS-5's cell): R parks with a limit, H records
// it, S's send reaches H's ingress before the limit wherever S is not H, the limit passes, R's
// next pump times it out (an unsubscribe to H, behind the send), and H then applies both: the
// message, delivered to R stale and requeued (or never delivered, the record past its deadline),
// is queued at H, and the next receiver gets it. Where S is H the send comes after the timeout,
// since H would deliver it to R before R's timer fires. One group: the send after the timeout.
std::vector<std::string> ms12_timed_in_flight(rt_cell &c) {
  const int r = c.R().submit(rt_timed_recv(kMsKey, kRtTimed));
  c.pump(c.R());
  const auto parked = rt_clock::now();
  if (c.remote(c.R()))
    c.expect_posted(c.H(), "R's subscribe");
  c.pump(c.H());
  int s = -1;
  if (c.remote(c.S())) {
    s = c.S().submit(rt_send(kMsKey, "in-flight"));
    c.pump(c.S());
    c.expect_posted(c.H(), "S's send");
  }
  rt_wait_past(parked + std::chrono::duration_cast<rt_clock::duration>(
                            std::chrono::duration<double>(kRtTimed)));
  c.pump(c.R()); // the limit has passed: its timer fires here, before anything reaches R
  if (!c.remote(c.S()))
    s = c.S().submit(rt_send(kMsKey, "in-flight"));
  c.settle();
  const std::string before = c.queues(kMsKey);
  const int n = c.R().submit(rt_recv(kMsKey));
  c.settle();
  const int n2 = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("receiver", c.R(), r),   c.line("sender", c.S(), s),
          "after the timeout: " + before, c.line("next receiver", c.R(), n),
          c.line("one after", c.R(), n2), c.queues(kMsKey)};
}

// The waiter killed with the delivery in flight (MS-6's cell): R parks, H records it, S's send is
// applied at H (a deliver to R), then the host kills R's process before R pumps: the deliver is
// stale, requeued to H, and the next receiver gets it. One group: killed before the send (after
// it, the waiter would already hold the message).
std::vector<std::string> ms12_killed_in_flight(rt_cell &c) {
  const int r = c.R().submit(rt_recv(kMsKey));
  c.pump(c.R());
  c.pump(c.H());
  if (!c.remote(c.R()))
    c.kill(c.R(), r);
  const int s = c.S().submit(rt_send(kMsKey, "killed"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.pump(c.H());
  if (c.remote(c.R())) {
    c.expect_posted(c.R(), "H's deliver");
    c.kill(c.R(), r);
  }
  c.settle();
  if (c.remote(c.R()))
    c.expect_count("requeued", c.sum(&async_scheduler::ingress_stats::requeued), 1);
  const std::string before = c.queues(kMsKey);
  const int n = c.R().submit(rt_recv(kMsKey));
  c.settle();
  const int n2 = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("receiver", c.R(), r),   c.line("sender", c.S(), s),
          "after the kill: " + before,    c.line("next receiver", c.R(), n),
          c.line("one after", c.R(), n2), c.queues(kMsKey)};
}

// The pending cap (max_pending_messages, applied at the home, its drops counted): 4 sends into a
// FIFO of 2 with no waiter keep the first 2.
std::vector<std::string> ms12_pending_cap(rt_cell &c) {
  c.H().sched().max_pending_messages = 2;
  const std::string k = std::string("\"") + kMsKey + "\"";
  const int s =
      c.S().submit("(begin (msg-send " + k + " \"m0\") (msg-send " + k + " \"m1\") (msg-send " + k +
                   " \"m2\") (msg-send " + k + " \"m3\") \"sent\")");
  c.settle();
  const std::string before = c.queues(kMsKey);
  const int r = c.R().submit("(list (get-attr (msg-recv " + k +
                             ") \"payload\") (get-attr (msg-recv " + k + ") \"payload\"))");
  c.settle();
  const int r3 = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("sender", c.S(), s),
          "before the receive: " + before,
          c.line("receiver", c.R(), r),
          c.line("third", c.R(), r3),
          c.queues(kMsKey),
          "dropped at the home " +
              std::to_string(c.H().sched().ingress_counters().pending_dropped)};
}

// A chroot-resolved key: every process chrooted at "docs.h", so "k" resolves to
// "docs.h.channels.k" (resolve_channel_key), homed at H.
std::vector<std::string> ms12_chroot(rt_cell &c) {
  const std::string resolved = "docs.h.channels.k";
  const int r = c.R().submit(rt_recv("k"), "docs.h");
  c.pump(c.R());
  if (c.remote(c.R()))
    c.expect_posted(c.H(), "R's subscribe");
  c.pump(c.H());
  const int s = c.S().submit(rt_send("k", "chrooted"), "docs.h");
  c.pump(c.S());
  if (c.remote(c.S()))
    c.expect_posted(c.H(), "S's send");
  c.settle();
  return {c.line("receiver", c.R(), r), c.line("sender", c.S(), s), c.queues(resolved)};
}

// A future channel: a hand-built {"__future__": key} on the routed key. Its timed receive with no
// sender times out wherever it is; an untimed one gets the next send.
std::vector<std::string> ms12_future(rt_cell &c) {
  const int r = c.R().submit(rt_timed_recv(kMsKey, kRtTimed));
  c.pump(c.R());
  const auto parked = rt_clock::now();
  if (c.remote(c.R()))
    c.expect_posted(c.H(), "R's subscribe");
  c.pump(c.H());
  rt_wait_past(parked + std::chrono::duration_cast<rt_clock::duration>(
                            std::chrono::duration<double>(kRtTimed)));
  c.pump(c.R());
  c.settle();
  const int r2 = c.R().submit(rt_future_recv(kMsKey));
  c.pump(c.R());
  if (c.remote(c.R()))
    c.expect_posted(c.H(), "R's subscribe");
  c.pump(c.H());
  const int s = c.S().submit(rt_send(kMsKey, "future"));
  c.pump(c.S());
  c.settle();
  return {c.line("timed", c.R(), r), c.line("untimed", c.R(), r2), c.line("sender", c.S(), s),
          c.queues(kMsKey)};
}

// A broadcast whose copies all go stale: no waiter at H, one each in R and Q (two remote waiters:
// tracked at H), both killed with their copies in flight. H queues it once: the next receiver
// gets it, and the one after finds nothing. One group: both killed before the send.
std::vector<std::string> ms12_broadcast_all_stale(rt_cell &c) {
  const int r = c.R().submit(rt_recv(kMsKey));
  const int q = c.Q().submit(rt_recv(kMsKey));
  c.pump(c.R());
  c.pump(c.Q());
  c.pump(c.H());
  if (!c.remote(c.R()))
    c.kill(c.R(), r);
  if (!c.remote(c.Q()))
    c.kill(c.Q(), q);
  const int s = c.S().submit(rt_send(kMsKey, "all-stale"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.pump(c.H());
  if (c.remote(c.R()))
    c.kill(c.R(), r);
  if (c.remote(c.Q()))
    c.kill(c.Q(), q);
  c.settle();
  const std::string before = c.queues(kMsKey);
  const int n = c.R().submit(rt_recv(kMsKey));
  c.settle();
  const int n2 = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("R's waiter", c.R(), r),
          c.line("Q's waiter", c.Q(), q),
          c.line("sender", c.S(), s),
          "after the kills: " + before,
          c.line("next receiver", c.R(), n),
          c.line("one after", c.R(), n2),
          c.queues(kMsKey)};
}

// A broadcast one waiter takes while the other copy goes stale: R's waiter takes it, Q's is killed
// with its copy in flight; R applies its copy first (`r_first`) or Q does. No duplicate: the next
// receiver finds nothing. One group: Q's waiter killed before the send.
std::vector<std::string> ms12_broadcast_one_taken(rt_cell &c, bool r_first) {
  const int r = c.R().submit(rt_recv(kMsKey));
  const int q = c.Q().submit(rt_recv(kMsKey));
  c.pump(c.R());
  c.pump(c.Q());
  c.pump(c.H());
  if (!c.remote(c.Q()))
    c.kill(c.Q(), q);
  const int s = c.S().submit(rt_send(kMsKey, "one-taken"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.pump(c.H());
  if (c.remote(c.Q()))
    c.kill(c.Q(), q);
  if (r_first) {
    c.pump(c.R());
    c.pump(c.Q());
  } else {
    c.pump(c.Q());
    c.pump(c.R());
  }
  c.settle();
  const int n = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("R's waiter", c.R(), r), c.line("Q's waiter", c.Q(), q),
          c.line("sender", c.S(), s), c.line("next receiver", c.R(), n), c.queues(kMsKey)};
}
std::vector<std::string> ms12_one_taken_r_first(rt_cell &c) {
  return ms12_broadcast_one_taken(c, true);
}
std::vector<std::string> ms12_one_taken_q_first(rt_cell &c) {
  return ms12_broadcast_one_taken(c, false);
}

// A local waiter at H takes the message, so its remote copy goes with requeue_if_stale false: R's
// waiter, killed with that copy in flight, drops it (counted), and nothing is queued. One group:
// R's waiter killed before the send.
std::vector<std::string> ms12_local_taker(rt_cell &c) {
  const int h = c.H().submit(rt_recv(kMsKey));
  const int r = c.R().submit(rt_recv(kMsKey));
  c.pump(c.R());
  c.pump(c.H());
  if (!c.remote(c.R()))
    c.kill(c.R(), r);
  const int s = c.S().submit(rt_send(kMsKey, "local-taker"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.pump(c.H());
  if (c.remote(c.R())) {
    c.expect_posted(c.R(), "H's deliver");
    c.kill(c.R(), r);
  }
  c.settle();
  if (c.remote(c.R()))
    c.expect_count("stale_dropped", c.sum(&async_scheduler::ingress_stats::stale_dropped), 1);
  const int n = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("H's waiter", c.H(), h), c.line("R's waiter", c.R(), r),
          c.line("sender", c.S(), s), c.line("next receiver", c.R(), n), c.queues(kMsKey)};
}

// A tracked broadcast whose home is torn down with its copies outstanding (S2b.0a: the teardown
// forwards its tracker to the new home, group 0, as `adopt`): no waiter at H, one each in R and Q,
// the send applied at H (two copies in flight), the sender's outcome read, then Q's waiter killed
// (and R's too, `all_stale`) and H destroyed before R and Q pump. One taken: R gets it, Q's stale
// copy is dropped, the next receiver finds nothing (never delivered twice). All stale: the new home
// applies it once as a requeue, and the next receiver gets it once. One group: the kills before the
// send, and no teardown (the home is everyone's group).
std::vector<std::string> ms12_broadcast_home_torn_down(rt_cell &c, bool all_stale) {
  const int r = c.R().submit(rt_recv(kMsKey));
  const int q = c.Q().submit(rt_recv(kMsKey));
  c.pump(c.R());
  c.pump(c.Q());
  c.pump(c.H());
  const bool cross = c.remote(c.R()); // R and Q are both H or neither, in every layout
  if (!cross) {
    c.kill(c.Q(), q);
    if (all_stale)
      c.kill(c.R(), r);
  }
  const int s = c.S().submit(rt_send(kMsKey, "torn-down"));
  c.pump(c.S());
  if (c.remote(c.S()))
    c.pump(c.H());
  const std::string sender = c.line("sender", c.S(), s);
  if (cross) {
    c.expect_posted(c.R(), "H's deliver to R");
    c.expect_posted(c.Q(), "H's deliver to Q");
    c.kill(c.Q(), q);
    if (all_stale)
      c.kill(c.R(), r);
    c.teardown_home(); // S too, where S is H: its outcome is read
  }
  c.pump(c.R());
  c.pump(c.Q());
  c.settle();
  const int n = c.R().submit(rt_recv(kMsKey));
  c.settle();
  const int n2 = c.R().submit(rt_recv(kMsKey));
  c.settle();
  return {c.line("R's waiter", c.R(), r),    c.line("Q's waiter", c.Q(), q), sender,
          c.line("next receiver", c.R(), n), c.line("one after", c.R(), n2), c.queues(kMsKey)};
}
std::vector<std::string> ms12_torn_down_one_taken(rt_cell &c) {
  return ms12_broadcast_home_torn_down(c, false);
}
std::vector<std::string> ms12_torn_down_all_stale(rt_cell &c) {
  return ms12_broadcast_home_torn_down(c, true);
}

struct ms12_column {
  const char *name;
  std::vector<std::string> (*run)(rt_cell &);
};
constexpr ms12_column kMs12Columns[] = {
    {"waiter present", ms12_waiter_present},
    {"waiter absent", ms12_waiter_absent},
    {"broadcast to 3 waiters", ms12_broadcast},
    {"timed receive expiring, message in flight", ms12_timed_in_flight},
    {"waiter killed, delivery in flight", ms12_killed_in_flight},
    {"pending cap", ms12_pending_cap},
    {"chroot-resolved key", ms12_chroot},
    {"future channel", ms12_future},
    {"broadcast, every remote copy stale", ms12_broadcast_all_stale},
    {"broadcast, one taken (taker first), one stale", ms12_one_taken_r_first},
    {"broadcast, one taken (stale first), one stale", ms12_one_taken_q_first},
    {"local taker at the home, remote copy stale", ms12_local_taker},
    {"broadcast, home torn down with copies out, one taken", ms12_torn_down_one_taken},
    {"broadcast, home torn down with copies out, all stale", ms12_torn_down_all_stale},
};

// One cell: its outcome, and its protocol misses (prefixed with where they happened) in `misses`.
// `router_off`: the single group with no prefix registered anywhere (rt_cell).
std::vector<std::string> ms12_run(const ms12_column &column, const rt_layout &layout,
                                  rt_driver driver, unsigned threads,
                                  std::vector<std::string> &misses, bool router_off = false) {
  std::vector<std::string> out;
  std::vector<std::string> mine;
  {
    rt_cell c(driver, layout, threads, router_off);
    out = column.run(c);
    if (router_off)
      c.check_router_off();
    mine = c.misses;
  }
  for (const std::string &m : mine)
    misses.push_back(std::string(column.name) + ", " + (router_off ? "router off" : layout.name) +
                     ", " + rt_driver_name(driver) + ": " + m);
  return out;
}

std::string rt_join(const std::vector<std::string> &v, const char *sep = "\n  ") {
  std::string s;
  for (const std::string &x : v)
    s += sep + x;
  return s;
}

} // namespace

// MS-1 (td 8.4): a send from group S to a key homed at H, with a waiter in H, is posted to H (S's
// pump leaves it in H's ingress, the waiter still waiting) and delivered once at H's next drain:
// one pump of H ends the waiter with it, and a second receiver at H finds nothing.
TEST(Router, MS01_ASendReachesAWaiterAtItsHomeOnce) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), s(a.app, "s", {"docs.s"}, "s");
  const int w = h.submit(rt_recv(kMsKey));
  h.pump();
  ASSERT_EQ(h.state(w), "waiting");
  const int snd = s.submit(rt_send(kMsKey, "ms1"));
  s.pump();
  EXPECT_EQ(s.outcome(snd), "sent");
  EXPECT_TRUE(h.posted()) << "the send was not posted to its home";
  EXPECT_EQ(h.state(w), "waiting") << "delivered before its home drained";
  h.pump();
  EXPECT_EQ(h.outcome(w), "ms1") << "not delivered at the home's next drain";
  const int w2 = h.submit(rt_recv(kMsKey));
  EXPECT_TRUE(rt_settle({&h, &s}));
  EXPECT_EQ(h.state(w2), "waiting") << "delivered twice";
  EXPECT_EQ(h.sched().pending_message_count(kMsKey), 0u);
  EXPECT_EQ(s.sched().total_pending_messages(), 0u) << "queued at the sender";
}

// MS-2: a send to H with no waiter joins H's pending FIFO (and no other group's); a receive in H
// then takes it from there.
TEST(Router, MS02_ASendWithNoWaiterIsTakenFromTheHomesQueue) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), s(a.app, "s", {"docs.s"}, "s");
  const int snd = s.submit(rt_send(kMsKey, "ms2"));
  s.pump();
  EXPECT_EQ(s.outcome(snd), "sent");
  EXPECT_TRUE(h.posted()) << "the send was not posted to its home";
  h.pump();
  EXPECT_EQ(h.sched().pending_message_count(kMsKey), 1u) << "not queued at its home";
  EXPECT_EQ(s.sched().total_pending_messages(), 0u) << "queued at the sender";
  const int w = h.submit(rt_recv(kMsKey));
  h.pump();
  EXPECT_EQ(h.outcome(w), "ms2");
  EXPECT_EQ(h.sched().pending_message_count(kMsKey), 0u);
}

// IO-1 (channel_flow.h): a receive in R served from H's queue (home_subscribe) makes room as a
// local receive does: the sender parked on the key is admitted, and the bytes are counted down.
TEST(Router, IO1_ARemoteReceiveOfAQueuedMessageAdmitsAParkedSender) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  ASSERT_TRUE(h.sched().declare_channel(kMsKey, {4, true, channel_full::wait}));
  const int s1 = h.submit(rt_send(kMsKey, "abcd"));
  h.pump();
  ASSERT_EQ(h.outcome(s1), "sent");
  const int s2 = h.submit(rt_send(kMsKey, "xy"));
  h.pump();
  ASSERT_EQ(h.state(s2), "waiting") << "a send past the byte capacity did not park";
  const int w = r.submit(rt_recv(kMsKey));
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w), "abcd");
  EXPECT_EQ(h.outcome(s2), "sent") << "the remote receive admitted no parked sender";
  const channel_stats st = h.sched().get_channel_stats(kMsKey);
  EXPECT_EQ(st.queued, 1u);
  EXPECT_EQ(st.bytes, 2u);
  EXPECT_EQ(st.senders, 0u);
}

// IO-1: a close at H answers the receivers that subscribed there from other groups, as it wakes
// its own: nil after done, else a raise with the code and reason; and a receive elsewhere on a
// drained key closed before it is answered at once.
TEST(Router, IO1_ACloseReachesReceiversWaitingInOtherGroups) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  const std::string ended =
      std::string("(if (is-null (msg-recv \"") + kMsKey + "\")) \"ended\" \"a message\")";
  const int w1 = r.submit(ended);
  EXPECT_TRUE(rt_settle({&h, &r}));
  ASSERT_EQ(r.state(w1), "waiting");
  ASSERT_EQ(h.sched().close_channel(kMsKey, "done", ""), 1);
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w1), "ended") << "a done close did not reach the remote receiver";
  const int w2 = r.submit(ended);
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w2), "ended") << "a receive after the close was not answered";

  constexpr char kOther[] = "docs.h.k2";
  const std::string raised2 = std::string("(try (msg-recv \"") + kOther +
                              "\") (catch (RuntimeError e) (str-concat (get-attr e \"code\") "
                              "\":\" (get-attr e \"reason\"))))";
  const int w3 = r.submit(raised2);
  EXPECT_TRUE(rt_settle({&h, &r}));
  ASSERT_EQ(r.state(w3), "waiting");
  ASSERT_EQ(h.sched().close_channel(kOther, "limit", "too much"), 1);
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w3), "limit:too much");
  const int w4 = r.submit(raised2);
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w4), "limit:too much");
}

// IO-9b: a program's channel is forgotten once it is closed and drained (channel_flow.h), and a
// reader in another group is told of its end all the same, as one at its home is: the one that
// drained it, one that comes later, and one that names a program there never was.
TEST(Router, IO9b_AReceiveElsewhereOnAHostChannelThatHasEndedIsAnswered) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  const std::string key = "docs.h.proc.1.stdout";
  ASSERT_TRUE(h.sched().reserve_channels("docs.h.proc."));
  ASSERT_TRUE(h.sched().declare_channel(key, {64, true, channel_full::wait, {}, true}));
  for (const char *text : {"one", "two"})
    ASSERT_EQ(h.sched().host_send(key, value_t(std::string(text)), nullptr).what,
              host_send_result::kind::taken);
  ASSERT_EQ(h.sched().close_channel(key, "done", ""), 1);
  const int drains = r.submit("(begin (set out \"\") (set m (msg-recv \"" + key +
                              "\")) (while (not (is-null m)) (begin (set out (str-concat out m)) "
                              "(set m (msg-recv \"" +
                              key + "\")))) out)");
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(drains), "onetwo") << "its reader was never told of the end";
  for (const std::string &late : {key, std::string("docs.h.proc.7.exit")}) {
    const int w = r.submit("(if (is-null (msg-recv \"" + late + "\")) \"ended\" \"a message\")");
    EXPECT_TRUE(rt_settle({&h, &r}));
    EXPECT_EQ(r.outcome(w), "ended") << late;
  }
}

// IO-1: msg-stats in a group that doesn't keep the key gives what is known there, its queue and
// remote #t, and none of the home's policy or end (which would read as an open, undeclared one).
TEST(Router, IO1_MsgStatsElsewhereGivesOnlyItsQueueAndRemote) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  ASSERT_TRUE(h.sched().declare_channel(kMsKey, {4, false, channel_full::refuse}));
  ASSERT_EQ(h.sched().close_channel(kMsKey, "gone", "left"), 1);
  const int w = r.submit(std::string("(let ((s (msg-stats \"") + kMsKey +
                         "\"))) (json-encode (list (get-attr s \"queued\") (get-attr s \"remote\") "
                         "(try (get-attr s \"closed\") (catch (KeyError e) \"absent\")) "
                         "(try (get-attr s \"capacity\") (catch (KeyError e) \"absent\")))))");
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w), R"([0,true,"absent","absent"])");
}

// IO-1b: a tee at H copies into a key homed in R as a send of its own envelope, delivered there
// without R's own copies (a copy is one hop).
TEST(Router, IO1b_ACopyToAKeyHomedInAnotherGroupIsItsOwnEnvelopeAndOneHop) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  const std::string p = "docs.h.p", c = "docs.r.c", d = "docs.r.d";
  channel_flow_policy cp;
  cp.copies = {d};
  ASSERT_TRUE(r.sched().declare_channel(c, cp));
  channel_flow_policy pp;
  pp.copies = {c};
  ASSERT_TRUE(h.sched().declare_channel(p, pp));
  const int snd = h.submit(rt_send(p, "x"));
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(h.outcome(snd), "sent");
  EXPECT_EQ(h.sched().pending_message_count(p), 1u);
  EXPECT_EQ(r.sched().pending_message_count(c), 1u) << "no copy reached the key's home";
  EXPECT_EQ(r.sched().pending_message_count(d), 0u) << "the copy was copied on at its home";
  EXPECT_EQ(h.sched().total_pending_messages(), 1u) << "the copy was queued at the sender";
  const int w = r.submit("(begin (set m (msg-recv \"" + c +
                         "\")) (set-attr m \"payload\" \"changed\") (get-attr m \"payload\"))");
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w), "changed");
  const int w2 = h.submit(rt_recv(p));
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(h.outcome(w2), "x") << "a change to the copy reached the primary's message";
}

// IO-1b: a `wait` copy homed in another group can't pace the sender (no credit crosses groups):
// the primary takes the message, and the copy is dropped and counted at its home when full.
TEST(Router, IO1b_AWaitCopyInAnotherGroupNeverPacesTheSender) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  const std::string p = "docs.h.p", c = "docs.r.c";
  ASSERT_TRUE(r.sched().declare_channel(c, {1, false, channel_full::wait}));
  channel_flow_policy pp;
  pp.copies = {c};
  ASSERT_TRUE(h.sched().declare_channel(p, pp));
  const int snd =
      h.submit("(begin (msg-send \"" + p + "\" \"1\") (msg-send \"" + p + "\" \"2\") \"sent\")");
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(h.outcome(snd), "sent");
  EXPECT_EQ(h.sched().pending_message_count(p), 2u);
  const channel_stats cs = r.sched().get_channel_stats(c);
  EXPECT_EQ(cs.queued, 1u);
  EXPECT_EQ(cs.dropped, 1u) << "the second copy is dropped, and counted, at its home";
}

// IO-1b, and IO-1's remote pop (home_subscribe): a receive in R served from a `wait` copy's queue
// at H makes room there, and admits the sender parked on the primary for it.
TEST(Router, IO1b_ARemoteReceiveOnAWaitCopyAdmitsATeeSender) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
  const std::string p = "docs.h.p", c = "docs.h.c";
  ASSERT_TRUE(h.sched().declare_channel(c, {1, false, channel_full::wait}));
  channel_flow_policy pp;
  pp.copies = {c};
  ASSERT_TRUE(h.sched().declare_channel(p, pp));
  const int snd =
      h.submit("(begin (msg-send \"" + p + "\" \"1\") (msg-send \"" + p + "\" \"2\") \"sent\")");
  h.pump();
  ASSERT_EQ(h.state(snd), "waiting") << "the second send did not wait for room on its copy";
  const int w = r.submit(rt_recv(c));
  EXPECT_TRUE(rt_settle({&h, &r}));
  EXPECT_EQ(r.outcome(w), "1");
  EXPECT_EQ(h.outcome(snd), "sent") << "the remote receive admitted no parked tee sender";
  EXPECT_EQ(h.sched().pending_message_count(p), 2u);
  EXPECT_EQ(h.sched().pending_message_count(c), 1u);
  EXPECT_EQ(h.sched().get_channel_stats(c).bytes, 1u);
}

// IO-1b (regression check io1b-fix-copiers-homed-elsewhere): a primary declared at group 0 with a
// `wait` copy homed in group G still paces on that copy once G retires and the copy is declared at
// group 0, as Ariadne's placement of a document back in group 0 does: a pop on the copy admits the
// sender parked on the primary.
TEST(Router, IO1b_AWaitCopyThatMovesToItsPrimarysGroupStillPacesIt) {
  rt_app a;
  rt_node g0(a.app);
  auto g = std::make_unique<rt_node>(a.app, "g", std::vector<std::string>{"docs.g"}, "g");
  const std::string p = "bus", c = "docs.g.log";
  channel_flow_policy pp;
  pp.copies = {c};
  ASSERT_TRUE(g0.sched().declare_channel(p, pp));
  ASSERT_FALSE(g0.sched().declare_channel(c, {1, false, channel_full::wait}))
      << "the copy is homed in G, and declared there";
  g.reset(); // G retires: its keys are homed at group 0 again
  ASSERT_TRUE(g0.sched().declare_channel(c, {1, false, channel_full::wait}));
  const int snd =
      g0.submit("(begin (msg-send \"" + p + "\" \"1\") (msg-send \"" + p + "\" \"2\") \"sent\")");
  g0.pump();
  ASSERT_EQ(g0.state(snd), "waiting") << "the second send did not wait for room on its copy";
  const int w = g0.submit(rt_recv(c));
  EXPECT_TRUE(rt_settle({&g0}));
  EXPECT_EQ(g0.outcome(w), "1");
  EXPECT_EQ(g0.outcome(snd), "sent")
      << "a pop on the copy admitted no sender parked on its primary";
  EXPECT_EQ(g0.sched().pending_message_count(p), 2u);
  EXPECT_EQ(g0.sched().pending_message_count(c), 1u);
}

// MS-3: a receive in R on a key homed at H parks the process and subscribes at H; a send from S
// then reaches H, which delivers it to R: R's process gets it once.
TEST(Router, MS03_AReceiveElsewhereThenASendIsDeliveredOnce) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r"),
      s(a.app, "s", {"docs.s"}, "s");
  const int w = r.submit(rt_recv(kMsKey));
  r.pump();
  ASSERT_EQ(r.state(w), "waiting");
  EXPECT_TRUE(h.posted()) << "the receive did not subscribe at the home";
  h.pump();
  const int snd = s.submit(rt_send(kMsKey, "ms3"));
  s.pump();
  EXPECT_EQ(s.outcome(snd), "sent");
  EXPECT_TRUE(h.posted()) << "the send was not posted to its home";
  h.pump();
  EXPECT_TRUE(r.posted()) << "the home did not deliver to the receiver's group";
  EXPECT_EQ(r.state(w), "waiting");
  r.pump();
  EXPECT_EQ(r.outcome(w), "ms3");
  const int w2 = r.submit(rt_recv(kMsKey));
  EXPECT_TRUE(rt_settle({&h, &r, &s}));
  EXPECT_EQ(r.state(w2), "waiting") << "delivered twice";
  EXPECT_EQ(h.sched().pending_message_count(kMsKey), 0u);
  EXPECT_EQ(r.sched().total_pending_messages() + s.sched().total_pending_messages(), 0u);
}

// MS-4: a broadcast at H with waiters in H, R1 and R2: all three get it, each group's envelope its
// own. H's waiter changes its envelope's payload in the pump that applies the send, before R1 and
// R2 pump; R1's waiter changes its own before R2 pumps: R1 and R2 still read the message as sent.
TEST(Router, MS04_ABroadcastReachesThreeGroupsEachWithItsOwnEnvelope) {
  rt_app a;
  rt_node h(a.app, "h", {"docs.h"}, "h"), r1(a.app, "r1", {"docs.r1"}, "r1"),
      r2(a.app, "r2", {"docs.r2"}, "r2"), s(a.app, "s", {"docs.s"}, "s");
  const std::string k = std::string("\"") + kMsKey + "\"";
  const int wh = h.submit("(begin (set e (msg-recv " + k +
                          ")) (set-attr e \"payload\" \"changed in h\") (get-attr e \"payload\"))");
  const int w1 = r1.submit("(begin (set e (msg-recv " + k +
                           ")) (set p (get-attr e \"payload\")) (set-attr e \"payload\" \"changed "
                           "in r1\") p)");
  const int w2 = r2.submit(rt_recv(kMsKey));
  r1.pump();
  r2.pump();
  h.pump(); // H's waiter parks; the two subscribes are recorded
  const int snd = s.submit(rt_send(kMsKey, "ms4"));
  s.pump();
  h.pump(); // the send: H's waiter takes it (and changes it), copies go to R1 and R2
  EXPECT_EQ(h.outcome(wh), "changed in h");
  EXPECT_TRUE(r1.posted() && r2.posted()) << "a remote waiter's group got no deliver";
  r1.pump();
  r2.pump();
  EXPECT_TRUE(rt_settle({&h, &r1, &r2, &s}));
  EXPECT_EQ(s.outcome(snd), "sent");
  EXPECT_EQ(r1.outcome(w1), "ms4") << "R1's envelope is H's";
  EXPECT_EQ(r2.outcome(w2), "ms4") << "R2's envelope is another group's";
  EXPECT_EQ(h.sched().pending_message_count(kMsKey), 0u);
}

// MS-5 (td 8.4; S2-Q10's re-send rule): a delivery to R in flight when R's timed wait expires, in
// the brief's order (S, R and H three groups): R parks with a limit (a subscribe), H records it,
// S's send reaches H's ingress, the limit passes, R's pump times it out (an unsubscribe, behind
// the send), H applies the send (a deliver to R, stale there, requeued; or none, R's record past
// its deadline) and the unsubscribe. R returns its timeout; the message is queued at H, not lost;
// the next receiver gets it, and the one after finds nothing.
TEST(Router, MS05_ATimedWaitExpiringWithADeliveryInFlight) {
  std::vector<std::string> misses;
  const std::vector<std::string> got =
      ms12_run(kMs12Columns[3], kRtLayouts[3], rt_driver::hand, 0, misses);
  const std::vector<std::string> want = {"receiver: timeout",
                                         "sender: sent",
                                         "after the timeout: queued at the home 1, elsewhere 0",
                                         "next receiver: in-flight",
                                         "one after: <waiting >",
                                         "queued at the home 0, elsewhere 0"};
  EXPECT_EQ(got, want) << rt_join(got);
  EXPECT_TRUE(misses.empty()) << rt_join(misses);
}

// MS-6: the same when R's process is killed, or killed and reaped, with the delivery in flight: the
// deliver is stale (the process no longer waits with that seq, or is gone), requeued at H (H's
// requeued counter 1) to the front of its FIFO, and the next receiver gets it.
TEST(Router, MS06_AKilledOrReapedWaiterRequeues) {
  for (const bool reap : {false, true}) {
    SCOPED_TRACE(reap ? "killed and reaped" : "killed");
    rt_app a;
    rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r"),
        s(a.app, "s", {"docs.s"}, "s");
    const int w = r.submit(rt_recv(kMsKey));
    r.pump();
    h.pump();
    s.submit(rt_send(kMsKey, "ms6"));
    s.pump();
    h.pump();
    EXPECT_TRUE(r.posted()) << "no deliver in flight to R";
    ASSERT_TRUE(r.sched().kill(w));
    if (reap)
      EXPECT_TRUE(r.sched().reap(w));
    EXPECT_TRUE(rt_settle({&h, &r, &s}));
    EXPECT_EQ(h.sched().ingress_counters().requeued, 1u) << "the stale deliver was not requeued";
    EXPECT_EQ(h.sched().pending_message_count(kMsKey), 1u) << "lost";
    const int n = r.submit(rt_recv(kMsKey));
    EXPECT_TRUE(rt_settle({&h, &r, &s}));
    EXPECT_EQ(r.outcome(n), "ms6");
    const int n2 = r.submit(rt_recv(kMsKey));
    EXPECT_TRUE(rt_settle({&h, &r, &s}));
    EXPECT_EQ(r.state(n2), "waiting") << "delivered twice";
    EXPECT_EQ(h.sched().pending_message_count(kMsKey), 0u);
  }
}

// MS-7: 8 sender groups send N messages each to one key homed at H, received in a fourth place, R:
// every message arrives once, and each sender's in its order (FIFO per sender group). Fork-join
// (pump_all frames) and continuous (attached, workers), at threads 1, 2 and 4.
TEST(Router, MS07_EightGroupsSendingToOneKeyKeepFifoPerSender) {
  const int per = rt_scaled(1000, 200, 100);
  constexpr int kSenders = 8;
  const int total = per * kSenders;
  for (const bool continuous : {false, true}) {
    for (const unsigned threads : rt_thread_counts()) {
      SCOPED_TRACE(std::string(continuous ? "continuous" : "fork-join") + " at threads " +
                   std::to_string(threads));
      rt_app a(rt_pool(threads));
      std::mutex m;
      std::vector<std::string> got;
      std::atomic<int> count{0};
      rt_node h(a.app, "h", {"docs.h"}, "h"), r(a.app, "r", {"docs.r"}, "r");
      h.sched().max_pending_messages = 0; // unlimited: a slow receiver drops nothing
      builtins::register_fn(r.env(), "rec", [&](std::span<const value_t> args) -> value_t {
        std::lock_guard<std::mutex> lock(m);
        got.push_back(std::get<std::string>(args[0].v));
        count.fetch_add(1);
        return nil_value();
      });
      const int w = r.submit("(begin (set n 0) (while (< n " + std::to_string(total) +
                             ") (begin (rec " + rt_recv(kMsKey) + ") (set n (+ n 1)))) n)");
      std::vector<std::unique_ptr<rt_node>> senders;
      for (int g = 0; g < kSenders; ++g) {
        senders.push_back(std::make_unique<rt_node>(
            a.app, "s" + std::to_string(g), std::vector<std::string>{"docs.s" + std::to_string(g)},
            "s" + std::to_string(g)));
        senders.back()->submit("(begin (set j 0) (while (< j " + std::to_string(per) +
                               ") (begin (msg-send \"" + kMsKey + "\" (str-concat \"" +
                               std::to_string(g) + ":\" (str j))) (set j (+ j 1)))) \"sent\")");
      }
      std::vector<exec_group *> all{h.group(), r.group()};
      for (auto &sn : senders)
        all.push_back(sn->group());
      // Until every message has arrived, or none has for a while (a hang guard, rule 7).
      const auto t0 = rt_clock::now();
      int seen = 0;
      auto last_progress = t0;
      const auto going = [&] {
        const int now = count.load();
        if (now != seen) {
          seen = now;
          last_progress = rt_clock::now();
        }
        return now < total && rt_since(last_progress) < kRtCeiling / 3;
      };
      if (!continuous) {
        while (going())
          a.pool().pump_all(all, {kRtSteps, kRtInf}, kRtNoDeadline);
      } else {
        for (exec_group *g : all)
          a.pool().attach(*g);
        while (going())
          if (!a.pool().pump_host(kRtInf))
            a.pool().wait_for_work(0.01);
        for (exec_group *g : all)
          a.pool().detach(*g);
      }
      std::printf("MS-7: %s at threads %u (%u workers): %d of %d messages in %.3f s\n",
                  continuous ? "continuous" : "fork-join", threads, a.pool().threads(),
                  count.load(), total, rt_since(t0));
      std::fflush(stdout);
      ASSERT_EQ(count.load(), total) << "lost (none arrived for " << kRtCeiling / 3 << " s)";
      EXPECT_EQ(r.outcome(w), std::to_string(total));
      std::vector<int> next(kSenders, 0);
      int disorder = 0;
      for (const std::string &x : got) {
        const auto colon = x.find(':');
        const int g = std::stoi(x.substr(0, colon));
        const int j = std::stoi(x.substr(colon + 1));
        if (j != next[g])
          ++disorder;
        next[g] = j + 1;
      }
      EXPECT_EQ(disorder, 0) << "out of order within a sender, duplicated or lost";
      for (int g = 0; g < kSenders; ++g)
        EXPECT_EQ(next[g], per) << "sender " << g;
      EXPECT_EQ(h.sched().pending_message_count(kMsKey), 0u);
    }
  }
}

// MS-7, across a home's teardown (S2b.0a: the teardown forwards the pending messages of the keys it
// homed, then its records, then its queued entries, in order, to the keys' new home, group 0, and
// unregisters last): S sends m0-m4 to H's key with no waiter (H queues them), then m5-m9 (still in
// H's ingress), and R2's receive on a second key of H's is recorded there. H is destroyed. S then
// sends m10-m12 (now to group 0). A receiver in R takes m0-m12 in S's order, nothing lost or
// doubled; and S's send on the second key reaches R2's forwarded wait at group 0.
TEST(Router, MS07b_FifoPerSenderHoldsAcrossItsHomesTeardown) {
  rt_app a;
  rt_node g0(a.app), s(a.app, "s", {"docs.s"}, "s"), r(a.app, "r", {"docs.r"}, "r"),
      r2(a.app, "r2", {"docs.r2"}, "r2");
  auto h = std::make_unique<rt_node>(a.app, "h", std::vector<std::string>{"docs.h"}, "h");
  const auto sends = [&](int from, int to) {
    std::string body;
    for (int i = from; i < to; ++i)
      body += std::string(" (msg-send \"") + kMsKey + "\" \"m" + std::to_string(i) + "\")";
    return s.submit("(begin" + body + " \"sent\")");
  };
  const int first = sends(0, 5);
  s.pump();
  h->pump();
  EXPECT_EQ(h->sched().pending_message_count(kMsKey), 5u);
  const int second = sends(5, 10);
  s.pump(); // m5-m9 wait in H's ingress
  const int w2 = r2.submit(rt_recv("docs.h.k2"));
  r2.pump();
  h->pump(); // applies m5-m9 and R2's subscribe: 10 queued, one record
  const int third_early = sends(10, 12);
  s.pump(); // m10, m11 queued in H's ingress at its teardown
  h.reset();
  EXPECT_TRUE(a.router().home_of(kMsKey).is_group0());
  const int third = sends(12, 13); // m12, to the key's new home
  s.pump();
  std::vector<std::string> got;
  builtins::register_fn(r.env(), "got", [&](std::span<const value_t> args) -> value_t {
    got.push_back(std::get<std::string>(args[0].v));
    return nil_value();
  });
  const int w = r.submit(std::string("(begin (for i (range 13) (got ") + rt_recv(kMsKey).c_str() +
                         ")) \"done\")");
  const int k2 = s.submit(rt_send("docs.h.k2", "to r2"));
  EXPECT_TRUE(rt_settle({&g0, &s, &r, &r2}));
  for (const int pid : {first, second, third_early, third, k2})
    EXPECT_EQ(s.outcome(pid), "sent");
  EXPECT_EQ(r.outcome(w), "done");
  std::vector<std::string> want;
  for (int i = 0; i < 13; ++i)
    want.push_back("m" + std::to_string(i));
  EXPECT_EQ(got, want) << "out of S's order, lost or doubled across the teardown";
  EXPECT_EQ(r2.outcome(w2), "to r2") << "R2's wait was not forwarded";
  EXPECT_EQ(g0.sched().total_pending_messages(), 0u);
}

// MS-8: an app-global key ("/ms8.global" from a document group's chroot) is homed at group 0 for a
// group with a prefix: a receiver there gets the send. And (S2.md section 0, row 22;
// async_scheduler::has_pending_ingress) a send homed at group 0 when group 0 has no live process is
// not stranded: app::exec_pump_frame pumps group 0 for it, and it is queued there. A group with no
// prefix is an island (S2b.0a): with the router on, its unprefixed keys stay its own (its receiver
// gets its send, nothing is posted to group 0), while its send on a key under D's prefix is routed
// to D.
TEST(Router, MS08_AnAppGlobalKeyIsHomedAtGroupZero) {
  rt_app a;
  rt_node g0(a.app), d(a.app, "d", {"docs.d"}, "d");
  EXPECT_TRUE(a.router().home_of("ms8.global").is_group0());
  const int w = g0.submit(rt_recv("ms8.global"));
  g0.pump();
  ASSERT_EQ(g0.state(w), "waiting");
  const int snd = d.submit(rt_send("/ms8.global", "ms8"), "docs.d");
  d.pump();
  EXPECT_EQ(d.outcome(snd), "sent");
  EXPECT_TRUE(g0.posted()) << "the send was not posted to group 0";
  g0.pump();
  EXPECT_EQ(g0.outcome(w), "ms8");
  EXPECT_EQ(d.sched().total_pending_messages(), 0u) << "queued in the document's group";

  // Group 0 with no live process now (its receiver ended): a frame's driver still drains the send.
  const int later = d.submit(rt_send("/ms8.later", "later"), "docs.d");
  d.pump();
  EXPECT_EQ(d.outcome(later), "sent");
  EXPECT_TRUE(g0.posted());
  a.app.exec_pump_frame();
  EXPECT_FALSE(g0.posted()) << "exec_pump_frame left a router entry in group 0's ingress";
  EXPECT_EQ(g0.sched().pending_message_count("ms8.later"), 1u);
  const int w2 = g0.submit(rt_recv("ms8.later"));
  g0.pump();
  EXPECT_EQ(g0.outcome(w2), "later");

  // An island beside them.
  rt_node island(a.app, "island", {}, "island");
  ASSERT_TRUE(a.router().active());
  EXPECT_FALSE(a.router().has_prefix(island.group()->route()));
  const int own = island.submit(rt_recv("ms8.island"));
  const int to_d = d.submit(rt_recv("docs.d.k"));
  island.pump();
  d.pump();
  const int own_send = island.submit(rt_send("ms8.island", "kept"));
  const int routed = island.submit(rt_send("docs.d.k", "routed"));
  island.pump();
  EXPECT_FALSE(g0.posted()) << "an island's own key went to group 0";
  EXPECT_TRUE(d.posted()) << "an island's send on D's key was not posted to D";
  EXPECT_TRUE(rt_settle({&g0, &d, &island}));
  EXPECT_EQ(island.outcome(own_send), "sent");
  EXPECT_EQ(island.outcome(routed), "sent");
  EXPECT_EQ(island.outcome(own), "kept");
  EXPECT_EQ(d.outcome(to_d), "routed");
  EXPECT_EQ(g0.sched().total_pending_messages(), 0u);
}

// MS-9: a '#' key is never routed. A receiver in document group D on "docs.d#tick" gets the host's
// posts to D; another group's msg-send on the same key stays in that group (its own receiver gets
// it, D's does not); and the router is never consulted for it.
TEST(Router, MS09_AHashKeyStaysInTheGroupThatResolvesIt) {
  rt_app a;
  rt_node d(a.app, "d", {"docs.d"}, "d"), e(a.app, "e", {"docs.e"}, "e");
  const std::string tick = "docs.d#tick";
  const std::uint64_t consulted = a.router().consulted();
  const int w = d.submit("(begin (set m (msg-recv \"" + tick + "\")) m)");
  d.pump();
  EXPECT_FALSE(e.posted());
  EXPECT_TRUE(d.sched().post_message(tick, value_t(std::string("t1"))));
  d.pump();
  EXPECT_EQ(d.outcome(w), "t1") << "the host's post did not reach the group";
  const int wd = d.submit(rt_recv(tick));
  const int we = e.submit(rt_recv(tick));
  d.pump();
  e.pump();
  const int snd = e.submit(rt_send(tick, "from e"));
  e.pump();
  EXPECT_FALSE(d.posted()) << "a '#' send was posted to another group";
  EXPECT_TRUE(rt_settle({&d, &e}));
  EXPECT_EQ(e.outcome(snd), "sent");
  EXPECT_EQ(e.outcome(we), "from e");
  EXPECT_EQ(d.state(wd), "waiting");
  EXPECT_EQ(a.router().consulted(), consulted) << "the router was consulted for a '#' key";
}

// MS-10 (S2-Q10's cap): H's ingress at its cap (set_ingress_cap(3)). S's fourth and fifth msg-send
// to H's key are refused: {status "error", reason "ingress full"} (the first three carry no
// reason); host posts are refused (false): async_scheduler::post_message on H, the pool's, and S's
// post_message forwarded to H. Each counts in H's ingress_refused. Once H drains, posts are taken
// again, and a receiver at H gets the 3 sends and the later posts in order.
TEST(Router, MS10_AFullIngressRefusesSendsAndPosts) {
  rt_app a(rt_pool(0));
  rt_node h(a.app, "h", {"docs.h"}, "h"), s(a.app, "s", {"docs.s"}, "s");
  h.sched().set_ingress_cap(3);
  std::vector<std::string> notes;
  builtins::register_fn(s.env(), "note", [&](std::span<const value_t> args) -> value_t {
    notes.push_back(std::get<std::string>(args[0].v));
    return nil_value();
  });
  const int snd = s.submit(
      std::string("(begin (for i (range 5) (begin (set r (msg-send \"") + kMsKey +
      "\" (str-concat \"m\" (str i)))) (note (try (str-concat (get-attr r \"status\") \" \" "
      "(get-attr r \"reason\")) (catch (KeyError e) \"no reason\"))))) \"sent\")");
  s.pump();
  EXPECT_EQ(s.outcome(snd), "sent");
  const std::vector<std::string> want = {"no reason", "no reason", "no reason",
                                         "error ingress full", "error ingress full"};
  EXPECT_EQ(notes, want);
  const value_t v(std::string("host"));
  EXPECT_FALSE(h.sched().post_message(kMsKey, v)) << "a host post past the cap";
  EXPECT_FALSE(a.pool().post_message(kMsKey, v)) << "the pool's post past the cap";
  EXPECT_FALSE(s.sched().post_message(kMsKey, v)) << "a forwarded post past the cap";
  EXPECT_EQ(h.sched().ingress_counters().ingress_refused, 5u);
  h.pump();
  EXPECT_EQ(h.sched().pending_message_count(kMsKey), 3u);
  EXPECT_TRUE(h.sched().post_message(kMsKey, value_t(std::string("p1"))));
  EXPECT_TRUE(a.pool().post_message(kMsKey, value_t(std::string("p2"))));
  std::vector<std::string> got;
  builtins::register_fn(h.env(), "got", [&](std::span<const value_t> args) -> value_t {
    const value_t &m = args[0];
    if (const auto *d = std::get_if<dict_ptr>(&m.v))
      for (const auto &[k, v] : **d)
        if (k == "payload")
          got.push_back(std::get<std::string>(v.v));
    if (const auto *str = std::get_if<std::string>(&m.v))
      got.push_back(*str);
    return nil_value();
  });
  const int w = h.submit(std::string("(begin (for i (range 5) (got (msg-recv \"") + kMsKey +
                         "\"))) \"done\")");
  EXPECT_TRUE(rt_settle({&h, &s}));
  EXPECT_EQ(h.outcome(w), "done");
  const std::vector<std::string> order = {"m0", "m1", "m2", "p1", "p2"};
  EXPECT_EQ(got, order);
}

// MS-12 (td 8.4; S2.md 4): the semantics matrix. Every column (scenario) in every layout of S, R
// and H, each outcome equal to the same programs' in one group with the router off (no prefix
// registered anywhere, the router never consulted: today's messaging, R2b S-m7), the requeue order
// being the documented exception, which no cell depends on (one message in flight at a time). The
// single group with the router on (the router's local path) equals it too. Hand-pumped and in the
// pool's deterministic mode (each step a pump_all of one group on this thread), the two equal too.
TEST(Router, MS12_SemanticsMatrix) {
  std::vector<std::string> misses;
  for (const ms12_column &column : kMs12Columns) {
    std::vector<std::string> hand_oracle;
    for (const rt_driver driver : {rt_driver::hand, rt_driver::deterministic}) {
      const std::vector<std::string> oracle =
          ms12_run(column, kRtLayouts[0], driver, 0, misses, true);
      if (driver == rt_driver::hand)
        hand_oracle = oracle;
      else
        EXPECT_EQ(oracle, hand_oracle) << column.name << ": deterministic mode's router-off group";
      for (int l = 0; l < 4; ++l) {
        const std::vector<std::string> got = ms12_run(column, kRtLayouts[l], driver, 0, misses);
        EXPECT_EQ(got, oracle) << column.name << ", " << kRtLayouts[l].name << ", "
                               << rt_driver_name(driver) << ":" << rt_join(got)
                               << "\n against one group's with the router off:" << rt_join(oracle);
      }
    }
  }
  EXPECT_TRUE(misses.empty()) << rt_join(misses);
}

// PL-6 (td 8.3; S2-Q8): exec_pool::post_control's kill while the target pumps (a thread pumping
// it by hand, or a worker of the attached group) lands within one more step of the target: its
// process, stopped in a native at its 50th call while the host posts, takes at most one more step
// (its step count) and never calls the native again; the command's done is called once, true. And
// `(kill p)` from a process of the same owner in another group returns #t, and p is killed at its
// group's next drain, with no more step, as the host's kill left its target; pause and resume
// across groups give #t and take effect there.
TEST(Router, PL06_ControlAcrossGroups) {
  std::string host_killed_outcome;
  for (const bool attached : {false, true}) {
    SCOPED_TRACE(attached ? "attached, a worker pumping" : "a thread pumping by hand");
    rt_app a(rt_pool(attached ? 2 : 0));
    if (attached && a.pool().threads() == 0) {
      ADD_FAILURE() << "the pool has no worker";
      continue;
    }
    std::atomic<int> phase{0}, calls{0};
    std::uint64_t steps_at_post = 0;
    rt_node t(a.app, "t", {"docs.t"}, "doc1");
    builtins::register_fn(t.env(), "gate", [&](std::span<const value_t>) -> value_t {
      if (calls.fetch_add(1) + 1 == 50) {
        const auto i = t.sched().get_process_info(t.sched().current_pid());
        steps_at_post = i ? i->step_count : 0;
        phase.store(1);
        rt_wait_for([&] { return phase.load() == 2; });
      }
      return nil_value();
    });
    const int p = t.submit(rt_loop("gate"));
    std::atomic<bool> stop{false};
    std::thread pumper;
    if (attached)
      a.pool().attach(*t.group());
    else
      pumper = std::thread([&] {
        const auto t0 = rt_clock::now();
        while (!stop.load() && !t.finished(p) && rt_since(t0) < kRtCeiling)
          t.pump(100);
      });
    const bool reached = rt_wait_for([&] { return phase.load() == 1; });
    EXPECT_TRUE(reached) << "the target never reached its 50th call";
    std::atomic<int> done_calls{0};
    std::atomic<bool> done_value{false};
    control_cmd cmd;
    cmd.what = control_cmd::kind::kill;
    cmd.done = [&](bool ok) {
      done_value.store(ok);
      done_calls.fetch_add(1);
    };
    const bool posted = a.pool().post_control(p, std::move(cmd));
    phase.store(2);
    EXPECT_TRUE(posted) << "post_control refused a live pid";
    if (attached) {
      const auto t0 = rt_clock::now();
      bool ended = false;
      while (posted && !ended && rt_since(t0) < kRtCeiling) {
        if (!a.pool().pump_host(kRtInf))
          a.pool().wait_for_work(0.01);
        a.pool().with_group(*t.group(), [&] { ended = t.finished(p); });
      }
      a.pool().detach(*t.group());
    } else {
      if (!posted)
        stop.store(true);
      pumper.join();
    }
    if (!posted)
      continue;
    EXPECT_EQ(t.state(p), "killed");
    EXPECT_LE(t.steps_of(p), steps_at_post + 1) << "more than one step after the post";
    EXPECT_EQ(calls.load(), 50) << "the target called its native again after the post";
    EXPECT_EQ(done_calls.load(), 1);
    EXPECT_TRUE(done_value.load());
    host_killed_outcome = t.outcome(p);
  }

  // A program's kill, pause and resume of a pid in another group of its owner.
  rt_app a;
  rt_node ta(a.app, "a", {"docs.a"}, "doc1"), tb(a.app, "b", {"docs.b"}, "doc1");
  const int p = ta.submit(rt_loop());
  const int p3 = ta.submit(rt_loop());
  ta.pump(200);
  const int ctl =
      tb.submit("(str-concat (if (kill " + std::to_string(p) +
                ") \"yes\" \"no\") \" \" (if (pause " + std::to_string(p3) + ") \"yes\" \"no\"))");
  tb.pump();
  EXPECT_EQ(tb.outcome(ctl), "yes yes") << "kill and pause across groups";
  EXPECT_TRUE(ta.posted()) << "nothing was posted to the target's group";
  const std::uint64_t before = ta.steps_of(p);
  ta.pump(1);
  EXPECT_EQ(ta.state(p), "killed");
  EXPECT_LE(ta.steps_of(p), before + 1);
  if (!host_killed_outcome.empty())
    EXPECT_EQ(ta.outcome(p), host_killed_outcome) << "not the host's kill's result";
  EXPECT_EQ(ta.state(p3), "paused");
  const std::uint64_t paused_at = ta.steps_of(p3);
  ta.pump(200);
  EXPECT_EQ(ta.steps_of(p3), paused_at) << "a paused process stepped";
  const int res = tb.submit("(if (resume " + std::to_string(p3) + ") \"yes\" \"no\")");
  tb.pump();
  EXPECT_EQ(tb.outcome(res), "yes");
  ta.pump(200);
  EXPECT_GT(ta.steps_of(p3), paused_at) << "resumed across groups, but it did not step";
}

// PL-7 (S2-Q7, S2-Q8): a program cannot reach another owner's pid. Across groups, a doc2 process's
// kill, pause and resume of a doc1 pid give #f and post nothing, and so do an unowned process's
// (owner "" has no rights across groups); the target runs on. In group 0, a doc2 process cannot
// kill or pause a doc1 process, nor see it in ps or inspect; doc1's own process and an unowned
// one still can (the local rule).
TEST(Router, PL07_AnotherOwnersPid) {
  rt_app a;
  rt_node ta(a.app, "a", {"docs.a"}, "doc1"), tb(a.app, "b", {"docs.b"}, "doc2"),
      tc(a.app, "c", {"docs.c"}, "");
  const int p = ta.submit(rt_loop());
  ta.pump(100);
  const std::string pid = std::to_string(p);
  const std::string all_three = "(str-concat (if (kill " + pid +
                                ") \"yes\" \"no\") \" \" (if (pause " + pid +
                                ") \"yes\" \"no\") \" \" (if (resume " + pid + ") \"yes\" \"no\"))";
  const int other = tb.submit(all_three);
  const int unowned = tc.submit(all_three);
  tb.pump();
  tc.pump();
  EXPECT_EQ(tb.outcome(other), "no no no") << "another owner";
  EXPECT_EQ(tc.outcome(unowned), "no no no") << "an unowned caller";
  EXPECT_FALSE(ta.posted()) << "something was posted to the target's group";
  const std::uint64_t before = ta.steps_of(p);
  ta.pump(100);
  EXPECT_EQ(ta.state(p), "ready");
  EXPECT_GT(ta.steps_of(p), before) << "the target stopped";

  // Group 0: two documents' processes and an unowned one.
  rt_node g0(a.app);
  const int q1 = g0.submit(rt_loop(), "", "doc1");
  const int q1b = g0.submit(rt_loop(), "", "doc1");
  g0.pump(100);
  const std::string q = std::to_string(q1);
  const int nosy =
      g0.submit("(begin (set listed \"unlisted\") (for row (ps) (if (= (get-attr row \"pid\") " +
                    q + ") (set listed \"listed\"))) (str-concat (if (kill " + q +
                    ") \"yes\" \"no\") \" \" (if (pause " + q +
                    ") \"yes\" \"no\") \" \" (if (is-null (inspect " + q +
                    ")) \"hidden\" \"seen\") \" \" listed))",
                "", "doc2");
  g0.pump();
  EXPECT_EQ(g0.outcome(nosy), "no no hidden unlisted") << "another document's process in group 0";
  EXPECT_EQ(g0.state(q1), "ready") << "another owner's kill or pause took effect";
  const int own = g0.submit("(if (kill " + q + ") \"yes\" \"no\")", "", "doc1");
  const int anyone = g0.submit("(if (kill " + std::to_string(q1b) + ") \"yes\" \"no\")", "", "");
  g0.pump();
  EXPECT_EQ(g0.outcome(own), "yes") << "the owner's own process";
  EXPECT_EQ(g0.outcome(anyone), "yes") << "an unowned process";
  EXPECT_EQ(g0.state(q1), "killed");
  EXPECT_EQ(g0.state(q1b), "killed");
}

namespace {

// PL-8's world: 4 groups (owner "other") each running two processes of owner "doc" and one of
// "other", and group 0 one of each. A "doc" process calls (touch-doc n), which reads the object
// its context points at (`context`, which the host frees once kill_owner has returned) unless
// `freed` is set, when it counts a violation; an "other" process calls (touch-other n), which
// touches nothing of the host's. Counts per process.
struct pl08_world {
  static constexpr int kGroups = 4;
  rt_app a;
  std::unique_ptr<std::atomic<std::int64_t>> context =
      std::make_unique<std::atomic<std::int64_t>>(0);
  std::atomic<std::int64_t> *context_raw = context.get();
  std::atomic<bool> freed{false};
  std::atomic<int> violations{0};
  std::vector<std::unique_ptr<std::atomic<std::int64_t>>> touches;
  // After `touches` and `context`, so every process goes first.
  std::unique_ptr<rt_node> g0;
  std::vector<std::unique_ptr<rt_node>> groups;
  struct proc {
    rt_node *node;
    int pid;
    bool doc;
    int tag;
  };
  std::vector<proc> procs;

  explicit pl08_world(unsigned threads) : a(rt_pool(threads)) {
    g0 = std::make_unique<rt_node>(a.app);
    for (int k = 0; k < kGroups; ++k)
      groups.push_back(std::make_unique<rt_node>(
          a.app, "pl8g" + std::to_string(k),
          std::vector<std::string>{"docs.pl8g" + std::to_string(k)}, "other"));
    add_natives(*g0);
    for (auto &g : groups)
      add_natives(*g);
    add(*g0, true);
    add(*g0, false);
    for (auto &g : groups) {
      add(*g, true);
      add(*g, true);
      add(*g, false);
    }
  }
  void add_natives(rt_node &n) {
    builtins::register_fn(n.env(), "touch-doc", [this](std::span<const value_t> args) -> value_t {
      if (freed.load(std::memory_order_acquire))
        violations.fetch_add(1);
      else
        context_raw->fetch_add(1);
      touches[std::get<std::int64_t>(args[0].v)]->fetch_add(1);
      return nil_value();
    });
    builtins::register_fn(n.env(), "touch-other", [this](std::span<const value_t> args) -> value_t {
      touches[std::get<std::int64_t>(args[0].v)]->fetch_add(1);
      return nil_value();
    });
  }
  void add(rt_node &n, bool doc) {
    const int tag = static_cast<int>(touches.size());
    touches.push_back(std::make_unique<std::atomic<std::int64_t>>(0));
    const std::string fn = (doc ? "touch-doc " : "touch-other ") + std::to_string(tag);
    procs.push_back({&n, n.submit(rt_loop(fn), "", doc ? "doc" : "other"), doc, tag});
  }
  std::vector<exec_group *> exec_groups() {
    std::vector<exec_group *> gs;
    for (auto &g : groups)
      gs.push_back(g->group());
    return gs;
  }
  bool every_process_touched(std::int64_t at_least) {
    return std::all_of(procs.begin(), procs.end(),
                       [&](const proc &p) { return touches[p.tag]->load() >= at_least; });
  }
  void pump_group0() { g0->pump(200); }
};

} // namespace

// PL-8 (td 4.5; S2-Q8): exec_pool::kill_owner("doc") with the owner's processes in 4 groups and
// group 0, then the host frees what their contexts point at. Every group acknowledged first: when
// kill_owner returns, each "doc" process is killed (its group drained inline, or waited for), so
// none touches the freed object after (no violation; ASan in CI sees no use after free); the
// "other" processes run on. Fork-join with nothing pumping the groups, fork-join with another
// thread pumping them meanwhile (pump_all frames), and continuous (attached, workers pumping);
// group 0 has no pump owner, so its ingress is drained inline. At threads 1 and 2.
TEST(Router, PL08_KillOwnerIsAcknowledged) {
  enum class mode { idle, pumped_elsewhere, continuous };
  for (const mode md : {mode::idle, mode::pumped_elsewhere, mode::continuous}) {
    for (const unsigned threads : {1u, 2u}) {
      const char *name = md == mode::idle               ? "fork-join, idle"
                         : md == mode::pumped_elsewhere ? "fork-join, pumped elsewhere"
                                                        : "continuous";
      SCOPED_TRACE(std::string(name) + " at threads " + std::to_string(threads));
      pl08_world w(threads);
      std::vector<exec_group *> gs = w.exec_groups();
      // Warm up: every process has touched.
      const auto t0 = rt_clock::now();
      if (md == mode::continuous)
        for (exec_group *g : gs)
          w.a.pool().attach(*g);
      while (!w.every_process_touched(1) && rt_since(t0) < kRtCeiling) {
        w.pump_group0();
        if (md == mode::continuous) {
          if (!w.a.pool().pump_host(0.001))
            w.a.pool().wait_for_work(0.001);
        } else {
          w.a.pool().pump_all(gs, {200, kRtInf}, kRtNoDeadline);
        }
      }
      ASSERT_TRUE(w.every_process_touched(1)) << "the processes never started";
      std::atomic<bool> stop{false};
      std::atomic<int> frames{0};
      std::thread elsewhere;
      if (md == mode::pumped_elsewhere) {
        elsewhere = std::thread([&] {
          while (!stop.load()) {
            w.a.pool().pump_all(gs, {200, kRtInf}, kRtNoDeadline);
            frames.fetch_add(1);
          }
        });
        rt_wait_for([&] { return frames.load() >= 2; });
      }
      bool returned = false;
      try {
        w.a.pool().kill_owner("doc");
        returned = true;
      } catch (const std::exception &e) {
        ADD_FAILURE() << "kill_owner threw: " << e.what();
      }
      if (returned) {
        // The host frees what the "doc" processes' contexts point at.
        w.freed.store(true, std::memory_order_release);
        w.context.reset();
      }
      // The rest run on a while: each "other" process touches 50 more times.
      std::vector<std::int64_t> at;
      for (const auto &p : w.procs)
        at.push_back(w.touches[p.tag]->load());
      const auto more = [&] {
        for (std::size_t i = 0; i < w.procs.size(); ++i)
          if (!w.procs[i].doc && w.touches[w.procs[i].tag]->load() < at[i] + 50)
            return false;
        return true;
      };
      const auto t1 = rt_clock::now();
      while (!more() && rt_since(t1) < kRtCeiling) {
        w.pump_group0();
        if (md == mode::continuous) {
          if (!w.a.pool().pump_host(0.001))
            w.a.pool().wait_for_work(0.001);
        } else if (md == mode::idle) {
          w.a.pool().pump_all(gs, {200, kRtInf}, kRtNoDeadline);
        } else {
          std::this_thread::yield();
        }
      }
      stop.store(true);
      if (elsewhere.joinable())
        elsewhere.join();
      if (md == mode::continuous)
        for (exec_group *g : gs)
          w.a.pool().detach(*g);
      EXPECT_TRUE(more()) << "an \"other\" process stopped";
      EXPECT_EQ(w.violations.load(), 0) << "a \"doc\" process ran after kill_owner returned";
      for (std::size_t i = 0; i < w.procs.size(); ++i) {
        const auto &p = w.procs[i];
        if (p.doc && returned)
          EXPECT_EQ(p.node->state(p.pid), "killed") << p.node->name() << " pid " << p.pid;
        else if (!p.doc)
          EXPECT_FALSE(p.node->finished(p.pid)) << p.node->name() << " pid " << p.pid;
      }
    }
  }
}

// KO-3 (S2-Q8): a group destroyed while kill_owner waits on it. Its one "doc" process is stopped in
// a native on a worker (pool pump_steps 1, so that pump ends with that step); kill_owner, on
// another thread, posts its command and waits; the group's attaching thread begins its teardown
// (detaching set) and only then is the native let go: the pump ends without draining the command,
// the teardown refuses it (the destructor's done(false)), and the wait ends, refused, not hung.
// The teardown hook sees the process not yet killed, so the command was never applied.
TEST(Router, KO03_KillOwnerSurvivesADyingGroup) {
  for (const unsigned threads : {1u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    cvc::pool_options po = rt_pool(threads);
    po.pump_steps = 1;
    rt_app a(po);
    if (a.pool().threads() == 0) {
      ADD_FAILURE() << "the pool has no worker";
      return;
    }
    std::atomic<int> phase{0}; // 1: in the native; 2: let go
    std::atomic<bool> destroy{false}, destroyed{false}, ko_done{false};
    std::string status_at_teardown;
    rt_node *victim = nullptr;
    std::atomic<rt_node *> victim_ready{nullptr};
    // The group's attaching thread: makes it, attaches it, services its host queue, destroys it.
    std::thread owner([&] {
      std::unique_ptr<rt_node> g;
      int pid = -1;
      g = std::make_unique<rt_node>(a.app, "ko3", std::vector<std::string>{"docs.ko3"}, "doc",
                                    [&](exec_group::options &o) {
                                      o.teardown_hook_for_test = [&](exec_group &grp) {
                                        status_at_teardown = rt_state(grp.sched(), pid);
                                      };
                                    });
      builtins::register_fn(g->env(), "gate", [&](std::span<const value_t>) -> value_t {
        if (phase.load() == 0) {
          phase.store(1);
          rt_wait_for([&] { return phase.load() == 2; });
        }
        return nil_value();
      });
      pid = g->submit(rt_loop("gate"));
      a.pool().attach(*g->group());
      victim_ready.store(g.get());
      const auto t0 = rt_clock::now();
      while (!destroy.load() && rt_since(t0) < kRtCeiling)
        a.pool().wait_for_work(0.005);
      g.reset(); // attached: the teardown detaches it first
      destroyed.store(true);
    });
    const bool started =
        rt_wait_for([&] { return phase.load() == 1 && victim_ready.load() != nullptr; });
    EXPECT_TRUE(started) << "the process never reached its native";
    victim = victim_ready.load();
    // Read before the teardown begins: rt_node's group pointer is cleared as it goes, while the
    // group itself lives until its teardown has finished, which waits for the native.
    exec_group *const vg = victim ? victim->group() : nullptr;
    async_scheduler *const vs = victim ? &victim->sched() : nullptr;
    std::thread killer([&] {
      try {
        a.pool().kill_owner("doc");
      } catch (const std::exception &e) {
        ADD_FAILURE() << "kill_owner threw: " << e.what();
      }
      ko_done.store(true);
    });
    const bool posted =
        started &&
        rt_wait_for([&] { return vs->has_pending_control() || vs->has_pending_ingress(); },
                    kRtCeiling, [&] { return ko_done.load(); });
    EXPECT_TRUE(posted) << "kill_owner posted nothing to the group";
    destroy.store(true);
    if (vg)
      rt_wait_for(
          [&] { return (vg->pool_link().state.load() & detail::group_pool_link::detaching) != 0; });
    phase.store(2);
    const bool ended = rt_wait_for([&] { return ko_done.load(); });
    if (!ended) {
      std::fprintf(stderr, "KO-3: kill_owner is still waiting on a destroyed group (hung)\n");
      std::abort();
    }
    killer.join();
    owner.join();
    EXPECT_TRUE(destroyed.load());
    if (posted)
      EXPECT_NE(status_at_teardown, "killed") << "the command was applied before the teardown";
  }
}

namespace {

// RT-1's programs: a ping-pong of 20 rounds, a broadcast to two receivers, msg-pending, and
// receivers of two host posts.
std::vector<std::string> rt01_programs() {
  return {
      "(begin (set n 0) (while (< n 20) (begin (set m (msg-recv \"rt1.ping\")) (msg-send "
      "\"rt1.pong\" (get-attr m \"payload\")) (set n (+ n 1)))) n)",
      "(begin (set n 0) (set last \"\") (while (< n 20) (begin (msg-send \"rt1.ping\" (str n)) "
      "(set last (get-attr (msg-recv \"rt1.pong\") \"payload\")) (set n (+ n 1)))) last)",
      rt_recv("rt1.bc"),
      rt_recv("rt1.bc"),
      "(begin (for i (range 30) nil) (msg-send \"rt1.bc\" \"all\") \"sent\")",
      "(begin (msg-send \"rt1.q\" \"a\") (msg-send \"rt1.q\" \"b\") (msg-pending \"rt1.q\"))",
      "(begin (set m (msg-recv \"rt1.host\")) m)",
      "(begin (set m (msg-recv \"rt1.host2\")) m)",
  };
}

// A scheduler's processes in pid order: rank, status, steps and outcome.
std::vector<std::string> rt01_record(async_scheduler &sched, const std::vector<int> &pids) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i < pids.size(); ++i) {
    const auto info = sched.get_process_info(pids[i]);
    out.push_back("#" + std::to_string(i) + " " + (info ? to_string(info->status) : "gone") +
                  " steps " + std::to_string(info ? info->step_count : 0) + ": " +
                  rt_outcome(sched, pids[i]));
  }
  return out;
}

// Pump `pump` (one pump of every scheduler involved) until `done`, the pumps' budgets the same in
// every run.
void rt01_drive(const std::function<void()> &pump, const std::function<bool()> &done) {
  for (int round = 0; round < 10000 && !done(); ++round)
    pump();
}

} // namespace

// RT-1 (S2.md hard rule; td 5): with group 0 alone (no pool built, and with a pool), and with a
// group that registers no prefix beside it, the router is off and never consulted
// (exec_router::consulted() stays 0) across msg-send, msg-recv, msg-pending, a broadcast and host
// posts (async_scheduler::post_message, exec_pool::post_message); and the programs' per-process
// results and step counts equal a bare scheduler's (configured as app::exec_scheduler() is: the
// host parser and data defaults, the tree watched), pumped with the same budgets.
TEST(Router, RT01_OneGroupNeverRoutes) {
  constexpr std::uint64_t kBudget = 50;
  // The bare scheduler's record.
  std::vector<std::string> bare_record;
  {
    cvc::app tree_app;
    rt_env e;
    async_scheduler bare;
    bare.set_watch_root(&tree_app.root());
    bare.set_parser_defaults(async_scheduler::host_parser_defaults());
    bare.set_data_defaults(async_scheduler::host_data_defaults());
    e.ictx.sched = &bare;
    e.ictx.proc = make_process();
    e.ictx.proc->pid = 0;
    apply_chroot(e.ictx, tree_app.root(), "");
    register_intrinsics(e.env, &e.ictx);
    std::vector<int> pids;
    for (const std::string &p : rt01_programs()) {
      execute_options o;
      o.env = environment::extend(e.env);
      o.max_time = kRtProcessCeiling;
      pids.push_back(bare.execute(p, o));
    }
    bare.post_message("rt1.host", value_t(std::string("h1")));
    bare.post_message("rt1.host2", value_t(std::string("h2")));
    rt01_drive(
        [&] {
          bare.drain_ingress();
          bare.wake_awaiting();
          bare.sync_run_steps(kBudget, std::nullopt);
        },
        [&] {
          return std::all_of(pids.begin(), pids.end(),
                             [&](int pid) { return rt_finished(bare, pid); });
        });
    bare_record = rt01_record(bare, pids);
    for (const int pid : pids)
      bare.reap(pid);
    e.env.reset();
  }
  ASSERT_EQ(bare_record.size(), rt01_programs().size());

  enum class config { group0_alone, group0_with_pool, group0_and_a_plain_group };
  for (const config cf :
       {config::group0_alone, config::group0_with_pool, config::group0_and_a_plain_group}) {
    const char *name = cf == config::group0_alone       ? "group 0 alone, no pool"
                       : cf == config::group0_with_pool ? "group 0 alone, a pool"
                                                        : "group 0 and a group with no prefix";
    SCOPED_TRACE(name);
    rt_app a(cf == config::group0_alone ? std::nullopt
                                        : std::optional<cvc::pool_options>(rt_pool(0)));
    rt_node g0(a.app);
    std::unique_ptr<rt_node> plain;
    if (cf == config::group0_and_a_plain_group)
      plain = std::make_unique<rt_node>(a.app, "plain", std::vector<std::string>{}, "plain");
    EXPECT_FALSE(a.router().active());
    std::vector<rt_node *> nodes{&g0};
    if (plain)
      nodes.push_back(plain.get());
    std::vector<std::vector<int>> pids(nodes.size());
    for (std::size_t n = 0; n < nodes.size(); ++n) {
      for (const std::string &p : rt01_programs())
        pids[n].push_back(nodes[n]->submit(p));
      EXPECT_TRUE(nodes[n]->sched().post_message("rt1.host", value_t(std::string("h1"))));
      if (cf == config::group0_with_pool && n == 0)
        EXPECT_TRUE(a.pool().post_message("rt1.host2", value_t(std::string("h2"))));
      else
        EXPECT_TRUE(nodes[n]->sched().post_message("rt1.host2", value_t(std::string("h2"))));
    }
    for (std::size_t n = 0; n < nodes.size(); ++n) {
      rt01_drive([&] { nodes[n]->pump(kBudget); },
                 [&] {
                   return std::all_of(pids[n].begin(), pids[n].end(),
                                      [&](int pid) { return nodes[n]->finished(pid); });
                 });
      EXPECT_EQ(rt01_record(nodes[n]->sched(), pids[n]), bare_record) << nodes[n]->name();
    }
    EXPECT_EQ(a.router().consulted(), 0u) << "the router was consulted with one group";
    EXPECT_FALSE(a.router().active());
    if (cf == config::group0_alone)
      EXPECT_EQ(a.app.exec_pool_probe(), nullptr);
  }
}

// RT-3 (S3.md 4, S3d.0): a group that is not an island (exec_group::options::island false) and has
// no prefix homes the keys no prefix covers at group 0, as a group with a prefix does: its send on
// a `/`-global key reaches a waiter in group 0, and its own wait on one is served from group 0. It
// homes no key itself (a document group's prefix stays that group's, and an uncovered key stays
// group 0's), turns the router on while it lives and off when it goes, and its teardown forwards
// what it holds to the keys' homes. An island beside group 0 leaves the router off and never
// consulted, as RT-1 has it; so does a non-island setting on a group with a prefix of its own.
TEST(Router, RT03_NonIslandGroups) {
  rt_app a;
  rt_node g0(a.app);
  {
    rt_node island(a.app, "island", {}, "island");
    EXPECT_FALSE(a.router().active()) << "an island turned the router on";
    EXPECT_FALSE(a.router().has_prefix(island.group()->route()));
  }
  EXPECT_EQ(a.router().consulted(), 0u) << "the router was consulted with no group routed";
  {
    rt_node na(a.app, "na", {}, "na", [](exec_group::options &o) { o.island = false; });
    EXPECT_TRUE(a.router().active()) << "a non-island group left the router off";
    EXPECT_TRUE(a.router().has_prefix(na.group()->route()));
    EXPECT_FALSE(a.router().prefix_registered("")) << "the non-island registered a real prefix";
    EXPECT_TRUE(a.router().home_of("rt3.global").is_group0()) << "the non-island became a home";

    // Its send on a `/` key from its chroot reaches group 0's waiter.
    const int w = g0.submit(rt_recv("rt3.global"));
    g0.pump();
    ASSERT_EQ(g0.state(w), "waiting");
    const int snd = na.submit(rt_send("/rt3.global", "from na"), "docs.na");
    na.pump();
    EXPECT_EQ(na.outcome(snd), "sent");
    EXPECT_TRUE(g0.posted()) << "the send was not posted to group 0";
    g0.pump();
    EXPECT_EQ(g0.outcome(w), "from na");
    EXPECT_EQ(na.sched().total_pending_messages(), 0u) << "queued in the non-island";

    // Its wait on an uncovered key is served from group 0, by a later send there.
    const int r = na.submit(rt_recv("/rt3.back"), "docs.na");
    na.pump();
    ASSERT_EQ(na.state(r), "waiting");
    EXPECT_TRUE(g0.posted()) << "the wait did not subscribe at group 0";
    const int back = g0.submit(rt_send("rt3.back", "from g0"));
    EXPECT_TRUE(rt_settle({&g0, &na}));
    EXPECT_EQ(g0.outcome(back), "sent");
    EXPECT_EQ(na.outcome(r), "from g0");

    // A document group's prefix stays its home: the non-island's send on it goes there.
    rt_node d(a.app, "d", {"docs.d"}, "d");
    const int dw = d.submit(rt_recv("docs.d.k"));
    d.pump();
    const int ds = na.submit(rt_send("docs.d.k", "to d"));
    EXPECT_TRUE(rt_settle({&g0, &na, &d}));
    EXPECT_EQ(na.outcome(ds), "sent");
    EXPECT_EQ(d.outcome(dw), "to d");

    // A host's post into the non-island on an uncovered key (unrouted: the caller chose the group)
    // is forwarded to group 0 at its teardown, as a group with a prefix forwards what it holds.
    ASSERT_TRUE(na.group()->route().post_message("rt3.held", value_t(std::string("held"))));
  }
  EXPECT_FALSE(a.router().active()) << "the router stayed on after the non-island went";
  g0.pump();
  EXPECT_EQ(g0.sched().pending_message_count("rt3.held"), 1u)
      << "the non-island's teardown did not forward what it held to group 0";

  // A non-island setting on a group with a prefix: it is the home of its prefix, as before.
  {
    rt_node p(a.app, "p", {"docs.p"}, "p", [](exec_group::options &o) { o.island = false; });
    EXPECT_TRUE(a.router().active());
    EXPECT_EQ(a.router().home_of("docs.p.k"), p.group()->route());
    EXPECT_TRUE(a.router().home_of("rt3.other").is_group0());
  }
  EXPECT_FALSE(a.router().active());
}

// DT-3 (td 8.9; S2.md 4): MS-12's cells in deterministic mode against threaded mode (each step a
// pump_all of one group on any of the pool's threads, each pump moved to another thread than the
// last; settling pumps them all at once): the same outcomes, at threads 1, 2 and 4.
TEST(Router, DT03_DeterministicEqualsThreaded) {
  std::vector<std::string> misses;
  for (const ms12_column &column : kMs12Columns) {
    for (const rt_layout &layout : kRtLayouts) {
      const std::vector<std::string> det =
          ms12_run(column, layout, rt_driver::deterministic, 0, misses);
      for (const unsigned threads : rt_thread_counts()) {
        const std::vector<std::string> thr =
            ms12_run(column, layout, rt_driver::threaded, threads, misses);
        EXPECT_EQ(thr, det) << column.name << ", " << layout.name << ", threads " << threads << ":"
                            << rt_join(thr) << "\n against deterministic mode's:" << rt_join(det);
      }
    }
  }
  EXPECT_TRUE(misses.empty()) << rt_join(misses);
}

namespace {

// DT-4's run: 8 groups in deterministic continuous mode (attached; pump_host one pass a call, in
// creation order, 50 steps a pump), each sending `rounds` messages to each of the 7 others' keys
// and receiving its own: what each group received, in order.
std::vector<std::vector<std::string>> dt04_run(int rounds) {
  constexpr int kGroups = 8;
  cvc::pool_options po = rt_pool(0, true);
  po.pump_steps = 50;
  rt_app a(po);
  std::vector<std::vector<std::string>> got(kGroups);
  std::atomic<int> count{0};
  std::vector<std::unique_ptr<rt_node>> nodes;
  for (int i = 0; i < kGroups; ++i) {
    const std::string name = "dt4g" + std::to_string(i);
    nodes.push_back(
        std::make_unique<rt_node>(a.app, name, std::vector<std::string>{"docs." + name}, name));
    builtins::register_fn(nodes[i]->env(), "rec",
                          [&got, &count, i](std::span<const value_t> args) -> value_t {
                            got[i].push_back(std::get<std::string>(args[0].v));
                            count.fetch_add(1);
                            return nil_value();
                          });
  }
  const int each = (kGroups - 1) * rounds;
  for (int i = 0; i < kGroups; ++i) {
    nodes[i]->submit("(begin (set n 0) (while (< n " + std::to_string(each) + ") (begin (rec " +
                     rt_recv("docs.dt4g" + std::to_string(i) + ".in") + ") (set n (+ n 1)))) n)");
    std::string sends;
    for (int r = 0; r < rounds; ++r)
      for (int j = 0; j < kGroups; ++j)
        if (j != i)
          sends += " (msg-send \"docs.dt4g" + std::to_string(j) + ".in\" \"" + std::to_string(i) +
                   ":" + std::to_string(r) + "\") (for k (range " +
                   std::to_string((i + j + r) % 5) + ") nil)";
    nodes[i]->submit("(begin" + sends + " \"sent\")");
  }
  for (auto &n : nodes)
    a.pool().attach(*n->group());
  const int total = kGroups * each;
  int idle = 0;
  const auto t0 = rt_clock::now();
  while (count.load() < total && idle < 50 && rt_since(t0) < kRtCeiling) {
    if (a.pool().pump_host(kRtInf))
      idle = 0;
    else if (!a.pool().wait_for_work(0.01))
      ++idle;
  }
  for (auto &n : nodes)
    a.pool().detach(*n->group());
  return got;
}

} // namespace

// DT-4 (td 8.9's DT-1, its cross-group half): deterministic continuous mode, two runs of 8 groups
// exchanging messages: every group receives all 7 x rounds messages sent to it, in an order that is
// identical in both runs.
TEST(Router, DT04_CrossGroupOrderRepeats) {
  const int rounds = rt_scaled(20, 10, 5);
  const std::vector<std::vector<std::string>> first = dt04_run(rounds), second = dt04_run(rounds);
  for (std::size_t i = 0; i < first.size(); ++i) {
    EXPECT_EQ(first[i].size(), static_cast<std::size_t>(7 * rounds)) << "group dt4g" << i;
    EXPECT_EQ(first[i], second[i]) << "group dt4g" << i << "'s delivery order differs between runs";
  }
}

// --- C's unit tests (S2b.2, S2b.3, S2b.5) ---
// The directory, published info, the owner rule and pool.kill_owner. The directory's writes at
// create and reap and the publish at each run loop's end are R's calls in async_scheduler.cpp: a
// case that needs one says so and is skipped until they are in.

#include <atomic>
#include <chrono>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/process_table.h>
#include <cvc/state/state_exec/scheduler.h>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

namespace c_tests {

namespace se = cvc::state_exec;
using clock_type = std::chrono::steady_clock;

constexpr double kNoTime = std::numeric_limits<double>::infinity();
constexpr se::pump_budget kRun{100000, kNoTime}; // steps only (S2.md section 4's oracles)
constexpr const char *kWaits = "(begin (msg-recv \"never\") 1)";
constexpr const char *kSpins = "(begin (set i 0) (while #t (set i (+ i 1))))";

void quiet_rates(cvc::app &app) {
  app.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
}

// Programs with the intrinsics on `sched`, chrooted at `name` on the app's tree. The scheduler's
// owner (a group) goes first, then the environment and the context its natives point at.
struct programs {
  se::intrinsics_context ictx;
  se::environment_ptr env = se::environment::extend(se::builtins::make_default_environment());
  programs(cvc::app &app, se::scheduler_base &sched, const std::string &name) {
    ictx.sched = &sched;
    ictx.proc = se::make_process();
    ictx.proc->pid = 0;
    se::apply_chroot(ictx, app.root(), name);
    se::register_intrinsics(env, &ictx);
  }
  se::execute_options opts(const std::string &owner) const {
    se::execute_options eo;
    eo.env = se::environment::extend(env);
    eo.owner = owner;
    return eo;
  }
};

// An exec_group of `app` with its programs (the group, a base made first, goes first too).
struct group_holder {
  std::unique_ptr<se::exec_group> group;
};
struct group_world : group_holder, programs {
  group_world(cvc::app &app, const std::string &name,
              const std::function<void(se::exec_group::options &)> &tweak = {})
      : group_holder{make(app, name, tweak)}, programs(app, group->sched(), name) {}
  ~group_world() { group.reset(); }
  se::exec_group &g() { return *group; }
  se::async_scheduler &sched() { return group->sched(); }
  int submit(const std::string &src, const std::string &owner) {
    return group->execute(src, opts(owner));
  }

private:
  static std::unique_ptr<se::exec_group>
  make(cvc::app &app, const std::string &name,
       const std::function<void(se::exec_group::options &)> &tweak) {
    se::exec_group::options o;
    o.name = name;
    o.app = &app;
    if (tweak)
      tweak(o);
    return std::make_unique<se::exec_group>(std::move(o));
  }
};

// Group 0 (app.exec_scheduler()) with its programs, pumped as exec_pump_frame pumps it.
struct group0_world : programs {
  explicit group0_world(cvc::app &app) : programs(app, app.exec_scheduler(), "g0"), app(app) {}
  cvc::app &app;
  se::async_scheduler &sched() { return app.exec_scheduler(); }
  int submit(const std::string &src, const std::string &owner) {
    return sched().execute(src, opts(owner));
  }
  void pump() {
    se::async_scheduler::pump_owner_scope token(sched());
    sched().drain_ingress();
    sched().wake_awaiting();
    sched().sync_run_steps(kRun.steps, std::nullopt);
  }
};

// R's directory write at execute (S2b.4) when it is in, else the entry it would make.
void listed(cvc::app &app, int pid, const se::group_ref &group, const std::string &owner) {
  se::exec_directory &d = app.exec_router().directory();
  if (!d.find(pid))
    d.add(pid, group, owner);
}

se::process_status status_of(se::async_scheduler &s, int pid) {
  const auto info = s.get_process_info(pid);
  return info ? info->status : se::process_status::terminated;
}

template <class Sched> std::string result_of(Sched &s, int pid) {
  const auto info = s.get_process_info(pid);
  if (!info || info->status != se::process_status::terminated)
    return "<" + std::string(info ? se::to_string(info->status) : "gone") + ">";
  const std::optional<se::value_t> r = s.get_result(pid);
  if (!r)
    return "<none>";
  if (const auto *text = std::get_if<std::string>(&r->v))
    return *text;
  return se::to_string(*r);
}

// --- S2b.2 the directory ---

TEST(ExecDirectory, AddFindRemoveAndGroupsOfAnOwner) {
  cvc::app app;
  group_world a(app, "a"), b(app, "b");
  const se::group_ref zero = app.exec_scheduler().route_self();
  ASSERT_TRUE(zero);
  se::exec_directory d;
  EXPECT_EQ(d.size(), 0u);
  // 300 pids over the three groups and two owners and none, in every shard.
  for (int pid = 1000; pid < 1300; ++pid) {
    const se::group_ref &g = pid % 3 == 0 ? b.g().route() : pid % 3 == 1 ? a.g().route() : zero;
    d.add(pid, g, pid % 2 == 0 ? "X" : pid % 5 == 0 ? "" : "Y");
  }
  EXPECT_EQ(d.size(), 300u);
  const std::optional<se::directory_entry> e = d.find(1002), f = d.find(1003);
  ASSERT_TRUE(e.has_value());
  ASSERT_TRUE(f.has_value());
  EXPECT_EQ(e->pid, 1002);
  EXPECT_EQ(e->group, b.g().route());
  EXPECT_EQ(e->owner, "X");
  EXPECT_EQ(f->group, a.g().route());
  EXPECT_EQ(f->owner, "Y");
  EXPECT_FALSE(d.find(999).has_value());
  // Each group once, in group id order: group 0 first, then a and b as they were made.
  const std::vector<se::group_ref> x = d.groups_of("X");
  ASSERT_EQ(x.size(), 3u);
  EXPECT_TRUE(x[0].is_group0());
  EXPECT_EQ(x[1], a.g().route());
  EXPECT_EQ(x[2], b.g().route());
  EXPECT_TRUE(d.groups_of("nobody").empty());
  // Removing every pid of group a's: X's groups are 0 and b now.
  for (int pid = 1000; pid < 1300; ++pid)
    if (pid % 3 == 1)
      d.remove(pid);
  d.remove(999); // unknown: nothing
  EXPECT_EQ(d.size(), 200u);
  EXPECT_FALSE(d.find(1003).has_value());
  EXPECT_TRUE(d.find(1002).has_value());
  const std::vector<se::group_ref> left = d.groups_of("X");
  ASSERT_EQ(left.size(), 2u);
  EXPECT_TRUE(left[0].is_group0());
  EXPECT_EQ(left[1], b.g().route());
}

// Threads adding, finding and removing disjoint pids at once (the shards' mutexes; TSan reads it).
TEST(ExecDirectory, ThreadsShareTheShards) {
  cvc::app app;
  group_world a(app, "a");
  se::exec_directory d;
  constexpr int kThreads = 4, kEach = 2000;
  std::vector<std::thread> threads;
  std::atomic<int> missing{0};
  for (int t = 0; t < kThreads; ++t)
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) {
        const int pid = t * kEach + i + 1;
        d.add(pid, a.g().route(), "T" + std::to_string(t));
        if (!d.find(pid))
          ++missing;
        if (i % 2 == 0)
          d.remove(pid);
      }
    });
  for (std::thread &t : threads)
    t.join();
  EXPECT_EQ(missing.load(), 0);
  EXPECT_EQ(d.size(), static_cast<std::size_t>(kThreads * kEach / 2));
  EXPECT_EQ(d.groups_of("T2").size(), 1u);
}

// A pid is in the directory from its creation (execute, fork) to its reap, so one made since its
// group's last publish is found (S2-Q8). Needs R's writes at create and reap.
TEST(ExecDirectory, APidIsFoundBetweenItsCreationAndItsGroupsFirstPublish) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a");
  const int pid = a.submit(kWaits, "X");
  const std::optional<se::directory_entry> e = app.exec_router().directory().find(pid);
  if (!e)
    GTEST_SKIP() << "the directory's write at execute is R's call (S2b.4), not in this build";
  EXPECT_EQ(e->group, a.g().route());
  EXPECT_EQ(e->owner, "X");
  EXPECT_EQ(a.sched().published().publishes, 0u) << "found before any publish";
  EXPECT_FALSE(app.exec_router().info(pid).has_value()) << "no row before the first publish";
  // A fork's child, from the host before any step, is listed too, with its parent's owner.
  const int child = a.sched().fork(pid);
  ASSERT_GE(child, 0);
  const std::optional<se::directory_entry> c = app.exec_router().directory().find(child);
  ASSERT_TRUE(c.has_value());
  EXPECT_EQ(c->owner, "X");
  // Reaped, both leave it.
  a.g().pump(kRun);
  EXPECT_TRUE(a.sched().kill(pid));
  // A child forked before its parent's first step ends at its own first step (R found it done:
  // terminated, 0 steps), so the kill may find nothing to kill; the reap is what this checks.
  a.sched().kill(child);
  EXPECT_TRUE(a.sched().reap(pid));
  EXPECT_TRUE(a.sched().reap(child));
  EXPECT_FALSE(app.exec_router().directory().find(pid).has_value());
  EXPECT_FALSE(app.exec_router().directory().find(child).has_value());
}

// --- S2b.3 published info ---

// process_table::generation() moves at every insert, erase, status change and priority change,
// and not between ready and running (no index changes then, and a publish never sees running).
TEST(PublishedInfo, TheGenerationMovesWhereARowWouldChange) {
  se::detail::process_table table;
  std::uint64_t g = table.generation();
  const auto moved = [&] {
    const bool m = table.generation() != g;
    g = table.generation();
    return m;
  };
  se::process_ptr p = se::make_process();
  p->pid = 1;
  se::process &proc = *table.insert(std::move(p));
  EXPECT_TRUE(moved()) << "insert";
  table.set_status(proc, se::process_status::running);
  EXPECT_FALSE(moved()) << "ready -> running";
  table.set_status(proc, se::process_status::ready);
  EXPECT_FALSE(moved()) << "running -> ready";
  proc.recv_path = std::string("k");
  table.set_status(proc, se::process_status::waiting);
  EXPECT_TRUE(moved()) << "a park";
  proc.recv_path.reset();
  table.set_status(proc, se::process_status::ready);
  EXPECT_TRUE(moved()) << "a wake";
  proc.priority = 5;
  table.update(proc);
  EXPECT_TRUE(moved()) << "a priority change";
  table.set_status(proc, se::process_status::killed);
  EXPECT_TRUE(moved()) << "an end";
  EXPECT_TRUE(table.erase(1));
  EXPECT_TRUE(moved()) << "an erase";
  EXPECT_FALSE(table.erase(1));
  EXPECT_FALSE(moved()) << "nothing erased";
  EXPECT_TRUE(table.check());
}

// A row is make_info's process, field for field, and the summary the run loop's. Needs R's call.
TEST(PublishedInfo, ARowIsTheProcessAsMakeInfoReadsIt) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a");
  const int waiter = a.submit("(with-lock \"k\" (msg-recv \"in\"))", "X");
  const int spinner = a.submit(kSpins, "X");
  a.g().pump(se::pump_budget{500, kNoTime});
  if (a.sched().published().publishes == 0)
    GTEST_SKIP() << "the publish at the run loop's end is R's call (S2b.4), not in this build";
  ASSERT_EQ(status_of(a.sched(), waiter), se::process_status::waiting);
  const std::optional<se::published_process> row = a.sched().published_info(waiter);
  const std::optional<se::process_info> info = a.sched().get_process_info(waiter);
  ASSERT_TRUE(row.has_value());
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(row->pid, waiter);
  EXPECT_EQ(row->name, info->name);
  EXPECT_EQ(row->owner, "X");
  EXPECT_EQ(row->uid, info->uid);
  EXPECT_EQ(row->scope, info->scope);
  EXPECT_EQ(row->parent_pid, info->parent_pid);
  EXPECT_EQ(row->status, se::process_status::waiting);
  EXPECT_EQ(row->base_priority, info->priority);
  EXPECT_EQ(row->effective_priority, info->effective_priority);
  EXPECT_EQ(row->floor, info->priority_floor);
  EXPECT_EQ(row->locks_held, std::vector<std::string>{"/a.k"});
  EXPECT_EQ(info->locks_held, 1u);
  EXPECT_EQ(row->waits_on, info->waiting_on.value_or(""));
  EXPECT_EQ(row->waits_on, "msg " + se::resolve_channel_key("a", "in"));
  EXPECT_EQ(row->steps, info->step_count);
  // Every row in pid order; the summary from the table (no notifier: a fork-join group).
  const std::vector<se::published_process> rows = a.sched().published_rows();
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0].pid, waiter);
  EXPECT_EQ(rows[1].pid, spinner);
  const se::async_scheduler::published_summary s = a.sched().published();
  EXPECT_TRUE(s.runnable);
  EXPECT_EQ(s.best_runnable, std::optional<int>(0));
  EXPECT_EQ(s.processes, 2);
  EXPECT_EQ(s.next_deadline, clock_type::time_point::max());
  // The router's and the pool's reads: the directory's group, its published row.
  listed(app, waiter, a.g().route(), "X");
  const std::optional<se::published_process> via = app.exec_pool().info(waiter);
  ASSERT_TRUE(via.has_value());
  EXPECT_EQ(via->status, se::process_status::waiting);
  EXPECT_FALSE(app.exec_pool().info(999999).has_value());
  EXPECT_TRUE(a.sched().kill(spinner));
  EXPECT_TRUE(a.sched().kill(waiter));
}

// A hold taken or dropped without a wait moves no status, so not the table's generation: the
// publish compares the lock mirrors with its rows. Needs R's call.
TEST(PublishedInfo, AHoldTakenOrDroppedWithoutAWaitIsPublished) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a");
  // Counts to 200, holds k while it counts to 400, then spins.
  const int pid = a.submit("(begin (set i 0) (while (< i 200) (set i (+ i 1)))"
                           " (with-lock \"k\" (while (< i 400) (set i (+ i 1))))"
                           " (while #t (set i (+ i 1))))",
                           "");
  const auto row = [&] { return a.sched().published_info(pid); };
  const auto held = [&] {
    const auto info = a.sched().get_process_info(pid);
    return info ? info->locks_held : std::size_t(0);
  };
  a.g().pump(se::pump_budget{20, kNoTime});
  if (a.sched().published().publishes == 0)
    GTEST_SKIP() << "the publish at the run loop's end is R's call (S2b.4), not in this build";
  ASSERT_TRUE(row().has_value());
  ASSERT_EQ(held(), 0u);
  EXPECT_TRUE(row()->locks_held.empty());
  // Pump in small steps to the hold, then past it: each publish shows what the mirror has.
  bool saw_hold = false, saw_release = false;
  for (int n = 0; n < 2000 && !saw_release; ++n) {
    a.g().pump(se::pump_budget{20, kNoTime});
    ASSERT_EQ(status_of(a.sched(), pid), se::process_status::ready);
    const std::size_t h = held();
    ASSERT_EQ(row()->locks_held.size(), h) << "pump " << n;
    if (h == 1) {
      EXPECT_EQ(row()->locks_held[0], "/a.k");
      saw_hold = true;
    } else if (saw_hold) {
      saw_release = true;
    }
  }
  EXPECT_TRUE(saw_hold);
  EXPECT_TRUE(saw_release);
  EXPECT_TRUE(a.sched().kill(pid));
}

// Rows are rebuilt only when the generation moved, and their counters otherwise refreshed at most
// every 100 ms, read by counts: across many quick pumps of a spinning process, the published steps
// change at most once per 100 ms of the loop's own time (plus the first build), however slow the
// machine; after a change that moves the generation the next publish is exact; and with nothing
// moving, a refresh still comes. Needs R's call.
TEST(PublishedInfo, RowsAreRebuiltOnGenerationMovesAndCountersRefreshEvery100Ms) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a");
  const int spinner = a.submit(kSpins, "");
  const int waiter = a.submit(kWaits, "");
  const auto published_steps = [&] { return a.sched().published_info(spinner)->steps; };
  const auto actual_steps = [&] { return a.sched().get_process_info(spinner)->step_count; };
  a.g().pump(se::pump_budget{20, kNoTime});
  if (a.sched().published().publishes == 0)
    GTEST_SKIP() << "the publish at the run loop's end is R's call (S2b.4), not in this build";
  EXPECT_EQ(published_steps(), actual_steps()) << "the first publish builds the rows";

  constexpr int kPumps = 2000;
  const std::uint64_t publishes0 = a.sched().published().publishes;
  int changes = 0;
  std::uint64_t last = published_steps();
  const auto t0 = clock_type::now();
  for (int n = 0; n < kPumps; ++n) {
    a.g().pump(se::pump_budget{20, kNoTime});
    const std::uint64_t now = published_steps();
    if (now != last)
      ++changes;
    last = now;
  }
  const double seconds = std::chrono::duration<double>(clock_type::now() - t0).count();
  EXPECT_EQ(a.sched().published().publishes - publishes0, static_cast<std::uint64_t>(kPumps))
      << "one publish per run loop";
  const int ceiling = static_cast<int>(seconds / 0.1) + 1;
  std::cout << "PublishedInfo: " << kPumps << " pumps in " << seconds * 1e3 << " ms, the published"
            << " steps changed " << changes << " times (at most " << ceiling << ")\n";
  EXPECT_LE(changes, ceiling) << "counters refreshed more often than every 100 ms";

  // A generation move (a host's set_priority of the waiter) rebuilds at the next publish: exact.
  for (int k = 0; k < 5; ++k) {
    ASSERT_TRUE(a.sched().set_priority(waiter, k + 1));
    a.g().pump(se::pump_budget{20, kNoTime});
    EXPECT_EQ(published_steps(), actual_steps()) << "rebuild " << k;
    EXPECT_EQ(a.sched().published_info(waiter)->base_priority, k + 1);
  }

  // With nothing moving, a refresh comes (the event, with a hang guard only): exact when it does.
  last = published_steps();
  const auto t1 = clock_type::now();
  bool refreshed = false;
  while (!refreshed && clock_type::now() - t1 < std::chrono::seconds(30)) {
    a.g().pump(se::pump_budget{20, kNoTime});
    if (published_steps() != last) {
      refreshed = true;
      EXPECT_EQ(published_steps(), actual_steps());
    }
  }
  EXPECT_TRUE(refreshed) << "the counters were never refreshed";
  EXPECT_TRUE(a.sched().kill(spinner));
  EXPECT_TRUE(a.sched().kill(waiter));
}

// --- S2b.5 the owner rule and pool.kill_owner ---

// Locally (S2-Q8): an owned caller sees and controls only its owner's processes; an unowned one,
// every process, as before. Both schedulers (the sync one has scheduler_base's default).
template <class Sched> void local_owner_rule(const char *kind) {
  cvc::app app;
  quiet_rates(app);
  Sched sched;
  programs w(app, sched, "s");
  const auto run = [&] {
    if constexpr (std::is_same_v<Sched, se::async_scheduler>) {
      sched.drain_ingress();
      sched.sync_run_steps(kRun.steps, std::nullopt);
    } else {
      sched.run(kRun.steps);
    }
  };
  const int mine = sched.execute(std::string(kWaits), w.opts("X"));
  const int theirs = sched.execute(std::string(kWaits), w.opts("Y"));
  const int spinner = sched.execute(std::string(kSpins), w.opts("Y"));
  run();
  const auto probe = [&](int target) {
    const std::string t = std::to_string(target);
    return "(str-concat (if (inspect " + t + ") \"seen\" \"none\") \" \" (if (pause " + t +
           ") \"t\" \"f\") (if (resume " + t + ") \"t\" \"f\") (if (kill " + t + ") \"t\" \"f\"))";
  };
  // X's caller: its own process seen, killed; Y's spinner unknown (none, f f f) and untouched.
  const int x = sched.execute("(str-concat (str (length (ps))) \" \" " + probe(spinner) +
                                  " \" \" " + probe(mine) + ")",
                              w.opts("X"));
  run();
  EXPECT_EQ(result_of(sched, x), "2 none fff seen fft") << kind;
  const auto st = [&](int pid) { return sched.get_process_info(pid)->status; };
  EXPECT_EQ(st(spinner), se::process_status::ready) << kind;
  EXPECT_EQ(st(theirs), se::process_status::waiting) << kind;
  EXPECT_EQ(st(mine), se::process_status::killed) << kind;
  // An unowned caller, as before: every row (the four so far, and itself), pause and resume of the
  // spinner, the kill of Y's waiter.
  const int u = sched.execute("(str-concat (str (length (ps))) \" \" " + probe(spinner) +
                                  " \" \" " + probe(theirs) + ")",
                              w.opts(""));
  run();
  EXPECT_EQ(result_of(sched, u), "5 seen ttt seen fft") << kind;
  EXPECT_EQ(st(spinner), se::process_status::killed) << kind;
  EXPECT_EQ(st(theirs), se::process_status::killed) << kind;
}

TEST(OwnerRule, LocalControlIsFilteredForAnOwnedCaller) {
  local_owner_rule<se::async_scheduler>("async");
  local_owner_rule<se::scheduler>("sync");
}

// Across groups (S2-Q8): a caller's kill, pause and resume of a pid the directory gives its own
// owner in another group are posted there and give #t; another owner's, an unowned caller's or an
// unknown pid's give #f and post nothing. Group 0 is a group as any other.
TEST(OwnerRule, AcrossGroupsTheCallersOwnerIsPosted) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a"), b(app, "b");
  group0_world zero(app);
  const int waiter = a.submit(kWaits, "X");
  const int spinner = a.submit(kSpins, "X");
  const int other = a.submit(kWaits, "Y");
  const int in0 = zero.submit(kWaits, "X");
  a.g().pump(kRun);
  zero.pump();
  listed(app, waiter, a.g().route(), "X");
  listed(app, spinner, a.g().route(), "X");
  listed(app, other, a.g().route(), "Y");
  listed(app, in0, app.exec_scheduler().route_self(), "X");
  const auto tf = [](const std::string &call) { return "(if " + call + " \"t\" \"f\")"; };
  const auto pid = [](int p) { return std::to_string(p); };
  // Refused: Y's caller on X's pids, an unowned caller, X on Y's pid, an unknown pid.
  const int y =
      b.submit("(str-concat " + tf("(kill " + pid(waiter) + ")") +
                   tf("(pause " + pid(spinner) + ")") + tf("(kill " + pid(in0) + ")") + ")",
               "Y");
  const int none = b.submit(
      "(str-concat " + tf("(kill " + pid(waiter) + ")") + tf("(kill " + pid(in0) + ")") + ")", "");
  const int x_bad =
      b.submit("(str-concat " + tf("(kill " + pid(other) + ")") + tf("(kill 999999)") + ")", "X");
  b.g().pump(kRun);
  EXPECT_EQ(result_of(b.sched(), y), "fff");
  EXPECT_EQ(result_of(b.sched(), none), "ff");
  EXPECT_EQ(result_of(b.sched(), x_bad), "ff");
  EXPECT_FALSE(a.sched().has_pending_control()) << "a refused call posted";
  EXPECT_FALSE(app.exec_scheduler().has_pending_control()) << "a refused call posted";
  // X's caller: posted, #t ("requested"), applied at the target's next pump.
  const int x = b.submit("(str-concat " + tf("(pause " + pid(spinner) + ")") +
                             tf("(kill " + pid(waiter) + ")") + tf("(kill " + pid(in0) + ")") + ")",
                         "X");
  b.g().pump(kRun);
  EXPECT_EQ(result_of(b.sched(), x), "ttt");
  EXPECT_TRUE(a.sched().has_pending_control());
  a.g().pump(se::pump_budget{1, kNoTime});
  zero.pump();
  EXPECT_EQ(status_of(a.sched(), spinner), se::process_status::paused);
  EXPECT_EQ(status_of(a.sched(), waiter), se::process_status::killed);
  EXPECT_EQ(a.sched().get_process_info(waiter)->exit_error.value_or(""), "killed_by_user");
  EXPECT_EQ(status_of(a.sched(), other), se::process_status::waiting);
  EXPECT_EQ(status_of(app.exec_scheduler(), in0), se::process_status::killed);
  // A resume is #t even where the target would say #f; this one applies.
  const int r = b.submit("(str-concat " + tf("(resume " + pid(spinner) + ")") +
                             tf("(resume " + pid(other) + ")") + ")",
                         "X");
  b.g().pump(kRun);
  EXPECT_EQ(result_of(b.sched(), r), "tf");
  a.g().pump(se::pump_budget{1, kNoTime});
  EXPECT_NE(status_of(a.sched(), spinner), se::process_status::paused);
  EXPECT_TRUE(a.sched().kill(spinner));
  EXPECT_TRUE(a.sched().kill(other));
}

// pool.kill_owner's world: groups a, b and c and group 0, each with a waiting and a spinning
// process of X and one of Y, listed in the directory.
struct kill_world {
  cvc::app app;
  std::vector<std::unique_ptr<group_world>> groups;
  std::unique_ptr<group0_world> zero;
  struct proc {
    se::async_scheduler *sched;
    int pid;
    std::string owner;
  };
  std::vector<proc> procs;

  explicit kill_world(unsigned threads) {
    quiet_rates(app);
    app.root()("state_exec.locks.threading").value(std::string("shared"));
    cvc::pool_options po;
    po.threads = threads;
    po.pump_steps = 200;
    app.exec_pool(po);
    for (const char *name : {"a", "b", "c"})
      groups.push_back(std::make_unique<group_world>(app, name));
    zero = std::make_unique<group0_world>(app);
    for (auto &g : groups)
      add(g->sched(), g->g().route(),
          [&](const char *src, const char *owner) { return g->submit(src, owner); });
    add(zero->sched(), app.exec_scheduler().route_self(),
        [&](const char *src, const char *owner) { return zero->submit(src, owner); });
  }
  ~kill_world() {
    groups.clear();
    zero.reset();
  }
  void add(se::async_scheduler &s, const se::group_ref &route,
           const std::function<int(const char *, const char *)> &submit) {
    for (const auto &[src, owner] :
         {std::pair{kWaits, "X"}, std::pair{kSpins, "X"}, std::pair{kWaits, "Y"}}) {
      const int pid = submit(src, owner);
      listed(app, pid, route, owner);
      procs.push_back({&s, pid, owner});
    }
  }
  cvc::exec_pool &pool() { return app.exec_pool(); }
  // Every X process killed by the command (owner_reaped), every Y process live.
  void expect_killed(const std::string &where) {
    for (const proc &p : procs) {
      const auto info = p.sched->get_process_info(p.pid);
      ASSERT_TRUE(info.has_value()) << where;
      if (p.owner == "X") {
        EXPECT_EQ(info->status, se::process_status::killed) << where << " pid " << p.pid;
        EXPECT_EQ(info->exit_error.value_or(""), "owner_reaped") << where << " pid " << p.pid;
      } else {
        EXPECT_FALSE(se::is_finished(info->status)) << where << " pid " << p.pid;
      }
    }
  }
};

// Fork-join (td 4.5): nothing pumps the groups or group 0, so kill_owner drains each inline and
// returns with every one of the owner's processes killed, at threads 0, 1 and 2.
TEST(PoolKillOwner, ForkJoinDrainsEachGroupInline) {
  for (const unsigned threads : {0u, 1u, 2u}) {
    kill_world w(threads);
    std::vector<se::exec_group *> gs;
    for (auto &g : w.groups)
      gs.push_back(&g->g());
    w.pool().pump_all(gs, kRun, clock_type::time_point::max());
    w.zero->pump();
    w.pool().kill_owner("X");
    w.expect_killed("threads " + std::to_string(threads));
    w.pool().kill_owner("X"); // none left live: each group applies it again, killing nothing
    w.pool().kill_owner("nobody");
    w.expect_killed("again, threads " + std::to_string(threads));
  }
}

// Continuous (S2-Q8): groups attached to this thread are drained under with_group; one attached
// to another thread is waited for (its pumps apply the command), as is group 0 when that thread
// holds its pump owner. At threads 0, 1 and 2.
TEST(PoolKillOwner, ContinuousWaitsForEachGroup) {
  for (const unsigned threads : {0u, 1u, 2u}) {
    kill_world w(threads);
    cvc::exec_pool &pool = w.pool();
    se::exec_group &c = w.groups[2]->g();
    pool.attach(w.groups[0]->g());
    pool.attach(w.groups[1]->g());
    // c is attached to, and pumped (or serviced) by, another thread until the end.
    std::atomic<bool> attached{false}, stop{false};
    std::thread other([&] {
      pool.attach(c);
      attached = true;
      while (!stop.load())
        if (!pool.pump_host(kNoTime))
          pool.wait_for_work(0.002);
      pool.detach(c);
    });
    while (!attached.load())
      std::this_thread::yield();
    pool.kill_owner("X");
    stop = true;
    other.join();
    pool.detach(w.groups[0]->g());
    pool.detach(w.groups[1]->g());
    w.expect_killed("threads " + std::to_string(threads));
  }
}

// KO-3's shape (C's own case, at each mode): a group torn down while kill_owner waits on it ends
// the wait: its teardown holds its token (so kill_owner cannot drain it) until the command is in
// its ingress; its destructor then refuses the command (done(false)), and kill_owner returns with
// the other groups' processes killed.
TEST(PoolKillOwner, AGroupTornDownMeanwhileEndsTheWait) {
  for (const bool continuous : {false, true}) {
    kill_world w(1);
    cvc::exec_pool &pool = w.pool();
    std::atomic<bool> in_teardown{false};
    // The dying group: d, with one X process, its teardown hook waiting for the command.
    auto d = std::make_unique<group_world>(w.app, "d", [&](se::exec_group::options &o) {
      o.teardown_hook_for_test = [&](se::exec_group &g) {
        in_teardown = true;
        const auto t0 = clock_type::now();
        while (!g.sched().has_pending_control() &&
               clock_type::now() - t0 < std::chrono::seconds(30))
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
      };
    });
    const int dpid = d->submit(kWaits, "X");
    listed(w.app, dpid, d->g().route(), "X");
    std::thread owner_thread([&, dd = d.release()]() mutable {
      std::unique_ptr<group_world> mine(dd);
      if (continuous) {
        pool.attach(mine->g());
        pool.pump_host(kNoTime);
      }
      mine.reset(); // the teardown (detaching it first when attached)
    });
    while (!in_teardown.load())
      std::this_thread::yield();
    pool.kill_owner("X");
    owner_thread.join();
    w.expect_killed(continuous ? "continuous" : "fork-join");
  }
}

// Refused from inside a pump, host body or callback of the pool (std::logic_error): here a native
// of a group pumped by pump_all, on its caller (threads 0).
TEST(PoolKillOwner, RefusedFromInsideAPumpOfThePool) {
  kill_world w(0);
  std::string seen;
  group_world &a = *w.groups[0];
  se::builtins::register_fn(a.env, "ko", [&](std::span<const se::value_t>) -> se::value_t {
    try {
      w.pool().kill_owner("Y");
      seen = "ran";
    } catch (const std::logic_error &) {
      seen = "refused";
    }
    return se::nil_value();
  });
  a.submit("(ko)", "Z");
  std::vector<se::exec_group *> gs{&a.g()};
  w.pool().pump_all(gs, kRun, clock_type::time_point::max());
  EXPECT_EQ(seen, "refused");
  EXPECT_NO_THROW(w.pool().kill_owner("Z")) << "outside a pump it runs";
  for (const kill_world::proc &p : w.procs)
    if (p.owner == "Y")
      EXPECT_FALSE(se::is_finished(status_of(*p.sched, p.pid)));
}

// exec_pump_frame's group 0 (S2b): held by another thread (pycvc's ExecPool.run_all drains group 0
// on its own; pool.kill_owner inline), it is skipped this frame, never a throw, and pumped the next
// frame once free. With no frame group (group 0 pumped alone) and with one (host_first).
TEST(GroupZeroDriver, AFrameSkipsGroupZeroWhileAnotherThreadHoldsIt) {
  for (const bool with_frame_group : {false, true}) {
    cvc::app app;
    quiet_rates(app);
    group0_world zero(app);
    const int pid = zero.submit("(begin (set i 0) (while (< i 50) (set i (+ i 1))) i)", "");
    std::unique_ptr<group_world> frame;
    std::optional<cvc::frame_group_handle> handle;
    if (with_frame_group) {
      frame = std::make_unique<group_world>(app, "f");
      handle.emplace(app.register_frame_group(frame->g()));
    }
    std::atomic<bool> held{false}, release{false};
    std::thread holder([&] {
      se::async_scheduler::pump_owner_scope token(zero.sched());
      held = true;
      while (!release.load())
        std::this_thread::yield();
    });
    while (!held.load())
      std::this_thread::yield();
    EXPECT_NO_THROW(app.exec_pump_frame()) << with_frame_group;
    EXPECT_EQ(status_of(zero.sched(), pid), se::process_status::ready) << "pumped while held";
    release = true;
    holder.join();
    app.exec_pump_frame();
    EXPECT_EQ(result_of(zero.sched(), pid), "50") << with_frame_group;
  }
}

// S2b R2a C-M2 (the review's probe): two kill_owners at once with group 0 undriven. The first holds
// group 0's token and has taken its ingress (it is applying its command) when the second posts; the
// second's try of the token fails, but nothing else will drain group 0: the first drains until the
// ingress is empty, so it applies the second's command too, and the second tries again on a
// backoff, so both return. The overlap is made, not waited for: b's on_end runs on tb's thread
// inside that drain (group 0's token held, its ingress taken) and holds tb there until the second
// command is queued. Watching for the window from this thread instead missed it on loaded macOS
// runners, where the first drain could end before this thread looked.
TEST(PoolKillOwner, TwoAtOnceBothReturn) {
  // What the hooks touch, made before the app, so an on_end still due when it goes finds it.
  std::atomic<bool> armed{true}, in_drain{false}, posted{false}, b_back{false}, a_back{false};
  std::atomic<std::thread::id> a_killer{};
  cvc::app app;
  quiet_rates(app);
  app.root()("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options po;
  po.threads = 1;
  cvc::exec_pool &pool = app.exec_pool(po);
  group0_world zero(app); // nothing drives group 0 but kill_owner
  se::async_scheduler &g0 = zero.sched();
  // b's kill (tb's command, applied by tb's drain) holds tb inside the drain until the second
  // command is queued. The 30 s is a hang guard only.
  se::execute_options ob = zero.opts("b");
  ob.on_end = [&](const se::process &) {
    if (!armed.load())
      return;
    in_drain = true;
    const auto t0 = clock_type::now();
    while (!g0.has_pending_ingress() && clock_type::now() - t0 < std::chrono::seconds(30))
      std::this_thread::yield();
    posted = g0.has_pending_ingress();
  };
  g0.execute(std::string("(+ 1 2)"), ob);
  se::execute_options oa = zero.opts("a");
  oa.on_end = [&](const se::process &) { a_killer = std::this_thread::get_id(); };
  const int a = g0.execute(std::string("(+ 1 2)"), oa);
  std::thread tb([&] {
    pool.kill_owner("b");
    b_back = true;
  });
  const std::thread::id tb_id = tb.get_id();
  // tb holds group 0's token, has taken its ingress, and waits at b's on_end.
  while (!in_drain.load() && !b_back.load())
    std::this_thread::yield();
  const bool overlapped = in_drain.load() && !b_back.load();
  std::thread ta([&] {
    pool.kill_owner("a");
    a_back = true;
  });
  tb.join();
  armed = false;
  // A hang guard only (30 s): the wait is for a_back.
  const auto t0 = clock_type::now();
  while (!a_back.load() && clock_type::now() - t0 < std::chrono::seconds(30))
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  const bool returned = a_back.load();
  EXPECT_TRUE(overlapped) << "b's kill did not hold tb inside its drain of group 0";
  EXPECT_TRUE(posted) << "kill_owner(\"a\")'s command was not queued while tb held group 0";
  EXPECT_TRUE(returned) << "kill_owner(\"a\") hung: its command sits in group 0's ingress";
  if (!returned) { // unblock it: drain group 0 here
    se::async_scheduler::pump_owner_scope token(g0);
    g0.drain_ingress();
  }
  ta.join();
  EXPECT_EQ(status_of(g0, a), se::process_status::killed);
  EXPECT_EQ(a_killer.load(), tb_id) << "the first drain left the command queued during it";
}

// S2b R2a C-m5 (the review's probe): kill_owner from inside a group's own pump is refused before it
// posts or drains anything: h, made (and so drained) first, keeps its process.
TEST(PoolKillOwner, RefusedInsideAGroupsPumpBeforeActing) {
  cvc::app app;
  quiet_rates(app);
  app.root()("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options po;
  po.threads = 1;
  cvc::exec_pool &pool = app.exec_pool(po);
  group_world h(app, "h"); // made first: drained first
  const int victim = h.submit(kSpins, "x");
  bool refused = false;
  group_world g(app, "g", [&](se::exec_group::options &o) {
    o.pump_hook_for_test = [&](se::exec_group &) {
      try {
        pool.kill_owner("x");
      } catch (const std::logic_error &) {
        refused = true;
      }
    };
  });
  const int own = g.submit(kSpins, "x");
  g.g().pump(se::pump_budget{10, kNoTime});
  EXPECT_TRUE(refused);
  EXPECT_NE(status_of(h.sched(), victim), se::process_status::killed)
      << "a refused kill_owner killed a process of another group";
  EXPECT_FALSE(h.sched().has_pending_control()) << "a refused kill_owner posted";
  h.sched().kill(victim);
  g.sched().kill(own);
}

} // namespace c_tests

// --- S2b.R3: the skeptic's findings (threaded-s2b R3-fixes.md): a closed handle's late queue and
// its forwarding addresses, the homed rule for queued sends, a host post racing its teardown ---

namespace {

// The handle's late queue and forwarding addresses (S2b.R3): once closed, a router entry posted
// through it is taken (into the late queue) until its teardown is done; a host's post or command
// through it is refused; once done, every post is refused, and the handle names where its teardown
// sent each key's entries.
TEST(RouterR3, AClosedHandleTakesRouterEntriesUntilDone) {
  cvc::app app;
  r_world zero(app);
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  const se::group_ref ref = h->group->route();
  EXPECT_FALSE(ref.done());
  ref.close();
  EXPECT_TRUE(ref.closed());
  EXPECT_FALSE(ref.done());
  EXPECT_TRUE(ref.post(entry(route_kind::send, "h.k", str("late")))) << "the late queue";
  EXPECT_FALSE(ref.post_message("h.k", str("host"))) << "not a router entry";
  EXPECT_FALSE(h->sched->has_pending_ingress()) << "a closed handle reached its scheduler";
  EXPECT_FALSE(ref.forwarded("h.k")) << "an address before done";
  {
    se::async_scheduler::pump_owner_scope token(*h->sched);
    h->sched->leave_router(); // forwards the late send to group 0, then is done
  }
  EXPECT_TRUE(ref.done());
  EXPECT_FALSE(app.exec_router().has_prefix(ref));
  EXPECT_FALSE(ref.post(entry(route_kind::send, "h.k", str("refused"))));
  EXPECT_TRUE(ref.forwarded("h.k").is_group0());
  EXPECT_FALSE(ref.forwarded("h.other")) << "no entry of it went anywhere";
  h.reset();
  zero.pump();
  EXPECT_EQ(drain_fifo(*zero.sched, "h.k"), (std::vector<std::string>{"late"}));
  EXPECT_TRUE(se::group_ref().done()) << "an empty handle";
}

// The teardown's backstop (S2b.R3): a sealed handle takes only another teardown's forward into its
// late queue; any other poster waits until the handle is done, then goes on by its forwarding
// address, after the forward.
TEST(RouterR3, ASealedHandleTakesOnlyATeardownsForward) {
  cvc::app app;
  r_world zero(app);
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  const se::group_ref ref = h->group->route();
  ref.close();
  ref.seal();
  EXPECT_FALSE(ref.post(entry(route_kind::send, "h.k", str("ordinary"))));
  EXPECT_TRUE(ref.post(entry(route_kind::send, "h.k", str("forwarded")), true));
  std::atomic<bool> posted{false};
  std::thread host([&] {
    app.exec_router().post_message("h.k", str("waited")); // waits for h's teardown to be done
    posted = true;
  });
  {
    se::async_scheduler::pump_owner_scope token(*h->sched);
    h->sched->leave_router();
  }
  if (!r_wait_for(posted, 30.0)) { // a hang guard only
    ADD_FAILURE() << "a poster's wait on a sealed handle never ended";
    host.detach();
    (void)h.release();
    return;
  }
  host.join();
  h.reset();
  zero.pump();
  EXPECT_EQ(drain_fifo(*zero.sched, "h.k"), (std::vector<std::string>{"forwarded", "waited"}));
}

// A host thread posting while its key's home tears down: every message reaches the new home once,
// in the order posted (td 4.6: FIFO per sender across a home's teardown), whether it went into the
// home's queue, its late queue, or on by its forwarding address; and the teardown ends (its seal
// stops posters that keep up with its forward).
TEST(RouterR3, AHostPostingThroughATeardownKeepsItsOrder) {
  cvc::app app;
  r_world zero(app);
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  constexpr int kPosts = 20000;
  zero.sched->max_pending_messages = kPosts; // every one stays pending there
  std::atomic<int> sent{0};
  std::atomic<bool> finished{false};
  std::thread host([&] {
    for (int i = 0; i < kPosts; ++i) {
      if (!app.exec_router().post_message("h.k", se::value_t(std::to_string(i))))
        break; // refused (a cap): the check below reports it
      sent = i + 1;
    }
    finished = true;
  });
  while (sent.load() < 1000)
    std::this_thread::yield();
  h.reset();                          // its teardown, while the host posts
  if (!r_wait_for(finished, 120.0)) { // a hang guard only
    ADD_FAILURE() << "the host's posts never ended";
    host.detach();
    return;
  }
  host.join();
  ASSERT_EQ(sent.load(), kPosts);
  zero.pump();
  const std::vector<std::string> got = drain_fifo(*zero.sched, "h.k");
  ASSERT_EQ(got.size(), static_cast<std::size_t>(kPosts));
  for (int i = 0; i < kPosts; ++i)
    if (got[static_cast<std::size_t>(i)] != std::to_string(i)) {
      ADD_FAILURE() << "message " << i << " arrived as " << got[static_cast<std::size_t>(i)];
      break;
    }
}

// R3-4 (the R3 review): a forwarding address is followed however long the chain. Each of 20 homes
// with the same prefix forwards r's record to the next, registered after it, in turn; r's kill then
// unsubscribes through the first (done) handle, 20 addresses from the record. With a cap on the
// hops (16 tries) the unsubscribe was dropped, and the last home kept a dead process's record.
TEST(RouterR3, ALongChainOfTeardownsKeepsEveryAddress) {
  cvc::app app;
  r_world zero(app);
  constexpr int kHomes = 20;
  std::vector<std::unique_ptr<r_world>> homes;
  homes.push_back(std::make_unique<r_world>(app, "h0", std::vector<std::string>{"h"}));
  r_world r(app, "r");
  const int p = r.submit(kReceive);
  r.pump();         // parks, subscribes at h0
  homes[0]->pump(); // h0 records r's waiter
  for (int i = 1; i <= kHomes; ++i) {
    homes.push_back(
        std::make_unique<r_world>(app, "h" + std::to_string(i), std::vector<std::string>{"h"}));
    homes[static_cast<std::size_t>(i - 1)].reset(); // forwards the record to h<i>, its address
  }
  r_world &last = *homes.back();
  last.pump(); // the record, at the last home
  r.sched->kill(p);
  r.pump(); // the unsubscribe, through h0's handle and 20 addresses
  last.pump();
  ASSERT_TRUE(last.sched->post_route(entry(route_kind::send, "h.k", envelope("probe"))));
  last.pump();
  EXPECT_FALSE(r.sched->has_pending_ingress()) << "the last home kept the dead process's record";
  EXPECT_EQ(drain_fifo(*last.sched, "h.k"), (std::vector<std::string>{"probe"}));
  r.sched->reap(p);
}

// R3-3 (the R3 review): once a group's teardown routes its messages out, a host's post that would
// have died with it in its queue (an island's own key, a '#' key) dies now, counted, and the post
// returns true, as it did when the queue took it and the destructor dropped it.
TEST(RouterR3, AnIslandsPostAfterItsTeardownBeganDiesCounted) {
  cvc::app app;
  r_world zero(app);
  auto a = std::make_unique<r_world>(app, "a"); // an island, in an app with no prefix
  {
    se::async_scheduler::pump_owner_scope token(*a->sched);
    a->sched->leave_router();
  }
  const std::uint64_t before = a->counters().destroy_dropped;
  EXPECT_TRUE(a->sched->post_message("a.k", str("own")));
  EXPECT_TRUE(a->sched->post_message("a#reply", str("hash")));
  EXPECT_EQ(a->counters().destroy_dropped - before, 2u);
  EXPECT_FALSE(a->sched->has_pending_ingress());
  a.reset();
  EXPECT_EQ(zero.sched->total_pending_messages(), 0u);
}

// K-1 (the skeptic's AnOverlappingTeardownsAnswerIsNotADuplicate): a receiving group's teardown
// sends a queued deliver of a tracked broadcast back as a requeue while its home h is closed (h's
// teardown, between its steps (1) and (3)). It went past h to group 0 at once, ahead of h's adopt:
// applied as untracked, the message another receiver took was queued again. Now h's late queue
// takes it, and h forwards it after the adopt.
TEST(RouterR3, AnOverlappingTeardownsAnswerIsNotADuplicate) {
  cvc::app app;
  r_world zero(app);
  r_world h(app, "h", {"h"}), r1(app, "r1");
  auto a = std::make_unique<r_world>(app, "a");
  const int p1 = r1.submit(kReceive);
  a->submit(kReceive);
  r1.pump();
  a->pump(); // both park on "h.k" and subscribe at h
  h.pump();  // two remote waiters recorded
  ASSERT_TRUE(app.exec_router().post_message("h.k", envelope("m")));
  h.pump();  // no local waiter, two remote: tracked, a copy to each
  r1.pump(); // r1's process takes its copy: taken, to h
  h.pump();  // h's tracker: taken, a's copy still out (queued in a's ingress)
  ASSERT_EQ(r1.result(p1), "m");
  ASSERT_TRUE(a->sched->has_pending_ingress());
  h.group->route().close(); // h's teardown, step (1)
  a.reset();                // a's teardown: its queued deliver goes back to h as a requeue
  EXPECT_FALSE(zero.sched->has_pending_ingress()) << "an answer went past its closed home";
  {
    se::async_scheduler::pump_owner_scope token(*h.sched);
    h.sched->leave_router(); // the adopt, then the late requeue, then the unregister
  }
  zero.pump();
  EXPECT_EQ(drain_fifo(*zero.sched, "h.k"), std::vector<std::string>{})
      << "a message r1 took was queued again at the new home";
  EXPECT_EQ(zero.counters().stale_dropped, 1u);
}

// K-1, its second face (the skeptic's AnOverlappingTeardownLeavesNoRecordOfADeadProcess): the same
// overlap, a's kill unsubscribes its process's wait while h is closed. The unsubscribe reached
// group 0 before h forwarded the record, and group 0 kept a record of a dead process, which kept
// the router on (RT-1) with no group left. h's late queue now takes it after the record.
TEST(RouterR3, AnOverlappingTeardownLeavesNoRecordOfADeadProcess) {
  cvc::app app;
  r_world zero(app);
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  auto a = std::make_unique<r_world>(app, "a");
  a->submit(kReceive);
  a->pump();                 // parks, subscribes at h
  h->pump();                 // h records a's remote waiter
  h->group->route().close(); // h's teardown, step (1)
  a.reset();                 // its kill unsubscribes the wait
  {
    se::async_scheduler::pump_owner_scope token(*h->sched);
    h->sched->leave_router(); // a's record to group 0, then the late unsubscribe, then unregister
  }
  h.reset();
  zero.pump();
  EXPECT_FALSE(app.exec_router().active()) << "a record of a dead process keeps the router on";
}

// K-1's forwarding address: a done handle's poster follows where the teardown sent that key's
// state, not the key's home now. h2 forwards r's record to h1; then h3 registers "h.x" (the key's
// home from now on). r's kill unsubscribes through h2's handle: it must reach h1, which has the
// record, or h1 keeps a record of a dead process and hands it the next message.
TEST(RouterR3, ADoneHomesPosterFollowsItsForwardingAddress) {
  cvc::app app;
  r_world zero(app);
  r_world h1(app, "h1", {"h"});
  auto h2 = std::make_unique<r_world>(app, "h2", std::vector<std::string>{"h.x"});
  r_world r(app, "r");
  const int p = r.submit(R"((get-attr (msg-recv "h.x.k") "payload"))");
  r.pump();   // parks, subscribes at h2
  h2->pump(); // h2 records r's remote waiter
  h2.reset(); // its teardown forwards the record to h1 (open), then unregisters
  r_world h3(app, "h3", {"h.x"});
  h1.pump(); // h1 records r's waiter
  r.sched->kill(p);
  r.pump();  // the kill unsubscribes through h2's (done) handle
  h1.pump(); // ... which must reach h1
  ASSERT_TRUE(h1.sched->post_route(entry(route_kind::send, "h.x.k", envelope("probe"))));
  h1.pump();
  EXPECT_FALSE(r.sched->has_pending_ingress()) << "h1 kept the dead process's record";
  EXPECT_EQ(h1.sched->total_pending_messages(), 1u); // the probe, pending (h3 homes the key now)
  EXPECT_EQ(h1.counters().requeued, 0u);
  r.sched->reap(p);
}

// Two homes torn down at once, each holding a queued deliver from the other (a stale one: it goes
// back to its sender as a requeue). The frozen text's wait (a teardown waits for another closed,
// registered home) would deadlock here: each waits for the other's unregister. No poster waits now:
// each requeue goes into the other's late queue (or past it, once done). Both end, and each
// message reaches group 0 once.
TEST(RouterR3, TwoHomesTearingDownAtOnceBothEnd) {
  cvc::app app;
  r_world zero(app);
  auto h1 = std::make_unique<r_world>(app, "h1", std::vector<std::string>{"x"});
  auto h2 = std::make_unique<r_world>(app, "h2", std::vector<std::string>{"y"});
  const auto stale_deliver = [](const char *key, const char *payload, const se::group_ref &from) {
    se::detail::route_entry d = entry(route_kind::deliver, key, envelope(payload));
    d.from = from;
    d.pid = 1 << 30; // no such process: stale
    d.seq = 1;
    return d;
  };
  ASSERT_TRUE(h1->sched->post_route(stale_deliver("y.k", "to-h1", h2->group->route())));
  ASSERT_TRUE(h2->sched->post_route(stale_deliver("x.k", "to-h2", h1->group->route())));
  h1->group->route().close();
  h2->group->route().close(); // both teardowns past step (1)
  std::atomic<bool> go{false}, done1{false}, done2{false};
  const auto leave = [&go](r_world &w, std::atomic<bool> &done) {
    while (!go.load())
      std::this_thread::yield();
    se::async_scheduler::pump_owner_scope token(*w.sched);
    w.sched->leave_router();
    done = true;
  };
  std::thread t1(leave, std::ref(*h1), std::ref(done1));
  std::thread t2(leave, std::ref(*h2), std::ref(done2));
  go = true;
  const bool ended = r_wait_for(done1, 30.0) && r_wait_for(done2, 30.0); // hang guards only
  if (!ended) {
    ADD_FAILURE() << "two teardowns at once waited for each other";
    t1.detach();
    t2.detach();
    (void)h1.release(); // leaked with the blocked threads
    (void)h2.release();
    return;
  }
  t1.join();
  t2.join();
  h1.reset();
  h2.reset();
  zero.pump();
  EXPECT_EQ(drain_fifo(*zero.sched, "y.k"), (std::vector<std::string>{"to-h1"}));
  EXPECT_EQ(drain_fifo(*zero.sched, "x.k"), (std::vector<std::string>{"to-h2"}));
}

// Nested homes torn down at once: h1 ("h") homed "h.x.k" before h2 ("h.x") registered, so each
// holds a message of it. Neither forwards to the other (each chooses among groups still open), so
// nothing goes back and forth: both end, and both messages reach group 0 once.
TEST(RouterR3, NestedHomesTearingDownAtOnceBothEnd) {
  cvc::app app;
  r_world zero(app);
  auto h1 = std::make_unique<r_world>(app, "h1", std::vector<std::string>{"h"});
  ASSERT_TRUE(app.exec_router().post_message("h.x.k", envelope("first")));
  h1->pump(); // pending at h1
  auto h2 = std::make_unique<r_world>(app, "h2", std::vector<std::string>{"h.x"});
  ASSERT_TRUE(app.exec_router().post_message("h.x.k", envelope("second")));
  h2->pump(); // pending at h2, the key's home now
  h1->group->route().close();
  h2->group->route().close();
  std::atomic<bool> go{false}, done1{false}, done2{false};
  const auto leave = [&go](r_world &w, std::atomic<bool> &done) {
    while (!go.load())
      std::this_thread::yield();
    se::async_scheduler::pump_owner_scope token(*w.sched);
    w.sched->leave_router();
    done = true;
  };
  std::thread t1(leave, std::ref(*h1), std::ref(done1));
  std::thread t2(leave, std::ref(*h2), std::ref(done2));
  go = true;
  const bool ended = r_wait_for(done1, 30.0) && r_wait_for(done2, 30.0); // hang guards only
  if (!ended) {
    ADD_FAILURE() << "nested teardowns never ended";
    t1.detach();
    t2.detach();
    (void)h1.release();
    (void)h2.release();
    return;
  }
  t1.join();
  t2.join();
  h1.reset();
  h2.reset();
  zero.pump();
  std::vector<std::string> got = drain_fifo(*zero.sched, "h.x.k");
  std::sort(got.begin(), got.end()); // two old homes: no order between them
  EXPECT_EQ(got, (std::vector<std::string>{"first", "second"}));
}

// K-3: a host's post on its own group, after that group's teardown took the queue (with no other
// prefix registered, the router is off by then), went into the dying ingress, where only a second
// leave_router (the group's destructor) or nothing (a post after that) sent it on. It now follows
// the teardown's forward at once, after it.
TEST(RouterR3, AHostPostAfterItsHomesTeardownFollowsTheForward) {
  cvc::app app;
  r_world zero(app);
  auto h = std::make_unique<r_world>(app, "h", std::vector<std::string>{"h"});
  ASSERT_TRUE(h->sched->post_message("h.k", str("early")));
  h->pump(); // pending at its home
  {
    se::async_scheduler::pump_owner_scope token(*h->sched);
    h->sched->leave_router(); // forwards "early" to group 0, then unregisters
  }
  ASSERT_FALSE(app.exec_router().active());
  EXPECT_TRUE(h->sched->post_message("h.k", str("late")));
  zero.pump(); // before h's destructor (whose second leave_router used to send it on)
  EXPECT_EQ(drain_fifo(*zero.sched, "h.k"), (std::vector<std::string>{"early", "late"}))
      << "a post after the teardown took the queue sat in the dying ingress";
  h.reset();
}

// K-5 (the skeptic's AHostPostDuringItsHomesTeardownComesAfterTheForward, which pinned C-M5's host
// flag): a host's post on a group whose teardown closed its handle, for a key homed there, reaches
// the new home after the messages the teardown sends on (td 4.6), and never waits.
TEST(RouterR3, AHostPostDuringItsHomesTeardownComesAfterTheForward) {
  cvc::app app;
  r_world zero(app);
  r_world h(app, "h", {"h"});
  ASSERT_TRUE(h.sched->post_message("h.k", str("early")));
  h.pump();                 // pending at its home
  h.group->route().close(); // h's teardown, step (1)
  std::atomic<bool> posted{false};
  std::thread host([&] {
    h.sched->post_message("h.k", str("late")); // a host thread's post, after "early"
    posted = true;
  });
  const bool went_on = r_wait_for(posted, 30.0); // a hang guard only
  EXPECT_TRUE(went_on) << "a host's post waited on its home's teardown";
  {
    se::async_scheduler::pump_owner_scope token(*h.sched);
    h.sched->leave_router(); // forwards "early", then what was posted since, then unregisters
  }
  if (!r_wait_for(posted, 30.0)) {
    ADD_FAILURE() << "the host's post never went on";
    host.detach();
    return;
  }
  host.join();
  zero.pump();
  EXPECT_EQ(drain_fifo(*zero.sched, "h.k"), (std::vector<std::string>{"early", "late"}));
}

// K-2 (the skeptic's AHandlesPostDiesWithAnIslandOrOnAHashKey): group_ref::post_message queues a
// send entry, which a teardown's (2d) forwarded as a router entry whatever the group or key; a
// host's post used to be a message, which an island's teardown drops, as it does a '#' key's. The
// homed rule now applies to queued sends too.
TEST(RouterR3, AHandlesPostDiesWithAnIslandOrOnAHashKey) {
  cvc::app app;
  r_world zero(app);
  r_world p(app, "p", {"p"}); // the router on
  for (const bool island : {true, false}) {
    auto a = island ? std::make_unique<r_world>(app, "a")
                    : std::make_unique<r_world>(app, "a", std::vector<std::string>{"a"});
    const se::group_ref ref = a->group->route();
    if (island)
      ASSERT_TRUE(ref.post_message("a.k", str("own"))); // an island's own key
    ASSERT_TRUE(ref.post_message("a#reply", str("hash")));
    se::async_scheduler::ingress_stats at_end;
    se::control_cmd kill;
    kill.what = se::control_cmd::kind::kill;
    se::async_scheduler *const raw = a->sched;
    kill.done = [&](bool) { at_end = raw->ingress_counters(); }; // refused by its destructor
    ASSERT_TRUE(a->sched->post_control(1, std::move(kill)));
    a.reset();
    EXPECT_EQ(at_end.destroy_dropped, island ? 2u : 1u) << (island ? "island" : "prefixed");
    zero.sched->drain_ingress();
    EXPECT_EQ(zero.sched->total_pending_messages(), 0u)
        << (island ? "island" : "prefixed") << ": forwarded to group 0";
    while (zero.sched->pop_pending_message("a.k") || zero.sched->pop_pending_message("a#reply")) {
    }
  }
}

// K-5 (the skeptic's probe, pinning 7618b8b6b's prefix_home_of): an island messaging on its own
// keys, router on, never builds group 0 (its lookup asks only for a covering prefix).
TEST(RouterR3, AnIslandsOwnKeyNeverBuildsGroupZero) {
  cvc::app app;
  r_world p(app, "p", {"p"}); // the router on, group 0 not built
  r_world a(app, "a");        // an island
  ASSERT_EQ(app.exec_scheduler_probe(), nullptr);
  const int pid = a.submit(R"((begin (msg-send "a.k" "x") (get-attr (msg-recv "a.k") "payload")))");
  a.pump();
  EXPECT_EQ(a.result(pid), "x");
  EXPECT_TRUE(a.sched->post_message("a.j", str("host")));
  EXPECT_EQ(app.exec_scheduler_probe(), nullptr) << "an island's lookup built group 0";
}

// K-5 (the skeptic's probe, pinning C-M2's retry alone; TwoAtOnceBothReturn passes without it): a
// one-shot holder of group 0's token that never drains (run_all's last round, a frame's look) holds
// it while kill_owner posts and tries it, then lets go: only the retry drains the command, with
// group 0 otherwise undriven.
TEST(RouterR3, AKillOwnerRetriesAfterAOneShotHolderOfGroupZero) {
  cvc::app app;
  app.root()("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options po;
  po.threads = 1;
  cvc::exec_pool &pool = app.exec_pool(po);
  r_world zero(app);
  se::execute_options o;
  o.env = se::environment::extend(zero.env);
  o.owner = "x";
  o.max_time = 300.0; // a backstop only
  const int pid = zero.sched->execute(std::string(R"((get-attr (msg-recv "never") "payload"))"), o);
  zero.pump(); // parks
  std::atomic<bool> held{false}, back{false};
  std::thread holder([&] {
    se::async_scheduler::pump_owner_scope token(*zero.sched);
    held = true;
    while (!zero.sched->has_pending_ingress()) // kill_owner's command is posted
      std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // its try fails meanwhile
  });                                                           // let go, nothing drained
  while (!held.load())
    std::this_thread::yield();
  std::thread killer([&] {
    pool.kill_owner("x");
    back = true;
  });
  holder.join();
  const bool returned = r_wait_for(back, 30.0); // a hang guard only
  EXPECT_TRUE(returned) << "kill_owner waited for a drain that never came";
  if (!returned) {
    se::async_scheduler::pump_owner_scope token(*zero.sched);
    zero.sched->drain_ingress();
  }
  killer.join();
  EXPECT_EQ(zero.status(pid), se::process_status::killed);
}

} // namespace

// --- S3a (T) ---

// Stage 3's posted processes (S3.md S3a.3; async_scheduler.h's rules above the class): a spawn
// entry made at the pid its poster drew, an adopt taken at its own pid, each never dropped (a
// closing owner gate, a throw, a destroyed or routed-out target), the end hook on every end, and
// live_processes(). The adopts here are posted by hand (a process made apart, as a move's detach
// would hand one over), so they need neither the walk nor the move control.

#include <cvc/state/state_exec/stackless_evaluator.h>
#include <functional>
#include <map>
#include <tuple>
#include <utility>

namespace {

constexpr double kT3Inf = std::numeric_limits<double>::infinity();

// Two groups of one app (they share its router, directory and pid source), pumped by hand on the
// test thread with steps-only budgets.
struct t3_world {
  cvc::app app;
  std::unique_ptr<se::exec_group> a, b;
  t3_world() : a(make("a")), b(make("b")) {}
  std::unique_ptr<se::exec_group> make(const char *name) {
    se::exec_group::options o;
    o.name = name;
    o.app = &app;
    auto g = std::make_unique<se::exec_group>(std::move(o));
    g->sched().set_parser_defaults(se::parse_options{}); // read at submit: ready to move at once
    return g;
  }
  static void pump(se::exec_group &g) { g.pump(se::pump_budget{100000, kT3Inf}); }
  int draw() { return app.exec_pid_source()->fetch_add(1); }
  se::exec_directory &dir() { return app.exec_router().directory(); }
};

// What placed and on_end heard.
struct t3_log {
  std::vector<std::pair<int, bool>> placed;
  std::vector<std::tuple<int, se::process_status, std::string>> ended;
  std::function<void(int, bool)> on_placed() {
    return [this](int pid, bool created) { placed.emplace_back(pid, created); };
  }
  std::function<void(const se::process &)> on_end() {
    return [this](const se::process &p) {
      ended.emplace_back(p.pid, p.status, p.exit_error.value_or(""));
    };
  }
};

std::unique_ptr<se::posted_process> t3_spawn(int pid, std::string script,
                                             se::execute_options opts = {}) {
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::spawn;
  pp->pid = pid;
  pp->script = std::move(script);
  pp->opts = std::move(opts);
  return pp;
}

// A process made apart, ready, its env private over `base`: what a detach hands over.
se::process_ptr t3_loose(int pid, const se::environment_ptr &base, const std::string &script) {
  se::stackless_evaluator ev(base);
  se::process_ptr p = se::make_process();
  p->pid = pid;
  p->name = "loose-" + std::to_string(pid);
  p->status = se::process_status::ready;
  p->state = ev.create_state(script, se::environment::extend(base));
  p->state.stats.start();
  return p;
}

std::unique_ptr<se::posted_process> t3_adopt(se::process_ptr p, se::exec_group *to) {
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::adopt;
  pp->p = std::move(p);
  pp->to = to;
  return pp;
}

int64_t t3_int(se::async_scheduler &s, int pid) {
  const std::optional<se::value_t> r = s.get_result(pid);
  return r && std::holds_alternative<int64_t>(r->v) ? std::get<int64_t>(r->v) : -1;
}

// A spawn entry posted with a pid drawn before the target's newest is made at that pid, in order:
// the table holds, it runs to the same result in the same steps as the same script executed there,
// its directory entry is its poster's, and placed hears it once, on the target's thread.
TEST(MovesT, ASpawnEntryIsMadeAtItsDrawnPidInOrder) {
  t3_world w;
  t3_log log;
  const int drawn = w.draw();
  const char *const script = "(begin (set s 0) (set i 0) (while (< i 50) (set s (+ s i)) "
                             "(set i (+ i 1))) s)";
  const int newer = w.b->execute(std::string(script));
  const int newest = w.b->execute(std::string("(+ 1 2)"));
  ASSERT_LT(drawn, newer);
  w.dir().add(drawn, w.b->route(), "doc.t");
  se::execute_options o;
  o.owner = "doc.t";
  auto pp = t3_spawn(drawn, script, o);
  const std::thread::id here = std::this_thread::get_id();
  std::thread::id placed_on{};
  pp->placed = [&](int pid, bool created) {
    log.placed.emplace_back(pid, created);
    placed_on = std::this_thread::get_id();
  };
  bool posted = false;
  std::thread poster([&] { posted = w.b->sched().post_process(std::move(pp)); });
  poster.join();
  ASSERT_TRUE(posted);
  EXPECT_EQ(w.b->sched().live_processes(), 3u); // two live, one posted
  EXPECT_TRUE(w.b->sched().has_pending_ingress());
  EXPECT_FALSE(w.b->sched().has_pending_control()); // a posted process is no command
  t3_world::pump(*w.b);
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{drawn, true}}));
  EXPECT_EQ(placed_on, here);
  EXPECT_TRUE(w.b->sched().check_tables());
  const std::vector<se::process_info> ps = w.b->sched().list_processes();
  ASSERT_EQ(ps.size(), 3u);
  EXPECT_EQ(ps[0].pid, drawn);
  EXPECT_EQ(ps[1].pid, newer);
  EXPECT_EQ(ps[2].pid, newest);
  EXPECT_EQ(t3_int(w.b->sched(), drawn), 1225);
  EXPECT_EQ(t3_int(w.b->sched(), newer), 1225);
  EXPECT_EQ(w.b->sched().get_process_info(drawn)->step_count,
            w.b->sched().get_process_info(newer)->step_count);
  EXPECT_EQ(w.b->sched().get_process_info(drawn)->owner, "doc.t");
  const std::optional<se::directory_entry> e = w.dir().find(drawn);
  ASSERT_TRUE(e);
  EXPECT_EQ(e->group, w.b->route());
  EXPECT_EQ(w.b->sched().move_counters().spawned, 1u);
  EXPECT_EQ(w.b->sched().live_processes(), 0u);
  EXPECT_TRUE(w.b->sched().reap(drawn));
  EXPECT_FALSE(w.dir().find(drawn)); // its reap erased it, as any other's
}

// Spawn entries posted from another thread while the target pumps: each made, in pid order, none
// lost (TSan: every handoff through the ingress mutex).
TEST(MovesT, SpawnEntriesPostedFromAnotherThreadWhileItPumps) {
  t3_world w;
  std::atomic<int> placed{0};
  std::vector<int> pids;
  std::thread poster([&] {
    for (int i = 0; i < 40; ++i) {
      const int pid = w.draw();
      pids.push_back(pid);
      w.dir().add(pid, w.b->route(), "");
      auto pp = t3_spawn(pid, "(* " + std::to_string(i) + " 2)");
      pp->placed = [&](int, bool created) { placed.fetch_add(created ? 1 : 1000); };
      EXPECT_TRUE(w.b->sched().post_process(std::move(pp)));
    }
  });
  const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(60); // a hang guard
  while (placed.load() < 40 && std::chrono::steady_clock::now() < give_up)
    t3_world::pump(*w.b);
  poster.join();
  t3_world::pump(*w.b);
  EXPECT_EQ(placed.load(), 40);
  EXPECT_TRUE(w.b->sched().check_tables());
  for (int i = 0; i < 40; ++i)
    EXPECT_EQ(t3_int(w.b->sched(), pids[i]), 2 * i) << pids[i];
}

// post_process refuses (false, nothing run, placed never called, the entry left with its poster)
// once the target is routed out or being destroyed; a refused entry leaves no directory change of
// its own.
TEST(MovesT, PostProcessRefusesUnlessOpen) {
  t3_world w;
  w.b->sched().leave_router(); // a teardown's first step: routed out
  bool ran = false;
  t3_log log;
  auto pp = t3_spawn(w.draw(), "1");
  pp->under_lock = [&] { ran = true; };
  pp->placed = log.on_placed();
  const se::posted_process *const entry = pp.get();
  EXPECT_FALSE(w.b->sched().post_process(std::move(pp)));
  EXPECT_EQ(pp.get(), entry); // not taken: the poster keeps it
  EXPECT_FALSE(ran);
  EXPECT_TRUE(log.placed.empty());
  EXPECT_EQ(w.b->sched().live_processes(), 0u);

  // Being destroyed: a done the destructor calls posts one, refused.
  auto s = std::make_unique<se::async_scheduler>();
  se::async_scheduler *raw = s.get();
  bool refused_in_destroy = false;
  se::control_cmd kill;
  kill.what = se::control_cmd::kind::kill;
  kill.done = [&](bool) {
    auto late = t3_spawn(77777, "1");
    late->under_lock = [&] { ran = true; };
    refused_in_destroy = !raw->post_process(std::move(late));
  };
  ASSERT_TRUE(s->post_control(12345, std::move(kill)));
  s.reset();
  EXPECT_TRUE(refused_in_destroy);
  EXPECT_FALSE(ran);
}

// A spawn entry applied while its owner's gate is closing is refused (S3-Q10): its directory entry
// erased, its end hook told (a stand-in, killed owner_reaped), placed(pid, false), counted, and the
// gate left once.
TEST(MovesT, ASpawnEntryAtAClosingGateIsRefused) {
  t3_world w;
  t3_log log;
  const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.g");
  const int pid = w.draw();
  w.dir().add(pid, w.b->route(), "doc.g");
  ASSERT_TRUE(gate->enter());
  se::execute_options o;
  o.owner = "doc.g";
  o.on_end = log.on_end();
  auto pp = t3_spawn(pid, "(+ 1 2)", o);
  pp->gate = gate;
  pp->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  gate->close();
  t3_world::pump(*w.b);
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{pid, false}}));
  ASSERT_EQ(log.ended.size(), 1u);
  EXPECT_EQ(std::get<0>(log.ended[0]), pid);
  EXPECT_EQ(std::get<1>(log.ended[0]), se::process_status::killed);
  EXPECT_EQ(std::get<2>(log.ended[0]), "owner_reaped");
  EXPECT_FALSE(w.dir().find(pid));
  EXPECT_FALSE(w.b->sched().get_process_info(pid));
  EXPECT_EQ(gate->in_flight(), 0u);
  EXPECT_EQ(w.b->sched().move_counters().spawn_refused, 1u);
  EXPECT_EQ(w.b->sched().live_processes(), 0u);
  gate->reopen();
}

// A spawn entry queued at a group destroyed before it drains is refused by the destructor: no
// directory entry left, placed(pid, false), its end hook told.
TEST(MovesT, ASpawnEntryQueuedAtADestroyedGroupIsRefused) {
  t3_world w;
  t3_log log;
  const int pid = w.draw();
  w.dir().add(pid, w.b->route(), "");
  se::execute_options o;
  o.on_end = log.on_end();
  auto pp = t3_spawn(pid, "(+ 1 2)", o);
  pp->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  w.b.reset();
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{pid, false}}));
  ASSERT_EQ(log.ended.size(), 1u);
  EXPECT_EQ(std::get<2>(log.ended[0]), "killed_by_user");
  EXPECT_FALSE(w.dir().find(pid));
}

// A spawn entry whose child can't be made (a script read at submit, with a syntax error) is
// refused, never dropped, and the drain goes on (R3-mid D-1: the error is the poster's, not the
// group's): placed and on_end hear it with the parser's message, and the entry behind it is made
// in the same drain. One behind an entry that throws (the throw rule) is put back, and the next
// drain makes it.
TEST(MovesT, ASpawnEntryThatCannotBeMadeIsRefusedAndOneBehindAThrowIsKept) {
  se::async_scheduler sched; // parse_options{}: a script is read at submit
  t3_log log;
  se::execute_options o;
  o.on_end = log.on_end();
  auto bad = t3_spawn(5001, "(+ 1", o);
  bad->placed = log.on_placed();
  ASSERT_TRUE(sched.post_process(std::move(bad)));
  auto next = t3_spawn(5003, "(+ 2 3)");
  next->placed = log.on_placed();
  ASSERT_TRUE(sched.post_process(std::move(next)));
  EXPECT_NO_THROW(sched.drain_ingress());
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{5001, false}, {5003, true}}));
  ASSERT_EQ(log.ended.size(), 1u);
  EXPECT_EQ(std::get<0>(log.ended[0]), 5001);
  EXPECT_EQ(std::get<1>(log.ended[0]), se::process_status::killed);
  EXPECT_NE(std::get<2>(log.ended[0]), "");
  EXPECT_NE(std::get<2>(log.ended[0]), "internal error"); // the parser's message
  EXPECT_EQ(sched.move_counters().spawn_refused, 1u);
  EXPECT_EQ(sched.move_counters().spawned, 1u);
  EXPECT_EQ(sched.ingress_counters().throw_dropped, 0u);
  EXPECT_EQ(sched.live_processes(), 1u);
  sched.sync_run();
  EXPECT_EQ(t3_int(sched, 5003), 5);

  ASSERT_TRUE(sched.post_control(
      -1, query([](se::scheduler_base &) { throw std::runtime_error("the query threw"); })));
  auto kept = t3_spawn(5002, "(+ 40 2)");
  kept->placed = log.on_placed();
  ASSERT_TRUE(sched.post_process(std::move(kept)));
  EXPECT_THROW(sched.drain_ingress(), std::runtime_error);
  EXPECT_EQ(log.placed.size(), 2u); // not yet: put back
  EXPECT_TRUE(sched.has_pending_ingress());
  sched.drain_ingress();
  EXPECT_EQ(log.placed.back(), std::make_pair(5002, true));
  sched.sync_run();
  EXPECT_EQ(t3_int(sched, 5002), 42);
}

// A spawn entry whose script doesn't parse, posted to a group a pool pumps, costs the group
// nothing (R3-mid D-1): its pump does not fail, and the process already running there runs on to
// its result. (Before the fix the drain rethrew the parse error, the pump failed, and the pool
// killed every process in the group with "internal error", GR-12.)
TEST(MovesT, ABadSpawnEntryLeavesAPoolPumpedGroupRunning) {
  t3_world w;
  t3_log log;
  const int running = w.b->execute(std::string(
      "(begin (set s 0) (set i 0) (while (< i 2000) (set s (+ s i)) (set i (+ i 1))) s)"));
  const int drawn = w.draw();
  w.dir().add(drawn, w.b->route(), "");
  auto bad = t3_spawn(drawn, "(+ 1");
  bad->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(bad)));
  se::exec_group *const g = w.b.get();
  const auto pump = [&] {
    return w.app.exec_pool().pump_all(std::span<se::exec_group *const>(&g, 1),
                                      se::pump_budget{200, kT3Inf},
                                      std::chrono::steady_clock::time_point::max());
  };
  EXPECT_TRUE(pump().empty()); // no group failed
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{drawn, false}}));
  EXPECT_FALSE(w.dir().find(drawn)); // the refusal erased the poster's entry
  std::optional<se::process_info> p = w.b->sched().get_process_info(running);
  ASSERT_TRUE(p);
  EXPECT_FALSE(se::is_finished(p->status)) << "the first pump ran it to its end: raise the loop";
  for (int i = 0; i < 10000 && !se::is_finished(p->status); ++i) {
    EXPECT_TRUE(pump().empty());
    p = w.b->sched().get_process_info(running);
    ASSERT_TRUE(p);
  }
  EXPECT_EQ(p->status, se::process_status::terminated);
  EXPECT_EQ(t3_int(w.b->sched(), running), 1999000);
}

// An adopt is taken at its own pid, below the target's newest, in order; its rebind hears the
// target group; it runs to its result there; placed(pid, true); counted; its directory entry (the
// post's under_lock wrote it, as a move's moves it) names the target.
TEST(MovesT, AnAdoptIsTakenAtItsPid) {
  t3_world w;
  t3_log log;
  const int pid = w.draw();
  const int newest = w.b->execute(std::string("(+ 1 2)"));
  se::process_ptr p = t3_loose(pid, se::frozen_builtins(w.app), "(* 6 7)");
  se::exec_group *rebound = nullptr;
  p->rebind = [&](se::exec_group &g) { rebound = &g; };
  p->inherited_priority = 3; // reset by the adopt
  auto pp = t3_adopt(std::move(p), w.b.get());
  pp->under_lock = [&] { w.dir().add(pid, w.b->route(), ""); };
  pp->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  EXPECT_EQ(w.b->sched().live_processes(), 2u); // newest, and the adopt from its post (R3b-1)
  t3_world::pump(*w.b);
  EXPECT_EQ(rebound, w.b.get());
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{pid, true}}));
  EXPECT_TRUE(w.b->sched().check_tables());
  const std::vector<se::process_info> ps = w.b->sched().list_processes();
  ASSERT_EQ(ps.size(), 2u);
  EXPECT_EQ(ps[0].pid, pid);
  EXPECT_EQ(ps[1].pid, newest);
  EXPECT_EQ(t3_int(w.b->sched(), pid), 42);
  EXPECT_EQ(w.b->sched().move_counters().adopted, 1u);
  ASSERT_TRUE(w.dir().find(pid));
  EXPECT_EQ(w.dir().find(pid)->group, w.b->route());
  EXPECT_TRUE(w.b->sched().reap(pid));
  EXPECT_FALSE(w.dir().find(pid));
}

// An adopt applied while its owner's gate is closing is killed there as kill kills it (S3-Q10):
// its end hook runs, placed(pid, false), counted, the gate left; its directory entry goes at its
// reap.
TEST(MovesT, AnAdoptAtAClosingGateIsKilled) {
  t3_world w;
  t3_log log;
  const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.g");
  const int pid = w.draw();
  se::process_ptr p = t3_loose(pid, se::frozen_builtins(w.app), "(* 6 7)");
  p->owner = "doc.g";
  bool rebound = false;
  p->rebind = [&](se::exec_group &) { rebound = true; };
  p->on_end = log.on_end();
  ASSERT_TRUE(gate->enter());
  auto pp = t3_adopt(std::move(p), w.b.get());
  pp->gate = gate;
  pp->under_lock = [&] { w.dir().add(pid, w.b->route(), "doc.g"); };
  pp->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  gate->close();
  t3_world::pump(*w.b);
  EXPECT_FALSE(rebound);
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{pid, false}}));
  ASSERT_EQ(log.ended.size(), 1u);
  EXPECT_EQ(std::get<1>(log.ended[0]), se::process_status::killed);
  EXPECT_EQ(std::get<2>(log.ended[0]), "owner_reaped");
  EXPECT_EQ(w.b->sched().get_process_info(pid)->status, se::process_status::killed);
  EXPECT_EQ(w.b->sched().move_counters().adopt_killed, 1u);
  EXPECT_EQ(gate->in_flight(), 0u);
  EXPECT_EQ(w.b->sched().live_processes(), 0u);
  EXPECT_TRUE(w.dir().find(pid));
  EXPECT_TRUE(w.b->sched().reap(pid));
  EXPECT_FALSE(w.dir().find(pid));
  gate->reopen();
}

// An adopt that throws (its rebind, a natural fault) is killed with "internal error", never
// dropped (the throw rule's drain throws): its end hook runs, placed(pid, false), counted.
TEST(MovesT, AnAdoptWhoseRebindThrowsIsKilledNotDropped) {
  t3_world w;
  t3_log log;
  const int pid = w.draw();
  se::process_ptr p = t3_loose(pid, se::frozen_builtins(w.app), "(* 6 7)");
  p->rebind = [](se::exec_group &) { throw std::runtime_error("rebind failed"); };
  p->on_end = log.on_end();
  auto pp = t3_adopt(std::move(p), w.b.get());
  pp->under_lock = [&] { w.dir().add(pid, w.b->route(), ""); };
  pp->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  EXPECT_THROW(w.b->sched().drain_ingress(), std::runtime_error);
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{pid, false}}));
  ASSERT_EQ(log.ended.size(), 1u);
  EXPECT_EQ(std::get<2>(log.ended[0]), "internal error");
  EXPECT_EQ(w.b->sched().get_exit_error(pid).value_or(""), "internal error");
  EXPECT_EQ(w.b->sched().move_counters().adopt_killed, 1u);
  EXPECT_EQ(w.b->sched().ingress_counters().throw_dropped, 0u);
  EXPECT_EQ(w.b->sched().live_processes(), 0u);
  EXPECT_TRUE(w.b->sched().check_tables());
}

// An adopt queued at a group destroyed before it drains is killed by the destructor, as the
// group's own processes are: its end hook runs, placed(pid, false), and its directory entry
// (which named the destroyed group) is gone.
TEST(MovesT, AnAdoptQueuedAtADestroyedGroupIsKilled) {
  t3_world w;
  t3_log log;
  const int pid = w.draw();
  se::process_ptr p = t3_loose(pid, se::frozen_builtins(w.app), "(* 6 7)");
  p->rebind = [](se::exec_group &) {};
  p->on_end = log.on_end();
  std::weak_ptr<se::process> watch = p;
  auto pp = t3_adopt(std::move(p), w.b.get());
  pp->under_lock = [&] { w.dir().add(pid, w.b->route(), ""); };
  pp->placed = log.on_placed();
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  w.b.reset();
  EXPECT_EQ(log.placed, (std::vector<std::pair<int, bool>>{{pid, false}}));
  ASSERT_EQ(log.ended.size(), 1u);
  EXPECT_EQ(std::get<1>(log.ended[0]), se::process_status::killed);
  EXPECT_EQ(std::get<2>(log.ended[0]), "killed_by_user");
  EXPECT_FALSE(w.dir().find(pid));
  EXPECT_TRUE(watch.expired()); // freed with the entry (ASan: nothing leaked)
}

// The end hook (S3-Q7) runs once on every end, on the ending thread: a finish, a failure, a kill.
// A fork child gets none of its parent's; a restored process keeps none.
TEST(MovesT, TheEndHookRunsOnceOnEveryEnd) {
  se::async_scheduler sched;
  t3_log log;
  se::execute_options o;
  o.on_end = log.on_end();
  const int done = sched.execute(std::string("(+ 1 2)"), o);
  const int failed = sched.execute(std::string("zz-unbound"), o);
  const int killed = sched.execute(std::string("(begin (set i 0) (while #t (set i (+ i 1))))"), o);
  const int forked = sched.fork(killed);
  ASSERT_GT(forked, 0);
  EXPECT_EQ(sched.live_processes(), 4u);
  for (int i = 0; i < 20; ++i)
    sched.sync_step();
  ASSERT_TRUE(sched.kill(killed));
  ASSERT_TRUE(sched.kill(forked));
  EXPECT_FALSE(sched.kill(killed));
  EXPECT_EQ(sched.live_processes(), 0u);
  std::map<int, std::pair<se::process_status, int>> seen; // pid -> (status, calls)
  for (const auto &[pid, st, why] : log.ended) {
    seen[pid].first = st;
    ++seen[pid].second;
  }
  EXPECT_EQ(seen.size(), 3u); // not the fork child
  EXPECT_EQ(seen[done], std::make_pair(se::process_status::terminated, 1));
  EXPECT_EQ(seen[failed], std::make_pair(se::process_status::failed, 1));
  EXPECT_EQ(seen[killed], std::make_pair(se::process_status::killed, 1));
  EXPECT_EQ(seen.count(forked), 0u);

  se::process_ptr p = t3_loose(0, se::builtins::make_default_environment(), "(+ 1 2)");
  p->on_end = log.on_end();
  p->rebind = [](se::exec_group &) {};
  const int restored = sched.restore(std::move(p));
  EXPECT_EQ(sched.live_processes(), 1u);
  sched.sync_run();
  EXPECT_EQ(t3_int(sched, restored), 3);
  EXPECT_EQ(log.ended.size(), 3u);
  EXPECT_EQ(sched.live_processes(), 0u);
}

} // namespace

// --- S3a.4: can_move's checks, the move control, detach and adopt, forwarding ---
//
// The cases marked "(the walk)" need S3a.1's isolation walk to find a process isolated: on
// S3a.0's stub every move is refused as shared, and they fail until the walk is merged.

namespace {

// A movable process of `g`, its env private over the app's frozen builtins (isolated, by the
// walk), its rebind set by hand.
int t4_movable(t3_world &w, se::exec_group &g, const std::string &script,
               se::execute_options o = {}) {
  o.env = se::environment::extend(se::frozen_builtins(w.app));
  if (!o.rebind)
    o.rebind = [](se::exec_group &) {};
  return g.execute(script, o);
}

// What a move control's done and on_adopt heard.
struct t4_move {
  std::optional<bool> done;
  std::vector<std::pair<int, bool>> adopted;
};

se::control_cmd t4_move_cmd(se::exec_group *to, const se::group_ref &handle, t4_move &m) {
  se::control_cmd cmd;
  cmd.what = se::control_cmd::kind::move;
  cmd.move = std::make_shared<se::move_order>();
  cmd.move->to = to;
  cmd.move->to_handle = handle;
  cmd.move->on_adopt = [&m](int pid, bool adopted) { m.adopted.emplace_back(pid, adopted); };
  cmd.done = [&m](bool r) { m.done = r; };
  return cmd;
}

bool t4_post_move(se::exec_group &from, int pid, se::exec_group &to, t4_move &m) {
  return from.sched().post_control(pid, t4_move_cmd(&to, to.route(), m));
}

se::control_cmd t4_kill(std::optional<bool> &done) {
  se::control_cmd k;
  k.what = se::control_cmd::kind::kill;
  k.done = [&done](bool r) { done = r; };
  return k;
}

const char *const kT4Loop = "(begin (set s 0) (set i 0) (while (< i 300) (set s (+ s i)) "
                            "(set i (+ i 1))) s)";

} // namespace

// Each single check names its refusal (S3-Q7), and can_move composes them in move_refusal's order.
TEST(MovesT, EachSingleCheckNamesItsRefusal) {
  t3_world w;
  se::async_scheduler &a = w.a->sched();
  const int ended = t4_movable(w, *w.a, "1");
  t3_world::pump(*w.a);
  EXPECT_EQ(a.can_move(99999), se::move_refusal::unknown);
  EXPECT_EQ(a.can_move(ended), se::move_refusal::not_ready);
  const int paused = t4_movable(w, *w.a, "1");
  ASSERT_TRUE(a.pause(paused));
  EXPECT_EQ(a.can_move(paused), se::move_refusal::not_ready);
  const int sleeping = t4_movable(w, *w.a, "1");
  ASSERT_TRUE(a.sleep(sleeping, 1000.0));
  EXPECT_EQ(a.can_move(sleeping), se::move_refusal::not_ready);
  const int plain = w.a->execute(std::string("1"));
  EXPECT_EQ(a.can_move(plain), se::move_refusal::not_movable);
  se::execute_options completes;
  completes.on_complete = [](se::value_t) {};
  EXPECT_EQ(a.can_move(t4_movable(w, *w.a, "1", completes)), se::move_refusal::on_complete);
  const int calling = t4_movable(w, *w.a, "1");
  a.track_async_call(std::make_shared<se::async_call>("probe", calling));
  EXPECT_EQ(a.can_move(calling), se::move_refusal::async_call);
  const int parent = t4_movable(w, *w.a, "1");
  const int child = a.fork(parent);
  ASSERT_GT(child, 0);
  EXPECT_EQ(a.can_move(parent), se::move_refusal::fork_family);
  EXPECT_EQ(a.can_move(child), se::move_refusal::fork_family);
  se::execute_options charged;
  charged.account = std::make_shared<se::frame_account>();
  const int sharer = t4_movable(w, *w.a, "1", charged);
  EXPECT_EQ(a.can_move(sharer), se::move_refusal::none);
  t4_movable(w, *w.a, "1", charged);
  EXPECT_EQ(a.can_move(sharer), se::move_refusal::shared_account);
  se::execute_options owned;
  owned.owner = "doc.c";
  const int owner = t4_movable(w, *w.a, "1", owned);
  const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.c");
  gate->close();
  EXPECT_EQ(a.can_move(owner), se::move_refusal::owner_closing);
  gate->reopen();
  EXPECT_EQ(a.can_move(owner), se::move_refusal::none); // the walk is the detach's, not can_move's

  // The single checks on a process made apart, its fields set by hand.
  se::process_ptr p = t3_loose(0, se::frozen_builtins(w.app), "1");
  p->watch_handlers[1] = {};
  EXPECT_EQ(a.check_watches(*p), se::move_refusal::watches);
  p->watch_handlers.clear();
  p->pending_watch_events.push_back({1});
  EXPECT_EQ(a.check_watches(*p), se::move_refusal::watches);
  p->pending_watch_events.clear();
  p->in_watch_handler = true;
  EXPECT_EQ(a.check_watches(*p), se::move_refusal::watches);
  p->in_watch_handler = false;
  EXPECT_EQ(a.check_watches(*p), se::move_refusal::none);
  p->lock_waiting = true;
  EXPECT_EQ(a.check_locks(*p), se::move_refusal::lock_wait);
  p->lock_waiting = false;
  p->locks = std::make_shared<se::detail::process_locks>();
  p->locks->ticket = 7;
  EXPECT_EQ(a.check_locks(*p), se::move_refusal::lock_wait);
  p->locks->ticket.reset();
  p->locks->holds.emplace_back();
  EXPECT_EQ(a.check_locks(*p), se::move_refusal::none); // holders move since S3c (S3-Q8)
  p->locks->holds.clear();
  EXPECT_EQ(a.check_locks(*p), se::move_refusal::none);
  p->state.data_work = std::make_shared<se::pending_data_work>();
  EXPECT_EQ(a.check_data_work(*p), se::move_refusal::data_work);
  p->state.data_work->what = se::pending_data_work::kind::heap_measure;
  EXPECT_EQ(a.check_data_work(*p), se::move_refusal::data_work); // a lone measurement too (S3a.0a)
  p->state.data_work.reset();
  EXPECT_EQ(a.check_data_work(*p), se::move_refusal::none);
  se::parse_options slices;
  slices.step_tokens = 16;
  p->state = se::stackless_evaluator(se::frozen_builtins(w.app))
                 .create_state(std::string("(+ 1 2)"), nullptr, slices);
  EXPECT_EQ(a.check_data_work(*p), se::move_refusal::reading);
  EXPECT_EQ(a.check_not_current(*p), se::move_refusal::none);

  // From inside its own step the process is current (it is running too: current is named first).
  se::async_scheduler s;
  const se::environment_ptr own = se::environment::extend(se::builtins::make_default_environment());
  std::string seen;
  se::builtins::register_fn(own, "check-self", [&](se::call_args) -> se::value_t {
    seen = se::to_string(s.can_move(s.current_pid()));
    return se::nil_value();
  });
  se::execute_options self;
  self.env = own;
  self.rebind = [](se::exec_group &) {};
  s.execute(std::string("(check-self)"), self);
  s.sync_run();
  EXPECT_EQ(seen, "current");

  // The target's check: the same lock manager, compared without building one.
  std::unique_ptr<se::exec_group> c = w.make("c");
  EXPECT_EQ(a.check_target(c->sched()), se::move_refusal::none);
  se::async_scheduler bare; // no home yet: a private manager to come
  EXPECT_EQ(a.check_target(bare), se::move_refusal::other_manager);
  EXPECT_FALSE(bare.has_lock_home());
  c->sched().set_lock_manager(std::make_shared<se::lock_manager>());
  EXPECT_EQ(a.check_target(c->sched()), se::move_refusal::other_manager);

  ASSERT_TRUE(a.kill(calling)); // its call cancelled
}

// The move control refuses a bad order whole (no target, a target not its handle's group, this
// group itself) and a pid it can't move, done(false), the process unaffected; pid -1 with
// nothing movable is no refusal.
TEST(MovesT, TheMoveControlRefusesABadOrder) {
  t3_world w;
  const int pid = t4_movable(w, *w.a, "(+ 1 2)");
  t4_move none, wrong, self, unknown, all;
  ASSERT_TRUE(w.a->sched().post_control(pid, t4_move_cmd(nullptr, w.b->route(), none)));
  ASSERT_TRUE(w.a->sched().post_control(pid, t4_move_cmd(w.a.get(), w.b->route(), wrong)));
  ASSERT_TRUE(w.a->sched().post_control(pid, t4_move_cmd(w.a.get(), w.a->route(), self)));
  ASSERT_TRUE(t4_post_move(*w.a, 99999, *w.b, unknown));
  w.a->sched().drain_ingress();
  for (const t4_move *m : {&none, &wrong, &self, &unknown}) {
    EXPECT_EQ(m->done, std::optional<bool>(false));
    EXPECT_TRUE(m->adopted.empty());
  }
  EXPECT_EQ(w.a->sched().move_counters().moves_refused, 4u);
  ASSERT_TRUE(w.a->sched().pause(pid));
  ASSERT_TRUE(t4_post_move(*w.a, -1, *w.b, all)); // nothing ready and movable
  w.a->sched().drain_ingress();
  EXPECT_EQ(all.done, std::optional<bool>(false));
  EXPECT_EQ(w.a->sched().move_counters().moves_refused, 4u);
  ASSERT_TRUE(w.a->sched().resume(pid));
  t3_world::pump(*w.a);
  EXPECT_EQ(t3_int(w.a->sched(), pid), 3);
  EXPECT_EQ(w.a->sched().move_counters().moves, 0u);
}

// A process the walk finds shared (its env extends the scheduler's own global env, which the
// scheduler holds) is refused as shared, and runs on where it was, its directory entry untouched.
TEST(MovesT, AMoveTheWalkRefusesLeavesItWhereItWas) {
  t3_world w;
  se::execute_options o;
  o.rebind = [](se::exec_group &) {};
  const int pid = w.a->execute(std::string(kT4Loop), o);
  t4_move m;
  ASSERT_TRUE(t4_post_move(*w.a, pid, *w.b, m));
  w.a->sched().drain_ingress();
  EXPECT_EQ(m.done, std::optional<bool>(false));
  EXPECT_EQ(w.a->sched().move_counters().moves_refused, 1u);
  EXPECT_EQ(w.dir().find(pid)->group, w.a->route());
  EXPECT_TRUE(w.a->sched().check_tables());
  t3_world::pump(*w.a);
  EXPECT_EQ(t3_int(w.a->sched(), pid), 44850);
}

// (the walk) A ready process moved mid-run: detached in the source's drain (done(true), the
// directory naming the target at once, the gate counting it), adopted in the target's (on_adopt,
// rebind with the target), where it finishes with the same result and steps as an unmoved twin,
// keeping its pid and owner. No step is charged for the move.
TEST(MovesT, AMoveBetweenTwoGroupsKeepsItsPidResultAndSteps) {
  t3_world w;
  se::exec_group *rebound = nullptr;
  se::execute_options o;
  o.owner = "doc.m";
  const int twin = t4_movable(w, *w.a, kT4Loop, o);
  o.rebind = [&](se::exec_group &g) { rebound = &g; };
  const int moved = t4_movable(w, *w.a, kT4Loop, o);
  w.a->pump(se::pump_budget{40, kT3Inf}); // both part way, ready
  ASSERT_EQ(w.a->sched().get_process_info(moved)->status, se::process_status::ready);
  const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.m");
  t4_move m;
  ASSERT_TRUE(t4_post_move(*w.a, moved, *w.b, m));
  w.a->sched().drain_ingress();
  ASSERT_EQ(m.done, std::optional<bool>(true));
  EXPECT_TRUE(m.adopted.empty());
  EXPECT_FALSE(w.a->sched().get_process_info(moved));
  EXPECT_TRUE(w.a->sched().check_tables());
  ASSERT_TRUE(w.dir().find(moved));
  EXPECT_EQ(w.dir().find(moved)->group, w.b->route());
  EXPECT_EQ(w.dir().find(moved)->owner, "doc.m");
  EXPECT_EQ(gate->in_flight(), 1u);
  EXPECT_EQ(w.a->sched().live_processes(), 1u);
  EXPECT_EQ(w.a->sched().move_counters().moves, 1u);
  t3_world::pump(*w.b);
  EXPECT_EQ(m.adopted, (std::vector<std::pair<int, bool>>{{moved, true}}));
  EXPECT_EQ(rebound, w.b.get());
  EXPECT_EQ(gate->in_flight(), 0u);
  EXPECT_EQ(w.b->sched().move_counters().adopted, 1u);
  t3_world::pump(*w.a);
  EXPECT_EQ(t3_int(w.b->sched(), moved), 44850);
  EXPECT_EQ(t3_int(w.a->sched(), twin), 44850);
  EXPECT_EQ(w.b->sched().get_process_info(moved)->step_count,
            w.a->sched().get_process_info(twin)->step_count);
  EXPECT_EQ(w.b->sched().get_process_info(moved)->owner, "doc.m");
  EXPECT_TRUE(w.b->sched().check_tables());
}

// (the walk) The moved-to map: a control posted to the source after the detach (its poster looked
// the pid up before the directory moved) is posted on at once (R3-mid C-2) and lands at the
// target, behind the adopt; one posted to the target after the move queues behind the adopt too.
// One for a target that is gone is refused at the source, done(false).
TEST(MovesT, AControlForAMovedPidIsForwarded) {
  t3_world w;
  const int pid = t4_movable(w, *w.a, kT4Loop);
  const int pid2 = t4_movable(w, *w.a, kT4Loop);
  t4_move m, m2;
  ASSERT_TRUE(t4_post_move(*w.a, pid, *w.b, m));
  w.a->sched().drain_ingress();
  ASSERT_EQ(m.done, std::optional<bool>(true));
  std::optional<bool> killed;
  ASSERT_TRUE(w.a->sched().post_control(pid, t4_kill(killed)));
  EXPECT_FALSE(w.a->sched().has_pending_control()); // b's now
  EXPECT_TRUE(w.b->sched().has_pending_control());
  w.a->sched().drain_ingress();
  EXPECT_FALSE(killed.has_value()); // its done went with it
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 1u);
  t3_world::pump(*w.b);
  EXPECT_EQ(m.adopted, (std::vector<std::pair<int, bool>>{{pid, true}}));
  EXPECT_EQ(killed, std::optional<bool>(true));
  EXPECT_EQ(w.b->sched().get_process_info(pid)->status, se::process_status::killed);

  // Through the router after the move: the directory names the target, behind the adopt.
  std::unique_ptr<se::exec_group> c = w.make("c");
  ASSERT_TRUE(t4_post_move(*w.a, pid2, *c, m2));
  w.a->sched().drain_ingress();
  ASSERT_EQ(m2.done, std::optional<bool>(true));
  std::optional<bool> routed;
  ASSERT_TRUE(w.app.exec_router().post_control(pid2, t4_kill(routed)));
  t3_world::pump(*c);
  EXPECT_EQ(m2.adopted, (std::vector<std::pair<int, bool>>{{pid2, true}}));
  EXPECT_EQ(routed, std::optional<bool>(true));

  // The target gone: refused here, its done told at once.
  c.reset();
  std::optional<bool> late;
  EXPECT_FALSE(w.a->sched().post_control(pid2, t4_kill(late)));
  EXPECT_EQ(late, std::optional<bool>(false));
  EXPECT_FALSE(w.a->sched().has_pending_control());
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 2u); // sent on, then refused there
}

// (the walk) A move of pid -1 detaches each movable ready process, in pid order; the others stay.
TEST(MovesT, AMoveOfEveryProcessTakesEachMovableReadyOne) {
  t3_world w;
  const int p1 = t4_movable(w, *w.a, "(+ 1 1)");
  const int plain = w.a->execute(std::string("(+ 2 2)"));
  const int p2 = t4_movable(w, *w.a, "(+ 3 3)");
  const int held = t4_movable(w, *w.a, "(+ 4 4)");
  ASSERT_TRUE(w.a->sched().pause(held));
  const int p3 = t4_movable(w, *w.a, "(+ 5 5)");
  t4_move m;
  ASSERT_TRUE(t4_post_move(*w.a, -1, *w.b, m));
  w.a->sched().drain_ingress();
  EXPECT_EQ(m.done, std::optional<bool>(true));
  EXPECT_EQ(w.a->sched().move_counters().moves, 3u);
  EXPECT_EQ(w.a->sched().move_counters().moves_refused, 0u);
  t3_world::pump(*w.b);
  EXPECT_EQ(m.adopted, (std::vector<std::pair<int, bool>>{{p1, true}, {p2, true}, {p3, true}}));
  EXPECT_EQ(t3_int(w.b->sched(), p3), 10);
  EXPECT_TRUE(w.a->sched().get_process_info(plain));
  EXPECT_TRUE(w.a->sched().get_process_info(held));
}

// (the walk) A message delivered in the drain that applies the move holds no owner there once
// applied: the waiting process's frame alone holds it, so the walk finds it isolated and the move
// goes through (it was refused as sharing a dict, its frame's result, while the drain's batch
// still held the message).
TEST(MovesT, AMoveInTheDrainThatDeliversItsMessage) {
  t3_world w;
  // Its intrinsics bound to a context of its own, which only it keeps alive; its base frozen.
  auto ctx = std::make_shared<se::intrinsics_context>();
  se::intrinsics_context *const raw = ctx.get();
  raw->sched = &w.a->sched();
  raw->proc = se::make_process();
  raw->proc->pid = 0;
  se::apply_chroot(*raw, cvc::state::instance(w.app), "");
  const se::environment_ptr base = se::builtins::make_default_environment();
  se::register_intrinsics(base, raw);
  base->frozen = true;
  se::execute_options o;
  o.env = se::environment::extend(base);
  o.keep_alive = std::move(ctx);
  o.rebind = [raw](se::exec_group &g) { raw->sched = &g.sched(); };
  const int pid = w.a->execute(std::string(R"((get-attr (msg-recv "t4.k") "payload"))"), o);
  o = se::execute_options{};
  t3_world::pump(*w.a);
  ASSERT_EQ(w.a->sched().get_process_info(pid)->status, se::process_status::waiting);
  ASSERT_TRUE(w.a->sched().post_message("t4.k", envelope("hi")));
  t4_move m;
  ASSERT_TRUE(t4_post_move(*w.a, pid, *w.b, m));
  w.a->sched().drain_ingress(); // the message, then the move, in one batch
  ASSERT_EQ(m.done, std::optional<bool>(true));
  t3_world::pump(*w.b);
  EXPECT_EQ(m.adopted, (std::vector<std::pair<int, bool>>{{pid, true}}));
  const std::optional<se::value_t> r = w.b->sched().get_result(pid);
  ASSERT_TRUE(r && std::holds_alternative<std::string>(r->v));
  EXPECT_EQ(std::get<std::string>(r->v), "hi");
}

// (the walk) AD-9's shape: the moved process's frame account leaves the source, whose frame reset
// no longer touches it; the target's does.
TEST(MovesT, TheMovedAccountLeavesTheSource) {
  t3_world w;
  se::execute_options o;
  o.account = std::make_shared<se::frame_account>();
  const int pid = t4_movable(w, *w.a, kT4Loop, o);
  EXPECT_EQ(w.a->sched().accounts_seen(), 1u);
  t4_move m;
  ASSERT_TRUE(t4_post_move(*w.a, pid, *w.b, m));
  w.a->sched().drain_ingress();
  ASSERT_EQ(m.done, std::optional<bool>(true));
  EXPECT_EQ(w.a->sched().accounts_seen(), 0u);
  const std::uint64_t frames = o.account->frames.load();
  w.a->sched().wake_awaiting();
  EXPECT_EQ(o.account->frames.load(), frames);
  w.b->sched().drain_ingress();
  EXPECT_EQ(w.b->sched().accounts_seen(), 1u);
  w.b->sched().wake_awaiting();
  EXPECT_EQ(o.account->frames.load(), frames + 1);
}

// (the walk) Never dropped across a target torn down on another thread: each move either is
// refused (done(false); the process back in the source, which runs it to its end) or posted
// (done(true)), and then the dying target kills it (on_adopt(pid, false), its directory entry
// gone). Run with 4 copies on 2 cores too.
TEST(MovesT, AMoveRacingTheTargetsTeardownLosesNothing) {
  t3_world w;
  int refused = 0, posted = 0;
  for (int round = 0; round < 40; ++round) {
    std::unique_ptr<se::exec_group> c = w.make("c");
    // A heap of its own big enough that the walk takes a while: the teardown may land before the
    // detach looks at the target, during the walk (between its two looks), or after the post.
    se::execute_options o;
    o.env = se::environment::extend(se::frozen_builtins(w.app));
    o.rebind = [](se::exec_group &) {};
    std::vector<se::value_t> rows;
    for (int i = 0; i < 4000; ++i)
      rows.push_back(se::make_list({se::value_t(static_cast<int64_t>(i))}));
    o.env->set("rows", se::make_list(std::move(rows)));
    const int pid = w.a->execute(std::string(kT4Loop), o);
    o = se::execute_options{};
    t4_move m;
    ASSERT_TRUE(t4_post_move(*w.a, pid, *c, m));
    std::atomic<bool> go{false};
    std::thread killer([&] {
      while (!go.load())
        std::this_thread::yield();
      for (int s = 0; s < round % 8; ++s) // a start that varies by round
        std::this_thread::yield();
      c.reset();
    });
    go = true;
    w.a->sched().drain_ingress();
    killer.join();
    ASSERT_TRUE(m.done.has_value());
    if (!*m.done) {
      ++refused;
      EXPECT_TRUE(m.adopted.empty());
      ASSERT_TRUE(w.a->sched().get_process_info(pid));
      EXPECT_EQ(w.dir().find(pid)->group, w.a->route());
    } else {
      ++posted;
      EXPECT_EQ(m.adopted, (std::vector<std::pair<int, bool>>{{pid, false}}));
      EXPECT_FALSE(w.a->sched().get_process_info(pid));
      EXPECT_FALSE(w.dir().find(pid));
    }
    EXPECT_TRUE(w.a->sched().check_tables());
  }
  for (int n = 0; n < 100 && w.a->sched().has_runnable(); ++n) // a hang guard only
    t3_world::pump(*w.a);
  for (const se::process_info &p : w.a->sched().list_processes())
    EXPECT_EQ(p.status, se::process_status::terminated) << p.pid;
  EXPECT_EQ(refused + posted, 40);
  std::printf("a move racing its target's teardown: %d refused, %d posted\n", refused, posted);
}

// --- S3b: isolated spawns (S3.md 4) ---
//
// K's cases (S3b.7: RT-2, KO-4), written against S3b.0's declarations (spawn_set.h's rules) before
// S3b.1-S3b.4. The parents are rt_nodes (group 0, or groups attached to the pool); their owner's
// spawn set places their spawn-isolated children.

#include <cvc/core/spawn_set.h>

namespace {

std::unique_ptr<cvc::spawn_set> s3b_make_set(cvc::app &app, const std::string &owner,
                                             cvc::spawn_set::options opts) {
  try {
    return std::make_unique<cvc::spawn_set>(app, owner, std::move(opts));
  } catch (const std::exception &e) {
    ADD_FAILURE() << "spawn_set(\"" << owner << "\") threw: " << e.what();
    return nullptr;
  }
}

// `s` as a DSL string literal.
std::string s3b_lit(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// What (note-child pid) and (note-refused) recorded, from any thread.
struct s3b_noted {
  std::mutex m;
  std::vector<int> pids;
  int refused = 0;

  void bind(const environment_ptr &env) {
    builtins::register_fn(env, "note-child", [this](std::span<const value_t> a) -> value_t {
      if (a.size() != 1)
        return nil_value();
      if (const auto *pid = std::get_if<int64_t>(&a[0].v)) {
        std::lock_guard<std::mutex> lock(m);
        pids.push_back(static_cast<int>(*pid));
      }
      return a[0];
    });
    builtins::register_fn(env, "note-refused", [this](std::span<const value_t>) -> value_t {
      std::lock_guard<std::mutex> lock(m);
      ++refused;
      return nil_value();
    });
  }
  std::vector<int> get() {
    std::lock_guard<std::mutex> lock(m);
    return pids;
  }
  int refused_count() {
    std::lock_guard<std::mutex> lock(m);
    return refused;
  }
};

} // namespace

// RT-2 (td 4.15 step 5; S3-Q4's messaging): a parent in group 0, which registers no prefix, and its
// child in a spawn group (a frame set: app::exec_pump_frame pumps group 0 and the set's groups)
// exchange messages both ways: the child's send reaches the parent (a key no prefix covers is
// homed at group 0, the spawn groups being no islands), the parent's answer reaches the child's
// wait there, and the child's report on that answer reaches the parent. The router is on while
// the set lives, and off once it has gone.
TEST(Router, RT02_AGroupZeroParentMeetsItsChild) {
  rt_app a(rt_pool(2));
  rt_node g0(a.app);
  s3b_noted noted; // before the set, whose teardown kills what calls into it
  noted.bind(g0.env());
  {
    std::unique_ptr<cvc::spawn_set> set =
        s3b_make_set(a.app, "rt02", {.groups = 2, .how = cvc::spawn_set::drive::frame});
    ASSERT_TRUE(set);
    EXPECT_TRUE(a.router().active()) << "a spawn set left the router off";
    const std::string child = R"((begin (msg-send "rt2.up" "hello")
        (set m (get-attr (msg-recv "rt2.down") "payload"))
        (msg-send "rt2.back" (str-concat "child got " m)) "child done"))";
    const int pid = g0.submit("(begin (note-child (spawn-isolated " + s3b_lit(child) +
                                  ")) (set up (get-attr (msg-recv \"rt2.up\") \"payload\")) "
                                  "(msg-send \"rt2.down\" (str-concat up \" back\")) (str-concat "
                                  "up \"|\" (get-attr (msg-recv \"rt2.back\") \"payload\")))",
                              "", "rt02");
    const auto t0 = rt_clock::now();
    while (!g0.finished(pid) && rt_since(t0) < kRtCeiling)
      a.app.exec_pump_frame();
    ASSERT_TRUE(g0.finished(pid)) << "the parent never ended: " << g0.outcome(pid);
    EXPECT_EQ(g0.outcome(pid), "hello|child got hello back");
    const std::vector<int> kids = noted.get();
    ASSERT_EQ(kids.size(), 1u);
    EXPECT_FALSE(g0.sched().get_process_info(kids[0])) << "the child ran in group 0";
    const auto t1 = rt_clock::now();
    while (!set->ended(kids[0]) && rt_since(t1) < kRtCeiling)
      a.app.exec_pump_frame();
    const std::optional<published_process> row = set->ended(kids[0]);
    ASSERT_TRUE(row) << "the child's row never reached the set's ring";
    EXPECT_EQ(row->status, process_status::terminated);
    EXPECT_EQ(row->owner, "rt02");
    EXPECT_EQ(row->parent_pid, pid);
  }
  EXPECT_FALSE(a.router().active()) << "the router stayed on after the set went";
}

// KO-4 (S3-Q10): pool.kill_owner on the host thread during a spawn burst (two parents in groups
// attached to the pool, a set of four attached groups, the children busy and movable) and during
// moves (S3a's move control posted by hand from another thread, between the set's groups): the
// call returns; when it does, no process of the owner is live in any group and no spawn entry
// waits (the gate's in-flight count is 0); every child the parents were given a pid for is killed
// or was never created (refused at the gate); none is created after; every move posted was done.
TEST(Router, KO04_KillOwnerDuringSpawnsAndMoves) {
  if (!threads_compiled_in)
    GTEST_SKIP() << "no threads in this build";
  cvc::pool_options po = rt_pool(4);
  po.pump_steps = 64;
  po.pump_seconds = kRtInf;
  rt_app a(po);
  if (a.pool().threads() == 0)
    GTEST_SKIP() << "the pool has no worker";
  cvc::exec_pool &pool = a.pool();
  s3b_noted noted;
  rt_node pa(a.app, "ko04a", {}, "ko04"), pb(a.app, "ko04b", {}, "ko04");
  noted.bind(pa.env());
  noted.bind(pb.env());
  std::unique_ptr<cvc::spawn_set> set =
      s3b_make_set(a.app, "ko04", {.groups = 4, .how = cvc::spawn_set::drive::attached});
  ASSERT_TRUE(set);
  const std::vector<exec_group *> gs = set->groups();
  ASSERT_EQ(gs.size(), 4u);
  const std::string burst =
      "(begin (for i (range 400) (begin (for j (range 10) nil) (try (note-child (spawn-isolated "
      "\"(while #t nil)\")) (catch (RuntimeError e) (note-refused))))) \"burst done\")";
  const int p1 = pa.submit(burst, "", "ko04"), p2 = pb.submit(burst, "", "ko04");
  pool.attach(*pa.group());
  pool.attach(*pb.group());
  const auto service = [&] {
    set->service();
    pool.wait_for_work(0.0005);
  };
  const auto serve_until = [&](const std::function<bool()> &done) {
    const auto t0 = rt_clock::now();
    while (!done() && rt_since(t0) < kRtCeiling)
      service();
    return done();
  };
  ASSERT_TRUE(serve_until([&] { return noted.get().size() >= 24; })) << "the burst never began";

  // The mover: one move at a time, each of a child (round robin) to the next of the set's groups.
  struct move_counts {
    std::atomic<int> posted{0}, done{0}, adopted{0}, killed{0};
  };
  auto mc = std::make_shared<move_counts>();
  std::atomic<bool> stop_moves{false}, ko_returned{false};
  std::thread mover([&] {
    for (std::size_t next = 0; !stop_moves.load();) {
      if (mc->done.load() < mc->posted.load()) {
        std::this_thread::yield(); // the last move's done first
        continue;
      }
      const std::vector<int> pids = noted.get();
      const int pid = pids[next++ % pids.size()];
      const std::optional<directory_entry> e = a.router().directory().find(pid);
      int k = -1;
      for (std::size_t i = 0; e && i < gs.size(); ++i)
        if (e->group == gs[i]->route())
          k = static_cast<int>(i);
      if (k < 0)
        continue;
      exec_group *const to = gs[(k + 1) % gs.size()];
      control_cmd mv;
      mv.what = control_cmd::kind::move;
      mv.move = std::make_shared<move_order>();
      mv.move->to = to;
      mv.move->to_handle = to->route();
      mv.move->on_adopt = [mc](int, bool ok) { ++(ok ? mc->adopted : mc->killed); };
      mv.done = [mc](bool) { ++mc->done; };
      ++mc->posted;
      if (!e->group.post_control(pid, std::move(mv)))
        --mc->posted;
    }
  });
  std::thread watchdog([&] {
    if (!rt_wait_for([&] { return ko_returned.load() || stop_moves.load(); }, 2 * kRtCeiling)) {
      std::fprintf(stderr, "KO-4: pool.kill_owner never returned (hung)\n");
      std::abort();
    }
  });
  struct joiner {
    std::atomic<bool> &stop;
    std::thread &a, &b;
    ~joiner() {
      stop.store(true);
      if (a.joinable())
        a.join();
      if (b.joinable())
        b.join();
    }
  } join_both{stop_moves, mover, watchdog};
  const bool moving = serve_until([&] { return mc->posted.load() >= 8; });
  EXPECT_TRUE(moving) << "the mover posted no move";

  std::size_t placed_at_kill = noted.get().size();
  bool returned = false;
  try {
    pool.kill_owner("ko04");
    returned = true;
  } catch (const std::exception &e) {
    ADD_FAILURE() << "kill_owner threw: " << e.what();
  }
  ko_returned.store(true);
  ASSERT_TRUE(returned);
  // At its return: nothing of the owner live, no spawn entry waiting, nothing in flight.
  std::size_t live = pa.sched().live_processes() + pb.sched().live_processes();
  std::uint64_t spawned = 0;
  for (exec_group *g : gs) {
    live += g->sched().live_processes();
    spawned += g->sched().move_counters().spawned;
  }
  EXPECT_EQ(live, 0u) << "a process of the owner was live, or a spawn entry waited";
  EXPECT_EQ(a.router().owner_gate("ko04")->in_flight(), 0u);
  stop_moves.store(true);
  mover.join();
  watchdog.join();

  // Later: still none live, none created since; each child killed or never created.
  EXPECT_TRUE(serve_until([&] { return mc->done.load() >= mc->posted.load(); }))
      << "a move's done never came: " << mc->done.load() << " of " << mc->posted.load();
  std::uint64_t spawned_after = 0;
  std::size_t live_after = 0;
  for (exec_group *g : gs) {
    live_after += g->sched().live_processes();
    spawned_after += g->sched().move_counters().spawned;
  }
  EXPECT_EQ(live_after, 0u);
  EXPECT_EQ(spawned_after, spawned) << "a child was created after kill_owner returned";
  const std::vector<int> kids = noted.get();
  int killed = 0, never = 0;
  for (const int c : kids) {
    std::optional<process_status> status;
    for (exec_group *g : gs)
      pool.with_group(*g, [&] {
        if (const std::optional<process_info> i = g->sched().get_process_info(c))
          status = i->status;
      });
    if (!status)
      ++never;
    else if (*status == process_status::killed)
      ++killed;
    else
      ADD_FAILURE() << "child " << c << " is " << to_string(*status) << " after kill_owner";
  }
  pool.with_group(*pa.group(), [&] { EXPECT_TRUE(rt_finished(pa.sched(), p1)); });
  pool.with_group(*pb.group(), [&] { EXPECT_TRUE(rt_finished(pb.sched(), p2)); });
  std::printf("KO-4: %zu children when kill_owner began, %zu in all (%d killed, %d never created, "
              "%d refused); moves: %d posted, %d adopted, %d killed at their target\n",
              placed_at_kill, kids.size(), killed, never, noted.refused_count(), mc->posted.load(),
              mc->adopted.load(), mc->killed.load());
  set.reset();
  EXPECT_EQ(mc->done.load(), mc->posted.load()) << "a move was dropped";
}

// --- S3b (P) ---
//
// pool.kill_owner closes the owner's gate (S3.md S3b.4, S3-Q10): the gate closed before the
// directory is read and reopened on every way out, the wait after the rounds for what is in flight
// (its targets read again each round), and that wait's bound. Spawn entries are posted by hand as
// spawn-isolated's set posts them: the pid drawn from the app's source, the gate entered, the
// directory written, the post. A token held by one of the test's threads stands in for a target
// this thread may not drain, and its group's pending command says kill_owner has read the
// directory (it posts after the read).

namespace {

using p_clock = std::chrono::steady_clock;

// Polls `done` until it holds or `seconds` pass: a hang guard only (rule 7). Whether it held.
bool p_until(const std::function<bool()> &done, double seconds = 30.0) {
  const p_clock::time_point give_up =
      p_clock::now() +
      std::chrono::duration_cast<p_clock::duration>(std::chrono::duration<double>(seconds));
  while (!done()) {
    if (p_clock::now() > give_up)
      return false;
    std::this_thread::yield();
  }
  return true;
}

// An app with a pool, and groups of its fork-join side: nothing pumps them but kill_owner's
// drains and the test's own threads.
struct p_world {
  cvc::app app;
  std::vector<std::unique_ptr<se::exec_group>> groups;
  explicit p_world(unsigned threads = 1) {
    c_tests::quiet_rates(app);
    app.root()("state_exec.locks.threading").value(std::string("shared"));
    cvc::pool_options po;
    po.threads = threads;
    app.exec_pool(po);
  }
  ~p_world() { groups.clear(); }
  se::exec_group &make(const char *name,
                       const std::function<void(se::exec_group::options &)> &tweak = {}) {
    se::exec_group::options o;
    o.name = name;
    o.app = &app;
    if (tweak)
      tweak(o);
    groups.push_back(std::make_unique<se::exec_group>(std::move(o)));
    return *groups.back();
  }
  cvc::exec_pool &pool() { return app.exec_pool(); }
  se::exec_directory &dir() { return app.exec_router().directory(); }
  std::shared_ptr<se::detail::owner_gate> gate(const std::string &owner) {
    return app.exec_router().owner_gate(owner);
  }
  // A process of `owner` in `g`, made and listed, never stepped.
  int process_of(se::exec_group &g, const std::string &owner) {
    se::execute_options o;
    o.owner = owner;
    const int pid = g.execute(std::string("(+ 1 2)"), o);
    EXPECT_TRUE(dir().find(pid));
    return pid;
  }
};

// One of `owner`'s spawn entries, as spawn-isolated's set makes it: its pid drawn and the gate
// entered at construction; post() writes the directory entry and posts it to `to`. What placed and
// the end hook hear lands in `log`.
struct p_spawn {
  int pid;
  std::string owner;
  std::shared_ptr<se::detail::owner_gate> gate;
  bool entered;
  t3_log log;
  p_spawn(p_world &w, std::string who)
      : pid(w.app.exec_pid_source()->fetch_add(1)), owner(std::move(who)), gate(w.gate(owner)),
        entered(gate->enter()) {}
  bool post(p_world &w, se::exec_group &to) {
    w.dir().add(pid, to.route(), owner);
    se::execute_options o;
    o.owner = owner;
    o.on_end = log.on_end();
    auto pp = t3_spawn(pid, "(+ 1 2)", std::move(o));
    pp->gate = gate;
    pp->placed = log.on_placed();
    return to.sched().post_process(std::move(pp));
  }
};

using p_placed = std::vector<std::pair<int, bool>>;

// A spawn entry posted before kill_owner to a group nothing else pumps: kill_owner drains it there
// under the closed gate, so the child is refused (placed false, its end hook told owner_reaped, its
// directory entry erased), never made; the owner's process elsewhere is killed; the call returns,
// nothing in flight, the gate open again. Before the gate, the child was made and then killed.
TEST(PoolKillOwnerGate, ASpawnEntryQueuedAtAnUndrivenGroupIsRefused) {
  for (const unsigned threads : {0u, 1u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    p_world w(threads);
    se::exec_group &a = w.make("a");
    se::exec_group &b = w.make("b");
    const int older = w.process_of(a, "X");
    p_spawn s(w, "X");
    ASSERT_TRUE(s.entered);
    ASSERT_TRUE(s.post(w, b));
    w.pool().kill_owner("X");
    EXPECT_EQ(s.log.placed, (p_placed{{s.pid, false}}));
    ASSERT_EQ(s.log.ended.size(), 1u);
    EXPECT_EQ(std::get<2>(s.log.ended[0]), "owner_reaped");
    EXPECT_FALSE(b.sched().get_process_info(s.pid));
    EXPECT_FALSE(w.dir().find(s.pid));
    EXPECT_EQ(b.sched().move_counters().spawn_refused, 1u);
    EXPECT_EQ(b.sched().move_counters().spawned, 0u);
    EXPECT_EQ(c_tests::status_of(a.sched(), older), se::process_status::killed);
    EXPECT_EQ(s.gate->in_flight(), 0u);
    EXPECT_FALSE(s.gate->closing());
  }
}

// A spawn entry whose directory entry is written after kill_owner read the directory: its gate
// entered before kill_owner closes it, its post held by another thread until kill_owner's command
// is in a's ingress (a's token held there meanwhile). The rounds never list b; the wait for the
// gate reads the directory again, finds b and drains it here, so the child is refused, never made,
// and the call returns. Without that wait it returned with the entry queued, and b's next drain
// made the child.
TEST(PoolKillOwnerGate, ASpawnEntryListedAfterTheReadIsRefused) {
  p_world w;
  se::exec_group &a = w.make("a");
  se::exec_group &b = w.make("b");
  const int older = w.process_of(a, "X");
  p_spawn s(w, "X");
  ASSERT_TRUE(s.entered);
  std::atomic<bool> held{false}, back{false};
  bool read_first = false, taken = false;
  std::thread holder([&] {
    se::async_scheduler::pump_owner_scope token(a.sched());
    held = true;
    read_first = p_until([&] { return a.sched().has_pending_control(); });
    taken = s.post(w, b);      // listed now, after kill_owner's read
    a.sched().drain_ingress(); // kill_owner's command applied, and the token let go
  });
  ASSERT_TRUE(p_until([&] { return held.load(); }));
  std::thread killer([&] {
    w.pool().kill_owner("X");
    back = true;
  });
  holder.join();
  const bool returned = r_wait_for(back, 30.0); // a hang guard only
  killer.join();
  EXPECT_TRUE(read_first) << "kill_owner's command never reached a";
  EXPECT_TRUE(returned);
  ASSERT_TRUE(taken);
  EXPECT_EQ(s.log.placed, (p_placed{{s.pid, false}}));
  EXPECT_FALSE(b.sched().get_process_info(s.pid));
  EXPECT_FALSE(w.dir().find(s.pid));
  EXPECT_EQ(s.gate->in_flight(), 0u);
  EXPECT_FALSE(s.gate->closing());
  EXPECT_EQ(c_tests::status_of(a.sched(), older), se::process_status::killed);
  t3_world::pump(b); // nothing left there to make the child later
  EXPECT_EQ(s.log.placed.size(), 1u);
  EXPECT_FALSE(b.sched().get_process_info(s.pid));
}

// A throw reopens the gate (its RAII guard): an inline drain that throws (a query ahead of a spawn
// entry and kill_owner's command), which kill_owner rethrows once the rest is applied (the child
// refused, the process killed); and a refusal after the close (from inside the pump of a group the
// owner has a process in, std::logic_error).
TEST(PoolKillOwnerGate, AThrowReopensTheGate) {
  {
    SCOPED_TRACE("an inline drain that throws");
    p_world w;
    se::exec_group &b = w.make("b");
    const int older = w.process_of(b, "X");
    ASSERT_TRUE(b.sched().post_control(
        -1, query([](se::scheduler_base &) { throw std::runtime_error("the query threw"); })));
    p_spawn s(w, "X");
    ASSERT_TRUE(s.entered);
    ASSERT_TRUE(s.post(w, b));
    EXPECT_THROW(w.pool().kill_owner("X"), std::runtime_error);
    EXPECT_FALSE(s.gate->closing());
    EXPECT_EQ(s.gate->in_flight(), 0u);
    EXPECT_EQ(s.log.placed, (p_placed{{s.pid, false}}));
    EXPECT_EQ(c_tests::status_of(b.sched(), older), se::process_status::killed);
  }
  {
    SCOPED_TRACE("refused inside a pump, after the close");
    p_world w;
    const std::shared_ptr<se::detail::owner_gate> gate = w.gate("x");
    bool refused = false, closed_after = true;
    se::exec_group &g = w.make("g", [&](se::exec_group::options &o) {
      o.pump_hook_for_test = [&](se::exec_group &) {
        try {
          w.pool().kill_owner("x");
        } catch (const std::logic_error &) {
          refused = true;
        }
        closed_after = gate->closing();
      };
    });
    const int own = w.process_of(g, "x");
    g.pump(se::pump_budget{10, kT3Inf});
    EXPECT_TRUE(refused);
    EXPECT_FALSE(closed_after);
    EXPECT_FALSE(gate->closing());
    EXPECT_NE(c_tests::status_of(g.sched(), own), se::process_status::killed);
  }
}

// Two kill_owners of one owner nest (the gate counts its closers): the first returns while the
// second still waits on a group only it listed (c, given its process after the first read the
// directory, its token held by another thread), and the gate is still closed then; it opens once
// the second returns.
TEST(PoolKillOwnerGate, TwoKillOwnersOfOneOwnerNest) {
  p_world w;
  se::exec_group &a = w.make("a");
  se::exec_group &c = w.make("c");
  const int in_a = w.process_of(a, "X");
  const std::shared_ptr<se::detail::owner_gate> gate = w.gate("X");
  std::atomic<bool> a_held{false}, c_held{false}, free_a{false}, free_c{false};
  std::atomic<bool> back1{false}, back2{false};
  // Holds `s`'s token until `go`, then drains it and lets go.
  const auto hold = [](se::async_scheduler &s, std::atomic<bool> &held, std::atomic<bool> &go) {
    se::async_scheduler::pump_owner_scope token(s);
    held = true;
    p_until([&] { return go.load(); }, 120.0);
    s.drain_ingress();
  };
  std::thread ha([&] { hold(a.sched(), a_held, free_a); });
  ASSERT_TRUE(p_until([&] { return a_held.load(); }));
  std::thread k1([&] {
    w.pool().kill_owner("X");
    back1 = true;
  });
  // k1 has read the directory (its command is in a's ingress); c's process comes after.
  const bool k1_read = p_until([&] { return a.sched().has_pending_control(); });
  const bool closed_by_k1 = gate->closing();
  const int in_c = w.process_of(c, "X");
  std::thread hc([&] { hold(c.sched(), c_held, free_c); });
  const bool c_was_held = p_until([&] { return c_held.load(); });
  std::thread k2([&] {
    w.pool().kill_owner("X");
    back2 = true;
  });
  const bool k2_read = p_until([&] { return c.sched().has_pending_control(); });
  free_a = true;
  ha.join();
  const bool k1_back = r_wait_for(back1, 30.0); // hang guards only
  const bool k2_still_waiting = !back2.load();
  const bool closed_by_k2 = gate->closing();
  free_c = true;
  hc.join();
  const bool k2_back = r_wait_for(back2, 30.0);
  k1.join();
  k2.join();
  EXPECT_TRUE(k1_read);
  EXPECT_TRUE(closed_by_k1);
  EXPECT_TRUE(c_was_held);
  EXPECT_TRUE(k2_read);
  EXPECT_TRUE(k1_back);
  EXPECT_TRUE(k2_still_waiting) << "the second returned before c was drained";
  EXPECT_TRUE(closed_by_k2) << "the first kill_owner's reopen opened the gate the second closed";
  EXPECT_TRUE(k2_back);
  EXPECT_FALSE(gate->closing());
  EXPECT_EQ(gate->in_flight(), 0u);
  EXPECT_EQ(c_tests::status_of(a.sched(), in_a), se::process_status::killed);
  EXPECT_EQ(c_tests::status_of(c.sched(), in_c), se::process_status::killed);
}

// The wait's bound (S3-Q10: the call returns): a spawn entry listed after the read at a group
// whose token another thread holds throughout (a target no thread drives, and this one may not):
// once the gate's count has not fallen for 10 s, kill_owner logs it and returns, the gate open
// again. The entry is still queued, and its target, drained later, makes the child: the one case
// in which a child comes after kill_owner returns. (This case takes the bound's 10 s.)
TEST(PoolKillOwnerGate, AnUndrivenTargetEndsTheWaitAtItsBound) {
  p_world w;
  se::exec_group &a = w.make("a");
  se::exec_group &b = w.make("b");
  const int older = w.process_of(a, "X");
  p_spawn s(w, "X");
  ASSERT_TRUE(s.entered);
  std::atomic<bool> held{false}, back{false}, free_b{false};
  bool read_first = false, taken = false;
  std::thread holder([&] {
    std::optional<se::async_scheduler::pump_owner_scope> ta(std::in_place, a.sched());
    se::async_scheduler::pump_owner_scope tb(b.sched());
    held = true;
    read_first = p_until([&] { return a.sched().has_pending_control(); });
    taken = s.post(w, b); // listed after kill_owner's read, at b, held here
    a.sched().drain_ingress();
    ta.reset(); // a is done; b stays held
    p_until([&] { return free_b.load(); }, 120.0);
    b.sched().drain_ingress();
  });
  ASSERT_TRUE(p_until([&] { return held.load(); }));
  std::thread killer([&] {
    w.pool().kill_owner("X");
    back = true;
  });
  const bool returned = r_wait_for(back, 60.0); // a hang guard only: the bound is 10 s
  const bool open_after = !s.gate->closing();
  const std::uint64_t left = s.gate->in_flight();
  const bool none_placed = s.log.placed.empty();
  free_b = true;
  holder.join();
  killer.join();
  EXPECT_TRUE(read_first);
  ASSERT_TRUE(taken);
  EXPECT_TRUE(returned) << "kill_owner waited past its bound";
  EXPECT_TRUE(open_after);
  EXPECT_EQ(left, 1u);
  EXPECT_TRUE(none_placed);
  EXPECT_EQ(s.log.placed, (p_placed{{s.pid, true}})); // b drained with the gate open
  EXPECT_EQ(s.gate->in_flight(), 0u);
  EXPECT_EQ(c_tests::status_of(a.sched(), older), se::process_status::killed);
  // The child b made is still there: its group's teardown kills it, and its end hook writes s.log,
  // so the groups go now, before s (declared after w) does.
  w.groups.clear();
}

// A kill_owner refused from inside a target's pump (C-m5) leaves the owner's gate alone: it is
// refused on a directory read taken before the close, so a spawn or move of the owner entering
// the gate meanwhile is never refused because of it. Another thread enters and leaves the gate
// without pause across the refused call; every enter succeeds, and the gate is open after. (The
// directory holds 100000 entries of another owner, so the read that came after the close, and
// before the refusal, used to keep the gate closed long enough for that thread to see it.)
TEST(PoolKillOwnerGate, ARefusedCallNeverClosesTheGate) {
  p_world w;
  const std::shared_ptr<se::detail::owner_gate> gate = w.gate("x");
  se::exec_group &f = w.make("f");
  constexpr int kFiller = 100000;
  const int first = w.app.exec_pid_source()->fetch_add(kFiller);
  for (int i = 0; i < kFiller; ++i)
    w.dir().add(first + i, f.route(), "y");
  std::atomic<bool> entering{false}, stop{false};
  std::atomic<std::uint64_t> enters{0}, refused_enters{0};
  std::thread enterer([&] {
    while (!stop.load()) {
      if (gate->enter())
        gate->leave();
      else
        refused_enters.fetch_add(1);
      enters.fetch_add(1);
      entering = true;
    }
  });
  bool refused = false;
  std::uint64_t enters_during = 0;
  se::exec_group &g = w.make("g", [&](se::exec_group::options &o) {
    o.pump_hook_for_test = [&](se::exec_group &) {
      const std::uint64_t before = enters.load();
      try {
        w.pool().kill_owner("x");
      } catch (const std::logic_error &) {
        refused = true;
      }
      enters_during = enters.load() - before;
    };
  });
  const int own = w.process_of(g, "x");
  const bool started = p_until([&] { return entering.load(); });
  g.pump(se::pump_budget{10, kT3Inf});
  stop = true;
  enterer.join();
  for (int i = 0; i < kFiller; ++i)
    w.dir().remove(first + i);
  EXPECT_TRUE(started);
  EXPECT_TRUE(refused);
  EXPECT_EQ(refused_enters.load(), 0u)
      << "the refused call closed the gate (" << enters_during << " enters during it)";
  EXPECT_FALSE(gate->closing());
  EXPECT_EQ(gate->in_flight(), 0u);
  EXPECT_NE(c_tests::status_of(g.sched(), own), se::process_status::killed);
}

} // namespace

// --- S3c: moves (S3.md 4) ---
//
// K's case (S3c.4: KO-4's forced-moves half), written against S3c.0's declarations before S3c.1.
// S3b's KO04_KillOwnerDuringSpawnsAndMoves covers pool.kill_owner during a spawn burst and during
// moves a thread of the case's posts by hand (S3a's move control); this one covers it during forced
// moves (pool_options::force_process_move: the pool's own move controls, posted from its pumps
// every 10 pumps of each spawn group; force_move's group half on with it).

namespace {

// KO-4's forced half, one drive: two parents (groups of owner "ko4f") spawning busy children
// (movable: make_spawn_context's default) into a set of 4 groups, forced moves on; once the
// children move, pool.kill_owner on the host thread. Attached: the set and the parents attached
// (threads 4), the host servicing them; listed: one pump_all a frame of every group (threads 0).
void ko4f_cell(bool attached, unsigned threads) {
  cvc::pool_options po = rt_pool(threads);
  po.pump_steps = 64;
  po.pump_seconds = kRtInf;
  po.force_process_move = true; // the trigger's process moves
  po.force_move = true;         // and each pump on another thread than the group's last
  rt_app a(po);
  if (attached && a.pool().threads() == 0) {
    std::printf("KO-4 (forced moves, attached): the pool has no worker; skipped\n");
    return;
  }
  cvc::exec_pool &pool = a.pool();
  s3b_noted noted;
  rt_node pa(a.app, "ko4fa", {}, "ko4f"), pb(a.app, "ko4fb", {}, "ko4f");
  noted.bind(pa.env());
  noted.bind(pb.env());
  std::unique_ptr<cvc::spawn_set> set = s3b_make_set(
      a.app, "ko4f",
      {.groups = 4,
       .how = attached ? cvc::spawn_set::drive::attached : cvc::spawn_set::drive::listed});
  ASSERT_TRUE(set);
  const std::vector<exec_group *> gs = set->groups();
  ASSERT_EQ(gs.size(), 4u);
  const std::string burst =
      "(begin (for i (range 300) (begin (for j (range 10) nil) (try (note-child (spawn-isolated "
      "\"(while #t nil)\")) (catch (RuntimeError e) (note-refused))))) \"burst done\")";
  const int p1 = pa.submit(burst, "", "ko4f"), p2 = pb.submit(burst, "", "ko4f");
  std::vector<exec_group *> all{pa.group(), pb.group()};
  all.insert(all.end(), gs.begin(), gs.end());
  if (attached) {
    pool.attach(*pa.group());
    pool.attach(*pb.group());
  }
  const auto frame = [&] {
    if (attached) {
      set->service();
      pool.wait_for_work(0.0005);
    } else {
      pool.pump_all(all, {64, kRtInf}, kRtNoDeadline);
    }
  };
  const auto read = [&](exec_group &g, const std::function<void()> &fn) {
    if (attached)
      pool.with_group(g, fn);
    else
      fn();
  };
  const auto sums = [&] {
    std::uint64_t adopted = 0, spawned = 0;
    for (exec_group *g : gs) {
      adopted += g->sched().move_counters().adopted;
      spawned += g->sched().move_counters().spawned;
    }
    return std::make_pair(adopted, spawned);
  };
  const auto live = [&] {
    std::size_t n = pa.sched().live_processes() + pb.sched().live_processes();
    for (exec_group *g : gs)
      n += g->sched().live_processes();
    return n;
  };
  const auto t0 = rt_clock::now();
  while (!(noted.get().size() >= 24 && sums().first >= 8) && rt_since(t0) < kRtCeiling)
    frame();
  EXPECT_GE(noted.get().size(), 24u) << "the burst never began";
  EXPECT_GE(sums().first, 8u) << "forced moves moved no child (" << pool.stats().forced_moves
                              << " posted)";

  std::atomic<bool> ko_returned{false};
  std::thread watchdog;
  if (threads_compiled_in)
    watchdog = std::thread([&] {
      if (!rt_wait_for([&] { return ko_returned.load(); }, 2 * kRtCeiling)) {
        std::fprintf(stderr, "KO-4 (forced moves): pool.kill_owner never returned (hung)\n");
        std::abort();
      }
    });
  struct joiner {
    std::atomic<bool> &flag;
    std::thread &t;
    ~joiner() {
      flag.store(true);
      if (t.joinable())
        t.join();
    }
  } join_watchdog{ko_returned, watchdog};
  const std::size_t placed_at_kill = noted.get().size();
  const std::uint64_t forced_at_kill = pool.stats().forced_moves;
  bool returned = false;
  try {
    pool.kill_owner("ko4f");
    returned = true;
  } catch (const std::exception &e) {
    ADD_FAILURE() << "kill_owner threw: " << e.what();
  }
  ko_returned.store(true);
  if (watchdog.joinable())
    watchdog.join();
  ASSERT_TRUE(returned);
  // At its return: nothing of the owner live, no spawn entry waiting, nothing in flight.
  EXPECT_EQ(live(), 0u) << "a process of the owner was live, or a spawn entry waited";
  EXPECT_EQ(a.router().owner_gate("ko4f")->in_flight(), 0u);
  const std::pair<std::uint64_t, std::uint64_t> at_return = sums();

  // Later, the pool still forcing moves: none created or adopted since; none live.
  for (int round = 0; round < 200; ++round)
    frame();
  EXPECT_EQ(live(), 0u);
  EXPECT_EQ(sums().first, at_return.first) << "a process was adopted after kill_owner returned";
  EXPECT_EQ(sums().second, at_return.second) << "a child was created after kill_owner returned";
  const std::vector<int> kids = noted.get();
  int killed = 0, never = 0;
  for (const int c : kids) {
    std::optional<process_status> status;
    for (exec_group *g : gs)
      read(*g, [&] {
        if (const std::optional<process_info> i = g->sched().get_process_info(c))
          status = i->status;
      });
    if (!status)
      ++never;
    else if (*status == process_status::killed)
      ++killed;
    else
      ADD_FAILURE() << "child " << c << " is " << to_string(*status) << " after kill_owner";
  }
  read(*pa.group(), [&] { EXPECT_TRUE(rt_finished(pa.sched(), p1)); });
  read(*pb.group(), [&] { EXPECT_TRUE(rt_finished(pb.sched(), p2)); });
  std::uint64_t adopt_killed = 0;
  for (exec_group *g : gs)
    adopt_killed += g->sched().move_counters().adopt_killed;
  std::printf("KO-4 (forced moves, %s): %zu children when kill_owner began, %zu in all (%d "
              "killed, %d never created, %d refused); %llu forced moves posted before it, %llu "
              "adopted, %llu adopts killed\n",
              attached ? "attached" : "listed", placed_at_kill, kids.size(), killed, never,
              noted.refused_count(), static_cast<unsigned long long>(forced_at_kill),
              static_cast<unsigned long long>(at_return.first),
              static_cast<unsigned long long>(adopt_killed));
  set.reset();
}

} // namespace

// KO-4, forced moves (S3-Q10; S3.md 4's KO-4 "during forced moves"): pool.kill_owner on the host
// thread while the pool's forced moves move the owner's children between the set's groups (and
// its parents still spawn): the call returns; when it does, no process of the owner is live in any
// group and nothing is in flight (the gate's count is 0); after it, with the pool still forcing
// moves, no child is created and none adopted (the set's spawned and adopted counts stay; an adopt
// in flight when it closed the gate was killed where it landed: adopt_killed); every child the
// parents were given a pid for is killed or was never created. Listed at threads 0, and attached
// at threads 4 (with workers).
TEST(Router, KO04_KillOwnerDuringForcedMoves) {
  {
    SCOPED_TRACE("listed, threads 0");
    ko4f_cell(false, 0);
  }
  if (threads_compiled_in) {
    SCOPED_TRACE("attached, threads 4");
    ko4f_cell(true, 4);
  }
}

// --- S3c: the forced-move leg's sentinel (S3.md 5; td 4.13) ---
//
// state_exec_router_test_force_process_move runs this suite whole with
// CVC_EXEC_FORCE_PROCESS_MOVE=1, but only RT-2 and KO-4 have movable children living past their
// groups' 10th pumps, and nothing there reports the forced moves. This case does, so a leg in
// which nothing moved fails here, and the default run checks the knob is off.

namespace {

// CVC_EXEC_FORCE_PROCESS_MOVE as exec_pool reads it when a pool is built: exactly "1" is on.
bool s3cf_knob() {
  const char *v = std::getenv("CVC_EXEC_FORCE_PROCESS_MOVE");
  return v && v[0] == '1' && v[1] == '\0';
}

} // namespace

// The sentinel: a pool built with pool_options' defaults for the forced moves (force_process_move
// false, so only the variable can turn the trigger on), threads 0; a parent in a group of its own
// (prefix "s3cfr") spawning six movable children (make_spawn_context's default) into a listed set
// of three groups, each child busy for 400 turns of a loop and sending the parent a message every
// 100, routed from whichever group holds it then; every group pumped 50 steps at a time, so each
// child lives well over 10 pumps of its group. pool_stats::forced_moves and the set's process moves
// are above 0 exactly when CVC_EXEC_FORCE_PROCESS_MOVE=1, and 0 otherwise; either way the parent
// receives all 24 messages and every child takes the same steps.
TEST(Router, S3cF_ForcedMovesHappenExactlyUnderTheProcessKnob) {
  const bool knob = s3cf_knob();
  rt_app a(rt_pool(0));
  cvc::exec_pool &pool = a.pool();
  rt_node parent(a.app, "s3cfr", {"s3cfr"}, "s3cfr");
  std::unique_ptr<cvc::spawn_set> set =
      s3b_make_set(a.app, "s3cfr", {.groups = 3, .how = cvc::spawn_set::drive::listed});
  ASSERT_TRUE(set);
  const std::vector<exec_group *> gs = set->groups();
  ASSERT_EQ(gs.size(), 3u);
  std::vector<exec_group *> all{parent.group()};
  all.insert(all.end(), gs.begin(), gs.end());
  const std::string child = R"((begin (set i 0) (set n 0)
      (while (< i 400) (begin
        (if (= (% i 100) 99) (begin (msg-send "s3cfr.up" "tick") (set n (+ n 1))))
        (set i (+ i 1))))
      n))";
  const int pid = parent.submit("(begin (for i (range 6) (spawn-isolated " + s3b_lit(child) +
                                    ")) (set got 0) (for i (range 24) (begin (msg-recv "
                                    "\"s3cfr.up\") (set got (+ got 1)))) got)",
                                "", "s3cfr");
  const auto live = [&] {
    std::size_t n = 0;
    for (exec_group *g : gs)
      n += g->sched().live_processes();
    return n;
  };
  const auto t0 = rt_clock::now();
  while ((!parent.finished(pid) || live() > 0) && rt_since(t0) < kRtCeiling)
    pool.pump_all(all, {50, kRtInf}, kRtNoDeadline);
  ASSERT_TRUE(parent.finished(pid)) << "the parent never ended: " << parent.outcome(pid);
  ASSERT_EQ(live(), 0u) << "a child never ended";
  EXPECT_EQ(parent.outcome(pid), "24");
  std::vector<std::uint64_t> steps;
  for (exec_group *g : gs)
    for (const process_info &i : g->sched().list_processes()) {
      EXPECT_EQ(i.status, process_status::terminated) << "child " << i.pid;
      steps.push_back(i.step_count);
    }
  ASSERT_EQ(steps.size(), 6u) << "the children's rows";
  EXPECT_GT(steps[0], 1000u) << "a child too short to live 10 pumps of 50 steps";
  for (std::size_t k = 1; k < steps.size(); ++k)
    EXPECT_EQ(steps[k], steps[0]) << "a child's steps";
  std::uint64_t moved = 0, refused = 0;
  for (exec_group *g : gs) {
    moved += g->sched().move_counters().moves;
    refused += g->sched().move_counters().moves_refused;
  }
  const std::uint64_t forced = pool.stats().forced_moves;
  std::printf("S3c sentinel (router): CVC_EXEC_FORCE_PROCESS_MOVE %s; %llu forced moves posted, "
              "%llu processes moved, %llu refused; each child %llu steps\n",
              knob ? "on" : "off", static_cast<unsigned long long>(forced),
              static_cast<unsigned long long>(moved), static_cast<unsigned long long>(refused),
              static_cast<unsigned long long>(steps[0]));
  if (knob) {
    EXPECT_GT(forced, 0u) << "CVC_EXEC_FORCE_PROCESS_MOVE=1 posted no forced move";
    EXPECT_GT(moved, 0u) << "CVC_EXEC_FORCE_PROCESS_MOVE=1 moved no child";
  } else {
    EXPECT_EQ(forced, 0u) << "a forced move without CVC_EXEC_FORCE_PROCESS_MOVE=1";
    EXPECT_EQ(moved, 0u) << "a child moved without CVC_EXEC_FORCE_PROCESS_MOVE=1";
  }
}

// --- S2c (C) ---
// S2c.1 and S2c.2's ps half (S2-Q8): a posted set_priority_as checked again at the target;
// set_priority_checked and get_priority_as of a pid in another group, through the scheduler's API
// (the DSL's cells are LG-4's); exec_router::owner_rows, a merged (ps)'s other groups.

namespace c_tests {
namespace {

// A set_priority_as from `who` (null: none), its done recorded.
se::control_cmd priority_as(std::shared_ptr<const se::caller_identity> who, int value,
                            std::optional<bool> &done) {
  se::control_cmd cmd;
  cmd.what = se::control_cmd::kind::set_priority_as;
  cmd.value = value;
  cmd.caller = std::move(who);
  cmd.done = [&done](bool r) { done = r; };
  return cmd;
}

std::shared_ptr<const se::caller_identity> identity(int pid, const std::string &owner,
                                                    const std::string &uid, int floor) {
  return std::make_shared<const se::caller_identity>(se::caller_identity{pid, owner, uid, floor});
}

// A program of `owner` and `uid` at `priority` in `w`'s group, parked in msg-recv once pumped.
int waiter(group_world &w, const std::string &owner, const std::string &uid, int priority = 0) {
  se::execute_options o = w.opts(owner);
  o.uid = uid;
  o.priority = priority;
  return w.g().execute(std::string(kWaits), o);
}

int base_of(const se::async_scheduler &s, int pid) { return s.get_priority(pid).value().base; }

// get_priority_as's base, or -999 for nil.
int seen_base(const se::async_scheduler &s, int caller, int pid) {
  const std::optional<se::priority_info> i = s.get_priority_as(caller, pid);
  return i ? i->base : -999;
}

std::vector<int> pids_of(const std::vector<se::published_process> &rows) {
  std::vector<int> out;
  for (const se::published_process &r : rows)
    out.push_back(r.pid);
  return out;
}

} // namespace

// The target's check (S2-Q8): applied by its live table, or refused silently: done(false) and
// priority_refused, never control_refused, nothing raised, the base unchanged.
TEST(PriorityAsC, TheTargetChecksAPostedChangeByItsLiveTable) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a");
  const int target = waiter(a, "X", "u", 5);
  const int unowned = waiter(a, "", "u", 5);
  a.g().pump(kRun);
  ASSERT_EQ(status_of(a.sched(), target), se::process_status::waiting);
  ASSERT_TRUE(a.sched().set_priority_floor(target, 2));
  const se::async_scheduler::ingress_stats before = a.sched().ingress_counters();
  const auto post = [&](int pid, std::shared_ptr<const se::caller_identity> who, int value) {
    std::optional<bool> done;
    EXPECT_TRUE(a.sched().post_control(pid, priority_as(std::move(who), value, done)));
    EXPECT_NO_THROW(a.g().pump(kRun));
    return done;
  };
  const std::optional<bool> yes(true), no(false);
  // The same owner and uid, from a pid elsewhere: lowered.
  EXPECT_EQ(post(target, identity(90001, "X", "u", 0), 9), yes);
  EXPECT_EQ(base_of(a.sched(), target), 9);
  // Refused: a raise past the caller's floor, past the target's, another owner, another uid, an
  // unowned caller (an unowned target of its uid too), no caller.
  EXPECT_EQ(post(target, identity(90001, "X", "u", 4), 3), no);
  EXPECT_EQ(post(target, identity(90001, "X", "u", 0), 1), no);
  EXPECT_EQ(post(target, identity(90001, "Y", "u", 0), 12), no);
  EXPECT_EQ(post(target, identity(90001, "X", "eve", 0), 12), no);
  EXPECT_EQ(post(target, identity(90001, "", "u", 0), 12), no);
  EXPECT_EQ(post(unowned, identity(90001, "", "u", 0), 12), no);
  EXPECT_EQ(post(target, nullptr, 12), no);
  EXPECT_EQ(base_of(a.sched(), target), 9);
  EXPECT_EQ(base_of(a.sched(), unowned), 5);
  se::async_scheduler::ingress_stats after = a.sched().ingress_counters();
  EXPECT_EQ(after.priority_refused, before.priority_refused + 7);
  EXPECT_EQ(after.control_refused, before.control_refused);
  EXPECT_EQ(after.throw_dropped, before.throw_dropped);
  // Raised to the target's floor; and the target itself, to its own floor.
  EXPECT_EQ(post(target, identity(90001, "X", "u", 0), 2), yes);
  EXPECT_EQ(base_of(a.sched(), target), 2);
  EXPECT_EQ(post(target, identity(target, "X", "u", 2), 6), yes);
  EXPECT_EQ(base_of(a.sched(), target), 6);
  EXPECT_EQ(a.sched().ingress_counters().priority_refused, before.priority_refused + 7);
  // An ended target, and an unknown pid: refused, counted.
  ASSERT_TRUE(a.sched().kill(target));
  EXPECT_EQ(post(target, identity(90001, "X", "u", 0), 12), no);
  EXPECT_EQ(post(999999, identity(90001, "X", "u", 0), 12), no);
  after = a.sched().ingress_counters();
  EXPECT_EQ(after.priority_refused, before.priority_refused + 9);
  EXPECT_EQ(after.control_refused, before.control_refused);
  EXPECT_TRUE(a.sched().kill(unowned));
}

// set_priority_checked and get_priority_as of a pid in another group (S2-Q8, D3, D6): by the
// directory's owner and the published row; posted, applied at the target's next pump and seen
// once its group published (the change moved the table's generation). A pid made since its group's
// last publish is posted unchecked here (the target decides) and reads nil.
TEST(PriorityAsC, SetAndGetPriorityOfAPidInAnotherGroup) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a"), b(app, "b");
  const int caller = waiter(a, "X", "u");
  const int host = waiter(a, "", "u");
  const int target = waiter(b, "X", "u", 5);
  const int other_owner = waiter(b, "Y", "u", 5);
  const int other_uid = waiter(b, "X", "eve", 5);
  const int unowned = waiter(b, "", "u", 5);
  a.g().pump(kRun);
  b.g().pump(kRun);
  se::async_scheduler &sa = a.sched();
  using change = se::priority_change;

  // The row's priorities, as the target's own scheduler reports them.
  const std::optional<se::priority_info> seen = sa.get_priority_as(caller, target);
  const std::optional<se::priority_info> there = b.sched().get_priority(target);
  ASSERT_TRUE(seen.has_value());
  ASSERT_TRUE(there.has_value());
  EXPECT_EQ(seen->base, there->base);
  EXPECT_EQ(seen->effective, there->effective);
  EXPECT_EQ(seen->floor, there->floor);
  EXPECT_EQ(seen->policy, there->policy);
  EXPECT_EQ(seen->floor_explicit, there->floor_explicit);
  // Another owner, another uid, an unowned caller, an unknown pid: nil and unknown, nothing posted.
  EXPECT_FALSE(sa.get_priority_as(caller, other_owner));
  EXPECT_FALSE(sa.get_priority_as(caller, other_uid));
  EXPECT_FALSE(sa.get_priority_as(host, unowned));
  EXPECT_FALSE(sa.get_priority_as(caller, 999999));
  EXPECT_EQ(sa.set_priority_checked(caller, other_owner, 9), change::unknown);
  EXPECT_EQ(sa.set_priority_checked(caller, other_uid, 9), change::unknown);
  EXPECT_EQ(sa.set_priority_checked(host, unowned, 9), change::unknown);
  EXPECT_EQ(sa.set_priority_checked(caller, 999999, 9), change::unknown);
  // A raise past the published floor: refused at the caller, nothing posted.
  EXPECT_EQ(sa.set_priority_checked(caller, target, 4), change::refused);
  EXPECT_FALSE(b.sched().has_pending_control());
  // Lowered: requested; the row is as of b's last publish until b pumps again.
  EXPECT_EQ(sa.set_priority_checked(caller, target, 8), change::applied);
  EXPECT_TRUE(b.sched().has_pending_control());
  EXPECT_EQ(seen_base(sa, caller, target), 5);
  b.g().pump(kRun);
  EXPECT_EQ(base_of(b.sched(), target), 8);
  EXPECT_EQ(seen_base(sa, caller, target), 8);

  // No row yet: nil, and posted; the target decides.
  const int fresh = waiter(b, "X", "u", 3);
  const int fresh_floor = waiter(b, "X", "u", 3);
  ASSERT_FALSE(b.sched().published_info(fresh));
  EXPECT_FALSE(sa.get_priority_as(caller, fresh));
  EXPECT_EQ(sa.set_priority_checked(caller, fresh, 7), change::applied);
  EXPECT_EQ(sa.set_priority_checked(caller, fresh_floor, 1), change::applied); // past its floor
  const std::uint64_t refused = b.sched().ingress_counters().priority_refused;
  b.g().pump(kRun);
  EXPECT_EQ(base_of(b.sched(), fresh), 7);
  EXPECT_EQ(base_of(b.sched(), fresh_floor), 3);
  EXPECT_EQ(b.sched().ingress_counters().priority_refused, refused + 1);
  EXPECT_EQ(seen_base(sa, caller, fresh), 7);

  // A moved-away pid (MC.8): unknown and nil until Stage M forwards the checked kind (D6).
  ASSERT_TRUE(app.exec_router().directory().move_away(target, "elsewhere", 7));
  EXPECT_EQ(sa.set_priority_checked(caller, target, 9), change::unknown);
  EXPECT_FALSE(sa.get_priority_as(caller, target));
  EXPECT_FALSE(b.sched().has_pending_control());
  app.exec_router().directory().forget_moved_away(target);
  // The local path is today's: the caller sees itself and its group's own.
  EXPECT_EQ(seen_base(sa, caller, caller), 0);
  EXPECT_FALSE(sa.get_priority_as(caller, host)); // another owner, locally
  EXPECT_EQ(sa.set_priority_checked(host, caller, 9), change::unknown);
}

// A pid the directory names in the caller's own group that its table lacks is on its way in (a
// spawn entry queued there): the change queues behind it and applies once it is made.
TEST(PriorityAsC, APidOnItsWayInGetsTheChangeBehindIt) {
  t3_world w;
  se::execute_options o;
  o.owner = "X";
  o.uid = "u";
  const int caller =
      w.a->execute(std::string("(begin (set i 0) (while (< i 9) (set i (+ i 1))) i)"), o);
  const int drawn = w.draw();
  w.dir().add(drawn, w.a->route(), "X");
  ASSERT_TRUE(w.a->sched().post_process(t3_spawn(drawn, kT4Loop, o)));
  EXPECT_EQ(w.a->sched().set_priority_checked(caller, drawn, 6), se::priority_change::applied);
  t3_world::pump(*w.a);
  ASSERT_TRUE(w.a->sched().get_priority(drawn));
  EXPECT_EQ(w.a->sched().get_priority(drawn)->base, 6);
  EXPECT_EQ(t3_int(w.a->sched(), drawn), 44850);
}

// owner_rows (S2-Q8): the owner's rows in every group but `except`, from each group's last
// publish, in pid order, each where the directory has it; nothing for owner "".
TEST(OwnerRowsC, AnOwnersRowsInTheOtherGroupsInPidOrder) {
  cvc::app app;
  quiet_rates(app);
  group_world a(app, "a"), b(app, "b");
  group0_world zero(app);
  const int in_b = b.submit(kWaits, "X");
  const int in_a = a.submit(kWaits, "X");
  const int in0 = zero.submit(kWaits, "X");
  const int other = b.submit(kWaits, "Y");
  const int unowned = b.submit(kWaits, "");
  const int in_b2 = b.submit(kWaits, "X");
  a.g().pump(kRun);
  b.g().pump(kRun);
  zero.pump();
  const se::exec_router &r = app.exec_router();
  EXPECT_EQ(pids_of(r.owner_rows("X", &a.sched())), (std::vector<int>{in_b, in0, in_b2}));
  EXPECT_EQ(pids_of(r.owner_rows("X", &b.sched())), (std::vector<int>{in_a, in0}));
  EXPECT_EQ(pids_of(r.owner_rows("X", nullptr)), (std::vector<int>{in_b, in_a, in0, in_b2}));
  EXPECT_EQ(pids_of(r.owner_rows("Y", &a.sched())), (std::vector<int>{other}));
  EXPECT_TRUE(r.owner_rows("", nullptr).empty());
  EXPECT_TRUE(r.owner_rows("Z", nullptr).empty());
  // The groups' published rows.
  const std::vector<se::published_process> rows = r.owner_rows("X", &a.sched());
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[0].owner, "X");
  EXPECT_EQ(rows[0].status, se::process_status::waiting);
  // One made since its group's last publish is listed once it published; one reaped is not,
  // even before its group publishes again (the directory no longer has it).
  const int later = b.submit(kWaits, "X");
  EXPECT_EQ(pids_of(r.owner_rows("X", &a.sched())), (std::vector<int>{in_b, in0, in_b2}));
  b.g().pump(kRun);
  EXPECT_EQ(pids_of(r.owner_rows("X", &a.sched())), (std::vector<int>{in_b, in0, in_b2, later}));
  ASSERT_TRUE(b.sched().kill(in_b2));
  ASSERT_TRUE(b.sched().reap(in_b2));
  ASSERT_TRUE(b.sched().published_info(in_b2)) << "b's row, until its next publish";
  EXPECT_EQ(pids_of(r.owner_rows("X", &a.sched())), (std::vector<int>{in_b, in0, later}));
  (void)unowned;
  EXPECT_TRUE(app.exec_scheduler().kill(in0));
  zero.pump();
}

// A process moved between groups (Stage 3) while its source's row is stale (no publish there since
// the detach) is listed once, from the group the directory names.
TEST(OwnerRowsC, AProcessMidMoveIsListedOnceWhereTheDirectoryHasIt) {
  t3_world w;
  se::execute_options o;
  o.owner = "X";
  const int twin = t4_movable(w, *w.a, kT4Loop, o); // stays: a is one of X's groups
  const int pid = t4_movable(w, *w.a, kT4Loop, o);
  w.a->pump(se::pump_budget{40, kT3Inf}); // both part way, ready, published
  ASSERT_TRUE(w.a->sched().published_info(pid));
  t4_move m;
  ASSERT_TRUE(t4_post_move(*w.a, pid, *w.b, m));
  w.a->sched().drain_ingress(); // detached: the directory names b; a has not published since
  ASSERT_EQ(m.done, std::optional<bool>(true));
  ASSERT_EQ(w.dir().find(pid)->group, w.b->route());
  ASSERT_TRUE(w.a->sched().published_info(pid)) << "a's row, stale until its next publish";
  const se::exec_router &r = w.app.exec_router();
  EXPECT_EQ(pids_of(r.owner_rows("X", nullptr)), (std::vector<int>{twin, pid})); // b's arriving
  EXPECT_EQ(pids_of(r.owner_rows("X", &w.b->sched())), (std::vector<int>{twin}));
  w.b->pump(se::pump_budget{10, kT3Inf}); // adopted, published
  EXPECT_EQ(pids_of(r.owner_rows("X", nullptr)), (std::vector<int>{twin, pid}));
  EXPECT_EQ(pids_of(r.owner_rows("X", &w.a->sched())), (std::vector<int>{pid}));
  t3_world::pump(*w.b);
  t3_world::pump(*w.a);
  EXPECT_EQ(t3_int(w.b->sched(), pid), 44850);
  EXPECT_EQ(t3_int(w.a->sched(), twin), 44850);
}

} // namespace c_tests

// --- S2c (R) ---
// S2c.2's msg-pending across groups (MS-11; S2c-report D4): while the router is on, a home
// publishes, at each run loop's end, the pending count of every key whose FIFO changed since its
// last publish; msg-pending in a group the key is not homed in reads it.

// A home's published counts follow its FIFOs a pump behind: host posts with no receiver, a pop, a
// receive, a requeue at the front, a family's keys taken by a move, and the last pop (the key
// erased). A key never sent on, and a '#' key, read 0, here and through the router.
TEST(RouterS2cR, AHomePublishesItsPendingCountsAtEachPump) {
  cvc::app app;
  r_world h(app, "h", {"h"}); // a prefix: the router on
  ASSERT_TRUE(app.exec_router().active());
  for (const char *m : {"a", "b", "c"})
    ASSERT_TRUE(h.sched->post_message("h.k", str(m)));
  ASSERT_TRUE(h.sched->post_message("h.r#1", str("reply")));
  h.sched->drain_ingress(); // queued, and no run loop has ended since
  EXPECT_EQ(h.sched->pending_message_count("h.k"), 3u);
  EXPECT_EQ(h.sched->published_pending("h.k"), 0u) << "published before a run loop ended";
  h.pump();
  EXPECT_EQ(h.sched->published_pending("h.k"), 3u);
  EXPECT_EQ(app.exec_router().published_pending("h.k"), 3u);
  EXPECT_EQ(h.sched->published_pending("h.none"), 0u);
  EXPECT_EQ(app.exec_router().published_pending("h.none"), 0u);
  EXPECT_EQ(h.sched->published_pending("h.r#1"), 0u) << "a '#' key is never routed";
  EXPECT_EQ(app.exec_router().published_pending("h.r#1"), 0u);

  ASSERT_TRUE(h.sched->pop_pending_message("h.k"));
  EXPECT_EQ(h.sched->published_pending("h.k"), 3u) << "changed before its next publish";
  h.pump();
  EXPECT_EQ(h.sched->published_pending("h.k"), 2u);
  const int pid = h.submit(R"((msg-recv "h.k"))");
  h.pump();
  ASSERT_TRUE(se::is_finished(h.status(pid)));
  EXPECT_EQ(h.sched->published_pending("h.k"), 1u);
  ASSERT_TRUE(h.sched->post_route(entry(route_kind::requeue, "h.k", str("z"))));
  h.pump();
  EXPECT_EQ(h.sched->published_pending("h.k"), 2u);

  ASSERT_TRUE(h.sched->post_message("h.fam.box", str("x")));
  h.pump();
  EXPECT_EQ(h.sched->published_pending("h.fam.box"), 1u);
  const std::vector<std::string> roots{"h.fam"};
  EXPECT_EQ(h.sched->take_pending_messages(roots, {}).size(), 1u);
  h.pump();
  EXPECT_EQ(h.sched->published_pending("h.fam.box"), 0u);

  EXPECT_EQ(drain_fifo(*h.sched, "h.k"), (std::vector<std::string>{"z", "c"}));
  h.pump();
  EXPECT_EQ(h.sched->published_pending("h.k"), 0u);
  EXPECT_EQ(app.exec_router().published_pending("h.k"), 0u);
}

// msg-pending in a group the key is not homed in reads its home's published count (MS-11): 0 until
// the home applied the sends and published, then each change one pump of the home later (here a
// receive in the reader's group, which its home answers from the FIFO).
TEST(RouterS2cR, MsgPendingElsewhereReadsTheHomesCount) {
  cvc::app app;
  r_world h(app, "h", {"h"}), r(app, "r");
  const auto pending = [&] {
    const int pid = r.submit(R"((msg-pending "h.k"))");
    r.pump();
    const std::optional<value_t> n = r.sched->get_result(pid);
    return n ? se::to_string(*n) : std::string("(no result)");
  };
  const int ps = r.submit(R"((begin (msg-send "h.k" "a") (msg-send "h.k" "b") "sent"))");
  r.pump();
  ASSERT_EQ(r.result(ps), "sent");
  EXPECT_EQ(pending(), "0") << "its home has not applied the sends";
  h.pump();
  EXPECT_EQ(pending(), "2");
  EXPECT_EQ(r.sched->pending_message_count("h.k"), 2u);
  EXPECT_EQ(r.sched->total_pending_messages(), 0u) << "the FIFO is at the home";

  const int pr = r.submit(kReceive);
  r.pump(); // subscribes at h
  EXPECT_EQ(pending(), "2") << "its home has not answered";
  h.pump(); // answers from its FIFO: one left
  r.pump();
  EXPECT_EQ(r.result(pr), "a");
  EXPECT_EQ(pending(), "1");
  EXPECT_EQ(drain_fifo(*h.sched, "h.k"), (std::vector<std::string>{"b"}));
  EXPECT_EQ(pending(), "1") << "a pump stale";
  h.pump();
  EXPECT_EQ(pending(), "0");
}

// The router turning on: a home's FIFOs that changed while it was off were never recorded, so the
// first publish with it on takes every key. An off and on again between two publishes moves the
// router's epoch, which does the same; and a publish with it off drops what was published.
TEST(RouterS2cR, KeysPendingBeforeTheRouterTurnedOnArePublished) {
  cvc::app app;
  r_world g0(app);
  ASSERT_TRUE(g0.sched->post_message("q.k", str("a")));
  ASSERT_TRUE(g0.sched->post_message("q.k", str("b")));
  g0.pump();
  ASSERT_FALSE(app.exec_router().active());
  EXPECT_EQ(g0.sched->published_pending("q.k"), 0u) << "published with the router off";
  auto p = std::make_unique<r_world>(app, "p", std::vector<std::string>{"p"}); // on
  g0.pump(); // nothing changed since its last publish
  EXPECT_EQ(g0.sched->published_pending("q.k"), 2u);
  EXPECT_EQ(p->sched->pending_message_count("q.k"), 2u) << "homed at group 0 for p";

  p.reset(); // off
  ASSERT_FALSE(app.exec_router().active());
  ASSERT_TRUE(g0.sched->pop_pending_message("q.k"));                        // not recorded
  p = std::make_unique<r_world>(app, "p2", std::vector<std::string>{"p2"}); // on again
  g0.pump();
  EXPECT_EQ(g0.sched->published_pending("q.k"), 1u) << "a change made while off was missed";
  EXPECT_EQ(p->sched->pending_message_count("q.k"), 1u);

  p.reset();
  g0.pump(); // off
  EXPECT_EQ(g0.sched->published_pending("q.k"), 0u) << "kept with the router off";
  EXPECT_EQ(g0.sched->pending_message_count("q.k"), 1u);
}

// RT-1: with group 0 alone, msg-pending reads the local FIFO as today, nothing is published, and
// the router is never consulted, exec_router::published_pending's included.
TEST(RouterS2cR, OneGroupPublishesNothingAndNeverConsults) {
  cvc::app app;
  r_world g0(app);
  const int pid = g0.submit(R"((begin (msg-send "z" "a") (msg-send "z" "b") (msg-pending "z")))");
  g0.pump();
  const std::optional<value_t> n = g0.sched->get_result(pid);
  ASSERT_TRUE(n);
  EXPECT_EQ(se::to_string(*n), "2");
  EXPECT_EQ(g0.sched->published_pending("z"), 0u);
  EXPECT_EQ(app.exec_router().published_pending("z"), 0u);
  EXPECT_FALSE(app.exec_router().active());
  EXPECT_EQ(app.exec_router().consulted(), 0u);
}

// On a continuous pool (threads 0, 1, 2, 4): a process in R polls (msg-pending) of a key homed at H
// while S sends to it, and sees every message once H applied and published them: read on R's
// thread from H's publish on another. CVC_ROUTER_R_THREADS=<n> runs one thread count.
TEST(RouterS2cR, MsgPendingElsewhereOnAPool) {
  std::vector<unsigned> counts{0, 1, 2, 4};
  if (const char *v = std::getenv("CVC_ROUTER_R_THREADS"); v && *v)
    counts = {static_cast<unsigned>(std::strtoul(v, nullptr, 10))};
  constexpr int kMessages = 200;
  for (const unsigned threads : counts) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    cvc::app app;
    cvc::state::instance(app)("state_exec.defaults.limits.async_steps_per_cpu_ms")
        .value(std::string("0"));
    cvc::pool_options opts;
    opts.threads = threads;
    opts.pump_steps = 97;
    opts.pump_seconds = std::numeric_limits<double>::infinity();
    cvc::exec_pool &pool = app.exec_pool(opts);
    r_world h(app, "h", {"h"}), r(app, "r"), s(app, "s");
    const std::string n = std::to_string(kMessages);
    const int pr = r.submit("(begin (set seen 0) (while (< seen " + n +
                            ") (begin (set seen (msg-pending \"h.k\")) (if (< seen " + n +
                            ") (sleep 0.001) nil))) seen)");
    const int ps =
        s.submit("(begin (for i (range " + n + ") (msg-send \"h.k\" (str i))) \"sent\")");
    for (r_world *w : {&h, &r, &s})
      pool.attach(*w->group);
    bool done = false;
    const auto t0 = std::chrono::steady_clock::now();
    while (!done &&
           std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60)) { // hang guard
      if (!pool.pump_host(std::numeric_limits<double>::infinity()))
        pool.wait_for_work(0.01);
      pool.with_group(*r.group, [&] { done = se::is_finished(r.status(pr)); });
    }
    for (r_world *w : {&h, &r, &s})
      pool.detach(*w->group);
    ASSERT_TRUE(done) << "the reader never saw every message";
    const std::optional<value_t> seen = r.sched->get_result(pr);
    ASSERT_TRUE(seen);
    EXPECT_EQ(se::to_string(*seen), n);
    EXPECT_EQ(s.result(ps), "sent");
    EXPECT_EQ(h.sched->pending_message_count("h.k"), static_cast<std::size_t>(kMessages));
    EXPECT_EQ(h.sched->published_pending("h.k"), static_cast<std::size_t>(kMessages));
  }
}

// --- S2c: across groups (S2.md 4) ---
//
// K's cases (S2c.6: MS-11, the merged ps and inspect), written against S2c.0's declarations
// (async_scheduler::published_pending, exec_router::owner_rows and published_pending) before
// S2c.2. The groups are rt_nodes pumped by hand, so a read in one group follows the pump of
// another that published what it reads; the moved process's cell uses Stage 3's pool.move
// between the groups of a listed spawn set, each pumped fewer than 10 times (no forced move under
// CVC_EXEC_FORCE_PROCESS_MOVE=1).

namespace {

// `script` submitted to group node `n` as `owner` and `uid`.
int s2ck_submit_as(rt_node &n, const std::string &script, const std::string &owner,
                   const std::string &uid) {
  execute_options o;
  o.env = environment::extend(n.env());
  o.max_time = kRtProcessCeiling;
  o.owner = owner;
  o.uid = uid;
  return n.group()->execute(script, o);
}

// Pump `n` by hand until `pid` ended (a hang guard of 200 pumps): what it came to.
std::string s2ck_run(rt_node &n, int pid) {
  for (int i = 0; i < 200 && !n.finished(pid); ++i)
    n.pump();
  return n.outcome(pid);
}

// A value as text: a string bare, anything else as to_string writes it.
std::string s2ck_text(const value_t &v) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return *s;
  return to_string(v);
}

// One dict of a result: its keys in order, and each key's value as text.
struct s2ck_dict {
  std::vector<std::string> keys;
  std::map<std::string, std::string> text;
  std::map<std::string, value_t> value;
  std::string at(const std::string &k) const {
    const auto it = text.find(k);
    return it == text.end() ? "<absent>" : it->second;
  }
};

s2ck_dict s2ck_dict_of(const value_t &v) {
  s2ck_dict out;
  if (const auto *d = std::get_if<dict_ptr>(&v.v))
    for (const auto &[k, x] : **d) {
      out.keys.push_back(k);
      out.text[k] = s2ck_text(x);
      out.value.emplace(k, x);
    }
  return out;
}

// `pid`'s result at `sched` as a list of dicts (a (ps)): empty, and a failure, for anything else.
std::vector<s2ck_dict> s2ck_rows(async_scheduler &sched, int pid) {
  std::vector<s2ck_dict> out;
  const std::optional<value_t> r = sched.get_result(pid);
  if (!r || !std::holds_alternative<list_ptr>(r->v)) {
    ADD_FAILURE() << "(ps) gave no list: " << rt_outcome(sched, pid);
    return out;
  }
  for (const value_t &x : *std::get<list_ptr>(r->v))
    out.push_back(s2ck_dict_of(x));
  return out;
}

std::vector<int> s2ck_pids(const std::vector<s2ck_dict> &rows) {
  std::vector<int> out;
  for (const s2ck_dict &d : rows)
    out.push_back(std::atoi(d.at("pid").c_str()));
  return out;
}

// The pids of `sched`'s table of `owner` ("" every one), in its list_processes order.
std::vector<int> s2ck_local_pids(async_scheduler &sched, const std::string &owner) {
  std::vector<int> out;
  for (const process_info &i : sched.list_processes())
    if (owner.empty() || i.owner == owner)
      out.push_back(i.pid);
  return out;
}

// A (ps) row's keys, in local (ps)'s order.
std::vector<std::string> s2ck_ps_keys() {
  return {"pid", "name", "status", "priority", "uid", "steps", "scope", "owner", "os"};
}

} // namespace

// MS-11 (td 8.4; S2-Q9, S2.md 4; S2c.2): (msg-pending key) in a group other than the key's home
// reads the count the home last published, so it is at most a pump stale. H homes docs.h; S sends
// to docs.h.k, R reads. Before H drained the sends R reads 0; once H pumped, 3; a fourth send
// posted and not yet drained: still 3; after H's next pump, 4; a receiver at H takes one: 3 after
// that pump; three more taken: 0. With group 0 alone (RT-1), msg-pending never consults the
// router.
TEST(Router, MS11_RemotePendingIsAtMostAPumpStale) {
  {
    SCOPED_TRACE("a key homed in another group");
    rt_app a(rt_pool(0));
    rt_node h(a.app, "h", {"docs.h"}, "h");
    rt_node r(a.app, "r", {"docs.r"}, "r");
    rt_node s(a.app, "s", {"docs.s"}, "s");
    ASSERT_TRUE(a.router().active());
    const auto pending = [&] {
      return s2ck_run(r, r.submit("(msg-pending \"" + std::string(kMsKey) + "\")"));
    };
    const auto send = [&](int n) {
      std::string script = "(begin";
      for (int k = 0; k < n; ++k)
        script += " (msg-send \"" + std::string(kMsKey) + "\" \"m" + std::to_string(k) + "\")";
      EXPECT_EQ(s2ck_run(s, s.submit(script + " \"sent\")")), "sent");
    };
    const auto take = [&](int n) {
      std::vector<int> pids;
      for (int k = 0; k < n; ++k)
        pids.push_back(h.submit(rt_recv(kMsKey)));
      h.pump();
      for (const int pid : pids)
        EXPECT_TRUE(h.finished(pid))
            << "a receive at the home did not take a pending message: " << h.outcome(pid);
    };
    h.pump(); // H's first run loop: nothing pending yet
    EXPECT_EQ(pending(), "0");
    send(3);
    EXPECT_TRUE(h.posted()) << "S's sends were not posted to the home";
    EXPECT_EQ(pending(), "0") << "read before the home drained the sends";
    h.pump();
    EXPECT_EQ(pending(), "3") << "the home's published count, after its pump";
    send(1);
    EXPECT_EQ(pending(), "3") << "a send not yet drained at the home: a pump stale";
    h.pump();
    EXPECT_EQ(pending(), "4");
    take(1);
    EXPECT_EQ(pending(), "3") << "one taken at the home";
    take(3);
    EXPECT_EQ(pending(), "0") << "all taken at the home (the key's count erased)";
  }
  {
    SCOPED_TRACE("group 0 alone (RT-1)");
    rt_app a;
    rt_node g0(a.app);
    EXPECT_EQ(
        s2ck_run(g0,
                 g0.submit(R"((begin (msg-send "ms11.q" "a") (msg-send "ms11.q" "b") "sent"))")),
        "sent");
    EXPECT_FALSE(a.router().active());
    const std::uint64_t before = a.router().consulted();
    EXPECT_EQ(s2ck_run(g0, g0.submit(R"((msg-pending "ms11.q"))")), "2");
    EXPECT_EQ(a.router().consulted(), before) << "msg-pending consulted the router";
  }
}

namespace {

// What (ps1-move-then ps) does for PS01's own-group cell, in one step of the caller (a step
// drains its group's ingress first, so (ps) in a later step might see the mover adopted). It posts
// a move of `pid` to `to` (pool.post_move, which any thread may call, inside pool work too), then
// drains the source, `from`, on a thread of its own (its token is free: nothing else pumps it), so
// the move applies there and posts the adopt to `to`; with `republish` that drain is a pump of 0
// steps, whose run loop republishes the source without the pid. It waits for that thread, so the
// adopt is posted to the caller's own group while that group's pump runs the caller, and records
// what the directory and the source show then. Then it calls its argument, the (ps) native, and
// records whether the caller's group had adopted the mover by its end: the window is checked.
struct s2ck_mover {
  cvc::exec_pool *pool = nullptr;
  const exec_directory *directory = nullptr;
  exec_group *from = nullptr;
  exec_group *to = nullptr;
  int pid = -1;
  bool republish = false;
  bool moved = false; // the move's done, on the helper thread (read after its join)
  std::string error;
  bool named_to = false;   // after the move: the directory names `to`
  bool source_row = false; // after the move: the source still publishes a row of it
  int adopted = -1;        // after (ps): 1 when `to` had it in its table (its own pump's thread)

  value_t move_then(call_args a) {
    if (a.size() != 1 || !std::holds_alternative<native_fn>(a[0].v))
      throw std::runtime_error("ps1-move-then: give it ps");
    std::thread helper([this] {
      try {
        if (!pool->post_move(pid, *to, [this](bool ok) { moved = ok; })) {
          error = "post_move refused";
          return;
        }
        if (republish) {
          from->pump({0, kRtInf});
        } else {
          async_scheduler::pump_owner_scope token(from->sched());
          from->sched().drain_ingress();
        }
      } catch (const std::exception &e) {
        error = e.what();
      }
    });
    helper.join();
    const std::optional<directory_entry> e = directory->find(pid);
    named_to = e && e->group == to->route();
    source_row = from->sched().published_info(pid).has_value();
    value_t rows = std::get<native_fn>(a[0].v)(call_args(std::span<const value_t>{}, a.context()));
    adopted = to->sched().get_process_info(pid) ? 1 : 0;
    return rows;
  }
};

// PS01's cell for a move into the caller's own group: a listed set "doc1" of two groups whose
// children have (ps1-move-then); the mover spawned first (into one group), the caller second (into
// the other); the mover's group pumped once (it publishes the mover). The caller's
// (ps1-move-then ps) moves the mover into its own group and lists, with the adopt posted to that
// group and not drained, the source's row stale or, with `republish`, gone. The mover is listed
// exactly once.
void s2ck_ps_own_group(bool republish) {
  rt_app w(rt_pool(0));
  cvc::exec_pool &pool = w.pool();
  s2ck_mover m;
  m.pool = &pool;
  m.directory = &w.router().directory();
  m.republish = republish;
  cvc::spawn_set::options so;
  so.groups = 2;
  so.how = cvc::spawn_set::drive::listed;
  // The children may move (the mover must): (ps1-move-then) reaches no scheduler, host or group of
  // the child's, only the case's s2ck_mover, and only the caller, which never moves, calls it.
  so.context = make_spawn_context(
      nullptr,
      [&m](const environment_ptr &env, intrinsics_context &) {
        builtins::register_fn(env, "ps1-move-then",
                              [mp = &m](call_args a) -> value_t { return mp->move_then(a); });
      },
      spawn_flags{true});
  std::unique_ptr<cvc::spawn_set> set = s3b_make_set(w.app, "doc1", std::move(so));
  ASSERT_TRUE(set);
  const std::vector<exec_group *> gs = set->groups();
  ASSERT_EQ(gs.size(), 2u);
  execute_options eo;
  eo.max_time = kRtProcessCeiling;
  const int mover = set->spawn(rt_loop(), eo, nil_value());
  const int caller = set->spawn("(ps1-move-then ps)", eo, nil_value());
  const auto group_of = [&](int pid) -> exec_group * {
    const std::optional<directory_entry> e = w.router().directory().find(pid);
    for (exec_group *g : gs)
      if (e && e->group == g->route())
        return g;
    return nullptr;
  };
  m.pid = mover;
  m.from = group_of(mover);
  m.to = group_of(caller);
  ASSERT_TRUE(m.from && m.to && m.from != m.to) << "the mover and the caller share a group";
  const std::vector<exec_group *> first{m.from}, second{m.to};
  pool.pump_all(first, {500, kRtInf}, kRtNoDeadline); // the mover runs; its group publishes it
  ASSERT_TRUE(m.from->sched().published_info(mover)) << "the source published no row for it";
  pool.pump_all(second, {kRtSteps, kRtInf}, kRtNoDeadline); // the caller: the move, then (ps)
  ASSERT_EQ(m.error, "");
  ASSERT_TRUE(m.moved) << "the move was not taken";
  ASSERT_TRUE(rt_finished(m.to->sched(), caller)) << rt_outcome(m.to->sched(), caller);
  // The window: the directory named the caller's group, which had not adopted the mover by the
  // end of its (ps).
  ASSERT_TRUE(m.named_to) << "the directory did not name the target after the move";
  ASSERT_EQ(m.adopted, 0) << "(ps) not run (-1), or the mover adopted by its end (1)";
  EXPECT_EQ(m.source_row, !republish) << "the source's row of the mover after the move";
  const std::vector<int> pids = s2ck_pids(s2ck_rows(m.to->sched(), caller));
  EXPECT_EQ(std::count(pids.begin(), pids.end(), mover), 1)
      << "a process moving into the caller's own group, listed "
      << std::count(pids.begin(), pids.end(), mover) << " times";
  EXPECT_EQ(pids, (std::vector<int>{caller, mover})) << "the caller's row, then the mover's";
}

} // namespace

// S2c ps (S2-Q8, S2.md 4; S2c.2): an owned caller's (ps) lists its owner's processes in every
// group, from the other groups' published rows. Groups B (created first, so its pids are lower)
// and A of owner doc1, U unowned. B runs b1 and b2 (doc1, uid ub) and bx (doc2); A runs a1
// (doc1). Once B published:
// - a doc1 caller in A lists A's doc1 rows first, as local (ps) does, then b1 and b2 in pid order,
//   with the local rows' keys, and pid, name, status, priority (the base), uid, scope and owner as
//   B's table has them; bx is absent;
// - a doc2 caller in A lists itself, then bx;
// - an unowned caller in U lists U's rows only.
// A process moved between groups (pool.post_move between a listed set's two groups, applied at
// the source's drain) is listed exactly once at each point: with the target's adopt posted and the
// source's row stale; with the source republished without it (a 0-step pump) and the target's
// adopt still posted; and once the target published it. And moved into the caller's own group
// (s2ck_ps_own_group), with the source's row stale, then with it republished: listed exactly
// once, though the caller's live table has no row of it then (the directory places it in the
// caller's own group, whose arriving row has it).
TEST(Router, S2cPS01_MergedPsAcrossGroups) {
  {
    SCOPED_TRACE("two groups of one owner");
    rt_app w(rt_pool(0));
    rt_node b(w.app, "ps1b", {"docs.ps1b"}, "doc1");
    rt_node a(w.app, "ps1a", {"docs.ps1a"}, "doc1");
    rt_node u(w.app, "ps1u", {"docs.ps1u"}, "");
    const int b1 = s2ck_submit_as(b, rt_loop(), "doc1", "ub");
    const int b2 = s2ck_submit_as(b, rt_loop(), "doc1", "ub");
    const int bx = s2ck_submit_as(b, rt_loop(), "doc2", "ux");
    const int a1 = s2ck_submit_as(a, rt_loop(), "doc1", "ua");
    b.pump(); // B publishes its rows
    a.pump();
    ASSERT_TRUE(b.sched().published_info(b1)) << "B published no row for b1";

    const int c1 = s2ck_submit_as(a, "(ps)", "doc1", "ua");
    s2ck_run(a, c1);
    const std::vector<s2ck_dict> rows = s2ck_rows(a.sched(), c1);
    std::vector<int> want = s2ck_local_pids(a.sched(), "doc1");
    {
      std::vector<int> local = want;
      std::sort(local.begin(), local.end());
      EXPECT_EQ(local, (std::vector<int>{a1, c1})) << "A's own doc1 rows";
    }
    want.push_back(b1);
    want.push_back(b2);
    EXPECT_EQ(s2ck_pids(rows), want) << "A's rows, then B's of doc1 in pid order";
    for (const s2ck_dict &d : rows)
      EXPECT_EQ(d.keys, s2ck_ps_keys()) << "pid " << d.at("pid");
    for (const process_info &i : b.sched().list_processes()) {
      if (i.pid != b1 && i.pid != b2)
        continue;
      SCOPED_TRACE("B's pid " + std::to_string(i.pid));
      const auto it = std::find_if(rows.begin(), rows.end(), [&](const s2ck_dict &d) {
        return d.at("pid") == std::to_string(i.pid);
      });
      if (it == rows.end())
        continue; // the pid list above failed
      EXPECT_EQ(it->at("name"), i.name);
      EXPECT_EQ(it->at("status"), to_string(i.status));
      EXPECT_EQ(it->at("priority"), std::to_string(i.priority));
      EXPECT_EQ(it->at("uid"), "ub");
      EXPECT_EQ(it->at("scope"), i.scope);
      EXPECT_EQ(it->at("owner"), "doc1");
      EXPECT_TRUE(std::holds_alternative<int64_t>(it->value.at("steps").v));
    }

    const int c2 = s2ck_submit_as(a, "(ps)", "doc2", "ux");
    s2ck_run(a, c2);
    EXPECT_EQ(s2ck_pids(s2ck_rows(a.sched(), c2)), (std::vector<int>{c2, bx}))
        << "another owner's caller: its own rows here, then bx";

    const int cu = s2ck_submit_as(u, "(ps)", "", "");
    s2ck_run(u, cu);
    EXPECT_EQ(s2ck_pids(s2ck_rows(u.sched(), cu)), (std::vector<int>{cu}))
        << "an unowned caller's (ps) is local";
  }
  {
    SCOPED_TRACE("a process moved between groups");
    rt_app w(rt_pool(0));
    cvc::exec_pool &pool = w.pool();
    rt_node a(w.app, "ps1m", {"docs.ps1m"}, "doc1");
    std::unique_ptr<cvc::spawn_set> set =
        s3b_make_set(w.app, "doc1", {.groups = 2, .how = cvc::spawn_set::drive::listed});
    ASSERT_TRUE(set);
    const std::vector<exec_group *> gs = set->groups();
    ASSERT_EQ(gs.size(), 2u);
    std::vector<int> kids;
    execute_options eo;
    eo.max_time = kRtProcessCeiling;
    for (int k = 0; k < 3; ++k)
      kids.push_back(set->spawn(rt_loop(), eo, nil_value()));
    pool.pump_all(gs, {500, kRtInf}, kRtNoDeadline); // each group once: they publish
    const int mover = kids[0];
    const std::optional<directory_entry> at = w.router().directory().find(mover);
    ASSERT_TRUE(at);
    exec_group *const src = at->group == gs[0]->route() ? gs[0] : gs[1];
    exec_group *const to = src == gs[0] ? gs[1] : gs[0];
    ASSERT_TRUE(src->sched().published_info(mover)) << "the source published no row for it";
    // A doc1 caller's (ps) in A: its pids, and what they should be (A's doc1 rows, the callers so
    // far, then the children in pid order).
    std::vector<int> sorted_kids = kids;
    std::sort(sorted_kids.begin(), sorted_kids.end());
    const auto listed = [&] {
      const int c = s2ck_submit_as(a, "(ps)", "doc1", "ua");
      s2ck_run(a, c);
      std::vector<int> want = s2ck_local_pids(a.sched(), "doc1");
      want.insert(want.end(), sorted_kids.begin(), sorted_kids.end());
      return std::make_pair(s2ck_pids(s2ck_rows(a.sched(), c)), want);
    };
    {
      const auto [pids, want] = listed();
      EXPECT_EQ(pids, want) << "before the move";
    }
    // The move posted (post_move: pool.move's wait would drain the target too) and applied at the
    // source's drain, which posts the adopt to the target and does not publish.
    bool moved = false;
    ASSERT_TRUE(pool.post_move(mover, *to, [&moved](bool ok) { moved = ok; }));
    {
      async_scheduler::pump_owner_scope token(src->sched());
      src->sched().drain_ingress();
    }
    ASSERT_TRUE(moved) << "the move was refused";
    const std::optional<directory_entry> now = w.router().directory().find(mover);
    ASSERT_TRUE(now && now->group == to->route()) << "the directory does not name the target";
    const std::vector<exec_group *> source{src}, target{to};
    {
      SCOPED_TRACE("the target's adopt posted, the source's row stale");
      ASSERT_TRUE(src->sched().published_info(mover));
      ASSERT_FALSE(to->sched().get_process_info(mover));
      const auto [pids, want] = listed();
      EXPECT_EQ(std::count(pids.begin(), pids.end(), mover), 1);
      EXPECT_EQ(pids, want);
    }
    pool.pump_all(source, {0, kRtInf}, kRtNoDeadline); // the source republishes without it
    {
      SCOPED_TRACE("the target's adopt posted, the source republished");
      ASSERT_FALSE(src->sched().published_info(mover));
      ASSERT_FALSE(to->sched().get_process_info(mover));
      const auto [pids, want] = listed();
      EXPECT_EQ(std::count(pids.begin(), pids.end(), mover), 1);
      EXPECT_EQ(pids, want);
    }
    pool.pump_all(target, {500, kRtInf}, kRtNoDeadline); // the target publishes it
    ASSERT_TRUE(to->sched().published_info(mover)) << "the target published no row for it";
    {
      const auto [pids, want] = listed();
      EXPECT_EQ(pids, want) << "after the target published: each child once";
    }
  }
  if (threads_compiled_in) { // (ps1-move-then)'s drain runs on a thread of its own
    for (const bool republish : {false, true}) {
      SCOPED_TRACE(republish ? "moved into the caller's own group, the source republished"
                             : "moved into the caller's own group, the source's row stale");
      s2ck_ps_own_group(republish);
    }
  }
}

// S2c inspect (S2-Q9, S2.md 4; S2c.2): (inspect pid) of a process in another group of the caller's
// owner has elapsed_time (its row's run_seconds) and memory (its row's memory), as local inspect
// names them, and pid, name, status, priority, uid, scope, owner, steps, parent_pid, locks_held,
// effective_priority and priority_floor from the row, as before.
TEST(Router, S2cPS02_InspectElsewhereHasElapsedAndMemory) {
  rt_app w(rt_pool(0));
  rt_node b(w.app, "ps2b", {"docs.ps2b"}, "doc1");
  rt_node a(w.app, "ps2a", {"docs.ps2a"}, "doc1");
  const int b1 = s2ck_submit_as(b, rt_loop(), "doc1", "ub");
  b.pump();
  const std::optional<published_process> row = b.sched().published_info(b1);
  ASSERT_TRUE(row) << "B published no row for b1";
  const int c = s2ck_submit_as(a, "(inspect " + std::to_string(b1) + ")", "doc1", "ua");
  s2ck_run(a, c);
  const std::optional<value_t> r = a.sched().get_result(c);
  ASSERT_TRUE(r && std::holds_alternative<dict_ptr>(r->v)) << a.outcome(c);
  const s2ck_dict d = s2ck_dict_of(*r);
  std::string keys;
  for (const std::string &k : d.keys)
    keys += k + " ";
  SCOPED_TRACE("keys: " + keys);
  ASSERT_TRUE(d.value.count("elapsed_time")) << "no elapsed_time";
  ASSERT_TRUE(d.value.count("memory")) << "no memory";
  const value_t &elapsed = d.value.at("elapsed_time");
  ASSERT_TRUE(std::holds_alternative<double>(elapsed.v)) << "elapsed_time is not a float";
  EXPECT_EQ(std::get<double>(elapsed.v), row->run_seconds);
  const value_t &memory = d.value.at("memory");
  ASSERT_TRUE(std::holds_alternative<int64_t>(memory.v)) << "memory is not an int";
  EXPECT_EQ(std::get<int64_t>(memory.v), static_cast<int64_t>(row->memory));
  EXPECT_EQ(d.at("pid"), std::to_string(b1));
  EXPECT_EQ(d.at("name"), row->name);
  EXPECT_EQ(d.at("status"), to_string(row->status));
  EXPECT_EQ(d.at("priority"), std::to_string(row->base_priority));
  EXPECT_EQ(d.at("uid"), "ub");
  EXPECT_EQ(d.at("scope"), row->scope);
  EXPECT_EQ(d.at("owner"), "doc1");
  EXPECT_EQ(d.at("steps"), std::to_string(row->steps));
  EXPECT_EQ(d.at("parent_pid"), std::to_string(row->parent_pid));
  EXPECT_EQ(d.at("locks_held"), std::to_string(row->locks_held.size()));
  EXPECT_EQ(d.at("effective_priority"), std::to_string(row->effective_priority));
  EXPECT_EQ(d.at("priority_floor"), std::to_string(row->floor));
}

// --- S2c (F2) ---

#include <cvc/state/state_exec/exceptions.h> // exception_summary

namespace {

// (msg-pending key) read by a new process in `w`'s group, pumped once: its result as text.
std::string f2_pending(r_world &w, const std::string &key) {
  const int pid = w.submit("(msg-pending \"" + key + "\")");
  w.pump();
  const std::optional<value_t> n = w.sched->get_result(pid);
  return n ? se::to_string(*n) : std::string("(no result)");
}

// A process of `owner` parked in `w`'s scheduler (a receive on a key nothing sends), not yet run.
int f2_parked(r_world &w, const std::string &owner, const std::string &key) {
  se::execute_options o;
  o.env = se::environment::extend(w.env);
  o.owner = owner;
  o.max_time = 300.0; // a backstop only
  const std::string src = "(get-attr (msg-recv \"" + key + "\") \"payload\")";
  return w.group ? w.group->execute(src, o) : w.sched->execute(src, o);
}

// How `pid` ended, for a failure's message.
std::string f2_how(r_world &w, int pid) {
  const std::optional<value_t> e = w.sched->get_exit_exception(pid);
  return e ? se::exception_summary(*e) : w.sched->get_exit_error(pid).value_or("");
}

} // namespace

// R2b SF-2: group 0, alone (the router off), holds two messages on a key no prefix covers, and is
// idle: no process, nothing queued. A prefixed group's registration turns the router on, and
// nothing else is posted to group 0: the next frame pumps it all the same (the registration's
// no-op), its run loop publishes every key, and msg-pending in the other group reads 2. Before,
// nothing pumped an idle group 0 and the read stayed 0. A registration with the router on already
// posts nothing, the no-op changes no FIFO or counter, and a group 0 that holds no message is not
// woken (a frame pumps it no more than before).
TEST(RouterF2, GroupZerosCountsArePublishedWhenTheRouterTurnsOn) {
  cvc::app app;
  se::async_scheduler &g0 = app.exec_scheduler();
  {
    r_world c(app, "c", {"c"}); // on, group 0 holding nothing
    EXPECT_FALSE(g0.has_pending_ingress()) << "a group 0 with no message was woken";
  } // off
  ASSERT_FALSE(app.exec_router().active());
  ASSERT_TRUE(app.exec_router().post_message("jobs.q", str("a")));
  ASSERT_TRUE(app.exec_router().post_message("jobs.q", str("b")));
  app.exec_pump_frame(); // group 0 pumped for them: queued
  ASSERT_FALSE(app.exec_router().active());
  ASSERT_FALSE(g0.has_pending_ingress());
  ASSERT_EQ(g0.pending_message_count("jobs.q"), 2u);
  EXPECT_EQ(g0.published_pending("jobs.q"), 0u) << "published with the router off";
  const se::async_scheduler::ingress_stats before = g0.ingress_counters();
  r_world d(app, "d", {"d"}); // on
  ASSERT_TRUE(app.exec_router().active());
  app.exec_pump_frame();
  EXPECT_EQ(g0.published_pending("jobs.q"), 2u) << "group 0 was not pumped once the router was on";
  EXPECT_EQ(f2_pending(d, "jobs.q"), "2");
  EXPECT_FALSE(g0.has_pending_ingress());
  EXPECT_EQ(g0.pending_message_count("jobs.q"), 2u) << "the no-op changed a FIFO";
  const se::async_scheduler::ingress_stats after = g0.ingress_counters();
  EXPECT_EQ(after.control_refused, before.control_refused);
  EXPECT_EQ(after.throw_dropped, before.throw_dropped);
  EXPECT_EQ(after.destroy_dropped, before.destroy_dropped);
  EXPECT_EQ(after.stale_dropped, before.stale_dropped);
  r_world e(app, "e", {"e"}); // the router on already
  EXPECT_FALSE(g0.has_pending_ingress()) << "a registration with the router on posted to group 0";
}

// R2b U-1: pool.kill_owner drains group 0 on the calling thread (its token free), applying the
// sends queued there and the kill of its last process outside a run loop; with no process and
// nothing queued after, no frame pumps group 0. The drain publishes what it applied: msg-pending
// in another group reads the two messages, and the killed process's published row says killed.
// Before, both stayed as group 0's last run loop published them (0, and waiting).
TEST(RouterF2, AKillOwnersDrainOfGroupZeroIsPublished) {
  cvc::app app;
  r_world zero(app);
  r_world d(app, "d", {"d"}); // the router on
  const int pid = f2_parked(zero, "x", "f2.never");
  app.exec_pump_frame(); // it parks; group 0 publishes
  ASSERT_EQ(zero.status(pid), se::process_status::waiting) << f2_how(zero, pid);
  ASSERT_FALSE(zero.sched->has_pending_ingress());
  ASSERT_TRUE(app.exec_router().post_message("jobs.q", str("a")));
  ASSERT_TRUE(app.exec_router().post_message("jobs.q", str("b")));
  app.exec_pool().kill_owner("x");
  ASSERT_FALSE(zero.sched->has_pending_ingress());
  ASSERT_EQ(zero.status(pid), se::process_status::killed);
  ASSERT_EQ(zero.sched->pending_message_count("jobs.q"), 2u);
  for (int f = 0; f < 3; ++f)
    app.exec_pump_frame(); // group 0 is idle: skipped
  EXPECT_EQ(zero.sched->published_pending("jobs.q"), 2u);
  EXPECT_EQ(f2_pending(d, "jobs.q"), "2");
  const std::optional<se::published_process> row = app.exec_router().info(pid);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->status, se::process_status::killed) << "the kill was not published";
}

// R2b U-1 for a group attached to the calling thread (a continuous pool with no workers), the
// half that was not a gap: kill_owner drains it under with_group, whose release queues it again,
// so its host's next pump runs a run loop that publishes what the drain applied: msg-pending
// elsewhere reads it, and the kill's row says killed. (It passed before the fix too.)
TEST(RouterF2, AKillOwnersDrainOfAnAttachedGroupIsPublishedByItsHost) {
  cvc::app app;
  cvc::pool_options po;
  po.threads = 0;
  po.pump_seconds = std::numeric_limits<double>::infinity();
  cvc::exec_pool &pool = app.exec_pool(po);
  r_world h(app, "h", {"h"}), r(app, "r");
  const int pid = f2_parked(h, "y", "h.never");
  pool.attach(*h.group);
  const auto status = [&] {
    se::process_status s = se::process_status::ready;
    pool.with_group(*h.group, [&] { s = h.status(pid); });
    return s;
  };
  const auto t0 = std::chrono::steady_clock::now();
  while (status() != se::process_status::waiting &&
         std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30)) // hang guard
    pool.pump_host(std::numeric_limits<double>::infinity());
  ASSERT_EQ(status(), se::process_status::waiting) << f2_how(h, pid);
  for (int i = 0; i < 3; ++i)
    pool.pump_host(std::numeric_limits<double>::infinity()); // nothing left to do there
  ASSERT_TRUE(app.exec_router().post_message("h.q", str("a")));
  ASSERT_TRUE(app.exec_router().post_message("h.q", str("b")));
  pool.kill_owner("y");
  ASSERT_EQ(status(), se::process_status::killed);
  for (int i = 0; i < 3; ++i)
    pool.pump_host(std::numeric_limits<double>::infinity()); // the host's loop
  EXPECT_EQ(h.sched->published_pending("h.q"), 2u);
  EXPECT_EQ(f2_pending(r, "h.q"), "2");
  const std::optional<se::published_process> row = app.exec_router().info(pid);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->status, se::process_status::killed) << "the kill was not published";
  pool.detach(*h.group);
}

// --- S2c (F4) ---

// The skeptic's U-1 (reviews/skeptic.md, "Unconfirmed"): pool.kill_owner from a group-0 callback
// run between the steps of a group-0 run loop (an on_end that a posted kill runs: current_pid()
// is -1 there, so kill_owner's in-pump check lets it through) drains group 0 under its token,
// inside that run loop. Its publish runs no run loop of its own there: the outer run stays
// running, honours a stop() made before the call, and its end publishes the kill. Before, a
// nested 0-step run reset the outer run: is_running() read false in the callback once kill_owner
// returned, and the run went on to its whole step budget.
TEST(RouterF4, AKillOwnerInsideGroupZerosRunLeavesThatRunAlone) {
  cvc::app app;
  r_world zero(app);
  r_world d(app, "d", {"d"}); // the router on
  se::async_scheduler &g0 = *zero.sched;
  cvc::exec_pool &pool = app.exec_pool();
  const int y = f2_parked(zero, "y", "f4.never");
  bool hooked = false, threw = false, running_after = false;
  se::execute_options o;
  o.env = se::environment::extend(zero.env);
  o.owner = "x";
  o.max_time = 300.0; // a backstop only
  o.on_end = [&](const se::process &) {
    hooked = true;
    g0.stop(); // the outer run stops after this step
    try {
      pool.kill_owner("y");
    } catch (...) {
      threw = true;
    }
    running_after = g0.is_running();
  };
  const int x = g0.execute(std::string(R"((get-attr (msg-recv "f4.never") "payload"))"), o);
  app.exec_pump_frame(); // both park
  ASSERT_EQ(zero.status(x), se::process_status::waiting) << f2_how(zero, x);
  ASSERT_EQ(zero.status(y), se::process_status::waiting) << f2_how(zero, y);
  const int spinner = zero.submit(c_tests::kSpins); // runnable: the run steps it
  se::control_cmd kill;
  kill.what = se::control_cmd::kind::kill;
  ASSERT_TRUE(g0.post_control(x, std::move(kill))); // applied by the run's first drain
  constexpr std::uint64_t kBudget = 20000;
  const std::uint64_t taken = g0.sync_run_steps(kBudget);
  ASSERT_TRUE(hooked) << "the kill's on_end never ran";
  EXPECT_FALSE(threw);
  EXPECT_TRUE(running_after) << "a run nested in the outer run ended it";
  EXPECT_LT(taken, kBudget) << "the outer run dropped the stop() made before kill_owner";
  EXPECT_EQ(zero.status(y), se::process_status::killed);
  const std::optional<se::published_process> row = app.exec_router().info(y);
  ASSERT_TRUE(row);
  EXPECT_EQ(row->status, se::process_status::killed) << "the outer run's end did not publish it";
  g0.kill(spinner);
}

// The skeptic's F-D: group 0 published f4.k:3 while the router was on. The router went off, and
// the FIFO was emptied outside a run loop (take_pending_messages, as a mount move takes them,
// under the token), so no run loop saw the router off and the published map still says 3. A
// registration that turns the router on again wakes group 0 for that alone, with no message held:
// the frame pumps it, and its run loop publishes 0. Before, the wake waited for a message, and
// readers in other groups saw 3 until group 0 next ran, which for an idle group 0 is never.
TEST(RouterF2, GroupZerosStaleCountsAreClearedWhenTheRouterTurnsOn) {
  cvc::app app;
  se::async_scheduler &g0 = app.exec_scheduler();
  for (const char *m : {"a", "b", "c"})
    ASSERT_TRUE(g0.post_message("f4.k", str(m)));
  auto g1 = std::make_unique<r_world>(app, "g1", std::vector<std::string>{"g1"}); // on
  app.exec_pump_frame(); // group 0 queues them and publishes
  ASSERT_EQ(g0.pending_message_count("f4.k"), 3u);
  ASSERT_EQ(g0.published_pending("f4.k"), 3u);
  g1.reset(); // off
  ASSERT_FALSE(app.exec_router().active());
  {
    se::async_scheduler::pump_owner_scope token(g0);
    const std::vector<std::string> roots{"f4.k"};
    (void)g0.take_pending_messages(roots, {});
  }
  ASSERT_EQ(g0.total_pending_messages(), 0u);
  ASSERT_FALSE(g0.has_pending_ingress());
  ASSERT_EQ(g0.published_pending("f4.k"), 3u) << "no run loop ran: as published";
  r_world g2(app, "g2", {"g2"}); // on again
  app.exec_pump_frame();
  EXPECT_EQ(g0.published_pending("f4.k"), 0u) << "a count from before the router went off stayed";
  EXPECT_EQ(f2_pending(g2, "f4.k"), "0");
}

#include <cvc/state/state_exec/memory_tracker.h>

// F1's request (a) (the skeptic's F-H): publish_info's counter refresh, at most every 100 ms
// between rebuilds of the rows, takes peak_memory and message_count as it takes steps,
// run_seconds and memory. A running process's sends move no generation (ready <-> running does
// not), so its row is not rebuilt for them. Before, its published message_count and peak stayed
// as of its last rebuild (0 here) while its steps moved on.
TEST(RouterF4, ARunningProcesssSendsAndPeakAreRefreshedInItsRow) {
  cvc::app app;
  r_world zero(app);
  se::async_scheduler &g0 = *zero.sched;
  const int pid = zero.submit(R"((begin (set i 0)
      (while (< i 5) (begin (msg-send "f4.sink" "x") (set i (+ i 1))))
      (while #t (set i (+ i 1)))))");
  g0.sync_run_steps(0); // a publish with no step: its row built, nothing run
  std::optional<se::published_process> row = g0.published_info(pid);
  ASSERT_TRUE(row);
  ASSERT_EQ(row->steps, 0u);
  ASSERT_EQ(row->message_count, 0u);
  ASSERT_EQ(row->peak_memory, 0u);
  // A peak, by hand (nothing in the library writes the tracker), and 0 bytes now.
  auto &tracker = const_cast<se::memory_tracker &>(g0.mem_tracker());
  tracker.record_write(pid, 0xf4, 4096);
  tracker.record_delete(0xf4);
  // Run until a publish refreshes the counters: its steps move only then (or at a rebuild, which
  // nothing here causes). The refresh is at most every 100 ms; a 30 s hang guard.
  const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (row->steps == 0 && std::chrono::steady_clock::now() < give_up) {
    g0.sync_run_steps(1000);
    row = g0.published_info(pid);
    ASSERT_TRUE(row);
  }
  ASSERT_GT(row->steps, 0u) << "no refresh in 30 s";
  EXPECT_FALSE(se::is_finished(row->status));
  EXPECT_EQ(row->message_count, 5u) << "its sends are not in its published row";
  EXPECT_EQ(row->peak_memory, 4096u) << "its peak is not in its published row";
  EXPECT_EQ(row->memory, 0u);
  g0.kill(pid);
}
