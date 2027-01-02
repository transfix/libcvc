# Ariadne canvas CV10: Tierwall, a co-operative brick-breaker in four lanes (designed 2026-12-25)

*Design, 2026-12-25, at master 62bfc9350. What is built so far is under "As built" in section 15,
phase by phase, with where it differs from the text above it. This design replaces CV10 of the
canvas plan (canvas 1167-1173), an example game that was to be `canvas_sparks.ari`, and keeps
CV10's bar. Section 14 asks Joe fifteen questions, each with options and a recommended answer, (a);
the design is written to the recommended answers and changes with his. Section 13 records what the
design settles itself, and why. Appendix A drafts the `arena:` block's specification text, which
moves into the specification with the code that reads it (BK3b), as canvas 8 explains; appendix B
sketches the example document. The open canvas stack was read at its heads: canvas-cv3 b2e6ec4b9
(#2084), canvas-cv4 5233363db (#2083), canvas-cv5 3b175e23f (#2085) and canvas-cv6 c6e784bc0
(#2086); "(cv4)" and the like before a citation name that branch. Citations: spec N-M is lines N
to M of [ARIADNE_SPEC.md](../ARIADNE_SPEC.md) and spec §N its section; guide N is
[ARIADNE.md](../ARIADNE.md); canvas N is [ARIADNE_CANVAS.md](ARIADNE_CANVAS.md); WORLDS N is
[ARIADNE_WORLDS.md](ARIADNE_WORLDS.md); SH17 N is [ARIADNE_SHELL_SH17.md](ARIADNE_SHELL_SH17.md).
A bare path is in libcvc. Paths and line numbers are at 62bfc9350; implementers re-check each
before editing.*

*Amended 2026-12-25 after the review of CV4 to CV6 and Joe's decision on the focus, which section 14
records as Q16: 3.8, 5.2, 5.4, 5.7, 6.2, 8.5, 8.6, 10.3, items 15 and 20 of section 13, Q16, the
phases' order and BK2 to BK5, sections 16 to 18 and both appendices. SHELL N is
[ARIADNE_SHELL.md](ARIADNE_SHELL.md); SH20 FN is rule FN of
[ARIADNE_SHELL_SH20.md](ARIADNE_SHELL_SH20.md), SH20, the shell's focus design. The amendment's bare
citations are at 62bfc9350, as the rest's; of the files it cites, master 5084da758 differs only in
the spec past line 5305 (spec 6126-6127 is master's 6155-6156), in the guide past line 11608 and in
ARIADNE_CANVAS.md past line 990. Its own (cv6) citations are at 3667be5c4, #2086's head that day,
which writes a front application's picture status (8.5); the rest's stay at c6e784bc0.*

*Settled 2026-12-26: Joe took the recommended answer, (a), for every one of Q1 to Q15 ("Start
CV10, take all (a)") and said to start, so BK1 and BK2 may begin. BK0's exit item, clearing the
name, is done and recorded under BK0.*

## 1. Why

Joe asked for the canvas plan's example game to be a multiplayer one (2026-12-25):

> For the canvas example game, lets do a basic multiplayer version of the "breakout" style game
> arkanoid. For the user input, lean on our controller API so we dont make a new controller for
> user input. Allow the user controls to be changeable like we can for other controllers and lets
> support peripherals like gamepads too. The idea for the game is that it can be up to 4 players
> and each player gets a lane for their paddle. So imagine there are 4 players, they play
> cooperatively and player 1 has a lane above player 2 with players 3 and 4 below them (4 could be
> seen as the goalie or last resort player that can rescue the team). Allow for multiple balls and
> lets generate a couple of levels. Make some basic graphics based on the game principles and we
> can swap in nicer looking assets later. The game should work single player too, in that case
> there is only one lane (where player 4 would be, as we add players their lanes get stacked up
> from the bottom). Multiplayer should lean on the one world idea but since this is 2D it's
> different. Also the game will have its own physics/kinematic rules, not sure if jolt makes sense
> here though maybe it could later if we wanted to add some fun physics to the game for more
> realistic ball movements and things like that, maybe something to scope out

This design makes that game. Its working title is **Tierwall** (Q1): tiers of lanes holding a
wall. **The game is original.** Its name, its art and its levels are its own, and it recreates no
existing game. It is a brick-breaker: it uses the genre's common mechanics (a paddle, a ball,
bricks) and takes nothing else from any one game. This roadmap names existing games only in Joe's
quoted ask above.

- **Players.** Up to four players defend a stack of lanes together. The bottom lane is the
  goalie's, and a player alone plays in the goalie's lane.
- **Rules.** A small native kernel, `bricks@1`, holds them, deterministic to the bit. One World's
  holon steps it on the relay, in each client's prediction and in the single-player host alike.
- **Input.** Input goes through the controller API's resolver with one new scheme, as data.
  Players rebind it in the Controls window and play with keys or a gamepad.
- **Drawing.** The game draws on the canvas from one sprite sheet that can be swapped without code.

| Req | What Joe asked | Where it is met | Asked in |
|---|---|---|---|
| R1 | A brick-breaker, original: its own name, art, levels and look | 1, 3.1, 3.12, 8.4, 9 | Q1 |
| R2 | Input through the existing controller API; no new input controller | 5.1, 5.2, 5.8 | Q6 |
| R3 | Controls changeable as other controllers' are | 5.5 | |
| R4 | Gamepads and other peripherals | 5.6, BK2, BK7 | Q12 |
| R5 | Up to 4, co-operative, a lane each, P1 at the top to P4 (the goalie) at the bottom | 4 | Q2, Q11 |
| R6 | Single player in the bottom lane; lanes stack up from the bottom | 4.2, 6.10 | Q2, Q3 |
| R7 | Several balls at once | 3.4, 7.6 | Q8 |
| R8 | At least two generated levels | 9 | Q14 |
| R9 | Placeholder art from the game's principles, swappable without code changes | 8.3 to 8.5 | |
| R10 | Multiplayer on the one-world model, adapted for 2D | 6 | Q5, Q10 |
| R11 | Its own kinematics; Jolt scoped for later | 7, 11 | Q13 |
| R12 | Replaces CV10 and keeps its bar | 10, 12, BK5 | Q15 |

**What it is for.** CV10 was to prove that a document can run a game on the canvas (canvas
1167-1173). This game proves that and four things CV10 could not:

1. the controller API serving a canvas document;
2. a 2D world under One World;
3. a client predicting shared objects that the server owns;
4. a native kernel that a document names by `name@version`.

**The house rules it follows.**

- **The state tree.** The game's state is plain data owned by an object on the app. The canvas
  draws shape leaves that the app writes; components view what the app put on the tree, and
  nothing loads files of its own or keeps a copy.
- **No singletons.** Each kernel state, resolver, pad, bridge and holon belongs to an app or to a
  holon. Every phase that adds state proves it with two `cvc::app`s, in both orders and on threads
  (canvas 693-699), and passes the allowlist ratchet (`.github/workflows/ci.yml:225-238`).
- **In memory.** The kernel takes and returns data. Levels arrive as state or through the
  existing `json` decoder (guide 5815-5836). The snapshot codec works in memory and has a fuzz
  harness. The sheet's PNG is written by libcvc's encoder (8.4).
- **Every backend.** ImGui and the browser are the bar; terminals load and draw the game (10.6).
- **Every `.ari` passes `ariadne_fmt_test`'s round trip**
  (`src/cvc/tests/ariadne_fmt_test.cpp:93-104, 358-446`): the example uses `|` blocks only, since
  the test refuses folded `>` blocks and quoted texts over several lines (298-319).
- **No name from another game appears in any shipped game file:** the example and server
  documents, the sheet, identifiers and state paths, spec and guide text, the `demos.json` and
  `shell_apps.json` entries, menu and banner text.
- **One PR a phase,** each with its own tests (section 15).

## 2. What exists (checked at 62bfc9350)

| Piece | Where | What the game uses it for |
|---|---|---|
| Control schemes and `control_resolver` | `inc/cvc/ariadne/controls.h:28-72, 74-104, 113-167`; `src/cvc/ariadne/controls.cpp:26-27, 84-111, 141-211, 231-245` | The paddle's bindings, deadzones, key ramp, edges and axis (5.2) |
| `walk_controls`, which owns the only `control_resolver` today (arigl reads it, `src/arigl/main.cpp:1671`) | `src/cvcGL/ariadne/walk_controls.cpp:51-58, 97-98, 131-155, 199-209` | The bindings loader the shared helper takes over (5.1) |
| The Controls window and its pad Change | `inc/cvc/ariadne/keys.h:22-35, 64-92`; `src/cvc/ariadne/app_runtime.cpp:450-529, 533-577`; `inc/cvc/ariadne/app_runtime.h:108-123`; `src/cvc/ariadne/ariadne.cpp:18355-18430` | Rebinding keys and pad inputs; defaults seeded (5.5) |
| Key spellings | `keys.h:96-109` (`join_keys`, `split_keys`, `canonical_key`, `key_matches`) | Matching held keys to bindings |
| Held keys as state | `ariadne.cpp:17795-17854`; spec 970-974 | The resolver's keyboard source (5.4) |
| `SdlGamepad` | `inc/cvc/gl/SdlGamepad.h:3-41`; `src/arigl/main.cpp:2172, 2666-2678` | Pad readings (5.6) |
| The pad hand-off | `AriRuntime::set_gamepad` (`src/cvcGL/ariadne/AriRuntime.cpp:1205-1207`; `inc/cvc/gl/ariadne/AriRuntime.h:166`) to `GlSceneAdapter::set_gamepad` (`AriRuntime.cpp:626-630`) to `local_user` | Where BK2 feeds the pad leaf from |
| The participant intent and its wire | `inc/cvc/ariadne/avatar_sim.h:50-67`; `src/cvc/ariadne/holon_sync.cpp:211-251`; `%.17g` text, 60-67 | `steer` carries the axis, `jump` the launch, `tick` the stamp; no wire change (5.7) |
| `propose_intent` and the stamped queue | `holon_sync.cpp:1613-1620`; `inc/cvc/ariadne/holon_sync.h:553-558`; `inc/cvc/ariadne/holon.h:136, 284-291` | Intents take effect at their tick (6.5) |
| The intent's clamps | `src/cvc/ariadne/holon.cpp:1398-1448` (`finite_intent`, wind, veto) | Why the axis goes in `steer` (5.7) |
| The intent in force | `holon.h:257-258` (`holon::intent`); `holon.cpp:2277-2280, 2325-2328` | The arena's per-tick inputs (6.3) |
| The holon's clock, lead and skew | `holon.h:51-64, 91-128, 532-538`; `holon.cpp:298-301, 2258-2352` | The arena steps on the holon's quanta; clients run a lead ahead (6.3, 6.8) |
| Roster, join, leave, departures | `inc/cvc/ariadne/conference/room_intrinsics.h:95-121, 176-180`; `holon_sync.cpp:636-680`; `src/arisrv/main.cpp:248-253, 1513-1517, 3323-3343` | Control events from the roster (4, 6.4) |
| Ask-and-answer leaves | `holon_sync.h:130-148`; WORLDS 1601-1611 | Seat and pause requests (6.4) |
| The room write gate | `inc/cvc/ariadne/conference/room_write_gate.h:32-51`; `src/cvc/ariadne/conference/room_write_gate.cpp:82-93` | Requests are participant leaves; the room's `arena` section is the relay's |
| World links | `inc/cvc/ariadne/conference/relay_links.h:68-74, 102-117`; `src/arigl/main.cpp:2332-2355`; WORLDS 2791-2840 | The hand-over from alone to a relay (6.11) |
| World identity: generator spec and digest | WORLDS 1827-1835 | Level digests (9.2) |
| `local_user`'s pattern | `inc/cvc/gl/ariadne/local_user.h:1-19, 47, 56-59` | Single player through a room named `local` (6.10) |
| `world_worker` | `inc/cvc/ariadne/world_worker.h:33-82` | The local holon on the frame's thread, wasm included (6.10) |
| `predicted_avatar`'s log | `avatar_sim.h:69-73, 89-112` | The arena client's input log and replay (6.8) |
| `world_clock` and `clock_follower` | `docs/WORLD_CLOCK_API.md:16-55, 166-181`; `inc/cvc/core/clock_follower.h:62-110` | Whole quanta, and `alpha` for drawing (7.1, 8.7) |
| A world's rate | `inc/cvc/core/sim_tick.h:68-85`; WORLDS 1847-1882 | The arena's `hz:` (6.7) |
| Exact math | `src/cvc/CMakeLists.txt:780-796`; `inc/cvc/physics/types.h:38-92`; `inc/cvc/algo/det_math.h:11-27, 47` | Steps that agree bit for bit (7.8) |
| The plant gate | WORLDS 1630-1650; `src/cvc/CMakeLists.txt:3792-3824, 3889-3894`; `src/cvc/tests/CMakeLists.txt:359-360, 4512-4517`; `ci.yml:318-440` | A pinned trace, run natively and as wasm (7.8) |
| The hashed RNG of `lsys` | `inc/cvc/lsys/rng.h:32-45, 57-80, 97-104` (`hash4`, `stream`) | Level generation (9.2) |
| `plant_host`'s choice by name | `docs/PHYSICS_API.md:1029-1050` | The `plant:` seam for a later Jolt mode (11.2) |
| Canvas sprites, `clip`, text, `view:`, the main window | spec 3743-3820; canvas 975-999; `inc/cvc/ariadne/canvas.h:39-51, 203-213`; (cv5) canvas 971-1011; (cv6) canvas 1033-1064 | Drawing (8) |
| The coverage rasterizer | `canvas.h:454-466` (`rasterize_canvas`, RGBA8) | Drawing the placeholder sheet (8.4) |
| PNG in memory | `inc/cvc/image/image_encode.h:14-27` (`encode_png`) | Writing the sheet (8.4) |
| Pictures by `src` and published names | spec 3467-3474; guide 5103-5112; `src/arigl/main.cpp:655` (`--image`) | One sheet, swappable (8.5) |
| `saved:` (SH16) | spec 908-935; guide 7916-7975; `app_runtime.cpp:2303-2315` | Rebindings kept across runs (5.5) |
| Capability tokens | `src/cvc/ariadne/requires.cpp:30-180` | The new `arena` token (6.2) |
| Data decoders and generators | guide 5789, 5815-5848 | Hand-made levels; level previews (9.4, 9.5) |
| Test machinery | `ari test` (guide §13, 12851); goldens (guide §12, 12683); `ariadne_fmt_test`; `relay_pair.py` (`src/arisrv/CMakeLists.txt:380-449`); `cvc_add_fuzzer` (`src/cvc/tests/fuzz/CMakeLists.txt:23-38`) | Each phase's tests |

**What does not exist** (the new pieces, each in the section named):

- **N1** The kernel `bricks@1`, with its level generator, bots and snapshot codec (7, 9). Core,
  GL-free.
- **N2** A `paddle` control scheme, as data, in a second list beside walk, car and boat (5.2).
- **N3** `ariadne.input.pads.<slot>`: held pad readings as state, beside `ariadne.input.keys`,
  with `ariadne.input.pad` as slot 0 (5.4).
- **N4** The arena's bindings in the Controls window, appended and seeded by
  `AppRuntime::add_keys` (5.5).
- **N5** The `arena:` document block and the `arena` capability token (6.2, appendix A).
- **N6** A holon seam for an arena, with seats in place of bodies (6.3).
- **N7** The arena's client role: rollback of the whole arena (6.8).
- **N8** The room's `arena` section: rules, seats, lanes, answers and snapshots (6.4, 6.6).
- **N9** The arena host: the canvas bridge writing shape leaves, intents and the hand-over (6.10,
  6.11, 8.2).
- **N10** Several gamepads on one host (6.12, BK7).
- **N11** A core bindings helper shared by `walk_controls` and the arena host (5.1).
- **N12** A generator for the placeholder sheet (8.4).

**Searched and not found:**

- A 2D swept collision with a time of impact and a normal. `src/cvc/nav/coph_learner.cpp:98-114`
  gives a clearance distance from a motion segment to a shape (`obstacle_clear`, 116, is the yes
  or no), with no time of impact or normal; it is a reference at most.
- A reader of `control_kind` outside `controls.h` and `controls.cpp`; inside, it is only set
  (`controls.cpp:55, 84-104, 110`).
- A caller of `Runtime::post_focus_lost`: `git grep` finds its declaration
  (`inc/cvc/ariadne/ariadne.h:275`), its definition (`ariadne.cpp:18329`) and one test
  (`src/cvc/tests/ariadne_canvas_test.cpp:843`), and no host.
- `ImGuiConfigFlags_NavEnableGamepad` in `src/cvcGL`, `inc/cvc/gl` or `src/arigl`: nothing sets
  it, so Dear ImGui's default (off) holds.
- A call of `getGamepads` or a `gamepadconnected` listener in libcvc's code.
- An include of `cvc/lsys` from any `cvc::ariadne` source.
- Brick-breaker material of any kind in the docs or examples (searched at 02727ef57; the three
  commits since, #2074, #2095 and #2100, add no example).

## 3. The game

### 3.1 Name and look (R1)

**Tierwall** (Q1). The theme is a team holding a line: lanes stacked one above the other, tiers
in front of a wall, with the goalie as the last tier. The look is abstract and flat: masonry-like
bricks whose wear shows their strength, paddles marked by their player's colour and pips, a bright
ball with a dark rim on a dark field.

The title appears only in the example's `meta.name`, its file and directory names
(`canvas_tierwall.ari`, `tierwall/`, `tierwall_server.ari`, `tierwall_sandboxed.ari`,
`arigl_web_tierwall.mjs`) and its gallery and catalog entries. Ids and state paths are `arena_*`
and `arena.*`, so a rename touches only BK4's and BK5's files. BK0 cleared the name on 2026-12-26
(section 15, BK0).

### 3.2 The field

The field is 24 units wide and 32 high, with y pointing up (7.2). From the top down:

1. open space above the bricks, where balls can bounce behind them;
2. the brick grid, 12 columns by 8 rows;
3. open space;
4. the lane band: four lane slots;
5. the floor.

A ball that falls below the floor is lost. The side walls and the ceiling reflect. The field does
not change size with the number of players (Q3 (a); 4.2).

### 3.3 Serve, launch and bounces

- **The serve.** At the start of a level, and after a life is lost, each seated paddle holds
  `serve_balls` balls (1 by default, at most 2) on its top face.
- **Launch is held, not an edge.** A seat holding a ball launches it on any tick its launch input
  is held, aimed by the paddle's current motion (7.5); a seat holding two releases both, turned
  by the split angle either way. The host holds the input true for at least 100 ms after a press
  (5.7), so a tap always reaches the relay.
- **Automatic launch.** A held ball launches by itself after `autolaunch_s` (4 s), so an idle
  player never stalls the team; 0 turns it off.
- **Paddles are one-way** (Q7). A paddle bounces only balls that come down onto its top face; a
  ball rising from a lower lane passes through the paddles above it. A ball the top lane misses
  falls to the next, and so on to the goalie, and a ball any of them returns rises cleanly to the
  bricks.
- **Balls do not collide with each other.**

### 3.4 Balls (R7)

- **Serve.** `serve_balls` for each seated paddle, bots' included (Q8).
- **Split bricks** (3.5) add two balls where they break.
- **Cap.** At most 8 balls are in play; spawns beyond the cap are dropped.
- **Ids.** Each ball has an id from a counter in the state, never reused within a game; balls step
  in id order (7.6).
- **Colour.** A ball is drawn in the colour of the last player whose paddle touched it; a served
  ball starts in its server's colour, and a split ball takes its breaker's.

### 3.5 Bricks

| Kind | Cell | Hits | Notes |
|---|---|---|---|
| Plain | `1`, `2`, `3` | 1, 2 or 3 | Two tones a strength, chosen per cell; cracks show lost hits |
| Steel | `#` | never breaks | Not needed to clear the level |
| Split | `*` | 1 | Breaking it spawns two balls (3.4) |

A brick takes one hit per contact. A hit reflects the ball whether or not the brick breaks.

### 3.6 Score and lives, shared (Q9)

| Event | Points |
|---|---|
| Breaking a plain brick | 10 times its starting hits, times the pass bonus |
| Breaking a split brick | 30, times the pass bonus |
| Clearing a level | 100 times the seats held by players (bots not counted) |
| A goalie save (4.5) | 5 |

- **The pass bonus.** Each ball keeps the set of player seats whose paddles touched it since it
  last broke a brick (a 4-bit mask in the state). A brick's points are multiplied by the number of
  seats in that set, 1 to 4, and the set then starts again from the last toucher. A bot's touch
  adds nothing to the set. Alone, the bonus is always 1.
- **Per-player statistics** (bricks broken, returns, saves) are credited to the last paddle that
  touched the ball and shown in each lane's tag and at game over. Nothing ranks players.
- **Lives** are a shared pool: 3 at the start; one more every 1000 points, up to 5. A life is lost
  when the last ball in flight is lost and no seat holds a ball that launches by itself; with
  automatic launch off, a held ball does not hold off the loss. All of these numbers are rules
  data (7.2).

### 3.7 The end of a level

A level ends when every breakable brick is broken. Balls in flight are removed, a "Level n
cleared" banner shows for 2 s, and the next level is served. Each level starts its ball speed 5%
faster than the one before, up to a cap (7.7). After level 2 the generator keeps making levels
(9.2), so the game goes on until the lives run out. On a client a level's end, a lost life, game
over and a restart show only once a snapshot confirms them (6.8).

### 3.8 Pause (Q10)

- Any player pauses the game for everyone, with `pause` (P or Start, 5.2), and the banner names who
  paused it. Any player resumes it. Resuming counts down 1 s before the balls move again.
- **What a pause stops.** While paused, the tick advances and nothing else changes, except seat
  changes that holds and control events make (4.4). Hold deadlines are absolute ticks and run on.
  Game timers (automatic launch, banners, the rescue, the countdown, the speed-up, the anti-loop
  clock of 3.11) are stored as remaining ticks that do not decrease while paused (7.9).
- A pause is a control event at a tick (6.4, 7.9). Alone, it takes effect at once (6.10).
- A single-player game pauses when its window loses focus or its page is hidden, once the host
  reports it; BK2 makes arigl and arigl-web report it (5.4). Mounted, it also pauses when its
  application loses the focus inside the reader, which it reads from `ariadne.focused` going to 0 in
  its own scope (SH20 F8).

### 3.9 Game over

At zero lives a "Game over" banner shows the team score and each player's statistics for 3 s.
After that, a launch from any player's seat restarts at level 1 with a score of 0, 3 lives and the
same seats. On a relay the relay decides; alone, the local holon does (6.9).

### 3.10 Attract mode and bots

- **Bots.** The kernel's bots (7.9) are pure functions of the state, computed inside the step.
  They launch only by automatic launch, and spend the goalie's rescue when a falling ball passes
  the goalie's line out of its reach.
- **Attract mode** is every seat a bot, behind the title banner, on level 1. It runs locally when
  the document sets `start: attract`, until the first launch press, which restarts at level 1 with
  the user seated; and on a relay once every hold has expired with nobody seated. A join in attract
  mode restarts at level 1, and the bot leaves the joiner's seat.
- **`bots:` seats** are the document's: a bot drives each one for the whole game, and a player is
  never given one. The bench and the tests use `bots: [1, 2, 3, 4]` with `serve_balls: 2`, which
  puts eight balls in play at every serve.
- **Bot seats** get serve balls, but count toward neither the level bonus nor the pass bonus.

### 3.11 Balls that never come back

A ball that touches no paddle and no breakable brick for `unstick_s` (10 s) has its direction
turned by the rules' fixed `unstick_cos` and `unstick_sin` at its next wall or ceiling bounce, and
its clock starts again. This ends loops between the ceiling, the walls and steel that the shallow
limit (7.7) does not catch. Deterministic, and a BK1 test builds such a loop.

### 3.12 What keeps it original (R1)

- **Levels** come from this game's own generator (9.2), which refuses layouts made of full-width
  bands (9.2); no hand-copied layout ships, and BK4 reviews the images of levels 1 and 2 against
  this list.
- **No elements taken from another game:** no named craft or boss, no drifting enemies, no falling
  capsules or pickups to catch, no exit gate. The genre's common pieces (paddle, ball, bricks,
  several balls, unbreakable bricks) are kept.
- **Co-operative stacked one-way lanes** with a goalie and a pass bonus are this game's own idea.
- **Art** is drawn for this game from its principles (8.4), with bricks shaded unevenly within a
  row, never one colour band a row.

## 4. Lanes and players (R5, R6)

### 4.1 Seats and lanes

A **seat** is a player's place in the game: a number from 1 to 4, a colour and one to four pips.
A player keeps the seat's number, colour and pips for as long as they hold it. A **lane** is one of
the four slots in the lane band:

| Lane slot | Paddle line (y) | Role |
|---|---|---|
| top | 7.5 | |
| second | 5.5 | |
| third | 3.5 | |
| bottom | 1.5 | the goalie's lane |

**Lanes go by rank.** The highest-numbered occupied seat plays the bottom lane, the next one the
lane above it, and so on, so the occupied lanes are always the bottom ones, contiguous. The goalie
is whoever plays the bottom lane: the goalie's part (4.5) belongs to the lane, not to the seat.

### 4.2 Filling from the bottom, on a fixed field (Q2, Q3)

Joe's ask holds a tension: the numbering puts P1 at the top and P4 at the bottom, but a lone player
plays "where player 4 would be" and new lanes "get stacked up from the bottom". The design gives
the numbers to seats that fill from 4 down (Q2 (a)):

- **Seats fill 4, 3, 2, 1:** a newcomer takes the highest free number. A lone player is P4, the
  goalie, in the bottom lane; a second player is P3, in the lane above; a third P2; a fourth P1. In
  a full game P1 is at the top and P4 is the goalie, as in Joe's picture.
- **The cost, in so many words:** Joe's player 1 would be the last to join, and the host is always
  the goalie. Q2 (c) is the literal reading of the ask instead: numbers follow join order and each
  newcomer's lane goes in at the bottom.
- **Tags carry names.** Each lane's tag shows the role ("Goalie", "Lane 3") and, in a room, the
  player's display name, which the relay owns as `profile.name` (`room_write_gate.cpp:82-93`).
  Alone, the tag reads "Goalie" with no number.
- **The field does not change size** (Q3 (a)). Alone, the empty lane slots are not drawn: there is
  one lane, as Joe described. In a room, or with a second pad plugged in, free slots draw as faint
  guides, so a joiner sees where lanes appear. A join changes no geometry, which keeps the kernel
  simple and its replay exact.

### 4.3 Re-layout at a safe point

Lanes move only at a **safe point**: the first tick after a seat change with no ball inside the
lane band (y below 8.5), and at most 2 s after the change. Moved paddles keep their x; a moved
paddle is placed on its new line, not swept there, so it catches nothing on the way. Lanes never
move otherwise.

A player who joins mid-level takes the highest free seat at the tick the relay (or the local
holon) picks (6.4). The new lane appears at the next safe point, its paddle at the lane's centre;
its player gets a ball at the next serve, not at once.

### 4.4 A leave mid-game (Q4)

- **The hold.** A leaver's seat is held for `hold_s` (20 s by default, a rule). A bot (7.9) plays
  the lane meanwhile, so the stack keeps its defence; the lane's tag says "holding for <name>". The
  same participant rejoining within the hold gets the seat back. The room's own leave grace (from
  `--leave-grace-s`, the document's `server: leave_grace_s:` or 300 s,
  `src/arisrv/main.cpp:248-253, 1513-1517`; guide 10610-10612) only keeps the subtree, and is
  longer.
- **Today** a rejoin respawns an avatar at a spawn point (`holon_sync.cpp:668-675`); with an arena
  attached, server_pump turns the rejoin into a control event and the kernel gives the seat back
  (6.3).
- **After the hold** the seat is free, and the lanes re-lay at the next safe point (4.3). If the
  goalie's hold ends mid-level, the lane above becomes the bottom lane while balls are in flight,
  within 2 s; a BK1 test covers it.
- **A stalled player** is treated as a leaver: their intent is zeroed and a bot holds the lane
  (6.5).
- **An unplugged pad** sets its player's axis to 0 at once and starts that player's hold (5.6).
- **Nobody seated.** When no seat is held by a player the arena pauses; once every hold has
  expired, attract mode starts (3.10).

### 4.5 The goalie (Q11)

The bottom lane's paddle is the last above the floor. Recommended:

- **Wider:** `goalie_scale` (1.25) times as wide as the others (3.75 units against 3.0).
- **Saves:** a ball the goalie returns after it passed at least one occupied upper lane counts as
  a save, 5 points, shown on the goalie's tag.
- **A rescue charge:** the team earns one every 20 bricks broken, and the bottom lane holds at
  most one. The goalie spends it by holding launch while holding no ball; the floor then bounces
  balls for 2 s. No new action is needed. This is the "rescue the team" Joe described. A press
  meant for a serve that finds no ball spends the charge; Q11 (b) drops the charge if that is
  unwanted.
- **Alone,** the single player is the goalie: saves cannot happen, and the rescue charge works.

### 4.6 Spectators and a full room

A participant who joins when all four seats are taken, or who asks only to watch, watches the
predicted arena with no local inputs, and takes a seat in roster order when one frees. A relay
serves one room (WORLDS 98, 377), so each running game is its own `arisrv` until RM1's lobby
lands (WORLDS 384-386, 820).

## 5. Input (R2, R3, R4)

"Controller" in WORLDS §5 means a physics kernel by `name@version` (WORLDS 277-320). This design
calls the game's rules the **kernel** (`bricks@1`) and keeps "the controller API" for its input
half: control schemes and their bindings, `control_resolver`, the Controls window and
`SdlGamepad`. Whether that reading of Joe's words holds is Q6.

### 5.1 The path, end to end

1. **Held state.** The host writes the held keys as `ariadne.input.keys` in the scope of the
   document that owns the arena (`ariadne.cpp:17795-17854`). BK2 adds the pad readings beside them
   (5.4).
2. **The shared helper (N11).** BK3b moves the camera-free half of `walk_controls` into one core
   helper that both `walk_controls` and the arena host use: loading and seeding bindings from state
   (`walk_controls.cpp:138-145`, with `ari::read_or` and `ari::split_keys`), feeding a
   `control_resolver` its `held_fn` and `pad_fn`, and reading actions. `walk_controls` keeps the
   camera, the Orbit rule and the choice of scheme by driving or not (`walk_controls.cpp:97-98,
   131-133, 152-155`).
3. **The resolver.** The arena host keeps one `control_resolver` per local player. Its `held_fn`
   matches the keys in `ariadne.input.keys` through `canonical_key` and `key_matches`
   (`keys.h:102-109`); its `pad_fn` reads that player's pad slot. A resolver needs nothing else
   (`controls.h:113-167`). The host re-parses the keys list only when its leaf changes.
4. **Actions.** An action's value is the larger of its keys' (ramped) and its pad's
   (`controls.cpp:166-211`); `launch` is read held, `pause` as an edge with `pressed()`
   (`controls.h:144`; `controls.cpp:231-234`).
5. **The axis.** `steer = value(left) - value(right)`, as `drive_axes` writes it
   (`controls.cpp:236-237`), quantized (5.3).
6. **The intent.** The host proposes it through the room, unchanged in shape (5.7).
7. **The kernel** moves the paddle at the axis's share of the paddle's top speed (7.3).

What the arena host adds over the helper is only the mapping from actions to an intent: the axis,
the launch latch, the heartbeat and the focus rule.

### 5.2 The `paddle` scheme

- **Where.** BK2 adds a second list, `game_control_schemes()`, holding `paddle`, beside
  `default_control_schemes()`, which keeps returning walk, car and boat (`controls.cpp:84-104`).
  `default_control_scheme(id)` searches both; today an unknown id gives an empty walk scheme
  (`controls.cpp:106-111`). The split matters: arigl builds a Controls row for every scheme in
  `default_control_schemes()` under each 3D viewer, and titles any scheme other than walk and car
  "Driving a boat" (`src/arigl/main.cpp:788-802`). arigl's rows are therefore unchanged.
- **Its kind.** `control_kind` has `walk` and `drive` (`controls.h:74`), and nothing reads it
  (section 2). BK2 adds a `paddle` enumerator for the record; it changes no behaviour.
- **Defaults** (local player 1; players 2 to 4 have pad defaults only, 13.11):

| Action | Keys | Pad | Notes |
|---|---|---|---|
| `left` | `A`, `Left` | `LeftX-`, `DPadLeft` | stick deadzone 0.15 (`controls.cpp:26`); keys ramp over 0.1 s |
| `right` | `D`, `Right` | `LeftX+`, `DPadRight` | the same |
| `launch` | `Space`, `W`, `Up` | `A` | held; also spends the goalie's rescue (4.5) |
| `pause` | `P` | `Start` | an edge |

- **The ramp** is the existing `control_binding::ramp` (`controls.h:76-90`): a tap nudges, a hold
  reaches full speed.
- **Escape is not bound.** Escape held a second sends the front application back to its window
  (spec 1240-1241; `ariadne.cpp:4303, 8298, 18304`; (cv6) canvas 1051, 1059), which is the case of
  a mounted Tierwall in front, and arigl's mouse look gives the mouse back on Escape
  (`keys.h:43-44`). Sent back, a Tierwall that had the focus on the main view keeps it in its
  windows, which come forward (SH20 F4); its paddle stops, its canvas no longer shown (5.4).

### 5.3 Analogue speed

The paddle's velocity is `axis * paddle_speed` (16 units a second, 7.2); a stick pushed part way
moves it at that share, after `pad_reading`'s deadzone and rescale (`controls.cpp:141-164`). The
host quantizes `steer` to a whole number of 64ths, -64 to 64, before it leaves the host. A value
k/64 is exact in a double and survives the intent's `%.17g` text exactly (`holon_sync.cpp:60-67`),
so the proposal, the client's log and the relay's input are the same bits (7.8). The kernel's
`axis64` is `-64 * steer`, positive to the right.

### 5.4 Where held keys and pad readings come from

- **Keys** come from the existing `ariadne.input.keys`: a JSON list of raw key names, at most 64,
  written when it changes (spec 970-974; `ariadne.cpp:17795-17809`; canvas 785-793).
- **Pads (N3, BK2).** `ariadne.input.pads.<slot>` is a JSON object of the inputs of the pad in
  that slot that are not zero, under `SdlGamepad::input`'s names: buttons 1, triggers 0 to 1,
  sticks -1 to 1 (`SdlGamepad.h:35-37`). `ariadne.input.pad` is slot 0, so BK2's leaf keeps its
  shape when BK7 adds slots 1 to 3. The host feeds the leaves once a frame through a new `Runtime`
  entry beside `post_pad_press` (`ariadne.cpp:18340-18345`), which today serves only the Controls
  window's Change; a pad press outside a Change "is the host's" (`ariadne.cpp:18401-18411`).
  arigl's frame already updates the pad (`src/arigl/main.cpp:2666-2678`) and hands it on through
  `AriRuntime::set_gamepad` (section 2). A leaf is written only when it changes: one write a frame
  while a stick moves.
- **Which scope gets input.** `ariadne.input.keys` is written into the top document's scope always
  (`ariadne.cpp:17850`) and into a mount's only while the mount runs `on_tick:`
  (`ariadne.cpp:17851-17853`; spec 970-974; `ensure_mount_tick`, `ariadne.cpp:5428-5429`). SH20
  narrows a mount's list to the focus: it is written only while the mount's application has the
  focus, holds `delegate.keys` and would take a key-down (no modal prompt but its own shows, and no
  text field outside it has the keyboard), the held list as it gains the focus and `[]` once as it
  loses it; the top document's scope still gets every key (SH20 F7). BK3b writes the keys and the
  pad leaves into every mount that hosts an arena as well, with or without `on_tick:`, by that rule
  and the gate below; the example runs no `on_tick:` for play (8.2). The pad leaves are BK2's, gated
  the same way.
- **Gating.** The arena host reads input only while its document holds `delegate.keys` and has the
  focus, the rule for a fragment's keys (spec 880-884, 961-968), which SH20 gives held keys too
  (above). For the main window's canvas the design adds one more condition of its own: that canvas
  is the one shown ((cv6) canvas 1033-1068). The Runtime writes the pad leaves only into a scope
  that holds the token and has the focus (BK2), and the arena host reads input only while its canvas
  is also shown (BK3b), so a background copy's paddles do not move. The keys reach the top
  document's scope always (`ariadne.cpp:17850`), so this check is what keeps a hidden paddle still.
  With SH20 the focus reads the same for a mount and for the outermost document, `ariadne.focused`
  in the document's own scope (SH20 F8). The token and whether its canvas is shown read differently
  for the two, and the outermost document is never in front: only mounts are planned for the main
  view (`scene_plan_`, (cv6) `ariadne.cpp:4118-4132`).
- **Gating a mount.** It holds `delegate.keys` only when its `requires:` lists it and its slot
  grants it (spec 311-313; SHELL 544), which is why appendix B lists it (6.2); the shell asks the
  user for it because the document lists it (spec 346-350;
  `src/cvc/ariadne/components/shell.ari:574, 579`). The host reads what it holds from
  `Runtime::mounts()` (`MountState::grants`, `inc/cvc/ariadne/ariadne.h:645, 651`). It has the focus
  while `ariadne.focused` reads 1 in its own scope (SH20 F8); before SH20, while the outermost
  document's `ariadne.focus` names its application, `includes.<as>` (SHELL 342-344;
  `ariadne.cpp:13268-13275`). It is in front while `Runtime::front_scope()` is its sub-prefix. That
  accessor has been public since SH6 (`ariadne.h:511-515`; SHELL 328-329), and since CV6 it names a
  front application with a main canvas (`settle_front`, (cv6) `ariadne.cpp:14313-14315`), the one
  the private `Impl::front_canvas()` gives ((cv6) `ariadne.cpp:14279-14289`). BK3b adds no accessor;
  it corrects `front_scope`'s header comment, which still says it needs a scene ((cv6)
  `ariadne.h:511-514`).
  `front_scene()` stays scene-only, and `main_window_shows_scene()` is false whenever the main
  window shows anything but a scene ((cv6) `ariadne.cpp:18214-18218`), so neither serves. A
  `processes: own` copy's arena host runs in the child (10.3), which holds only the mount's subtree
  (`inc/cvc/ariadne/sandbox_replica.h:19`) and no Runtime of the shell's
  (`inc/cvc/ariadne/sandbox_programs.h:14-20`), so it can read none of this but `ariadne.focused`.
  For a mount that hosts an arena, the shell's Runtime therefore applies the whole gate where it
  writes the mount's input: it writes the keys, like the pad leaves, only while the mount passes,
  and `[]` and empty pad leaves once as it stops passing (BK3b test 16; BK5 test 3).
