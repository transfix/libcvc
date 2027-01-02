/*
  Copyright 2025 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or modify it
  under the terms of the GNU Lesser General Public License version
  2.1 as published by the Free Software Foundation.
*/

#include <atomic>
#include <boost/signals2/connection.hpp>
#include <chrono>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_hybrid_time.h>
#include <cvc/state/state_sync_adapter.h>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

namespace {

bool env_flag(const char *name) {
  const char *v = std::getenv(name);
  return v != nullptr && std::string(v) == "1";
}

// Helper to get a fresh-ish state subtree. cvc::state is a per-app
// singleton; tests use unique root paths to avoid cross-test pollution.
std::string unique_root(const std::string &tag) {
  static std::atomic<int> counter{0};
  int n = counter.fetch_add(1);
  return std::string("test_sync_") + tag + "_" + std::to_string(n);
}

} // namespace

TEST(StateSyncAdapterTest, AttachIsIdempotent) {
  cvc::app a;
  std::string root = unique_root("idem");
  cvc::state::instance(a)(root + ".child").value("seed");

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  EXPECT_FALSE(adapter.is_attached());
  adapter.attach();
  EXPECT_TRUE(adapter.is_attached());
  std::size_t paths1 = adapter.observed_paths();
  adapter.attach();
  EXPECT_EQ(paths1, adapter.observed_paths());
}

TEST(StateSyncAdapterTest, LocalChangeIsJournaled) {
  cvc::app a;
  std::string root = unique_root("local");
  cvc::state::instance(a)(root + ".x").value("0");

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  cvc::state::instance(a)(root + ".x").value("42");

  EXPECT_GE(adapter.local_mutation_count(), 1u);
  EXPECT_GE(adapter.journal().size(), 1u);
  auto snap = adapter.journal().snapshot();
  bool found = false;
  for (const auto &m : snap) {
    if (m.path == root + ".x" && m.string_value == "42") {
      found = true;
      EXPECT_EQ(m.op, cvc::state_mutation_op::set_value);
      EXPECT_FALSE(m.mutation_id.empty());
      EXPECT_GT(m.sequence, 0u);
    }
  }
  EXPECT_TRUE(found);
}

TEST(StateSyncAdapterTest, NewChildIsObservedLazily) {
  cvc::app a;
  std::string root = unique_root("lazy");
  cvc::state::instance(a)(root).touch();

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();
  std::size_t before = adapter.observed_paths();

  // Create a brand-new child after attach.
  cvc::state::instance(a)(root + ".freshChild").value("hello");

  EXPECT_GT(adapter.observed_paths(), before);
  // The FIRST value() on a fresh child fires valueChanged before childChanged reaches the
  // adapter, so the adapter journals the child's content when it first sees it: the initial set
  // replicates too. A subsequent set on the now-observed child lands in the journal as usual.
  const auto values_at = [&](const std::string &path) {
    std::vector<std::string> out;
    for (const auto &m : adapter.journal().snapshot())
      if (m.path == path && m.op == cvc::state_mutation_op::set_value)
        out.push_back(m.string_value);
    return out;
  };
  EXPECT_EQ(values_at(root + ".freshChild"), (std::vector<std::string>{"hello"}));
  cvc::state::instance(a)(root + ".freshChild").value("hello2");
  EXPECT_EQ(values_at(root + ".freshChild"), (std::vector<std::string>{"hello", "hello2"}));
  EXPECT_EQ(adapter.local_mutation_count(), 2u);
}

// What is first seen without content is not journaled: a node made on the way to another, or a
// touch (set_replicated's touch-then-write, whose write is then journaled once).
TEST(StateSyncAdapterTest, FirstSightJournalsOnlyContent) {
  cvc::app a;
  std::string root = unique_root("sight");
  cvc::state::instance(a)(root).touch();
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  cvc::state::instance(a)(root + ".a.b.c").value("deep");
  cvc::state &t = cvc::state::instance(a)(root + ".touched");
  t.touch();
  t.value("after touch");
  std::vector<std::string> paths;
  for (const auto &m : adapter.journal().snapshot())
    if (m.op == cvc::state_mutation_op::set_value)
      paths.push_back(m.path + "=" + m.string_value);
  EXPECT_EQ(paths, (std::vector<std::string>{root + ".a.b.c=deep", root + ".touched=after touch"}));
}

