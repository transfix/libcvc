# state_exec: S-Expression DSL Engine for cvc::state

Date: May 23, 2026

## Overview

`state_exec` is a port of the `txwtf.cfos` Python S-expression DSL to C++20,
built on top of `cvc::state`.  It provides a sandboxed scripting environment
where programs execute as processes managed by a scheduler, with their entire
state (code, stack, environments, statistics) materialized in the state tree
for inspection, serialization, migration, and distributed execution.

Full design: [STATE_EXEC_PORTING_PLAN.md](STATE_EXEC_PORTING_PLAN.md)

## Status

### Phase 1: Foundation ✅ COMPLETE

| Component | Files | Tests | Status |
|---|---|---|---|
| `state_list` | `inc/cvc/state/state_list.h`, `src/cvc/state/state_list.cpp` | 20 | ✅ |
| `state_eviction_store` | `inc/cvc/state/state_eviction_store.h`, `src/cvc/state/state_eviction_store.cpp` | (in memory_manager tests) | ✅ |
| `state_memory_manager` | `inc/cvc/state/state_memory_manager.h`, `src/cvc/state/state_memory_manager.cpp` | 20 | ✅ |
| Core types (`value_t`, `symbol`, `closure`, `environment`) | `inc/cvc/state/state_exec/types.h`, `src/cvc/state/state_exec/types.cpp` | 26 | ✅ |
| S-expression parser | `inc/cvc/state/state_exec/parser.h`, `src/cvc/state/state_exec/parser.cpp` | 30 | ✅ |

**Total Phase 1 tests: 96**

### Phase 2: Evaluators + Built-ins — COMPLETE ✅

| Component | Status | Tests |
|-----------|--------|-------|
| `builtins` (35+ operators) | ✅ Done | 38 |
| `evaluator` (sync recursive) | ✅ Done | 39 |
| `stackless_evaluator` (sync stackless) | ✅ Done | 31 |
| `state_value_codec` (value/env round-trip) | ✅ Done | 23 |
| Evaluator state serialization | ✅ Done | 4 |
| Cross-evaluator consistency | ✅ Done | 32 |

**Phase 2 test total: 167**

### Phase 3: Async Evaluators — COMPLETE ✅

| Component | Header | Tests |
|---|---|---|
| `task<T>` coroutine type | `task.h` | 6 |
| `async_evaluator` | `async_evaluator.h` | 32 |
| `async_stackless_evaluator` | `async_stackless_evaluator.h` | 18 |
| Cross-evaluator consistency (4 variants) | — | 3 |

**Phase 3 test total: 59**

### Phase 4: Scheduler + Resource Limits — COMPLETE ✅

| Component | Header | Tests |
|---|---|---|
| `process` + `process_status` | `process.h` | 5 |
| `memory_tracker` | `memory_tracker.h` | 11 |
| `scheduler` (sync) | `scheduler.h` | 55 |
| `async_scheduler` | `async_scheduler.h` | 18 |
| Cross-scheduler consistency | — | 2 |
| Scheduler policy tests | — | 2 |

**Phase 4 test total: 93**

### Phase 5: State Integration + Intrinsics — COMPLETE ✅

| Component | Status | Tests |
|-----------|--------|-------|
| State tree intrinsics (get/set/exists/children/delete) | ✅ Done | 28 |
| Data object intrinsics (data-get/data-set) | ✅ Done | 4 |
| Expiry intrinsics (expire/expire-at/sweep) | ✅ Done | 12 |
| Messaging intrinsic (msg-send) | ✅ Done | 4 |
| Scheduler intrinsics (spawn/fork/ps/inspect/kill/pause/resume) | ✅ Done | 24 |
| Resource query intrinsics (memory/time/step/message) | ✅ Done | 14 |
| System identity intrinsics (cluster-id/node-id/scheduler-stats) | ✅ Done | 6 |
| `resource_policy` + `validate_limits()` | ✅ Done | 8 |
| `stdlib_registry` (string/math/collections — 41 functions) | ✅ Done | 33 |

**Phase 5 test total: 133**

### Phase 6: Distributed Execution — COMPLETE ✅

| Component | Status | Tests |
|-----------|--------|-------|
| `exec_coordinator` leader election (bully protocol) | ✅ Done | 9 |
| Process submission (local + forwarded) | ✅ Done | 8 |
| Process migration (pause→serialize→send→resume) | ✅ Done | 6 |
| Cross-cluster observation (`ps_all`, `cluster_stats`) | ✅ Done | 5 |
| Admin controls (pause/resume/kill/set_policy/handoff) | ✅ Done | 9 |
| Serialization round-trip | ✅ Done | 6 |
| E2E multi-node integration | ✅ Done | 6 |
| Two-coordinator simulation | ✅ Done | 3 |
| Own-message filtering | ✅ Done | 3 |
| Integration tests (ACL, migration, messaging) | ✅ Done | ~40 |

**Phase 6 test total: 61 + ~40 integration**

### Phase 7: CMake Integration + Polish — COMPLETE ✅

