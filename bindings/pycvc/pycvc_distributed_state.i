// pycvc_distributed_state.i — replication from Python: cvc::distributed_state_session
// (inc/cvc/state/distributed_state_session.h), the shard it runs (state_cluster_shard, with its
// write policy, authority map and conflict record) and the in-process transport, in pycvc as they
// are in C++ (docs/roadmap/DISTRIBUTED_STATE_ROADMAP.md).
//
// DIRECT WRAP: distributed_state_session.h is %include'd. state_cluster_shard,
// state_write_policy, state_authority_map, state_transport and state_transport_inproc are declared
// here, the part of each Python can use: what touches state_mutation, state_message, the journal,
// the replica or the codecs stays C++. What Python needs beyond the C++ is added here, no more:
//
//  * ENUMS. sync_mode, transport_kind and hydration_status (state_data_hydrator's) are
//    enum.IntEnum classes with the C++ names and values (docs/PYCVC_STATE_EXEC_PARITY.md item 6).
//  * VALUES. distributed_state_config, distributed_state_mount and delegation_target take any of
//    their members as keywords. A vector member (seeds, mounts) reads as a tuple of copies, so set
//    the whole list (`cfg.seeds = [...]`). A list result (recent_conflicts, interests, the
//    authority map's snapshot) is a tuple of copies. The nested structs are the classes' members,
//    as in C++: state_cluster_shard.conflict_entry, state_write_policy.decision,
//    state_authority_map.authority.
//  * DURATIONS. wait_for_data's timeout is an int of milliseconds.
//  * LIFETIMES. A session, a shard Python made, and anything a session hands out keep what they
//    hold by reference alive: a session and a shard their app, shard()/transport() their session,
//    write_policy()/authority() their shard, and a state_transport_inproc each shard registered on
//    it until it is unregistered.
//  * THE GIL. Every call of a session, shard, transport, write policy and authority map releases
//    it, and so does dropping one. A remote write lands on a transport thread (an IPC or gRPC
//    reader, or whoever pumps an in-process transport), and a pycvc.state_observer's slot there
//    takes the GIL: join (which may wait for a snapshot), stop (which joins those threads),
//    status and the rest must not hold it meanwhile.
//  * `with distributed_state_session.join(app, cfg) as s:` stops the session on the way out. C++
//    has stop() and no leave or close: stop() is both, and the destructor calls it.
//  * At interpreter exit, pycvc stops every session still running (atexit), before Python stops
//    taking the GIL from other threads.
//
// %include'd from pycvc.i. NOTE: a SWIG interface file — do NOT run clang-format.

%{
#include <cvc/state/distributed_state_session.h>
#include <cvc/state/state_authority_map.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_data_hydrator.h>
#include <cvc/state/state_transport_inproc.h>
#include <cvc/state/state_write_policy.h>

// The nested structs under names SWIG can instantiate templates of before their classes (a
// %template must precede a member that returns it, and a nested type is known only inside its
// class). They are the same types.
namespace cvc {
using state_write_policy_decision = state_write_policy::decision;
using state_authority_map_authority = state_authority_map::authority;
using state_cluster_shard_conflict_entry = state_cluster_shard::conflict_entry;
} // namespace cvc
%}

PYCVC_DEFAULT_EXCEPTION

%include <std_pair.i>

%apply unsigned int { std::uint32_t };

// ── enums ──
PYCVC_STATE_EXEC_ENUM(cvc::sync_mode, "sync_mode", "sync_mode")
PYCVC_STATE_EXEC_ENUM(cvc::transport_kind, "transport_kind", "transport_kind")
PYCVC_STATE_EXEC_ENUM(cvc::state_data_hydrator::hydration_status, "hydration_status",
                      "hydration_status")
%init %{
  pycvc_add_to_module(
      d, "sync_mode",
      pycvc_make_int_enum("sync_mode",
                          {{"read_only", static_cast<int>(cvc::sync_mode::read_only)},
                           {"read_write", static_cast<int>(cvc::sync_mode::read_write)},
                           {"authoritative", static_cast<int>(cvc::sync_mode::authoritative)},
                           {"delegated", static_cast<int>(cvc::sync_mode::delegated)}}));
  pycvc_add_to_module(
      d, "transport_kind",
      pycvc_make_int_enum("transport_kind",
                          {{"inproc", static_cast<int>(cvc::transport_kind::inproc)},
                           {"ipc", static_cast<int>(cvc::transport_kind::ipc)},
                           {"grpc", static_cast<int>(cvc::transport_kind::grpc)}}));
  pycvc_add_to_module(
      d, "hydration_status",
      pycvc_make_int_enum(
          "hydration_status",
          {{"unknown", static_cast<int>(cvc::state_data_hydrator::hydration_status::unknown)},
           {"pending", static_cast<int>(cvc::state_data_hydrator::hydration_status::pending)},
           {"ready", static_cast<int>(cvc::state_data_hydrator::hydration_status::ready)},
           {"failed", static_cast<int>(cvc::state_data_hydrator::hydration_status::failed)}}));
%}
%pythoncode %{
sync_mode = _pycvc.sync_mode
transport_kind = _pycvc.transport_kind
hydration_status = _pycvc.hydration_status
%}