// A remote apply that makes a node is not journaled at first sight either (no echo).
TEST(StateSyncAdapterTest, RemoteApplyOfAFreshNodeDoesNotFeedback) {
  cvc::app a;
  std::string root = unique_root("remotefresh");
  cvc::state::instance(a)(root).touch();
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  cvc::state_mutation m;
  m.path = root + ".fresh.leaf";
  m.op = cvc::state_mutation_op::set_value;
  m.string_value = "from a peer";
  EXPECT_TRUE(adapter.apply_remote(m));
  EXPECT_EQ(cvc::state::instance(a)(root + ".fresh.leaf").value(), "from a peer");
  EXPECT_EQ(adapter.local_mutation_count(), 0u);
  EXPECT_EQ(adapter.journal().size(), 0u);
}

// A remote delete (a relay's read-scope retraction) takes the subtree out, never making a missing
// one, and journals nothing; the observers go with it, so a node made at that path later is
// observed afresh and its writes replicate.
TEST(StateSyncAdapterTest, ARemoteDeleteTakesTheSubtreeOut) {
  cvc::app a;
  std::string root = unique_root("remotedelete");
  cvc::state::instance(a)(root).touch();
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  cvc::state_mutation set;
  set.path = root + ".gone.leaf"; // "gone" is made on the way, with no observer of its own
  set.op = cvc::state_mutation_op::set_value;
  set.string_value = "v";
  ASSERT_TRUE(adapter.apply_remote(set));

  cvc::state_mutation del;
  del.path = root + ".gone";
  del.op = cvc::state_mutation_op::delete_subtree;
  EXPECT_TRUE(adapter.apply_remote(del));
  cvc::state &top = cvc::state::instance(a);
  EXPECT_EQ(top.findDescendant(root + ".gone"), nullptr) << "not made again by its parent's slot";
  EXPECT_EQ(top.findDescendant(root + ".gone.leaf"), nullptr);
  del.path = root + ".never";
  EXPECT_TRUE(adapter.apply_remote(del));
  EXPECT_EQ(top.findDescendant(root + ".never"), nullptr) << "a missing node is not made";
  EXPECT_EQ(adapter.journal().size(), 0u);

  cvc::state::instance(a)(root + ".gone.leaf").value("local");
  bool journaled = false;
  for (const auto &m : adapter.journal().snapshot())
    journaled = journaled || (m.path == root + ".gone.leaf" && m.string_value == "local");
  EXPECT_TRUE(journaled) << "a node made there later is observed again";
}

namespace {
std::uint64_t at_ms(std::uint64_t wall_ms) { return cvc::hybrid_time{wall_ms, 0}.packed(); }

cvc::state_mutation remote_delete(const std::string &path, std::uint64_t hlc) {
  cvc::state_mutation m;
  m.origin_node_id = "peer";
  m.path = path;
  m.op = cvc::state_mutation_op::delete_subtree;
  m.hlc_time = hlc;
  return m;
}
} // namespace

