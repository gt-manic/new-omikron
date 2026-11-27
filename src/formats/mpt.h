#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/result.h"

namespace omikron::formats {

// Area navigation map `MAP2D\<name>.MPT` (`LoadMap2D`, 0x434e30). The original uses the file image in place
// and modifies it: a cell's type byte becomes 0x80 while a character stands on it. Layout:
//   int32 cell size; int32 layer count;
//   per layer: int32 n; n x 7 words (typed objects); 8-word descriptor (six floats, width, height); width x height cell bytes;
//   per layer: int32 n; n x { int32 p; p + 2 words } (paths);
//   layerCount x 16 x { counter, idA, idB } (door slots).

// Typed-object record of a layer (7 words): a passage to layer `target`, from `from` to `to`
// (`FindNearestTypedObject`, state 2 of `UpdatePersoCombatState`).
struct MptLink {
  int32_t target = 0;                  // +0x00: destination layer
  float from[3] = {0, 0, 0};           // +0x04
  float to[3] = {0, 0, 0};             // +0x10
};

struct MptCell {
  uint8_t x = 0, y = 0;                // cell coordinates
  int16_t value = 0;                   // word returned by `GetMapPointNodeWorldPosition`
};

// Patrol path. Flags +0x08: bit 0 back-and-forth, bit 1 busy, bit 2 on the way back of a back-and-forth.
struct MptPoint {
  int32_t id = 0;                      // +0x04: looked up by `FindMapLayerPointEntry` (`PersoCombatAction` action 1)
  uint32_t flags = 0;                  // +0x08
  std::vector<MptCell> cells;          // +0x0C
};

struct MptLayer {
  float origin[6] = {0, 0, 0, 0, 0, 0};  // +0x00 x of cell (0, 0); +0x04, +0x08; +0x0C floor y; +0x10 z of cell (0, 0); +0x14
  int32_t width = 0, height = 0;         // +0x18 / +0x1C
  std::vector<MptLink> links;
  std::vector<uint8_t> tiles;            // width x height; signed bytes in the original
  std::vector<MptPoint> points;
};

struct MptDoorSlot {
  int32_t counter = -1, idA = -1, idB = -1;
};

struct MptFile {
  int32_t cellSize = 0;
  std::vector<MptLayer> layers;
  std::vector<MptDoorSlot> doors;        // layer count x 16
};

Result<MptFile> parseMpt(std::span<const uint8_t> file);

}  // namespace omikron::formats
