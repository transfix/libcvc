/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Cross-node lifetime tests for the owning accessors (findDescendantShared / sharedChild / handle)
// and the pin they provide against a concurrent sweepExpired().
//
// The bare accessors operator() / findDescendant hand back a state& / state* whose owner is the
// parent's child map, so a concurrent sweepExpired() (or reset(false)) can free the node under a
// caller that still holds the bare reference — a use-after-free. The owning accessors return the
// map's shared_ptr, which PINS the node: a concurrent sweep can then only unlink it, never free it.
// See docs/roadmap/STATE_LIFETIME_AND_ATOMICITY.md (Phase 1 / Option A).
//
// Run the concurrent case under TSan/ASan for the strongest signal (this repo needs `setarch -R` to
// disable ASLR under TSan — see the TSan gotcha in the memory index).

#include <atomic>
#include <boost/any.hpp>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <boost/signals2/connection.hpp>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/conference/room_aoi.h>
#include <cvc/ariadne/conference/room_avatar.h>
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_net.h>
#include <cvc/ariadne/conference/room_people.h>
#include <cvc/ariadne/conference/room_scene.h>
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/section.h>
#include <cvc/ariadne/stream/stream.h> // PIN-1: a stream's descriptor pins
#include <cvc/ariadne/uri.h>           // PIN-1: a state:// store
#include <cvc/ariadne/uri_state.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_json.h>
#include <cvc/state/state_sync_adapter.h>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using cvc::state;
namespace pt = boost::posix_time;

pt::ptime now_utc() { return pt::microsec_clock::universal_time(); }

} // namespace

// A pin defers destruction: sweepExpired() unlinks the node from the tree synchronously, but the
// node itself is not freed (and `destroyed` does not fire) until the last owning pin drops. This is
// the one observable behavior change of Option A, and it is what keeps a pinned node safe.
TEST(StateLifetime, PinDefersDestruction) {
  cvc::app a;
  auto &root = state::instance(a);
  root("a.gone").value("V");

  std::atomic<int> destroyed{0};
  root("a.gone").destroyed.connect([&]() { destroyed.fetch_add(1); });

  state::state_ptr pin = root.findDescendantShared("a.gone");
  ASSERT_TRUE(static_cast<bool>(pin));

  root("a.gone").expireAt(now_utc() - pt::seconds(1));
  root.sweepExpired();

  EXPECT_EQ(root.findDescendant("a.gone"), nullptr) << "swept node must be unlinked immediately";
  EXPECT_EQ(destroyed.load(), 0) << "a pinned node must not be destroyed while a handle holds it";
  EXPECT_EQ(pin->value(), "V") << "the pinned node's own storage stays readable after its unlink";

  pin.reset();
  EXPECT_EQ(destroyed.load(), 1) << "destruction is deferred to the last owning reference";
}

// The confirmed cross-node hazard (H1): a pinned LEAF stays readable even after its INTERMEDIATE
// ancestor is swept. With a bare state* the value() read below would be a use-after-free.
TEST(StateLifetime, PinnedLeafSurvivesAncestorSweep) {
  cvc::app a;
  auto &root = state::instance(a);
  root("s.item.leaf").value("V");

  state::state_ptr leaf = root.findDescendantShared("s.item.leaf");
  ASSERT_TRUE(static_cast<bool>(leaf));

  // Expire + sweep the INTERMEDIATE ancestor: the whole s.item subtree is unlinked and (for the
  // unpinned parts) freed.
  root("s.item").expireAt(now_utc() - pt::seconds(1));
  root.sweepExpired();
  EXPECT_EQ(root.findDescendant("s.item"), nullptr);
  EXPECT_EQ(root.findDescendant("s.item.leaf"), nullptr);

  // Reading the pinned leaf's OWN storage is safe even though its parent was freed. (We
  // deliberately do NOT call leaf->fullName(): that walks the freed _parent chain — the documented
  // ancestor-walk residual that the state:// resolver now avoids by deriving its canonical path
  // from strings.)
  EXPECT_EQ(leaf->value(), "V");
}

// The WRITE analogue: mutating a node (value()/data()) internally walks its _parent chain
// (fullName() + parent()->childChanged()), so a safe write after an ancestor sweep needs the whole
// ANCESTOR CHAIN pinned — not just the leaf. This is what the state:// store path now does via
// sharedChild(path, &chain); a leaf-only pin would UAF here.
TEST(StateLifetime, PinnedChainMakesWriteSafeAfterAncestorSweep) {
  cvc::app a;
  auto &root = state::instance(a);
  root("s.item.leaf").value("V");

  std::vector<state::state_ptr> chain; // pins root-child .. leaf
  state::state_ptr leaf = root.sharedChild("s.item.leaf", &chain);
  ASSERT_TRUE(static_cast<bool>(leaf));
  ASSERT_FALSE(chain.empty());

  root("s.item").expireAt(now_utc() - pt::seconds(1));
  root.sweepExpired();
  EXPECT_EQ(root.findDescendant("s.item"), nullptr) << "intermediate unlinked";

  // Writing the leaf walks its _parent chain; with the chain pinned every ancestor is still alive,
  // so the write is UAF-free (with only a leaf pin this would be a use-after-free).
  leaf->value("W");
  EXPECT_EQ(leaf->value(), "W");
}

// sharedChild is the create-or-get owning analogue of operator(): same path semantics, but pins.
TEST(StateLifetime, SharedChildCreatesAndPins) {
  cvc::app a;
  auto &root = state::instance(a);

  state::state_ptr n = root.sharedChild("x.y.z");
  ASSERT_TRUE(static_cast<bool>(n));
  n->value("42");
  // Same node as operator() reaches.
  EXPECT_EQ(root("x.y.z").value(), "42");
  EXPECT_EQ(root.sharedChild("x.y.z")->value(), "42");
  // An empty childname returns this node itself (like operator()).
  EXPECT_EQ(root.sharedChild("").get(), &root);
}