// A local removal is journaled as ONE delete_subtree at the removed node, though its childChanged
// reaches every observed ancestor, and the nodes below it add nothing. A removal while journaling
// is suppressed (a bulk load, a remote apply) is not.
TEST(StateSyncAdapterTest, ALocalRemovalIsJournaledOnce) {
  cvc::app a;
  std::string root = unique_root("localdelete");
  cvc::state::instance(a)(root + ".x.y.z").value("1");
  cvc::state::instance(a)(root + ".x.w").value("2");
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();
  const std::size_t before = adapter.journal().size();

  ASSERT_TRUE(cvc::state::instance(a)(root + ".x").removeChild("y"));
  const auto journal = adapter.journal().snapshot();
  ASSERT_EQ(journal.size(), before + 1);
  EXPECT_EQ(journal.back().op, cvc::state_mutation_op::delete_subtree);
  EXPECT_EQ(journal.back().path, root + ".x.y");
  EXPECT_EQ(journal.back().hlc_time, 0u) << "untimed without a clock";
  EXPECT_TRUE(adapter.tombstones().empty()) << "and so no tombstone";
  EXPECT_EQ(cvc::state::instance(a).findDescendant(root + ".x.y"), nullptr)
      << "the slots did not make it again";

  {
    cvc::state_sync_adapter::suppression_scope quiet(adapter);
    ASSERT_TRUE(cvc::state::instance(a)(root + ".x").removeChild("w"));
  }
  EXPECT_EQ(adapter.journal().size(), before + 1);

  // A node made at a removed path later is observed afresh, and its removal journaled again.
  cvc::state::instance(a)(root + ".x.y").value("again");
  ASSERT_TRUE(cvc::state::instance(a)(root + ".x").removeChild("y"));
  const auto after = adapter.journal().snapshot();
  EXPECT_EQ(after.back().op, cvc::state_mutation_op::delete_subtree);
  EXPECT_EQ(after.back().path, root + ".x.y");
}

// Two trees wired as a client is to its relay (the 2026-11-22 probe): a removal on the source
// reaches the replica, which journals nothing of its own for it.
TEST(StateSyncAdapterTest, ALocalDeleteReachesTheReplica) {
  cvc::app server, client;
  std::string root = unique_root("mirror");
  cvc::state::instance(server)(root).touch();
  cvc::state::instance(client)(root).touch();
  cvc::state_sync_adapter source(server, root, "srv");
  cvc::state_sync_adapter replica(client, root, "cli");
  source.set_on_local_mutation([&](const cvc::state_mutation &m) { replica.apply_remote(m); });
  source.attach();
  replica.attach();

  cvc::state::instance(server)(root + ".y.leaf").value("1");
  cvc::state::instance(server)(root + ".keep").value("2");
  ASSERT_EQ(cvc::state::instance(client)(root + ".y.leaf").value(), "1");

  ASSERT_TRUE(cvc::state::instance(server)(root).removeChild("y"));
  EXPECT_EQ(cvc::state::instance(client).findDescendant(root + ".y"), nullptr);
  EXPECT_NE(cvc::state::instance(client).findDescendant(root + ".keep"), nullptr);
  EXPECT_EQ(replica.journal().size(), 0u) << "an applied delete is not echoed";
}

// With a clock, a local delete is timed and leaves a tombstone, as a timed remote one does. A
// remote write at or below it no later than it is buried; a later one, one above or beside it, an
// untimed one and a delete are not.
TEST(StateSyncAdapterTest, ATombstoneBuriesOlderWritesBelowIt) {
  cvc::app a;
  std::string root = unique_root("tombstone");
  cvc::state::instance(a)(root + ".x.y.z").value("1");
  cvc::hybrid_clock clock;
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.set_clock(&clock);
  adapter.attach();

  ASSERT_TRUE(cvc::state::instance(a)(root + ".x").removeChild("y"));
  const auto journal = adapter.journal().snapshot();
  ASSERT_FALSE(journal.empty());
  const std::uint64_t t = journal.back().hlc_time;
  EXPECT_NE(t, 0u);
  const auto stones = adapter.tombstones();
  ASSERT_EQ(stones.size(), 1u);
  EXPECT_EQ(stones[0].path, root + ".x.y");
  EXPECT_EQ(stones[0].hlc_time, t);
  EXPECT_EQ(stones[0].origin_node_id, "nodeA");
  EXPECT_EQ(stones[0].sequence, journal.back().sequence) << "a repeat keeps its identity";

  cvc::state_mutation w;
  w.origin_node_id = "peer";
  w.op = cvc::state_mutation_op::set_value;
  w.path = root + ".x.y.z";
  w.hlc_time = t - 1;
  EXPECT_TRUE(adapter.buried(w));
  w.hlc_time = t;
  EXPECT_TRUE(adapter.buried(w)) << "a tie goes to the delete";
  w.hlc_time = t + 1;
  EXPECT_FALSE(adapter.buried(w)) << "made after its writer saw the delete";
  w.hlc_time = 0;
  EXPECT_FALSE(adapter.buried(w)) << "untimed";
  w.hlc_time = t - 1;
  w.path = root + ".x.y";
  EXPECT_TRUE(adapter.buried(w)) << "at the deleted node";
  w.path = root + ".x";
  EXPECT_FALSE(adapter.buried(w)) << "above it";
  w.path = root + ".x.yy";
  EXPECT_FALSE(adapter.buried(w)) << "beside it";
  w.path = root + ".x.y.z";
  w.op = cvc::state_mutation_op::delete_subtree;
  EXPECT_FALSE(adapter.buried(w)) << "a delete always applies";

  // A later delete above takes the tombstones below it.
  EXPECT_TRUE(adapter.apply_remote(remote_delete(root + ".x", t + 10)));
  const auto merged = adapter.tombstones();
  ASSERT_EQ(merged.size(), 1u);
  EXPECT_EQ(merged[0].path, root + ".x");
  EXPECT_EQ(merged[0].origin_node_id, "peer");
  EXPECT_EQ(adapter.journal().size(), journal.size()) << "a remote delete is not journaled";
}

