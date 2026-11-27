#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "formats/animation.h"
#include "formats/three_do.h"

namespace omikron::game {

// Geometry added to a scene for one frame: lists opened by `BeginInsertPolygon` (0x472bf0) at the start of `RenderGameFrame`
// and emptied for every loaded scene by `CloseInsertPolygon` (0x472c30) after `Flush2DRenderList`. A vertex (`AddPolygonIndex`,
// 0x472cf0, 0x10 bytes) is a world position, indexed by insertion rank; a triangle (`InsertPolygonVertex`, 0x472c90, 0x28 bytes)
// holds three indices, byte UVs, per-corner colors, texture descriptor, object flags and max alpha. Both lists are head-linked in
// the scene (+0x18C and +0x188, counts +0x194 and +0x190). The only producer is the character shadow (`AddCharacterShadowBlob`);
// rendering is `SubmitMeshVertices` (0x496fc0, `render::SceneRasterList::submitInserted`).
struct InsertedPolygons {
  // Buffers shared by all scenes, per frame (`g_nInsertPolygonIndex`, `g_dwInsertPolygonVertexCount`).
  static constexpr size_t kVertexCapacity = 2000;
  static constexpr size_t kTriangleCapacity = 1000;

  struct Triangle {
    uint16_t v[3] = {};                            // +0x00
    uint8_t uv[3][2] = {};                         // +0x06
    uint32_t color[3] = {};                        // +0x0C / +0x10 / +0x14: per-corner color (bytes B, G, R)
    const formats::ThreeDoModel* model = nullptr;  // +0x18: texture descriptor (`scene+0x14 + texture * 0x50`): its model and index
    uint32_t texture = 0;
    uint32_t flags = 0;                            // +0x1C: object flags (`g_dwMeshGeometryFlags`)
    float alpha = 0;                               // +0x20: max alpha (`ftol(alpha * 255)`)
  };

  std::vector<formats::Vec3> vertices;  // insertion order
  std::vector<Triangle> triangles;      // insertion order (`SubmitMeshVertices` walks them last to first)

  void clear() {
    vertices.clear();
    triangles.clear();
  }
};

}  // namespace omikron::game