| Component | Status | Tests |
|-----------|--------|-------|
| `CVC_STATE_EXEC` feature flag | ✅ Done, later removed (#493) — always built | — |
| `CVC_STATE_MEMORY_MANAGER` feature flag | ✅ Done | — |
| Doxygen `@file`/`@brief` on all 17 headers | ✅ Done | — |
| Benchmark tests | ✅ Done | 7 |
| Developer guide (`STATE_EXEC_DEVELOPER_GUIDE.md`) | ✅ Done | — |

**Phase 7 test total: 7**

## Done since Phase 7

- **Storing an object instance on the data channel** (2026-12-06; decisions DI-1..DI-7, approved
  as recommended). Since threaded execution's Stage 0 (`docs/STATE_EXEC_THREADED.md` 5 item 2,
  decision S0-Q4), `state-data-set` had refused an instance of a user class at any depth
  ("state-data-set: cannot store an object instance"): its methods are closures over the
  environment `defclass` ran in, the writing program's live environment, which no copy can
  isolate. Now `state-data-set` stores an instance as its fields plus its class's chain of names
  (a class dict of names only, ending at the root or a shared built-in class), and
  `state-data-get` rebuilds it with the reader's own class of that name, so the methods that run
  are the reader's, in the reader's environment. The decisions:
  - DI-1: the reader's class is the one the name means where the reader calls `state-data-get`,
    looked up from the calling frame's environment through its scopes (the process's global
    environment for a call with no frame), in the reader's own steps, on its thread, once per
    chain of names per read.
  - DI-2: a class matches only when its whole chain of names is the stored one, the rule
    `is_instance` uses after a snapshot restore (`docs/STATE_EXEC_EXCEPTIONS.md` 2.7). Two
    writer classes with one chain of names are one class; in the reader the innermost binding
    wins.
  - DI-3: what is stored is plain data, so the node's other readers need nothing new. Plain data
    of exactly an instance's shape is stored as an instance (it was refused).
  - DI-4: a reader without a matching class gets a plain dict of the fields, `"__class__"` the
    chain of names as a list of strings.
  - DI-5: rebuilding calls neither the constructor nor `init`.
  - DI-6: `state-data-get` rebuilds every instance it reads, including one a host parked on the
    node with its real class.
  - DI-7: only `state-data-set` and `state-data-get` change: `spawn-isolated`'s `args` still
    refuse instances, and async arguments are unchanged. A user exception, and a built-in
    exception caused by one, can be stored.

  `docs/STATE_EXEC_DEVELOPER_GUIDE.md`, "The data channel", describes the behavior.

## Planned

Nothing is planned here now. Threaded execution's remaining stages are planned in
`docs/STATE_EXEC_THREADED.md`.

## Architecture

```
┌──────────────────────────────────────────────────────────┐
│                    DSL Programs                          │
│  (defun fib (n) (if (<= n 1) n (+ (fib (- n 1)) ...))) │
├──────────────────────────────────────────────────────────┤
│  Parser  →  value_t AST  →  Evaluator  →  value_t      │
├──────────────────────────────────────────────────────────┤
│  Scheduler (process mgmt, resource limits, signals)     │
├──────────────────────────────────────────────────────────┤
│  state_list │ state_memory_manager │ state_value_codec   │
├──────────────────────────────────────────────────────────┤
│  cvc::state (tree) │ state_object<T> (CRTP batching)    │
├──────────────────────────────────────────────────────────┤
│  Distributed infra (cluster shard, message bus, etc.)   │
└──────────────────────────────────────────────────────────┘
```

## Key Design Decisions

- **Evaluator tier model**: Four evaluator implementations exist, but only
  `async_stackless_evaluator` is used by the scheduler for cluster-managed
  processes.  It is async (non-blocking) and stackless (serializable), both
  of which are required for migration, pause/resume, and distributed
  observation.  Programs run through the other three evaluators (`evaluator`,
  `async_evaluator`, `stackless_evaluator`) are local-only — they do not
  appear in `ps-all`, cannot be migrated, and are not first-class system
  citizens.  Developers may use any evaluator for local/embedded scripting.
  *As built:* the sync `scheduler` steps a `stackless_evaluator` too (`cvc exec`,
  `exec_coordinator`, Ariadne's `init:`), and `async_scheduler` steps an
  `async_stackless_evaluator`, which wraps one; the recursive evaluators are not scheduled
  (`docs/STATE_EXEC_DEVELOPER_GUIDE.md`, "Which Scheduler Runs a Program").
- **Local sovereignty model**: No local ACL enforcement; cluster consensus
  protects shared state at the replication boundary.
- **Two-tier memory management**: Tree-level LRU eviction + per-process
  byte tracking.
- **Message-based distributed coordination**: All cluster operations flow
  through `state_message_bus`.
- **C++20 features**: `std::variant`, `std::span`, coroutines, `<=>`,
  structured bindings, `std::from_chars`.

## Dependencies

- Boost (property_tree, signals2, thread, chrono, any, lexical_cast)
- Google Test (testing)
- C++20 compiler (GCC 11+, Clang 14+)
- No new external dependencies beyond existing libcvc requirements