- **Gating the outermost document.** It holds `delegate.keys` alone (spec 6126-6127). It has the
  focus while its `ariadne.focused` reads 1, no application having it (SH20 F8); before SH20, while
  its `ariadne.focus` is empty. Its canvas is shown while `ariadne.main_window.shows` reads
  `canvas`; the leaf reads `front` while an application's canvas or scene is in front instead,
  `color` with no `canvas.bind`, and `none` on a mono terminal ((cv6)
  `ariadne.cpp:13840, 13850-13851, 13871-13879`). Master has no `show: canvas`
  (`inc/cvc/ariadne/main_window.h:22`) and its `front_scope()` names scene applications only, so the
  main window's half of the gate needs CV5 and CV6 (BK3b).
- **Going in front gives the focus (Q16; SH20).** Today it does not: the menu's *Show in the main
  view*, the notice's Allow, a granted request, `(app-view)` and `view: main` only write `front:`
  (`ariadne.cpp:2039-2041, 14200-14210, 14543-14552, 14976-15001`), and the front application gets
  the focus only from a press on the main view that no window takes (`ariadne.cpp:13235-13242`),
  which CV6 keeps for a front canvas ((cv6) canvas 1051-1054). Joe decided that whatever is in front
  gets the input focus, by the rules of traditional window managers, and SH20 makes it so. A
  Tierwall the user puts in front, by its menu's *Show in the main view*, the Allow on the notice,
  or the shell's own `(app-view)`, `front:` write or `view: main`, takes the focus on the main view
  at once, with no click (SH20 F1). One put there by its own request granted without the user
  (`override` `always`, or allowed earlier in the run) takes it only if it had it already, had input
  of its own in the last second, nothing had input since it opened, or the main view had it with
  nothing in front (SH20 F2). Otherwise the focus stays where it was, and the shell marks Tierwall
  for attention (`ariadne.apps.<key>.attention`) until it gets the focus, which a press on the field
  gives it (SH20 F3). Sent back by Escape held, it keeps the focus in its windows (SH20 F4; 5.2).
  When the gate closes, the host proposes a zero intent at once (5.7).
- **Stuck keys.** Before BK2 no host called `Runtime::post_focus_lost()` (section 2), so a key
  released in another window stayed held. BK2 makes arigl call it when SDL reports focus lost, and
  arigl-web when the page becomes hidden; the arena host then proposes a zero intent (5.7). SH20
  makes that call also let go of each application's held keys, each receiving its key-up (SH20 F6).