// Readers pin+read leaves via the owning accessor (the resolver's shape) while a sweeper churns the
// subtree — expire the intermediate, sweep (freeing the unpinned leaves), recreate. Under the fix,
// findDescendantShared either returns a pinned node (safe to read) or nullptr (already unlinked);
// it never yields a dangling pointer, so there is no crash/UAF. (With bare findDescendant this
// races on a freed node.) NOTE: a plain run only catches a UAF if it happens to corrupt memory
// observably; run under ASan/TSan (this repo needs `setarch -R` for TSan) for a reliable signal.
TEST(StateLifetime, ConcurrentPinnedReadVsSweep) {
  cvc::app a;
  auto &root = state::instance(a);
  constexpr int kLeaves = 16;
  constexpr int kIters = 300;

  const auto seed = [&]() {
    for (int i = 0; i < kLeaves; ++i)
      root("s.item." + std::to_string(i)).value("v" + std::to_string(i));
  };
  seed();

  std::atomic<bool> stop{false};
  std::atomic<long> reads{0};

  auto reader = [&]() {
    while (!stop.load(std::memory_order_relaxed)) {
      for (int i = 0; i < kLeaves; ++i) {
        state::state_ptr p = root.findDescendantShared("s.item." + std::to_string(i));
        if (p) {
          const std::string v = p->value(); // touch pinned storage — must never UAF
          if (!v.empty())
            reads.fetch_add(1, std::memory_order_relaxed);
        }
      }
    }
  };

  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t)
    readers.emplace_back(reader);

  for (int it = 0; it < kIters; ++it) {
    root("s.item").expireAt(now_utc() - pt::seconds(1));
    root.sweepExpired();
    seed();
  }

  stop.store(true, std::memory_order_relaxed);
  for (auto &t : readers)
    t.join();

  EXPECT_GT(reads.load(), 0) << "readers should have observed live values across the churn";
}

// --- removeChild (state-delete's unlink, td 4.8; HZ-5's rows) ---

// One child goes, and nothing else: an expired sibling and an expired node elsewhere stay until a
// sweep, which then finds both.
TEST(StateLifetime, RemoveChildUnlinksOnlyThatChild) {
  cvc::app a;
  auto &root = state::instance(a);
  root("p.a.x").value("A");
  root("p.b").value("B");
  root("p.c").value("C");
  root("q.z").value("Z");
  root("p.b").expireAt(now_utc() - pt::seconds(1));
  root("q.z").expireAt(now_utc() - pt::seconds(1));

  EXPECT_TRUE(root("p").removeChild("a"));
  EXPECT_EQ(root.findDescendant("p.a"), nullptr);
  EXPECT_EQ(root.findDescendant("p.a.x"), nullptr);
  ASSERT_NE(root.findDescendant("p.b"), nullptr) << "an expired sibling is not swept";
  ASSERT_NE(root.findDescendant("q.z"), nullptr) << "an expired node elsewhere is not swept";
  EXPECT_EQ(root.findDescendant("p.c")->value(), "C");
  EXPECT_EQ(root("p").childNames(), (std::vector<std::string>{"b", "c"}));

  EXPECT_FALSE(root("p").removeChild("a")) << "already gone";
  EXPECT_FALSE(root("p").removeChild("missing"));
  EXPECT_FALSE(root("p").removeChild("c.x")) << "a direct child's name, not a path";
  EXPECT_EQ(root.sweepExpired(), 2u);
}

// The child is unlinked at once, but freed only when the last pin on it goes, and a pinned
// descendant outlives it.
TEST(StateLifetime, RemoveChildDefersDestructionWhilePinned) {
  cvc::app a;
  auto &root = state::instance(a);
  root("p.a.x").value("X");
  root("p.a").value("A");

  std::atomic<int> destroyed{0}, kid_destroyed{0};
  root("p.a").destroyed.connect([&]() { destroyed.fetch_add(1); });
  root("p.a.x").destroyed.connect([&]() { kid_destroyed.fetch_add(1); });

  state::state_ptr pin = root.findDescendantShared("p.a");
  state::state_ptr kid = root.findDescendantShared("p.a.x");
  ASSERT_TRUE(static_cast<bool>(pin) && static_cast<bool>(kid));

  ASSERT_TRUE(root("p").removeChild("a"));
  EXPECT_EQ(root.findDescendant("p.a"), nullptr) << "unlinked at once";
  EXPECT_EQ(destroyed.load(), 0) << "not freed while pinned";
  EXPECT_EQ(pin->value(), "A");
  EXPECT_EQ(pin->findDescendant("x"), kid.get()) << "its subtree is intact while it is pinned";

  pin.reset();
  EXPECT_EQ(destroyed.load(), 1) << "freed with its last pin";
  EXPECT_EQ(kid_destroyed.load(), 0) << "a pinned descendant outlives it";
  EXPECT_EQ(kid->value(), "X");
  kid.reset();
  EXPECT_EQ(kid_destroyed.load(), 1);
}

// The parent's childChanged fires once, up the chain as any change does; `expiring` never fires.
// A child that is not there fires nothing.
TEST(StateLifetime, RemoveChildEmitsChildChangedNotExpiring) {
  cvc::app a;
  auto &root = state::instance(a);
  root("p.a.x").value("X");

  std::vector<std::string> at_p, at_root;
  std::atomic<int> expiring{0};
  root("p").childChanged.connect([&](const std::string &path) { at_p.push_back(path); });
  root.childChanged.connect([&](const std::string &path) { at_root.push_back(path); });
  root("p.a").expiring.connect([&]() { expiring.fetch_add(1); });
  root("p.a.x").expiring.connect([&]() { expiring.fetch_add(1); });

  const pt::ptime before = now_utc();
  ASSERT_TRUE(root("p").removeChild("a"));
  EXPECT_EQ(at_p, (std::vector<std::string>{"a"}));
  EXPECT_EQ(at_root, (std::vector<std::string>{"p.a"}));
  EXPECT_EQ(expiring.load(), 0);
  EXPECT_GE(root("p").lastMod(), before) << "a structural change stamps the parent";

  EXPECT_FALSE(root("p").removeChild("a"));
  EXPECT_EQ(at_p.size(), 1u) << "nothing removed, nothing emitted";
}

