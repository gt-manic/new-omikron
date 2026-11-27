#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Area radar map `RADAR\<name>.WRE`: a wireframe mesh that `LoadRadarMap` (0x42ee70) loads raw and
// `RenderRadarMap` (0x42f000) reads in place:
//   u32 vertex count; u32 segment count;
//   vertices x { f32 x, y, z } (world coordinates, Y down as in the rest of the game);
//   segments x { u16 a, u16 b } (vertex indices).
struct WreFile {
  std::vector<std::array<float, 3>> vertices;
  std::vector<std::array<uint16_t, 2>> segments;
};

// Rejects a truncated file (four game maps are 4 bytes short, none loaded by any area) and out-of-range segment indices.
Result<WreFile> parseWre(std::span<const uint8_t> file);

}  // namespace omikron::formats
