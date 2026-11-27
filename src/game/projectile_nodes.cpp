#include "game/projectile_nodes.h"

namespace omikron::game {

ProjectileNodes::Root ProjectileNodes::prepare(const Projectile& pr) {
  if (!pr.model || pr.modelNode < 0 || static_cast<size_t>(pr.modelNode) >= pr.model->nodes.size()) return {};
  const auto key = std::make_pair(pr.model.get(), pr.modelNode);
  auto found = roots_.find(key);
  if (found == roots_.end()) {
    auto scene = scenes_.find(pr.model.get());
    if (scene == scenes_.end()) scene = scenes_.emplace(pr.model.get(), tree_.addScene(pr.model)).first;  // the tree keeps the model: its address stays valid
    const int node = tree_.sceneBase(scene->second) + pr.modelNode;
    tree_.detach(node);
    for (int child = tree_.node(node).firstChild; child >= 0;) {
      const int next = tree_.node(child).nextSibling;
      tree_.detach(child);
      child = next;
    }
    tree_.link(node, scene->second, -1);
    found = roots_.emplace(key, Root{scene->second, node}).first;
  }
  const Root root = found->second;
  SceneNode& n = tree_.node(root.node);
  n.flags = pr.nodeFlags | kNodeRotationSetFlag;  // `SetObjectRotationMatrix` in `LaunchProjectile`
  n.position = pr.position;
  n.offset = {0.0f, 0.0f, 0.0f};
  n.localRotation = pr.rotation;
  n.scale = {pr.nodeScale[0], pr.nodeScale[1], pr.nodeScale[2]};
  n.hasExternal = false;
  n.lit = false;
  return root;
}

void ProjectileNodes::clear() {
  tree_ = SceneNodeTree();
  roots_.clear();
  scenes_.clear();
}

}  // namespace omikron::game