// --- the pinned walks (findThroughLinksShared / childThroughLinksShared, td 4.8) ---

// The read walk returns the node a read sees, owned, and `pins` gets every hop below the start and
// each link's target chain: everything a write to the result walks.
TEST(StateLifetime, PinnedReadWalkHoldsEveryHopAndLinkChain) {
  cvc::app a;
  auto &root = state::instance(a);
  root("x.s.a.b").value("V");
  root("hole").linkTo("x.s", state::link_mode::transparent);

  std::vector<state::state_ptr> pins;
  state::state_ptr n = root.findThroughLinksShared("hole.a.b", &pins);
  ASSERT_TRUE(static_cast<bool>(n));
  EXPECT_EQ(n.get(), &root("x.s.a.b"));
  std::vector<state *> got;
  for (const state::state_ptr &p : pins)
    got.push_back(p.get());
  EXPECT_EQ(got, (std::vector<state *>{&root("hole"), &root("x"), &root("x.s"), &root("x.s.a"),
                                       &root("x.s.a.b")}));
  EXPECT_EQ(pins.back(), n);

  // The last hop is followed too; a missing segment is null and creates nothing.
  pins.clear();
  EXPECT_EQ(root.findThroughLinksShared("hole", &pins).get(), &root("x.s"));
  EXPECT_EQ(pins.size(), 3u) << "the link node, then its target's chain";
  EXPECT_FALSE(static_cast<bool>(root.findThroughLinksShared("hole.a.missing")));
  EXPECT_EQ(root.findDescendant("x.s.a.missing"), nullptr);

  // The start is the caller's: an empty path returns it and pins nothing.
  pins.clear();
  EXPECT_EQ(root.findThroughLinksShared("", &pins).get(), &root);
  EXPECT_TRUE(pins.empty());
  // The raw walk is the same walk.
  EXPECT_EQ(root.findThroughLinks("hole.a.b"), &root("x.s.a.b"));
}

// The write walk lands where state-set writes: through a writable link on the target's children,
// creating what is missing, with the same pins.
TEST(StateLifetime, PinnedWriteWalkHoldsEveryHopAndLinkChain) {
  cvc::app a;
  auto &root = state::instance(a);
  root("x.s").value("");
  root("hole").linkTo("x.s", state::link_mode::transparent);
  root("hole").setLinkWritable(true);

  std::vector<state::state_ptr> pins;
  state::state_ptr n = root.childThroughLinksShared("hole.n.m", false, &pins);
  ASSERT_TRUE(static_cast<bool>(n));
  EXPECT_EQ(n.get(), root.findDescendant("x.s.n.m")) << "made under the target";
  std::vector<state *> got;
  for (const state::state_ptr &p : pins)
    got.push_back(p.get());
  EXPECT_EQ(got, (std::vector<state *>{&root("hole"), &root("x"), &root("x.s"), &root("x.s.n"),
                                       &root("x.s.n.m")}));
  EXPECT_EQ(&root.childThroughLinks("hole.n.m"), n.get()) << "the raw walk is the same walk";
  EXPECT_EQ(root.childThroughLinksShared("", false, &pins).get(), &root);
}

// The start-pinned lookups take no hold on their start: an empty path returns the caller's own
// hold (here a non-owning alias, whose use count of 0 shows it is that hold and no new reference),
// and `pins` gets the hops below it.
TEST(StateLifetime, StartPinnedWalksReturnTheCallersHold) {
  cvc::app a;
  auto &root = state::instance(a);
  root("p.q").value("Q");
  const state::state_ptr alias(state::state_ptr(), &root);
  ASSERT_EQ(alias.use_count(), 0);

  std::vector<state::state_ptr> pins;
  state::state_ptr q = root.findDescendantShared(alias, "p.q", &pins);
  ASSERT_TRUE(static_cast<bool>(q));
  EXPECT_EQ(q->value(), "Q");
  ASSERT_EQ(pins.size(), 2u);
  EXPECT_EQ(pins[0].get(), &root("p"));
  EXPECT_EQ(pins[1], q);
  EXPECT_FALSE(static_cast<bool>(root.findDescendantShared(alias, "p.missing")));

  state::state_ptr self = root.findDescendantShared(alias, " . ");
  EXPECT_EQ(self.get(), &root);
  EXPECT_EQ(self.use_count(), 0) << "the caller's alias, not a new reference";

  pins.clear();
  state::state_ptr made = root.sharedChild(alias, "p.r.s", &pins);
  EXPECT_EQ(made.get(), root.findDescendant("p.r.s"));
  EXPECT_EQ(pins.size(), 3u);
  EXPECT_EQ(root.sharedChild(alias, "").use_count(), 0);
}

