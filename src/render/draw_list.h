#pragma once

#include <cstdint>
#include <vector>

#include "render/cpu_pipeline.h"

namespace omikron::render {

// Pretransformed vertex as `Render3DScene` hands it to Direct3D (FVF 0x1C4: XYZRHW, diffuse, specular, one UV set; 0x2C4 with the
// second set for 0x40 buckets).
struct DrawVertex {
  float x = 0, y = 0;      // screen position, plus the viewport corner; mirrored horizontally if requested
  float z = 0, rhw = 0;    // both are 1 / view depth
  uint32_t diffuse = 0;    // (alpha << 24) | 0x00RRGGBB
  uint32_t specular = 0;   // CPU-computed fog; zero when the device does table fog
  float u = 0, v = 0;
  float u2 = 0, v2 = 0;    // 0x40 buckets
  uint32_t source = 0;     // diagnostics: the model vertex color
  float viewZ = 0;         // depth (1 / rhw); table fog is linear in W between `fogStart` and `fogEnd`
  // Deviation: enhanced lighting (`PipelineSettings::enhancedLighting`), absent from the original. Camera-space position (with
  // `viewZ`) and normal, unlit color (0x00RRGGBB) and the object's lights, `lightCount` from `lightFirst` in `DrawBatch::lights`.
  // `lightCount` 0: `diffuse` is the final color.
  float viewX = 0, viewY = 0;
  float normal[3] = {0, 0, 0};
  uint32_t ambient = 0;
  uint32_t lightFirst = 0, lightCount = 0;
};

// One draw: all triangles of a bucket, in traversal order.
struct DrawBatch {
  uint32_t bucket = 0;     // bits 0x003F material page, 0x40 second texture, 0x80 near, 0x100 additive, 0x200 subtractive,
                           // 0x400 color key, 0x800 extended fog, 0x1000 far fade, 0x2000 transparent
  std::vector<DrawVertex> vertices;  // 3 par triangle
  std::vector<ViewLight> lights;     // enhanced lighting: lights of the draw's objects (`DrawVertex::lightFirst`)
};

struct DrawListSettings {
  float viewportLeft = 0, viewportTop = 0;   // scene+0x198 / +0x19A
  bool mirrorX = false;                      // `g_dwObjectDrawMirrorX` (floor mirror reflected view)
  bool wireframe = false;                    // scene+0x160 == 0: white diffuse
  bool tableFog = true;                      // `g_dwD3DTableFogSupported`: the device does fog, specular zero
  uint8_t fogRed = 0, fogGreen = 0, fogBlue = 0;  // scene+0x150
  float screenWidth = 0;                     // 0x007CAD2C: screen width (for the mirror)
  bool grayscale = false;                    // backend 1 (`Render3DSceneBackend1`, opcode 0x96): colors and fog reduced to luminance
};

// `Render3DScene` (0x460060), or `Render3DSceneBackend1` (0x42ff80) with `settings.grayscale`: non-empty buckets 0..0x3FFF in
// increasing order, converted to pretransformed vertices.
std::vector<DrawBatch> buildDrawBatches(const SceneRasterList& list, const SceneView& view, const DrawListSettings& settings);

}  // namespace omikron::render
