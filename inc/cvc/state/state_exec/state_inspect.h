#ifndef CVC_STATE_EXEC_STATE_INSPECT_H
#define CVC_STATE_EXEC_STATE_INSPECT_H

// SDK-8, what the state inspector reads and writes (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
// §7.2, §7.3): a node described as the DSL's (state-info PATH) gives it, and a value written back
// as the node's own type, as (state-set-typed PATH TEXT) writes it. pycvc wraps both
// (pycvc.state_info, pycvc.state_set_typed), so a Python tool reads the same record. The third
// SDK-8 verb, (state-child-names PATH), is state::childNames() read as state-get reads.

#include <cvc/state/state_exec/types.h>
#include <string>
#include <utility>

namespace cvc {
class state;
}

namespace cvc::state_exec {

/// (state-info PATH)'s record for `path` under `root`, read as state-get reads it, through
/// transparent links on every hop: nil when there is no node there, else a dict of
///   path           `path`, normalized
///   name           the node's own name ("" for `root`)
///   value          its value, a string
///   type           its value's type name (valueTypeName(): "std::string" for text, "int",
///                  "double", "bool" ... for a value a native wrote typed; "" when never written)
///   data_type      its data's type name, "" when it holds no data
///   comment        its comment
///   hidden, read_only
///   properties     a dict of its named properties (min, max, unit ...), strings
///   modified       when its value last changed, in seconds since 1970 UTC (0 when never)
///   revision       a count that moves each time its value or data changes (state::revision())
///   children       how many children it has
///   link           the path its last hop links to when that node is a link, else ""
///   link_mode      "transparent" or "opaque" for a link, else ""
///   link_writable  whether a transparent link takes writes through to its target
///   expires        its expiry in seconds since 1970 UTC, nil when it has none
///   expired        whether that time has passed
/// The value, type and children are those of the node a read lands on, a link's target; the link
/// fields are the last hop's own.
value_t state_info(cvc::state &root, const std::string &path);

/// `text` as a value of the C++ type named `type` (a node's valueTypeName()) would store it, for a
/// typed write-back:
///   - an integer type (int, unsigned int, short, int64, uint64 ...) takes an integer within the
///     type's range, stored as its decimal digits;
///   - float and double take a number, stored in its shortest round-trip form;
///   - bool takes true, false, 1 or 0 (any case), stored as 1 or 0, as a native's value<bool>()
///     stores it;
///   - char, signed char and unsigned char take one character;
///   - anything else (std::string, a type with no rule, "") takes `text` as it is.
/// Throws std::invalid_argument naming the type when `text` is not one.
std::string typed_value_text(const std::string &type, const std::string &text);

/// The type name a node's new value takes in the DSL's atomic updates (state-cas, state-swap,
/// state-incr), as cvc::state's type rule: the node's type `old_type` when `text` is already that
/// type's stored form (typed_value_text gives `text` back), else "std::string". So an int counter
/// stays an int after (state-incr), and one bumped by 0.5 becomes text, as every atomic update made
/// it before. A type with no rule keeps its name, as state-set-typed keeps it. A node never written
/// (type "") or holding text takes "std::string". Never throws std::invalid_argument.
std::string atomic_value_type(const std::string &old_type, const std::string &text);

/// A node's text as the DSL value its type name `type` says it is, for (state-ref PATH): a bool
/// type's true/false/1/0 (any case) as a bool, an integer type's digits as an int (one beyond an
/// int's range stays text), a float type's number as a float, and anything else (std::string, a
/// char type, a type with no rule, "") as the text itself. Text that isn't of its type comes back
/// as the text.
value_t typed_value_of(const std::string &type, const std::string &text);

/// (state-ref PATH) under `root`: the node a read of `path` lands on (through transparent links,
/// as state-get reads), its value read as typed_value_of reads it; nil when there is no node
/// there. Text and type are read together (state::valueAndTypeName).
value_t state_ref(cvc::state &root, const std::string &path);

/// The text and type name (state-put PATH V) writes the DSL value `v` as, to a node whose type
/// name is now `node_type` ("" for none). The node keeps its type when `v` is of the same kind and
/// its text fits the type, so a native's declared type survives a DSL write, and a write agrees
/// with the atomic updates' rule (atomic_value_type):
///   - an int fits an integer or a float type; a float, a float type; a bool, a bool type; a
///     one-character string, a char type;
///   - nil (which #f and false read as) is false ("0") in a bool type.
/// Otherwise `v`'s own type: an int is "int", or "int64" beyond an int's range; a float "double"
/// (its shortest round-trip text); a bool "bool" (1 or 0, as a native's value<bool>() stores it);
/// a string "std::string"; nil "" as "std::string" (state-set's text for nil). Any other value
/// (a list, a dict, bytes, a function) throws a dsl_error TypeError: a list or dict goes in with
/// state-set-tree, or whole on the data channel with state-data-set.
std::pair<std::string, std::string> state_put_text(const std::string &node_type, const value_t &v);

/// (state-put PATH V) under `root`: writes `v` as state_put_text says, to the node a write of
/// `path` lands on (through a writable transparent link, as state-set writes), text and type
/// together (state::valueWithType), so a change of type alone is a change. Throws what
/// state_put_text and state_set_typed throw; nothing is written then.
void state_put(cvc::state &root, const std::string &path, const value_t &v);

/// (state-set-typed PATH TEXT [TYPE]) under `root`: writes `text` to the node a write of `path`
/// lands on, as a value of the type the node holds now (typed_value_text), and keeps that type
/// name, where state-set makes it "std::string". With `as_type`, the node takes that type instead
/// (a document seeding an int or a bool). An absent node with no `as_type` is made with `text` as a
/// string, as state-set makes it. Returns the text stored. Throws std::invalid_argument when `text`
/// is not of the type, and cvc::read_only_error when the node is read-only; either way nothing is
/// written.
std::string state_set_typed(cvc::state &root, const std::string &path, const std::string &text,
                            const std::string &as_type = std::string());

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STATE_INSPECT_H
