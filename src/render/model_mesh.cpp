#include "render/model_mesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <utility>

#include "core/orig_addr.h"

namespace omikron::render {

using formats::kLinkedVertexBit;
using formats::kNoTexture;
using formats::Node;
using formats::ThreeDoModel;

namespace {

constexpr uint32_t kHiddenMask = 0x800043;      // CullAndRenderSceneObjects
constexpr uint32_t kDoubleSidedFlag = 0x20000000;
constexpr uint32_t kHiddenAnchorFlag = 0x01;    // redirects linked vertices one level up

// Object the 0x8000 vertices come from (one hop at most, as in `SubmitMeshGeometry`).
int linkedNode(const ThreeDoModel& m, const Node& n) {
  if (n.parent < 0) return -1;
  const Node& parent = m.nodes[static_cast<size_t>(n.parent)];
  return (parent.flags & kHiddenAnchorFlag) ? parent.parent : n.parent;
}

}  // namespace

namespace {

// Vertex selection and rejection rules only; screen projection, buckets and lighting are not ported.
// With `bones` (from `SkeletonPose::bones()`), each vertex follows its owning node's bone.
ModelMesh buildMesh(const ThreeDoModel& model, const std::vector<game::SkeletonPose::Bone>* bones) {
  ORIG_ADDR(0x004951c0);  // SubmitMeshGeometry

  ModelMesh mesh;
  std::map<std::pair<uint32_t, bool>, std::vector<MeshVertex>> groups;
  float lo[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                 std::numeric_limits<float>::max()};
  float hi[3] = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                 std::numeric_limits<float>::lowest()};

  for (const Node& node : model.nodes) {
    if (node.flags & kHiddenMask) continue;
    const int link = linkedNode(model, node);

    struct Fetched {
      float position[3];
      float normal[3];
    };
    // Vertex `index` of the node (or of the linked object with bit 0x8000).
    auto fetch = [&](uint16_t index) -> std::optional<Fetched> {
      const Node* owner = &node;
      uint32_t local = index;
      if (index & kLinkedVertexBit) {
        if (link < 0) return std::nullopt;
        owner = &model.nodes[static_cast<size_t>(link)];
        local = index & ~kLinkedVertexBit;
      }
      if (local >= owner->vertexCount) return std::nullopt;
      const auto& v = model.vertices[owner->vertexStart + local];
      Fetched f;
      float world[3] = {v.x + owner->pivot[0], v.y + owner->pivot[1], v.z + owner->pivot[2]};
      float nrm[3] = {v.nx, v.ny, v.nz};
      if (bones) {
        const auto& bone = (*bones)[static_cast<size_t>(owner - model.nodes.data())];
        const formats::Vec3 p = game::transform({v.x, v.y, v.z}, bone.rotation);
        const formats::Vec3 q = game::transform({v.nx, v.ny, v.nz}, bone.rotation);
        for (int a = 0; a < 3; ++a) {
          world[a] = p[a] + bone.position[a];
          nrm[a] = q[a];
        }
      }
      f.position[0] = world[0];
      f.position[1] = -world[1];
      f.position[2] = -world[2];
      float n[3] = {nrm[0], -nrm[1], -nrm[2]};
      const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (len < 1e-6f) {
        n[0] = 0;
        n[1] = 0;
        n[2] = 1;  // zero normal (degenerate objects)
      } else {
        for (float& c : n) c /= len;
      }
      std::copy(n, n + 3, f.normal);
      return f;
    };

    auto emit = [&](uint32_t texture, const uint16_t* idx, const uint8_t (*uv)[2], int count,
                    const int* order) {
      if (texture == kNoTexture || texture >= model.textures.size()) {
        mesh.skippedTriangles += 1;
        return;
      }
      const auto& tex = model.textures[texture];
      std::vector<MeshVertex> out;
      for (int k = 0; k < count; ++k) {
        const int i = order[k];
        const auto f = fetch(idx[i]);
        if (!f) {
          mesh.skippedTriangles += 1;
          return;
        }
        MeshVertex mv;
        std::copy(f->position, f->position + 3, mv.position);
        std::copy(f->normal, f->normal + 3, mv.normal);
        mv.uv[0] = static_cast<float>(uv[i][0]) / static_cast<float>(tex.width);
        mv.uv[1] = static_cast<float>(uv[i][1]) / static_cast<float>(tex.height);
        out.push_back(mv);
      }
      auto& dst = groups[{texture, (node.flags & kDoubleSidedFlag) != 0}];
      dst.insert(dst.end(), out.begin(), out.end());
      for (const MeshVertex& v : out) {
        for (int a = 0; a < 3; ++a) {
          lo[a] = std::min(lo[a], v.position[a]);
          hi[a] = std::max(hi[a], v.position[a]);
        }
      }
    };

    static constexpr int kTri[3] = {0, 1, 2};
    static constexpr int kQuad[6] = {0, 1, 2, 0, 2, 3};
    for (uint32_t t = 0; t < node.triangleCount; ++t) {
      const auto& tri = model.triangles[node.triangleStart + t];
      emit(tri.texture, tri.v, tri.uv, 3, kTri);
    }
    for (uint32_t q = 0; q < node.quadCount; ++q) {
      const auto& quad = model.quads[node.quadStart + q];
      emit(quad.texture, quad.v, quad.uv, 3, kQuad);      // (0,1,2)
      emit(quad.texture, quad.v, quad.uv, 3, kQuad + 3);  // (0,2,3)
    }
  }

  for (auto& [key, verts] : groups) {
    MeshBatch batch;
    batch.texture = key.first;
    batch.doubleSided = key.second;
    batch.firstVertex = static_cast<uint32_t>(mesh.vertices.size());
    batch.vertexCount = static_cast<uint32_t>(verts.size());
    mesh.vertices.insert(mesh.vertices.end(), verts.begin(), verts.end());
    mesh.batches.push_back(batch);
  }
  if (!mesh.vertices.empty()) {
    std::copy(lo, lo + 3, mesh.boundsMin);
    std::copy(hi, hi + 3, mesh.boundsMax);
  }
  return mesh;
}

}  // namespace

ModelMesh buildRestPoseMesh(const ThreeDoModel& model) { return buildMesh(model, nullptr); }

ModelMesh buildPosedMesh(const ThreeDoModel& model, const std::vector<game::SkeletonPose::Bone>& bones) {
  return buildMesh(model, bones.size() == model.nodes.size() ? &bones : nullptr);
}

}  // namespace omikron::render
