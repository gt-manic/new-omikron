#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "formats/animation.h"
#include "formats/three_do.h"
#include "game/skeleton_pose.h"

namespace omikron::game {

// Node tree of a 3D scene (`Load3DSceneFile` / `Parse3DOScene` 0x44df10: an area's decor, or a character model). Each node
// merges two original structures: the 0xB8-byte `SceneNode` created at load (one per `.3DO` object) and the file's
// `SceneObject` it points to (`*node`). Only the fields read or written by sequence commands and child kinematics are kept;
// geometry stays in the `ThreeDoModel`.
struct SceneNode {
  std::string name;  // object+0x10
  uint32_t flags = 0;  // object+0x00; bit 0x80000: a script set the local matrix (`ResetXForm` clears it)
  int parent = -1, firstChild = -1, nextSibling = -1;  // node+0x08, +0x0C, +0x04
  int owner = -1;  // node+0x24: scene whose tree holds the node (-1: detached)
  int home = -1;   // node+0x28: scene of its own 3DO file

  formats::Vec3 position = {};  // object+0x24: "world" position read and written by scripts (pivot at load)
  formats::Vec3 offset = {};    // object+0x80 (`embeddedInstance`+0x30): offset from the parent's position
  formats::Vec3 renderPosition = {};  // node+0x2C: position after child kinematics (`ApplyParentTransform`)
  Mat3 localRotation = kIdentity3;    // node+0x38: local matrix (identity `g_flDefaultTransformMatrix` at load)
  Mat3 worldRotation = {};            // node+0x5C: world matrix from child kinematics
  formats::Vec3 scale = {1, 1, 1};    // node+0x80 / +0x84 / +0x88
  Mat3 external = kIdentity3;         // node+0x9C: `SetObjectWorldMatrix` (a character's `Perso` orientation), on the root node
  bool hasExternal = false;           // node+0x9C pointer non-null and node+0xA0 guard not -1,0
  // Vertices shown instead of the model's (a speaking face: `CopyObjectVertexFrame` 0x437380 writes `.3DM` stream positions
  // and normals into the object's vertices). Null: the model's. Per node, since the model is shared.
  std::shared_ptr<const std::vector<formats::Vertex>> vertexOverride;
  bool lit = false;                   // node+0xB4 != -1: in the light grid (`RegisterObjectLight`), lit by the scene
};

constexpr uint32_t kNodeRotationSetFlag = 0x80000;

class SceneNodeTree {
 public:
  SceneNodeTree() = default;
  // One node per model node, same order; position = pivot, offset = `restOffset`. This is scene 0.
  explicit SceneNodeTree(const formats::ThreeDoModel& model);
  explicit SceneNodeTree(std::shared_ptr<const formats::ThreeDoModel> model);

  // Appends another `.3DO` scene (a character model: `Load3DSceneFile`) and returns its number (>= 1); its nodes follow the
  // existing ones, from `sceneBase(n)`. Nodes move between scenes with `link` / `detach`, as the original links character
  // models into the area scene.
  int addScene(const formats::ThreeDoModel& model);
  // Same, without copying the model (the tree keeps it; its geometry is used for collisions).
  int addScene(std::shared_ptr<const formats::ThreeDoModel> model);
  int sceneBase(int scene) const { return bases_[static_cast<size_t>(scene)]; }
  // First top-level node of the scene (`Scene+0x04`), -1 if empty.
  int sceneTop(int scene) const { return heads_[static_cast<size_t>(scene)]; }
  size_t sceneCount() const { return heads_.size(); }
  // A scene's `.3DO` model (null for the empty scene); an area decor carries the scene lights.
  const formats::ThreeDoModel* sceneModel(int scene) const { return models_[static_cast<size_t>(scene)].get(); }
  const std::shared_ptr<const formats::ThreeDoModel>& sceneModelShared(int scene) const { return models_[static_cast<size_t>(scene)]; }
  // Nodes of the scene's own `.3DO` file (its object array), even when linked elsewhere.
  size_t sceneNodeCount(int scene) const { return models_[static_cast<size_t>(scene)] ? models_[static_cast<size_t>(scene)]->nodes.size() : 0; }

