/**
 * @file process_snapshot.h
 * @brief A process's snapshot as bytes a program can hold: the snapshot and restore verbs'.
 *
 * The snapshot verb (docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9) gives a program what
 * encode_process wrote, as bytes it can keep, store or send, and the restore verb makes a process
 * of them again. The bytes carry two checks, both made when the snapshot is taken and both checked
 * before anything is decoded:
 *
 * - its checksum, snapshot_digest (snapshot_digest.h) over the encoded state: bytes that changed
 *   after the snapshot was taken (in a store, on a wire) are refused as a checksum mismatch. The
 *   same digest checks the shell's moves.
 * - its seal, an HMAC-SHA256 tag under a key the app keeps (one per cvc::app, made at random at its
 *   first snapshot unless a host set one): a checksum shows the bytes are the ones taken, not that
 *   this app took them, since a program that edits the bytes can compute a checksum too. Bytes the
 *   app did not seal are refused.
 *
 * The decoder and the evaluator trust a snapshot's frames (their indexes and slots), so only bytes
 * this app made reach them. What a restored process may do is still its restorer's to give (the
 * restore verb, snapshot_intrinsics.cpp): a seal says where the bytes came from, not who may use
 * them.
 */
#ifndef CVC_STATE_EXEC_PROCESS_SNAPSHOT_H
#define CVC_STATE_EXEC_PROCESS_SNAPSHOT_H

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
class state;
} // namespace cvc

namespace cvc::state_exec {

/// The subtree at `node` as bytes: one CBOR array of [parent, name, value] entries in pre-order,
/// so its depth does not follow the tree's. `skip` names children of `node` itself to leave out,
/// with their subtrees (a deeper node of the same name stays); with none, or names `node` lacks,
/// the bytes are the same as without it. Throws std::runtime_error for a node that holds a host
/// object (a data object's payload, in the node's data), which bytes cannot carry; the message
/// names its type. Shared with the shell's moves (cvc::ariadne::encode_move_snapshot), whose
/// whole-document move leaves out the command line it sends apart.
std::string encode_state_entries(cvc::state &node, const std::vector<std::string> &skip = {});

/// Writes what encode_state_entries made under `into` (which should be empty). Throws
/// std::runtime_error for bytes that are not such entries, naming them as `what` ("a move's
/// snapshot").
void decode_state_entries(const std::string &bytes, cvc::state &into, const char *what);

/// The snapshot verb's bytes: "cvcsnap1"; the checksum, snapshot_digest of the entries ("sha256:"
/// and 64 hex digits); an HMAC-SHA256 tag of 32 bytes under `app`'s snapshot key over the prefix,
/// the checksum and the entries; then the entries, the subtree encode_process wrote at `node`
/// (encode_state_entries). Throws as encode_state_entries does. Any thread.
std::string seal_snapshot(cvc::app &app, cvc::state &node);

/// Why unseal_snapshot refused bytes, with nothing written: `reason` is "checksum" when the entries
/// don't match the checksum taken with them (what() is check_snapshot_digest's "checksum mismatch:
/// sent sha256:..., got sha256:..."), or "seal" for bytes this app did not seal (too short, another
/// prefix, or a tag that doesn't match: edited, checksum included, or another app's).
struct snapshot_refused : std::invalid_argument {
  snapshot_refused(std::string why, const std::string &message)
      : std::invalid_argument(message), reason(std::move(why)) {}
  std::string reason;
};

/// What seal_snapshot sealed, written under `into` (which should be empty). Checks the checksum,
/// then the seal, before it decodes anything; throws snapshot_refused, with nothing written, for
/// either. Any thread.
void unseal_snapshot(cvc::app &app, const std::string &bytes, cvc::state &into);

/// The checksum a snapshot's bytes carry (snapshot_digest's form), as taken with it, or "" for
/// bytes that are not a snapshot. It is not checked here: unseal_snapshot checks it.
std::string snapshot_checksum(const std::string &bytes);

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
