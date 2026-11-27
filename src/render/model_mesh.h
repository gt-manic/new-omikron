#pragma once

#include <cstdint>
#include <vector>

#include "formats/three_do.h"
#include "game/skeleton_pose.h"

namespace omikron::render {

// Viewer mesh vertex: Y-up position and normal, UVs normalized by the texture size.
struct MeshVertex {
  float position[3];
  float normal[3];
  float uv[2];
};

// Consecutive triangles sharing a texture and face mode.
struct MeshBatch {
  uint32_t texture = 0;       // index into ThreeDoModel::textures
  bool doubleSided = false;   // node has flag 0x20000000
  uint32_t firstVertex = 0;
  uint32_t vertexCount = 0;   // multiple of 3
};

struct ModelMesh {
  std::vector<MeshVertex> vertices;
  std::vector<MeshBatch> batches;
  float boundsMin[3] = {0, 0, 0};
  float boundsMax[3] = {0, 0, 0};
  uint32_t skippedTriangles = 0;  // no texture, or linked vertex not found
};

// Rest-pose mesh for the viewer: world vertex = node vertex + node pivot, then (x, y, z) -> (x, -y, -z) from the original
// frame (Y down, forward = -Z) to Y up (forward = +Z), a 180° rotation about X.
//
// Rules from `SubmitMeshGeometry` (0x4951c0) and `CullAndRenderSceneObjects` (0x48d3b0):
//  - nodes with `flags & 0x800043` are not drawn;
//  - a vertex index with bit 0x8000 comes from the linked object: the node's parent, or once more the grandparent if the
//    parent has `flags & 1`;
//  - quads (never linked) give triangles (0,1,2) and (0,2,3);
//  - triangles without texture (kNoTexture) are not drawn.
// Atlas offsets and lighting are not applied.
ModelMesh buildRestPoseMesh(const formats::ThreeDoModel& model);

// Same mesh deformed by a pose (`SkeletonPose::bones()`, one bone per node). Each vertex is bound rigidly to its owning node
// (the linked node for bit 0x8000), as in the engine: world = node vertex * bone rotation + bone position.
// Topology (batches, vertex counts) does not depend on the pose, so batches keep their place across calls.
ModelMesh buildPosedMesh(const formats::ThreeDoModel& model, const std::vector<game::SkeletonPose::Bone>& bones);

}  // namespace omikron::render