- **Taps shorter than a frame** never show in the held list (it is written once a frame). At
  60 fps that is a tap under 17 ms, rare on a keyboard; terminals, which post a press and a
  release at once (`src/cvc/ariadne/ftxui_backend.cpp:6495-6511`), are the case it matters for
  (10.6).
- **Keys the UI takes.** A key the UI takes is never the document's own
  (`ariadne.cpp:18313-18326`), so typing in the join panel's fields (6.11) moves no paddle; BK4
  tests it.
- **Keys the host also uses.** `ariadne.input.keys` lists every held key, whoever else reads it, and
  on master the host's camera keys stay live under a window canvas (8.1). SH20 makes arigl's camera
  take keys only while the main view has the focus with no canvas in front (SH20 F7, and SH20's
  sections 5.3 and 5.8), which keeps the camera off a mounted copy's keys, and off a standalone
  arena in a window canvas while that window has the focus. A standalone arena on the main window's
  canvas is the outermost document's, which has the focus on the main view with nothing in front
  (SH20 F0), so there SH20 leaves the camera live: BK3b drops the camera's held keys and keeps them
  dropped while that arena reads input, as when a UI overlay takes the keyboard
  (`inc/cvc/gl/CameraController.h:385-395`). The Controls window marks a row whose keys another
  shown row also binds. A BK3b test presses A: the paddle moves, the camera does not.

### 5.5 Rebinding, as the walk, car and boat are rebound (R3)

arigl's walk, car, boat and pad bindings are host bindings: a `KeyBinding` with `id`, `label`,
`group`, `path`, `pad` and `pad_path` (`keys.h:22-35`), each a Controls-window row with a Change
button for keys and one for the gamepad (`app_runtime.cpp:450-529`; `ariadne.cpp:18355-18430`).
The arena's bindings become rows the same way (N4, BK3b):

- **How they get there.** `AppRuntime::set_host_keys` replaces the host's whole list
  (`app_runtime.cpp:397-400`), so the arena host does not call it. `set_host_walk_controls` only
  stores the walk keys (`app_runtime.h:118-123`; `app_runtime.cpp:407-411`); `AppRuntime::add_keys`
  appends them after the host's keys and seeds them there (`app_runtime.cpp:550-561`). The arena's
  rows are added in `add_keys` the same way, for a document with `arena:`.
- **Seeded after the saved settings are restored.** `add_keys` runs after `restore_settings`
  (`app_runtime.cpp:2032` against 1878), and `read_or_seed` keeps a value already there. The
  arena's defaults are never seeded in `seed_keys` (`app_runtime.cpp:533-548`, called at 1873):
  `restore_settings` skips a kept leaf that is not a `state:` seed and is already non-empty
  (`app_runtime.cpp:2303-2315`; spec 915-916), so a saved rebinding would be lost.
- **Ids** are the arena's, not the title's: `arena_l1_left`, `arena_l1_right`, `arena_l1_launch`,
  `arena_l1_pause`, and so on for local players 2 to 4 (BK7).
- **Paths** are in the document's own scope: `arena.controls.l<n>.keys.<action>` and
  `arena.controls.l<n>.pad.<action>`, mirroring arigl's `<viewer>.controls.<scheme>.<action>` and
  `<viewer>.pad.<scheme>.<action>` (`walk_controls.cpp:51-58`) with the local-player dimension
  today's paths lack.
- **The group** is the `arena: controls: group:` text, by default "<meta.name>, player n", set in
  `KeyBinding::group` (`keys.h:22-35`); arigl's title switch is not involved.
- **Kept across runs.** The document lists `saved: [arena.controls]` (spec 908-935), so rebindings
  survive; a mounted application's `saved:` is kept in its record, up to 256 KiB (spec 932). The
  only top-level `saved:` in the tree today is the shell's (`shell.ari:98`); keeping the paths in
  the document's scope is what lets `saved:` reach them. Host bindings today last only the run, so
  this is one step beyond "like other controllers" (13.10).
- **A sandboxed copy.** The reader's AppRuntime lists rows for each mounted document that has
  `arena:`. A rebinding is written into the mount's subtree as a widget edit, the way the reader
  already edits a sandboxed mount's state (not checked, section 18). A BK5 test rebinds in the
  reader and the sandboxed paddle obeys.
- **Pads per player.** A pad binding names inputs (`A`, `LeftX-`), not a pad. Each local player
  `l<n>` has a pad slot (5.6), and a row's pad Change listens only to that slot's pad.
- **Not exposed:** deadzone, scale, invert and ramp exist in `control_binding`
  (`controls.h:76-90`) with no state key or UI; only keys and pad inputs are rebindable, as for
  every other scheme.

### 5.6 Gamepads and other peripherals (R4)

- **The first pad** works in BK2 through `SdlGamepad`: it opens the first pad plugged in and finds
  one plugged in later within a second (`SdlGamepad.h:3-7, 27-31`), is one per host with no
  process-wide state (`SdlGamepad.h:9-10`), and is absent without `CVC_ENABLE_SDL`.
- **Several pads** for couch play arrive in BK7 (6.12): `SdlGamepad` opens up to four, still per
  host. **Claiming:** the first press on an unassigned pad claims the next free slot and asks for
  a seat. **Release:** unplugging a pad frees its slot, sets that player's axis to 0 at once and
  starts their hold (4.4).
- **The browser.** arigl-web has SDL3 (`docs/CVCGL_WASM.md:179-183`), and arigl's pad update is
  not excluded there (`src/arigl/main.cpp:2666-2678`). No libcvc code calls `getGamepads` (section
  2). BK2 checks a pad by hand in a real browser and records the result in the PR. If SDL3 does not
  deliver it, BK7 reads `navigator.getGamepads` in arigl-web, with a fake pad in
  `arigl_web_tierwall.mjs`.
- **Mouse and touch** are the canvas pointer, which writes `.x` and `.y` in canvas units (canvas
  344-379); they are not the controller API. Q12 (a) adds them in BK7 as a chase target that the
  host turns into the same quantized axis, so the kernel and the wire do not change.
- **ImGui gamepad navigation** stays off: nothing sets `ImGuiConfigFlags_NavEnableGamepad`
  (section 2). The pad drives the game, not the UI.

### 5.7 From actions to an intent

The intent keeps its shape and its nine leaves (`holon_sync.cpp:211-225`):

| Leaf | Holds |
|---|---|
| `intent.steer` | the quantized axis, a share in [-1, 1], positive to the left |
| `intent.jump` | launch, held |
| `intent.tick` | the stamp |
| `move.x`, `move.y`, `move.z`, `yaw`, `throttle`, `brake` | 0, or none |

- **Why `steer`.** The holon clamps `steer` to [-1, 1] and does nothing else to it
  (`holon.cpp:1408-1409`), while it can add wind drift to `move` (`holon.cpp:1417-1435`) and caps
  `move`'s horizontal speed in its veto (`holon.cpp:1437-1448`). "A walker ignores" `steer`
  (`avatar_sim.h:60`), and the arena reads only `steer` and `jump`. No wire change and no new
  intent field are needed.
- **Its sign** is `avatar_intent`'s: positive to the left (`avatar_sim.h:56`), as `drive_axes`
  writes it (`controls.cpp:236-237`). A tool or a vehicle drive reading a paddle intent reads it
  the right way round; the kernel negates it.
- **The launch latch.** The kernel reads launch held (3.3). The host keeps `jump` true for at least
  100 ms after a press before it proposes the release, longer than a room pump at 60 Hz plus
  jitter. The relay reads each participant's newest intent once a pump (`holon_sync.cpp:647-680`)
  and a stamp already queued is not queued again (`holon.h:284-291`), so a press and its release
  inside one pump would otherwise leave only the release.
- **Proposing.** The client proposes with `propose_intent`, which sets the intent for prediction
  from the next tick and writes it stamped `tick+1` (`holon_sync.cpp:1613-1620`), only when it
  changes (`holon_sync.h:553-558`): the launch, the axis reaching 0 and a change of sign go at
  once; other axis changes are rate-limited to 20 Hz, as arigl's `kTurnHz`
  (`src/arigl/main.cpp:960-965`).
- **The heartbeat.** While seated, the host proposes its unchanged intent again every 0.5 s, so
  the relay can tell a still player from a stalled one (6.5).
- **Focus lost, page hidden, or 5.4's gate closed.** The host proposes a zero intent at once: when
  the host's window loses the focus or the page is hidden, and when another application or window
  takes the focus, the copy leaves the front, or an application goes in front of the outermost
  document's canvas. Mounted, it learns that the focus left from `ariadne.focused` going to 0 in its
  own scope (SH20 F8), and its keys go to `[]` then (5.4).
- **The log** holds what was proposed, not the raw axis, so prediction and authority agree.
- **Alone,** the intent is written untimed when it changes and `server_pump` runs without advancing,
  as `local_user` does (`local_user.h:12-15`).
- **Pause and seat requests** are not intents; they are participant request leaves (6.4).

### 5.8 What is not made

No new input controller or input system; no holon avatar kernel `paddle@1` (Q6 (c)); no vehicle
`pose` or `external` entity. The new input pieces are one scheme as data (N2), the held pad leaves
(N3), the arena's Controls rows (N4) and the shared helper that `walk_controls` also uses (N11),
each plugging into the existing resolver, Controls window and gamepad.

## 6. The world (R10)

### 6.1 One world in 2D

What One World says, and what this design keeps:

- **One authoritative simulation per world,** on the relay, on a fixed clock: the holon, at 120 Hz
  by default (WORLDS 940-1007; `sim_tick.h:77`).
- **Intents up, state down.** Controllers are pure steps (WORLDS 279-288); the server owns every
  contact (WORLDS 1116-1117).
- **Local is the same.** The host's world is always a holon, and the local user is a participant
  of it (WORLDS 2288-2302).
- **Clients get derived sections, never source** (WORLDS 142-145), and check a world's identity by
  digest (WORLDS 1827-1835).

What is different in 2D:

- **No Jolt world and no bodies.** The world is a small kinematic arena whose whole state is about
  a kilobyte.
- **Shared objects must be predicted.** Balls are fast, shared and owned by the server. Shown a
  playout delay behind, up to 48 ticks or 400 ms at 120 Hz (`holon.h:111-128`), with entities at
  30 Hz at most (`inc/cvc/ariadne/conference/room_pose_relay.h:93`), they would be misjudged
  against a paddle predicted ahead. So each client predicts the whole arena (6.8).

### 6.2 The `arena:` block and the rules section

**The block** (N5; appendix A) declares the kernel by `name@version` (`kind: bricks@1`), the plant
(`kinematic`; 11.2), the rate, how play starts, the level generator and seed, overrides of the
kernel's rules, the bots, the controls' group text and the drawing targets (8.2). A document that
uses it lists `arena` in `requires:`; `arena` is a new capability token in the table that holds
`gl.scene`, `relay` and their kin (`src/cvc/ariadne/requires.cpp:30-180`), holding wherever the
arena host is built, so an older build refuses the document plainly. A document with both a world
to walk and `arena:` runs the world and warns that the arena is ignored.

**Grant tokens.** The example's `requires:` also lists `delegate.keys`, and `request.main_view` as
optional (appendix B):

- **`delegate.keys`, required.** A mount holds a grant token only when its `requires:` asks for it,
  the defaults `extend.tray` and `extend.settings` apart (spec 311-313; SHELL 544), and the shell
  asks the user only for tokens a `requires:` lists (spec 346-348; `shell.ari:579`), so without it a
  mounted copy never passes 5.4's gate. Required, the entry waits at `asking` until the user
  answers, and a denial refuses it, naming the token (spec 349-350): the copy plays only once
  allowed. Optional, it would open at once with the user in seat 4 and a paddle that cannot move
  (spec 350-352). Alone the document holds it (spec 6126-6127; `grant_missing`, (cv6)
  `src/cvc/ariadne/app_runtime.cpp:1295-1297`). A `load:` asks no one (spec 354), and a `load:` or a
  slot without `grants:` grants only the defaults (spec 296, 341-342), so a document that loads
  Tierwall grants it there, and one that mounts it grants it or asks for it.
- **`request.main_view`, optional.** Only the game's own `(app-request-view "main")`, the join
  panel's *Main view* button (appendix B), needs it (spec 5146; `request_main_view`,
  `ariadne.cpp:2025-2027`). The user's *Show in the main view*, the shell's `(app-view)`, a
  `view: main` and a `front:` the shell writes need no token of the application ((cv6)
  `ariadne.cpp:9448-9456, 15150-15160`; SHELL 337-341), and each gives it the focus (SH20 F1): CV6's
  sandbox test puts a desk with no `requires:` in front that way ((cv6)
  `src/cvc/tests/ariadne_sandbox_canvas_test.cpp:168-186, 437-451`). Required, it would refuse every
  run alone, since alone a document holds no `request.*` token (spec 6126-6127; (cv6)
  `app_runtime.cpp:1340-1348`). Alone the request is `"granted"` and does nothing (spec 5151);
  mounted without the token it is `"refused"`. Granted, it takes the focus on the main view, since
  the press on the button gave it the focus already (SH20 F2, F3).
- **`delegate.pointer` is not listed.** A front canvas's `pick:`, `pointer:` and handlers run in the
  application's scope with no token; only `on_pointer:` needs it ((cv6) canvas 511-513), and the
  example has none.

The name follows WORLDS §5's `name@version` idea (WORLDS 292). That registry, WD4, is unbuilt
(WORLDS 808), so `bricks@1` is a known name checked the way `controller_kernel_known` checks its
own (`src/cvc/ariadne/world_rules.cpp:1347-1350`). An unknown kernel is refused at load with a
warning naming the kernels this build runs, as `check_world_rules` does
(`world_rules.cpp:1393-1436`).

**The rules section.** On a relay the block becomes `conf.rooms.<room>.arena.rules.*`, revisioned
with an epoch and an activation tick like the world-rules sections (WORLDS 209-244). Clients build
their arena from the section, not from the document. A client without the kernel cannot predict:
it draws the relay's snapshots and takes no seat, as §5's negotiation has a client without a
kernel interpolate (WORLDS 314-316).

### 6.3 The holon seam

**Today:** the holon's world seam is `attach_world(SceneWorld*)`, which needs physics and refuses
on a client (`holon.h:297-311`); `world_worker` throws without Jolt or a world
(`world_worker.h:77-80`); every room's holon is built with physics on
(`holon_sync.cpp:406-410`).

The arena is not a `SceneWorld`. BK3a adds a second, narrower seam (N6):
`holon::attach_arena(arena_world*)`. Its rules:

- **Stepping.** `on_step` (`holon.cpp:2258-2352`) gains an arena branch at its top. It must come
  before the physics branch's `if (!_statics.written()) return;` (`holon.cpp:2268-2269`), or the
  relay's physics room holon never steps the arena in a room with no statics. For each tick it
  drains that tick's queued intents, as the physics branch does (`holon.cpp:2277-2280`), takes
  each seated participant's intent in force, and steps the arena with them and the control events
  stamped at that tick. `holon::intent` gives the intent in force "now" (`holon.h:257-258`), which
  within a multi-tick advance is the tick's only because the branch reads it inside the per-tick
  loop after the drain.
- **Seats, not bodies.** With an arena attached, `server_pump` follows the roster as today
  (`holon_sync.cpp:647-680`) but spawns no bodies at `join_spawn` (`holon_sync.cpp:636-645`) and
  writes no poses and no pose-stream entries. It turns roster changes, request leaves and stalls
  into **control events** stamped at the tick it picks (7.9); the kernel alone owns seats, holds,
  re-layout, pause and the bots.
- **Rebuilds.** The host owns the arena, and it outlives the holon: over a rebuild the new holon
  takes it on (`attach_arena`) with its game, at the new holon's tick and rate, every running time
  keeping its seconds (`arena::retime_state`). `carry_participants` and `restore_participants`
  (`holon_sync.h`) carry the participants, as they do without one.
- **Unchanged:** the clock, lead, skew and stamped queue (`holon.h:51-64, 91-128, 284-291,
  532-538`).
- **Physics.** The arena never needs it. The local arena holon is built with physics off, so
  builds without Jolt run it; the relay's room holon keeps its configuration, but its physics
  does not step while an arena is attached (BK3a).
- **Precedent.** The holon already steps a model outside Jolt: humanoid@1 runs MuJoCo and keeps a
  proxy box (WORLDS 2902-2914).

**`arena_world`** (new, core, `inc/cvc/ariadne/arena_world.h`) owns one kernel state for one holon,
the kernel chosen by `name@version` and the plant by name, so the holon knows nothing of bricks.
It has two roles: the **server role** steps the authoritative state, writes the snapshot every
snapshot tick and writes the seats, lanes and answers from the kernel state; the **client role**
keeps the newest snapshot and an input log and predicts the arena at the client's lead tick (6.8).

### 6.4 Rooms and seats

Seats are new (N8). The pattern is the ask-and-answer leaves already used for driving
(`holon_sync.h:130-148`; WORLDS 1601-1611). A participant writes only its own subtree, except the
relay's nine keys there (pose, device, energy, driving, drive_status, archetype_status,
profile.name, net.relay and streams.<kind>.ready; `room_write_gate.cpp:82-93`), on paths of at
most 16 segments and 512 bytes (`room_write_gate.h:45-46`); everything else is the relay's
(`room_write_gate.h:47-48`). Answers sit in the relay's `arena` section, so the gate needs no new
relay key.

| Leaf | Writer | Meaning |
|---|---|---|
| `participants.<pid>.arena.seat` | the participant | `"<seq>:play"` or `"<seq>:watch"` |
| `participants.<pid>.arena.pause` | the participant | `"<seq>:on"` or `"<seq>:off"` |
| `arena.seats.s1` to `s4` | the relay | the pid seated, `bot`, `held:<pid>:<tick>`, or empty |
| `arena.lanes` | the relay | the seat in each lane slot, bottom first, such as `"4,3"` |
| `arena.answers.<pid>` | the relay | `"<seq>:s<n>"`, `"<seq>:watch"`, `"<seq>:full"` or `"<seq>:refused"` |

- **Answers** come once, from the kernel state at the event's tick, and the change enters the next
  snapshot.
- **Ties.** Two requests in one pump are stamped in roster order, which is pid order
  (`room_intrinsics.h:176-180`).
- **Departures.** When a connection ends, arisrv calls `room_leave` and zeroes the leaver's
  intent (`src/arisrv/main.cpp:3323-3343`); server_pump stamps a leave event, and the kernel holds
  the seat with a bot until the hold ends (4.4).
- **Locally,** the same leaves live on the local room, so the single-player path runs the same
  code.

### 6.5 Intents up

The path is 5.7's: participant intent leaves, stamped, queued at their tick by `queue_intent`, or
applied at once when late or more than 240 ticks ahead (`holon.h:136, 284-291`); untimed intents
go through `set_intent` (`holon_sync.cpp:656-667`). Each proposal is 9 leaves, at most 20 a second
for analogue changes, plus edges and the 2 a second heartbeat.

**A stalled player.** A client can stall and keep its connection (a background browser tab whose
frames are throttled, a long collection, a debugger), which leaves its last intent in force,
perhaps a full axis with launch held. When a seated participant's stamps have not advanced for
`stall_s` (2 s, a rule), server_pump stamps a stall event: the kernel zeroes that seat's input and
holds the seat with a bot, as for a leave (4.4). A proposal from the same pid within the hold is a
rejoin and takes the seat back.

### 6.6 State down

The relay writes `conf.rooms.<room>.arena.snap` every snapshot tick, the leaves one after another
in this order:

| Leaf | Holds |
|---|---|
| `epoch` | the relay's run (`section_epoch`), so that a `rev` from another run is told apart |
| `tick` | the tick T the snapshot is of |
| `dyn` | the encoded dynamic state at T: paddles, balls (with touch masks and colours), score, lives, level, phase, timers, seats, holds and lanes, each seat's input in force, each seat's last applied intent stamp, and the last 16 control events applied |
| `bricks` | each cell a nibble, with T |
| `rev` | a change counter, written last; writes reach clients in order, so a client watches `rev` (guide 10607-10609) |

- **The period** is `round(hz / 30)` ticks, 30 Hz at every allowed rate (6.7).
- **Bricks** are written only on snapshot ticks, after `dyn` and before `rev`. A
  client restores a snapshot only when the ticks in `dyn` and `bricks` are equal, so it never
  pairs states the relay never had.
- **The codec** (`arena_codec.cpp`, N1) works in memory; doubles travel as the 16 hex digits of
  their bits, fixed width and exact. Its decoder has a fuzz harness, since bytes from the relay
  reach it.