// A link resolution holds its target and the target's chain (target_owned, target_pins). When it is
// the last owner of an unlinked chain it releases the target first, so each node dies with its
// parent alive, as ~state promises (a destroyed() slot may walk _parent). Here an update through a
// writable link fires a slot that removes the target's parent; the update's resolution is then the
// last owner of both.
TEST(StateLifetime, LinkResolutionReleasesTheTargetFirst) {
  cvc::app a;
  auto &root = state::instance(a);
  root("x.s").value("0");
  root("hole").linkTo("x.s", state::link_mode::transparent);
  root("hole").setLinkWritable(true);

  // Set once x's members are destroyed: its ~state() is done.
  struct gone_flag {
    std::shared_ptr<std::atomic<bool>> gone;
    ~gone_flag() {
      if (gone)
        gone->store(true);
    }
  };
  const auto x_freed = std::make_shared<std::atomic<bool>>(false);
  auto flag = std::make_shared<gone_flag>();
  flag->gone = x_freed;
  root("x").data(boost::any(std::move(flag)));
  bool s_died = false, x_freed_when_s_died = false;
  boost::signals2::scoped_connection died = root("x.s").destroyed.connect([&] {
    s_died = true;
    x_freed_when_s_died = x_freed->load();
  });
  bool removed = false;
  boost::signals2::scoped_connection remover =
      root.childChanged.connect([&](const std::string &path) {
        if (path == "x.s" && !removed) {
          removed = true;
          root.removeChild("x");
        }
      });

  EXPECT_TRUE(root("hole").compareAndSetValue("0", "1"));
  EXPECT_TRUE(removed);
  EXPECT_TRUE(s_died) << "the resolution was the last owner of x.s";
  EXPECT_FALSE(x_freed_when_s_died) << "x.s died after its parent x was freed";
  EXPECT_TRUE(x_freed->load());
}

// The same when a resolution is assigned over (R0a-mem-4): the old target goes first, then its
// chain from the bottom up, and the struct stays an aggregate (R0b-compat-9).
TEST(StateLifetime, LinkResolutionAssignmentReleasesTheTargetFirst) {
  static_assert(std::is_aggregate_v<state::link_resolution>);
  cvc::app a;
  auto &root = state::instance(a);
  root("t.u.v").value("target");
  root("lnk").linkTo("t.u.v");
  state::link_resolution lr = root("lnk").resolveLink();
  ASSERT_EQ(lr.kind, state::link_resolution_kind::resolved);
  ASSERT_EQ(lr.target_pins.size(), 3u);

  struct gone_flag {
    std::shared_ptr<std::atomic<bool>> gone;
    ~gone_flag() {
      if (gone)
        gone->store(true);
    }
  };
  const auto u_freed = std::make_shared<std::atomic<bool>>(false);
  auto flag = std::make_shared<gone_flag>();
  flag->gone = u_freed;
  root("t.u").data(boost::any(std::move(flag)));
  bool v_died = false, u_freed_when_v_died = false;
  boost::signals2::scoped_connection died = root("t.u.v").destroyed.connect([&] {
    v_died = true;
    u_freed_when_v_died = u_freed->load();
  });

  ASSERT_TRUE(root.removeChild("t")); // the resolution is now the last owner of t, t.u and t.u.v
  lr = state::link_resolution{};
  EXPECT_TRUE(v_died);
  EXPECT_FALSE(u_freed_when_v_died) << "t.u.v died after its parent t.u was freed";
  EXPECT_TRUE(u_freed->load());
}

// A subtree cursor assigned over, the last owner of a removed subtree, releases its deepest level
// first and its start last, so each node dies with its parent alive (state_json.h).
TEST(StateLifetime, CursorAssignmentReleasesTheDeepestLevelFirst) {
  cvc::app a;
  auto &root = state::instance(a);
  root("a.b.c.d").value("leaf");
  root("x").value("other");
  cvc::state_subtree_cursor cursor(root("a"));
  std::string path, value;
  for (int i = 0; i < 3; ++i)
    ASSERT_NE(cursor.next(path, value), cvc::state_subtree_cursor::visit::done);

  struct gone_flag {
    std::shared_ptr<std::atomic<bool>> gone;
    ~gone_flag() {
      if (gone)
        gone->store(true);
    }
  };
  const auto freed_flag = [](state &node) {
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto flag = std::make_shared<gone_flag>();
    flag->gone = freed;
    node.data(boost::any(std::move(flag)));
    return freed;
  };
  const auto a_freed = freed_flag(root("a"));
  const auto c_freed = freed_flag(root("a.b.c"));
  bool d_died = false, c_freed_when_d_died = false;
  boost::signals2::scoped_connection died = root("a.b.c.d").destroyed.connect([&] {
    d_died = true;
    c_freed_when_d_died = c_freed->load();
  });

  ASSERT_TRUE(root.removeChild("a")); // the cursor is now the last owner of a's subtree
  EXPECT_FALSE(a_freed->load());
  cursor = cvc::state_subtree_cursor(root("x"));
  EXPECT_TRUE(d_died);
  EXPECT_FALSE(c_freed_when_d_died) << "a.b.c.d died after its parent a.b.c was freed";
  EXPECT_TRUE(a_freed->load());
}

// A node reached by a pinned walk stays readable, and writable, after an ancestor is removed: its
// pins hold the whole chain a write emits through.
TEST(StateLifetime, PinnedWalkResultSurvivesRemoveChild) {
  cvc::app a;
  auto &root = state::instance(a);
  root("x.s.a").value("V");
  root("hole").linkTo("x.s", state::link_mode::transparent);
  root("hole").setLinkWritable(true);

  std::vector<state::state_ptr> pins;
  state::state_ptr n = root.childThroughLinksShared("hole.a", false, &pins);
  ASSERT_TRUE(static_cast<bool>(n));
  ASSERT_TRUE(root.removeChild("x")) << "the target's ancestor";
  EXPECT_EQ(root.findDescendant("x"), nullptr);
  EXPECT_EQ(n->value(), "V");
  n->value("W"); // emits through x.s and x, held by the pins
  EXPECT_EQ(n->value(), "W");
  EXPECT_EQ(n->fullName(), "x.s.a");
}

