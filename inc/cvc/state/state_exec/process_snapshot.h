/**
 * @file process_snapshot.h
 * @brief A process's snapshot as bytes a program can hold: the snapshot and restore verbs'.
 *
 * The snapshot verb (docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9) gives a program what
 * encode_process wrote, as bytes it can keep, store or send, and the restore verb makes a process
 * of them again. The bytes are sealed: an HMAC-SHA256 tag under a key the app keeps (one per
 * cvc::app, made at random at its first snapshot unless a host set one) covers them, so bytes a
 * program edited, or that another app sealed, are refused before anything is decoded. The decoder
 * and the evaluator trust a snapshot's frames (their indexes and slots), so only bytes this app
 * made reach them. What a restored process may do is still its restorer's to give (the restore
 * verb, snapshot_intrinsics.cpp): a seal says where the bytes came from, not who may use them.
 */
#ifndef CVC_STATE_EXEC_PROCESS_SNAPSHOT_H
#define CVC_STATE_EXEC_PROCESS_SNAPSHOT_H

#include <string>

namespace cvc {
class app;
class state;
} // namespace cvc

namespace cvc::state_exec {

/// The subtree at `node` as bytes: one CBOR array of [parent, name, value] entries in pre-order,
/// so its depth does not follow the tree's. Throws std::runtime_error for a node that holds a host
/// object (a data object's payload, in the node's data), which bytes cannot carry; the message
/// names its type. Shared with the shell's move (cvc::ariadne::encode_move_snapshot).
std::string encode_state_entries(cvc::state &node);

/// Writes what encode_state_entries made under `into` (which should be empty). Throws
/// std::runtime_error for bytes that are not such entries, naming them as `what` ("a move's
/// snapshot").
void decode_state_entries(const std::string &bytes, cvc::state &into, const char *what);

/// The snapshot verb's bytes: the subtree encode_process wrote at `node` (encode_state_entries),
/// after "cvcsnap1" and an HMAC-SHA256 tag of 32 bytes over both, under `app`'s snapshot key.
/// Throws as encode_state_entries does. Any thread.
std::string seal_snapshot(cvc::app &app, cvc::state &node);

/// What seal_snapshot sealed, written under `into` (which should be empty). Throws
/// std::invalid_argument, with nothing written, for bytes that are not a snapshot sealed with
/// `app`'s key: too short, another prefix, or a tag that doesn't match (the bytes were edited, or
/// another app sealed them). Any thread.
void unseal_snapshot(cvc::app &app, const std::string &bytes, cvc::state &into);

/// The exit error of a process that `(snapshot pid #t)` ended: it was moved, and goes on where the
/// snapshot is restored. A host that reports its children that ended killed leaves these out.
inline constexpr const char *kMovedExitError = "moved";

/// Set the key `app` seals snapshots with, for a host whose snapshots must restore in another app
/// (another run, another process): give both the same key. At least 16 bytes
/// (std::invalid_argument otherwise). Snapshots sealed with the old key no longer restore. Without
/// it, the key is 32 random bytes made at the app's first seal. Any thread.
void set_snapshot_key(cvc::app &app, const std::string &key);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_PROCESS_SNAPSHOT_H
