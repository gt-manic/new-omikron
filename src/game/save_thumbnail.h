#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace omikron::game {

// Save thumbnail (`g_wSaveThumbnailPixels`, 0x907fe0): 128 x 96 pixels, 16-bit 5-5-5 (0x7C00 red, 0x03E0 green, 0x001F blue).
constexpr int kSaveThumbnailWidth = 128, kSaveThumbnailHeight = 96;
using SaveThumbnail = std::array<uint16_t, static_cast<size_t>(kSaveThumbnailWidth) * kSaveThumbnailHeight>;

enum class PixelOrder { Rgba, Bgra };  // byte order of a 32-bit source pixel

// `CaptureSaveThumbnail`: the world image (`width` x `height` 4-byte pixels, no row padding) shrunk to 128 x 96, keeping the top
// five bits of each channel. The original shrinks the back buffer with a DirectDraw `Blt`, whose filter is the driver's;
// here it is nearest neighbour (centre of each source block).
SaveThumbnail makeSaveThumbnail(std::span<const uint8_t> pixels, int width, int height, PixelOrder order);

}  // namespace omikron::game
