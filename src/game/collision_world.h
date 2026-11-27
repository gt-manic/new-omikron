#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "formats/three_do.h"
#include "game/collision_math.h"
#include "game/scene_nodes.h"

namespace omikron::game {

using formats::Vec3;

// Scenery collision. The collision world is the scene render list (`g_pSceneRenderList`, 0x530a60): each scene contributes the
// nodes of its own `.3DO`, geometry in node space (position object+0x24, local matrix node+0x38). Queries walk every node: the
// original has no grid for static geometry.

// A node of the render list.
struct ObjectRef {
  SceneNodeTree* tree = nullptr;
  int node = -1;
  int scene = 0;  // 1 + scene rank in the render list (node +0x24, owner scene; 0 = none)
  bool valid() const { return tree != nullptr && node >= 0; }
  bool operator==(const ObjectRef& o) const { return tree == o.tree && node == o.node; }
};

// A node as the collision code sees it.
struct ObjectView {
  ObjectRef ref;
  const SceneNode* sn = nullptr;
  const formats::Node* src = nullptr;
  const formats::ThreeDoModel* model = nullptr;

  uint32_t flags() const { return sn->flags; }    // object +0x00
  uint32_t flags2() const { return src->flags2; }  // object +0x04
  const Vec3& position() const { return sn->position; }  // object +0x24
  const Mat3& matrix() const { return sn->localRotation; }  // node +0x38
  uint32_t vertexCount() const { return src->vertexCount; }      // object +0x40
  uint32_t triangleCount() const { return src->triangleCount; }  // object +0x44
  uint32_t quadCount() const { return src->quadCount; }          // object +0x48
  bool hasVertices() const { return model != nullptr && src->vertexCount != 0; }
  collision::VertexView vertices() const { return {model && !model->vertices.empty() ? &model->vertices[src->vertexStart].x : nullptr}; }
  const formats::Triangle& triangle(uint32_t i) const { return model->triangles[src->triangleStart + i]; }
  const formats::Quad& quad(uint32_t i) const { return model->quads[src->quadStart + i]; }
};

class CollisionWorld {
 public:
  // `AddSceneToRenderList` (0x443300) / `RemoveSceneFromRenderList`.
  void addScene(SceneNodeTree* tree) { scenes_.push_back(tree); }
  void removeScene(const SceneNodeTree* tree);
  void clear() { scenes_.clear(); }
  const std::vector<SceneNodeTree*>& scenes() const { return scenes_; }

  ObjectView view(const ObjectRef& ref) const;

  // `QueryObjectsInBox` (0x4430a0): calls `fn(view)` for each node whose bounding sphere touches `box` (min x, max x, min y, max y,
  // min z, max z); the center is rotated by the local matrix only when a script set one. `only` (context +0x1B8, non-null): the
  // render list is replaced by a one-node dummy scene (`PTR_g_pObjectQueryResultList`, 0x4c7764), same test.
  template <class F>
  void queryObjectsInBox(const float box[6], F&& fn, const ObjectRef* only = nullptr) const {
    const auto touches = [&](const ObjectView& v) {
      Vec3 c = {v.src->boundsCenter[0], v.src->boundsCenter[1], v.src->boundsCenter[2]};
      const float r = v.src->boundsRadius;
      if (v.flags() & kNodeRotationSetFlag) c = collision::transformVector(c, v.matrix());
      c = {v.position()[0] + c[0], v.position()[1] + c[1], v.position()[2] + c[2]};
      return c[0] - r <= box[1] && box[0] <= r + c[0] && c[1] - r <= box[3] && box[2] <= r + c[1] && c[2] - r <= box[5] && box[4] <= r + c[2];
    };
    if (only != nullptr) {
      const ObjectView v = view(*only);
      if (v.src != nullptr && touches(v)) fn(v);
      return;
    }
    for (size_t s = 0; s < scenes_.size(); ++s) {
      SceneNodeTree& tree = *scenes_[s];
      if (tree.sceneCount() == 0) continue;
      const int count = static_cast<int>(tree.sceneNodeCount(0));
      for (int i = 0; i < count; ++i) {
        ObjectView v = view({&tree, i, static_cast<int>(s) + 1});
        if (v.src == nullptr) continue;
        if (touches(v)) fn(v);
      }
    }
  }
  // 1 + index of the tree in the render list, 0 if absent: `ObjectRef::scene`.
  int sceneRank(const SceneNodeTree* tree) const {
    for (size_t s = 0; s < scenes_.size(); ++s)
      if (scenes_[s] == tree) return static_cast<int>(s) + 1;
    return 0;
  }

 private:
  std::vector<SceneNodeTree*> scenes_;
};

}  // namespace omikron::game