// Readers walk through a link and write what they reach while another thread removes and re-makes
// the target: a walk gives a held node or null, never a freed one. Run under ASan or TSan for the
// strongest signal; here the proof is that the readers reached nodes and nothing crashed.
TEST(StateLifetime, PinnedWalksAgainstConcurrentRemoveChild) {
  cvc::app a;
  auto &root = state::instance(a);
  constexpr int kIters = 300;
  const auto make = [&]() {
    root("x.s.a.b").value("v");
    root("x.s.c").value("c");
  };
  make();
  root("hole").linkTo("x.s", state::link_mode::transparent);

  std::atomic<bool> stop{false};
  std::atomic<long> reached{0};
  const auto reader = [&]() {
    std::vector<state::state_ptr> pins;
    while (!stop.load(std::memory_order_relaxed)) {
      pins.clear();
      if (state::state_ptr n = root.findThroughLinksShared("hole.a.b", &pins)) {
        if (!n->value().empty())
          reached.fetch_add(1, std::memory_order_relaxed);
        n->value("r"); // emits up the held chain
      }
      if (state::state_ptr c = root.findThroughLinksShared("hole.c"))
        (void)c->value();
    }
  };
  std::vector<std::thread> readers;
  for (int t = 0; t < 3; ++t)
    readers.emplace_back(reader);
  // Churn once a reader is in (a busy box may start them late), with a generous ceiling.
  const auto t0 = std::chrono::steady_clock::now();
  while (reached.load() == 0 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30))
    std::this_thread::yield();
  for (int it = 0; it < kIters; ++it) {
    root("x").removeChild("s");
    make();
  }
  stop.store(true, std::memory_order_relaxed);
  for (std::thread &t : readers)
    t.join();
  std::printf("reached %ld nodes over %d removals\n", reached.load(), kIters);
  EXPECT_GT(reached.load(), 0);
  EXPECT_NE(root.findDescendant("x.s.a.b"), nullptr);
}

// --- Stage 1b Ariadne (td 8.2) ---
//
// PIN-1 (S1.9, S1.11; td 4.8): the held chains of uri_state and of a stream's descriptor release
// their leaf first, so each node dies with its parent alive (~state promises a dying node its
// ancestors: a destroyed() slot may walk _parent). Modelled on ContextRootPinsReleaseTheChrootFirst
// (state_exec_hazards_test.cpp): once the subtree is unlinked, the held chain is its last owner.

namespace {

// Set when the node holding it as data has had its members destroyed: its ~state() is done.
struct pin1_gone_flag {
  std::shared_ptr<std::atomic<bool>> gone;
  ~pin1_gone_flag() {
    if (gone)
      gone->store(true);
  }
};

std::shared_ptr<std::atomic<bool>> pin1_flag_when_freed(state &node) {
  auto freed = std::make_shared<std::atomic<bool>>(false);
  auto flag = std::make_shared<pin1_gone_flag>();
  flag->gone = freed;
  node.data(boost::any(std::move(flag)));
  return freed;
}

// Whether `node` died, and whether its parent was already freed then.
struct pin1_death_watch {
  bool died = false, parent_gone = false;
  boost::signals2::scoped_connection conn;
  pin1_death_watch(state &node, std::shared_ptr<std::atomic<bool>> parent_freed) {
    conn = node.destroyed.connect([this, parent_freed] {
      died = true;
      parent_gone = parent_freed->load();
    });
  }
};

// The state:// handler, registered on one app (its tree) for a scope.
struct pin1_state_uris {
  explicit pin1_state_uris(cvc::app &app) : app_(app) {
    cvc::ariadne::register_state_uri_handler(app);
  }
  ~pin1_state_uris() { cvc::ariadne::unregister_state_uri_handler(app_); }
  cvc::app &app_;
};

} // namespace

// A state:// store (uri_state.cpp) holds the node it writes and its chain while it writes. A slot
// on the write removes the node's parent, so the store is the last owner of both when it returns:
// the node must die first. The same through a transparent link, whose target's chain the store
// holds instead.
TEST(StateLifetime, UriStateChainsReleaseTheLeafFirst) {
  for (const bool through_link : {false, true}) {
    SCOPED_TRACE(through_link ? "through a transparent link" : "the node itself");
    cvc::app a;
    auto &root = state::instance(a);
    root("x.s").value("0");
    if (through_link)
      root("hole").linkTo("x.s", state::link_mode::transparent);
    const pin1_state_uris uris(a);
    const auto x_freed = pin1_flag_when_freed(root("x"));
    pin1_death_watch s(root("x.s"), x_freed);
    bool removed = false;
    boost::signals2::scoped_connection remover =
        root.childChanged.connect([&](const std::string &path) {
          if (path == "x.s" && !removed) {
            removed = true;
            root.removeChild("x");
          }
        });
    const cvc::ariadne::StoreResult r =
        cvc::ariadne::store(a, through_link ? "state://hole?value" : "state://x.s?value", "1");
    EXPECT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(removed);
    EXPECT_TRUE(s.died) << "the store was the last owner of x.s";
    EXPECT_FALSE(s.parent_gone) << "x.s died after its parent x was freed";
    EXPECT_TRUE(x_freed->load());
  }
}

