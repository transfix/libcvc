/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_AVATAR_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_AVATAR_H__

#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/avatar_physics.h> // avatar_energy_policy
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
namespace conference {

// ----------------
// Avatar looks: a server-supplied catalog, one choice per participant
// ----------------
// Every client draws an avatar the same way for every viewer, its own included: the look comes
// from the room tree, never from who is looking. The relay supplies what can be worn (the
// catalog); each participant picks from it; every renderer resolves a choice through the catalog,
// so a choice the catalog does not offer draws as the default.
//
//   conf.rooms.<room>.avatars.rev                       bumped by every catalog write (written
//   last) conf.rooms.<room>.avatars.colors.<id>.{present, order, label, auto, color.{r,g,b}}
//   conf.rooms.<room>.avatars.accessories.<id>.{present, order, label, parts.count,
//       parts.<i>.{shape, size.{x,y,z}, radius, pos.{x,y,z}, tint, color.{r,g,b}}}
//   conf.rooms.<room>.participants.<pid>.avatar.{color, accessory}   ids, written by <pid> itself
//
// AUTHORITY: the relay is the sole writer of avatars.* (a client may write only its own
// participant subtree; room_write_gate). A participant writes only its own avatar.* choice, which
// is cosmetic: the body the physics simulates is its archetype's (room_rules.h), whatever is worn.
// Ids must not contain cvc::state::SEPARATOR (std::invalid_argument otherwise).

// The default archetype's body, in metres (world_rules.h: a 0.5 x 0.5 x 1.7 m person): a box
// standing on its pose (base at the pose's z), its front +X in the avatar's frame. The catalog's
// accessories are designed on it; fitting them to another archetype is WD6's (ARIADNE_WORLDS.md).
constexpr float kAvatarWidth = 0.5f;
constexpr float kAvatarHeight = 1.7f;

// What an accessory may occupy, in the avatar's frame from its feet (x forward, z up): the default
// body grown 0.15 m on every side and 0.3 m on top. A part reaching outside is dropped when a look
// is resolved, so no catalog can draw a figure much bigger than the body it collides as.
constexpr float kAccessoryReach = 0.5f * kAvatarWidth + 0.15f;
constexpr float kAccessoryTop = kAvatarHeight + 0.3f;
// At most this many parts per accessory; the rest are dropped.
constexpr std::size_t kMaxAccessoryParts = 6;

// One piece of an accessory: a box (SIZE, edge lengths) or a sphere (RADIUS), centred at POS from
// the avatar's feet. TINT colours it: "body" (the avatar's colour), "visor" (the visor's), or
// "rgb" (COLOR).
struct avatar_part {
  std::string shape = "box"; // "box" or "sphere"
  float size[3] = {0.1f, 0.1f, 0.1f};
  float radius = 0.05f;
  float pos[3] = {0.0f, 0.0f, kAvatarHeight};
  std::string tint = "body";
  float color[3] = {1.0f, 1.0f, 1.0f};
};

// A body colour: a fixed COLOR, or AUTOMATIC -- a hue every client derives from the participant's
// id (auto_avatar_color), so people who never chose still look different from one another.
struct avatar_color_option {
  std::string id, label;
  bool automatic = false;
  float color[3] = {0.8f, 0.8f, 0.8f};
};

struct avatar_accessory_option {
  std::string id, label;
  std::vector<avatar_part> parts; // none: nothing worn
};

// What a room offers, in the order its pickers list it. The first of each list is the default.
struct avatar_catalog {
  std::vector<avatar_color_option> colors;
  std::vector<avatar_accessory_option> accessories;

