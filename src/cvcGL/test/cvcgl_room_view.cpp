// H1 slice 6: cvc::gl::ariadne::room_view — the conference room in 3D, offscreen. The room scene
// from the replicated tree is realized (and re-realized on a revision change, and on a restarted
// relay's revision 1 under another epoch), avatar markers
// follow a client holon's participants and poses, a local reconcile jump is eased (no visible
// step), the key -> intent mapping walks and strafes relative to the avatar's facing, the visor
// turns with the facing, a pixel picks the ground point under it, a participant whose pose is not
// known yet has no marker (and the local avatar appears at its first pose without gliding in), the
// room's mesh objects are LOD ladders whose rung follows the camera every frame (one build for one
// asset, kept across a re-realize; the default room has none), the room's entities are drawn
// from a client's playout of them (built from their identity, posed, rebuilt on a change, gone
// when dropped) and addressed by name (the entity:<name> alias, following a rename and a rebuild)
// and by tag (entity_tagged, with set_entity_tags: the tags plus team<N>), and teardown removes
// every node and alias room_view made.
#include "../../cvc/tests/temp_path.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/conference/room_avatar.h>
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_join
#include <cvc/ariadne/conference/room_scene.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h>  // entity_playout, world_replica, show_relay_seas
#include <cvc/ariadne/humanoid_pose.h> // a G1's joint block
#include <cvc/ariadne/humanoid_skin.h> // a character over it
#include <cvc/ariadne/loader.h>      // have_yaml
#include <cvc/ariadne/scene_water.h> // the drawn sea's keyframe and time
#include <cvc/ariadne/scene_world.h> // the replica's world
#include <cvc/ariadne/section.h> // section_epoch, section_stamp
#include <cvc/ariadne/world_rules.h> // register_world_block
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/LodGraphicsNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/extensions.h> // the water node, the world renderer
#include <cvc/gl/ariadne/room_view.h>
#include <cvc/lod/select.h>
#include <cvc/physics/field.h> // a pool for the swimmer
#include <cvc/state/state.h> // the relay's scene leaves, ingested by hand
#include <cvc/volume/volume.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <vtkCamera.h>
#include <vtkMatrix4x4.h>
#include <vtkRenderer.h>

using cvc::ariadne::avatar_intent;
using cvc::ariadne::holon;
using cvc::ariadne::holon_role;
using cvc::gl::LodGraphicsNode;
using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;
using cvc::gl::ariadne::heading_yaw;
using cvc::gl::ariadne::intent_from_keys;
using cvc::gl::ariadne::room_view;
using cvc::physics::body_state;
using cvc::physics::vec3;
namespace rs = cvc::ariadne::conference;

static int fails = 0;
static void chk(bool ok, const std::string &w) {
  printf("  %s  %s\n", ok ? "PASS" : "FAIL", w.c_str());
  if (!ok)
    ++fails;
}
static bool near(double a, double b, double tol = 1e-6) { return std::fabs(a - b) < tol; }

static bool node_xyz(SceneGraph &sg, const std::string &id, double out[3]) {
  std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics(id);
  if (!n)
    return false;
  const vtkMatrix4x4 *m = n->getTransform();
  out[0] = m->GetElement(0, 3), out[1] = m->GetElement(1, 3), out[2] = m->GetElement(2, 3);
  return true;
}

static std::shared_ptr<LodGraphicsNode> lod_node(SceneGraph &sg, const std::string &id) {
  return std::dynamic_pointer_cast<LodGraphicsNode>(sg.getGraphics(id));
}

// A relay's room scene reaching a client: a snapshot ingest writes every leaf the relay has and
// deletes none, so what an earlier relay wrote stays beside it.
static void ingest_path(cvc::app &relay, cvc::app &client, const std::string &path) {
  cvc::state *scene = relay.root().findDescendant(path);
  if (!scene)
    return;
  for (const std::string &full : scene->children())
    if (cvc::state *n = relay.root().findDescendant(full); n && n->children().empty())
      client.root()(full).value(n->value());
}
static void ingest_scene(cvc::app &relay, cvc::app &client, const std::string &room) {
  ingest_path(relay, client, rs::room_scene_path(room));
}

// Aim the view's camera (what room_view's LOD selection reads) from EYE at FOCAL, Z up.
static void look(SceneRenderer &view, const double eye[3], const double focal[3]) {
  vtkCamera *cam = view.renderer()->GetActiveCamera();
  cam->SetPosition(eye[0], eye[1], eye[2]);
  cam->SetFocalPoint(focal[0], focal[1], focal[2]);
  cam->SetViewUp(0.0, 0.0, 1.0);
}

