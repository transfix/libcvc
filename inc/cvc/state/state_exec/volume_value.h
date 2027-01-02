/**
 * @file volume_value.h
 * @brief Volumes as values a program reads and writes (phase V1).
 *
 * A volume is a data object (types.h) whose payload is a std::shared_ptr<const cvc::volume>
 * (data_kind.h). `v[x, y, z]` reads a voxel and `v[x, y, z] <- 1.0` writes one, through the `at`,
 * `set-at` and `incr-at` built-ins; the volume.* functions do the rest.
 *
 * **In place, with copy-on-write.** The data object is the program's: every alias of the value
 * holds it, so a write shows through all of them, as a list's does. The volume it holds may be
 * shared: with the state tree, a renderer, a kernel, another program. So a write goes in place only
 * when the program made the volume (data_object::counted) and the object is its only holder, down
 * to the voxel buffer; otherwise the object first gets a copy of its own, and nobody else sees
 * the write. That holds only if no two threads share an object: whatever hands a value to another
 * thread or keeps one gives the volume an object of its own (own_object, data_kind.h).
 *
 * **Memory.** Each buffer made for a program is checked against its allocation limit first
 * (eval_alloc_check) and is part of its measured heap (counted_bytes). Work that walks a buffer is
 * a data job (data_job.h), so it is split across steps where the host slices.
 */
#ifndef CVC_STATE_EXEC_VOLUME_VALUE_H
#define CVC_STATE_EXEC_VOLUME_VALUE_H

#include <cstddef>
#include <cvc/state/state_exec/types.h>
#include <span>

namespace cvc::state_exec {

class stdlib_registry;
struct intrinsics_context; // intrinsics.h

/// The volume `v` is, or null when it is anything else.
const data_object_ptr *as_volume(const value_t &v);

/// `v[x, y, z]`, `index` being the three: an int for an integer volume, else a float. TypeError for
/// anything but three ints, IndexError out of range. `who` (a string literal) names the caller in
/// errors, here and below.
value_t volume_at(const data_object_ptr &v, std::span<const value_t> index, const char *who);

/// `v[x, y, z] <- value`; gives `value`. A volume of an integer type takes an int in its range and
/// a float one an int or a float: anything else is a ValueError, never clamped, wrapped or
/// converted. A refused write copies nothing. The copy a write needs first may be a job
/// (run_data_job): the caller returns what this returns at once.
value_t volume_set_at(exec_context *ctx, const data_object_ptr &v, std::span<const value_t> index,
                      const value_t &value, const char *who);

/// Adds `delta` to `v[x, y, z]`, as incr-at does; gives the sum, or with `fetch` the value before.
value_t volume_add_at(exec_context *ctx, const data_object_ptr &v, std::span<const value_t> index,
                      const value_t &delta, const char *who, bool fetch);

/// What `obj`'s volume adds to the heap of the program that holds it: the bytes of a buffer made
/// for a program (data_object::counted), split between the objects that share it; else 0.
std::size_t counted_bytes(const data_object &obj);

/// Registers the `volume` module: every volume.* function but the two below.
void register_volume_module(stdlib_registry &registry);

/// Registers volume.new and volume.from-list, which make a volume in the app of `ctx`'s state tree
/// (register_intrinsics calls this).
void register_volume_makers(const environment_ptr &env, intrinsics_context *ctx);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_VOLUME_VALUE_H