// A stream (stream/stream.cpp) holds its descriptor node and the chain to it, down to the stats
// node below it. The document's subtree is removed while the stream is open, so the stream is the
// last owner of the chain when it closes: each node must die before its parent. (cam0's data is
// its format, which the flag replaces; nothing reads it here.)
TEST(StateLifetime, StreamDescriptorPinsReleaseTheLeafFirst) {
  namespace st = cvc::ariadne::stream;
  cvc::app a;
  auto &root = state::instance(a);
  st::stream_params p;
  p.id = "cam0";
  p.root_path = "doc";
  p.format.kind = st::frame_kind::video_raw;
  p.format.codec = "rgba8";
  p.format.w = 4;
  p.format.h = 2;
  p.format.stride = 16;
  std::unique_ptr<st::stream> s = st::stream::open(a, p);
  ASSERT_TRUE(s);
  ASSERT_NE(root.findDescendant("doc.streams.cam0.stats"), nullptr);
  const auto doc_freed = pin1_flag_when_freed(root("doc"));
  const auto streams_freed = pin1_flag_when_freed(root("doc.streams"));
  const auto cam0_freed = pin1_flag_when_freed(root("doc.streams.cam0"));
  pin1_death_watch streams(root("doc.streams"), doc_freed);
  pin1_death_watch cam0(root("doc.streams.cam0"), streams_freed);
  pin1_death_watch stats(root("doc.streams.cam0.stats"), cam0_freed);
  ASSERT_TRUE(root.removeChild("doc")); // the document goes; the open stream still holds it
  EXPECT_FALSE(doc_freed->load());
  s.reset(); // closes the stream; its descriptor's pins go
  EXPECT_TRUE(stats.died) << "the stream was the last owner of its stats node";
  EXPECT_FALSE(stats.parent_gone) << "stats died after its parent cam0 was freed";
  EXPECT_TRUE(cam0.died);
  EXPECT_FALSE(cam0.parent_gone) << "cam0 died after its parent streams was freed";
  EXPECT_TRUE(streams.died);
  EXPECT_FALSE(streams.parent_gone) << "streams died after its parent doc was freed";
  EXPECT_TRUE(doc_freed->load());
}

// --- a room's readers against a delete the transport applies ---

namespace {

namespace ar = cvc::ariadne;
namespace conf = cvc::ariadne::conference;

constexpr const char *kRoom = "r";
constexpr const char *kPids[] = {"ann", "bob"};

std::string dotted(const std::string &a, const std::string &b) { return a + state::SEPARATOR + b; }

// A participant's subtree: the leaves a client and the relay write there.
struct room_leaf {
  const char *path, *value;
};
constexpr room_leaf kLeaves[] = {
    {"presence.joined", "1"},
    {"profile.name", "a name longer than a short string"},
    {"watch.entities", "0"},
    {"pose.pos.x", "1.5"},
    {"pose.pos.y", "2.5"},
    {"pose.pos.z", "3.5"},
    {"pose.orient.w", "1"},
    {"pose.orient.x", "0"},
    {"pose.orient.y", "0"},
    {"pose.orient.z", "0"},
    {"pose.vel.lin.x", "0.25"},
    {"pose.vel.ang.z", "0.5"},
    {"pose.server_tick", "42"},
    {"intent.move.x", "1"},
    {"intent.move.y", "0"},
    {"intent.move.z", "0"},
    {"intent.yaw", "0.5"},
    {"intent.steer", "nan"},
    {"intent.jump", "1"},
    {"intent.tick", "41"},
    {"drive", "1:7"},
    {"drive_status", "1 ok"},
    {"driving", "7"},
    {"avatar.archetype", "walker"},
    {"avatar.color", "gold"},
    {"avatar.accessory", "hat"},
    {"archetype_status", "a:ok"},
    {"spawn_near.x", "1"},
    {"spawn_near.y", "2"},
    {"spawn_near.heading", "90"},
    {"spawn_near.sha256", "ab"},
    {"net.rtt_ms", "12"},
    {"net.in_kbps", "100"},
    {"net.out_kbps", "50"},
    {"net.relay.rtt_ms", "13"},
    {"net.relay.video", "half"},
    {"voice.talking", "1"},
    {"video.off", "1"},
    {"device", "0123456789abcdef"},
    {"motion", "walking"},
};

void seed_participant(state &root, const std::string &pid) {
  const std::string base = conf::room_participant_path(kRoom, pid);
  for (const auto &l : kLeaves)
    root(dotted(base, l.path)).value(std::string(l.value));
}

// The sections the relay writes beside the participants.
void seed_sections(cvc::app &a) {
  conf::room_scene_env env;
  env.lights.emplace_back();
  env.lights.back().id = "key";
  conf::write_scene_env(a, kRoom, env);
  conf::write_avatar_catalog(a, kRoom, conf::default_avatar_catalog());
  conf::write_aoi_params(a, kRoom, conf::hall_aoi_params());
  conf::room_entity car;
  car.id = 7;
  conf::write_room_entities(a, kRoom, {car});
  conf::room_person walker;
  walker.id = 3;
  conf::write_room_people(a, kRoom, {walker});
  conf::write_server_net(a, kRoom, {10.0, 20.0, 2});
}

// Every read a client's frame or a relay's loop makes of a participant and of the room. How many
// of them found what they read.
constexpr int kReadsOfWholeRoom = 2 * 13 + 11;
int read_room(cvc::app &a, conf::room_departures &departures) {
  int found = 0;
  const auto saw = [&](bool b) { found += b ? 1 : 0; };
  for (const std::string pid : kPids) {
    cvc::physics::body_state pose;
    std::uint64_t tick = 0;
    saw(ar::read_pose(a, kRoom, pid, pose, tick));
    ar::avatar_intent intent;
    saw(ar::read_intent(a, kRoom, pid, intent, &tick));
    saw(ar::read_driving(a, kRoom, pid) == 7);
    saw(ar::read_drive_status(a, kRoom, pid).ok);
    saw(!ar::read_requested_archetype(a, kRoom, pid).empty());
    saw(ar::read_archetype_status(a, kRoom, pid).answered);
    ar::spawn_hint hint;
    saw(ar::read_spawn_near(a, kRoom, pid, hint));
    conf::net_sample net;
    saw(conf::read_participant_net(a, kRoom, pid, net));
    saw(!conf::read_relay_video_rung(a, kRoom, pid).empty());
    bool on = false;
    saw(conf::read_participant_voice(a, kRoom, pid, on));
    saw(conf::read_participant_video_off(a, kRoom, pid, on));
    saw(!conf::read_participant_device(a, kRoom, pid).empty());
    saw(!conf::read_avatar_choice(a, kRoom, pid).color.empty() &&
        !conf::room_own_state(a, kRoom, pid).empty());
  }
  saw(conf::room_roster(a, kRoom).size() == std::size(kPids));
  saw(conf::room_watchers(a, kRoom).empty());
  saw(departures.reap(a, kRoom, {}, std::chrono::steady_clock::now()).empty());
  conf::room_scene_env env;
  saw(conf::read_scene_env(a, kRoom, env) && env.lights.size() == 1);
  saw(!conf::read_avatar_catalog(a, kRoom).colors.empty());
  conf::aoi_params aoi;
  saw(conf::read_aoi_params(a, kRoom, aoi));
  saw(conf::read_room_entities(a, kRoom).size() == 1);
  saw(conf::read_room_people(a, kRoom).size() == 1);
  saw(ar::read_section_stamp(a, conf::room_entities_path(kRoom)).rev != 0);
  saw(ar::read_section_stamp(a, conf::room_scene_path(kRoom)).rev != 0);
  conf::server_net totals;
  saw(conf::read_server_net(a, kRoom, totals) && totals.links == 2);
  return found;
}

} // namespace