// Tombstones are kept newest first up to the cap, and for the ttl before the newest.
TEST(StateSyncAdapterTest, TombstonesAreBounded) {
  cvc::app a;
  std::string root = unique_root("tombcap");
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();
  for (int i = 1; i <= 3; ++i)
    adapter.apply_remote(remote_delete(root + ".a" + std::to_string(i), at_ms(1000 * i)));
  EXPECT_EQ(adapter.tombstones().size(), 3u);
  adapter.apply_remote(remote_delete(root + ".untimed", 0));
  EXPECT_EQ(adapter.tombstones().size(), 3u) << "an untimed delete leaves none";

  adapter.set_tombstone_limits(2, std::chrono::minutes(10));
  auto stones = adapter.tombstones();
  ASSERT_EQ(stones.size(), 2u);
  EXPECT_EQ(stones[0].path, root + ".a2") << "oldest first, the oldest gone";
  EXPECT_EQ(stones[1].path, root + ".a3");

  adapter.set_tombstone_limits(10, std::chrono::milliseconds(500));
  stones = adapter.tombstones();
  ASSERT_EQ(stones.size(), 1u);
  EXPECT_EQ(stones[0].path, root + ".a3") << "a2 is 1 s before the newest";
}

TEST(StateSyncAdapterTest, RemoteApplyDoesNotFeedback) {
  cvc::app a;
  std::string root = unique_root("remote");
  cvc::state::instance(a)(root + ".y").value("0");

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  cvc::state_mutation m;
  m.path = root + ".y";
  m.op = cvc::state_mutation_op::set_value;
  m.string_value = "remote-value";
  EXPECT_TRUE(adapter.apply_remote(m));

  // Confirm the local tree reflects the remote change.
  EXPECT_EQ(cvc::state::instance(a)(root + ".y").value(), "remote-value");
  // And confirm the remote change did NOT loop back into the
  // journal as a local mutation.
  EXPECT_EQ(adapter.local_mutation_count(), 0u);
  EXPECT_EQ(adapter.remote_mutation_count(), 1u);
}

namespace {
// Applies the peer's delete of PATH, and runs WHILE_GOING on another thread once the node is out of
// the tree and before the adapter's slots hear of it: the window a local write on the frame's
// thread has while a connection's reader thread applies a delete. The app's root signals first.
void delete_with(cvc::app &a, cvc::state_sync_adapter &adapter, const std::string &path,
                 const std::function<void()> &while_going) {
  bool ran = false;
  boost::signals2::scoped_connection c =
      cvc::state::instance(a).childChanged.connect([&](const std::string &name) {
        if (ran || name != path)
          return;
        ran = true;
        std::thread(while_going).join();
      });
  ASSERT_TRUE(adapter.apply_remote(remote_delete(path, at_ms(1000))));
  ASSERT_TRUE(ran);
}
} // namespace

