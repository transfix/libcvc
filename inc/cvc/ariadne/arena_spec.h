#ifndef CVC_ARIADNE_ARENA_SPEC_H
#define CVC_ARIADNE_ARENA_SPEC_H

// A document's `arena:` block (docs/ARIADNE_SPEC.md section 8, `arena:`;
// docs/roadmap/ARIADNE_CANVAS_CV10.md 6.2, 8.2, 8.3), parsed from the loader's neutral Value: the
// loader reads it for a document and for a mounted one, and a sandboxed application's process
// reads the same block again from the message that carries it. No yaml-cpp.

#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/value.h>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace state_exec {
struct value_tag;
using value_t = value_tag; // types.h's
} // namespace state_exec
namespace ariadne {

// `draw:` which shapes of which canvas the arena's host writes, and the sprite sheet's frames.
struct arena_draw_spec {
  // The canvas's bind, in the document's scope: shapes are at <bind>.shapes.<name>. Empty: nothing
  // is drawn, and only arena.status.* is written.
  std::string bind;
  // The shapes' names; an empty one is not written. `lanes` and `tags` are followed by the lane's
  // number, 1 (the bottom one) to 4.
  std::string balls = "balls", paddles = "paddles", goalie = "goalie", bricks = "bricks";
  std::string lanes = "lane", tags = "tag";
  std::string score = "score", lives = "lives", level = "level", banner = "banner";
  // `frames:` each batch's own, from 0 (design 8.3's sheet).
  struct frame_numbers {
    int brick[6] = {0, 1, 2, 3, 4, 5}; // 1 hit left in two tones, then 2, then 3
    int cracked[2] = {6, 7};           // 1 and 2 hits lost
    int steel = 8, split = 9;
    // Seat 1's; seat n's is n - 1 further. `flash` is the paddle just hit, `rescue` the goalie with
    // a charge, `neutral` a ball nobody touched; `fast` is added to a fast ball's.
    int paddle = 0, flash = 4;
    int goalie = 0, rescue = 4;
    int ball = 0, neutral = 4, fast = 8;
  };
  frame_numbers frames;
};

struct arena_spec {
  // The kernel, the plant and the rules, as arena_world::make takes them: a turn's cosine and sine
  // written to a few decimals are scaled to unit length. Its switches (snapshots, stalls, events)
  // are the host's to set.
  arena_world::options game;
  bool attract = false;   // `start: attract`: bots play until the user's first launch
  std::string levels_key; // `levels: {rows: KEY}`, in the document's scope; else empty
  std::string group;      // `controls: {group:}`: the Controls window's heading; empty: the default
  arena_draw_spec draw;
  // The block as written, less the keys it does not have and any second one of a name: what a
  // sandboxed application's process is sent.
  Value block;
};

// Reads the block into `out`. False when the document runs without an arena: `warnings` then has
// the one reason (an unknown kernel or plant, naming those this build runs; a rate or a rule the
// kernel refuses; a key outside the document's scope, or under one of the runtime's own; a text
// of more than 1024 characters; not a map). A key that is only ignored warns too, and the block
// still counts. Each warning starts "arena: " or "arena.<key>: ".
bool parse_arena_spec(const Value &block, arena_spec &out, std::vector<std::string> &warnings);

// The hand-made levels a spec names, in the state of the document at `scope`: KEY.<n>.rows,
// numbered from 1 or from 0 without a gap, at most 1000, each one text of 8 comma-separated rows
// (at most 1024 characters) or 8 element children. A game is not made before they are ready: they
// go in its rules. Reading them asks for their dataset, so a lazy one (`load: lazy`) loads.
enum class arena_levels {
  none,    // the spec names none: the generator's
  waiting, // not all there yet: a dataset still loading, a list still being written
  ready,   // `out` has them
  refused  // `why` says which and why: a level the kernel refuses, too many, a dataset that failed
};
arena_levels read_arena_levels(cvc::app &app, const std::string &scope, const arena_spec &spec,
                               std::vector<arena::level> &out, std::string *why = nullptr);

// What a sandboxed application's process is sent (sandbox_programs.h): {k: arena, scope, block,
// levels}, an arena_spec's block, its scalars as text, and the levels as rows. A spec that was
// read is short enough for one message. A null block says that the scope has no arena any more:
// {k: arena, scope}.
struct arena_order {
  std::string scope;
  bool play = false; // it has a block
  Value block;
  std::vector<arena::level> levels;
};
state_exec::value_t arena_message(const std::string &scope, const Value *block,
                                  const std::vector<arena::level> &levels);
// False, saying why, when the message is none of ours.
bool read_arena_message(const state_exec::value_t &message, arena_order &out,
                        std::string *why = nullptr);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_ARENA_SPEC_H
