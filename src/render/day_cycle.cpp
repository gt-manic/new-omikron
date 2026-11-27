#include "render/day_cycle.h"

#include "core/orig_addr.h"

namespace omikron::render {

// Constants 3,600,000, 900,000 and 128 are at 0x4c2c0c, 0x4c2c10, 0x4c2c28. The underwater color and clip distance are left to
// the caller.
AreaColors areaColors(const std::array<uint32_t, 4>& dayColors, int renderByte, uint32_t gameTimeMs) {
  ORIG_ADDR(0x0041e7a0);  // UpdateAreaSlotObjectColors
  AreaColors out;
  const int32_t t = static_cast<int32_t>(gameTimeMs) % static_cast<int32_t>(kGameTimeUnitsPerHour);
  const int32_t quarter = t / static_cast<int32_t>(kAreaColorCycleQuarter);
  const int32_t rest = t % static_cast<int32_t>(kAreaColorCycleQuarter);
  const uint32_t cur = dayColors[static_cast<size_t>(quarter & 3)], next = dayColors[static_cast<size_t>((quarter + 1) & 3)];
  const float fraction = static_cast<float>(rest) / static_cast<float>(kAreaColorCycleQuarter);
  uint32_t color = 0;
  for (int shift = 0; shift < 24; shift += 8) {
    const int lo = static_cast<int>((cur >> shift) & 0xff), hi = static_cast<int>((next >> shift) & 0xff);
    const int delta = static_cast<int>(static_cast<float>(hi - lo) * fraction);  // `_ftol`: toward zero
    color |= static_cast<uint32_t>(static_cast<uint8_t>(lo + delta)) << shift;
  }
  out.fog = color;
  if (renderByte == 1) {
    const int32_t f = rest * static_cast<int32_t>(kDayCycleAmplitude >> 1) / static_cast<int32_t>(kAreaColorCycleQuarter);
    uint8_t v = 0;
    switch (quarter & 3) {
      case 0: v = static_cast<uint8_t>((kDayCycleAmplitude >> 1) + f); break;
      case 1: v = static_cast<uint8_t>(kDayCycleAmplitude - f); break;
      case 2: v = static_cast<uint8_t>((kDayCycleAmplitude >> 1) - f); break;
      default: v = static_cast<uint8_t>(f); break;
    }
    const uint8_t hi = static_cast<uint8_t>(v - 1 - kDayCycleAmplitude);
    out.colorMin = v * 0x010101u;
    out.colorMax = hi * 0x010101u;
    out.hasColorBounds = true;
  }
  return out;
}

// The clear-color part (writes of `g_dwCurrentClearColor` at 0x41e912 / 0x41e9cb / 0x41ea1e). Slots are walked in order: each
// scene with flag +0x69 = 1 writes its color and counts; with none or two, the active scene wins.
size_t clearColorScene(std::span<const bool> dayCycle, size_t activeScene) {
  ORIG_ADDR(0x0041e7a0);  // UpdateAreaSlotObjectColors
  size_t source = activeScene;
  size_t count = 0;
  for (size_t i = 0; i < dayCycle.size(); ++i) {
    if (!dayCycle[i]) continue;
    source = i;
    ++count;
  }
  return count == 1 ? source : activeScene;
}

}  // namespace omikron::render