// A local write that found its node just before a peer's delete took it: the delete came after it,
// so the write is lost with the node. Nothing makes the node again, and nothing is journaled: not
// an empty value, and not the peer's delete as this node's own.
TEST(StateSyncAdapterTest, AWriteToANodeBeingDeletedJournalsNothing) {
  cvc::app a;
  const std::string root = unique_root("writegoing");
  cvc::state &top = cvc::state::instance(a);
  top(root + ".p.x").value("1");
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  for (const std::string &gone : {root + ".p.x", root + ".p"}) {
    SCOPED_TRACE(gone);
    cvc::pin_vector chain;
    const cvc::state::state_ptr x = top.sharedChild(root + ".p.x", &chain);
    x->value("held");
    const std::uint64_t before = adapter.local_mutation_count();
    delete_with(a, adapter, gone, [&] {
      x->touch();
      x->value("2");
      x->comment("c");
      x->hidden(true);
      x->readOnly(true);
      x->property("k", "v");
    });
    EXPECT_EQ(adapter.local_mutation_count(), before);
    EXPECT_EQ(top.findDescendant(gone), nullptr) << "not made again by the adapter's slots";
  }
}

// A local write that looks its node up just after a peer's delete took it makes it again: it is a
// write made after the delete. It replicates as a first write does, the adapter observes the new
// node, not the one that went, and what the write did not make again has no observers left.
TEST(StateSyncAdapterTest, ANodeMadeAgainAsItsDeleteIsAppliedIsObserved) {
  cvc::app a;
  const std::string root = unique_root("madeagain");
  cvc::state &top = cvc::state::instance(a);
  top(root).touch();
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();
  const std::string x = root + ".p.x";

  for (const std::string &gone : {x, root + ".p"})
    for (const bool touch_first : {false, true}) { // the room code touches a node it makes
      SCOPED_TRACE(gone + (touch_first ? " touch" : ""));
      top(x).value("first");
      top(root + ".p.y").value("beside");
      const std::uint64_t before = adapter.local_mutation_count();
      delete_with(a, adapter, gone, [&] {
        cvc::pin_vector chain;
        const cvc::state::state_ptr n = top.sharedChild(x, &chain);
        if (touch_first)
          n->touch();
        n->value("again");
      });
      ASSERT_NE(top.findDescendant(x), nullptr);
      EXPECT_EQ(top(x).value(), "again");
      ASSERT_EQ(adapter.local_mutation_count(), before + 1) << "the write, and once";
      cvc::state_mutation m = adapter.journal().snapshot().back();
      EXPECT_EQ(m.path, x);
      EXPECT_EQ(m.op, cvc::state_mutation_op::set_value);
      EXPECT_EQ(m.string_value, "again");

      top(x).value("later");
      ASSERT_EQ(adapter.local_mutation_count(), before + 2) << "the new node is observed";
      EXPECT_EQ(adapter.journal().snapshot().back().string_value, "later");
      EXPECT_EQ(adapter.observed_paths(), gone == x ? 3u : 2u) << "root, x and what still is";
    }
}

// An applied write holds the node it writes and each ancestor it signals: here the host takes the
// subtree out from a slot of that very write.
TEST(StateSyncAdapterTest, AnAppliedWriteHoldsTheChainItSignals) {
  cvc::app a;
  const std::string root = unique_root("applyholds");
  cvc::state &top = cvc::state::instance(a);
  top(root + ".p.x").value("1");
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  bool freed = false, freed_in_write = false;
  boost::signals2::scoped_connection died =
      top(root + ".p").destroyed.connect([&freed] { freed = true; });
  boost::signals2::scoped_connection remover = top(root + ".p.x").valueChanged.connect([&] {
    top(root).removeChild("p");
    freed_in_write = freed;
  });
  cvc::state_mutation set;
  set.path = root + ".p.x";
  set.op = cvc::state_mutation_op::set_value;
  set.string_value = "2";
  EXPECT_TRUE(adapter.apply_remote(set));
  EXPECT_FALSE(freed_in_write) << "its parent was freed under the write";
  EXPECT_TRUE(freed) << "and is freed once the write is done";
  EXPECT_EQ(top.findDescendant(root + ".p"), nullptr);
}