// A connection's reader thread applies a peer's delete to the tree itself, while the frame (a
// client) or the main loop (a relay) reads the room: here a participant's leaves go and come back
// one by one, and now and then the whole participant or a section of the room. A read that held a
// bare state* used a node another thread had just freed. This thread is the only one that deletes,
// so its own writes need no pin; the readers only read. Several of them, so that they wait on each
// other inside a read, which is where a node was freed under one. Run it under ASan or TSan: a
// plain run seldom faults.
TEST(StateLifetime, ConcurrentRoomReadsVsRemoval) {
  using clock = std::chrono::steady_clock;
  cvc::app a;
  auto &root = state::instance(a);
  const std::string room = dotted("conf.rooms", kRoom);
  for (const std::string pid : kPids)
    seed_participant(root, pid);
  seed_sections(a);
  {
    conf::room_departures departures(std::chrono::hours(1));
    ASSERT_EQ(read_room(a, departures), kReadsOfWholeRoom) << "each read finds what was seeded";
  }

  std::atomic<bool> stop{false};
  std::atomic<long> found{0}, passes{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t)
    readers.emplace_back([&] {
      conf::room_departures departures(std::chrono::hours(1)); // nobody's wait is over
      while (!stop.load(std::memory_order_relaxed)) {
        found.fetch_add(read_room(a, departures), std::memory_order_relaxed);
        passes.fetch_add(1, std::memory_order_relaxed);
      }
    });

  const clock::time_point start = clock::now();
  const auto running = [&] {
    const auto d = clock::now() - start;
    return d < std::chrono::seconds(4) || (passes.load() < 8 && d < std::chrono::seconds(60));
  };
  for (int round = 0; running(); ++round) {
    for (const std::string pid : kPids) {
      const std::string base = conf::room_participant_path(kRoom, pid);
      for (const room_leaf &l : kLeaves) {
        const std::string path = dotted(base, l.path);
        const std::size_t dot = path.rfind(state::SEPARATOR);
        root(path.substr(0, dot)).removeChild(path.substr(dot + 1));
        root(path).value(std::string(l.value));
      }
    }
    if (round % 16 == 0) {
      for (const std::string pid : kPids) {
        root(dotted(room, "participants")).removeChild(pid);
        seed_participant(root, pid);
      }
      for (const std::string &section : root(room).childNames())
        if (section != "participants")
          root(room).removeChild(section);
      seed_sections(a);
    }
  }
  stop.store(true, std::memory_order_relaxed);
  for (std::thread &t : readers)
    t.join();

  EXPECT_GE(passes.load(), 8);
  EXPECT_GT(found.load(), 0) << "the readers saw the room between its removals";
  conf::room_departures departures(std::chrono::hours(1));
  EXPECT_EQ(read_room(a, departures), kReadsOfWholeRoom) << "and it reads whole again at the end";
}

// A client writes its own subtree through the node it found (or made) there, and the relay may
// remove that participant meanwhile; the relay writes a `motion` that its client may delete. The
// write holds the node and every ancestor it signals: here the removal lands inside the write, from
// a slot of the leaf's own change.
TEST(StateLifetime, RoomWritesHoldTheChainTheySignal) {
  cvc::app a;
  auto &root = state::instance(a);
  seed_participant(root, "ann");
  const std::string ann = conf::room_participant_path(kRoom, "ann");
  const auto expect_held = [&](const char *leaf, const auto &write) {
    seed_participant(root, "ann");
    bool freed = false, removed = false, freed_in_write = false;
    boost::signals2::scoped_connection died =
        root(ann).destroyed.connect([&freed] { freed = true; });
    boost::signals2::scoped_connection remover = root(dotted(ann, leaf)).valueChanged.connect([&] {
      if (removed)
        return;
      removed = root(dotted(dotted("conf.rooms", kRoom), "participants")).removeChild("ann");
      freed_in_write = freed;
    });
    write();
    EXPECT_TRUE(removed) << leaf;
    EXPECT_FALSE(freed_in_write) << leaf << ": its participant was freed under the write";
    EXPECT_TRUE(freed) << leaf << ": and is freed once the write is done";
  };
  expect_held("voice.talking", [&] { conf::write_participant_voice(a, kRoom, "ann", false); });
  expect_held("voice.talking", [&] { conf::write_participant_voice(a, kRoom, "ann", true, true); });
  expect_held("net.rtt_ms",
              [&] { conf::write_participant_net(a, kRoom, "ann", {400.0, 1.0, 1.0}); });
  expect_held("device", [&] { conf::write_participant_device(a, kRoom, "ann", ""); });
  // The leaves written with a touch first: the removal lands inside the touch.
  expect_held("intent.move.x", [&] { ar::write_intent(a, kRoom, "ann", {}, 1); });
  expect_held("drive", [&] { ar::request_drive(a, kRoom, "ann", 7); });
  expect_held("avatar.archetype", [&] { ar::request_archetype(a, kRoom, "ann", "car"); });
  expect_held("spawn_near.x", [&] { ar::write_spawn_near(a, kRoom, "ann", {}); });
  expect_held("presence.joined", [&] { conf::room_leave(a, kRoom, "ann"); });
  expect_held("watch.entities", [&] { conf::room_watch(a, kRoom, "ann", true); });
  expect_held("avatar.color", [&] { conf::write_avatar_choice(a, kRoom, "ann", {}); });
  expect_held("motion",
              [&] { conf::write_avatar_motion(a, kRoom, "ann", ar::avatar_motion::swimming); });
}

