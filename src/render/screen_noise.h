#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace omikron::render {

// UI screen noise (`RenderScreenNoiseOverlay` 0x432940, called by `Render2DUiNoiseOverlay` 0x481090 for each `Ui2dNoise` command).
// The original locks the 16-bit back surface and edits it on the CPU. The sequence depends only on `rand()` and the rectangle, never
// on pixel contents, which are only moved (`memmove` of a shifted row), replaced (four grays) or lightened (OR with a dark gray). So
// the port runs the same operations and draws on a surface of tokens recording where each pixel comes from; the resulting
// `NoiseEffect` then applies to any image, in the software compositor or on the GPU.
//
// The surface is assumed linear (pitch = width) and 5-6-5, like the rest of the engine (`ConvertRgbToSurfaceColor`).
// Deviation: writes outside the surface are dropped and reads return black; the original touches neighboring memory.

// Changed pixels: linear index (row x pitch + column), index of the pixel it copies (or -1: `value` is stored) and bits ORed
// after the copy or store (`mask`).
struct NoiseEffect {
  struct Entry {
    int32_t index = 0;
    int32_t source = -1;
    uint16_t value = 0;
    uint16_t mask = 0;
  };
  int pitch = 0;
  std::vector<Entry> entries;  // by increasing index
};

// The effect's three globals (`DAT_0052b94c`, `DAT_0052b950`, `DAT_0052b954`, initially zero).
class ScreenNoise {
 public:
  using Rand = std::function<int(uint32_t caller)>;  // `caller`: address after the `rand()` call

  // One run of `RenderScreenNoiseOverlay` on a rectangle of a `surfaceWidth` x `surfaceHeight` surface; advances the state, draws in
  // the original's order.
  std::shared_ptr<const NoiseEffect> render(int x, int y, int width, int height, int surfaceWidth, int surfaceHeight, const Rand& rand);

  int offset = 0;   // `DAT_0052b94c`: band row, +4 per call
  int bands = 0;    // `DAT_0052b950`: bands are drawn
  int density = 0;  // `DAT_0052b954`: dot sparseness (8 -> 0)
};

// `ConvertRgbToSurfaceColor` (0x440af0) for gray `v` in 5-6-5, and the inverse: 5-6-5 expanded to 8 bits per channel.
uint16_t noiseGrey565(uint8_t v);
uint32_t expand565(uint16_t v);  // 0xAABBGGRR, alpha 255

// Applies the effect to a 0xAABBGGRR image: touched pixels are quantized to 5-6-5 (the original's surface format), copied / stored /
// ORed, then expanded; others are kept. Sources are read before any write.
void applyNoise(const NoiseEffect& effect, std::vector<uint32_t>& pixels, int width, int height);
uint16_t quantize565(uint32_t abgr);

}  // namespace omikron::render
