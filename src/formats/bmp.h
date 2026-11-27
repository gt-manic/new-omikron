#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Uncompressed Windows `.BMP` (`I2D\bitmaps`, `IMAGES`), 8-bit paletted or 24-bit, bottom-up or top-down.
// The original loads it with `LoadImageA` and copies it into a DirectDraw surface keyed on color 0
// (`CreateSurfaceFromImage`, 0x428db0).
struct Bitmap {
  int width = 0, height = 0;
  std::vector<uint32_t> pixels;  // 0xAABBGGRR, top-down, alpha 255
};

Result<Bitmap> parseBmp(std::span<const uint8_t> file);

// UI surface pixel: alpha 0 when the color, reduced to 5 bits per channel, is black (the color key).
// Deviation: the original keeps green at 6 bits, which leaves the (4, 4, 4) background of `gfxint.BMP`
// opaque, a black box behind the start-menu logo. Use `g >> 2` below to get it back.
uint32_t colorKeyed(uint32_t rgba);

}  // namespace omikron::formats
