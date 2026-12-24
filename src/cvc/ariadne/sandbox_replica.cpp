/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A sandboxed application's state across its pipe (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5, SH17b):
// see sandbox_replica.h. Everything that touches the pipe needs it built (CVC_SANDBOX_PROCESSES);
// without it open() fails and the rest does nothing.

#include <algorithm>
#include <cvc/ariadne/sandbox.h> // sandbox_state_bytes
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/state/state_sync_adapter.h>
#include <deque>
#include <mutex>
#include <utility>

#if defined(CVC_SANDBOX_PROCESSES) && !defined(__EMSCRIPTEN__)
#define CVC_SANDBOX_SPAWNS 1
#include <cvc/state/state_peer_registry.h>
#include <cvc/state/state_transport_pipe.h>
#endif

namespace cvc::ariadne {

namespace {

bool at_or_below(const std::string &path, const std::string &prefix) {
  return path == prefix ||
         (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
          path[prefix.size()] == cvc::state::SEPARATOR[0]);
}

// A refusal's path in words: at most 120 bytes of it (the child chooses it).
std::string shown(const std::string &path) {
  return path.size() <= 120 ? path : path.substr(0, 117) + "...";
}

// The origin of what the shell sends that is not its journal's: the holes' values and its answers.
// Never a node id that writes anything else, so the child's seen-set keeps them apart.
constexpr const char kHoleOrigin[] = "shell#hole";
constexpr const char kAnswerOrigin[] = "shell#gate";
constexpr const char kLinkOrigin[] = "shell#link";

// A link that a write goes through: the child's copy of its node's own value would land on its
// target.
bool writes_through(const SandboxLink &l) { return l.writable && l.transparent; }

std::string text_at(const cvc::state_exec::value_t &list, std::size_t i) {
  if (const auto *l = std::get_if<cvc::state_exec::list_ptr>(&list.v); l && *l && i < (*l)->size())
    if (const auto *s = std::get_if<std::string>(&(**l)[i].v))
      return *s;
  return std::string();
}

} // namespace

cvc::state_exec::value_t encode_sandbox_links(const std::vector<SandboxLink> &set,
                                              const std::vector<std::string> &clear) {
  namespace se = cvc::state_exec;
  std::vector<se::value_t> made, cleared;
  for (const SandboxLink &l : set)
    made.push_back(se::make_list({se::value_t(l.path), se::value_t(l.target),
                                  se::value_t(l.writable), se::value_t(l.transparent)}));
  for (const std::string &p : clear)
    cleared.push_back(se::value_t(p));
  return se::make_dict({{"k", se::value_t("links")},
                        {"set", se::make_list(std::move(made))},
                        {"clear", se::make_list(std::move(cleared))}});
}

bool apply_sandbox_links(cvc::app &app, cvc::state_cluster_shard &shard, const std::string &root,
                         const cvc::state_exec::value_t &msg, std::string &why) {
  namespace se = cvc::state_exec;
  const MountWriteGate inside(root); // its root and canonical paths below it, as the gate's
  const auto list_of = [&](const char *key) -> const std::vector<se::value_t> * {
    const se::value_t v = sandbox_field(msg, key);
    if (const auto *l = std::get_if<se::list_ptr>(&v.v); l && *l)
      return l->get();
    return nullptr;
  };
  // The whole message is read and checked before anything is changed.
  std::vector<SandboxLink> set;
  std::vector<std::string> clear;
  const std::vector<se::value_t> *made = list_of("set"), *cleared = list_of("clear");
  if (!made || !cleared) {
    why = "a links message with no set or clear list";
    return false;
  }
  for (const se::value_t &e : *made) {
    const auto *row = std::get_if<se::list_ptr>(&e.v);
    const bool *w = row && *row && (*row)->size() == 4 ? std::get_if<bool>(&(**row)[2].v) : nullptr;
    const bool *t = w ? std::get_if<bool>(&(**row)[3].v) : nullptr;
    SandboxLink l{text_at(e, 0), text_at(e, 1), w && *w, !t || *t};
    if (!w || !t || !inside.inside(l.path) || !inside.inside(l.target) || l.path == root) {
      why = "a link that is not one inside its mount";
      return false;
    }
    set.push_back(std::move(l));
  }
  for (const se::value_t &e : *cleared) {
    const auto *s = std::get_if<std::string>(&e.v);
    if (!s || !inside.inside(*s)) {
      why = "a link to clear that is not inside its mount";
      return false;
    }
    clear.push_back(*s);
  }
  // Outside its journal: neither a link nor the node made for one is a write of this process's.
  cvc::state_sync_adapter::suppression_scope quiet(shard.adapter());
  cvc::state &tree = cvc::state::instance(app);
  for (const std::string &p : clear)
    if (cvc::state *n = tree.findDescendant(p))
      n->clearLink();
  for (const SandboxLink &l : set) {
    cvc::state &n = tree(l.path);
    n.linkTo(l.target,
             l.transparent ? cvc::state::link_mode::transparent : cvc::state::link_mode::opaque);
    n.setLinkWritable(l.writable);
  }
  return true;
}

struct SandboxReplica::Impl {
  cvc::app &app;
  std::shared_ptr<SandboxProcess> process;
  std::string root;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::shared_ptr<MountWriteGate> gate;
  bool opened = false;
  std::uint64_t cap = 0;
  // The holes and the revision of each one's target last sent (0: send it).
  std::vector<MountWriteGate::Hole> holes;
  std::map<std::string, std::uint64_t> hole_sent;
  std::uint64_t restamp = 0; // the child's writes, as the shell sequences them
  std::uint64_t own = 0;     // what the shell sends that is not its journal's
  // 5.4 the link nodes the Runtime planted under the mount, and the links the child holds (by
  // node), as they were last sent.
  std::vector<std::string> link_nodes;
  std::map<std::string, SandboxLink> sent_links;