// The enums are the IntEnums above, so SWIG adds no flat constants of its own; the hydrator is
// C++ only (the session's wait_for_data is its Python face).
%ignore cvc::sync_mode;
%ignore cvc::transport_kind;
%ignore cvc::state_data_hydrator;
namespace cvc {
class state_data_hydrator {
public:
  enum class hydration_status;
};
}

// ── what the session keeps by reference alive, and the sessions to stop at exit ──
%pythoncode %{
import atexit as _dstate_atexit
import weakref as _dstate_weakref

# Every session join() made, until it goes: stopped at exit (below) if it still runs.
_dstate_sessions = _dstate_weakref.WeakSet()


def _dstate_stop_sessions():
    # At exit, before the interpreter stops other threads taking the GIL: a transport thread in
    # a state_observer's slot finishes its call, and stop() joins it.
    for s in list(_dstate_sessions):
        try:
            s.stop()
        except Exception:
            pass


_dstate_atexit.register(_dstate_stop_sessions)


def _dstate_keep_shard(transport, shard, keep):
    """A transport holds its shards by raw pointer: keep each one alive while it is registered.

    The stash is a tuple of (address, _keepalive(shard)) pairs (a tuple has no tp_clear, so the
    collector never empties it before the transport goes; see _keepalive)."""
    if shard is None:
        return
    key = int(shard.this)
    kept = tuple(p for p in getattr(transport, "_pycvc_shards", ()) if p[0] != key)
    transport._pycvc_shards = (kept + ((key, _keepalive(shard)),)) if keep else kept
%}

// ── the nested structs, and the templates of them and of the config's mounts ──
namespace cvc {
// state_write_policy::decision
struct state_write_policy_decision {
  bool allowed;
  bool had_policy;
  std::string matched_prefix;
  std::string reject_reason;
};
// state_authority_map::authority
struct state_authority_map_authority {
  std::string cluster_id;
  std::string endpoint;
  std::uint64_t expires_at_ns;
  bool valid;
};
// state_cluster_shard::conflict_entry
struct state_cluster_shard_conflict_entry {
  std::string path;
  std::string winner_node_id;
  std::uint64_t winner_sequence;
  std::string loser_node_id;
  std::uint64_t loser_sequence;
};
struct distributed_state_mount; // distributed_state_session.h, below
} // namespace cvc

namespace std {
  %template(distributed_state_mount_vector) vector<cvc::distributed_state_mount>;
  %template(state_conflict_entry_vector) vector<cvc::state_cluster_shard_conflict_entry>;
  %template(state_authority_entry) pair<string, cvc::state_authority_map_authority>;
  %template(state_authority_entry_vector) vector<pair<string, cvc::state_authority_map_authority> >;
}

%naturalvar cvc::distributed_state_config::seeds;
%naturalvar cvc::distributed_state_config::mounts;
%ignore cvc::distributed_state_session::blob_store; // C++ only: the blob store, admin facade
%ignore cvc::distributed_state_session::admin;      // and hydrator are the advanced surface
%ignore cvc::distributed_state_session::hydrator;
%shared_ptr(cvc::distributed_state_session)

%pythonappend cvc::state_cluster_shard::state_cluster_shard %{
  self._pycvc_app = _keepalive(args[0])
%}
%pythonappend cvc::state_cluster_shard::write_policy %{
  val._pycvc_owner = self
%}
%pythonappend cvc::state_cluster_shard::authority %{
  val._pycvc_owner = self
%}
%pythonappend cvc::state_transport_inproc::register_shard %{
  _dstate_keep_shard(self, shard, True)
%}
%pythonappend cvc::state_transport_inproc::unregister_shard %{
  _dstate_keep_shard(self, shard, False)
%}
%pythonappend cvc::distributed_state_session::join %{
  val._pycvc_app = _keepalive(ctx)
  _dstate_sessions.add(val)
%}
%pythonappend cvc::distributed_state_session::shard %{
  val._pycvc_owner = self
%}
%pythonappend cvc::distributed_state_session::transport %{
  val._pycvc_owner = self
%}

// ── the classes: every call releases the GIL (THE GIL, above) ──
%exception {
  try {
    pycvc::gil_release pycvc_nogil;
    $action
  } catch (const std::exception &e) {
    SWIG_exception(SWIG_RuntimeError, e.what());
  } catch (...) {
    SWIG_exception(SWIG_RuntimeError, "pycvc: C++ exception (see libcvc)");
  }
}