- **Size.** About 1 KB of `dyn` with 8 balls and 4 paddles, about 30 KB a second a client
  (estimated).
- **The carrier's risk.** arisrv writes poses to the tree only once a second and carries live
  poses on the pose stream (`src/arisrv/main.cpp:1948-1956`), so 30 Hz tree writes are new load
  on the tree path. BK6 measures them. If the tree cannot hold 30 Hz, the fallback, in order:
  snapshots at 15 Hz (prediction absorbs the wider gap), then a snapshot kind on the fast lane,
  which already carries acknowledged pose snapshots
  (`inc/cvc/ariadne/conference/room_lane.h:14-22`) and would be a wire addition designed then.
- **Why not the pose stream or a published namespace now.** The pose stream's entities are
  vehicles (`room_entities.h:50-133`). A server document's `publish:` namespace needs a server
  document and `--bind-writes on` (`docs/ARIADNE_SCRIPTING_HOSTS.md:1131-1176`). A relay-owned
  room section needs neither, and the holon's own sync already lives in the room tree.

### 6.7 Rates

The arena steps at the holon's rate. A world's rate may be any whole number from 10 to 240 Hz
(`sim_tick.h:68-85`; WORLDS 1850-1851), but the arena's `hz:` is one of 60, 120 (the default) or
240, each pinned in the gate (7.8): at 10 Hz a ball moves 2 units a step, and the gate covers only
what it runs. On a relay, `arisrv --sim-hz` or the server document sets the room's rate (WORLDS
1861-1864); a rate outside the three refuses the arena with a warning. The rate is published at
`conf.rooms.<room>.clock.hz` for clients to rebuild at (WORLDS 1865-1874), and the holon's windows
keep their times at the new rate (WORLDS 1858-1860). The room pumps at 60 Hz (WORLDS 1875-1879;
`src/arisrv/main.cpp:1968-1969`); snapshots go down at 30 Hz; intents go up at 20 Hz or less,
plus edges and the heartbeat.

**Every timing is in seconds** in the rules (`autolaunch_s`, `hold_s`, `stall_s`, `unstick_s`,
the countdown, banners, the rescue, easing) and is turned into whole ticks once, when the rules
are built.

### 6.8 Prediction: the own paddle and the whole arena

1. **The lead.** The client's arena runs at its lead tick N, ahead of the relay
   (`holon.h:91-110, 532-538`).
2. **Its own inputs** are logged by tick, up to 2400, as `predicted_avatar` does
   (`avatar_sim.h:89-112`, `kMaxLog` at 111).
3. **Peers' inputs** are in the room tree with their stamps (`read_intent`,
   `holon_sync.cpp:227-251`); each applies at its stamp, and past the newest the last value is
   held. Bots are computed inside the step, so they are predicted exactly.
4. **A new snapshot at tick T.** The client compares its predicted hash at T, kept in a ring by
   tick, with the snapshot's. Equal: nothing happens. Not equal: it restores the snapshot and
   replays T+1 to N with the seats' inputs in force at T and the snapshot's control events
   applied; its own proposals whose stamp is newer than the stamp the relay acknowledged for its
   seat are re-applied at max(stamp, T+1), and peers' as in step 3. The relay may apply a late
   intent after its stamp (`holon.h:284-291`), which is why the acknowledged stamp, not T, decides.
   A replay is about (round trip / quantum) + 4 steps of a few balls.
5. **Drawing.** The own paddle is drawn from the predicted state, so input shows on the next
   frame, and snaps on a correction, since the user's hand is its truth. Balls and peers' paddles
   ease toward a corrected position over 0.05 s; easing changes the drawing, never the simulation.
6. **Phase changes wait.** A predicted brick break or lost ball shows at once and is undone if the
   snapshot disagrees. A level's end, a lost life, game over and a restart show only once a
   snapshot confirms them; the last brick's break is still drawn at once.
7. **Agreement.** With steps that agree bit for bit (7.8), a correct prediction reconciles for
   free, the property `avatar_sim` was built for (`avatar_sim.h:69-73`). A misprediction happens
   only when a peer's input or a control event arrived late.

### 6.9 Authority over balls and bricks

The relay decides every brick hit, ball loss, score, life, seat, pause and level change ("A client
NEVER writes another avatar's pose", `holon.h:66-71`; WORLDS 1116-1117). Clients write only their
intents and requests, and the write gate enforces it. Alone, the local holon decides, in the same
code.

### 6.10 The single-player path

Local is the same (WORLDS 2288-2302):

- **The local holon.** The app owns a server-role holon, physics off, with the arena attached.
  `world_worker` runs it on the frame's thread, single-threaded in wasm (`world_worker.h:33-56`);
  BK3a adds an arena constructor beside the `SceneWorld` ones, one of which throws today without
  Jolt (`world_worker.h:77-82`).
- **Where the host lives.** AriRuntime starts a local holon only for a realized scene with a world
  and a physics binding (`AriRuntime.cpp:547-551`). The arena host lives in core next to AppRuntime
  instead, so `ari`, arigl and arigl-web share it; cvcGL adds only the pad.
- **The user's seat.** The user is participant `"you"` in a room named `local` on the host's own
  app, as `local_user` does (`local_user.h:1-19, 47, 56-59`; `AriRuntime.cpp:603-606`), and takes
  seat 4 by the fill rule, unless the document sets `start: attract` (3.10).
- **Inputs** are written untimed when they change, then `server_pump` runs without advancing
  (`local_user.h:12-15`). No prediction: the display interpolates the authoritative state with
  `alpha` (8.7). No network code runs.

### 6.11 From alone to together, and back

- **Joining.** The document joins a relay with a world link,
  `(relay-open ENDPOINT {room: R, world: #t})` (guide 11371, 11427-11450). Only a world link
  moves the user, and ordinary links never do (WORLDS 2793-2795); a `relay:` block starts an
  ordinary session (WORLDS 2799) and is not a way to join.
- **Who hands over.** `world: #t` hands the link to the host's `world_link_host` (join, status,
  leave; `relay_links.h:102-117`), and a host with none refuses it (WORLDS 2825-2826). Today only
  arigl provides one, for a user who walks the document's world alone (`local_walker`; WORLDS
  2832; `src/arigl/main.cpp:2332-2355`). BK6 makes the arena host provide one for documents with
  `arena:` in `ari`, arigl and arigl-web; in arigl it is installed in place of the walking user's
  when the document has `arena:` and no world to walk.
- **What joining does.** The local arena pauses, the client arena takes over and sends a seat
  request. The relay's game, its score and level replace the local ones on screen; the local game
  is kept, paused and unchanged.
- **Leaving.** `relay-close` on the link's handle (guide 11372), the document loading again, or
  the link ending returns the user to the paused local game, which resumes unchanged.
- **Losing the link.** As 18.11 settled: dialling again within the link's grace, 20 s
  (`kWorldGraceS`, WORLDS 2838-2839), keeps the relay game; past it the link counts as closed
  (WORLDS 2814-2815) and the user returns to the local game.
- **The join panel.** The example has a small window with endpoint and room fields bound to state
  and Join and Leave buttons calling `relay-open` (with `world: #t`) and `relay-close` (BK4). Its
  header comment and the guide give the hosting command.
- **Hosting.** The relay runs a small server document, `tierwall_server.ari`, with
  `arisrv --doc`, a headless AppRuntime (guide §9.7, 10545). Its `arena:` block becomes the room's
  arena as a server document's world becomes the room's world (`src/arisrv/main.cpp:2385-2393`).
  It requires `relay`, which holds only there (guide 10555, 10590; `requires.cpp:163-165`), and
  not `canvas`.

### 6.12 Several players on one machine (Q5)

Locally (BK7), the local holon takes up to four local participants (`"you"`, `"you2"` and so on),
each with its own seat, binding set and pad slot (5.6). Today `local_user` is one user
(`AriRuntime.cpp:603-606`). A physics client holon steps only the first local participant
(`holon.cpp:2290-2293`; room holons are physics, `holon_sync.cpp:406-410`), while the kinematic
branch predicts each local participant (`holon.cpp:2333-2348`); the arena branch of 6.3 steps the
whole arena with every local seat's input, so neither limit applies to it. Over a relay, couch play
is out of scope: one connection is one node id and so one participant (`room_intrinsics.h:95-98`),
and several seats behind one connection would need a wire change this design does not make.

## 7. Kinematics (R11)

### 7.1 A fixed step

The kernel steps in whole quanta of the holon's clock, which the holon owns by value
(`holon.h:51-64`); there is never a variable `dt`. The frame clock is wall time
(`ariadne.cpp:17830`) and ticks coalesce (`ariadne.cpp:17856-17872`), so an integrator on it would
depend on the frame rate and the relay and its clients would part. Pacing decides when steps run,
never which steps run (`docs/WORLD_CLOCK_API.md:166-181`).

### 7.2 Units and geometry

Defaults; the rules section can override any of them, and they are carried with the rules as
numbers, never computed from wall time or trigonometry.

| Thing | Value |
|---|---|
| Field | 24 wide, 32 high, y up; walls at x = 0 and 24; ceiling at y = 32 |
| Floor | a ball whose centre is below y = -r is lost |
| Brick cell (`brick_w`, `brick_h`) | 2.0 x 0.75, a 12 x 8 grid from y = 22 to 28 |
| Lane lines | 7.5, 5.5, 3.5 and 1.5 (bottom) |
| Paddles (`paddle_w`, `goalie_scale`) | 3.0 wide, the goalie 1.25 times that; 0.4 thick; top face on the lane line |
| Ball radius (`ball_r`) | 0.25 |
| Ball speed | start 11, minimum 9, maximum 20 units a second |
| Paddle speed | 16 units a second |
| `angle_k` | 1.7320508075688772 (tan 60°, the steepest bounce) |
| `min_vy_share` | 0.25881904510252074 (sin 15°, the shallowest flight) |
| `split_cos`, `split_sin` | 0.93969262078590843, 0.34202014332566871 (20°) |
| `unstick_cos`, `unstick_sin` | 0.96592582628906831, 0.25881904510252074 (15°) |
| English e | 0.25 |
| Hits a step K | at most 4 for each ball |
| `serve_balls` | 1 |
| `autolaunch_s`, `hold_s`, `stall_s`, `unstick_s` | 4, 20, 2, 10 |

At 20 units a second a ball moves 0.333 a step at 60 Hz and 0.083 at 240 Hz; the sweep does not
rely on either (7.4).

### 7.3 Paddles

`x(t+1) = clamp(x(t) + axis * paddle_speed * dt, hw, 24 - hw)`, where `axis` is `axis64 / 64`,
`hw` is half the width and `dt` the quantum. The lane clamp is the kernel's. The paddle's velocity
for english is its actual displacement over `dt`, so it is 0 against a wall. No acceleration: the
key ramp supplies the feel.

### 7.4 Swept collision

For each ball, in id order, with the step's remaining time τ = dt:

1. **Candidates** within reach of the segment from p to p + vτ, grown by r: the walls and the
   ceiling; the brick cells the grown segment crosses, found by a grid walk (DDA); each occupied
   paddle, swept in its own frame (the ball's velocity relative to the paddle, from the paddle's
   start-of-step position to its end-of-step position on its line).
2. **Time of impact.** For each candidate, the earliest t in [0, 1] at which the ball's centre
   meets the box grown by r: four face slabs and four corner circles. The normal is the face's, or
   (hit point - corner) / r at a corner.
3. **Seams.** A brick's corner is rounded only where both neighbouring cells sharing it are empty,
   so a ball meeting two adjacent bricks at their seam reflects off one flat face rather than
   catching a phantom corner.
4. **Approach only.** A candidate counts only when the ball moves into its surface (v·n < 0), so
   a ball leaving a surface it just hit never meets it again in the same step.
5. **Ties.** A smaller t wins; at equal t, the kind decides (wall, steel, brick, paddle), then the
   id. The order is total.
6. **Paddles accept only from above** (Q7): a normal pointing up and the ball moving down relative
   to the paddle; otherwise the ball passes.
7. **Response.** Move the ball to t. A wall, steel or brick reflects v about n (`v - 2(v·n)n`), and
   the brick loses a hit; a paddle sets the direction by 7.5. Apply the speed rules (7.7) and the
   anti-loop rule (3.11), record an event, continue with τ(1 - t).
8. **Limit.** After K hits in one step the ball stops for the rest of that step, the same on every
   side; a counter records it, and the tests assert it stays 0 in normal play at each allowed
   rate.
9. **Loss.** A ball below the floor is lost; with the goalie's rescue active, the floor reflects.

An overlap test misses a brick once a step's travel exceeds its thickness plus 2r, and handles
corner pockets and several hits a step badly; the sweep costs little more (reasoning, not a
measurement).

### 7.5 Angle control and english

- **Offset.** `u = clamp((ball_x - paddle_x) / (hw + r), -1, 1)`.
- **Direction.** `d = normalize((u * angle_k, 1))`; english `d.x += e * paddle_vx / s`, normalized
  again, where s is the ball's speed; the shallow limit (7.7) applies; then `v = s * d`.
- **Launch** uses the same formula with `u = axis / 2`, so a player aims a serve by moving.
- **No trigonometry in the step.** Only +, -, x, / and sqrt run, all correctly rounded in IEEE
  (`det_math.h:11-27`); `std::sin` and `std::cos` differ by an ULP between libms. Angles are rules
  numbers (7.2). If a later rules version takes angles in degrees, it converts them with
  `cvc::algo::det::sincos` (`det_math.h:47`) when the rules are built, never in the step.

### 7.6 Several balls

A fixed array of up to 8, stepped in id order. When two balls reach a brick in one step, the lower
id hits first; if that breaks it, the second finds the cell empty and passes, as the physics
facade sorts contacts so threads never reorder them (`inc/cvc/physics/world.h:438-440`). A broken
split brick adds two balls at its centre, the breaking ball's direction turned by 20° either way
with the rules' `split_cos` and `split_sin`, with the next ids.

### 7.7 Speed rules

After every bounce: clamp the speed to [minimum, maximum]; enforce `|vy| >= min_vy_share * s`
(when it fails, `vy = sign(vy) * min_vy_share * s` and `vx = sign(vx) * sqrt(s*s - vy*vy)`),
without which a nearly level ball bounces between the walls for ever, worse with stacked lanes;
each ball gains 2% for every 10 bricks it hits, up to the maximum, reset at the serve; each level
starts 5% faster than the last, capped at 80% of the maximum.

### 7.8 Determinism

- **Arithmetic.** Doubles, on libcvc's precedent: +, -, x, / and sqrt only; no FMA contraction,
  the kernel's sources on the exact-math list (`src/cvc/CMakeLists.txt:780-796`).
- **Vectors.** `physics::vec3` with z = 0, whose inline arithmetic rounds each product itself
  (`inc/cvc/physics/types.h:38-92`).
- **Randomness.** None in the step. The generator uses `lsys`'s `hash4`, a pure function of four
  integers (`rng.h:32-45, 97-104`).
- **Inputs** are integers (64ths of the axis, booleans, control events); bots are pure functions
  of the state.
