#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include "render/grayscale.h"
#include "render/scene_raster.h"

using namespace omikron;
using namespace omikron::render;

// Render backend 1 of the original (`SelectRenderBackend(1)`, tag opcode 0x96): grayscale 3D rendering.

// `Render3DSceneBackend1` (0x42ff80) and `Create3DTextureSurfaceBackend1` (0x4311c0): (299 R + 587 G + 114 B) / 1000.
TEST_CASE("Grayscale: integer luminance matches backend 1") {
  CHECK(luminance(0, 0, 0) == 0);
  CHECK(luminance(255, 255, 255) == 255);
  CHECK(luminance(255, 0, 0) == 76);
  CHECK(luminance(0, 255, 0) == 149);
  CHECK(luminance(0, 0, 255) == 29);
  CHECK(luminance(200, 100, 50) == 124);
  CHECK(grayRgb(0x80FF0000u) == 0x804C4C4Cu);  // alpha kept
  CHECK(grayRgb(0x00102030u) == 0x001D1D1Du);  // (16 x 299 + 32 x 587 + 48 x 114) / 1000 = 29
}

// `BuildColorLookupTable` (0x431010): the table used by `ClearBackSurfaceBackend1` / `FillBackSurfaceRectBackend1`, rebuilt
// the same way (three 64-step loops, start sum 3000, steps 4 x 299, 4 x 587, 4 x 114, gray = sum / 1000).
TEST_CASE("Grayscale: clear color follows the BuildColorLookupTable table") {
  int sumR = 3000;
  for (uint32_t r = 0; r < 64; ++r, sumR += 0x4AC) {
    int sumG = sumR;
    for (uint32_t g = 0; g < 64; ++g, sumG += 0x92C) {
      int sum = sumG;
      for (uint32_t b = 0; b < 64; ++b, sum += 0x1C8) {
        const uint32_t expected = static_cast<uint32_t>(sum / 1000);
        // All 8-bit colors falling in the same 6-bit cell share the same gray.
        CHECK_MESSAGE(grayClearComponent(r * 4, g * 4, b * 4) == expected, r, " ", g, " ", b);
        CHECK(grayClearComponent(r * 4 + 3, g * 4 + 3, b * 4 + 3) == expected);
      }
    }
  }
  CHECK(grayClearComponent(0, 0, 0) == 3);
  CHECK(grayClearComponent(255, 255, 255) == 255);
}

// Software rasterizer: with `grayscale`, the texel is reduced to its luminance before vertex color modulation.
TEST_CASE("Grayscale: software rasterizer converts texels") {
  std::vector<uint8_t> page(256 * 256 * 4);
  for (size_t i = 0; i < page.size(); i += 4) {
    page[i] = 255;      // R
    page[i + 1] = 0;    // G
    page[i + 2] = 0;    // B
    page[i + 3] = 255;  // A
  }
  DrawBatch batch;
  batch.bucket = 0;
  const auto corner = [](float x, float y) {
    DrawVertex v;
    v.x = x;
    v.y = y;
    v.z = v.rhw = 0.5f;
    v.diffuse = 0xFFFFFFFFu;
    return v;
  };
  batch.vertices = {corner(0, 0), corner(16, 0), corner(0, 16)};
  const std::vector<DrawBatch> batches = {batch};
  const auto render = [&](bool grayscale) {
    RasterImage image(16, 16);
    PageTextures textures;
    textures.page = [&](uint32_t p) { return p == 0 ? &page : nullptr; };
    textures.grayscale = grayscale;
    rasterizeBatches(batches, image, Ui2dRect{0, 0, 16, 16}, textures);
    return image.pixels[static_cast<size_t>(2 * 16 + 2)];  // 0xAABBGGRR
  };
  const uint32_t colored = render(false), gray = render(true);
  CHECK((colored & 0xFF) == 255);
  CHECK(((colored >> 8) & 0xFF) == 0);
  const uint32_t r = gray & 0xFF, g = (gray >> 8) & 0xFF, b = (gray >> 16) & 0xFF;
  CHECK(r == g);
  CHECK(g == b);
  CHECK(r >= 75);  // 0.299 x 255 = 76.2
  CHECK(r <= 77);
}