// --- a client's writes, through a sync adapter, against a delete the transport applies ---

namespace {

cvc::state_mutation remote_op(cvc::state_mutation_op op, const std::string &path) {
  cvc::state_mutation m;
  m.origin_node_id = "relay";
  m.op = op;
  m.path = path;
  return m;
}

// What a client's frame writes of its own participant: each a leaf it makes when it is missing.
void write_own(cvc::app &a, const std::string &pid, int n) {
  ar::avatar_intent intent;
  intent.move.x = n % 7;
  intent.yaw = n % 5;
  intent.jump = n % 2 != 0;
  ar::write_intent(a, kRoom, pid, intent, static_cast<std::uint64_t>(n));
  conf::room_join(a, kRoom, pid, "a name longer than a short string");
  conf::room_watch(a, kRoom, pid, n % 2 != 0);
  ar::request_drive(a, kRoom, pid, 7);
  ar::request_archetype(a, kRoom, pid, n % 2 ? "walker" : "a rather longer archetype name");
  ar::spawn_hint hint;
  hint.x = n;
  ar::write_spawn_near(a, kRoom, pid, hint);
  conf::avatar_choice choice;
  choice.color = n % 2 ? "gold" : "teal";
  conf::write_avatar_choice(a, kRoom, pid, choice);
  conf::write_participant_voice(a, kRoom, pid, n % 2 != 0);
  conf::write_participant_net(a, kRoom, pid, {double(n % 90), double(n % 50), double(n % 30)});
}

} // namespace

// A native client: its connection's reader thread applies the relay's deletes to the tree
// (state_sync_adapter::apply_remote) while its frame writes its own participant, whose changes the
// adapter journals from the writes' signals. A write that held a bare state& used a node the delete
// had freed, and so did the adapter, which finds each changed node again by its path. A leaf goes
// and comes back at a time, and now and then the whole participant. Several writers, so that they
// wait on each other inside a write. Run it under ASan or TSan for the first; what the tree and the
// journal hold afterwards is checked in any build.
TEST(StateLifetime, ConcurrentAdapterWritesVsRemoteRemoval) {
  using clock = std::chrono::steady_clock;
  cvc::app a;
  auto &root = state::instance(a);
  for (const std::string pid : kPids)
    seed_participant(root, pid);
  cvc::state_sync_adapter adapter(a, "conf", "client");
  adapter.attach();

  std::atomic<bool> stop{false};
  std::atomic<long> passes{0};
  std::vector<std::thread> writers;
  for (int t = 0; t < 4; ++t)
    writers.emplace_back([&, t] {
      for (int n = t; !stop.load(std::memory_order_relaxed); ++n) {
        write_own(a, kPids[n % 2], n);
        passes.fetch_add(1, std::memory_order_relaxed);
      }
    });

  const clock::time_point start = clock::now();
  const auto running = [&] {
    const auto d = clock::now() - start;
    return d < std::chrono::seconds(4) || (passes.load() < 8 && d < std::chrono::seconds(60));
  };
  for (int round = 0; running(); ++round) {
    for (const std::string pid : kPids) {
      const std::string base = conf::room_participant_path(kRoom, pid);
      for (const room_leaf &l : kLeaves)
        adapter.apply_remote(
            remote_op(cvc::state_mutation_op::delete_subtree, dotted(base, l.path)));
      cvc::state_mutation pose =
          remote_op(cvc::state_mutation_op::set_value, dotted(base, "pose.pos.x"));
      pose.string_value = std::to_string(round);
      adapter.apply_remote(pose);
      if (round % 16 == 0)
        adapter.apply_remote(remote_op(cvc::state_mutation_op::delete_subtree, base));
    }
    adapter.journal().clear();
  }
  stop.store(true, std::memory_order_relaxed);
  for (std::thread &t : writers)
    t.join();
  EXPECT_GE(passes.load(), 8);

  // The adapter still observes what is there: each leaf's change is journaled, and once.
  for (const std::string pid : kPids)
    seed_participant(root, pid);
  for (const std::string pid : kPids)
    for (const room_leaf &l : kLeaves) {
      const std::string path = dotted(conf::room_participant_path(kRoom, pid), l.path);
      const std::uint64_t before = adapter.local_mutation_count();
      root(path).value(std::string("changed"));
      EXPECT_EQ(adapter.local_mutation_count(), before + 1) << path;
    }
  // And makes nothing itself: a participant removed now is gone, with its observers.
  for (const std::string pid : kPids)
    adapter.apply_remote(
        remote_op(cvc::state_mutation_op::delete_subtree, conf::room_participant_path(kRoom, pid)));
  EXPECT_TRUE(root(dotted("conf.rooms", kRoom))("participants").childNames().empty());
}
