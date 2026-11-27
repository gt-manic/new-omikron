#include "formats/bmp.h"

#include <cstring>
#include <string>

namespace omikron::formats {

namespace {

uint32_t u32(std::span<const uint8_t> d, size_t at) { return uint32_t{d[at]} | uint32_t{d[at + 1]} << 8 | uint32_t{d[at + 2]} << 16 | uint32_t{d[at + 3]} << 24; }
uint16_t u16(std::span<const uint8_t> d, size_t at) { return static_cast<uint16_t>(d[at] | d[at + 1] << 8); }

}  // namespace

Result<Bitmap> parseBmp(std::span<const uint8_t> file) {
  if (file.size() < 54 || file[0] != 'B' || file[1] != 'M') return Error{"BMP: missing header"};
  const uint32_t pixelOffset = u32(file, 10);
  const uint32_t headerSize = u32(file, 14);
  if (headerSize < 40) return Error{"BMP: unsupported info header (" + std::to_string(headerSize) + " bytes)"};
  const int32_t width = static_cast<int32_t>(u32(file, 18));
  const int32_t rawHeight = static_cast<int32_t>(u32(file, 22));
  const uint16_t bits = u16(file, 28);
  const uint32_t compression = u32(file, 30);
  if (compression != 0) return Error{"BMP: unsupported compression"};
  if (bits != 8 && bits != 24) return Error{"BMP: unsupported bit depth (" + std::to_string(bits) + " bits)"};
  if (width <= 0 || rawHeight == 0 || width > 8192 || (rawHeight > 8192 || rawHeight < -8192)) return Error{"BMP: invalid dimensions"};
  const bool bottomUp = rawHeight > 0;
  const int height = bottomUp ? rawHeight : -rawHeight;
  const size_t stride = ((static_cast<size_t>(width) * bits + 31) / 32) * 4;
  if (pixelOffset > file.size() || file.size() - pixelOffset < stride * static_cast<size_t>(height)) return Error{"BMP: truncated pixels"};
  uint32_t palette[256] = {};
  if (bits == 8) {
    uint32_t colors = u32(file, 46);
    if (colors == 0 || colors > 256) colors = 256;
    const size_t paletteAt = 14 + headerSize;
    if (paletteAt + 4 * static_cast<size_t>(colors) > file.size()) return Error{"BMP: truncated palette"};
    for (uint32_t i = 0; i < colors; ++i) {
      const uint8_t b = file[paletteAt + 4 * i], g = file[paletteAt + 4 * i + 1], r = file[paletteAt + 4 * i + 2];
      palette[i] = uint32_t{r} | uint32_t{g} << 8 | uint32_t{b} << 16 | 0xFF000000u;
    }
  }
  Bitmap out;
  out.width = width;
  out.height = height;
  out.pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
  for (int y = 0; y < height; ++y) {
    const size_t srcRow = pixelOffset + stride * static_cast<size_t>(bottomUp ? height - 1 - y : y);
    for (int x = 0; x < width; ++x) {
      uint32_t px;
      if (bits == 8) {
        px = palette[file[srcRow + static_cast<size_t>(x)]];
      } else {
        const size_t at = srcRow + 3 * static_cast<size_t>(x);
        px = uint32_t{file[at + 2]} | uint32_t{file[at + 1]} << 8 | uint32_t{file[at]} << 16 | 0xFF000000u;
      }
      out.pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] = px;
    }
  }
  return out;
}

uint32_t colorKeyed(uint32_t rgba) {
  const uint32_t r = rgba & 0xFF, g = (rgba >> 8) & 0xFF, b = (rgba >> 16) & 0xFF;
  const bool key = (r >> 3) == 0 && (g >> 3) == 0 && (b >> 3) == 0;
  return key ? (rgba & 0x00FFFFFFu) : (rgba | 0xFF000000u);
}

}  // namespace omikron::formats