TEST(StateSyncAdapterTest, SuppressionScopeSilencesLocalChanges) {
  cvc::app a;
  std::string root = unique_root("suppress");
  cvc::state::instance(a)(root + ".z").value("0");

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  {
    cvc::state_sync_adapter::suppression_scope guard(adapter);
    cvc::state::instance(a)(root + ".z").value("silent");
  }
  EXPECT_EQ(adapter.local_mutation_count(), 0u);

  cvc::state::instance(a)(root + ".z").value("loud");
  EXPECT_GE(adapter.local_mutation_count(), 1u);
}

// The suppressed threads are each app's own: a scope on one app's adapter silences that app's
// adapters (all of them), never another app's, whichever app is made first.
TEST(StateSyncAdapterTest, SuppressionIsPerApp) {
  for (int order = 0; order < 2; ++order) {
    cvc::app a, b;
    cvc::app &quiet = order == 0 ? a : b;
    cvc::app &loud = order == 0 ? b : a;
    cvc::state::instance(quiet)("s.v").value("0");
    cvc::state::instance(loud)("s.v").value("0");
    cvc::state_sync_adapter quietAdapter(quiet, "s", "q"), quietOther(quiet, "s", "q2");
    cvc::state_sync_adapter loudAdapter(loud, "s", "l");
    quietAdapter.attach();
    quietOther.attach();
    loudAdapter.attach();
    {
      cvc::state_sync_adapter::suppression_scope guard(quietAdapter);
      cvc::state::instance(quiet)("s.v").value("silent");
      cvc::state::instance(loud)("s.v").value("heard");
    }
    EXPECT_EQ(quietAdapter.local_mutation_count(), 0u);
    EXPECT_EQ(quietOther.local_mutation_count(), 0u) << "the app's other adapter journaled";
    EXPECT_EQ(loudAdapter.local_mutation_count(), 1u) << "another app's scope silenced this app";
  }
}

// A remote apply on one app does not hide a local change to another app made on the same thread
// (here by a slot the apply sets off): that change is the other app's own.
TEST(StateSyncAdapterTest, RemoteApplyOnOneAppDoesNotHideAnothersChange) {
  cvc::app a, b;
  cvc::state::instance(a)("s.v").value("0");
  cvc::state::instance(b)("s.v").value("0");
  cvc::state_sync_adapter adapterA(a, "s", "A"), adapterB(b, "s", "B");
  adapterA.attach();
  adapterB.attach();
  boost::signals2::scoped_connection mirror = cvc::state::instance(b)("s.v").valueChanged.connect(
      [&a, &b]() { cvc::state::instance(a)("s.v").value(cvc::state::instance(b)("s.v").value()); });

  cvc::state_mutation m;
  m.path = "s.v";
  m.op = cvc::state_mutation_op::set_value;
  m.string_value = "from a peer";
  EXPECT_TRUE(adapterB.apply_remote(m));
  EXPECT_EQ(adapterB.local_mutation_count(), 0u) << "the apply echoed";
  EXPECT_EQ(cvc::state::instance(a)("s.v").value(), "from a peer");
  EXPECT_EQ(adapterA.local_mutation_count(), 1u) << "app a's own change was not journaled";
}

TEST(StateSyncAdapterTest, SuppressionAppsOnThreadsAtOnce) {
  constexpr int kApps = 4;
  std::vector<std::uint64_t> counts(kApps, 99);
  std::vector<std::thread> threads;
  for (int i = 0; i < kApps; ++i)
    threads.emplace_back([i, &counts] {
      cvc::app app;
      cvc::state::instance(app)("s.v").value("0");
      cvc::state_sync_adapter adapter(app, "s", "n" + std::to_string(i));
      adapter.attach();
      for (int k = 0; k < 50; ++k) {
        if (k % 2 == 0) {
          cvc::state_sync_adapter::suppression_scope guard(adapter);
          cvc::state::instance(app)("s.v").value(std::to_string(k));
        } else {
          cvc::state::instance(app)("s.v").value(std::to_string(k));
        }
      }
      counts[i] = adapter.local_mutation_count();
    });
  for (std::thread &t : threads)
    t.join();
  for (int i = 0; i < kApps; ++i)
    EXPECT_EQ(counts[i], 25u) << "app " << i;
}

