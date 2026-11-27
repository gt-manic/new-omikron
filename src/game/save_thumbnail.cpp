#include "game/save_thumbnail.h"

#include <algorithm>

#include "core/orig_addr.h"

namespace omikron::game {

SaveThumbnail makeSaveThumbnail(std::span<const uint8_t> pixels, int width, int height, PixelOrder order) {
  ORIG_ADDR(0x004331b0);  // CaptureSaveThumbnail
  SaveThumbnail out{};
  if (width <= 0 || height <= 0 || pixels.size() < static_cast<size_t>(width) * static_cast<size_t>(height) * 4) return out;
  const int redAt = order == PixelOrder::Rgba ? 0 : 2, blueAt = order == PixelOrder::Rgba ? 2 : 0;
  for (int y = 0; y < kSaveThumbnailHeight; ++y) {
    const int sy = std::min(height - 1, (2 * y + 1) * height / (2 * kSaveThumbnailHeight));
    for (int x = 0; x < kSaveThumbnailWidth; ++x) {
      const int sx = std::min(width - 1, (2 * x + 1) * width / (2 * kSaveThumbnailWidth));
      const uint8_t* p = pixels.data() + (static_cast<size_t>(sy) * static_cast<size_t>(width) + static_cast<size_t>(sx)) * 4;
      out[static_cast<size_t>(y) * kSaveThumbnailWidth + static_cast<size_t>(x)] = static_cast<uint16_t>(((p[redAt] >> 3) << 10) | ((p[1] >> 3) << 5) | (p[blueAt] >> 3));
    }
  }
  return out;
}

}  // namespace omikron::game
