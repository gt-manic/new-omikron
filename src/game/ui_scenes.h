#pragma once

#include <map>
#include <memory>

#include "formats/three_do.h"
#include "game/scene_nodes.h"
#include "game/ui_hooks.h"

namespace omikron::game {

// UI-only 3D scenes (`Load3DSceneFile`: a separate `Scene`, outside the world scene graph): the three spinning Sneak objects
// (`meshes\objets\setek.3do`, `anneau.3do`, `imager.3do`), the player character of the animated preview and the active object
// model (`LoadObjectModel`). The handle (`ui::UiScene::handle`) is what `Ui2dSceneLayer` carries to the display host.
class UiScenes {
 public:
  static constexpr int kActive = 1;       // `g_pActiveScene`: the world scene, resolved by the display host
  static constexpr int kSetek = 2, kAnneau = 3, kImager = 4;
  static constexpr int kAnimation = 5;    // `g_pAnimationSceneHandle`
  static constexpr int kShootWeapon = 7;  // `INT_004eb818`: held weapon model on shoot screen 0x22 (`ReloadSceneObjectForUi`)
  static constexpr int kShootRing = 6;    // `INT_004eb618`: shoot screen 0x22 `anneau.3do` (`InitializeShootHumanScreen`), not Sneak's
  static constexpr int kObjectBase = 0x100;  // + object slot (`g_dwPersoMeshRecords`: 48 records)

  // `Load3DSceneFile`: node matrices start at identity; an existing scene is replaced.
  void load(int handle, std::shared_ptr<const formats::ThreeDoModel> model);
  // `ReleaseSceneHandle`
  void release(int handle);
  bool loaded(int handle) const { return trees_.count(handle) != 0; }
  // Null if not loaded; the model scene is scene 0 of the tree.
  SceneNodeTree* tree(int handle);
  const SceneNodeTree* tree(int handle) const;
  // Main node as seen by the hooks (`FindObjectNodeByName(scene, 0)`: first node); `handle` 0 if not loaded.
  ui::UiScene view(int handle);

 private:
  std::map<int, std::unique_ptr<SceneNodeTree>> trees_;
};

}  // namespace omikron::game
