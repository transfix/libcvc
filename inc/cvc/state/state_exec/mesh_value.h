/**
 * @file mesh_value.h
 * @brief Meshes as values a program reads and writes (phase V2).
 *
 * A mesh is a data object (types.h) whose payload is a std::shared_ptr<const cvc::geometry>
 * (data_kind.h). `m["points"]` is a view of one of its arrays, `m["points"][i]` an entry of it (a
 * list, `(x y z)`) and `m["points"][i, 0]` one number of that; `<-` writes each, through the `at`,
 * `set-at` and `incr-at` built-ins, and `m["points"] <- xs` the whole array. The mesh.* functions
 * do the rest.
 *
 * | Array | Entries |
 * |---|---|
 * | `points`, `normals`, `colors` | 3 floats |
 * | `tangents` | 4 floats |
 * | `uvs`, `curvatures` | 2 floats |
 * | `functions` | a float |
 * | `boundary` | a bool |
 * | `lines`, `tris`, `quads`, `tets`, `hexs` | 2, 3, 4, 4, 8 vertices, each a point's index |
 * | `materials` | an int, one a face: the triangles, then the quads |
 *
 * **In place, with copy-on-write**, as a volume (volume_value.h), but an array at a time: the
 * arrays of a cvc::geometry are shared apart, so a write copies the one it changes and no other.
 * A bit of data_object::counted says which arrays were made for the program.
 *
 * **Vertices.** What a program writes never names a point the mesh hasn't got: an entry of
 * `lines`, `tris` and the rest is checked when it is written, and `points` can't get shorter while
 * the mesh has any. What a host made is not checked, here or when it is read.
 */
#ifndef CVC_STATE_EXEC_MESH_VALUE_H
#define CVC_STATE_EXEC_MESH_VALUE_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <optional>
#include <span>
#include <string_view>

namespace cvc::state_exec {

class stdlib_registry;
struct intrinsics_context; // intrinsics.h
struct mesh_view;          // data_kind.h

/// The mesh or the view of one `v` is, or null when it is anything else.
const data_object_ptr *as_mesh(const value_t &v);

/// `m[index...]` of a mesh or a view of one: a view for a mesh's one index, an array's name; else
/// an entry or a number of it. ValueError for no array's name, IndexError out of range, TypeError
/// for anything else that is no index. `who` (a string literal) names the caller in errors, here
/// and below.
value_t mesh_at(const data_object_ptr &m, std::span<const value_t> index, const char *who);

/// `m[index...] <- value`; gives `value`. A float takes an int or a float, a vertex an int that
/// names a point of the mesh: anything else is a ValueError, and nothing is converted. A refused
/// write copies nothing. What a write needs first may be a job (run_data_job): the caller returns
/// what this returns at once.
value_t mesh_set_at(exec_context *ctx, const data_object_ptr &m, std::span<const value_t> index,
                    const value_t &value, const char *who);

/// Adds `delta` to the number at `m[index...]`, as incr-at does; gives the sum, or with `fetch` the
/// value before.
value_t mesh_add_at(exec_context *ctx, const data_object_ptr &m, std::span<const value_t> index,
                    const value_t &delta, const char *who, bool fetch);

/// An array's name ("points"), by its cvc::geometry::ARRAY_TYPE, and back.
const char *mesh_array_name(std::uint8_t array);
std::optional<std::uint8_t> mesh_array_named(std::string_view name);

/// How many entries the array a view is of has.
std::size_t mesh_view_length(const mesh_view &view);

/// What `obj`'s mesh adds to the heap of the program that holds it: the bytes of each array made
/// for a program (data_object::counted), split between the objects and the meshes that share it;
/// else 0.
std::size_t mesh_counted_bytes(const data_object &obj);

/// Registers the `mesh` module: every mesh.* function but the one below.
void register_mesh_module(stdlib_registry &registry);

/// Registers mesh.new, which makes a mesh in the app of `ctx`'s state tree (register_intrinsics
/// calls this).
void register_mesh_makers(const environment_ptr &env, intrinsics_context *ctx);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_MESH_VALUE_H
