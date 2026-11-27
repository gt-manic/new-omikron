#include "render/scene_mesh.h"

#include <vector>

#include "core/orig_addr.h"

namespace omikron::render {

ModelMesh buildSceneMesh(const formats::ThreeDoModel& model, game::SceneNodeTree& tree, int scene) {
  ORIG_ADDR(0x0048d3b0);  // CullAndRenderSceneObjects (kinematics of each top-level object before geometry submission)
  if (scene < 0 || static_cast<size_t>(scene) >= tree.sceneCount() || tree.sceneNodeCount(scene) != model.nodes.size()) return {};
  const int base = tree.sceneBase(scene);
  // Top-level objects are siblings (a scene model is a forest, nearly all nodes are roots).
  for (int root = tree.sceneTop(scene); root >= 0; root = tree.node(root).nextSibling) tree.applyTransforms(root);

  std::vector<game::SkeletonPose::Bone> bones(model.nodes.size());
  for (size_t i = 0; i < bones.size(); ++i) {
    const game::SceneNode& n = tree.node(base + static_cast<int>(i));
    bones[i].rotation = n.worldRotation;
    bones[i].position = n.renderPosition;
  }
  return buildPosedMesh(model, bones);
}

}  // namespace omikron::render