- **The gate.** `arena_gate_test` follows `plant_gate_test` (WORLDS 1630-1650): four bots plus a
  recorded input script for one seat, with joins, a leave, a stall and a pause in it, two levels,
  hashed every step against pinned hashes never re-baselined for a platform, at 60, 120 and
  240 Hz; a copy decoded from a snapshot mid-run must step to the same hashes. It is a plain
  `main()`, as `plant_gate_test` is, since googletest has no wasm build
  (`src/cvc/CMakeLists.txt:3792-3796`).
  *As built, the hashes are pinned as a chain every 120 ticks (15, BK1's as-built note).*
- **Its wiring in CI.** The physics-wasm job builds a physics-only libcvc with
  `-DCVC_BUILD_TESTS=OFF -DCVC_BUILD_PHYSICS_REPLAY=ON` (`ci.yml:408-416`), builds only the named
  targets (`--target physics_replay_test plant_gate_test`, `ci.yml:420`) and runs each by name
  under node (`ci.yml:431, 433-440`). So BK1 adds `arena_gate_test` with `add_executable` and
  `cvc_setup_physics_replay` in that block of `src/cvc/CMakeLists.txt` (3889-3894) and beside
  `plant_gate_test` in `src/cvc/tests/CMakeLists.txt` (359-360, 4512-4517), adds its target to
  `ci.yml:420`'s list and a `node build-wasm/bin/arena_gate_test.js` step after 433-440, and adds
  the kernel's paths to the job's filter (`ci.yml:348-372`). `ci.yml` is CRLF and stays so.
- **Why the bar is the gate, not a tolerance.** Before the vehicle models used `det::` and builds
  without FMA, wasm and MSVC differed in the last bits; afterwards kinematic and Jolt were exact
  (WORLDS 1642-1650). Here one ULP can turn a hit into a miss.
- **Not copied:** the avatar drive's `std::cos` and `std::sin` (`avatar_physics.cpp:42-44, 452`),
  which a 5 cm reconcile tolerance hides for avatars (`holon.h:84`).
- **Not in the document language:** its `math.sin` and `math.cos` call libm, and `math.random`
  uses a distribution whose algorithm the standard does not fix
  (`src/cvc/state/state_exec/stdlib.cpp:1639-1662, 1706-1715`).

### 7.9 The kernel's interface

A sketch; new code in `inc/cvc/ariadne/arena.h`, core, GL-free, standard library only.

```cpp
namespace cvc::ariadne::arena {
struct rules;        // field, sizes, speeds, angle_k, min_vy_share, split and unstick constants,
                     // lives, serve_balls, bots, the generator spec and seed (7.2, 9); timings
                     // in seconds turned into ticks once, here, at the rate
struct level;        // the brick grid, cols x rows cells, and its SHA-256 digest
enum class seat_mode : std::uint8_t { empty, player, bot, held };  // held: a bot until a tick
struct player_input {    // what a participant's intent becomes
  std::uint8_t player;   // the small integer the state maps to the pid
  std::int8_t axis64;    // -64..64, positive to the right (5.3)
  bool launch;           // held
};
struct control_event {   // stamped at a tick by server_pump, or by the local holon
  enum class kind : std::uint8_t { join, watch, leave, stall, pause, resume } k;
  std::uint8_t player;   // join and watch carry a pid the state then maps
};
struct inputs {
  std::uint64_t tick;
  std::vector<player_input> players;   // in force at this tick, by player
  std::vector<control_event> events;   // applied before the step, in order
};
struct state;        // plain data: tick, phase, level, cells, balls (ids, touch masks), paddles,
                     // the player table, seats, holds (absolute ticks), lanes, score, lives,
                     // charges, game timers (remaining ticks), counters, last stamps; no pointers
struct events;       // bricks hit and broken, balls lost, saves, rescues, phase changes
void step(const rules &, state &, const inputs &, events &);  // bots computed inside
std::uint64_t hash(const state &);
level generate_level(const rules &, std::uint32_t index);
std::string encode(const state &);                              // the snapshot (6.6)
bool decode(std::string_view, state &, std::string *why);       // fuzzed
}
```

- **Who owns what.** The kernel is the only owner of seats, holds, lanes, re-layout, pause and
  the bots. server_pump only turns roster changes, request leaves and stalls into events; the
  relay's `arena.seats.*`, `arena.lanes` and `arena.answers.*` are written from the kernel state.
  A restart is the kernel's own: a launch after game over, or the first join in attract mode.
- **Timers.** Hold deadlines are absolute ticks and run on while paused. Automatic launch, banners,
  the rescue, the resume countdown, the speed-up and the anti-loop clock are remaining ticks,
  which do not decrease while paused (3.8).
- **Bots.** A bot's input is computed in the step from the state: the target is the x where the
  soonest ball coming down to its lane meets its line, side walls folded in by reflection; the
  axis is `clamp((target - x) * gain, -1, 1)` quantized to 64ths.
  *As built, the bots aim each return at a column instead (15, BK1's as-built note).*
- **The plant.** `plant: kinematic` selects this step, keeping the shape of
  `plant_host.use(sim, "kinematic" | "humvee")` (`docs/PHYSICS_API.md:1029-1050`), so a Jolt
  plant can be chosen by name later (11.2).
- **Cost.** By estimate a step with 8 balls, 96 bricks and 4 paddles is a few microseconds and a
  16-step replay well under 0.1 ms; `arena_bench` measures both.

## 8. Drawing (R9)

### 8.1 The canvas

The example fills the window with `main_window: show: canvas`, whose leaves are `bind`, `view`,
`fit` and `y_up` ((cv5) canvas 971-1011): `y_up: true`, `view` the field `0, 0, 24, 32`, `fit`
keeping the aspect. Until CV5 merges, the same display list is drawn in a window's `canvas:`
widget (spec 3743-3820), on master as CV2; switching is one block. A sandboxed copy over the whole
window needs CV6 ((cv6) canvas 1033-1064).

### 8.2 Who writes which leaf

The document seeds every shape's look in `state:`: `src`, `clip`, `sheet`, `sampling`, `z`,
colours and text styles, for the shapes `bg`, `lane1` to `lane4`, `bricks`, `balls`, `paddles`,
`goalie`, `tag1` to `tag4`, `score`, `lives`, `level` and `banner`. The arena host (N9) writes only
geometry, sizes and text, into the leaves the `arena: draw:` block names:

| Leaf | Written |
|---|---|
| `balls.at` | each frame a ball moves; one string (`x,y,x,y,...`) |
| `balls.frames` | when a ball's last toucher or speed band changes |
| `paddles.at` (the upper lanes), `goalie.at` (the bottom lane) | each frame a paddle moves |
| `paddles.frames`, `paddles.alphas`, `goalie.frames` | on a seat change, a hold, a hit flash or the rescue |
| `bricks.at` | once a level |
| `bricks.frames`, `bricks.alphas` | when a brick changes; alpha 0 hides a broken brick |
| `<batch>.w`, `<batch>.h` | at a level's start, from the rules, for the four batches |
| `lane<n>.visible`, `tag<n>.text` | on a seat change or a re-layout |
| `score.text`, `lives.text`, `level.text`, `banner.text` | when they change |
| `arena.status.*` | when they change: seats, score, lives, level, phase and the level digest, plain leaves for tests and windows |

A sprites batch is moved by one write to `at`, and a shorter `frames` or `alphas` list repeats its
last entry (canvas 975-991; `canvas.h:211-213`). ImGui skips an instance at alpha 0
((cv4) `src/cvcGL/ariadne/canvas_imgui.cpp:636-637`). Unchanged frames write nothing; a paused
game writes nothing. Sizes are written by the host from the rules, so an overridden `paddle_w` is
drawn at the kernel's width. The document runs no `on_tick:` for play, so the frame does not depend
on the language's speed.

### 8.3 One sprite sheet, a band per batch

One PNG, `examples/ariadne/documents/tierwall/sheet.png`, 512 x 256, in bands. Each batch takes its
band with `clip` and divides it with `sheet`, so each batch's frames count from 0
(`canvas.h:203-210`):

| Batch | `clip` | `sheet` | Cell | Frames |
|---|---|---|---|---|
| `bricks` | `0,0,512,64` | `8,2` | 64 x 32 | 0, 1: 1 hit left, two tones; 2, 3: 2 hits; 4, 5: 3 hits; 6, 7: cracked (1 and 2 hits lost); 8 steel; 9 split; 10 to 15 spare |
| `paddles` | `0,64,512,32` | `4,2` | 128 x 16 | 0 to 3 seats 1 to 4; 4 to 7 the same, hit flash |
| `goalie` | `0,96,512,32` | `4,2` | 128 x 16 | 0 to 3 seats 1 to 4 with the shield edge; 4 to 7 the same, rescue ready |
| `balls` | `0,128,256,64` | `8,2` | 32 x 32 | 0 to 3 seats 1 to 4; 4 neutral; 5 to 7 spare; 8 to 15 the same, fast |

One picture uses one of the 64 the cap allows, which counts distinct `src` names
(`canvas.h:46`); a frame past the cells wraps (canvas 1058-1074). The frame table lives in the
`arena: draw: frames:` block, not in code. A bot-held seat's paddle is drawn at alpha 0.6.

### 8.4 Placeholder art from the game's principles

- **Players are identities.** Each seat has a colour on its paddle, its tag and the balls it last
  touched: P1 amber `#e8b13a`, P2 teal `#3ab8a8`, P3 violet `#9a7ce0`, P4 vermilion `#e0603a`.
  Each paddle also carries one to four pips, so seats differ without colour. Lane slots are
  neutral guides; the player's colour moves with the player when lanes re-lay.
- **One-way faces.** A paddle's top edge is a bright line, the face that bounces; the rest is a
  darker body that balls pass through.
- **The goalie** has a shield edge; its "rescue ready" frames glow along the floor line.
- **Bricks show strength by wear,** in two tones a strength, chosen per cell from the level's hash
  (9.2), so a row of equal bricks is never one band of one colour: sand tones for 1, 2 and 3 hits
  left, from `#d8c9a3` to `#8c6a44`, with cracks for lost hits; steel grey `#7d8590` with rivets;
  a split brick plain with two white pips.
- **The ball** has a near-white core and a dark rim `#1a1d24`, ringed in its toucher's colour; the
  fast frames add a short streak.
- **The background** is dark `#11151c`, as `canvas_sprites.ari`'s is.

**The sheet is generated (N12).** A small tool, `arena_sheet` (BK4), builds 8.3's band table as
canvas primitives in 8.4's palette, draws them with the core's coverage rasterizer
(`rasterize_canvas`, `canvas.h:454-466`, RGBA8) and writes the PNG with `cvc::encode_png`
(`image_encode.h:14-27`, the same pixels always to the same bytes). The PNG is checked in, the
command that made it is in the document's header comment, and a test checks that the checked-in
sheet's size and bands match the table. A later skin replaces the file; the placeholder can always
be made again.

### 8.5 Swapping the art later

Three ways, none needing code (spec 3467-3474): replace `sheet.png` keeping the bands; publish
another picture under a name, with `--image NAME=FILE` (`src/arigl/main.cpp:655`) or
`AriRuntime::publish_image` (canvas 87), and point `src` at it; or write the `src` leaf. A
different layout also changes the `clip`, `sheet` and `draw: frames:` entries, which are the
document's data. Paddle and brick sizes are rules, not art, so a skin never moves the physics.

A failed picture draws nothing in ImGui ((cv4) `canvas_imgui.cpp:603-605, 622-625`); the
document shows a banner when its pictures' status reads `failed`, read by a relative key that
holds wherever the document runs:

- **In a window's `canvas:` widget,** the key its `status:` names (spec 3807-3808), the reason at
  `<key>.error`, written in the document's scope ((cv6) `src/cvc/ariadne/canvas_emit.cpp:419-424`).
- **Over the main window,** `ariadne.main_window.status`, the reason at `ariadne.main_window.error`,
  in the document's own scope; the main window's `canvas:` block takes no `status:` ((cv6)
  `src/cvc/ariadne/loader.cpp:2221-2239`). Run alone, that is the top document's scope ((cv5) canvas
  992-994). Mounted and in front, it is the mount's sub-prefix, `<sub>.ariadne.main_window.status`,
  written by the shell's runtime, which draws the front canvas and fetches its pictures under that
  scope ((cv6) `ariadne.cpp:7768-7785, 13953-13965`), as `ariadne.frame.*` and `ariadne.input.keys`
  are written in each ticking mount's scope (spec 954-956, 970-974); a `processes: own` copy reads
  it in its process ((cv6) canvas 1048-1050). The shell's own `ariadne.main_window.status` never
  carries a front application's pictures: it reads empty while one is in front ((cv6)
  `ariadne.cpp:13822-13824, 13840`).
- **CV6 writes it since 3667be5c4,** after this review found that a front application's picture
  status went nowhere ((cv6) `src/cvc/tests/ariadne_main_window_test.cpp:2044-2065`,
  `ariadne_sandbox_canvas_test.cpp:475-505`). Only the front canvas's drawing writes it, so it keeps
  its last value once the copy leaves the front, where its canvas is not drawn; the first frame back
  in front writes it again.

In the browser the sheet goes in `ariadne.config.json`'s `preload`
(`docs/CVCGL_WASM.md:537-551, 577`).

### 8.6 Score, lives and level as text

`kind: text` shapes (spec 3755-3760), drawn upright at pixel size whatever the view: the score top
left, lives top right, the level top centre, the banner in the centre ("Level 2", "Paused by ...",
"Game over", "Press launch"), and each lane slot's tag at its left, with "saves 4" on the goalie's.
Changing `text` rebuilds that shape only (canvas 388-393, 961). ImGui draws it in the UI font's
faces ((cv4) canvas 834-845); terminals as cells ((cv3) canvas 832-841).

Mounted, "Press launch" shows only while Tierwall has the focus. In front without it (put there by
its own request while the user worked elsewhere, SH20 F2, or left in front while another window
took the focus, SH20 F3), the host writes "Click to play" to `banner.text` instead, reading
`ariadne.focused` in its own scope (SH20 F8), so a player is never told to press a key that goes
elsewhere; a press on the field gives it the focus (SH20 F3).

### 8.7 Between steps

The host draws between the last two states with the clock follower's `alpha`
(`clock_follower.h:62-110`), as `pose_tracker` does (`docs/PHYSICS_API.md:1587-1639`): on a client
the two newest predicted states, alone the two newest authoritative ones. Interpolation is not in
the hash.

## 9. Levels (R8)

### 9.1 The format

A level is a grid of 12 x 8 cells, one character each (`.` empty, `1` to `3` plain, `#` steel,
`*` split), held in state as a list of row strings, top row first, at `arena.levels.<n>.rows`.
That is JSON-shaped, so the existing `json` decoder reads hand-made levels unchanged (guide
5815-5836, `json` at 5822). The digest is the SHA-256 of the rows joined by newlines.

### 9.2 The generator

`bricks_levels@1` is part of the kernel (N1): C++, integer-only, a pure function of (rules, level
index), inside the native and wasm gate.

- **The seed.** `lsys::stream` gains `bricks`, appended after `theme` as `road`, `weather` and
  `theme` were, so no existing salt shifts (`rng.h:57-80`). Each level has a derived master,
  `hash4(seed, stream::bricks, level_index, 0)`, and each cell draws
  `hash4(level_master, stream::bricks, cell, draw)` (`rng.h:97-104`), the cell a stable identity
  as the header asks (`rng.h:36-38`). `cvc::ariadne` gains an include of `cvc/lsys/rng.h`, a header
  already in the library (`src/cvc/CMakeLists.txt:300`).
- **Three families,** chosen by the level index:
  - **Terraces:** stepped tiers, each narrower than the one below, whose strength rises tier by
    tier; two split bricks; no steel.
  - **Keep:** a wall with steel crenellations along the top row, a tough central block, split
    bricks at its gate, open courts beside it.
  - **Lattice:** a diagonal lattice of plain bricks with tough nodes.
- **Fill targets by family:** Terraces 45 to 70% of cells, Keep 55 to 75%, Lattice 35 to 55%.
- **Every level is checked:** mirror-symmetric left to right; within its family's fill target;
  steel at most 10%; no row filled wall to wall with one kind; every Terraces row with at least
  two gaps; every breakable brick reachable by a flood fill from the open space below through
  non-steel cells.
- **Bounded draws.** A draw that fails takes the next draw index, up to 64; after that the family's
  fixed fallback, a layout built without random draws that passes every check by construction. The
  result is a pure function that always returns.
- **Tones.** Each brick's tone (8.4) is the low bit of its cell's hash, so shading is uneven within
  a row.
- **Difficulty.** Level 1 has at most 2 hits a brick. Level 2 (Keep) has 3-hit bricks only in its
  central block, at most 2 elsewhere. From level 3 the share of 3-hit bricks rises by level up to
  a cap, and the ball speed rises (3.7).
- **Identity.** The relay publishes the generator, its version and the seed in the rules section;
  each client regenerates and compares digests (WORLDS 1827-1835). A mismatch refuses prediction
  and shows the snapshots only (6.2).

### 9.3 Levels 1 and 2 (Q14)

The shipped game's level 1 is Terraces and level 2 is Keep, from the example's seed; their digests
are pinned in `arena_levels_test`. Later levels follow the family cycle, so "a couple of levels"
is two generated, pinned levels, and the game goes on beyond them. BK4 renders both levels' images
into the PR and reviews them against 3.12's list.

### 9.4 Where levels live

Generated levels are not files: they are computed from the rules wherever the arena runs. The
generator is also registered per app with `register_data_generator` as `bricks_levels` (guide 5789,
5838-5848), so a document can `data-generate` levels into `data.<name>` for a level-select screen
or a test, without running a game.

### 9.5 Hand-made levels later

A level file is JSON beside the document, loaded with `data:` and the `json` decoder (guide
5815-5836); its rows go into the rules section itself, so clients need no file. Turning rows into a
grid is a parser untrusted bytes can reach, so it gets a fuzz harness, `fuzz_arena_level`. No file
format and no decoder are added.

## 10. Performance and the sandbox (R12)

### 10.1 The bar

CV10's bar (canvas 1167-1173): measured at 60 frames a second in ImGui and in the browser; in
process and as a sandboxed copy; within the gate's 2000 writes a frame (`kSandboxApplyPerFrame`,
`inc/cvc/ariadne/sandbox_replica.h:101-102`; canvas 577-582); frame times and the reference
machines in the PR. Work counts are asserted in tests.

**BK5's exit criterion.** A p95 frame time of at most 16.7 ms over 60 s of a fixed scene (four
bots, eight balls, `bots: [1, 2, 3, 4]` and `serve_balls: 2`) on the named reference machines, for:

1. ImGui, in process;
2. ImGui, as a sandboxed copy;
3. the browser, in process;
4. the browser, as a `processes: own` copy. The browser cannot start such processes: its workers
   are recorded but not scheduled (SH17 3585-3587, 3633), and a reader that cannot opens the entry
   in its own process, sandboxed as any `file:` entry and badged *not isolated* (spec 444-445).
   BK5 measures that form and says so.

A miss keeps CV10 open; it does not close it. Times are recorded in the PR; the criterion is
judged there, not in CI.

### 10.2 Writes a frame

| Situation | Writes a frame |
|---|---|
| Steady play | 3: `balls.at`, `paddles.at`, `goalie.at` |
| A frame with events | at most 13 more: `bricks.frames`, `bricks.alphas`, `balls.frames`, `paddles.frames`, `goalie.frames`, `score.text`, `lives.text`, `level.text`, `banner.text`, `arena.status.score`, `.lives`, `.level`, `.phase` |
| A level's start | about 16, once: `bricks.at`, `.frames`, `.alphas`, the w and h of four batches, `level.text`, `banner.text`, `arena.status.level`, `.digest`, `.phase` |
| A seat change or re-layout | about 14, once: the lanes' `visible`, the tags' `text`, the paddles' and goalie's frames and alphas, `arena.status.seats` |

Far under the gate's 2000, and under the 4096 pending writes past which every result goes stale
(`kMaxPendingWrites`, `ariadne.cpp:1644`). Each path stays within `mount_write_gate`'s limits for a
sandboxed canvas (canvas 571-576). BK3b asserts each bound in the table.

*As built, BK3b,* counted by the leaf names that change (`arena_picture::writes()`; the room's own
leaves are apart and cross no gate). The first draw writes 40 at most, among them where the bricks
are and every width and height, which are never written again. Steady play writes 3. Beside those 3:
an event frame 14 at most, the fourteenth being `tag1.text`, the goalie's saves; a later level's
start 8; a seat change 16 (four lanes, four tags, the two batches' frames and alphas, four seats),
and 3 more when a life goes with it. In all: the press that seats the user out of attract 30 at
most, a restart 17, and the frame a pause takes hold 5, then none.

### 10.3 The sandboxed copy

*As built, BK3b:* a sandboxed child can host the arena, its holon and its room (test 9; section
15), so Q15 is not asked. What follows is the design as it was written.

The arena runs where the document's runtime runs: for a copy mounted with `processes: own` (spec
359-381), the child process. Its inputs reach it as state in its scope (the keys, canvas 993-999,
and the pad leaves, 5.4, written there for a mount that hosts an arena even without `on_tick:`);
its bridge writes cross the gate and count against it, which is what R12 measures. A sandboxed
entry's writes reach the reader's state only under the entry's own subtree (spec 375-381).

