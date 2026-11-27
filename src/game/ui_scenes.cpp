#include "game/ui_scenes.h"

#include "core/orig_addr.h"

namespace omikron::game {

// Texture reads, memory and load order are those of `MaterialPool` on the display side.
void UiScenes::load(int handle, std::shared_ptr<const formats::ThreeDoModel> model) {
  ORIG_ADDR(0x0044ea10);  // Load3DSceneFile
  if (!model) {
    trees_.erase(handle);
    return;
  }
  trees_[handle] = std::make_unique<SceneNodeTree>(std::move(model));
}

void UiScenes::release(int handle) {
  ORIG_ADDR(0x00441a00);  // ReleaseSceneHandle
  trees_.erase(handle);
}

SceneNodeTree* UiScenes::tree(int handle) {
  const auto it = trees_.find(handle);
  return it == trees_.end() ? nullptr : it->second.get();
}

const SceneNodeTree* UiScenes::tree(int handle) const {
  const auto it = trees_.find(handle);
  return it == trees_.end() ? nullptr : it->second.get();
}

// `FindObjectNodeByName` (0x436c40) with a null name: the first node of the scene; position at node +0x24,
// box at +0x5C / +0x68 (`GetObjectBoundingBox`).
ui::UiScene UiScenes::view(int handle) {
  ui::UiScene scene;
  SceneNodeTree* t = tree(handle);
  if (t == nullptr) return scene;
  scene.handle = handle;
  const int node = t->sceneTop(0);
  if (node < 0) return scene;
  scene.hasNode = true;
  scene.position = t->position(node);
  if (const SceneNodeTree::Geometry g = t->geometry(node); g.source != nullptr) {
    for (size_t k = 0; k < 3; ++k) {
      scene.boxMin[k] = g.source->boxMin[k];
      scene.boxMax[k] = g.source->boxMax[k];
    }
  }
  scene.setRotation = [t, node](const Mat3& m) { t->node(node).localRotation = m; };  // node +0x38
  return scene;
}

}  // namespace omikron::game
