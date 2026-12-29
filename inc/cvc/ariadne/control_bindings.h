#ifndef CVC_ARIADNE_CONTROL_BINDINGS_H
#define CVC_ARIADNE_CONTROL_BINDINGS_H

// A control scheme's bindings as a host keeps them in state, and the input leaves they are matched
// with (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.1, N11): what a walker in a room (cvcGL's
// walk_controls) and a player in an arena (arena_player.h) share. The scheme and its resolver are
// controls.h's; what each host does with an action's value is its own.

#include <cvc/ariadne/controls.h>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace cvc {
class app;
namespace ariadne {

// Where a scheme's bindings are kept: an action's keys at `keys` + its id, its gamepad inputs at
// `pad` + its id, each a comma-separated list (keys.h: join_keys, split_keys). Whole paths, with
// their last separator.
struct binding_paths {
  std::string keys, pad;
};

// Give `into`, which runs a scheme of `defaults`' actions, the bindings kept at `at`: a leaf that
// is absent or empty is the default. Cheap enough for every frame: a few reads an action.
void load_bindings(cvc::app &app, const control_scheme &defaults, const binding_paths &at,
                   control_resolver &into);

// `ariadne.input.keys`: a JSON list of the held keys' names, as canonical_key gives them. Anything
// else is none held.
std::set<std::string> held_keys_of(std::string_view json);
// `ariadne.input.pads.<slot>`: a JSON object of a gamepad's inputs that are not zero, by name.
// Anything else is a gamepad at rest.
std::map<std::string, double> pad_inputs_of(std::string_view json);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CONTROL_BINDINGS_H
