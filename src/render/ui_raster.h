#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "formats/bmp.h"
#include "game/text_font.h"
#include "render/ui_command_list.h"

namespace omikron::render {

// Software compositor for the 2D command list: what Direct3D 6 and DirectDraw do with `Flush2DRenderList` commands, on a
// screen-sized RGBA image. Reference for the GPU path and capture for tests.
//
// Blend flags (`Ui2dQuad`): 0 replace; 1 additive (dst + src); 2 subtractive (dst x (1 - src)); 4 alpha INVERTED versus 3D, the
// vertex holds the kept BACKGROUND share (src x (1 - alpha) + dst x alpha). Wireframe (0x10) draws the outline only.
// Flat shading uses the first vertex color.
struct RasterImage {
  int width = 0, height = 0;
  std::vector<uint32_t> pixels;  // 0xAABBGGRR
  RasterImage() = default;
  RasterImage(int w, int h) : width(w), height(h), pixels(static_cast<size_t>(w) * static_cast<size_t>(h), 0xFF000000u) {}
};

struct RasterSources {
  const game::TextSurface* text = nullptr;                                  // text surface (`Ui2dTextBlit`, color key: alpha 0)
  std::function<const formats::Bitmap*(int image)> images;                  // UI images (`Ui2dBlit`)
  const formats::Bitmap* cloud = nullptr;                                   // cloud surface (640 x 480, `Ui2dCloud`, color key: alpha 0)
  // 3D scene layers (`Ui2dSceneLayer`): the host resolves `layer.scene` and draws it into the image; ignored without it.
  std::function<void(const Ui2dSceneLayer& layer, RasterImage& target)> sceneLayer;
};

// Runs commands in `list.ordered()` order; a scene layer is drawn in place, later commands on top.
void rasterize(const Ui2dList& list, RasterImage& target, const RasterSources& sources);

// Writes the image as a 24-bit `.bmp` (diagnostics).
bool writeBmp(const RasterImage& image, const char* path);

}  // namespace omikron::render