Whether a sandboxed child's runtime can host the arena host, the local holon and its room is not
known. **BK3b tests it.** If it cannot, the parent hosting the arena for the mount would keep the
writes off the gate and so not measure what R12 asks; the bar's sandboxed half then goes to Joe
before BK4 (Q15). Over the main window the copy needs CV6, which also writes its pictures' load
state into its scope (8.5); until then it draws in a window's canvas, which CV2 supports for
sandboxed mounts (`src/cvc/tests/ariadne_sandbox_canvas_test.cpp:128-167`). In the shell,
`delegate.keys`, which the document requires (6.2), is asked of the user (`shell.ari:579`; spec
346-350): the entry waits at `asking` until the user answers, so the copy plays only after the user
allows it, and put in front by the user it has the focus at once (Q16; SH20 F1). The docset's
`tierwall_sandboxed.ari` grants the token where it mounts the copy
(`grants: [extend.tray, extend.settings, delegate.keys]`), since the copy is a `mounts:` entry
(`processes:` is a slot's, spec 359-364), whose slot without `grants:` grants only the defaults
(spec 296, 341-342), and the bar's runs have no one to answer an `ask:`.

### 10.4 What is measured, and how

1. **The kernel** (`arena_bench`, BK1): microseconds a step with 8 balls, 96 bricks and 4 paddles,
   and a 16-step replay. Recorded.
2. **Writes a frame** (BK3b): asserted (10.2).
3. **ImGui frame time** (BK5) with `cvcgl_ari_frame_bench`, a manual tool, not a ctest
   ((cv5) `src/cvcGL/CMakeLists.txt:1580-1583`): `canvas_tierwall.ari` with the fixed scene of
   10.1 at 1280 x 800, as cv4 measured ((cv4) canvas 862-878), in process and as a sandboxed copy
   mounted by `src/cvc/tests/data/ariadne_docset/app/tierwall_sandboxed.ari`; Intel Arc GL, with
   llvmpipe beside it.
4. **Browser frame time** (BK5): `arigl_web_tierwall.mjs`, modelled on `arigl_web_canvas.mjs`,
   which prints and never asserts ((cv4) `src/arigl/web/test/arigl_web_canvas.mjs:18-21,
   329-332`), in CI's headless Chrome and on a named desktop browser machine.
5. **Input to screen** (BK5): frames from a held key to the paddle moving. In process a
   handler-driven move is drawn a frame behind (canvas 376-379).
6. **Relay** (BK6): snapshot bytes a second for each client, tree writes a room step, relay CPU a
   room step.
7. **The document language's cost** (BK5): CV10 was also to decide whether a faster `on_tick:`
   path is designed (canvas 1172-1173). This game runs its rules natively, so a small bench
   document moving N balls with walls in DSL arithmetic in `on_tick:`, in process and sandboxed,
   keeps that question answered (13.12).

### 10.5 Clocks, goldens and tests

The golden draws a still frame: level 1 at the serve, automatic launch off, bots off. The frame
clock is wall time and the host's pinned clock is unused (`ariadne.cpp:17830, 3264-3267`), so a
golden of a moving game would not be stable. `ari test` runs a document's `tests:` block headless
after the first frame (guide §13): the seat, the level digest, a bot raising the score. The C++
gate proves exact play (BK1).

### 10.6 Terminals

`ari` loads the game and draws it: a moving canvas re-rasterizes each frame ((cv3) canvas
817-822), and `ari` redraws at 20 frames a second while idle
(`inc/cvc/ariadne/ftxui_backend.h:486`), raised with `--fps` (`src/ari/main.cpp:1165-1166`). It
cannot be played well by keys, since FTXUI posts each key as a press and a release at once
(`ftxui_backend.cpp:6495-6511`), so
`ariadne.input.keys` never shows a key held there. The pointer route (Q12) would make it playable
with a mouse. Terminals are outside the bar (13.13).

## 11. Jolt: now and later (R11)

### 11.1 Not now

Jolt is deterministic across platforms in libcvc's build: cvcpkg builds it with
`CROSS_PLATFORM_DETERMINISTIC=ON` everywhere (cvcpkg `recipes/joltphysics/recipe.yaml:43-53`), the
facade refuses a build without it when cross-platform determinism is asked
(`src/cvc/physics/jolt/jolt_backend.cpp:720-724`), and the replay trace holds on every platform,
wasm included (`docs/PHYSICS_API.md:191-209`). It is still the wrong default here:

- **The facade lacks what a 2D ball needs:** no planar degrees of freedom, motion quality,
  gravity factor or maximum velocity on a body (`inc/cvc/physics/body.h:24-48`;
  `jolt_backend.cpp:795-832`), though Jolt 5.6.0 has all four (`BodyCreationSettings.h:98, 104,
  111, 113` and `AllowedDOFs.h:9-21` in the local cvcpkg install, not a repository). Gravity is
  world-wide (`world.h:96`).
- **Jolt's swept mode steals time:** `LinearCast` stops a body at its first contact and drops the
  rest of the step (`MotionQuality.h:16-28`, the same install). The game's sweep keeps both speed
  and the rest of the step.
- **Restitution has a threshold:** it applies only above 1 m/s (`PhysicsSettings.h:92`).
- **Rewinding is hard:** `restore()` needs the same bodies created in the same order
  (`docs/PHYSICS_API.md:248-250`), body settings and groups are not saved (`world.h:288-304`), and
  a client's replay would re-step a whole Jolt world, as the holon does for avatars
  (`holon.cpp:2187`, `replay_log`).

### 11.2 The seam

`arena: plant:` chooses the plant by name: `kinematic` now, `jolt` later, the shape of
`plant_host`, which falls back to kinematic when a build has no Jolt
(`docs/PHYSICS_API.md:1029-1050`). Every plant takes and returns the same `state`, so the codec,
snapshots, prediction and drawing do not change, and a Jolt plant joins the same gate, as
`plant_gate_test` gates kinematic, dynamic and Jolt vehicle plants side by side (WORLDS
1630-1641). The hybrid precedent is `dyn_world`, where a model integrates itself and Jolt only
resolves contacts (`src/cvc/physics/dyn_world.h:11-25`).

### 11.3 What fun physics would add (Q13)

| Step | What it adds | What it needs |
|---|---|---|
| In the kernel, no Jolt | Spin that curves a ball's flight, rubber and dead bricks | A spin value per ball turned by `det::` constants; a per-kind restitution with the minimum speed restoring it |
| **J1** | **Debris.** A broken brick sheds fragments that tumble and fade, in a Jolt world of the client's own | Cosmetic only: no determinism, no prediction, no facade change. The cheapest first use |
| **J2** | **Rubble.** A block from a broken 3-hit brick tumbles down through the lanes, comes to rest on the floor line and bounces balls there until worn away. Nothing catches it | Authoritative: a world of the game's own with gravity in the play plane, or a gravity factor per body; rewinding with the arena |
| **J3** | **Balls in Jolt:** spin from a moving paddle's friction (`docs/PHYSICS_API.md:140-146`), curves by the game's own force (`world.h:258-259`), brick materials with their own restitution (`world.h:78-86, 113`) | 11.1's facade additions, a shape cast or contact modification, and game-side brick state across rewinds |
| Later | Windy or flooded lanes through flow fields (`inc/cvc/physics/field.h:147-151`) | |
| Not available | Hinged bricks and chains | The facade has no joints |

### 11.4 What it costs

Jolt's own step for a small world took 0.01 ms (`OCEAN-AND-WEATHER-ROADMAP.md:493-494`); 1000
moving bodies about 2.1 ms (`docs/PHYSICS_API.md:418-419`). Estimated, unmeasured: tens of
microseconds a step for Jolt with 8 balls and about 100 static bricks, a few for the kernel.
Replay is the real difference. Before any Jolt plant is designed, `arena_bench` gains a Jolt case.
Cross-platform determinism costs Jolt about 8% (`recipe.yaml:43-53`). MuJoCo is deterministic only
within one build (`holon.h:152-156`) and is not a candidate.

## 12. Changes to the canvas plan

BK0 amends `docs/roadmap/ARIADNE_CANVAS.md`:

- **CV10** (canvas 1167-1173) becomes "replaced by [ARIADNE_CANVAS_CV10.md](ARIADNE_CANVAS_CV10.md),
  a co-operative brick-breaker", keeping CV10's bar. Its dependencies (CV1b, CV4, CV5) gain CV6,
  which a sandboxed copy over the main window needs ((cv6) canvas 1033-1064).
- **13.5's last bullet,** "Collisions, physics, sound and key mapping stay the document's"
  (canvas 991), gains: "or a kernel the document names (`arena:`), with key mapping through the
  controller API".
- **13.6** (canvas 993-999) is unchanged: the game reads `ariadne.input.keys` through the
  resolver, and the pad leaves join it in BK2.

## 13. Settled here, and why

1. **The rules run natively** (`bricks@1`), not in `on_tick:`: the language's trigonometry and
   random numbers are not exact across platforms (7.8), `on_tick:` is paced by frames and
   coalesced (`ariadne.cpp:17856-17872`), and WORLDS Q3 keeps document programs to rules until
   their per-tick cost is measured (WORLDS 872-874).
2. **A narrow holon seam,** `attach_arena`, not an empty `SceneWorld` (which brings Jolt and
   avatar bodies) and not a stepper beside the holon (which duplicates its queue, lead and skew).
   This is what "lean on the one world idea" asks.
3. **Whole-arena rollback prediction:** predicting only the own paddle would show balls up to
   400 ms late (`holon.h:111-128`); lockstep would add input delay to every hit.
4. **60, 120 or 240 Hz, 120 by default** (`sim_tick.h:77`), each pinned in the gate; every timing
   in seconds.
5. **A relay-owned room section for snapshots,** at 30 Hz, bricks only on snapshot ticks, with
   6.6's measured fallback.
6. **A top-level `arena:` block,** not a `world:` sub-block: `world:` holds the 3D avatar rules
   checked by `check_world_rules`, and a canvas document has no scene.
7. **Doubles on the exact-math list with a pinned gate,** libcvc's precedent; fixed point is exact
   too but needs overflow care and an integer square root.
8. **The axis in `steer`, with `avatar_intent`'s sign** (5.7).
9. **The browser gamepad is checked by hand** in BK2 and recorded, not a CI bar: CI has no browser
   with a pad. If SDL3 does not deliver it, BK7 reads `navigator.getGamepads`.
10. **Rebindings are kept** with `saved: [arena.controls]`, the defaults seeded in `add_keys`
    after the restore: one line, and strictly better than per run.
11. **Players 2 to 4 have pad defaults only,** with keyboard rows empty but rebindable: split
    keyboards suit few layouts.
12. **CV10's language measurement is kept** as a bench document in BK5.
13. **Terminals draw the game but are outside the bar,** as CV3's measurements allow.
14. **Bots run inside the step,** so they are exact on every side and cost no prediction.
15. **Input to mounts** follows the focus (spec §6.1, which SH20 adds) and the rule for a
    fragment's keys, which SH20 gives held keys too (SH20 F7): `delegate.keys`, which the document
    lists in `requires:` (6.2), while it has the focus (`ariadne.focused` reads 1 in its own scope,
    SH20 F8), and for the main window's canvas also in front (`Runtime::front_scope()` is its
    sub-prefix; public since SH6, so BK3b adds no accessor). In front, the focus is on the main
    view, which the user's act of putting it there gives at once and a request granted without the
    user gives only as SH20 F2 allows (Q16; SH20 F1, F2). **The outermost document** holds the
    token alone and reads input while no application has the focus (its `ariadne.focused` reads 1;
    before SH20, its `ariadne.focus` is empty), and for the main window's canvas while
    `ariadne.main_window.shows` reads `canvas`.
16. **The kernel owns seats, holds, pause and lanes,** fed by stamped control events, so replays
    and the gate reproduce them.
17. **Launch is held, not an edge,** with the host's 100 ms latch, so a tap survives the relay's
    pump.
18. **Phase changes show once confirmed,** so a misprediction never flashes a level's end or game
    over.
19. **One bindings helper for two callers** (N11), so the arena reads controls the way the walk
    does, with no second loader.
20. **`delegate.keys` required, `request.main_view` optional** (6.2): without the first a mount
    gets no input, so a copy that cannot have it is refused, naming it, rather than opened with a
    paddle that cannot move; the second serves only the game's own request, and required it would
    refuse every run alone.

## 14. Questions for Joe

Each has a recommendation, (a), and the design above is written to it, except Q16, which Joe has
decided and which is recorded with his answer.

*Settled 2026-12-26: Joe took (a) for every one of Q1 to Q15. Q15 stays conditional: it applies
only if BK3b's test 9 finds that a sandboxed child cannot host the arena, and then BK3b grows to
give the child what it lacks.*

- **Q1. The name.** One web search a name, on 2026-12-25, dropped three: *Bulwark*, the winning
  draft's title, which a published game already carries; *Lanekeep*, another draft's, which a
  published game's title nearly matches; and *Linehold*, which a game listing carries. The
  searches found no game named *Tierwall*, *Backstop* or *Brickwatch*. No store or trademark
  register was searched; BK0 does that for the chosen name. (a) *Tierwall*. (b) *Backstop*. (c)
  *Brickwatch*. (d) A name of Joe's choosing.
- **Q2. Player numbers against join order (R5 against R6).** (a) Numbers belong to seats that fill
  4, 3, 2, 1, lanes by rank from the bottom: a lone player is P4, the goalie, and a full game reads
  P1 at the top to P4 at the bottom. The cost: Joe's player 1 would be the last to join, and the
  host is always the goalie. (b) Join order, the first player P1 in the bottom lane and the others
  stacked above: a full game reads P4 at the top, the reverse of Joe's picture. (c) The literal
  reading: numbers follow join order, and each newcomer's lane is inserted at the bottom at the
  next safe point (4.3), existing paddles keeping their x and moving up a lane, so the newest
  player becomes the goalie. A lone P1 plays where P4 would be, and a full game reads P1 at the
  top to P4 at the bottom; the cost is that lanes move at every join and the goalie's part passes
  to the newest player.
- **Q3. The field with fewer than four players.** (a) Fixed: four lane slots at the bottom; alone
  the empty slots are not drawn; a join changes no geometry. (b) The field grows by a lane at the
  next serve, the wall rising with it and the view following. (c) It grows at once, moving the
  bricks with balls in flight.
- **Q4. A leave mid-game.** (a) A bot holds the lane for 20 s; a rejoin within it takes it back;
  then the seat frees and the lanes re-lay at the next safe point (4.3), players keeping their
  number and colour. (b) The lane is ghosted (balls pass) for the room's leave grace, re-laid only
  between levels. (c) The players above drop a lane at once, mid-rally.
- **Q5. Where the players are.** (a) Networked first, one player a machine (BK6), with couch play
  after (BK7). (b) Couch play first, networked later. (c) Networked only.
- **Q6. What "our controller API" means.** Two things are asked directly. Is a second caller of
  `control_resolver`, through a helper `walk_controls` also uses, leaning on the API? And does
  `bricks@1`, a kernel in WORLDS §5's sense of "controller" (WORLDS 277-320), count as the new
  controller Joe wanted to avoid? (a) Yes to the first and no to the second: the input half is the
  API (the `paddle` scheme as data, the shared helper, the Controls window and `SdlGamepad`), and
  the game's motion is its own kernel, as Joe's "its own physics/kinematic rules" asks. (b) The
  same, but reached through every document's `keys:`, which gains `pad:`, `deadzone:`, `ramp:` and
  `group:`, with the Runtime writing `ariadne.input.actions.<id>`: more spec work, and every later
  canvas game gets pads and held values. (c) (a) plus a holon avatar kernel `paddle@1`, so the
  paddle is driven as avatars are (`avatar_physics.cpp:421-461`).
- **Q7. One-way paddles.** (a) Yes: every paddle bounces only balls coming down onto its top. (b)
  Upper paddles block balls in both directions.
- **Q8. Balls at the serve.** (a) `serve_balls` for each seated paddle (1 by default), plus split
  bricks, up to 8. (b) One ball for the team, more only from split bricks.
- **Q9. Co-op scoring and lives.** (a) One team score with the pass bonus, goalie saves and a
  shared pool of 3 lives (one more every 1000 points, up to 5). (b) A team score with no bonus. (c)
  Lives for each player; a player out of lives watches.
- **Q10. Pause over a relay.** (a) Any player pauses everyone with P or Start, the banner names
  who, anyone resumes. (b) Only a lone game pauses. (c) A pause needs a majority of seats.
- **Q11. The goalie's part.** (a) The bottom lane's paddle, 1.25 times as wide, with saves
  credited and a rescue charge (the floor bounces for 2 s, earned every 20 bricks, spent by holding
  launch with no ball). (b) Wider, with saves, and no rescue charge. (c) No difference from the
  other lanes.
- **Q12. Mouse, touch and terminals.** (a) In BK7, the pointer as a chase target turned into the
  same quantized axis, which also makes terminals playable with a mouse. (b) In BK3b, with the
  first playable game. (c) Never; terminals draw only.
- **Q13. Jolt.** (a) The kinematic plant now with the seam by name; J1 debris after BK5 and a
  bench, only when Joe asks; J2 and J3 only after the facade additions. (b) Plan J3 now. (c) No
  Jolt for this game.
- **Q14. Levels.** (a) A C++ generator inside the kernel's gate, levels 1 and 2 pinned, endless
  after. (b) A generator written in the document's language at `init:` (integer Park-Miller,
  digests pinned in the document's tests): more "document first", outside the native and wasm
  gate. (c) Exactly two levels, looping.
- **Q15. The bar's sandboxed half, if BK3b finds a sandboxed child cannot host the arena.** Asked
  only then, before BK4. (a) BK3b grows to give the child what it lacks, and the bar stands
  whole. (b) The parent hosts the arena for the mount, and the bar's sandboxed half measures only
  the drawing writes, which then do not cross the gate; CV10 stays open on that half. (c) The
  sandboxed half moves to a later phase, after SH17's work it would need.
- **Q16. The focus when a mounted Tierwall goes in front. Decided.** Going in front gave no focus:
  SH6's rule, which CV6 keeps for a front canvas ((cv6) canvas 1051-1054), gave it only on a press
  on the main view that no window takes (5.4), so a copy put in front by *Show in the main view*
  while another application had the focus moved by neither key nor pad until the player clicked the
  field or its window, or picked *Bring to front*. Joe decided on 2026-12-25: "fix all these. In
  general, whatever is in front should get input focus. Use the same rules as traditional window
  managers for this". SH20 ([ARIADNE_SHELL_SH20.md](ARIADNE_SHELL_SH20.md)) makes whatever is in
  front take the input focus, by the rules of a click-to-focus window manager. For Tierwall: the
  user putting it in front, by *Show in the main view*, the Allow on the notice or the shell's own
  `(app-view)`, gives it the keys at once, with no click (SH20 F1); its own request granted without
  the user does not take the focus when the user has moved on to something else, and the shell marks
  it for attention instead (SH20 F2); and a press on the main view gives it the keys (SH20 F3). 3.8,
  5.2, 5.4, 5.7, 8.6, item 15 and BK3b to BK5 are written to it.

Q1 binds BK0, BK4 and BK5. Q2 to Q4, Q6 to Q11 and Q14 bind BK1. Q5 binds BK6 and BK7, Q12 BK7,
Q13 BK8 and Q15 BK4. Q16, decided, shapes BK3b and BK5, whose focus tests need SH20.

## 15. Phases

Each phase is one PR from master. BK1 and BK2 depend on nothing unbuilt and not on each other;
BK3a needs BK1; BK3b needs BK2 and BK3a; BK4 needs BK3b; BK5 needs BK4, CV4, CV5, CV6 and SH20;
BK6 and BK7 need BK4 and not each other, though BK7's browser-pad test uses BK5's page script; BK8
needs BK5. Every phase that adds state proves it with two
`cvc::app`s, in both orders and on threads (canvas 693-699), and passes the allowlist ratchet
(`ci.yml:225-238`). Every `.ari` added passes `ariadne_fmt_test`. The spec's and schema's entries
move in with the code that reads them (canvas 8). No phase starts until Joe settles the questions
it rests on (section 14), and BK1 starts only when Joe says to. Joe settled Q1 to Q15 and said to
start on 2026-12-26.

**BK0, this design** (docs only). `docs/roadmap/ARIADNE_CANVAS_CV10.md` and section 12's
amendments to the canvas plan; a line in WORLDS §18 pointing at section 6. Exit item: **the name
cleared.** The chosen name is searched in the main game stores and in trademark registers, and the
results are recorded in the PR; a clash sends Q1 back to Joe. A docs PR, merged once llm-gate
passes.

*Done 2026-12-26 for **Tierwall**.*
- *No registered mark:* the USPTO's trademark search (live and dead marks) and WIPO's Global Brand
  Database (78.4 million records from 90 offices, the EUIPO's and the UK's among them) hold no mark
  containing the word.
- *No game:* Steam, itch.io and Google Play list no game or app of that name, and a web search
  found none. Apple's App Store has no public search and was covered only by the web search.
- *Searches checked:* each search was first run with a word that has many hits: "breakout" found
  197 USPTO marks, 532 in WIPO's database and 50 Steam games.
- *Two unregistered uses outside games:* tierwall.com, a subscription-billing service for software
  companies, and a bike rack sold as TierWall. Neither is a game or a registered mark, so the name
  is treated as clear. If Joe wants one of Q1's other names, the rename touches only BK4's and
  BK5's files (3.1).

**BK1, the kernel** (GL-free; no host). `inc/cvc/ariadne/arena.h`,
`src/cvc/ariadne/arena_step.cpp`, `arena_levels.cpp`, `arena_codec.cpp`, on the exact-math list
(`src/cvc/CMakeLists.txt:780-796`); `stream::bricks` appended to `lsys::stream` (`rng.h:76-79`).
Tests, `arena_test.cpp`:

1. A ball at maximum speed against a 0.75 brick at 64 angles: no tunnelling, at 60, 120 and
   240 Hz.
2. A corner hit reflects about the corner's normal; a hit where face and corner meet takes the
   face.
3. Seams: a ball along a row's underside reflects flat; it never catches the corner between two
   neighbouring bricks.
4. Two balls reach a 1-hit brick in one step: the lower id breaks it, the other passes.
5. A rising ball passes an upper paddle; a falling one bounces; a moving paddle uses the relative
   velocity.
6. Offsets -1, 0, 1 give the pinned directions; english keeps the speed.
7. Over a 10-minute bot run at each rate, speed stays within its limits, `|vy|` never drops below
   the shallow limit, and the K-hit counter stays 0.
8. Serve with `serve_balls` 1 and 2; launch held on any tick; automatic launch; losing the last
   ball, with automatic launch on and off; clearing a level; game over; restart.
9. A pause: every field but the tick, the holds and the seats that holds change is unchanged over
   1000 paused ticks; hold deadlines expire while paused; a resume counts down 1 s.
10. Seats: fill 4, 3, 2, 1; lanes by rank; a join's lane appears at the next safe point and its
    ball at the next serve; a leave puts a bot in the lane for `hold_s`; a rejoin within it takes
    the lane back; a stall event does the same as a leave.
11. The goalie leaves mid-level and the hold expires: the lane above becomes the bottom lane while
    balls are in flight, within 2 s, its paddle keeping its x.