  // Geometry of the node's source model; null for a stand-in node.
  struct Geometry {
    const formats::ThreeDoModel* model = nullptr;
    const formats::Node* source = nullptr;
  };
  Geometry geometry(int node) const {
    const SceneNode& n = nodes_[static_cast<size_t>(node)];
    if (n.home < 0 || static_cast<size_t>(n.home) >= models_.size() || !models_[static_cast<size_t>(n.home)]) return {};
    const formats::ThreeDoModel* m = models_[static_cast<size_t>(n.home)].get();
    return {m, &m->nodes[static_cast<size_t>(node - bases_[static_cast<size_t>(n.home)])]};
  }

  // `SceneNode::vertexOverride` or the model's slice; empty for a stand-in node.
  std::span<const formats::Vertex> vertices(int node) const {
    const SceneNode& n = nodes_[static_cast<size_t>(node)];
    if (n.vertexOverride) return *n.vertexOverride;
    const Geometry g = geometry(node);
    if (!g.source) return {};
    return std::span<const formats::Vertex>(g.model->vertices).subspan(g.source->vertexStart, g.source->vertexCount);
  }

  // `LinkObjectToParent`: the detached node becomes the first child of `parent` (or first root of `scene`), its subtree owned
  // by `scene` (< 0: its home scene). False, with no change, if the node is already linked.
  bool link(int node, int scene, int parent = -1);
  // `DetachObjectFromParent`: unlinks the node from its siblings and parent; its subtree loses its owner.
  void detach(int node);

  // Adds a model-less node (test trees) as the last child of `parent`; with no parent, the root or else the root's last
  // sibling (the walk visits them). Returns its index.
  int add(const std::string& name, int parent = -1);

  size_t size() const { return nodes_.size(); }
  const SceneNode& node(int i) const { return nodes_[static_cast<size_t>(i)]; }
  SceneNode& node(int i) { return nodes_[static_cast<size_t>(i)]; }
  int top() const { return heads_.empty() ? -1 : heads_[0]; }

  // `WalkObjectTree`: pre-order from the scene's root, then the next sibling.
  void walk(const std::function<void(int)>& visit, int scene = 0) const;
  // `WalkObjectSubtree`: the subtree of `root`, root included.
  void walkSubtree(int root, const std::function<void(int)>& visit) const;

  // `FindObjectByNameSubstring`: the last node of `root`'s subtree whose name contains `part` (case-sensitive), or -1.
  int findSubstring(int root, const std::string& part) const;
  // `FindObjectNodeByName`: the last node with this name in walk order (each match overwrites the previous), or -1.
  int find(const std::string& name, int scene = 0) const;

  // `SetObjectWorldPosition`: a child stores the difference from its parent's position (parent rotation ignored), a root
  // the position itself.
  void setWorldPosition(int i, const formats::Vec3& p);
  // Position read by scripts (object+0x24).
  const formats::Vec3& position(int i) const { return nodes_[static_cast<size_t>(i)].position; }
  // `OffsetObjectPosition` (0x437110): adds to object+0x24 directly, not through the parent.
  void offsetPosition(int i, const formats::Vec3& d) {
    formats::Vec3& p = nodes_[static_cast<size_t>(i)].position;
    p = {p[0] + d[0], p[1] + d[1], p[2] + d[2]};
  }
  // `SetObjectRotationMatrix`: sets bit 0x80000 and copies the matrix.
  void setRotation(int i, const Mat3& m);
  // `ResetXForm` mode 4 (node) or 8 (subtree): clears the bit and restores identity; other modes return false.
  bool resetTransform(int i, int mode);
  // `SetObjectScaleX/Y/Z`: mode 4 (node) or 8 (subtree); other modes return false. `axis`: 'X', 'Y' or 'Z'.
  bool setScale(int i, char axis, float value, int mode);

  // What rendering does each frame: child position = parent position + offset, parents first. No-op if nothing moved.
  void propagatePositions();

  // `ApplyToObjectChildren`: `ApplyParentTransform` over the subtree of `i`, root included (its parent must be up to date).
  void applyTransforms(int i);

 private:
  void applyParentTransform(int i);

  std::vector<SceneNode> nodes_;
  std::vector<int> heads_;  // first root of each scene
  std::vector<int> bases_;  // index of each scene's first node
  std::vector<std::shared_ptr<const formats::ThreeDoModel>> models_;  // null for the empty scene
  bool dirty_ = false;  // a position was set since the last propagation
  std::vector<int> order_;  // `walk` order, cached until the tree changes
  bool orderValid_ = false;
};

}  // namespace omikron::game