TEST(StateSyncAdapterTest, OnLocalMutationCallbackFires) {
  cvc::app a;
  std::string root = unique_root("cb");
  cvc::state::instance(a)(root + ".q").value("0");

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  std::atomic<int> fired{0};
  std::string last_path;
  adapter.set_on_local_mutation([&](const cvc::state_mutation &m) {
    fired.fetch_add(1);
    last_path = m.path;
  });
  adapter.attach();

  cvc::state::instance(a)(root + ".q").value("99");
  EXPECT_GE(fired.load(), 1);
  EXPECT_EQ(last_path, root + ".q");
}

TEST(StateSyncAdapterTest, OnRemoteAppliedCallbackFires) {
  cvc::app a;
  std::string root = unique_root("rcb");
  cvc::state::instance(a)(root).touch();

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  std::atomic<int> fired{0};
  adapter.set_on_remote_applied([&](const cvc::state_mutation &) { fired.fetch_add(1); });
  adapter.attach();

  cvc::state_mutation m;
  m.path = root + ".w";
  m.op = cvc::state_mutation_op::set_value;
  m.string_value = "ok";
  EXPECT_TRUE(adapter.apply_remote(m));
  EXPECT_EQ(fired.load(), 1);
}

TEST(StateSyncAdapterTest, DetachStopsJournaling) {
  cvc::app a;
  std::string root = unique_root("detach");
  cvc::state::instance(a)(root + ".v").value("0");

  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();
  cvc::state::instance(a)(root + ".v").value("1");
  std::uint64_t before = adapter.local_mutation_count();
  EXPECT_GE(before, 1u);

  adapter.detach();
  EXPECT_FALSE(adapter.is_attached());
  cvc::state::instance(a)(root + ".v").value("2");
  EXPECT_EQ(adapter.local_mutation_count(), before);
}

TEST(StateSyncAdapterStressTest, OptionalHighChurnStress) {
  if (!env_flag("CVC_DISTRIBUTED_STATE_STRESS")) {
    GTEST_SKIP() << "Set CVC_DISTRIBUTED_STATE_STRESS=1 to run adapter "
                    "stress tests";
  }
  cvc::app a;
  std::string root = unique_root("stress");
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  const int kThreads = 4;
  const int kPerThread = 5000;
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t]() {
      for (int i = 0; i < kPerThread; ++i) {
        std::string path = root + ".w" + std::to_string(t) + "." + std::to_string(i % 32);
        cvc::state::instance(a)(path).value(std::to_string(i));
      }
    });
  }
  for (auto &th : threads)
    th.join();

  EXPECT_GT(adapter.local_mutation_count(), 0u);
}

TEST(StateSyncAdapterPerformanceTest, OptionalLocalChangeThroughputSmoke) {
  if (!env_flag("CVC_DISTRIBUTED_STATE_PERF")) {
    GTEST_SKIP() << "Set CVC_DISTRIBUTED_STATE_PERF=1 to run adapter "
                    "performance smoke tests";
  }
  cvc::app a;
  std::string root = unique_root("perf");
  cvc::state_sync_adapter adapter(a, root, "nodeA");
  adapter.attach();

  const int kIters = 20000;
  auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kIters; ++i) {
    cvc::state::instance(a)(root + ".k" + std::to_string(i % 64)).value(std::to_string(i));
  }
  auto elapsed = std::chrono::steady_clock::now() - start;
  double secs = std::chrono::duration_cast<std::chrono::duration<double>>(elapsed).count();
  double rate = kIters / secs;
  std::cerr << "[adapter perf] " << kIters << " local sets in " << secs << "s (" << rate << "/s)\n";
  EXPECT_GE(adapter.local_mutation_count(), static_cast<std::uint64_t>(kIters - 64));
  EXPECT_LT(secs, 10.0);
}