12. The pass bonus (one seat, two, four; a bot's touch adds nothing); the level bonus counts no
    bot seat; the goalie's saves and rescue charge.
13. A constructed loop among the ceiling, a wall and steel is broken within `unstick_s` plus one
    bounce.
14. Encode and decode round-trip bit for bit, control events and acknowledged stamps included; a
    hostile string is refused with a reason.

`arena_levels_test.cpp`:

15. The digests of levels 1 and 2 pinned; for levels 1 to 1000, each resolves within the 64 draws
    or by its fallback, and passes symmetry, its family's fill target, the steel share, no full row
    of one kind, two gaps a Terraces row, and reachability.
16. Two apps on two threads generate the same digests.

`arena_gate_test.cpp` (a plain `main()`):

17. Four bots and a recorded input script with joins, a leave, a stall and a pause, two levels,
    36,000 ticks, hashed every step against pinned hashes at 60, 120 and 240 Hz; a copy decoded
    mid-run steps to the same hashes; natively, and as wasm in `physics-wasm` with the wiring of
    7.8. *As built, the hashes are pinned as a chain every 120 ticks (BK1's as-built note).*

Fuzzers: `fuzz_arena_snapshot` and `fuzz_arena_level` through `cvc_add_fuzzer`, each with its smoke
ctest (`src/cvc/tests/fuzz/CMakeLists.txt:23-38`). Bench: `arena_bench`, recorded.

*As built, BK1 (2026-12-27):*
- *Files:* `inc/cvc/ariadne/arena.h`, the whole public API; `src/cvc/ariadne/arena_step.cpp`,
  `arena_levels.cpp`, `arena_codec.cpp` and `arena_internal.h`; the tests and bench above, and
  the two fuzzers.
- *The API at a glance:* `rules` and `build_rules(r, &why)`; `state`, plain and trivially
  copyable, and `initial_state(r, tick)`; `inputs` (`player_input`, `control_event`) and
  `step(r, s, in, events)`; `hash(s)`; `encode_dyn`, `encode_bricks` and `decode_leaves` (or the
  one-string `encode` and `decode`), then `validate_state(r, s, &why)`; `level_for`,
  `generate_level`, `check_level` and `parse_level_rows`; `make_pid`. All pure; no statics.
- *Readings:* BK1's three digests are beside this file: `ARIADNE_CANVAS_CV10_BK1_RULES.md` (the
  step; readings A1-A44), `..._BK1_LEVELS.md` (the generator) and `..._BK1_INFRA.md` (the codec,
  the gate and the wiring). Their readings are taken as written (`arena.h:19-24`), A9 decided as
  below. Those that change or extend this design visibly:
  - a control event carries its pid as text (`pid_text`, at most 63 bytes) and a stamp, and
    `player_input.player` is the seat number, which the state maps to the pid (A1);
  - a seat's `launch_used` makes one held press launch or spend the goalie's rescue once (A6);
  - the initial state is attract (A2); `start: play` is the host stamping a join at once;
  - a join in attract mode sends every attract bot away, not only the joiner's (A3);
  - a game over with no player seated restarts itself, so an all-bot game never ends (A4);
  - an auto pause has `paused_by` 0, and a player seated again starts the countdown (A5);
  - only joiners answered "full" wait, sorted by pid and capped at 12, and a `watch` frees a
    seated player's seat at once, with no hold (A26);
  - `dyn` carries a ring of the last 16 applied control events, never cleared, with a total
    count, not 6.6's "applied since the last snapshot" (A34). BK3a sends the ring whole: it is in
    the state's hash, which a client compares;
  - `inputs.tick` must be the state's tick + 1, asserted in debug builds (A39);
  - `bot_gain` is 2.0 (A8);
  - the speed-up timer of 3.8 and 7.9 does not exist: a ball speeds up by `ball_gain` every
    `ball_gain_every` brick hits, and a level by `level_gain` (7.7);
  - a control event's pid is checked as `make_pid` checks it, and any other is ignored;
  - `build_rules` refuses, beyond the digest's 2.2, `brick_w` or `brick_h` under `2 * ball_r`
    (a split's balls start at the cell's centre), a held ball past the walls (the goalie's or
    an upper paddle's half-width under `ball_r`, or under `2 * ball_r` with `serve_balls: 2`),
    and `level_cap_share` over 1.
- *The bots aim (A9), replacing 7.9's centring bot* (`arena.h`, `detail::bot_drive`): to the
  column with the most breakable bricks (ties: nearest the target, then the lower column),
  `u_aim = dx / (dy * angle_k)` (dx, dy from the target to its lowest breakable brick) clamped
  to [0.15, 0.75] with the sign of `dx`, and the paddle goes to `target - u_aim * (hw + r)`; the
  bounds are the rules' `bot_aim_min` and `bot_aim_max`. A centring bot returned balls
  vertically, and a vertical ball could loop between paddle and ceiling for good.
- *The gate* checks a trace checked in, `src/cvc/tests/data/arena_gate_trace.json` (about
  20 KB): each rate's running chain of every step's hash, pinned every 120 ticks, not 7.8's
  every step's hash (about 2.1 MB). That is spec_infra A8's alternative, and Joe chose it
  (2026-12-27). `--record` writes the trace. A failing run names the first
  differing window and prints this build's step hashes in it; `--window <hz> <tick>`, run on
  the recording platform, prints that window's for comparison. Each rate must cover level 2
  reached, a held seat, pause and countdown, a full answer, every control-event kind, attract
  again and K counter 0.
- *Not in BK1:* 9.4's registration of `bricks_levels` with `register_data_generator` (no
  host); BK3b owns it.
- *Bench, first numbers* (`arena_bench`, Windows, MSVC Release): a step with 8 balls, 96 bricks
  and 4 paddles about 0.9 us; decode about 10 us; validate about 2 us; 16 steps about 14 us. So a
  16-step replay is well under 0.1 ms, as 7.9 estimated.

**BK2, the paddle scheme and the pad as state** (no arena yet). `controls.h` and `controls.cpp`:
`game_control_schemes()` with `paddle`, `default_control_scheme` searching both lists, the
`paddle` enumerator. A `Runtime` entry that takes held pad readings by slot and writes
`ariadne.input.pads.<slot>` and `ariadne.input.pad` (near `write_frame_clock`,
`ariadne.cpp:17811-17854`) with 5.4's gating: for a mount the rule SH20 gives its held keys (SH20
F7), the leaves emptied once as it stops passing. arigl feeds slot 0 from `SdlGamepad`
(`src/arigl/main.cpp:2666-2678`) through `AriRuntime::set_gamepad`; arigl calls `post_focus_lost`
when SDL reports focus lost, and arigl-web when the page becomes hidden. The browser pad checked by
hand and recorded. Tests:

1. `ControlSchemes.PaddleSchemeHasItsBindings`, beside `EachSchemeHasItsOwnBindings`
   (`src/cvc/tests/holon_sync_test.cpp:1339`); `default_control_schemes()` still returns walk,
   car and boat only.
2. The paddle axis from keys, from a pad and from both: the deadzone, the ramp, the sign
   (positive to the left, as `drive_axes`) for `LeftX-` and `LeftX+` (the pattern at
   `holon_sync_test.cpp:1425-1475`).
3. A pad reading reaches the focused scope that holds `delegate.keys` as `ariadne.input.pad`,
   written only when it changes; no other scope gets it, and one that loses the focus gets `{}`
   once.
4. Held keys from `ariadne.input.keys` match bindings through `canonical_key`.
5. Focus loss in arigl, and a hidden page in arigl-web, empty the held keys and the pad leaves.
6. arigl's Controls rows for a 3D world are unchanged (no paddle rows).
7. Two apps each keep their own pad leaves.

*As built, BK2:*

- *The entry* is `Runtime::post_pad(slot, inputs)`: the host posts a slot's readings every frame,
  `{}` for no gamepad, and they stand until it posts again. Four slots (`Runtime::kPadSlots`), of
  which arigl feeds slot 0. A reading is kept to a thousandth, so a resting stick's noise makes
  fewer writes. No dead zone is applied: a scheme has its own (`kStickDead`, 0.15), and a program
  that reads the leaf applies one itself.
- *The gate for the outermost document* is that no application has the focus and none has a modal
  prompt up. `ariadne.input.keys` still reaches it always (SH20 F7), so a game there reads
  `ariadne.focused` for its keys (5.4). An arena's own gate is stricter ("As built, BK3b").
- *A slot's leaf is written only where a gamepad was held.* A scope that never had one has no pad
  leaf, not `{}`, so a reader takes a missing leaf as at rest.
- *A quit application's leaves are emptied:* a quit keeps its state, and its next run must not start
  with a stick pushed.
- *`SdlInput` reports the window's focus* (`InputEvent::Kind::FocusLost`, `FocusGained`), in order
  with the keys. SDL's emscripten backend turns the page's blur and `visibilitychange` into the same
  events, so arigl-web needs no script of its own. One it cannot see: SDL takes its browser window
  to have the focus as it makes it, so for a page loaded behind another, `SdlInput::attach` reports
  the loss, and `poll` watches for the page's first focus and takes SDL's word for none before it. A
  window VTK made (`$CVCGL_SDL_WINDOW=0`) reports neither.
- *A drag outlives the window's focus:* `post_focus_lost` no longer forgets which application a
  button went down over (SH20 5.3 had it do so), so the button's release still reaches it. Still to
  do: SDL's browser backend hears nothing of a button let go over another tab, and holds it down
  for SDL, ImGui, the camera and the drag alike until the next click.
- *An unfocused window reads no gamepad at all:* arigl hands `set_gamepad` none, so the walking
  user's stick stops too. SDL drops a gamepad's new presses in the background but keeps one already
  held as it was, which left a held stick walking behind another window.
- *A gamepad's button is the user's input to SH20's focus rule* (F2), as a key and a press are, while
  the host's window has the focus: `Runtime::post_pad_press` counts it, and `post_focus_gained`, new,
  says the window has the focus again.
- *Tests beyond the list:* `cvcgl_ariadne_gamepad` (SDL's virtual gamepad through `SdlGamepad` and
  `AriRuntime` to the leaves) and `arigl_web_gamepad.mjs` (test 5's browser half, with the page's
  `navigator.getGamepads` answered by the test).

**BK3a, the arena under the holon** (core; no document). `holon.h` and `holon.cpp`:
`attach_arena` and the arena branch at the top of `on_step`; `holon_sync.cpp`: server_pump's
arena branch (control events from the roster, requests and stalls; no bodies);
`inc/cvc/ariadne/arena_world.h` and `.cpp`: the server role; `world_worker`'s arena constructor.
Tests, `arena_world_test.cpp`, against the kernel with no document:

1. A server holon with an arena steps it once a tick, in a room with no statics, with each seated
   participant's intent in force at that tick across a multi-tick advance.
2. Roster changes, seat and pause requests and a stall become control events at a tick; the
   relay's `arena.seats.*`, `arena.lanes` and `arena.answers.*` follow the kernel state.
3. A forged request for another pid's seat is refused by the write gate.
4. The snapshot leaves are written on snapshot ticks only, `bricks` with `dyn`, `rev` last.
5. A holon rebuild carries the arena's state (`carry_participants`, `restore_participants`).
6. `world_worker`'s arena constructor runs in a build without Jolt.
7. Two apps, each with its holon and arena, on two threads, in both orders.
8. Existing holon tests and the plant gate unchanged (no arena attached, no change).

*As built, BK3a (2026-12-27):*
- *Files:* `inc/cvc/ariadne/arena_world.h` and `src/cvc/ariadne/arena_world.cpp`, the game under a
  holon, which reads and writes no tree; `inc/cvc/ariadne/conference/room_arena.h` and
  `src/cvc/ariadne/conference/room_arena.cpp`, the room's leaves, both ways; the arena branches of
  `holon.cpp`, `holon_sync.cpp` and `world_worker.cpp`; `arena::retime_state` in the kernel;
  `arena_world_test.cpp`.
- *Who owns it.* The host, not the holon: `arena_world::make(options, &why)`, then
  `holon::attach_arena(game, &why)`, which gives it the holon's tick and rate and refuses a client,
  a holon with a world, and a rate other than 60, 120 or 240. `take_clock` builds the rules again
  at another rate and moves every running time by its seconds, so `carry_participants` and
  `restore_participants` (6.3) carry no arena state: the arena is simply attached to the new holon.
- *With one attached* the holon steps nothing else: no body, no pose, no statics, no vehicles, no
  pose-stream entry (`room_pose_relay::step` sends nothing). `state()` answers with where a
  participant stood when the arena came, or was added since. Detaching puts everyone back in the
  avatars' world. The room's arena leaves stay as they were, for the next holon to go on with; a
  host whose game is over for good removes them (`clear_room_arena`), and then `rev` starts from 1
  again.
