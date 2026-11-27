#pragma once

#include <map>
#include <memory>
#include <utility>

#include "formats/three_do.h"
#include "game/projectiles.h"
#include "game/scene_nodes.h"

namespace omikron::game {

// Projectile clones as the renderer draws them. The original clones the source node (`CloneObjectNode(scene, source, 0x14)`) and links
// the copy at the head of the shooter's control scene, where `CullAndRenderSceneObjects` treats it as any top-level object.
// Deviation: area trees are left untouched; a separate tree holds each source model once, the source node made a childless root
// (the clone copies no children), and that node takes the projectile's state before each submission.
class ProjectileNodes {
 public:
  struct Root {
    int scene = -1;
    int node = -1;
  };
  // The node standing for the clone of `pr`, set to the projectile's state; scene -1: nothing to draw (no model).
  Root prepare(const Projectile& pr);
  SceneNodeTree& tree() { return tree_; }
  void clear();

 private:
  SceneNodeTree tree_;
  std::map<std::pair<const formats::ThreeDoModel*, int>, Root> roots_;
  std::map<const formats::ThreeDoModel*, int> scenes_;
};

}  // namespace omikron::game
