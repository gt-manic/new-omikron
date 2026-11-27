#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"
#include "formats/three_do.h"

namespace omikron::formats {

// Texture decoded from a `.3DT`, with its own palette as stored on disk. Indices are `0..(1 << formatCode) - 1`;
// the original then shifts 16-color textures into a shared 256-color palette, which this loader does not do.
struct DecodedTexture {
  TextureDescriptor descriptor;
  std::vector<uint8_t> palette;  // RGB, paletteBytes() bytes
  std::vector<uint8_t> indices;  // width * height bytes, row by row
  bool wasCompressed = false;
};

struct ThreeDt {
  std::vector<DecodedTexture> textures;
  size_t trailingBytes = 0;  // bytes after the last texture (always 0 in the game files)
};

// For each `.3DO` texture descriptor, in order: an RGB palette then the texture data, raw or LZSS.
Result<ThreeDt> decodeThreeDt(std::span<const TextureDescriptor> descriptors,
                              std::span<const uint8_t> data);

}  // namespace omikron::formats
