/**
 * @file data_kind.h
 * @brief The host values the DSL knows by kind: a volume, a mesh and a view of a mesh's array.
 *
 * A data object (types.h) holds a value a host made, behind a boost::any. Two of them are values
 * of the language (volumes and meshes as values, phase V0): a volume, a shared_ptr to a
 * cvc::volume, and a mesh, a shared_ptr to a cvc::geometry, const or not, as a `data:` block, the
 * state tree and the verbs that make meshes park them. `type-of` names them "volume" and "mesh",
 * and they print as `#<volume 64x64x64 float>` and `#<mesh 8 points 12 tris>`. Their kind comes
 * from the payload's type, so it holds whoever made the object. `m["points"]` makes a third, a view
 * of one array of the mesh m: a "mesh-view". Every other host value (a height field, a contour
 * stack, a molecule, a stream) is a "data_object", as before.
 */
#ifndef CVC_STATE_EXEC_DATA_KIND_H
#define CVC_STATE_EXEC_DATA_KIND_H

#include <boost/any.hpp>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <string>

namespace cvc::state_exec {

/// What a data object holds, by its payload's type.
enum class data_kind : std::uint8_t { other, volume, mesh, mesh_view };

/// The payload of a view: the program's mesh, whose writes it shows and makes, and which of its
/// arrays it is of (a cvc::geometry::ARRAY_TYPE).
struct mesh_view {
  data_object_ptr mesh;
  std::uint8_t array = 0;
};

/// The kind of what `obj` holds: a volume (a non-null std::shared_ptr to a cvc::volume, const or
/// not), a mesh (one to a cvc::geometry), a view of one (a mesh_view), else other. A height field
/// is other: it derives from cvc::geometry, but a payload is matched by its exact type.
data_kind kind_of(const data_object &obj);

/// "volume", "mesh" or "mesh-view"; nullptr for other.
const char *kind_name(data_kind kind);

/// The view `obj` holds, or null.
const mesh_view *view_of(const data_object &obj);

/// A view of the array `array` of `mesh`, an object that holds one.
data_object_ptr make_view(data_object_ptr mesh, std::uint8_t array);

/// The value's text, as `print` and `str` write it: `#<volume XxYxZ TYPE>` (TYPE as
/// voxels::voxelTypeStr names it), `#<mesh N points ...>` with each kind of element the mesh has
/// (`12 tris`, `1 quad`), `#<mesh-view NAME N>` for a view of N entries, and `<data_object:TYPE>`
/// for any other, TYPE its type_name. The `#<...>` texts read back as symbols, not as the value.
std::string data_object_text(const data_object &obj);

/// `obj` for a holder that must not share it: a volume or a mesh in a new object, sharing its
/// payload (a program writes to these in place, volume_value.h and mesh_value.h, and the new
/// object's writes copy it first), and a view in one of such a mesh; any other object, read-only by
/// contract, as it is. For whatever gives a value to another thread or keeps one: the state tree,
/// an async call, a message to another group, a guest's handle. A walk over many values gives a
/// view its own copy of the mesh instead (make_view), so that a mesh and its views stay one.
data_object_ptr own_object(const data_object_ptr &obj);

/// The type name to give a payload a host hands to a program (state-data-get): "cvc::volume" or
/// "cvc::geometry", as the verbs that make them name them, else the payload's typeid name.
std::string payload_type_name(const boost::any &payload);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_DATA_KIND_H