  struct Refused {
    std::string path, why;
    bool subtree = false;
  };
  // The refusals and the counts, apart from the rest: the pipe's reader (set_on_refused) holds
  // this, never the replica, so it may outlive it.
  struct Book {
    std::mutex mu;
    std::deque<Refused> refusals; // the reader's, for the shell's thread to answer
    SandboxReplicaStats stats;
    std::string notice;
    bool noticed = false;
    // Counts a refusal (and keeps the first one's words); `queue`: for the shell's thread to
    // answer.
    void note(const std::string &path, const std::string &why, bool subtree, bool queue);
  };
  std::shared_ptr<Book> book = std::make_shared<Book>();

  Impl(cvc::app &a, std::shared_ptr<SandboxProcess> p, std::string r)
      : app(a), process(std::move(p)), root(std::move(r)) {}

  void answer(const Refused &r);
  // The subtree at `prefix` (at or below the root) as the child may see it: no link followed,
  // each hole as its value, nothing under a hole, no node the child holds as a link that writes
  // through.
  std::vector<cvc::state_transport::snapshot_entry> snapshot_at(const std::string &prefix) const;
  bool send(cvc::state_mutation m);
  // 5.4 the links the child should hold now, by node: each planted link node inside the mount,
  // neither a hole nor under one, that is a link whose target lies inside the mount and not below
  // a hole.
  std::map<std::string, SandboxLink> wanted_links() const;
  // A "links" message (or several, kSandboxLinksPerMessage entries each); false when one was not
  // sent.
  bool send_links(const std::vector<SandboxLink> &set, const std::vector<std::string> &clear);
  bool is_hole(const std::string &path) const {
    return std::any_of(holes.begin(), holes.end(),
                       [&](const MountWriteGate::Hole &h) { return h.path == path; });
  }
  bool below_hole(const std::string &path) const {
    return std::any_of(holes.begin(), holes.end(), [&](const MountWriteGate::Hole &h) {
      return path != h.path && at_or_below(path, h.path);
    });
  }
#if defined(CVC_SANDBOX_SPAWNS)
  std::shared_ptr<cvc::state_transport_pipe> pipe() const {
    return process ? process->transport() : nullptr;
  }
#endif
};

SandboxReplica::SandboxReplica(cvc::app &app, std::shared_ptr<SandboxProcess> process,
                               std::string root)
    : m_(std::make_unique<Impl>(app, std::move(process), std::move(root))) {
  m_->gate = std::make_shared<MountWriteGate>(m_->root);
  // SH17d the buffer codecs, each checked before its decoder runs (mount_write_gate.h).
  m_->gate->set_codecs(MountWriteGate::sandbox_codecs());
  m_->shard =
      std::make_unique<cvc::state_cluster_shard>(app, kSandboxCluster, kSandboxShellNode, m_->root);
}

SandboxReplica::~SandboxReplica() {
#if defined(CVC_SANDBOX_SPAWNS)
  if (const auto t = m_->pipe()) {
    t->unregister_shard(m_->shard.get());
    t->set_on_refused(nullptr);
    t->set_snapshot_source(nullptr);
  }
#endif
  if (m_->shard && m_->shard->is_attached())
    m_->shard->adapter().detach();
}

const std::string &SandboxReplica::root() const noexcept { return m_->root; }
const std::shared_ptr<SandboxProcess> &SandboxReplica::process() const noexcept {
  return m_->process;
}
bool SandboxReplica::opened() const noexcept { return m_->opened; }
const MountWriteGate &SandboxReplica::gate() const { return *m_->gate; }
cvc::state_cluster_shard &SandboxReplica::shard() { return *m_->shard; }

void SandboxReplica::set_holes(std::vector<MountWriteGate::Hole> holes) {
  if (holes == m_->holes)
    return;
  std::map<std::string, std::uint64_t> sent;
  for (const MountWriteGate::Hole &h : holes) {
    const auto was = m_->hole_sent.find(h.path);
    const bool same = was != m_->hole_sent.end() &&
                      std::any_of(m_->holes.begin(), m_->holes.end(),
                                  [&](const MountWriteGate::Hole &o) { return o == h; });
    sent[h.path] = same ? was->second : 0; // a new or changed hole: its value goes again
  }
  m_->hole_sent = std::move(sent);
  m_->holes = holes;
  m_->gate->set_holes(std::move(holes));
}

void SandboxReplica::set_world_running(bool running) { m_->gate->set_world_running(running); }
void SandboxReplica::set_own_windows(std::vector<std::string> windows,
                                     std::vector<std::string> tabs) {
  m_->gate->set_own_windows(std::move(windows), std::move(tabs));
}
void SandboxReplica::set_memory_cap(std::uint64_t bytes) { m_->cap = bytes; }
void SandboxReplica::set_links(std::vector<std::string> nodes) {
  m_->link_nodes = std::move(nodes);
}

std::vector<SandboxLink> SandboxReplica::links() const {
  std::vector<SandboxLink> out;
  for (const auto &[path, l] : m_->sent_links)
    out.push_back(l);
  return out;
}

std::map<std::string, SandboxLink> SandboxReplica::Impl::wanted_links() const {
  std::map<std::string, SandboxLink> out;
  cvc::state &tree = cvc::state::instance(app);
  for (const std::string &path : link_nodes) {
    if (out.count(path) || path == root || !gate->inside(path) || is_hole(path) || below_hole(path))
      continue;
    cvc::state *n = tree.findDescendant(path);
    if (!n || !n->isLink())
      continue;
    SandboxLink l{path, n->linkTarget(), n->linkWritable(),
                  n->linkMode() == cvc::state::link_mode::transparent};
    // Its target inside the mount, where the child has it: a hole's own node (its value), never
    // what lies below one (nothing does there). A link that leads anywhere else crosses as its
    // node's own value, as before.
    if (!gate->inside(l.target) || below_hole(l.target))
      continue;
    out.emplace(path, std::move(l));
  }
  return out;
}

bool SandboxReplica::Impl::send_links(const std::vector<SandboxLink> &set,
                                      const std::vector<std::string> &clear) {
#if defined(CVC_SANDBOX_SPAWNS)
  const auto t = pipe();
  if (!t)
    return false;
  bool ok = true;
  for (std::size_t s = 0, c = 0; ok && (s < set.size() || c < clear.size());) {
    const std::size_t take_c = std::min(clear.size() - c, kSandboxLinksPerMessage);
    const std::size_t take_s = std::min(set.size() - s, kSandboxLinksPerMessage - take_c);
    ok = t->send_control(
        "links",
        encode_sandbox_control(encode_sandbox_links(
            std::vector<SandboxLink>(set.begin() + static_cast<std::ptrdiff_t>(s),
                                     set.begin() + static_cast<std::ptrdiff_t>(s + take_s)),
            std::vector<std::string>(clear.begin() + static_cast<std::ptrdiff_t>(c),
                                     clear.begin() + static_cast<std::ptrdiff_t>(c + take_c)))));
    s += take_s;
    c += take_c;
  }
  return ok;
#else
  (void)set;
  (void)clear;
  return false;
#endif
}

void SandboxReplica::Impl::Book::note(const std::string &path, const std::string &why, bool subtree,
                                      bool queue) {
  std::lock_guard<std::mutex> l(mu);
  ++stats.refused;
  ++stats.refused_by[why];
  stats.last_refusal = why + " (" + shown(path) + ")";
  if (!noticed) {
    noticed = true;
    notice = "it was refused " + why + " (" + shown(path) + ")";
  }
  if (queue)
    refusals.push_back({path, why, subtree});
}

std::vector<cvc::state_transport::snapshot_entry> SandboxReplica::snapshot() const {
  return m_->snapshot_at(m_->root);
}

std::vector<cvc::state_transport::snapshot_entry>
SandboxReplica::Impl::snapshot_at(const std::string &prefix) const {
  std::vector<cvc::state_transport::snapshot_entry> out;
  if (!at_or_below(prefix, root) || !gate->inside(prefix))
    return out;
  for (cvc::state_transport::snapshot_entry &e : shard->snapshot(prefix)) {
    if (!at_or_below(e.path, prefix))
      continue;
    const MountWriteGate::Hole *hole = nullptr;
    bool under_hole = false;
    for (const MountWriteGate::Hole &h : holes) {
      if (e.path == h.path)
        hole = &h;
      else if (at_or_below(e.path, h.path))
        under_hole = true;
    }
    if (under_hole)
      continue; // what lies under a link is the shell's, never sent
    // 5.4 the child holds this node as a link that writes through: its own value would land on
    // the target there. It crosses when the link is cleared (pump).
    if (const auto l = sent_links.find(e.path); l != sent_links.end() && writes_through(l->second))
      continue;
    if (hole) { // its value, under its own path: the link is never followed onto its target
      e.string_value.clear();
      e.data_type_name.clear();
      e.data_payload = cvc::state_payload{};
      if (cvc::state *n = cvc::state::instance(app).findDescendant(hole->path)) {
        e.string_value = n->resolvedValue();
        if (cvc::state *t = cvc::state::instance(app).findDescendant(hole->target))
          e.type_name = t->valueTypeName();
      }
    }
    out.push_back(std::move(e));
  }
  // A hole the walk did not meet (planted, never written): its value still goes.
  for (const MountWriteGate::Hole &h : holes)
    if (at_or_below(h.path, prefix) &&
        std::none_of(out.begin(), out.end(), [&](const cvc::state_transport::snapshot_entry &e) {
          return e.path == h.path;
        }))
      if (cvc::state *n = cvc::state::instance(app).findDescendant(h.path)) {
        cvc::state_transport::snapshot_entry e;
        e.path = h.path;
        e.string_value = n->resolvedValue();
        out.push_back(std::move(e));
      }
  return out;
}

bool SandboxReplica::Impl::send(cvc::state_mutation m) {
#if defined(CVC_SANDBOX_SPAWNS)
  const auto t = pipe();
  if (!t)
    return false;
  m.cluster_id = kSandboxCluster;
  m.sequence = ++own;
  m.hlc_time = shard->clock().now().packed();
  const bool ok = t->publish(m).delivered > 0;
  if (ok) {
    std::lock_guard<std::mutex> l(book->mu);
    ++book->stats.sent;
  }
  return ok;
#else
  (void)m;
  return false;
#endif
}

// 4.5: a refused write under the mount gets the key as the shell has it (a refused reset or delete,
// the subtree), so the replica does not drift. Outside it, or on a path that is not canonical,
// nothing.
void SandboxReplica::Impl::answer(const Refused &r) {
#if defined(CVC_SANDBOX_SPAWNS)
  const auto t = pipe();
  if (!t || !gate->inside(r.path))
    return;
  cvc::state *n = cvc::state::instance(app).findDescendant(r.path);
  const auto linked = sent_links.find(r.path);
  bool sent = false;
  if (r.subtree && n) {
    sent = t->push_snapshot_to(std::string(), snapshot_at(r.path)) > 0;
    // 5.4 ... and the links in it, which a snapshot does not carry, made again over it.
    std::vector<SandboxLink> again;
    for (const auto &[path, l] : sent_links)
      if (at_or_below(path, r.path))
        again.push_back(l);
    if (!again.empty())
      send_links(again, {});
  } else if (linked != sent_links.end() && writes_through(linked->second)) {
    // 5.4 a node the child holds as a link that writes through: what it holds is the link (its
    // own value there would land on the target), so the link is made again.
    sent = send_links({linked->second}, {});
  } else if (n) {
    cvc::state_mutation m;
    m.origin_node_id = kAnswerOrigin;
    m.path = r.path;
    m.op = cvc::state_mutation_op::set_value;
    // A settings hole's value is the child's to read; any other link is never followed for it:
    // the node's own value is what lies inside the mount.
    const bool hole = std::any_of(holes.begin(), holes.end(),
                                  [&](const MountWriteGate::Hole &h) { return h.path == r.path; });
    m.string_value = hole ? n->resolvedValue() : n->value();
    m.type_name = hole ? std::string() : n->valueTypeName();
    sent = send(std::move(m));
  } else {
    cvc::state_mutation m = cvc::state_transport::tree_removal(*shard, r.path);
    m.origin_node_id = kAnswerOrigin;
    sent = send(std::move(m));
  }
  if (sent) {
    std::lock_guard<std::mutex> l(book->mu);
    ++book->stats.answered;
  }
#else
  (void)r;
#endif
}

bool SandboxReplica::open() {
#if defined(CVC_SANDBOX_SPAWNS)
  const auto t = m_->pipe();
  if (!t || m_->opened || !m_->process || m_->process->state() != SandboxState::running)
    return false;
  t->set_inbound_gate(m_->gate);
  const std::string root = m_->root;
  t->set_read_scope([root](const std::string &, const std::string &) {
    return std::make_shared<const cvc::state_prefix_filter>(std::vector<std::string>{root});
  });
  t->set_hold_inbound(kSandboxBacklogMax);
  t->set_on_refused([book = m_->book, gate = m_->gate](const cvc::state_mutation *m,
                                                       const cvc::state_message *msg,
                                                       const std::string &why) {
    if (m) {
      const std::string reason = gate->refusal(*m);
      book->note(m->path, reason.empty() ? why : reason,
                 m->op == cvc::state_mutation_op::delete_subtree ||
                     m->op == cvc::state_mutation_op::reset_node,
                 true);
    } else if (msg) {
      book->note(msg->path, "a message (" + why + ")", false, false);
    }
  });
  // The shell pushes the subtree at open, from its own thread (the reader never reads the tree):
  // a SnapshotRequest of the child's own is answered with nothing.
  t->set_snapshot_source(
      [](const std::string &) { return std::vector<cvc::state_transport::snapshot_entry>(); });
  t->register_shard(m_->shard.get());
  // Its journal from now: the shell's writes after the snapshot below go live, in order.
  m_->shard->adapter().attach();
  if (!t->send_control("open", encode_sandbox_control(cvc::state_exec::make_dict(
                                   {{"k", cvc::state_exec::value_t("open")},
                                    {"root", cvc::state_exec::value_t(m_->root)}}))))
    return false;
  t->push_snapshot_to(std::string(), snapshot());
  for (auto &[path, rev] : m_->hole_sent) // sent in the snapshot: from their revision now
    if (cvc::state *n = cvc::state::instance(m_->app).findDescendant(path))
      if (cvc::state::link_resolution r = n->resolveLink(); r.target)
        rev = r.target->revision();
  // 5.4 the links inside the mount, after the snapshot: each node's own value went in it as a
  // plain node's, before the link that would take a write there on to its target.
  std::map<std::string, SandboxLink> links = m_->wanted_links();
  std::vector<SandboxLink> set;
  for (const auto &[path, l] : links)
    set.push_back(l);
  if (!set.empty() && !m_->send_links(set, {}))
    return false;
  m_->sent_links = std::move(links);
  m_->opened = true;
  return true;
#else
  return false;
#endif
}

std::size_t SandboxReplica::apply(std::size_t max) {
#if defined(CVC_SANDBOX_SPAWNS)
  const auto t = m_->pipe();
  if (!t || !m_->opened)
    return 0;
  std::deque<Impl::Refused> refusals;
  {
    std::lock_guard<std::mutex> l(m_->book->mu);
    refusals.swap(m_->book->refusals);
  }
  for (const Impl::Refused &r : refusals)
    m_->answer(r);
  std::vector<cvc::state_mutation> admitted = t->take_inbound(max);
  if (admitted.empty())
    return 0;
  // The shell's copy of the mount weighed once (SH12's weight, and the data the child put there),
  // then each write's share added.
  std::uint64_t weight =
      m_->cap ? sandbox_state_bytes(m_->app, m_->root, m_->cap) + m_->gate->data_bytes() : 0;
  std::size_t applied = 0;
  for (cvc::state_mutation &m : admitted) {
    std::string why = m_->gate->check_apply(m_->app, m);
    std::uint64_t add = 0;
    if (why.empty() && m_->cap) {
      add = m_->gate->added_bytes(m_->app, m);
      if (weight + add > m_->cap)
        why = "a write past its memory cap (" + std::to_string(m_->cap >> 10) + " KiB)";
    }
    if (!why.empty()) {
      const bool subtree = m.op == cvc::state_mutation_op::delete_subtree ||
                           m.op == cvc::state_mutation_op::reset_node;
      m_->book->note(m.path, why, subtree, false);
      m_->answer(Impl::Refused{m.path, why, subtree});
      continue;
    }
    // 4.5: the shell's own time and sequence, never the child's: no far-future time wins a race,
    // or pushes on the clock the shell shares with its other transports.
    m.hlc_time = m_->shard->clock().now().packed();
    m.sequence = ++m_->restamp;
    m.cluster_id = kSandboxCluster;
    const cvc::state_cluster_shard::ingest_result r = m_->shard->ingest_remote(m);
    if (r.applied) {
      m_->gate->applied(m);
      weight += add;
      ++applied;
    }
  }
  std::lock_guard<std::mutex> l(m_->book->mu);
  m_->book->stats.applied += applied;
  return applied;
#else
  (void)max;
  return 0;
#endif
}

std::size_t SandboxReplica::pump() {
#if defined(CVC_SANDBOX_SPAWNS)
  const auto t = m_->pipe();
  if (!t || !m_->opened)
    return 0;
  std::size_t n = 0, journal = 0;
  // 5.4 the links that went or changed are cleared before the frame's journal, and the links that
  // came or changed are made after it, so a write on a node's own value reaches the child's node
  // while it is plain there too: one made before its node became a link, or after it stopped
  // being one. A cleared node's own value goes with the clear (the child had none of it while it
  // held the link).
  std::map<std::string, SandboxLink> wanted = m_->wanted_links();
  std::vector<std::string> clear;
  std::vector<SandboxLink> set;
  for (const auto &[path, l] : m_->sent_links)
    if (const auto w = wanted.find(path); w == wanted.end() || !(w->second == l))
      clear.push_back(path);
  for (const auto &[path, l] : wanted)
    if (const auto s = m_->sent_links.find(path); s == m_->sent_links.end() || !(s->second == l))
      set.push_back(l);
  if (!clear.empty() && m_->send_links({}, clear)) {
    for (const std::string &path : clear) {
      cvc::state *node = cvc::state::instance(m_->app).findDescendant(path);
      if (!node)
        continue;
      cvc::state_mutation m;
      m.origin_node_id = kLinkOrigin;
      m.path = path;
      m.op = cvc::state_mutation_op::set_value;
      m.string_value = node->value();
      m.type_name = node->valueTypeName();
      if (m_->send(std::move(m)))
        ++n;
    }
  }
  for (const cvc::state_mutation &m : m_->shard->drain_local()) {
    // Under a hole the shell's own write lands on the link node: the child sees the hole's value.
    if (std::any_of(m_->holes.begin(), m_->holes.end(),
                    [&](const MountWriteGate::Hole &h) { return at_or_below(m.path, h.path); }))
      continue;
    if (t->publish(m).delivered > 0)
      ++journal;
  }
  n += journal;
  if (!set.empty())
    m_->send_links(set, {});
  m_->sent_links = std::move(wanted);
  // 4.5: a hole's value goes under the hole's path whenever its target changes.
  for (const MountWriteGate::Hole &h : m_->holes) {
    cvc::state *node = cvc::state::instance(m_->app).findDescendant(h.path);
    if (!node)
      continue;
    const cvc::state::link_resolution r = node->resolveLink();
    if (!r.target)
      continue;
    const std::uint64_t rev = r.target->revision();
    std::uint64_t &sent = m_->hole_sent[h.path];
    if (sent == rev && sent != 0)
      continue;
    sent = rev == 0 ? 1 : rev;
    cvc::state_mutation m;
    m.origin_node_id = kHoleOrigin;
    m.path = h.path;
    m.op = cvc::state_mutation_op::set_value;
    m.string_value = r.target->value();
    m.type_name = r.target->valueTypeName();
    if (m_->send(std::move(m)))
      ++n;
  }
  std::lock_guard<std::mutex> l(m_->book->mu);
  m_->book->stats.sent += journal; // the holes' values were counted as they went
  return n;
#else
  return 0;
#endif
}

SandboxReplicaStats SandboxReplica::stats() const {
  std::lock_guard<std::mutex> l(m_->book->mu);
  SandboxReplicaStats s = m_->book->stats;
#if defined(CVC_SANDBOX_SPAWNS)
  if (const auto t = m_->pipe())
    s.backlog = t->inbound_backlog();
#endif
  return s;
}

std::string SandboxReplica::take_notice() {
  std::lock_guard<std::mutex> l(m_->book->mu);
  return std::exchange(m_->book->notice, std::string());
}

} // namespace cvc::ariadne
