#pragma once

#include <vector>

#include "render/draw_list.h"
#include "render/ui_raster.h"

namespace omikron::render {

// Software rasterizer for CPU pipeline batches (`render/draw_list`): what Direct3D 6 does with `Render3DScene` buckets, on an
// RGBA image. Reference for the GPU renderer and capture for UI scene tests. Depth test GREATER on 1 / z, bilinear wrapped
// texture x vertex color, alpha key, alpha / additive / subtractive blends. Fog and the environment map are not drawn.
// `clip`: the layer viewport; depth is cleared inside it (`ClearZBufferRect`).
struct PageTextures {
  // RGBA material page (256 x 256 x 4 bytes), null if missing.
  std::function<const std::vector<uint8_t>*(uint32_t page)> page;
  // Render backend 1 (opcode 0x96, `render/grayscale.h`): texels reduced to luminance, like `o3de.frag`.
  bool grayscale = false;
};

void rasterizeBatches(const std::vector<DrawBatch>& batches, RasterImage& target, const Ui2dRect& clip, const PageTextures& textures);

}  // namespace omikron::render