int main() {
  cvc::app app;
  app.properties("system.log_verbosity", "0");

  // ── keys -> intent, relative to the avatar's facing ──────────────────────
  {
    const double kPi = 3.14159265358979323846;
    avatar_intent w = intent_from_keys(true, false, false, false, 0.0, 2.0); // facing +x
    chk(near(w.move.x, 2.0) && near(w.move.y, 0.0) && near(w.move.z, 0.0) && near(w.yaw, 0.0),
        "W walks along the facing, and the intent carries it");
    avatar_intent d = intent_from_keys(false, false, false, true, 0.0, 2.0);
    chk(near(d.move.x, 0.0) && near(d.move.y, -2.0), "D strafes right of the facing (-y here)");
    avatar_intent s = intent_from_keys(false, true, false, false, 0.5 * kPi, 2.0); // facing +y
    chk(near(s.move.x, 0.0) && near(s.move.y, -2.0) && near(s.yaw, 0.5 * kPi),
        "S backs away, still facing the same way");
    avatar_intent a = intent_from_keys(false, false, true, false, 0.5 * kPi, 2.0);
    chk(near(a.move.x, -2.0) && near(a.move.y, 0.0), "A strafes left of the facing (-x here)");
    avatar_intent wd = intent_from_keys(true, false, false, true, 0.0, 2.0);
    chk(near(std::hypot(wd.move.x, wd.move.y), 2.0) && wd.move.x > 0 && wd.move.y < 0,
        "a diagonal is normalized, not faster");
    avatar_intent ws = intent_from_keys(true, true, false, false, 1.0, 2.0);
    chk(near(ws.move.x, 0.0) && near(ws.move.y, 0.0) && near(ws.yaw, 1.0),
        "opposing keys cancel, and standing still keeps the facing");
    const double eye[3] = {-10, 0, 5}, focal[3] = {0, 0, 0};
    chk(near(heading_yaw(eye, focal), 0.0), "heading_yaw: the view along +x is yaw 0");
    const double top[3] = {0, 0, 10}, down[3] = {0, 0, 0};
    chk(near(heading_yaw(top, down), 0.5 * kPi), "heading_yaw: straight down is +Y");
  }

  // ── the facing reaches the avatar's rotation ─────────────────────────────
  {
    cvc::ariadne::avatar_sim sim;
    avatar_intent in;
    in.yaw = 0.5 * 3.14159265358979323846;
    sim.step(in, 1.0 / 60.0);
    const cvc::physics::quat q = sim.state().rotation;
    chk(near(q.w, std::sqrt(0.5)) && near(q.z, std::sqrt(0.5)) && near(q.x, 0.0) && near(q.y, 0.0),
        "the sim faces the intent's yaw (a turn about +Z)");
  }

  // ── the camera's held keys are what the host reads for the avatar ─────────
  {
    cvc::gl::CameraController c(app, "room_keys.camera");
    c.keyDown("W");
    c.keyDown("Up");
    chk(c.keyHeld("w") && c.keyHeld("W") && c.keyHeld("Up"), "keyHeld sees held keys, any case");
    c.keyUp("w");
    chk(!c.keyHeld("w") && c.keyHeld("Up"), "and their release");
    c.releaseHeldKeys(); // what the UI overlay does when it takes the keyboard
    chk(!c.keyHeld("Up"), "and the drop when a UI takes the keyboard");
  }

  // ── the room scene: realized, then re-realized on a revision change ───────
  {
    SceneGraph sg(app, "room_scene");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    rs::seed_default_scene(app, "r");
    // The default room has no lights (its rig is the client document's); a room MAY carry its own,
    // and room_view realizes them like the objects.
    {
      rs::room_scene_env env = rs::default_scene_env();
      cvc::ariadne::SceneLight sun;
      sun.id = "sun";
      env.lights.push_back(sun);
      rs::write_scene_env(app, "r", env);
    }
    {
      room_view rv(view, app, "r", "A", sg.getStatePrefix());
      rv.update(h, 1.0 / 60.0);
      chk(rv.realized_stamp().same(rs::scene_stamp(app, "r")), "realized the current revision");
      chk(sg.getGraphics("room_ground") != nullptr, "the ground is in the scene graph");
      chk(sg.getGraphics("room_ref") != nullptr, "the reference box is in the scene graph");
      chk(sg.getGraphics("room_sun") != nullptr, "the sun light is in the scene graph");
      double ref[3];
      chk(node_xyz(sg, "room_ref", ref) && near(ref[2], 0.5, 1e-4), "the box stands on the ground");

      rs::remove_scene_object(app, "r", "ref");
      rv.update(h, 1.0 / 60.0);
      chk(sg.getGraphics("room_ref") == nullptr, "a removed object leaves the graph");
      chk(sg.getGraphics("room_ground") != nullptr, "the rest is re-realized");
      chk(sg.getGraphics("room_sun") != nullptr, "the light too (not duplicated or lost)");
    }
    chk(sg.getGraphics("room_ground") == nullptr && sg.getGraphics("room_sun") == nullptr,
        "teardown removes the room's nodes and lights");
  }

  // ── a restarted relay's world: revision 1 again, under another epoch ─────
  // A relay's tree starts empty, so one that restarts with another world writes it at the revision
  // the view already holds from the old relay, and never removes what only the old world had (it
  // never knew those ids). The epoch tells the two runs apart.
  {
    SceneGraph sg(app, "room_restart");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    cvc::app old_relay, new_relay;
    rs::room_world world{rs::default_scene_env(), rs::default_scene_objects()};
    cvc::ariadne::SceneNode pillar = world.objects[1];
    pillar.id = "pillar";
    pillar.position[0] = pillar.position[1] = 6.0f;
    world.objects.push_back(pillar);
    const cvc::ariadne::section_stamp first = rs::write_room_world(old_relay, "restart", world);
    ingest_scene(old_relay, app, "restart");
    room_view rv(view, app, "restart", "A", sg.getStatePrefix());
    rv.update(h, 1.0 / 60.0);
    double ref[3];
    chk(first.rev == 1 && rv.realized_stamp().same(first) && node_xyz(sg, "room_ref", ref) &&
            near(ref[0], 0.0, 1e-4) && sg.getGraphics("room_pillar") != nullptr,
        "the first relay's world is realized at revision 1");

    world.objects.pop_back(); // the new relay's world has no pillar
    for (cvc::ariadne::SceneNode &o : world.objects)
      if (o.id == "ref")
        o.position[0] = 3.0f; // and its box elsewhere
    const cvc::ariadne::section_stamp restarted = rs::write_room_world(
        new_relay, "restart", world, cvc::ariadne::section_epoch(old_relay) ^ 1);
    ingest_scene(new_relay, app, "restart");
    chk(restarted.rev == first.rev && restarted.epoch != first.epoch,
        "the restarted relay writes the same revision under another epoch");
    rv.update(h, 1.0 / 60.0);
    chk(rv.realized_stamp().same(restarted) && node_xyz(sg, "room_ref", ref) &&
            near(ref[0], 3.0, 1e-4),
        "the view realizes the new relay's world");
    chk(sg.getGraphics("room_pillar") == nullptr,
        "and not the old relay's pillar, though the tree still holds it");
  }

  // ── a world link's room that runs the host's own document draws none of its scene ─────
  // (set_host_document): the relay built the scene from that document, so the host draws all of
  // it, an unnamed light (the relay's light_1) included. Decided at each update until the room
  // first draws its scene: while it has no world_source no scene is drawn, and once it has drawn
  // one that decision is kept, so a drawn scene is never taken down to leave it to the host.
  {
    SceneGraph sg(app, "room_host_doc");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    cvc::app relay;
    // The relay's world, as it publishes a document's (room_world_from_scene): an unnamed light
    // becomes light_1, which the host's own copy of the document does not call it.
    cvc::ariadne::Scene doc;
    doc.nodes = rs::default_scene_objects();
    doc.lights.emplace_back();
    doc.has_background = doc.background_gradient = true;
    const rs::room_world world = rs::room_world_from_scene(doc);
    rs::write_room_world(relay, "own", world);
    ingest_scene(relay, app, "own");
    vtkRenderer *ren = view.renderer();
    ren->SetGradientBackground(false);
    ren->SetBackground(0.09, 0.10, 0.12); // the host's own
    const auto host_background = [ren] {
      double c[3];
      ren->GetBackground(c);
      return !ren->GetGradientBackground() && near(c[0], 0.09, 1e-6) && near(c[2], 0.12, 1e-6);
    };
    const auto room_scene_drawn = [&sg] {
      return sg.getGraphics("room_ground") != nullptr && sg.getGraphics("room_light_1") != nullptr;
    };
    const auto none_drawn = [&sg] {
      return sg.getGraphics("room_ground") == nullptr && sg.getGraphics("room_ref") == nullptr &&
             sg.getGraphics("room_light_1") == nullptr;
    };
    room_view rv(view, app, "own", "A", sg.getStatePrefix());
    rv.set_host_document("abc");
    rv.update(h, 1.0 / 60.0);
    chk(none_drawn() && !rv.host_draws_scene() && host_background(),
        "host document: no world_source yet, so no scene is drawn and the background is the "
        "host's");
    rs::write_room_world_source(relay, "own", {"doc.ari", "abc"});
    ingest_path(relay, app, rs::room_world_source_path("own"));
    rv.update(h, 1.0 / 60.0);
    chk(rv.host_draws_scene() && none_drawn() && host_background(),
        "the room runs the host's document: none of its scene is drawn, the background is the "
        "host's");
    rv.set_host_document("");
    rv.update(h, 1.0 / 60.0);
    chk(!rv.host_draws_scene() && room_scene_drawn() && ren->GetGradientBackground(),
        "no host document: the room draws its scene, its unnamed light and background included");
    rv.set_host_document("abc");
    rv.update(h, 1.0 / 60.0);
    chk(!rv.host_draws_scene() && room_scene_drawn() && ren->GetGradientBackground(),
        "the host's document again after drawing: the room keeps its scene (nothing taken down)");
  }
  {
    SceneGraph sg(app, "room_host_other");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    cvc::app relay;
    cvc::ariadne::Scene doc;
    doc.nodes = rs::default_scene_objects();
    rs::write_room_world(relay, "other", rs::room_world_from_scene(doc));
    ingest_scene(relay, app, "other");
    rs::write_room_world_source(relay, "other", {"doc.ari", "abc"});
    ingest_path(relay, app, rs::room_world_source_path("other"));
    room_view rv(view, app, "other", "A", sg.getStatePrefix());
    rv.set_host_document("another");
    rv.update(h, 1.0 / 60.0);
    chk(!rv.host_draws_scene() && sg.getGraphics("room_ground") != nullptr,
        "another document: the room draws its scene");
  }

  // ── avatars follow the holon; a local correction is eased ────────────────
  {
    SceneGraph sg(app, "room_avatars");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    body_state a0, b0;
    a0.position = vec3{4.0, 0.0, 0.0};
    b0.position = vec3{0.0, 4.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    h.add_participant("B", /*local=*/false, b0);
    const double dt = h.clock().fixed_dt();
    {
      room_view rv(view, app, "empty", "A", sg.getStatePrefix());
      h.advance(dt);
      rv.update(h, dt);
      double pa[3], pb[3], self[3];
      chk(node_xyz(sg, "avatar_A", pa) && near(pa[0], 4.0) && near(pa[2], 0.85, 1e-4),
          "the local avatar's marker stands at its pose");
      chk(node_xyz(sg, "avatar_B", pb) && near(pb[1], 4.0), "a peer's marker stands at its pose");
      chk(rv.self_position(self) && near(self[0], 4.0), "self_position is the local avatar");
      double va[3];
      chk(node_xyz(sg, "avatar_A_visor", va) && near(va[0], 4.25, 1e-4) && near(va[1], 0.0) &&
              va[2] > 1.0,
          "the visor is on the front (+x at yaw 0), at head height");

      // Pick: aim the camera straight down at (4, 0) and the centre pixel is that ground point.
      vtkCamera *cam = view.renderer()->GetActiveCamera();
      cam->SetPosition(4.0, 0.0, 20.0);
      cam->SetFocalPoint(4.0, 0.0, 0.0);
      cam->SetViewUp(0.0, 1.0, 0.0);
      view.renderer()->ResetCameraClippingRange();
      int *vs = view.renderer()->GetSize();
      double g[3];
      chk(rv.pick_ground(vs[0] / 2, vs[1] / 2, 0.0, g) && near(g[0], 4.0, 0.2) &&
              near(g[1], 0.0, 0.2) && near(g[2], 0.0),
          "pick_ground: the centre pixel lands under the camera");
      double g2[3];
      chk(rv.pick_ground(vs[0] - 1, vs[1] / 2, 0.0, g2) && g2[0] > g[0] + 0.5,
          "pick_ground: a pixel to the right lands further along +x");

      // Turn A to face +y: the visor swings round to its +y side. The local avatar is shown between
      // its last two quanta (holon::display_pose), so the turn shows a quantum after it is taken.
      avatar_intent turn;
      turn.yaw = 0.5 * 3.14159265358979323846;
      h.set_intent("A", turn);
      h.advance(2.0 * dt);
      rv.update(h, dt);
      chk(node_xyz(sg, "avatar_A_visor", va) && near(va[0], 4.0, 1e-4) && near(va[1], 0.25, 1e-4),
          "the visor turns with the facing");

      // A server correction teleports A by +3 m in y: the marker must not jump this frame,
      // then glides to the corrected pose.
      double before[3];
      node_xyz(sg, "avatar_A", before);
      body_state moved = a0;
      moved.position.y = 3.0;
      h.apply_authoritative("A", moved, h.tick() + 1);
      h.advance(dt);
      rv.update(h, dt);
      double now[3];
      node_xyz(sg, "avatar_A", now);
      // One frame's share of the 3 m correction (3 * (1 - exp(-dt / tau)) ~ 0.2 m), not the jump.
      const double share = 3.0 * (1.0 - std::exp(-dt / rv.correction_tau));
      chk(near(now[1] - before[1], share, 1e-6), "a correction does not jump the marker");
      for (int i = 0; i < 120; ++i) { // 1 s >> correction_tau
        h.advance(dt);
        rv.update(h, dt);
      }
      node_xyz(sg, "avatar_A", now);
      chk(near(now[1], 3.0, 1e-3), "and the marker glides onto the corrected pose");

      h.remove_participant("B");
      h.advance(dt);
      rv.update(h, dt);
      chk(sg.getGraphics("avatar_B") == nullptr && sg.getGraphics("avatar_B_visor") == nullptr,
          "a departed peer's marker (and visor) is removed");
      chk(sg.getGraphics("avatar_A") != nullptr, "the others stay");
    }
    chk(sg.getGraphics("avatar_A") == nullptr && sg.getGraphics("avatar_A_visor") == nullptr,
        "teardown removes the avatar markers");
  }

  // ── everyone is drawn as they chose, the local avatar included ───────────
  // Two viewers of the same room: A (whose own avatar it is) and B. Each draws A from the room
  // tree, so both draw the same thing -- before any choice and after one.
  {
    SceneGraph sga(app, "room_looks_a"), sgb(app, "room_looks_b");
    SceneRenderer viewa(sga, 64, 64, /*offscreen=*/true, "main");
    SceneRenderer viewb(sgb, 64, 64, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    body_state a0, b0;
    a0.position = vec3{2.0, 0.0, 0.0};
    b0.position = vec3{0.0, 2.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    h.add_participant("B", /*local=*/false, b0);
    const double dt = h.clock().fixed_dt();
    {
      room_view as_a(viewa, app, "looks", "A", sga.getStatePrefix());
      room_view as_b(viewb, app, "looks", "B", sgb.getStatePrefix());
      const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i) { // past the views' periodic re-read of the choices
          h.advance(dt);
          as_a.update(h, dt);
          as_b.update(h, dt);
        }
      };
      frames(1);
      rs::avatar_look la, lb;
      float auto_a[3];
      rs::auto_avatar_color("A", auto_a);
      chk(as_a.avatar_look("A", la) && as_b.avatar_look("A", lb) && la.key == lb.key &&
              la.body[0] == auto_a[0] && la.body[1] == auto_a[1] && la.body[2] == auto_a[2],
          "before any choice A looks the same to itself as to B: its automatic colour");

      rs::seed_avatar_catalog(app, "looks");
      rs::write_avatar_choice(app, "looks", "A", rs::avatar_choice{"crimson", "tophat"});
      frames(20);
      chk(as_a.avatar_look("A", la) && la.color_id == "crimson" && la.accessory_id == "tophat" &&
              la.parts.size() == 2 && sga.getGraphics("avatar_A_part1") != nullptr,
          "A's choice rebuilds its own marker in crimson with the top hat");
      chk(as_b.avatar_look("A", lb) && lb.key == la.key && sgb.getGraphics("avatar_A_part1"),
          "and B draws A exactly so");
      double body[3], crown[3];
      chk(node_xyz(sga, "avatar_A", body) && node_xyz(sga, "avatar_A_part1", crown) &&
              near(crown[0], body[0], 1e-4) && near(crown[1], body[1], 1e-4) &&
              crown[2] > body[2] + 0.5 * rs::kAvatarHeight,
          "the hat's crown sits on top of the body");
      // The room's archetype (its rules sections, WD2): every marker is built again on its body.
      cvc::ariadne::avatar_archetype tall;
      tall.body.height = 2.2;
      h.set_archetypes({tall}, cvc::ariadne::section_stamp{1, 1, 0});
      frames(1);
      chk(node_xyz(sga, "avatar_A", body) && near(body[2], 0.5 * 2.2, 1e-3) &&
              sga.getGraphics("avatar_A_part1") != nullptr,
          "a taller archetype stands the marker taller, still wearing its hat");
      // A participant's own pick (ARIADNE_WORLDS.md section 18.12, as the relay ruled it): its
      // marker on its person's body, everyone else's on the room's.
      cvc::ariadne::avatar_archetype small;
      small.id = "small";
      small.body.height = 1.32;
      h.set_archetypes({tall, small}, cvc::ariadne::section_stamp{1, 2, 0});
      h.take_archetype("B", "small");
      frames(1);
      chk(node_xyz(sga, "avatar_B", crown) && near(crown[2], 0.5 * 1.32, 1e-3) &&
              node_xyz(sgb, "avatar_B", crown) && near(crown[2], 0.5 * 1.32, 1e-3),
          "B's own pick stands its marker at its person's height, to A and to itself");
      chk(node_xyz(sga, "avatar_A", body) && near(body[2], 0.5 * 2.2, 1e-3),
          "and A's stays the room's person's");

      rs::write_avatar_choice(app, "looks", "A", rs::avatar_choice{"crimson", "none"});
      frames(20);
      chk(sga.getGraphics("avatar_A_part0") == nullptr &&
              sgb.getGraphics("avatar_A_part0") == nullptr,
          "taking the hat off removes its parts for everyone");
      h.remove_participant("B");
      frames(1);
      chk(sgb.getGraphics("avatar_B") == nullptr, "a departed avatar's marker goes");
    }
    chk(sga.getGraphics("avatar_A") == nullptr && sgb.getGraphics("avatar_A") == nullptr,
        "teardown removes every marker");
  }

  // ── a humanoid is drawn as its skeleton, from the relay's joint block ────────
  // B's block (humanoid@1, from the pose stream into the holon) stands a G1 of boxes on B's pose
  // in place of its box; A, with none, stays a box. A block 2 s behind the clock is a robot no
  // longer: the box.
  {
    SceneGraph sg(app, "room_skeleton");
    SceneRenderer view(sg, 64, 64, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    body_state a0, b0;
    a0.position = vec3{2.0, 0.0, 0.0};
    b0.position = vec3{0.0, 2.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    h.add_participant("B", /*local=*/false, b0);
    const double dt = h.clock().fixed_dt();
    const std::size_t bones = cvc::ariadne::humanoid_bone_count("g1");
    chk(bones == 30, "the G1 is drawn with 30 boxes (23 links, 7 blocks)");
    {
      room_view rv(view, app, "skel", "A", sg.getStatePrefix());
      const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i) {
          h.advance(dt);
          rv.update(h, dt);
        }
      };
      frames(1);
      chk(rv.avatar_skeleton("B").empty() && sg.getGraphics("avatar_B") != nullptr,
          "without a block B is its box");
      cvc::ariadne::humanoid_pose g1;
      g1.tick = h.tick();
      g1.pelvis = vec3{0.0, 0.0, 0.793}; // the Menagerie's G1 standing straight, joints at zero
      g1.joints.assign(29, 0.0);
      h.apply_humanoid_pose("B", g1); // as a snapshot's block reaches it (apply_pose_samples)
      frames(1);
      chk(rv.avatar_skeleton("B") == "g1", "B's block draws it as a G1");
      chk(rv.avatar_skeleton("A").empty(), "A, with no block, stays a box");
      bool all = true;
      for (std::size_t i = 0; i < bones; ++i)
        all = all && sg.getGraphics(room_view::bone_node_id("B", i)) != nullptr &&
              sg.getGraphics(room_view::bone_node_id("B", i))->isVisible();
      chk(all, "every box of B's skeleton is in the graph and shown");
      chk(!sg.getGraphics("avatar_B")->isVisible() &&
              !sg.getGraphics("avatar_B_visor")->isVisible(),
          "its box and visor are hidden under it");
      double head[3], foot[3];
      chk(node_xyz(sg, room_view::bone_node_id("B", bones - 5), head) &&
              near(head[0], 0.004, 2e-3) && near(head[1], 2.0, 2e-3) &&
              near(head[2], 0.793 + 0.044 + 0.384, 2e-3),
          "the head stands where the G1's is over B's feet");
      chk(node_xyz(sg, room_view::bone_node_id("B", bones - 2), foot) && foot[2] > 0.0 &&
              foot[2] < 0.08,
          "a foot on the ground");
      frames(300); // 2.5 s with no new block
      chk(rv.avatar_skeleton("B").empty() &&
              sg.getGraphics(room_view::bone_node_id("B", 0)) == nullptr &&
              sg.getGraphics("avatar_B")->isVisible(),
          "a stale block: B is its box again");
    }
    chk(sg.getGraphics(room_view::bone_node_id("B", 0)) == nullptr, "teardown removes it all");
  }

  // ── a humanoid whose archetype names a skin is drawn as that character ────
  // B's archetype names a skin this host has (here by its path): one mesh carried by the G1's
  // bodies stands in for its boxes, on B's feet. C's names one this host has not: its boxes, and a
  // warning, once.
  {
    namespace fs = std::filesystem;
    const cvc_test::TempPath dir("cvcgl_room_view_skin");
    fs::create_directories(dir);
    cvc::ariadne::humanoid_skin skin; // a triangle on the pelvis, bound standing at the origin
    skin.vertices = {0.1f, 0.0f, 0.793f, -0.1f, 0.0f, 0.793f, 0.0f, 0.1f, 0.9f};
    skin.faces = {0, 1, 2};
    cvc::ariadne::humanoid_skin::bone pelvis;
    pelvis.body = "pelvis";
    pelvis.bind_position = vec3{0.0, 0.0, 0.793};
    pelvis.vertices = {0, 1, 2};
    pelvis.weights = {1.0f, 1.0f, 1.0f};
    skin.bones.push_back(pelvis);
    const fs::path file = dir / "tri.skn";
    {
      std::ofstream out(file, std::ios::binary);
      out << cvc::ariadne::encode_skn(skin);
    }
    SceneGraph sg(app, "room_skin");
    SceneRenderer view(sg, 64, 64, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    body_state a0, b0, c0;
    a0.position = vec3{2.0, 0.0, 0.0};
    b0.position = vec3{0.0, 2.0, 0.0};
    c0.position = vec3{0.0, -2.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    h.add_participant("B", /*local=*/false, b0);
    h.add_participant("C", /*local=*/false, c0);
    cvc::ariadne::avatar_archetype person, dressed, missing;
    dressed.id = "dressed";
    dressed.skin = file.string();
    missing.id = "missing";
    missing.skin = (dir / "absent.skn").string();
    h.set_archetypes({person, dressed, missing}, cvc::ariadne::section_stamp{1, 1, 0});
    h.take_archetype("B", "dressed");
    h.take_archetype("C", "missing");
    const double dt = h.clock().fixed_dt();
    {
      room_view rv(view, app, "skin", "A", sg.getStatePrefix());
      const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i) {
          h.advance(dt);
          rv.update(h, dt);
        }
      };
      frames(1);
      cvc::ariadne::humanoid_pose g1;
      g1.tick = h.tick();
      g1.pelvis = vec3{0.0, 0.0, 0.793};
      g1.joints.assign(29, 0.0);
      h.apply_humanoid_pose("B", g1);
      h.apply_humanoid_pose("C", g1);
      frames(1);
      chk(rv.avatar_skeleton("B") == "g1" && rv.avatar_skin("B") == file.string(),
          "B's archetype's skin draws it");
      const auto mesh = std::dynamic_pointer_cast<cvc::gl::GeometryNode>(
          sg.getGraphics(room_view::skin_node_id("B")));
      chk(mesh && mesh->isVisible() && mesh->getGeometry() &&
              mesh->getGeometry()->const_points().size() == 3,
          "as one mesh of the skin's vertices, shown");
      if (mesh && mesh->getGeometry() && !mesh->getGeometry()->const_points().empty()) {
        const auto &p0 = mesh->getGeometry()->const_points()[0];
        chk(near(p0[0], 0.1, 1e-5) && near(p0[1], 2.0, 1e-5) && near(p0[2], 0.793, 1e-5),
            "standing on B's feet");
      }
      chk(sg.getGraphics(room_view::bone_node_id("B", 0)) &&
              !sg.getGraphics(room_view::bone_node_id("B", 0))->isVisible() &&
              !sg.getGraphics("avatar_B")->isVisible(),
          "its boxes and its marker hidden under it");
      chk(rv.avatar_skeleton("C") == "g1" && rv.avatar_skin("C").empty() &&
              sg.getGraphics(room_view::skin_node_id("C")) == nullptr &&
              sg.getGraphics(room_view::bone_node_id("C", 0))->isVisible(),
          "C's skin is not on this host: its boxes");
      std::vector<std::string> w = rv.take_warnings();
      int said = 0;
      for (const std::string &x : w)
        said += x.find("absent.skn") != std::string::npos ? 1 : 0;
      chk(said == 1, "and a warning says so");
      frames(5);
      w = rv.take_warnings();
      said = 0;
      for (const std::string &x : w)
        said += x.find("absent.skn") != std::string::npos ? 1 : 0;
      chk(said == 0, "once");
      h.take_archetype("B", "person");
      frames(1);
      chk(rv.avatar_skin("B").empty() && sg.getGraphics(room_view::skin_node_id("B")) == nullptr &&
              sg.getGraphics(room_view::bone_node_id("B", 0))->isVisible(),
          "the room's person again: the boxes");
    }
    chk(sg.getGraphics(room_view::skin_node_id("B")) == nullptr, "teardown removes the skin");
  }

  // ── no marker for a peer whose pose is not known yet ──────────────────────
  {
    SceneGraph sg(app, "room_pose_unknown");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    body_state a0;
    a0.position = vec3{4.0, 0.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    // In the roster before its first sample (client_pump): its start is a placeholder origin.
    h.add_participant("C", /*local=*/false, body_state{}, /*pose_known=*/false);
    const double dt = h.clock().fixed_dt();
    {
      room_view rv(view, app, "empty", "A", sg.getStatePrefix());
      h.advance(dt);
      rv.update(h, dt);
      chk(sg.getGraphics("avatar_C") == nullptr && sg.getGraphics("avatar_C_visor") == nullptr,
          "no marker for a peer whose pose is not known (not one at the origin)");
      const std::vector<std::string> shown = rv.avatar_pids();
      chk(shown.size() == 1 && shown[0] == "A", "only the participants with a pose are drawn");

      body_state c1;
      c1.position = vec3{-3.0, 2.0, 0.0};
      h.apply_authoritative("C", c1, h.tick());
      h.advance(dt);
      rv.update(h, dt);
      double pc[3];
      chk(node_xyz(sg, "avatar_C", pc) && near(pc[0], -3.0) && near(pc[1], 2.0) &&
              sg.getGraphics("avatar_C_visor") != nullptr,
          "its marker appears at its first sample");
    }
    chk(sg.getGraphics("avatar_C") == nullptr, "teardown removes it too");
  }

  // ── the room's entities: drawn from the playout, by their identity ────────
  {
    SceneGraph sg(app, "room_entities");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    body_state a0;
    a0.position = vec3{0.0, 0.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    cvc::ariadne::entity_playout playout;
    rs::room_entity lead;
    lead.id = 4;
    lead.name = "lead";
    lead.archetype = "rover";
    lead.color = {0.9f, 0.1f, 0.1f};
    lead.size = {4.0, 2.0, 1.2};
    lead.wheels = {2.6, 1.7, 0.4};
    rs::write_room_entities(app, "ents", {lead});
    const double dt = h.clock().fixed_dt();
    {
      room_view rv(view, app, "ents", "A", sg.getStatePrefix());
      const auto sample = [&](double x, double yaw) {
        body_state s;
        s.position = vec3{x, 3.0, 0.6};
        s.rotation = cvc::physics::quat{std::cos(0.5 * yaw), 0.0, 0.0, std::sin(0.5 * yaw)};
        playout.apply(rs::entity_pid(4), s, h.tick());
      };
      const auto frame = [&] {
        h.advance(dt);
        playout.pump(app, "ents", dt);
        rv.update(h, dt);
        rv.update_entities(playout);
      };
      frame();
      chk(rv.entity_ids().empty(), "no entity drawn before its first sample");
      sample(5.0, 0.0);
      frame();
      const std::vector<std::uint64_t> ids = rv.entity_ids();
      chk(ids.size() == 1 && ids[0] == 4, "the entity is drawn once it has a sample");
      double pe[3];
      chk(node_xyz(sg, room_view::entity_node_id(4), pe) && near(pe[0], 5.0, 0.05) &&
              near(pe[1], 3.0, 0.05) && near(pe[2], 0.6, 0.05),
          "posed at its chassis's centre");
      std::shared_ptr<cvc::gl::GraphicsNode> group = sg.getGraphics(room_view::entity_node_id(4));
      chk(group && group->findChildByName(room_view::entity_node_id(4) + "_wheel0") != nullptr,
          "drawn as a vehicle: its box look with wheels");
      // Its name addresses it: the alias a camera's track: follows.
      chk(room_view::entity_alias("lead") == "entity:lead", "the alias is entity:<name>");
      chk(sg.aliasTarget("entity:lead") == room_view::entity_node_id(4) &&
              sg.getGraphics("entity:lead") == group,
          "entity:lead finds the entity's node");
      chk(rv.entity_tagged() && rv.entity_tagged()->empty(),
          "no tags asked for: no tagged node (untagged, in every view)");
      // Tagged: its node with the tags and its team.
      rv.set_entity_tags({"entities"});
      frame();
      const auto tagged_ok = [&](const std::string &team) {
        const auto t = rv.entity_tagged();
        return t && t->size() == 1 && (*t)[0].id == room_view::entity_node_id(4) &&
               (*t)[0].tags == std::vector<std::string>{"entities", team} &&
               (*t)[0].node.lock() == sg.getGraphics(room_view::entity_node_id(4));
      };
      chk(tagged_ok("team0"), "tagged: entities and team0 (no team set)");
      lead.team = 2;
      rs::write_room_entities(app, "ents", {lead});
      frame();
      chk(tagged_ok("team2"), "its team changes its team tag");
      // Another colour: built again.
      lead.color = {0.1f, 0.9f, 0.1f};
      rs::write_room_entities(app, "ents", {lead});
      frame();
      chk(sg.getGraphics(room_view::entity_node_id(4)) != nullptr &&
              sg.getGraphics(room_view::entity_node_id(4)) != group,
          "built again when its identity changes");
      chk(sg.getGraphics("entity:lead") == sg.getGraphics(room_view::entity_node_id(4)),
          "the alias finds the node built again");
      chk(tagged_ok("team2"), "the tagged list holds the node built again");
      // Renamed: the old name goes, the new one finds it.
      lead.name = "ALPHA 1";
      rs::write_room_entities(app, "ents", {lead});
      frame();
      chk(sg.getGraphics("entity:lead") == nullptr && sg.aliasTarget("entity:lead").empty() &&
              sg.getGraphics("entity:ALPHA 1") == sg.getGraphics(room_view::entity_node_id(4)),
          "renamed: entity:ALPHA 1 finds it, entity:lead nothing");
      // Dropped from the section: gone from the playout and the view.
      rs::write_room_entities(app, "ents", {});
      frame();
      chk(rv.entity_ids().empty() && sg.getGraphics(room_view::entity_node_id(4)) == nullptr,
          "removed when the room drops it");
      chk(sg.aliasTarget("entity:ALPHA 1").empty() && rv.entity_tagged()->empty(),
          "its alias and its tagged entry go with it");
      // Back, then torn down with the view.
      rs::write_room_entities(app, "ents", {lead});
      sample(6.0, 0.0);
      frame();
      chk(sg.getGraphics(room_view::entity_node_id(4)) != nullptr, "drawn again when it returns");
      chk(sg.getGraphics("entity:ALPHA 1") == sg.getGraphics(room_view::entity_node_id(4)) &&
              tagged_ok("team2"),
          "and addressed again, by name and by tag");
      // A model look this host does not have: its box.
      lead.look.kind = "file";
      lead.look.path = "NoSuchVehicleModel.glb";
      lead.look.fit = true;
      rs::write_room_entities(app, "ents", {lead});
      frame();
      std::shared_ptr<cvc::gl::GraphicsNode> g = sg.getGraphics(room_view::entity_node_id(4));
      chk(g && g->findChildByName(room_view::entity_node_id(4) + "_wheel0") != nullptr &&
              g->findChildByName(room_view::entity_node_id(4) + "_mesh") == nullptr,
          "a model look the host has not installed: drawn as its box");
    }
    chk(sg.getGraphics(room_view::entity_node_id(4)) == nullptr, "teardown removes it");
    chk(sg.aliasTarget("entity:ALPHA 1").empty(), "teardown clears its alias");
  }

  // ── the local avatar appears at its first pose, without a glide ───────────
  {
    SceneGraph sg(app, "room_self_first");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    h.add_participant("A", /*local=*/true, body_state{}, /*pose_known=*/false);
    const double dt = h.clock().fixed_dt();
    {
      room_view rv(view, app, "empty", "A", sg.getStatePrefix());
      h.advance(dt);
      rv.update(h, dt);
      double self[3];
      chk(sg.getGraphics("avatar_A") == nullptr && !rv.self_position(self),
          "no self marker (and no self_position) before the first pose");

      // The first sample, from a server that has run a while: the replica re-aligns its clock and
      // snaps the avatar from the origin to it -- a reconcile jump, but not one to ease out.
      body_state first;
      first.position = vec3{2.0, -3.0, 0.0};
      h.apply_authoritative("A", first, 500);
      h.advance(dt);
      rv.update(h, dt);
      double pa[3];
      chk(node_xyz(sg, "avatar_A", pa) && near(pa[0], 2.0) && near(pa[1], -3.0),
          "the self marker appears at its first pose, not on its way from the origin");
      chk(rv.self_position(self) && near(self[0], 2.0) && near(self[1], -3.0),
          "self_position is there from the start");
      for (int i = 0; i < 30; ++i) {
        h.advance(dt);
        rv.update(h, dt);
      }
      chk(node_xyz(sg, "avatar_A", pa) && near(pa[0], 2.0) && near(pa[1], -3.0),
          "and it stays there (no glide)");
    }
  }

  // ── the default room has no LOD objects ───────────────────────────────────
  {
    SceneGraph sg(app, "room_lod_default");
    SceneRenderer view(sg, 128, 128, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    rs::seed_default_scene(app, "lod_default");
    const double eye[3] = {0.0, -10.0, 2.0}, focal[3] = {0.0, 0.0, 0.0};
    look(view, eye, focal); // a camera to select from: what keeps the stats at zero is the room
    {
      room_view rv(view, app, "lod_default", "A", sg.getStatePrefix());
      rv.update(h, 1.0 / 60.0);
      chk(sg.getGraphics("room_ground") && sg.getGraphics("room_ref") &&
              sg.getAllGraphicsOfType<LodGraphicsNode>().empty(),
          "the default room has no LOD objects (its plane and box are a handful of triangles)");
      chk(std::dynamic_pointer_cast<cvc::gl::GeometryNode>(sg.getGraphics("room_ground")) &&
              std::dynamic_pointer_cast<cvc::gl::GeometryNode>(sg.getGraphics("room_ref")),
          "both are plain geometry nodes");
      chk(rv.lod_builds() == 0 && rv.lod_stats().nodes == 0 && rv.lod_stats().changes == 0,
          "nothing is built and nothing selected");
    }
  }

  // ── the room's meshes are LOD ladders, chosen from the camera each frame ──
  {
    SceneGraph sg(app, "room_lod");
    // 800 px tall: the view the LOD presets' pixel budgets are stated for.
    SceneRenderer view(sg, 800, 800, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    // A 40 m ground, the reference box and four bunnies (one asset, 69,473 triangles, fitted
    // 1.7 m tall), one per 20 m cell: bunny_<i>_<j> stands at (-10 + 20 i, -10 + 20 j).
    chk(rs::seed_large_demo_scene(app, "lod", 40.0, 2), "seeded a room with four bunnies");
    const char *const ids[4] = {"room_bunny_0_0", "room_bunny_1_0", "room_bunny_0_1",
                                "room_bunny_1_1"};
    // Near: the eye inside bunny_1_1's bounds, about 28 m from bunny_0_0. Far: a kilometre off.
    const double near_eye[3] = {10.0, 10.0, 0.85}, near_focal[3] = {0.0, 0.0, 0.85};
    const double far_eye[3] = {0.0, -1000.0, 300.0}, origin[3] = {0.0, 0.0, 0.0};
    const double dt = 1.0 / 60.0;
    {
      room_view rv(view, app, "lod", "A", sg.getStatePrefix());
      look(view, near_eye, near_focal);
      rv.update(h, dt);
      std::vector<std::shared_ptr<LodGraphicsNode>> lods;
      const auto fetch = [&] {
        lods.clear();
        for (const char *id : ids)
          if (std::shared_ptr<LodGraphicsNode> n = lod_node(sg, id))
            lods.push_back(n);
        return lods.size() == 4;
      };
      const auto all = [&](auto pred) {
        for (const std::shared_ptr<LodGraphicsNode> &n : lods)
          if (!pred(*n))
            return false;
        return !lods.empty();
      };
      const bool have = fetch();
      chk(have, "every bunny is a LOD object, under its room id");
      chk(sg.getGraphics("room_ref") && !lod_node(sg, "room_ref"), "the box stays a plain node");
      chk(all([](const LodGraphicsNode &n) { return n.rungCount() >= 1; }),
          "each draws its full-detail mesh at once");
      chk(rv.lod_builds() == 1, "the four share one build (one asset)");
      for (const std::string &w : rv.take_warnings())
        chk(false, "no realize or LOD warning (the bunny is under the native build cap): " + w);

      // The build runs on the cache's lane; update() hands its rungs to the bunnies when it lands.
      const auto t0 = std::chrono::steady_clock::now();
      const auto laddered = [&] {
        return all([](const LodGraphicsNode &n) { return n.rungCount() > 1; });
      };
      while (have && !laddered() &&
             std::chrono::steady_clock::now() - t0 < std::chrono::seconds(240)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        rv.update(h, dt);
      }
      printf(
          "  bunny pyramid landed after %.0f ms\n",
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      chk(laddered(), "the build lands: every bunny gets the coarser rungs");
      chk(rv.lod_builds() == 1, "from that one build");

      if (have && laddered()) {
        const cvc::gl::lod_stats &st = rv.lod_stats(); // refreshed in place by every update
        const std::uint64_t full = lods[0]->rungTriangles(0);
        rv.update(h, dt);
        chk(lods[3]->selectedRung() == 0, "near: the bunny the eye stands in draws full detail");
        chk(lods[0]->selectedRung() > 0, "and the one 28 m away a coarser rung, the same frame");
        chk(st.nodes == 4 && st.full_tris == 4 * full && st.drawn_tris < st.full_tris &&
                st.drawn_tris >= full,
            "lod_stats: four nodes, fewer triangles drawn than at full detail");
        const std::uint64_t near_drawn = st.drawn_tris;

        look(view, far_eye, origin);
        rv.update(h, dt);
        chk(all([](const LodGraphicsNode &n) { return n.selectedRung() > 0; }) && st.changes >= 1,
            "far: the next update coarsens every bunny");
        chk(st.drawn_tris < near_drawn, "drawing fewer triangles than from near");

        // The preset is the selection's budget. At a distance where rung 1 of bunny_1_1 costs 1.8
        // px, aggressive (3.5 px) affords it and pristine (1 px) does not.
        const cvc::bounding_box bb = lods[3]->getWorldBoundingBox();
        const double c[3] = {0.5 * (bb.minx + bb.maxx), 0.5 * (bb.miny + bb.maxy),
                             0.5 * (bb.minz + bb.maxz)};
        const double r = 0.5 * std::sqrt((bb.maxx - bb.minx) * (bb.maxx - bb.minx) +
                                         (bb.maxy - bb.miny) * (bb.maxy - bb.miny) +
                                         (bb.maxz - bb.minz) * (bb.maxz - bb.minz));
        const double k = cvc::lod::k_px(cvc::gl::make_view_params(view.renderer()));
        const double d = lods[3]->rungError(1) * k / 1.8;
        const double mid_eye[3] = {c[0] + r + d, c[1], c[2]};
        look(view, mid_eye, c);
        rv.set_lod(true, cvc::lod::quality_preset::aggressive);
        rv.update(h, dt);
        const int aggressive = lods[3]->selectedRung();
        rv.set_lod(true, cvc::lod::quality_preset::pristine);
        rv.update(h, dt);
        const int pristine = lods[3]->selectedRung();
        chk(aggressive >= 1 && pristine == 0,
            "set_lod's preset is the budget: aggressive coarsens where pristine keeps full detail");
        rv.set_lod(true, cvc::lod::quality_preset::balanced);
        look(view, far_eye, origin);
        rv.update(h, dt);

        // Off: everything back to full detail, and kept there while the camera stays far.
        rv.set_lod(false, cvc::lod::quality_preset::balanced);
        rv.update(h, dt);
        const auto full_detail = [](const LodGraphicsNode &n) {
          return n.activeRung() == 0 && n.selectedRung() == 0;
        };
        chk(all(full_detail) && st.changes == 4 && st.drawn_tris == st.full_tris,
            "set_lod(false) pins every bunny to rung 0 (each a change, for the shadow re-bake)");
        rv.update(h, dt);
        chk(all(full_detail) && st.changes == 0, "and keeps them there, frame after frame");
        rv.set_lod(true, cvc::lod::quality_preset::balanced);
        rv.update(h, dt);
        chk(all([](const LodGraphicsNode &n) { return n.selectedRung() > 0; }),
            "set_lod(true) resumes the selection");

        // A revision bump re-realizes every object: new nodes, attached from the cache.
        const cvc::ariadne::section_stamp rev0 = rv.realized_stamp();
        const int rungs = lods[0]->rungCount();
        const std::weak_ptr<LodGraphicsNode> old = lods[0];
        lods.clear(); // the test's own references would keep the old nodes alive
        rs::remove_scene_object(app, "lod", "ref");
        rv.update(h, dt);
        chk(!rv.realized_stamp().same(rev0) && sg.getGraphics("room_ref") == nullptr,
            "a revision bump re-realizes the room");
        const std::shared_ptr<LodGraphicsNode> before = old.lock(), again = lod_node(sg, ids[0]);
        chk(again && again != before, "as new LOD objects");
        chk(fetch() && all([rungs](const LodGraphicsNode &n) { return n.rungCount() == rungs; }),
            "each with the whole ladder at once, from the cache");
        chk(rv.lod_builds() == 1, "and no second build");
        chk(all([](const LodGraphicsNode &n) { return n.selectedRung() > 0; }) && st.nodes == 4,
            "selected in the same update that realized them");
      }
    }
    chk(sg.getAllGraphicsOfType<LodGraphicsNode>().empty(), "teardown removes the LOD objects");
  }

  // ── an idle room bakes no shadows ─────────────────────────────────────────
  // Every pose a marker is given moves a shadow caster, and a moved caster re-bakes the maps (in
  // the browser, rebuilding every caster's shaders too). A standing avatar's shown pose changes by
  // rounding from frame to frame (under mouse look its facing is the camera's heading); here its
  // facing flips between a yaw and the next double up. That must not re-pose the marker; a turn
  // and a walk must.
  {
    SceneGraph sg(app, "room_idle");
    SceneRenderer view(sg, 96, 96, /*offscreen=*/true, "main");
    holon h(holon_role::client);
    rs::seed_default_scene(app, "idle");
    body_state a0;
    a0.position = vec3{1.0, 0.0, 0.0};
    h.add_participant("A", /*local=*/true, a0);
    const double dt = h.clock().fixed_dt();
    room_view rv(view, app, "idle", "A", sg.getStatePrefix());
    const double eye[3] = {6.0, -6.0, 5.0}, focal[3] = {0.0, 0.0, 0.5};
    look(view, eye, focal);
    sg.addSpotLight(-4.0, -4.0, 8.0, 0.0, 0.0, 0.0, 40.0, 1.0, 1.0, 1.0, 0.9);
    if (!sg.setShadowsEnabled(true)) {
      printf("  skipped the idle-room bakes: shadows unavailable\n");
    } else {
      sg.setShadowUpdateInterval(1); // the conference's: the baker decides every frame
      const auto frame = [&](double yaw, double speed) {
        avatar_intent in;
        in.yaw = yaw;
        in.move = vec3{speed * std::cos(yaw), speed * std::sin(yaw), 0.0};
        h.set_intent("A", in);
        h.advance(dt);
        rv.update(h, dt);
        sg.processEvents();
        view.render();
      };
      const double yaw = 2.0943951023931957; // a camera's heading, as mouse look hands it over
      for (int i = 0; i < 10; ++i) // realized, the marker built, turned and posed, the first bakes
        frame(yaw, 0.0);
      const std::uint64_t idle0 = sg.shadowBakes();
      for (int i = 0; i < 60; ++i)
        frame(i % 2 ? yaw : std::nextafter(yaw, 4.0), 0.0);
      const std::uint64_t idle = sg.shadowBakes() - idle0;
      chk(idle == 0, "60 frames standing still, the facing wandering by rounding: " +
                         std::to_string(idle) + " bakes (want 0)");
      const std::uint64_t turn0 = sg.shadowBakes();
      frame(yaw + 0.3, 0.0);
      frame(yaw + 0.3, 0.0);
      chk(sg.shadowBakes() > turn0, "turning bakes");
      double before[3], after[3];
      node_xyz(sg, "avatar_A", before);
      const std::uint64_t walk0 = sg.shadowBakes();
      for (int i = 0; i < 10; ++i)
        frame(yaw + 0.3, 2.0);
      node_xyz(sg, "avatar_A", after);
      const double walked = std::hypot(after[0] - before[0], after[1] - before[1]);
      chk(sg.shadowBakes() - walk0 >= 9 && walked > 0.05,
          "walking bakes (nearly) every frame, and the marker walks: " +
              std::to_string(sg.shadowBakes() - walk0) + " bakes in 10 frames, " +
              std::to_string(walked) + " m");
    }
  }

  // ── a swimmer is drawn lying forward, a wader or one treading water upright (OW9d) ──
  {
    using cvc::ariadne::avatar_motion;
    using cvc::gl::ariadne::avatar_marker_matrix;
    using cvc::gl::ariadne::swim_pitch;
    const double kLying = 1.57079632679489661923;
    double pitch = 0.0;
    for (int i = 0; i < 120; ++i)
      pitch = swim_pitch(pitch, avatar_motion::swimming, 1.0, 1.0 / 60.0);
    chk(near(pitch, kLying, 0.01), "swimming across, it lies forward within 2 s");
    const double halfway = swim_pitch(kLying, avatar_motion::swimming, 0.05, 0.25);
    chk(halfway < kLying && halfway > 0.5, "treading water, it rises back upright, eased");
    chk(swim_pitch(0.3, avatar_motion::wading, 1.0, 10.0) < 1e-6, "a wader stands upright");
    chk(swim_pitch(0.0, avatar_motion::walking, 1.0, 1.0) == 0.0, "a walker never pitches");

    const cvc::ariadne::avatar_body body;
    cvc::physics::pose feet;
    feet.position = vec3{2.0, 3.0, -1.675}; // floating head-out, facing +x
    double m[16];
    avatar_marker_matrix(feet, body, 0.0, m);
    chk(near(m[2], 0.0) && near(m[10], 1.0) && near(m[11], -1.675 + 0.85),
        "upright: the box stands on its feet");
    avatar_marker_matrix(feet, body, kLying, m);
    chk(near(m[2], 1.0, 1e-9) && near(m[0], 0.0, 1e-9),
        "lying: its top toward its facing, its front down");
    chk(near(m[11], -1.675 + 1.7 - 0.25, 1e-9) && near(m[3], 2.0) && near(m[7], 3.0),
        "with its top where the floating box's top was");
    feet.rotation =
        cvc::physics::quat{std::cos(0.5 * kLying), 0.0, 0.0, std::sin(0.5 * kLying)}; // facing +y
    avatar_marker_matrix(feet, body, kLying, m);
    chk(near(m[6], 1.0, 1e-9) && near(m[2], 0.0, 1e-9), "facing +y it lies along +y");
  }

  // ── the local swimmer in a client's view: lying while it swims, upright when it stops ──
  {
    cvc::app swim_app;
    SceneGraph sg(swim_app, "room_swimmer");
    SceneRenderer view(sg, 64, 64, /*offscreen=*/true, "main");
    cvc::ariadne::holon_config cfg;
    cfg.physics = true;
    holon h(holon_role::client, cfg);
    if (!h.physics()) {
      printf("  SKIP  the swimmer's view (no Jolt in this build)\n");
    } else {
      rs::seed_default_scene(swim_app, "swim");
      cvc::ariadne::avatar_static bed;
      bed.center = vec3{0.0, 0.0, -6.5};
      bed.half_extents = vec3{100.0, 100.0, 0.5};
      auto v = std::make_shared<cvc::volume>(swim_app, cvc::dimension(2, 2, 2), cvc::Float,
                                             cvc::bounding_box(-100, -100, -8, 100, 100, 0));
      v->fill(1000.0);
      cvc::physics::field water;
      water.kind = cvc::physics::field_kind::fluid;
      water.volume = v;
      water.drag_coefficient = 1.0;
      water.damping = 1.0e4;
      water.inertial = true;
      h.set_statics({bed}, 1, {water});
      body_state at;
      at.position = vec3{0.0, 0.0, -1.675};
      h.add_participant("A", /*local=*/true, at);
      room_view rv(view, swim_app, "swim", "A", sg.getStatePrefix());
      const double dt = h.clock().fixed_dt();
      const auto run = [&](const avatar_intent &in, int frames) {
        h.set_intent("A", in);
        for (int i = 0; i < frames; ++i) {
          h.advance(dt);
          rv.update(h, dt);
        }
      };
      avatar_intent swim;
      swim.move = vec3{2.0, 0.0, 0.0};
      run(swim, 360);
      std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics("avatar_A");
      const vtkMatrix4x4 *t = n ? n->getTransform() : nullptr;
      cvc::ariadne::avatar_motion mo = cvc::ariadne::avatar_motion::walking;
      chk(h.motion("A", mo) && mo == cvc::ariadne::avatar_motion::swimming, "it swims");
      chk(t && t->GetElement(0, 2) > 0.95 && near(t->GetElement(2, 3), -0.225, 0.05),
          "swimming across, drawn lying forward at the surface: z axis " +
              std::to_string(t ? t->GetElement(0, 2) : 0.0) + ", centre at z " +
              std::to_string(t ? t->GetElement(2, 3) : 0.0));
      run(avatar_intent{}, 120); // it stops stroking: treading water, though it still glides
      t = n ? n->getTransform() : nullptr;
      chk(t && t->GetElement(2, 2) > 0.95, "treading water, drawn upright again");
    }
  }

  // ── the relay's world drawn: its island and its sea, the waves on the relay's (OW9e) ──
  // A room whose relay runs a generated world and a water node: the client's world_replica builds
  // them for its physics, and room_view draws them from it -- the island from the replica's own
  // dataset of it, the sea over the terrain the replica's physics has -- while show_relay_seas
  // keeps the drawn sea on the relay's keyframe and clock.
  if (!cvc::ariadne::have_yaml()) {
    printf("  SKIP  the relay's world drawn (no YAML in this build)\n");
  } else {
    namespace fs = std::filesystem;
    cvc::app wapp;
    cvc::gl::ariadne::register_cvcgl_extensions(wapp);
    cvc::ariadne::register_world_block(wapp);
    holon h(holon_role::client, cvc::ariadne::room_holon_config());
    if (!h.physics()) {
      printf("  SKIP  the relay's world drawn (no Jolt in this build)\n");
    } else {
      const cvc_test::TempPath dir("cvcgl_room_view_ow9e");
      fs::create_directories(dir);
      const fs::path doc = dir / "isle.ari";
      {
        std::ofstream out(doc, std::ios::binary);
        out << R"(meta: { name: isle, min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: isle
      type: generated_world
      seed: 5
      half: 120
      trees: 4
      rocks: 2
      buildings: 0
      amp: 20
      water_level: 0
      water: 0
      edge: shore
      body: {}
    - node: sea
      type: water
      ground: isle
      level: 0
      swell_height: 0.5
      body: {}
)";
      }
      const std::string room = "isle";
      {
        rs::room_scene_env env = rs::default_scene_env(); // a sun for the sea to shade by
        cvc::ariadne::SceneLight sun;
        sun.id = "sun";
        env.lights.push_back(sun);
        rs::write_scene_env(wapp, room, env);
      }
      rs::write_room_world_source(wapp, room, {doc.string(), rs::file_sha256(doc.string())});
      rs::room_join(wapp, room, "ann");
      body_state feet;
      feet.position = vec3{0.0, 0.0, 30.0};
      cvc::ariadne::write_pose(wapp, room, "ann", feet, 100);
      cvc::ariadne::world_replica world;
      for (int i = 0; i < 10 && !world.ready(); ++i)
        cvc::ariadne::client_pump(h, wapp, room, "ann", 1.0 / 60.0, nullptr, &world);
      chk(world.ready(), "the replica builds the relay's document: " + world.status());
      const cvc::ariadne::WaterRuntime *replica_sea =
          world.world() ? world.world()->water("sea") : nullptr;
      chk(replica_sea != nullptr, "its physics has the sea");
      if (world.ready() && replica_sea) {
        // The relay's sea: its third keyframe, published with what it has on.
        rs::room_world_on on;
        rs::room_water_sea s;
        s.node = "sea";
        s.keyframe = 3;
        s.from_tick = 120;
        s.from_speed = 6.0;
        s.to_speed = 9.0;
        s.to_dir = 0.3;
        s.from_fetch = s.to_fetch = replica_sea->keyframe().to.fetch_m;
        s.t0 = 1.0;
        s.t1 = 4.0;
        on.seas.push_back(s);
        rs::write_room_world_on(wapp, room, on);

        SceneGraph sg(wapp, "room_world");
        SceneRenderer view(sg, 160, 120, /*offscreen=*/true, "main");
        const std::string prefix = sg.getStatePrefix();
        const std::string isle = room_view::world_node_id("isle");
        const std::string sea = room_view::world_node_id("sea");
        {
          room_view rv(view, wapp, room, "ann", prefix);
          const auto frame = [&](const cvc::ariadne::world_replica *w) {
            cvc::ariadne::client_pump(h, wapp, room, "ann", 1.0 / 60.0, nullptr, &world);
            cvc::ariadne::show_relay_seas(wapp, room, h, world, prefix); // as arigl does
            rv.update(h, 1.0 / 60.0, w);
          };
          frame(nullptr);
          chk(rv.world_ids().empty() && !sg.getGraphics(isle),
              "without the replica, no world is drawn");
          frame(&world);
          frame(&world); // the sea's keys, seeded by the first, take the relay's
          chk(sg.getGraphics(isle) != nullptr, "the island is drawn");
          chk(sg.getGraphics(sea) != nullptr, "and its sea");
          for (const std::string &w : rv.take_warnings())
            printf("    warning: %s\n", w.c_str());
          chk(rv.finish_world() == 1, "the island drawn all in, from the replica's dataset");
          std::shared_ptr<cvc::gl::GraphicsNode> land = sg.getGraphics(isle);
          chk(land && !land->getGraphicsChildren().empty(),
              "its terrain and parts: " +
                  std::to_string(land ? land->getGraphicsChildren().size() : 0) + " nodes");
          std::shared_ptr<cvc::gl::GraphicsNode> water = sg.getGraphics(sea);
          chk(water && water->findChildByName("near") && water->findChildByName("far"),
              "the sea's near and far grids (under its group's frame)");
          // In step: the drawn sea follows the relay's keyframe, which the replica's physics
          // follows too, at the relay's time as the holon counts it.
          cvc::ariadne::SceneNode drawn;
          drawn.id = sea;
          drawn.type = "water";
          cvc::ariadne::SceneWaterKeyframe k;
          chk(cvc::ariadne::scene_water_followed(wapp, drawn, prefix, k) && k.keyframe == 3 &&
                  k.from_tick == 120 && k.to.speed_mps == 9.0 && k.t1 == 4.0,
              "the drawn sea is the relay's keyframe");
          const cvc::ariadne::SceneWaterKeyframe p = replica_sea->keyframe();
          chk(replica_sea->following() && p.keyframe == k.keyframe && p.t0 == k.t0 &&
                  p.to.dir_rad == k.to.dir_rad,
              "the same keyframe the physics floats the holon on");
          chk(cvc::ariadne::scene_water_time(wapp, prefix, -1.0) == h.clock().t(),
              "drawn at the relay's time: " + std::to_string(h.clock().t()) + " s");
          for (int i = 0; i < 3; ++i) {
            frame(&world);
            sg.processEvents();
            view.render();
          }
          if (const char *png = std::getenv("CVCGL_ROOM_VIEW_PNG")) { // a look, by hand
            const double eye[3] = {-150.0, -150.0, 90.0}, focal[3] = {0.0, 0.0, 0.0};
            look(view, eye, focal);
            view.renderer()->ResetCameraClippingRange();
            frame(&world);
            view.writePNG(png);
          }
          // A hosting document that draws the island itself keeps it: none drawn twice.
          sg.addGraphics("isle");
          frame(&world);
          chk(!sg.getGraphics(isle) && !sg.getGraphics(sea),
              "the document's own island is left to it, and its sea with it");
          sg.removeGraphics("isle");
          frame(&world);
          chk(sg.getGraphics(isle) && sg.getGraphics(sea), "drawn again once it goes");
        }
        chk(!sg.getGraphics(isle) && !sg.getGraphics(sea), "teardown removes the world's nodes");
      }
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  }

  printf("%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
  return fails ? 1 : 0;
}
