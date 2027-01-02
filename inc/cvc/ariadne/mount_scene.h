#ifndef CVC_ARIADNE_MOUNT_SCENE_H
#define CVC_ARIADNE_MOUNT_SCENE_H

// What a mounted document carries besides its widgets (docs/roadmap/ARIADNE_SHELL.md 4.3, SH3):
// its scene:, scenes:, data: and assets: (folded into each scene's assets). The loader parses them
// for a `load:` fragment and a `mounts:` entry alike and keeps them on the mount
// (Widget::mount_scene). Its keys: are its grants' (MountGrants::keys, grants.h, SH7). The Runtime
// binds its datasets at the mount's sub-prefix as the mount opens; a host with a SceneAdapter
// realizes its scene there (SceneAdapter::realize_mount), and the mount's scene window shows it.

#include <cvc/ariadne/data.h> // DataSpec
#include <cvc/ariadne/scene.h> // Scene
#include <cvc/ariadne/value.h> // Value (its world: block)
#include <memory>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

struct arena_spec;
struct MainWindowSpec; // main_window.h

struct MountScene {
  Scene scene;                // its scene: (empty when it has none)
  std::vector<Scene> scenes;  // its scenes: entries, each with its id
  std::vector<DataSpec> data; // its data:, each relative to its own directory
  // Where its scene is drawn at first: "window" (its scene window, the default) or "main" (the main
  // view: the Runtime makes it the document's front: application once, as it is first planned;
  // ARIADNE_SHELL.md 4.4). The user and the document move it afterwards.
  std::string view = "window";
  // Whether its world keeps stepping while its scene is drawn nowhere: "run", "hold", or "" (run,
  // unless the host holds every background world). A load:'s in_background:.
  std::string background;
  // Its world: block (its vehicles, spawns and the rest; world_rules.h), kept as written when the
  // host reads one (register_world_block; `has_world`). The host applies it to its scene as it
  // does a document's own. `dir` is its document's directory, which a vehicle's look resolves
  // against.
  Value world;
  bool has_world = false;
  std::string dir;
  // Its arena: block. Null: none, or refused. It needs no scene: AppRuntime plays it, or the
  // application's own process does (arena_host.h, sandbox_programs.h).
  std::shared_ptr<const arena_spec> arena;
  // Its requires: lists gl.scene as optional: on a host that draws no scene it opens without its
  // scene, and the warning that entry gets already says so (no second one: AppRuntime).
  bool scene_optional = false;
  // docs/roadmap/ARIADNE_CANVAS.md 5.2 its main_window: when it says `show: canvas`: what the main
  // view shows while it is in front (in place of its scene), its handlers run in its scope and its
  // bind: under its sub-prefix. Null otherwise: any other kind is the outermost document's, and
  // the loader warns that it is ignored.
  std::shared_ptr<const MainWindowSpec> main_window;
  bool has_scene() const { return scene.any() || !scenes.empty(); }
};

// The id of the window a mount's scene is drawn in (its scene window): its geometry and open state
// are at <sub-prefix>.tree.ariadne_scene.*.
constexpr const char *kSceneWindowId = "ariadne_scene";

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_MOUNT_SCENE_H