- *When an event happens.* `server_pump` compares the room with the last pump's; what changed is
  applied at the next tick stepped, at most 16 events a tick (the kernel's log), the rest at the
  ticks after. While somebody waits, a join behind the watch that frees a seat is for the next tick
  too: the kernel serves its list after the events, and the joiner would go before everyone on it.
  Only that participant is put off: a return to a held seat, and somebody else's leave, are not.
  Answers are written from the state after that tick, so one who asked at the tick a hold ended is
  told its seat.
- *A seat needs a request.* Being in the room seats nobody. A request is served once, by its
  `<seq>:<word>`, compared for difference and not for order. Back within the hold, a participant
  has its seat again without asking, by proposing (a stall) or by being in the room (a leave).
  Back later, it asks again. What its leaves hold as it comes back is old: the pause request is not
  served, and the intent is ignored until it proposes another: until its stamp changes, as the
  stamp is written last.
- *`refused`* is a fourth answer: a word that is neither `play` nor `watch`, or a pid of more than
  the kernel's 63 bytes.
- *Waiting:* somebody answered `full` waits until they have a seat or ask to watch, over an absence
  too. The kernel's list holds 12 and is served in pid order; the thirteenth, or one who was away,
  goes on it when there is room, at its pid's place.
- *Stalls* are judged at each pump: `stall_s` since a player last proposed anew (a new stamp is
  enough), asked for something or was seated. A host may turn them off (`options::stalls`), and a
  game played alone must: it writes intents only when they change, with no stamp.
  A seat's input is dropped when its player leaves, stalls or gives it up, so nobody who takes it
  steers with it.
- *Snapshots* are the state at ticks that are multiples of `round(hz / 30)`; a frame that passes
  several writes the newest once. `read_arena_snapshot` refuses a `dyn` and `bricks` of two ticks.
- *Physics-free:* `world_worker(arena_world &, leader, options)` runs in any build, threaded or
  not. CI's wasm guests, built without Jolt, run `arena_world_test`.
- *Not in BK3a:* the client role (BK6); whatever tells the room which rules it runs, and arisrv's
  refusal of a rate no arena runs at while one is attached (BK6: today `attach_arena` says no and
  the room has no game).

**BK3b, the arena host, played alone** (core; window canvas). `inc/cvc/ariadne/arena_host.h` and
`.cpp` on the app: resolvers, intents, the latch, the heartbeat, the local room, the bridge; the
shared bindings helper (N11), with `walk_controls` moved onto it; `AppRuntime::add_keys`
appending and seeding the arena's Controls rows; the keys and pad leaves written into mounts that
host an arena; 5.4's gate, which reads `Runtime::front_scope()` and `Runtime::mounts()` and adds no
accessor, and the fix to `front_scope`'s header comment ((cv6) `ariadne.h:511-514`); the `arena:`
block in `ari.v1.schema.json`, `loader.cpp` and the spec (appendix A lands here); the `arena` token
in `requires.cpp`. The focus rules are SH20's (Q16), not BK3b's. The gate's main-window half and
tests 13, 15 and 16 need CV5 and CV6 on master, and tests 15 and 16 need SH20 too; if they have not
merged when BK3b starts, those move to BK5, which needs them all. Tests, `arena_host_test.cpp`
unless another file is named:

1. A document with `arena:` gets a room named `local`, `"you"` in seat 4, level 1 at its digest;
   with `start: attract`, four bots until the first launch press.
2. Held keys move seat 4's paddle; a pad reading moves it at the stick's share; Space and pad `A`
   launch; a one-frame tap launches.
3. Focus loss proposes a zero intent at once; a seated, still player proposes a heartbeat every
   0.5 s.
4. Writes a frame stay within each bound of 10.2; a still or paused frame writes none.
5. An overridden `paddle_w` is drawn at the kernel's width.
6. The Controls window lists the arena group after the host's keys, with key and gamepad Change; a
   rebinding lands at `arena.controls.l1.*`; the host's own list is unchanged; `saved:` keeps the
   rebinding across two loads (the pattern of `ari_run_saved_mounted`, guide 7974-7975).
7. Pressing A moves the paddle and not arigl's camera; the Controls window marks a clashing row.
8. A mounted copy with no `on_tick:`, holding `delegate.keys` and with the focus, gets the keys and
   pad leaves and moves its paddle.
9. **Can a sandboxed child host the arena host, a holon and its room?** A sandboxed
   (`processes: own`) mount of a test document with `arena:` plays a level with bots. A failure
   is recorded in the PR and sends Q15 to Joe before BK4.
10. Two apps each play their own game on their own thread, in both orders; two documents in one
    process keep two holons and two clocks.
11. A document naming an unknown kernel loads with one warning and no arena; a document with a
    world to walk and `arena:` warns and runs the world; a build without the arena host refuses
    `requires: [arena]`.
12. `walk_controls`' existing tests pass unchanged on the shared helper.
13. The outermost gate, on a test document with `arena:`, a `front:` key and a mounted application:
    putting the application in front makes `ariadne.main_window.shows` read `front`, and A then
    moves no paddle; Escape held brings back `canvas`, and once a press on the field gives the
    document the focus (SH20 F3), A moves it again. The application's window taking the focus stops
    it the same way.
14. A mounted test document with `arena:` that does not hold `delegate.keys` gets no input: one
    whose slot grants the token but whose `requires:` does not list it, and one that lists it as
    optional under a slot that withholds it. With the focus, held A moves no paddle and no pad leaf
    is written into its scope.
15. SH20 F2 for an arena: a mounted test document with `arena:` and a window, put in front by its
    own request under `always` while another application's window has the focus, after a key posted
    since it opened, and with no input of its own: its `ariadne.input.keys` holds no key, the
    shell's `ariadne.apps.<key>.attention` reads 1 and its `ariadne.focused` 0, its banner reads
    "Click to play" (8.6), and held A moves no paddle. A press on the field gives it the focus and
    the keys (SH20 F3), and A moves the paddle.
16. A mounted copy put in front by *Show in the main view* has `Runtime::front_scope()` as its
    sub-prefix and moves its paddle on the next held key and pad reading with no press on the field
    (SH20 F1). Another window taking the focus, or the copy going back to its window, proposes a
    zero intent at once (5.7). Its `ariadne.input.keys` then reads `[]` and its pad leaves `{}`,
    once.
17. 9.4's registration: `bricks_levels` per app with `register_data_generator`, wrapping
    `generate_level`; two apps data-generate levels 1 and 2 and match the pinned digests.

*As built, BK3b (2026-12-28):*
- *Files:* `arena_spec`, `control_bindings`, `arena_player`, `arena_picture` and `arena_host`, each
  a header in `inc/cvc/ariadne/` and a source in `src/cvc/ariadne/`; `arena_player_test.cpp`,
  `arena_host_test.cpp` (no Runtime; also in CI's wasm guests), `arena_host_runtime_test.cpp` (the
  same executable natively) and `ariadne_sandbox_arena_test.cpp`.
- *The host knows no Runtime.* It takes an app, a scope, the parsed block and the hand-made levels,
  so an application's own process runs the same class. AppRuntime runs one for the outermost
  document and each mount here; it plays after the frame's programs, by one `dt` a drain
  (`Runtime::set_frame_step`; cvcGL's fixed clock and `ari snapshot` set it).
- *Its clock.* The host pumps its own holon on the thread that calls `frame()`, with `server_pump`
  advancing it by `dt`; 6.10's `world_worker` is not used (it stays for the relay). A frame plays at
  most half a second and drops the rest.
- *Input has one gate,* `ariadne.input.on` in the scope: 1 while the scope takes the user's input,
  the host's window has the focus (`post_focus_lost`, and `post_focus_gained`, which is new), no
  message box or file picker shows, whoever opened it, neither the opening sheet nor an
  application's ask has the focus, and no *Change* of the Controls window waits or has just ended.
  Missing or anything else is 0. A `modal:` window of the document's own does not shut it. The
  Runtime works it out (`set_arena_scopes`) from the focus; `front_scope()` is not read, and its
  comment waits for the main canvas's half (BK5).
- *Pause is a wish,* asked of the room whenever it changes, while the user has a seat: the player's
  own, or a shut gate. So their game stops when the window loses the focus and goes on, after the
  kernel's second, when it has it again; the player's own pause stays. With nobody seated (attract,
  or a bot in every seat) nothing pauses: the bots play on behind another window.
- *What is down as the gate opens counts only once let go.* A key let go stops the paddle at once:
  the 0.1 s ramp is for a press alone. No heartbeat: alone, an intent is written when it changes.
- *The press that starts a game launches nothing.*
- *What it says.* The banner reads `Level 2` between levels, `Paused` (alone it names nobody), `Get
  ready` while it counts down, `Game over`, `Press launch`, and `Click to play` with the gate shut,
  for the outermost document too.
- *A clash of keys* is marked on the arena's rows alone, not on the host's row with the same key.
- *The room* is `local` for the outermost document when nobody is in it, else, and for every mount,
  `local:<scope, with ':' for '.'>`, and `-2`, `-3`, ... after a name that is taken. cvcGL keeps
  `local` for the user who walks (`AppRuntime::keep_local_room`), who may come after the game
  started: there the outermost document's is named after its scope too.
- *A game starts once its document is set up:* its `state:` seeds and `init:` have run, for an
  application in its own process with all that `init:` wrote applied, and its levels are whole. An
  `init:` whose process stopped, or whose application was closed, before it ended or before all it
  wrote was applied runs again when the application opens next; one stopped by its own limit does
  not. The levels are read once: at most 1000, a text of at most 1024 characters for each, and a
  lazy dataset is asked for.
- *An application in its own process:* `{k: arena, scope, block, levels}` starts or replaces its
  game, or ends it when it has no block, and `{k: tick, frame, dt}` plays one frame of it, before
  the programs that the tick wakes. Ticks that come together are each played. Moving a running
  application with a game to another process, or to another ari (SH17h), is refused, and so is
  moving a whole document with one.
- *The camera and the walker* get neither the keys nor the gamepad while the outermost document's
  arena reads them (`Runtime::outer_arena_reads`, `AriRuntime::walk_gamepad`). A key or a button
  held as the arena starts reading counts for the game only once let go, and a button held as it
  stops counts for the walker only once let go. A key held then does not wait: its next auto-repeat
  is the camera's. The overlay lets go of the camera's keys at the next key or mouse event, not in
  the frame itself.
- *A relay's server document plays none* and says so, of its `load:` fragments' too. Nor does the
  outermost document when it has a world to walk; a mounted document with one plays its arena.
- *A block is short:* a text of it has at most 1024 characters and `bots:` at most 4 seats, and an
  application's own process is sent the keys the block has alone, so the message fits a frame of
  its pipe whatever the document writes beside them.
- *Moved to BK5:* tests 13, 15 and 16, the gate's half about the main canvas being shown, Controls
  rows of mounted arenas, `in_background: hold`, and a warning when a document's levels never come.
- *Known:* `levels: { rows: KEY }` of a key nobody ever writes waits for good, with no warning.
  While a mounted document's arena reads input, a walking user still gets the gamepad, and an
  application in front with a scene of its own has its camera moved by the keys of its paddle.

**BK4, the example.** `examples/ariadne/documents/canvas_tierwall.ari` (appendix B), with its
join panel, its *Main view* button and 6.2's grant tokens in `requires:`; `tierwall/sheet.png` and
the `arena_sheet` tool that makes it; `tierwall/tierwall_server.ari` for BK6, loaded and validated
here; `main_window: show: canvas` if CV5 has merged, a window canvas otherwise; `meta.min_libcvc`
set to the version BK3b ships in (at least 4.0.24; `CMakeLists.txt:15` is 4.0.23). Tests:

1. Its `tests:` block as ctest `ari_canvas_tierwall` (`src/ari/CMakeLists.txt:273-284`): no load
   warnings, seat 4 is `"you"`, level 1's digest, and with `bots: [4]` and automatic launch the
   score rises within 20 s.
2. `ari_validate_examples` (`src/ari/CMakeLists.txt:231-237`) and
   `ShippedExamplesDeclareWhatTheyNeed` (`src/cvc/tests/ariadne_loader_test.cpp:9352-9400`).
3. The fmt round trip.
4. The checked-in sheet's size and bands match 8.3's table.
5. Typing in the join panel's fields moves no paddle.
6. Loaded alone, it warns of no grant token, holding `delegate.keys` alone with `request.main_view`
   optional (spec 6126-6127), and its *Main view* request is `"granted"` and changes nothing (spec
   5151).
7. Mounted by a test slot that grants `delegate.keys` and not `request.main_view`, it opens holding
   `delegate.keys` (its movement is BK3b test 8's and BK5 test 4's), and its *Main view* request is
   `"refused"` (spec 5146; `ariadne.cpp:2025-2027`). Under a slot with no `grants:` the entry is
   refused, naming `delegate.keys` (spec 296, 314-316); under one that asks for it, it waits at
   `asking`, and a denial refuses it (spec 349-350).
8. A review step, not a test: the images of levels 1 and 2 are in the PR, checked against 3.12's
   list.

**BK5, the bar** (R12; needs CV4, CV5, CV6, SH20 and BK4). A golden of the still serve frame through
`kSharedDocuments` (`src/cvcGL/test/cvcgl_ari_golden.cpp:140-147`); `tierwall_sandboxed.ari` in the
docset; `arigl_web_tierwall.mjs`; the sheet in the browser's `preload`; the language bench document
of 10.4; a gallery entry in `examples/web/demos.json` and a terminal catalog entry in
`examples/ariadne/documents/shell_apps.json`. The measurements of 10.4 in the PR with the reference
machines, judged against 10.1's exit criterion. Tests:

1. The golden.
2. A sandboxed copy stays within the gate's writes a frame (the pattern of
   `AGroupsTranslateAFrameStaysWithinTheGate`, `ariadne_sandbox_canvas_test.cpp:285-297`).
3. A copy in the background gets no pad leaf and holds no key (its `ariadne.input.keys` never
   written, or `[]` once it stopped passing, 5.4), and does not move.
4. The sandboxed copy, whose document runs no `on_tick:`, put in front by *Show in the main view*
   with no press on the field (the docset document has a `front:` key; Q16, SH20 F1), gets its keys
   and pad leaves and moves its paddle; a rebinding made in the reader's Controls window moves it by
   the new key.
5. A mounted copy in front with its sheet missing: `<sub>.ariadne.main_window.status` reads `failed`
   with a reason at `<sub>.ariadne.main_window.error`, the banner shows, and the shell's own
   `ariadne.main_window.status` reads empty (8.5); in process, and for the `processes: own` copy
   read by a program in its process, as CV6's own test reads it.
6. Mounted with `request.main_view` granted, its *Main view* request is `"asked"` under the
   override's default, `ask` (SHELL 2079); the notice's Allow puts it in front with the focus (SH20
   F1), and its paddle moves with no press on the field.

**BK6, together over a relay** (needs BK4). arisrv builds the arena from a server document's
`arena:` block (next to `src/arisrv/main.cpp:2385-2393`); the room's `arena` rules section;
`arena_world`'s client role; the arena host's `world_link_host` in `ari`, arigl and arigl-web;
spectators and the client without the kernel; the hosting command in the guide. Tests,
`arena_world_test.cpp` (a server holon and two to four client holons on separate apps, latency and
jitter injected):

1. After reconciling snapshot T, a client's state at T equals the relay's bit for bit.
2. With bots only, there are no rollbacks.
3. With scripted peers, the rollbacks stay under a bound and the final hashes are equal.
4. A client's own paddle moves on the next frame.
5. Under 50 ms of jitter, a one-frame tap always launches on the relay.
6. Seats fill 4, 3, 2, 1 and a fifth watches; a leave within the hold keeps the seat with a bot in
   it, and after the hold it frees and the lanes re-lay.
7. A stalled client's lane is zeroed, then held by a bot; its next proposal takes it back.
8. A pause from one client pauses all and names who.
9. A level's end, a lost life and game over show on a client only after the snapshot that holds
   them.
10. A client without the kernel watches; a wrong level digest refuses prediction.
11. `world: #t` hands the user over and `relay-close` hands them back to the paused local game,
    unchanged; an ordinary `relay-open` does not hand over; a link down past 20 s returns the user.

End to end: a `relay_pair` test (`src/arisrv/CMakeLists.txt:380-449`) with
`arisrv --doc tierwall_server.ari` and two bot clients joining through the join panel's verbs and
ending at the relay's hash. Measured: snapshot bytes a second and tree writes a room step; the
fallback of 6.6 is designed only if the tree misses 30 Hz.

**BK7, couch play, the pointer and browser pads** (needs BK4; its browser-pad test needs BK5).
`SdlGamepad` opens up to four pads, still per host, in slots; the claiming and release rules of
5.6; local participants two to four with binding sets at `arena.controls.l2` to `l4`; the pointer
chase (Q12 (a)); `navigator.getGamepads` in arigl-web if BK2 found SDL3 does not deliver pads.
Tests:

1. Four fake pads (`pad_fn`) seat four players, each driving only its own lane.
2. A row's pad Change listens only to its slot's pad.
3. Unplugging a pad zeroes its player's axis at once and starts the hold; plugging one in claims
   the next slot.
4. Two apps each with their own pads.
5. A pointer drag moves the paddle through the same quantized axis.
6. In `arigl_web_tierwall.mjs`, a fake browser pad moves the paddle (when BK7 adds the browser
   path).

**BK8, Jolt debris** (J1; only when Joe asks; needs BK5). A client-only Jolt world for fragments;
`arena_bench` gains its Jolt case first.

## 16. Not in scope

- Sound: the canvas has none.
- Rubble (J2) and balls in Jolt (J3).
- Enemies, a level editor, online matchmaking (RM1's lobby).
- More than one game per relay.
- Couch players over a relay (6.12).
- Play in terminals by keys (10.6).
- A wasm or language guest for the kernel (WD7).
- A Controls-window UI for deadzone, scale, invert or ramp.
- Ball-to-ball collisions.
- A competitive mode.
- Recording games as input traces for users: `input_trace` watches `nav`, `nav_plant`, `run` and
  `world` by default (`docs/INPUT_TRACE.md:86-95`), and nothing records participants' intents
  (`world_trace.h:39-42`).

## 17. Risks

1. **The browser bar.** 60 fps in the browser is not yet shown for any canvas document: CI job
   160024204423 logged 18.31 ms a frame for `canvas.ari` and 37.09 ms for 2000 sprites in headless
   Chrome, and #2083 still promises browser times. The game draws about 120 instances. A miss keeps
   CV10 open (10.1).
2. **The holon seam** touches One World's core. It is additive (no arena, no change), its own PR
   (BK3a), and guarded by the existing holon tests and the plant gate.
3. **The sandboxed child** may not be able to host the arena host and a holon (BK3b test 9; Q15).
   As built, it can (BK3b).
4. **Tree snapshots at 30 Hz** are unmeasured against a path arisrv uses at 1 Hz (6.6).
5. **Bit-exactness** is fragile: one contracted multiply or libm call parts the runs; the gate
   catches it only for paths the scripts reach.
6. **Browser gamepads** rest on SDL3's Emscripten backend, outside libcvc, or on BK7's
   `navigator.getGamepads`.
7. **Stuck keys and short taps:** a terminal does not call `post_focus_lost` (arigl and arigl-web
   do since BK2); taps under a frame are lost; terminals have no key-ups.
8. **CV4, CV5 and CV6 are open;** BK5 waits for them, and BK4 falls back to a window canvas. SH20 is
   built (#2134): a copy the user puts in front has the focus, and plays, with no press on the field
   (5.4). A mounted copy's banner needs the picture status CV6 writes since 3667be5c4 (8.5).
9. **The name** is cleared only by BK0's search; until then every title-bearing file is BK4's and
   BK5's alone, so a rename stays cheap.

## 18. Not checked

Left for the implementer of the phase named:

- Whether a sandboxed, separate-process canvas document can run a holon, join a relay or host the
  arena host (BK3b test 9; BK6).
- How a widget edit in the reader reaches a sandboxed child's state, for a mounted arena's
  Controls rows (BK5).
- Whether a `processes: own` copy run in the browser's own process passes the same 2000-writes
  gate as a separate process (BK5).
- Where the cvcGL pad hand-off meets the core arena host through AriRuntime and AppRuntime (BK2,
  BK3b).
- Whether a headless `arisrv` accepts a document that requires `canvas`; the relay gets its own
  document, which does not (BK6).
- How fast the tree replicates 30 Hz relay writes to clients (BK6).
- SDL3's gamepad support in arigl-web (BK2).
- The name in stores and trademark registers (BK0).
- Whether the shell's `<sub>.ariadne.focused` reaches a `processes: own` copy's process, where its
  pause and banner read it (3.8, 8.6); the picture status the shell writes in the same scope does
  ((cv6) `src/cvc/tests/ariadne_sandbox_canvas_test.cpp:475-505`) (BK5, SH20).
- How ImGui reports the focus after a click in the menu bar or on the bell's notice, which SH20 F3
  counts as moving none ((cv6) `src/cvcGL/ariadne/ImGuiBackend.cpp:2146`) (BK3b, SH20).
- The open canvas branches may change before they merge; their citations are at the heads named
  in the preamble.
- Citations in files that #2074, #2095 and #2100 did not change were read at 02727ef57; a sample
  was read again at 62bfc9350 and matched. Every citation in the files they did change was read
  again at 62bfc9350.

## 19. How this was made

Three designs were scored against Joe's ask (R1 to R12), reuse of what exists, how little new
mechanism each adds, the correctness of its kinematics and netcode, testability, the 60 fps and
writes-a-frame bar, and clarity. The reuse-first design won: it meets every requirement, keeps
the intent wire unchanged, and leans on One World's holon rather than beside it. From the
document-first design it took bots inside the step, the pass bonus, ball colours by last toucher,
each batch's band by `clip`, and a fallback carrier for snapshots; from the core-first design, the
seam-corner rule, constants carried as numbers, a recorded script in the gate, and attract mode.

A check of every claim against the code then found what this text corrects: the `paddle` scheme
kept out of `default_control_schemes()`; the arena's rows added and seeded in `add_keys`, after
the saved settings are restored; the axis in `steer` with its sign; launch held, not an edge; the
kernel owning seats and pause through control events; acknowledged stamps in the replay; bricks
written only on snapshot ticks; the hand-over by world link only; the holon seam before the
statics return; the gate's CMake and CI wiring; rates limited to what the gate runs; timings in
seconds; anti-loop and stall rules; phase changes shown once confirmed; lanes by rank with seats
keeping their colours; the level generator's bounded draws, named stream and band checks; a
generated sheet; host-written sizes; and the name. Master moved from 02727ef57 to 62bfc9350 during
the work (#2074, #2095, #2100), and the citations were moved with it.

## Appendix A. Draft specification text: `arena:`

For ARIADNE_SPEC.md §8, moved by BK3b, adjusted to what it builds; `ariadne_schema_test` keeps the
spec and the schema in step (canvas 8). The §6.1 it cites is the focus section SH20 adds to the
spec.

> #### `arena:`
>
> **Schema:** `$defs/arena`.
>
> A 2D game world that a native kernel runs. The host runs it in a local holon, in whole steps on
> the holon's clock, with the user as a participant. A relay running the document with
> `arisrv --doc` runs it for its room and publishes it as the room's arena section. A document has
> at most one `arena:` and lists `arena` in `requires:`, and `delegate.keys` to take the user's
> input when it is mounted. A document that also has a world to walk runs the world, and the
> reader warns that the arena is ignored.
>
> - `kind:` the kernel, `name@version`. This build runs `bricks@1`. An unknown kernel is a load
>   warning naming the kernels the build runs, and the document runs without an arena.
> - `plant:` `kinematic` (the default). Other plants are named here when they exist.
> - `hz:` steps a second: 60, 120 (the default) or 240. A relay whose room runs at another rate
>   refuses the arena with a warning.
> - `seats:` 1 to 4 (default 4). Seats fill from the highest number down; lanes go by rank, the
>   highest-numbered occupied seat in the bottom lane.
> - `start:` `play` (the default): the user takes a seat at load. `attract`: every seat is a bot
>   until the user's first launch, which restarts at level 1 with the user seated.
> - `levels:` `{generator: bricks_levels@1, seed: N}`, or `{rows: KEY}` naming a state key that
>   holds hand-made levels.
> - `rules:` overrides of the kernel's defaults, by name: `lives`, `paddle_w`, `goalie_scale`,
>   `ball_r`, `brick_w`, `brick_h`, `ball_speed`, `ball_min`, `ball_max`, `paddle_speed`,
>   `angle_k`, `min_vy_share`, `serve_balls` (1 or 2), `autolaunch_s`, `hold_s`, `stall_s`,
>   `unstick_s`, `unstick_cos`, `unstick_sin`, `split_cos`, `split_sin`. Times are in seconds.
> - `bots:` the seats a built-in player drives for the whole game, never given to a player.
> - `controls:` `{group: TEXT}`: the heading of the `paddle` scheme's rows in the Controls window.
>   The bindings are stored at `arena.controls.l<n>.keys.<action>` and
>   `arena.controls.l<n>.pad.<action>` and changed there. List `arena.controls` under `saved:` to
>   keep changes.
> - `draw:` `{bind: KEY, shapes: {...}, frames: {...}}`: the canvas subtree, the shapes the host
>   writes (`balls`, `paddles`, `goalie`, `bricks`, `lanes`, `tags`, `score`, `lives`, `level`,
>   `banner`) and the sheet's frame numbers. The host writes only `at`, `frames`, `alphas`, `w`,
>   `h`, `visible` and `text`; everything else about a shape is the document's.
>
> The host keeps `arena.status.*` (`seats`, `score`, `lives`, `level`, `phase`, `digest`) as plain
> leaves when they change. It reads the user's input only while the document holds `delegate.keys`
> and has the focus (§6.1), and, when it draws to the main window's canvas, while that canvas is
> shown. A mounted document holds the token only when its `requires:` lists it and it is granted
> (§4.4, *Grants*), has the focus while its application is the focused one (§6.1), and is shown
> while it is in front (`front:`). The outermost document holds the token alone (§11.9), has the
> focus while no application has it, and is shown while the main window draws its own canvas:
> `show: canvas` with a `canvas.bind`, on a host with colour, and no application in front
> (`front:`). The host writes `ariadne.input.keys` and `ariadne.input.pads.<slot>` into the
> document's scope whether or not it has `on_tick:`, and into a mounted document's only while it
> passes this gate (`[]` and empty pad leaves once as it stops passing).

And in §8.3's `on_key:`, after `ariadne.input.keys` (spec 970-974):

> `ariadne.input.pads.<slot>` holds, for each pad the host has in a slot, a JSON object of its
> inputs that are not zero: buttons 1, triggers 0 to 1, sticks -1 to 1, under the names of the
> Controls window's pad Change. `ariadne.input.pad` is slot 0. Each is written when it changes, in
> the same scopes as `ariadne.input.keys`, and only into a scope that holds `delegate.keys` and has
> the focus (§6.1): the outermost document's while no application has it, a mount's while it does.

And in §11.9's capability tokens (spec 6128-6135): `arena`, "an `arena:` block runs (the arena
host is built in)".

## Appendix B. A sketch of the example document

A sketch only; BK4 writes the real document against the spec, with every shape and widget key
checked (spec 3743-3820, §10). `min_libcvc` is filled in at BK4 with the version BK3b ships in.

```yaml
# canvas_tierwall.ari: Tierwall, a co-operative brick-breaker in up to four lanes.
# Shows: the canvas, main_window: show: canvas, arena: (BK3b), saved:.
# Sheet bands: bricks 0,0,512,64; paddles 0,64,512,32; goalie 0,96,512,32; balls 0,128,256,64.
# The sheet is made by: arena_sheet tierwall/sheet.png
# Run: arigl run canvas_tierwall.ari
# Host a game: arisrv --doc tierwall/tierwall_server.ari --room tierwall
meta:
  name: Tierwall
  min_libcvc: 4.0.24
# delegate.keys for its input when mounted; request.main_view, optional, only for the Main view
# button's own request (6.2).
requires:
  - canvas
  - arena
  - delegate.keys
  - {name: request.main_view, optional: true}
saved: [arena.controls]
arena:
  kind: bricks@1
  plant: kinematic
  hz: 120
  start: play
  levels: {generator: bricks_levels@1, seed: 7301}
  controls: {group: Tierwall}
  draw:
    bind: game
    shapes: {balls: balls, paddles: paddles, goalie: goalie, bricks: bricks, lanes: lane,
             tags: tag, score: score, lives: lives, level: level, banner: banner}
    frames: {brick: [0, 1, 2, 3, 4, 5], cracked: [6, 7], steel: 8, split: 9, paddle: 0,
             flash: 4, goalie: 0, rescue: 4, ball: 0, neutral: 4, fast: 8}
state:
  net: {endpoint: "", room: tierwall, link: ""}
  game:
    shapes:
      bg: {kind: rect, x: 0, y: 0, w: 24, h: 32, fill: "#11151c", z: 0}
      bricks: {kind: sprites, src: "file://tierwall/sheet.png", clip: "0,0,512,64",
               sheet: "8,2", sampling: nearest, z: 2}
      paddles: {kind: sprites, src: "file://tierwall/sheet.png", clip: "0,64,512,32",
                sheet: "4,2", sampling: nearest, z: 3}
      goalie: {kind: sprites, src: "file://tierwall/sheet.png", clip: "0,96,512,32",
               sheet: "4,2", sampling: nearest, z: 3}
      balls: {kind: sprites, src: "file://tierwall/sheet.png", clip: "0,128,256,64",
              sheet: "8,2", sampling: nearest, z: 4}
      score: {kind: text, x: 0.5, y: 31.2, text: "0", size: 18, z: 5}
      # lane1..lane4, tag1..tag4, lives, level and banner follow the same pattern; the host
      # writes the batches' w and h from the rules
main_window:
  show: canvas
  canvas: {bind: game, view: [0, 0, 24, 32], fit: contain, y_up: true}
# The join panel (BK4 writes it against spec §10): a small window with fields bound to
# net.endpoint and net.room, and three buttons whose programs are (guide 11430-11433; spec 5146,
# 5151):
#   Join:  (state-set "net.link" (relay-open (state-get "net.endpoint")
#                                 (dict "room" (state-get "net.room") "world" #t)))
#   Leave: (relay-close (state-get "net.link"))
#   Main view: (app-request-view "main"), "granted" and nothing done alone; mounted, the
#              shell's answer, "refused" without request.main_view
tests:
  seated_alone: |
    (assert (= (state-get "arena.status.seats.s4") "you"))
```