  bool empty() const { return colors.empty() && accessories.empty(); }
  // The option with this id or, failing that, this label; null if none.
  const avatar_color_option *find_color(const std::string &id_or_label) const;
  const avatar_accessory_option *find_accessory(const std::string &id_or_label) const;
};

// conf.rooms.<room-id>.avatars
std::string room_avatars_path(const std::string &room_id);

// The catalog revision: 0 when none was ever written, then +1 per write.
std::uint64_t avatar_catalog_revision(cvc::app &app, const std::string &room_id);

// Write the whole catalog. Options present before but absent now are removed (a delete each).
void write_avatar_catalog(cvc::app &app, const std::string &room_id, const avatar_catalog &c);

// Read the catalog (present options only, in their written order). Empty if none was written.
avatar_catalog read_avatar_catalog(cvc::app &app, const std::string &room_id);

// What the relay offers by default: an automatic colour (the default), ten named colours, and a
// few accessories inside the envelope -- none (the default), a cap, a top hat, an antenna, a
// crest, a halo and a backpack.
avatar_catalog default_avatar_catalog();

// Seed ROOM-ID with the default catalog if it has none yet. Idempotent. True if it seeded.
bool seed_avatar_catalog(cvc::app &app, const std::string &room_id);

// A participant's choice: option ids ("" = the default).
struct avatar_choice {
  std::string color, accessory;
};

// PID's choice, as written under its own participant subtree (both "" if never written).
avatar_choice read_avatar_choice(cvc::app &app, const std::string &room_id, const std::string &pid);

// Write PID's choice (its own subtree only: what a client calls for itself).
void write_avatar_choice(cvc::app &app, const std::string &room_id, const std::string &pid,
                         const avatar_choice &choice);

// The hue PID gets with the automatic colour: FNV-1a of the pid on the hue circle at fixed
// saturation and value, so every client derives the same colour from the same id.
void auto_avatar_color(const std::string &pid, float out[3]);

// What to draw: the body and visor colours and the accessory's parts, each part's colour
// resolved from its tint. KEY changes whenever anything drawn would, for a renderer to rebuild on.
struct avatar_look {
  float body[3] = {0.8f, 0.8f, 0.8f};
  float visor[3] = {0.08f, 0.09f, 0.12f};
  std::vector<avatar_part> parts; // tint already applied to color; inside the envelope
  std::string color_id, accessory_id;
  std::string key;
};

// Resolve CHOICE through CATALOG for PID: an id (or label) the catalog lacks falls back to its
// first option; an empty catalog gives the automatic colour and nothing worn. Parts outside the
// envelope (kAccessoryReach, kAccessoryTop) and past kMaxAccessoryParts are dropped.
avatar_look resolve_avatar_look(const avatar_catalog &catalog, const avatar_choice &choice,
                                const std::string &pid);

// Whether PART lies wholly inside the accessory envelope.
bool avatar_part_fits(const avatar_part &part);

// ----------------
// Each avatar's reserve (ARIADNE_CONFERENCE_ROADMAP.md §5k)
// ----------------
//   conf.rooms.<room>.participants.<pid>.energy.{reserve, server_tick}   relay-owned
//
// The policy every avatar spends under is a section of the world's rules (room_rules.h:
// avatars.policy). The relay publishes each avatar's reserve beside its pose; the owner's client
// corrects its prediction to it (holon::apply_authoritative_reserve) and shows it as stamina.

// PID's reserve (J) as of SERVER_TICK, written by the relay. Each leaf journals one mutation when
// it changes and none when it does not.
void write_avatar_reserve(cvc::app &app, const std::string &room_id, const std::string &pid,
                          double joules, std::uint64_t server_tick);
// False when the relay has published none for PID.
bool read_avatar_reserve(cvc::app &app, const std::string &room_id, const std::string &pid,
                         double &joules, std::uint64_t &server_tick);

// ----------------
// The room's shared reserve (ARIADNE_WORLDS.md section 18.13)
// ----------------
//   conf.rooms.<room>.avatars.shared_reserve.{level, share, server_tick}   relay-owned
//
// What every battery refills from (avatar_shared_policy; its policy rides the policy section,
// room_rules.h). The relay publishes its level (J) and the share of each battery's ask its last
// refill gave (1 while it holds enough): a client grants its own prediction that share, and the
// Avatar window shows the level.
void write_shared_reserve(cvc::app &app, const std::string &room_id, double level, double share,
                          std::uint64_t server_tick);
// False when the relay has published none.
bool read_shared_reserve(cvc::app &app, const std::string &room_id, double &level, double &share,
                         std::uint64_t &server_tick);

// ----------------
// A robot's draw (humanoid@1, docs/MUJOCO.md "Energy")
// ----------------
//   conf.rooms.<room>.participants.<pid>.energy.robot.{power, peak, motors, copper, idle, charged,
//                                                      distance, time, mass}   relay-owned
//
// What the robot the relay runs for PID draws, for its owner's Avatar window: a client that does
// not run the robot itself has only a box standing in for it (avatar_kind::robot_stand_in), which
// books nothing. Written every half second of the world's time, never for a person.

struct avatar_robot_energy {
  double power = 0.0;        // W over the last drive
  double peak = 0.0;         // W, the most over a drive
  double motors = 0.0;       // J: the joints' positive mechanical work since it joined...
  double copper = 0.0;       // ...their windings' loss...
  double idle = 0.0;         // ...and the idle draw (avatar_ledger's robot_* lines)
  double charged = 0.0;      // J of that the reserve paid (0: shown, not charged)
  double distance = 0.0;     // m it walked
  double time = 0.0;         // s
  double mass = 0.0;         // kg, its model's
  double ran = 0.0;          // J of what it drew while running (avatar_ledger::ran)...
  double ran_distance = 0.0; // ...and the metres it ran
  double drawn() const { return motors + copper + idle; }
};
// A robot's figures from its avatar's energy (robot_mass 0: none, all 0).
avatar_robot_energy avatar_robot_energy_of(const avatar_energy &e);
// Each leaf rounded (W and J whole, m to the cm, s to the tenth, kg to the tenth); a leaf journals
// one mutation when it changes.
void write_avatar_robot_energy(cvc::app &app, const std::string &room_id, const std::string &pid,
                               const avatar_robot_energy &r);
// False when the relay has published none for PID.
bool read_avatar_robot_energy(cvc::app &app, const std::string &room_id, const std::string &pid,
                              avatar_robot_energy &out);

// ----------------
// Each avatar's motion (walker@2, ARIADNE_WORLDS.md section 18.10, OW9c)
// ----------------
//   conf.rooms.<room>.participants.<pid>.motion   "walking" | "wading" | "swimming", relay-owned
//
// What its controller is doing in the water, for drawing it (a swimmer lies forward). The relay
// writes it when it changes; never for an avatar that has only walked, so a dry world's tree is
// as it was.

void write_avatar_motion(cvc::app &app, const std::string &room_id, const std::string &pid,
                         avatar_motion motion);
// False when the relay has published none for PID (it has only walked), or one this build does
// not know.
bool read_avatar_motion(cvc::app &app, const std::string &room_id, const std::string &pid,
                        avatar_motion &out);

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_ROOM_AVATAR_H__
