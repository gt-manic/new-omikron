#include <doctest/doctest.h>

#include "render/day_cycle.h"

using namespace omikron::render;

TEST_CASE("Day cycle: gray level v of renderByte 1 areas and fog color") {
  const std::array<uint32_t, 4> colors = {0x000000, 0x640000, 0x00C800, 0xFFFFFF};
  // Start of quarter 0: v = 64, ceiling 64 + 127 = 191.
  const AreaColors a = areaColors(colors, 1, 0);
  CHECK(a.hasColorBounds);
  CHECK(a.colorMin == 0x404040u);
  CHECK(a.colorMax == 0xBFBFBFu);
  CHECK(a.fog == 0x000000u);
  // Middle of quarter 1 (900000 + 450000): v = 128 - 32 = 96; fog halfway from 0x640000 to 0x00C800: (50, 100, 0).
  const AreaColors b = areaColors(colors, 1, 1350000);
  CHECK(b.colorMin == 0x606060u);
  CHECK(b.fog == 0x326400u);
  // Quarter 3: v = f rising; the hour wraps (3 600 000 = 0).
  CHECK(areaColors(colors, 1, 2700000 + 450000).colorMin == 0x202020u);
  CHECK(areaColors(colors, 1, 3600000).colorMin == 0x404040u);
  // An area without renderByte: no bounds.
  CHECK_FALSE(areaColors(colors, 0, 0).hasColorBounds);
}

TEST_CASE("Day cycle: frame is cleared with the fog of the area following the day cycle") {
  // Active interior (index 1) whose door opens on the street (index 0, renderByte 1): the street's fog.
  const bool street[2] = {true, false};
  CHECK(clearColorScene(street, 1) == 0u);
  // No area or both at renderByte 1: the active scene.
  const bool none[2] = {false, false}, both[2] = {true, true};
  CHECK(clearColorScene(none, 1) == 1u);
  CHECK(clearColorScene(both, 0) == 0u);
  CHECK(clearColorScene(both, 1) == 1u);
  // A single loaded scene.
  const bool alone[1] = {false};
  CHECK(clearColorScene(alone, 0) == 0u);
}
