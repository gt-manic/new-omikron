#include "game/collision_world.h"

#include <algorithm>

namespace omikron::game {

void CollisionWorld::removeScene(const SceneNodeTree* tree) { scenes_.erase(std::remove(scenes_.begin(), scenes_.end(), tree), scenes_.end()); }

ObjectView CollisionWorld::view(const ObjectRef& ref) const {
  ObjectView v;
  v.ref = ref;
  if (!ref.valid()) return v;
  v.sn = &ref.tree->node(ref.node);
  const SceneNodeTree::Geometry g = ref.tree->geometry(ref.node);
  v.src = g.source;
  v.model = g.model;
  return v;
}

}  // namespace omikron::game
