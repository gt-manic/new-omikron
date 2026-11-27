#include "game/scene_nodes.h"

#include <utility>

#include "core/orig_addr.h"

namespace omikron::game {

SceneNodeTree::SceneNodeTree(const formats::ThreeDoModel& model) { addScene(model); }
SceneNodeTree::SceneNodeTree(std::shared_ptr<const formats::ThreeDoModel> model) { addScene(std::move(model)); }

int SceneNodeTree::addScene(const formats::ThreeDoModel& model) { return addScene(std::make_shared<const formats::ThreeDoModel>(model)); }

int SceneNodeTree::addScene(std::shared_ptr<const formats::ThreeDoModel> shared) {
  const formats::ThreeDoModel& model = *shared;
  models_.push_back(std::move(shared));
  const int scene = static_cast<int>(heads_.size());
  const int base = static_cast<int>(nodes_.size());
  nodes_.resize(nodes_.size() + model.nodes.size());
  const auto shift = [base](int i) { return i < 0 ? -1 : i + base; };
  for (size_t i = 0; i < model.nodes.size(); ++i) {
    const formats::Node& src = model.nodes[i];
    SceneNode& n = nodes_[static_cast<size_t>(base) + i];
    n.name = src.name;
    n.flags = src.flagsAfterLoad;
    n.parent = shift(src.parent);
    n.firstChild = shift(src.firstChild);
    n.nextSibling = shift(src.nextSibling);
    n.owner = n.home = scene;
    n.position = {src.pivot[0], src.pivot[1], src.pivot[2]};
    n.offset = {src.restOffset[0], src.restOffset[1], src.restOffset[2]};
  }
  heads_.push_back(shift(model.topNode));
  bases_.push_back(base);
  orderValid_ = false;
  return scene;
}

// The parent / child / sibling ids the original also rewrites in the objects (+0x30, +0x34, +0x38, +0xB4) are not kept:
// only the links matter here.
bool SceneNodeTree::link(int node, int scene, int parent) {
  ORIG_ADDR(0x004374e0);  // LinkObjectToParent
  SceneNode& n = nodes_[static_cast<size_t>(node)];
  if (scene < 0) scene = n.home;
  if (n.parent >= 0 || n.nextSibling >= 0 || n.owner >= 0) return false;
  if (parent < 0) {
    n.nextSibling = heads_[static_cast<size_t>(scene)];
    heads_[static_cast<size_t>(scene)] = node;
  } else {
    n.parent = parent;
    n.nextSibling = nodes_[static_cast<size_t>(parent)].firstChild;
    nodes_[static_cast<size_t>(parent)].firstChild = node;
  }
  walkSubtree(node, [&](int k) { nodes_[static_cast<size_t>(k)].owner = scene; });
  orderValid_ = false;
  dirty_ = true;
  return true;
}

void SceneNodeTree::detach(int node) {
  ORIG_ADDR(0x00437400);  // DetachObjectFromParent
  SceneNode& n = nodes_[static_cast<size_t>(node)];
  if (n.owner < 0) return;
  int* slot = n.parent >= 0 ? &nodes_[static_cast<size_t>(n.parent)].firstChild : &heads_[static_cast<size_t>(n.owner)];
  size_t budget = nodes_.size();
  while (*slot >= 0 && *slot != node && budget-- > 0) slot = &nodes_[static_cast<size_t>(*slot)].nextSibling;
  if (*slot == node) *slot = n.nextSibling;
  n.parent = -1;
  n.nextSibling = -1;
  walkSubtree(node, [&](int k) { nodes_[static_cast<size_t>(k)].owner = -1; });
  orderValid_ = false;
  dirty_ = true;
}

int SceneNodeTree::add(const std::string& name, int parent) {
  SceneNode n;
  n.name = name;
  n.parent = parent;
  n.owner = n.home = 0;
  if (heads_.empty()) {
    heads_.push_back(-1);
    bases_.push_back(0);
    models_.emplace_back();
  }
  const int index = static_cast<int>(nodes_.size());
  int* slot = nullptr;
  if (parent >= 0) {
    slot = &nodes_[static_cast<size_t>(parent)].firstChild;
  } else if (heads_[0] >= 0) {
    slot = &nodes_[static_cast<size_t>(heads_[0])].nextSibling;  // `WalkObjectTree` continues with the root's siblings
  } else {
    heads_[0] = index;
  }
  while (slot && *slot >= 0) slot = &nodes_[static_cast<size_t>(*slot)].nextSibling;
  if (slot) *slot = index;
  nodes_.push_back(std::move(n));
  orderValid_ = false;
  return index;
}

// Also visits the root's siblings: climbing stops only at a node with neither parent nor sibling. A cycle (invalid model)
// stops after as many visits as there are nodes.
void SceneNodeTree::walk(const std::function<void(int)>& visit, int scene) const {
  ORIG_ADDR(0x0048cf90);  // WalkObjectTree
  if (scene < 0 || static_cast<size_t>(scene) >= heads_.size()) return;
  int cur = heads_[static_cast<size_t>(scene)];
  size_t budget = nodes_.size();
  while (cur >= 0 && budget-- > 0) {
    visit(cur);
    if (nodes_[static_cast<size_t>(cur)].firstChild >= 0) {
      cur = nodes_[static_cast<size_t>(cur)].firstChild;
      continue;
    }
    int next = nodes_[static_cast<size_t>(cur)].nextSibling;
    while (next < 0) {
      cur = nodes_[static_cast<size_t>(cur)].parent;
      if (cur < 0) return;
      next = nodes_[static_cast<size_t>(cur)].nextSibling;
    }
    cur = next;
  }
}

void SceneNodeTree::walkSubtree(int root, const std::function<void(int)>& visit) const {
  ORIG_ADDR(0x0048cfe0);  // WalkObjectSubtree
  if (root < 0) return;
  int cur = root;
  size_t budget = nodes_.size();
  while (budget-- > 0) {
    visit(cur);
    if (nodes_[static_cast<size_t>(cur)].firstChild >= 0) {
      cur = nodes_[static_cast<size_t>(cur)].firstChild;
      continue;
    }
    if (cur == root) return;
    int next = nodes_[static_cast<size_t>(cur)].nextSibling;
    while (next < 0) {
      cur = nodes_[static_cast<size_t>(cur)].parent;
      if (cur < 0 || cur == root) return;
      next = nodes_[static_cast<size_t>(cur)].nextSibling;
    }
    cur = next;
  }
}

// Each match overwrites the previous one: the last node found wins.
int SceneNodeTree::findSubstring(int root, const std::string& part) const {
  ORIG_ADDR(0x00436d90);  // FindObjectByNameSubstring
  int found = -1;
  if (root < 0) return found;
  walkSubtree(root, [&](int i) {
    if (nodes_[static_cast<size_t>(i)].name.find(part) != std::string::npos) found = i;
  });
  return found;
}

// Exact, case-sensitive match (`MatchObjectNameExact` 0x436c90); the callback does not stop at the first match.
int SceneNodeTree::find(const std::string& name, int scene) const {
  ORIG_ADDR(0x00436c40);  // FindObjectNodeByName
  int found = -1;
  walk(
      [&](int i) {
        if (nodes_[static_cast<size_t>(i)].name == name) found = i;
      },
      scene);
  return found;
}

void SceneNodeTree::setWorldPosition(int i, const formats::Vec3& p) {
  ORIG_ADDR(0x004370a0);  // SetObjectWorldPosition
  SceneNode& n = nodes_[static_cast<size_t>(i)];
  dirty_ = true;
  if (n.parent >= 0) {
    const formats::Vec3& parent = nodes_[static_cast<size_t>(n.parent)].position;
    n.offset = {p[0] - parent[0], p[1] - parent[1], p[2] - parent[2]};
  } else {
    n.position = p;
  }
}

void SceneNodeTree::setRotation(int i, const Mat3& m) {
  ORIG_ADDR(0x00437160);  // SetObjectRotationMatrix
  SceneNode& n = nodes_[static_cast<size_t>(i)];
  n.flags |= kNodeRotationSetFlag;
  n.localRotation = m;
}

// Per-node reset is `ResetObjectDefaultTransform` (0x4371f0).
bool SceneNodeTree::resetTransform(int i, int mode) {
  ORIG_ADDR(0x00437190);  // ResetXForm
  auto reset = [&](int k) {
    SceneNode& n = nodes_[static_cast<size_t>(k)];
    n.flags &= ~kNodeRotationSetFlag;
    n.localRotation = kIdentity3;
  };
  if (mode == 4) {
    reset(i);
    return true;
  }
  if (mode != 8) return false;
  walkSubtree(i, reset);
  return true;
}

// Y (0x437c10) and Z (0x437c90) are identical but for the axis. Scales are only used by rendering.
bool SceneNodeTree::setScale(int i, char axis, float value, int mode) {
  ORIG_ADDR(0x00437b90);  // SetObjectScaleX
  const size_t a = axis == 'X' ? 0 : axis == 'Y' ? 1 : 2;
  if (mode == 4) {
    nodes_[static_cast<size_t>(i)].scale[a] = value;
    return true;
  }
  if (mode != 8) return false;
  walkSubtree(i, [&](int k) { nodes_[static_cast<size_t>(k)].scale[a] = value; });
  return true;
}

// The part of `TransformObjectPosition` that writes object+0x24. Each rendered frame, `CullAndRenderSceneObjects` (0x48d3b0)
// walks the non-culled subtrees: a child's position becomes parent + offset. So a child's script-visible position updates at
// render time, not on `SetObjectWorldPosition`.
// Deviation: culled subtrees keep last frame's positions in the original; everything is updated here.
void SceneNodeTree::propagatePositions() {
  ORIG_ADDR(0x00494650);  // TransformObjectPosition
  if (!dirty_) return;
  dirty_ = false;
  if (!orderValid_) {
    order_.clear();
    walk([&](int i) { order_.push_back(i); });
    orderValid_ = true;
  }
  for (const int i : order_) {
    SceneNode& n = nodes_[static_cast<size_t>(i)];
    if (n.parent < 0) continue;
    const formats::Vec3& p = nodes_[static_cast<size_t>(n.parent)].position;
    n.position = {p[0] + n.offset[0], p[1] + n.offset[1], p[2] + n.offset[2]};
  }
}

// Same kinematics as `SkeletonPose::bones`, plus the object's "world" position (object+0x24 = parent + offset, no rotation).
// Decors have no external matrix (`Parse3DOScene` leaves node+0x9C null).
void SceneNodeTree::applyParentTransform(int i) {
  ORIG_ADDR(0x004942a0);  // ApplyParentTransform
  SceneNode& n = nodes_[static_cast<size_t>(i)];
  const Mat3 local = n.hasExternal ? multiply(n.localRotation, n.external) : n.localRotation;  // `MultiplyMatrix3x3(node+0x38, node+0x9C)`
  if (n.parent < 0) {
    n.renderPosition = n.position;
    n.worldRotation = local;
    return;
  }
  const SceneNode& p = nodes_[static_cast<size_t>(n.parent)];
  n.position = {p.position[0] + n.offset[0], p.position[1] + n.offset[1], p.position[2] + n.offset[2]};
  const float x = n.offset[0], y = n.offset[1], z = n.offset[2];
  const Mat3& w = p.worldRotation;
  n.renderPosition = {w[3] * y + w[0] * x + w[6] * z + p.renderPosition[0], w[1] * x + w[4] * y + w[7] * z + p.renderPosition[1],
                      w[2] * x + w[5] * y + w[8] * z + p.renderPosition[2]};
  n.worldRotation = multiply(local, p.worldRotation);
}

void SceneNodeTree::applyTransforms(int i) {
  ORIG_ADDR(0x00440c80);  // ApplyToObjectChildren
  walkSubtree(i, [&](int k) { applyParentTransform(k); });
}

}  // namespace omikron::game