namespace cvc {
class app;

// state_write_policy (cvc/state/state_write_policy.h): which nodes may write under a prefix.
class state_write_policy {
public:
  state_write_policy();
  void allow(const std::string &path_prefix, std::vector<std::string> allowed_writers);
  bool revoke(const std::string &path_prefix);
  state_write_policy_decision authorize(const std::string &path,
                                        const std::string &origin_node_id) const;
  std::size_t size() const;
  void clear();
};

// state_authority_map (cvc/state/state_authority_map.h): which cluster owns a prefix.
class state_authority_map {
public:
  state_authority_map();
  void delegate(const std::string &path_prefix, const std::string &cluster_id,
                const std::string &endpoint = std::string(), std::uint64_t expires_at_ns = 0);
  bool revoke(const std::string &path_prefix);
  state_authority_map_authority resolve(const std::string &path) const;
  bool has_exact(const std::string &path_prefix) const;
  std::size_t size() const;
  void clear();
  std::vector<std::pair<std::string, state_authority_map_authority> > snapshot() const;
};

// state_cluster_shard (cvc/state/state_cluster_shard.h): one replicated tree on one node.
class state_cluster_shard {
public:
  state_cluster_shard(app &ctx, std::string cluster_id, std::string local_node_id,
                      std::string root_path = std::string());
  ~state_cluster_shard();

  const std::string &cluster_id() const;
  const std::string &local_node_id() const;
  const std::string &root_path() const;

  state_authority_map &authority();
  state_write_policy &write_policy();

  void attach();
  void detach();
  bool is_attached() const;

  std::uint64_t published_cursor() const;
  std::size_t trim_published();

  void set_enforce_authority(bool enforce);
  bool enforce_authority() const;
  void set_enforce_write_policy(bool enforce);
  bool enforce_write_policy() const;
  void set_resolve_conflicts(bool resolve);
  bool resolve_conflicts() const;
  void set_enforce_delegation(bool enforce);
  bool enforce_delegation() const;
  void set_enforce_interest(bool enforce);
  bool enforce_interest() const;

  std::uint64_t total_remote_applied() const;
  std::uint64_t total_remote_duplicates() const;
  std::uint64_t total_remote_rejected() const;
  std::uint64_t total_conflicts_detected() const;
  std::uint64_t total_conflicts_lost() const;
  std::uint64_t total_remote_buried() const;
  std::uint64_t total_remote_filtered_out() const;
  std::uint64_t total_delegation_routed() const;
  std::uint64_t total_delegation_expired() const;
  std::uint64_t total_delegations_applied() const;
  std::uint64_t total_revocations_applied() const;

  std::vector<state_cluster_shard_conflict_entry>
  recent_conflicts(std::size_t max_entries = 64) const;

  void publish_delegation(const std::string &path_prefix, const std::string &cluster_id,
                          const std::string &endpoint = std::string(),
                          std::uint64_t lease_duration_ns = 0);
  void publish_revocation(const std::string &path_prefix);

  void add_interest(std::string path_prefix);
  bool remove_interest(const std::string &path_prefix);
  void clear_interests();
  std::vector<std::string> interests() const;
  bool path_is_of_interest(const std::string &path) const;

  void add_publish_prefix(std::string path_prefix);
  std::vector<std::string> publish_prefixes() const;
  bool path_is_published(const std::string &path) const;
};

// state_transport (cvc/state/state_transport.h): a session's transport(), to pump by hand.
%nodefaultctor state_transport;
class state_transport {
public:
  virtual ~state_transport();
  virtual std::size_t pump_all() = 0;
  virtual void flush() = 0;
};

// state_transport_inproc (cvc/state/state_transport_inproc.h): shards in one process, delivered
// to each other on the thread that pumps. A session over inproc has a transport of its own, so
// two trees in one process replicate through one of these and two shards, as in C++.
class state_transport_inproc : public state_transport {
public:
  state_transport_inproc();
  ~state_transport_inproc();

  void register_shard(state_cluster_shard *shard);
  void unregister_shard(state_cluster_shard *shard);
  std::size_t pump_shard(state_cluster_shard &shard);
  std::size_t pump_all();
  void flush();

  std::size_t shard_count() const;
  std::uint64_t total_published() const;
  std::uint64_t total_delivered() const;
};
} // namespace cvc

%include "cvc/state/distributed_state_session.h"

PYCVC_DEFAULT_EXCEPTION

%extend cvc::distributed_state_session {
%pythoncode %{
    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.stop()
        return False
%}
}

%extend cvc::replica_status {
%pythoncode %{
    def __repr__(self):
        return (f"replica_status(running={self.running}, peer_count={self.peer_count}, "
                f"local_sequence={self.local_sequence}, pump_cycles={self.pump_cycles}, "
                f"pending_hydrations={self.pending_hydrations})")
%}
}

%extend cvc::state_cluster_shard_conflict_entry {
%pythoncode %{
    def __repr__(self):
        return (f"conflict_entry(path={self.path!r}, winner={self.winner_node_id!r}:"
                f"{self.winner_sequence}, loser={self.loser_node_id!r}:{self.loser_sequence})")
%}
}

%pythoncode %{
state_write_policy.decision = state_write_policy_decision
state_authority_map.authority = state_authority_map_authority
state_cluster_shard.conflict_entry = state_cluster_shard_conflict_entry

for _c in (distributed_state_config, distributed_state_mount, delegation_target):
    _net_keywords(_c)
del _c
%}

%clear std::uint32_t;
